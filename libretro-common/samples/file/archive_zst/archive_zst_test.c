/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (archive_zst_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* A .zst archive read whole through file_archive_compressed_read() and
 * extracted through a transfer, from a plain file and through a VFS
 * that lends the whole file in place: the member comes out exact every
 * way, and where the VFS lends the frame it is decoded there rather
 * than read. A frame with a window smaller than itself is extracted a
 * block at a time; with its stated size or its checksum wrong it is
 * neither read nor extracted. The member's CRC, which a frame does not
 * hold, is had by decoding it. */

/* the lending VFS installs the implementation's own functions as a
 * frontend's */
#define VFS_FRONTEND

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <file/archive_file.h>
#include <file/file_path.h>
#include <encodings/crc32.h>
#include <encodings/rzstd.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#include "archive_zst_fixtures.h"

#define ZST_PATH  "archive_zst_test.bin.zst"
#define OUT_PATH  "archive_zst_test.out"
#define DATA_LEN  (3 * 1024 * 1024 + 17)
#define WIN_PATH  "archive_zst_win.bin.zst"
#define WIN_LEN   655300

static unsigned       failures;
static uint8_t       *data;
static uint8_t       *frame;
static size_t         frame_len;
static uint64_t       read_octets;
static unsigned       read_at_calls;
static unsigned       seek_calls;
static unsigned       io_limit;
static bool           positional; /* the VFS offers v6 reads at offsets */

static void fail(const char *what, const char *detail)
{
   printf("[FAIL] %s: %s\n", what, detail);
   failures++;
}

static const uint8_t *lend_mapped_ptr(void *hfile, int64_t *len)
{
   (void)hfile;
   *len = (int64_t)frame_len;
   return frame;
}

static int64_t count_read(struct retro_vfs_file_handle *h, void *s,
      uint64_t len)
{
   int64_t r = retro_vfs_file_read_impl(h, s,
         io_limit && len > io_limit ? io_limit : len);
   if (r > 0)
      read_octets += (uint64_t)r;
   return r;
}

static int64_t count_read_at(struct retro_vfs_file_handle *h, void *s,
      uint64_t len, int64_t offset)
{
   int64_t r = retro_vfs_file_read_at_impl(
         (libretro_vfs_implementation_file*)h, s,
         io_limit && len > io_limit ? io_limit : len, offset);
   read_at_calls++;
   if (r > 0)
      read_octets += (uint64_t)r;
   return r;
}

/* Reuse one VFS buffer so the next view overwrites the previous one.
 * A limit smaller than the frame switches to reads inside a block. */
static size_t view_limit, view_bytes;

static int64_t RETRO_CALLCONV lend_piece(struct retro_vfs_file_handle *h,
      uint64_t len, const uint8_t **ptr)
{
   static uint8_t piece[4093];
   libretro_vfs_implementation_file *f = (libretro_vfs_implementation_file*)h;
   int64_t pos = retro_vfs_file_tell_impl(f);
   if (pos < 0 || (uint64_t)pos >= view_limit)
      return -1;
   if (len > sizeof(piece))
      len = sizeof(piece);
   if (len > view_limit - (size_t)pos)
      len = view_limit - (size_t)pos;
   if (retro_vfs_file_seek_impl(f, (int64_t)len,
            RETRO_VFS_SEEK_POSITION_CURRENT) < 0)
      return -1;
   memcpy(piece, frame + pos, (size_t)len);
   view_bytes += (size_t)len;
   *ptr = piece;
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV count_seek(struct retro_vfs_file_handle *h,
      int64_t offset, int origin)
{
   seek_calls++;
   return retro_vfs_file_seek_impl(h, offset, origin);
}

static unsigned writes;
static bool stall;

static int64_t RETRO_CALLCONV write_piece(struct retro_vfs_file_handle *h,
      const void *src, uint64_t len)
{
   if (++writes > 1 && stall)
      return 0;
   return retro_vfs_file_write_impl(h, src,
         io_limit && len > io_limit ? io_limit : len);
}

/* Map long virtual output names to a short local fixture. */
static char target[PATH_MAX_LENGTH + 1], sibling[PATH_MAX_LENGTH + 5];
static unsigned opened, removed, renamed;

static struct retro_vfs_file_handle *RETRO_CALLCONV open_target(
      const char *path, unsigned mode, unsigned hints)
{
   if (mode == RETRO_VFS_FILE_ACCESS_WRITE)
   {
      opened++;
      if (strcmp(path, sibling))
         fail("pending", "wrong open path");
      path = OUT_PATH ".tmp";
   }
   return retro_vfs_file_open_impl(path, mode, hints);
}

static int RETRO_CALLCONV remove_target(const char *path)
{
   removed++;
   if (strcmp(path, sibling))
      fail("pending", "wrong cleanup path");
   return retro_vfs_file_remove_impl(OUT_PATH ".tmp");
}

static int RETRO_CALLCONV rename_target(const char *from, const char *to)
{
   renamed++;
   if (strcmp(from, sibling) || strcmp(to, target))
      fail("pending", "wrong commit path");
   return retro_vfs_file_rename_impl(OUT_PATH ".tmp", OUT_PATH);
}

static void install_vfs(bool lend)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;

   memset(&iface, 0, sizeof(iface));
   iface.get_path = retro_vfs_file_get_path_impl;
   iface.open     = retro_vfs_file_open_impl;
   iface.close    = retro_vfs_file_close_impl;
   iface.size     = retro_vfs_file_size_impl;
   iface.tell     = retro_vfs_file_tell_impl;
   iface.seek     = count_seek;
   iface.read     = count_read;
   iface.write    = write_piece;
   iface.flush    = retro_vfs_file_flush_impl;
   iface.remove   = retro_vfs_file_remove_impl;
   iface.rename   = retro_vfs_file_rename_impl;
   if (*target)
   {
      iface.open = open_target;
      iface.remove = remove_target;
      iface.rename = rename_target;
   }
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   if (positional)
   {
      iface.read_at                   = count_read_at;
      info.required_interface_version = 6;
   }
   if (view_limit)
   {
      iface.view = lend_piece;
      info.required_interface_version = 7;
      view_bytes = 0;
   }
   info.iface                      = &iface;
   filestream_vfs_init(&info);
   filestream_set_mapped_ptr_cb(lend ? lend_mapped_ptr : NULL);
   read_octets   = 0;
   read_at_calls = 0;
   seek_calls    = 0;
}

static int extract_cb(const char *name, const char *valid_exts,
      const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t checksum, struct archive_extract_userdata *userdata)
{
   if (file_archive_perform_mode(OUT_PATH, valid_exts, cdata, cmode,
            csize, size, checksum, userdata))
      (*(unsigned*)userdata->cb_data)++;
   return 1;
}

static void check_read(const char *what, bool lend)
{
   void    *buf = NULL;
   int64_t  len = 0;
   char     detail[96];

   install_vfs(lend);
   if (     !file_archive_compressed_read(ZST_PATH "#archive_zst_test.bin",
               &buf, NULL, &len)
         || len != DATA_LEN || memcmp(buf, data, DATA_LEN))
      fail(what, "member differs");
   else if (lend && read_octets >= frame_len)
   {
      snprintf(detail, sizeof(detail), "%llu octets read, not lent",
            (unsigned long long)read_octets);
      fail(what, detail);
   }
   if (view_limit && (!view_bytes || read_octets + view_bytes != frame_len))
      fail(what, "partial loan reread");
   free(buf);
}

static void check_extract(const char *what, bool lend)
{
   struct archive_extract_userdata userdata;
   file_archive_transfer_t state;
   unsigned extracted = 0;
   bool     returnerr = true;
   void    *got       = NULL;
   int64_t  got_len   = 0;
   uint64_t archive_read;
   char     detail[96];

   install_vfs(lend);
   memset(&state, 0, sizeof(state));
   memset(&userdata, 0, sizeof(userdata));
   state.type       = ARCHIVE_TRANSFER_INIT;
   userdata.cb_data = &extracted;
   while (file_archive_parse_file_iterate(&state, &returnerr, ZST_PATH,
            NULL, extract_cb, &userdata) == 0) { }
   archive_read = read_octets;
   /* At most one seek for the header and one for the decoder. */
   if (io_limit && seek_calls > 2)
      fail(what, "sought between sequential block reads");
   if (view_limit)
   {
      if (view_bytes != view_limit || archive_read > frame_len - view_limit + 32)
         fail(what, "lent bytes skipped or reread");
      view_limit = 0;
      install_vfs(false);
   }

   if (extracted != 1)
      fail(what, "not extracted");
   else if (!filestream_read_file(OUT_PATH, &got, &got_len)
         || got_len != DATA_LEN || memcmp(got, data, DATA_LEN))
      fail(what, "member differs");
   else if (lend && archive_read >= frame_len)
   {
      snprintf(detail, sizeof(detail), "%llu octets read, not lent",
            (unsigned long long)archive_read);
      fail(what, detail);
   }
   free(got);
   remove(OUT_PATH);
}

static int park_cb(const char *name, const char *exts, const uint8_t *src,
      unsigned mode, uint64_t packed, uint64_t size, uint32_t crc,
      struct archive_extract_userdata *u)
{
   if (file_archive_perform_mode_start(target, exts, src, mode,
            packed, size, crc, u) != 0)
      fail("pending", "member did not park");
   return 0;
}

static void check_pending(void)
{
   static const size_t lengths[] = {PATH_MAX_LENGTH/2 - 5,
      PATH_MAX_LENGTH/2 - 4, PATH_MAX_LENGTH - 1, PATH_MAX_LENGTH};
   unsigned i;
   int64_t len;
   for (i = 0; i < sizeof(lengths)/sizeof(lengths[0]); i++)
   {
      bool ok;
      memset(target, 'x', lengths[i]);
      target[lengths[i]] = 0;
      strcpy(sibling, target);
      strcat(sibling, ".tmp");
      opened = removed = renamed = 0;
      install_vfs(false);
      ok = file_archive_compressed_read(ZST_PATH "#archive_zst_test.bin",
            NULL, target, &len);
      if (lengths[i] == PATH_MAX_LENGTH)
      {
         if (ok || opened || removed || renamed)
            fail("pending", "overlong path touched output");
      }
      else
      {
         if (!ok || opened != 1 || renamed != 1 || removed || len != DATA_LEN)
            fail("pending", "long path commit");
         remove(OUT_PATH);
      }
   }
   {
      file_archive_transfer_t state = {0};
      struct archive_extract_userdata u = {0};
      bool result = true;
      target[PATH_MAX_LENGTH - 1] = 0;
      strcpy(sibling, target);
      strcat(sibling, ".tmp");
      state.type = ARCHIVE_TRANSFER_INIT;
      while (!state.pending_active && file_archive_parse_file_iterate(
               &state, &result, ZST_PATH, NULL, park_cb, &u) == 0) { }
      target[0] = 0; /* The caller can release its path after start. */
      file_archive_parse_file_iterate_stop(&state);
      if (opened != 1 || removed != 1 || renamed || state.pending_sink
            || state.pending_temp_heap || path_is_valid(OUT_PATH ".tmp"))
         fail("pending", "cancelled member cleanup");
   }
   install_vfs(false);
}

static void check_direct(void)
{
   const char *member = ZST_PATH "#archive_zst_test.bin";
   int64_t len = 0;
   void *got = NULL;

   remove(OUT_PATH);
   view_limit = 5003;
   io_limit = 997;
   install_vfs(false);
   writes = 0;
   if (!file_archive_compressed_read(member, NULL, OUT_PATH, &len)
         || len != DATA_LEN || view_bytes != view_limit || writes < 2)
      fail("direct output", "partial loan and short writes");
   io_limit = 0;
   view_limit = 0;
   install_vfs(false);
   if (!filestream_read_file(OUT_PATH, &got, &len)
         || len != DATA_LEN || memcmp(got, data, DATA_LEN))
      fail("direct output", "member differs");
   free(got);
   remove(OUT_PATH);

   stall = true;
   writes = 0;
   if (file_archive_compressed_read(member, NULL, OUT_PATH, &len)
         || writes < 2 || path_is_valid(OUT_PATH) || path_is_valid(OUT_PATH ".tmp"))
      fail("direct output", "stalled write accepted or output left behind");
   stall = false;
}

static void gen(uint8_t *d, size_t n, uint32_t x, unsigned alpha)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      x    = x * 1103515245u + 12345u;
      d[i] = (uint8_t)('a' + (x >> 16) % alpha);
   }
}

/* fx_win_zst extracted and read, and refused with its stated size one
 * out or its checksum wrong */
static void check_window(void)
{
   uint8_t *want = (uint8_t*)malloc(WIN_LEN);
   uint8_t  fx[sizeof(fx_win_zst)];
   unsigned i, k;

   if (!want)
   {
      fail("window", "no memory");
      return;
   }
   gen(want, 131000, 7, 2);
   for (i = 1; i < 5; i++)
      memcpy(want + i * 131000, want, 131000);
   gen(want + 655000, 300, 9, 26);

   install_vfs(false);
   for (k = 0; k < 3; k++)
   {
      struct archive_extract_userdata userdata;
      file_archive_transfer_t state;
      unsigned extracted = 0;
      bool     returnerr = true;
      void    *got       = NULL;
      int64_t  got_len   = 0;
      FILE    *f;
      const char *what = k == 2 ? "window, checksum wrong"
         : k ? "window, size wrong" : "window";

      memcpy(fx, fx_win_zst, sizeof(fx));
      /* the low octet of the content size, after the magic, the frame
       * header descriptor and the window descriptor */
      if (k == 1)
         fx[6] ^= 1;
      /* the frame's last octet: its checksum's highest */
      if (k == 2)
         fx[sizeof(fx) - 1] ^= 1;
      if (     !(f = fopen(WIN_PATH, "wb"))
            || fwrite(fx, 1, sizeof(fx), f) != sizeof(fx))
      {
         fail(what, "cannot write");
         if (f)
            fclose(f);
         continue;
      }
      fclose(f);
      memset(&state, 0, sizeof(state));
      memset(&userdata, 0, sizeof(userdata));
      state.type       = ARCHIVE_TRANSFER_INIT;
      userdata.cb_data = &extracted;
      while (file_archive_parse_file_iterate(&state, &returnerr, WIN_PATH,
               NULL, extract_cb, &userdata) == 0) { }
      if (k)
      {
         if (extracted || filestream_read_file(OUT_PATH, &got, &got_len))
            fail(what, "extracted");
         free(got);
         got = NULL;
         if (file_archive_compressed_read(WIN_PATH "#archive_zst_win.bin",
                  &got, NULL, &got_len))
            fail(what, "read");
      }
      else if (extracted != 1)
         fail(what, "not extracted");
      else if (!filestream_read_file(OUT_PATH, &got, &got_len)
            || got_len != WIN_LEN || memcmp(got, want, WIN_LEN))
         fail(what, "member differs");
      free(got);
      remove(OUT_PATH);
      if (k && (file_archive_compressed_read(WIN_PATH "#archive_zst_win.bin",
               NULL, OUT_PATH, &got_len) || path_is_valid(OUT_PATH)
               || path_is_valid(OUT_PATH ".tmp")))
         fail(what, "direct output accepted a corrupt frame");
   }
   remove(WIN_PATH);
   free(want);
}

static void check_compact(void)
{
   static const uint8_t empty[] = {0x28,0xb5,0x2f,0xfd,0x20,0,1,0,0};
   uint8_t packed[46] = {0x28,0xb5,0x2f,0xfd,0x80,0x38,0,0,0x12,0};
   const char *member = WIN_PATH "#archive_zst_win.bin";
   int64_t len = -1;
   void *got = NULL;
   unsigned i;

   /* Nine 128 KiB RLE blocks in a single short read. */
   for (i = 0; i < 9; i++)
   {
      packed[10 + 4*i] = 2 + (i == 8);
      packed[12 + 4*i] = 0x10;
      packed[13 + 4*i] = 'A' + i;
   }
   remove(OUT_PATH);
   if (!filestream_write_file(WIN_PATH, packed, sizeof(packed)))
      fail("RLE", "fixture write");
   read_octets = 0;
   io_limit = 997;
   if (!file_archive_compressed_read(member, NULL, OUT_PATH, &len)
         || len != 9 * 131072 || read_octets != sizeof(packed))
      fail("RLE", "failed extraction or reread frame");
   io_limit = 0;
   if (!filestream_read_file(OUT_PATH, &got, &len) || len != 9 * 131072)
      fail("RLE", "wrong output size");
   else
      for (i = 0; i < 9 * 131072; i++)
         if (((uint8_t*)got)[i] != 'A' + i / 131072)
         {
            fail("RLE", "wrong output byte");
            break;
         }
   free(got);
   remove(OUT_PATH);
   packed[6]++;
   if (!filestream_write_file(WIN_PATH, packed, sizeof(packed))
         || file_archive_compressed_read(member, NULL, OUT_PATH, &len)
         || path_is_valid(OUT_PATH) || path_is_valid(OUT_PATH ".tmp"))
      fail("RLE", "bad size accepted or output left behind");
   if (!filestream_write_file(WIN_PATH, empty, sizeof(empty))
         || !file_archive_compressed_read(member, NULL, OUT_PATH, &len)
         || len || path_get_size(OUT_PATH) != 0)
      fail("empty", "missing or nonempty output");
   remove(OUT_PATH);
   remove(WIN_PATH);
}

int main(void)
{
   size_t   cap;
   uint32_t x = 1;
   size_t   i;
   FILE    *f;

   if (!(data = (uint8_t*)malloc(DATA_LEN)))
      return 2;
   for (i = 0; i < DATA_LEN; i++)
   {
      x       = x * 1103515245u + 12345u;
      data[i] = (uint8_t)('a' + ((x >> 16) % 11) + ((i >> 13) & 7));
   }
   cap = rzstd_compress_bound(DATA_LEN);
   if (     !(frame = (uint8_t*)malloc(cap))
         || rzstd_encode(frame, cap, data, DATA_LEN, 3, &frame_len)
            != RZSTD_PROCESS_END
         || !(f = fopen(ZST_PATH, "wb")))
      return 2;
   if (fwrite(frame, 1, frame_len, f) != frame_len)
      return 2;
   fclose(f);

   /* Without v6 the decoder reads sequentially. With it, read at offsets. */
   check_pending();
   check_direct();
   check_read("read, plain file", false);
   check_read("read, lent", true);
   view_limit = 4093;
   io_limit = 997;
   check_read("read, partial loan and short reads", false);
   view_limit = 0;
   check_extract("extract, short sequential reads and writes", false);
   io_limit = 0;
   check_extract("extract, plain file", false);
   check_extract("extract, lent", true);
   view_limit = frame_len;
   check_extract("extract, short views", false);
   view_limit = 5003;
   check_extract("extract, view then read", false);
   check_window();
   positional = true;
   check_read("read at offsets, plain file", false);
   io_limit = 997;
   check_extract("extract at offsets, short reads", false);
   io_limit = 0;
   check_extract("extract at offsets, plain file", false);
   if (!read_at_calls)
      fail("extract at offsets, plain file", "no read at an offset");
   check_window();
   view_limit = 5003;
   check_extract("extract, view then positional read", false);
   positional = false;
   install_vfs(false);
   if (file_archive_get_file_crc32(ZST_PATH "#archive_zst_test.bin")
         != encoding_crc32(0, data, DATA_LEN))
      fail("plain file CRC", "not the member's");
   view_limit = frame_len;
   install_vfs(false);
   if (     file_archive_get_file_crc32(ZST_PATH "#archive_zst_test.bin")
         != encoding_crc32(0, data, DATA_LEN))
      fail("file_archive_get_file_crc32", "not the member's");

   if (view_bytes != frame_len)
      fail("file_archive_get_file_crc32", "did not use the lent frame");
   view_limit = 0;
   install_vfs(false);
   check_compact();
   remove(ZST_PATH);
   free(frame);
   free(data);
   if (failures)
   {
      printf("%u check(s) failed\n", failures);
      return 1;
   }
   printf("archive_zst_test: all checks passed\n");
   return 0;
}
