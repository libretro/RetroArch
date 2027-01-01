/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (archive_zip_test.c).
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

/* Regression tests for ZIP central-directory hardening.
 *
 * These tests write hand-crafted malformed ZIP bytes to a temp file
 * and feed them to file_archive_read_paths().  On patched code
 * every case parses cleanly (empty list or NULL).  On unpatched code
 * (commit e044ef6 and earlier), under AddressSanitizer:
 *
 * Strong regression discriminators (ASan fires on unpatched):
 *   - Case A "truncated central-dir entry"   -> ASan heap-buffer-overflow
 *                                               READ in read_le, line 561
 *   - Case B "oversized namelength"          -> ASan heap-buffer-overflow
 *                                               READ of size N in memcpy,
 *                                               line 558
 *
 * Smoke tests (exercise the code path but do not OOB in the unpatched
 * build; retained as defence-in-depth against future regressions):
 *   - Case C "empty filename"                -> reaches parser but not
 *                                               the zip_file_decompressed
 *                                               strlen-1 call via
 *                                               get_file_list
 *   - Case D "combined offset+size overflow" -> already partially caught
 *                                               by pre-existing per-field
 *                                               checks; tests the new
 *                                               combined check
 *   - Case E "directory_size = UINT32_MAX"   -> caught by pre-existing
 *                                               "> archive_size" check;
 *                                               tests the 32-bit alloc
 *                                               overflow guard
 *
 * Rationale for keeping smoke tests: if someone ever refactors the
 * parser to remove the individual sanity checks (thinking them
 * redundant) the smoke tests should still exercise the patched guards.
 *
 * All bytes are crafted in C rather than committed as binary fixtures.
 *
 * Build with AddressSanitizer for full coverage:
 *   make SANITIZER=address
 */

/* the lending VFS installs the implementation's own functions as a
 * frontend's */
#define VFS_FRONTEND

#include <stdio.h>
#ifdef __linux__
#include <signal.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <file/archive_file.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#ifdef HAVE_RZSTD
#include <encodings/rzstd.h>
#endif
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <vfs/vfs_implementation.h>
#include <libretro.h>

static int failures = 0;

/* A frontend VFS that lends the first part of the archive from its
 * own copy and counts what it is asked to read */
static const uint8_t *lend_map;
static int64_t        lend_len;
static uint64_t       lend_read;
static unsigned       lend_seeks;

static const uint8_t *lend_mapped_ptr(void *hfile, int64_t *len)
{
   (void)hfile;
   *len = lend_len;
   return lend_map;
}

static int64_t lend_read_cb(struct retro_vfs_file_handle *h, void *s,
      uint64_t len)
{
   int64_t r = retro_vfs_file_read_impl(h, s, len > 251 ? 251 : len);
   if (r > 0)
      lend_read += (uint64_t)r;
   return r;
}

static int64_t RETRO_CALLCONV lend_write_cb(struct retro_vfs_file_handle *h,
      const void *s, uint64_t len)
{
   return retro_vfs_file_write_impl(h, s, len > 997 ? 997 : len);
}

static int64_t RETRO_CALLCONV lend_seek_cb(struct retro_vfs_file_handle *h,
      int64_t off, int origin)
{
   lend_seeks++;
   return retro_vfs_file_seek_impl(h, off, origin);
}

static void lend_vfs(const uint8_t *map, int64_t len)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;

   memset(&iface, 0, sizeof(iface));
   iface.get_path = retro_vfs_file_get_path_impl;
   iface.open     = retro_vfs_file_open_impl;
   iface.close    = retro_vfs_file_close_impl;
   iface.size     = retro_vfs_file_size_impl;
   iface.tell     = retro_vfs_file_tell_impl;
   iface.seek     = lend_seek_cb;
   lend_seeks = 0;
   iface.read     = lend_read_cb;
   iface.write    = lend_write_cb;
   iface.flush    = retro_vfs_file_flush_impl;
   iface.remove   = retro_vfs_file_remove_impl;
   iface.rename   = retro_vfs_file_rename_impl;

   lend_map  = map;
   lend_len  = len;
   lend_read = 0;
   info.required_interface_version = map ? FILESTREAM_REQUIRED_VFS_VERSION : 0;
   info.iface                      = map ? &iface : NULL;
   filestream_vfs_init(&info);
   filestream_set_mapped_ptr_cb(map ? lend_mapped_ptr : NULL);
}

/* --- tiny ZIP builders (little-endian byte layout) ----------------- */

static void put_u16(uint8_t *p, uint16_t v)
{
   p[0] = v & 0xff;
   p[1] = (v >> 8) & 0xff;
}

static void put_u32(uint8_t *p, uint32_t v)
{
   p[0] =  v        & 0xff;
   p[1] = (v >>  8) & 0xff;
   p[2] = (v >> 16) & 0xff;
   p[3] = (v >> 24) & 0xff;
}

#define EOCD_SIG   0x06054b50u
#define CFH_SIG    0x02014b50u
#define LFH_SIG    0x04034b50u

/* Minimal End-Of-Central-Directory record (22 bytes, no comment).
 * See PKWARE APPNOTE section 4.3.16. */
static size_t write_eocd(uint8_t *dst, uint16_t num_entries,
      uint32_t directory_size, uint32_t directory_offset)
{
   put_u32(dst + 0,  EOCD_SIG);
   put_u16(dst + 4,  0);             /* disk number                    */
   put_u16(dst + 6,  0);             /* disk w/ start of cdir          */
   put_u16(dst + 8,  num_entries);   /* entries on this disk           */
   put_u16(dst + 10, num_entries);   /* entries total                  */
   put_u32(dst + 12, directory_size);
   put_u32(dst + 16, directory_offset);
   put_u16(dst + 20, 0);             /* comment length                 */
   return 22;
}

/* Minimal Local File Header for a STORED zero-byte file.  We only
 * need this if a central-directory entry points at it -- the parser
 * seeks to cdata+26 and reads the 4 name+extra-length bytes. */
static size_t write_minimal_lfh(uint8_t *dst, const char *name)
{
   size_t namelen = name ? strlen(name) : 0;
   put_u32(dst + 0,  LFH_SIG);
   put_u16(dst + 4,  20);        /* version needed to extract          */
   put_u16(dst + 6,  0);         /* flags                              */
   put_u16(dst + 8,  0);         /* method = STORED                    */
   put_u16(dst + 10, 0);         /* mtime                              */
   put_u16(dst + 12, 0);         /* mdate                              */
   put_u32(dst + 14, 0);         /* crc32                              */
   put_u32(dst + 18, 0);         /* compressed size                    */
   put_u32(dst + 22, 0);         /* uncompressed size                  */
   put_u16(dst + 26, (uint16_t)namelen);
   put_u16(dst + 28, 0);         /* extra length                       */
   if (namelen > 0)
      memcpy(dst + 30, name, namelen);
   return 30 + namelen;
}

static size_t write_stored_lfh(uint8_t *dst, const char *name,
      const uint8_t *payload, size_t payload_len, uint32_t crc32)
{
   size_t namelen = name ? strlen(name) : 0;
   put_u32(dst + 0,  LFH_SIG);
   put_u16(dst + 4,  20);        /* version needed to extract          */
   put_u16(dst + 6,  0);         /* flags                              */
   put_u16(dst + 8,  0);         /* method = STORED                    */
   put_u16(dst + 10, 0);         /* mtime                              */
   put_u16(dst + 12, 0);         /* mdate                              */
   put_u32(dst + 14, crc32);
   put_u32(dst + 18, (uint32_t)payload_len);
   put_u32(dst + 22, (uint32_t)payload_len);
   put_u16(dst + 26, (uint16_t)namelen);
   put_u16(dst + 28, 0);         /* extra length                       */
   if (namelen > 0)
      memcpy(dst + 30, name, namelen);
   if (payload_len > 0)
      memcpy(dst + 30 + namelen, payload, payload_len);
   return 30 + namelen + payload_len;
}

static size_t write_stored_cfh(uint8_t *dst, const char *name,
      size_t payload_len, uint32_t crc32, uint32_t lfh_offset)
{
   size_t namelen = name ? strlen(name) : 0;
   put_u32(dst + 0,  CFH_SIG);
   put_u16(dst + 4,  20);        /* version made by                    */
   put_u16(dst + 6,  20);        /* version needed to extract          */
   put_u16(dst + 8,  0);         /* flags                              */
   put_u16(dst + 10, 0);         /* method = STORED                    */
   put_u16(dst + 12, 0);         /* mtime                              */
   put_u16(dst + 14, 0);         /* mdate                              */
   put_u32(dst + 16, crc32);
   put_u32(dst + 20, (uint32_t)payload_len);
   put_u32(dst + 24, (uint32_t)payload_len);
   put_u16(dst + 28, (uint16_t)namelen);
   put_u16(dst + 30, 0);         /* extra length                       */
   put_u16(dst + 32, 0);         /* comment length                     */
   put_u16(dst + 34, 0);         /* disk number start                  */
   put_u16(dst + 36, 0);         /* internal attributes                */
   put_u32(dst + 38, 0);         /* external attributes                */
   put_u32(dst + 42, lfh_offset);
   if (namelen > 0)
      memcpy(dst + 46, name, namelen);
   return 46 + namelen;
}

static size_t write_appledouble_collision_zip(uint8_t *dst)
{
   static const char *names[]        = {
      "__MACOSX/regular.nes",
      "folder/._sidecar.nes",
      "folder\\._backslash.nes",
      "__MACOSX/._game.nes",
      "game.nes"
   };
   static const char metadata[]      = "METADATA";
   static const char rom[]           = "ROMDATA";
   uint32_t lfh_offsets[5]           = {0};
   uint32_t cdir_offset              = 0;
   uint32_t cdir_size                = 0;
   size_t len                        = 0;
   size_t i;

   for (i = 0; i < 4; i++)
   {
      lfh_offsets[i] = (uint32_t)len;
      len += write_stored_lfh(dst + len, names[i],
            (const uint8_t*)metadata, sizeof(metadata) - 1, 0x8927a858u);
   }

   lfh_offsets[4] = (uint32_t)len;
   len += write_stored_lfh(dst + len, names[4],
         (const uint8_t*)rom, sizeof(rom) - 1, 0xcd69c26au);

   cdir_offset = (uint32_t)len;
   for (i = 0; i < 4; i++)
      len += write_stored_cfh(dst + len, names[i],
            sizeof(metadata) - 1, 0x8927a858u, lfh_offsets[i]);
   len += write_stored_cfh(dst + len, names[4],
         sizeof(rom) - 1, 0xcd69c26au, lfh_offsets[4]);
   cdir_size = (uint32_t)len - cdir_offset;

   len += write_eocd(dst + len, 5, cdir_size, cdir_offset);
   return len;
}

/* --- test harness -------------------------------------------------- */

static void write_file(const char *path, const void *data, size_t len)
{
   FILE *fp = fopen(path, "wb");
   if (!fp)
      abort();
   if (fwrite(data, 1, len, fp) != len)
      abort();
   fclose(fp);
}

static bool parse_malformed_zip(const char *label,
      const void *bytes, size_t len)
{
   const char        *tmp_path = "rarch_zip_regression_test.zip";
   struct file_archive_paths *list    = NULL;

   write_file(tmp_path, bytes, len);
   /* The success criterion is "did not trigger a memory error".
    * On unpatched code AddressSanitizer fires on the OOB reads
    * inside the parser and aborts here.  On patched code the
    * parser skips malformed entries and returns either NULL (init
    * failed) or an empty list (iterate skipped every entry) --
    * either is correct.  Reaching this line is the pass signal. */
   list = file_archive_read_paths(tmp_path, NULL);
   remove(tmp_path);
   if (list)
      free(list);
   printf("[SUCCESS] %-40s parsed without memory error\n", label);
   return true;
}

/* ================================================================== */
/* Case A: central-directory entry truncated before its 46-byte
 * fixed header is complete.                                          */
/* ================================================================== */
static void test_truncated_entry(void)
{
   uint8_t  buf[128];
   size_t   len   = 0;
   uint8_t *cdir  = NULL;
   uint8_t *eocd  = NULL;
   size_t   cdir_len;

   memset(buf, 0, sizeof(buf));

   /* Central directory starts at offset 0.  We write only 40 bytes
    * (less than the 46 needed), starting with a valid CFH signature
    * so the parser thinks it has found an entry. */
   cdir = buf;
   put_u32(cdir + 0, CFH_SIG);      /* valid signature               */
   cdir_len = 40;                    /* DELIBERATELY short (< 46)    */
   len = cdir_len;

   /* EOCD immediately after.  Directory size matches the short
    * region so the offset + size == archive_size check passes. */
   eocd = buf + len;
   len += write_eocd(eocd, 1, (uint32_t)cdir_len, 0);

   parse_malformed_zip("truncated central-dir entry",
         buf, len);
}

/* ================================================================== */
/* Case B: central-directory entry declares namelength larger than
 * the remaining directory bytes.                                     */
/* ================================================================== */
static void test_oversize_namelength(void)
{
   uint8_t  buf[128];
   size_t   len = 0;
   uint8_t *cdir = buf;
   uint8_t *eocd;
   size_t   cdir_len;

   memset(buf, 0, sizeof(buf));

   /* Full 46-byte fixed header with valid signature... */
   put_u32(cdir + 0, CFH_SIG);
   /* ...and a namelength bigger than the bytes actually remaining
    * in the directory.  memcpy(filename, entry+46, namelength) used
    * to read past the directory allocation. */
   put_u16(cdir + 28, 1000);        /* namelength = 1000             */
   put_u16(cdir + 30, 0);           /* extralength                   */
   put_u16(cdir + 32, 0);           /* commentlength                 */
   /* No room for 1000 bytes of name; directory ends at 46. */
   cdir_len = 46;
   len = cdir_len;

   eocd = buf + len;
   len += write_eocd(eocd, 1, (uint32_t)cdir_len, 0);

   parse_malformed_zip("entry declares oversized namelength",
         buf, len);
}

/* ================================================================== */
/* Case C: central-directory entry with a zero-length filename and
 * a valid local file header, used by the decompress callback path.
 * This specifically tests zip_file_decompressed()'s strlen-1 guard.
 * We only exercise it through file_archive_read_paths, so the
 * critical check is that parsing doesn't crash.                      */
/* ================================================================== */
static void test_empty_filename(void)
{
   /* Layout:
    *   [0]   local file header (30 bytes, empty name)
    *   [30]  central directory (46 bytes, empty name, points at [0])
    *   [76]  EOCD (22 bytes)
    */
   uint8_t  buf[128];
   size_t   lfh_len, cdir_len;
   uint8_t *lfh  = buf;
   uint8_t *cdir;
   uint8_t *eocd;
   size_t   len = 0;

   memset(buf, 0, sizeof(buf));

   lfh_len = write_minimal_lfh(lfh, "");
   len = lfh_len;

   /* Central directory entry pointing at the LFH. */
   cdir = buf + len;
   put_u32(cdir + 0,  CFH_SIG);
   put_u16(cdir + 4,  20);    /* version made by                    */
   put_u16(cdir + 6,  20);    /* version needed                     */
   put_u16(cdir + 10, 0);     /* method = STORED                    */
   put_u32(cdir + 16, 0);     /* crc                                */
   put_u32(cdir + 20, 0);     /* compressed size                    */
   put_u32(cdir + 24, 0);     /* uncompressed size                  */
   put_u16(cdir + 28, 0);     /* namelength = 0 -- the bug trigger  */
   put_u16(cdir + 30, 0);     /* extralength                        */
   put_u16(cdir + 32, 0);     /* commentlength                      */
   put_u32(cdir + 42, 0);     /* LFH offset                         */
   cdir_len = 46;
   len += cdir_len;

   eocd = buf + len;
   len += write_eocd(eocd, 1, (uint32_t)cdir_len, (uint32_t)lfh_len);

   /* Patched behaviour: zip_file_decompressed sees name_len==0 and
    * returns 1 without touching name[strlen-1].  Parsing completes
    * and the list may be empty or one-entry -- we accept either,
    * as long as we don't crash. */
   {
      const char         *tmp_path = "rarch_zip_regression_test.zip";
      struct file_archive_paths *list;
      write_file(tmp_path, buf, len);
      list = file_archive_read_paths(tmp_path, NULL);
      remove(tmp_path);
      /* NULL *or* list are both acceptable; the key point is we
       * reached this line without a SIGSEGV / ASan abort. */
      if (list)
         free(list);
      printf("[SUCCESS] empty-filename entry parsed without OOB read\n");
   }
}

/* ================================================================== */
/* Case D: directory_offset + directory_size > archive_size.
 * Each individual value passes the existing pair of comparisons
 * against archive_size, but their sum points past EOF -- this is the
 * combined-sanity-check that patch 7 added.                          */
/* ================================================================== */
static void test_combined_offset_size_overflow(void)
{
   uint8_t  buf[128];
   size_t   len = 0;
   uint8_t *eocd;

   memset(buf, 0, sizeof(buf));

   /* 22 bytes total archive.  Both offset and size individually are
    * <= 22, but their sum is 44.  Unpatched code would malloc 22
    * bytes, short-read, and fail later; patched code rejects up
    * front in zip_parse_file_init. */
   eocd = buf;
   len = write_eocd(eocd, 0,
         /* directory_size   */ 20,
         /* directory_offset */ 20);

   parse_malformed_zip("offset+size exceeds archive_size",
         buf, len);
}

/* ================================================================== */
/* Case E: directory_size near UINT32_MAX.                            */
/* ================================================================== */
static void test_directory_size_overflow(void)
{
   uint8_t  buf[128];
   size_t   len = 0;
   uint8_t *eocd;

   memset(buf, 0, sizeof(buf));

   /* A 4-GiB directory can't possibly fit in a 22-byte archive, so
    * this specific value is caught by the existing
    * "directory_size > archive_size" check -- but the alloc-
    * overflow guard in patch 7 catches the more subtle case where a
    * 32-bit host's size_t wraps.  On a 64-bit host with plenty of
    * memory, the existing check already rejects UINT32_MAX.  This
    * case is therefore best-effort: confirm that large values reject
    * cleanly on all platforms. */
   eocd = buf;
   len = write_eocd(eocd, 0,
         /* directory_size   */ 0xFFFFFFFFu,
         /* directory_offset */ 0);

   parse_malformed_zip("directory_size = UINT32_MAX",
         buf, len);
}

/* ================================================================== */
/* Case F: macOS AppleDouble metadata before the real content file.
 * The archive list must skip the metadata entry, and explicit member
 * reads must match "game.nes" exactly instead of substring-matching
 * "__MACOSX/._game.nes".                                             */
/* ================================================================== */
static void test_appledouble_exact_member_selection(void)
{
   uint8_t  zip_bytes[1024];
   uint8_t  source_bytes[16];
   int      failures_before           = failures;
   size_t   len                       = 0;
   void    *read_buf                  = NULL;
   int64_t  read_len                  = 0;
   int64_t  source_size               = 0;
   int64_t  source_read               = 0;
   char     archive_path[128];
   const char *tmp_path               = "rarch_zip_regression_test.zip";
   const char *member_path            = "rarch_zip_regression_test.zip#game.nes";
   const char *rom_name               = "game.nes";
   const char *rom_payload            = "ROMDATA";
   struct file_archive_paths *list           = NULL;
   file_archive_entry_source_t *src   = NULL;
   const struct file_archive_file_backend *zip_backend =
         file_archive_get_zlib_file_backend();

   memset(zip_bytes, 0, sizeof(zip_bytes));
   memset(source_bytes, 0, sizeof(source_bytes));

   len = write_appledouble_collision_zip(zip_bytes);
   write_file(tmp_path, zip_bytes, len);

   if (!zip_backend)
   {
      printf("[FAIL] AppleDouble regression requires the ZIP backend\n");
      failures++;
   }
   else if (file_archive_get_file_backend(tmp_path) != zip_backend)
   {
      printf("[FAIL] AppleDouble regression did not select the ZIP backend\n");
      failures++;
   }

   if (!file_archive_has_member(tmp_path, rom_name)
         || file_archive_has_member(tmp_path, "GAME.NES")
         || file_archive_has_member(tmp_path, "game")
         || file_archive_has_member(tmp_path, "__MACOSX/._game.nes")
         || file_archive_has_member(tmp_path, ""))
   {
      printf("[FAIL] Exact member lookup disagrees with the archive listing\n");
      failures++;
   }

   list = file_archive_read_paths(tmp_path, "nes");
   if (!list)
   {
      printf("[FAIL] AppleDouble archive produced no file list\n");
      failures++;
   }
   else if (list->size != 1
         || strcmp(list->names, rom_name) != 0)
   {
      const char *selected = list->size ? list->names : "<empty>";
      printf("[FAIL] AppleDouble archive selected \"%s\" instead of \"%s\"\n",
            selected, rom_name);
      failures++;
   }
   if (list)
      free(list);
   list = NULL;

   list = file_archive_read_paths(tmp_path, NULL);
   if (!list)
   {
      printf("[FAIL] Unfiltered AppleDouble archive produced no file list\n");
      failures++;
   }
   else if (list->size != 1
         || strcmp(list->names, rom_name) != 0)
   {
      const char *selected = list->size ? list->names : "<empty>";
      printf("[FAIL] Unfiltered AppleDouble archive selected \"%s\" instead of \"%s\"\n",
            selected, rom_name);
      failures++;
   }
   if (list)
      free(list);
   list = NULL;

   if (!file_archive_compressed_read(member_path, &read_buf, NULL, &read_len)
         || read_len != (int64_t)strlen(rom_payload)
         || memcmp(read_buf, rom_payload, (size_t)read_len) != 0)
   {
      printf("[FAIL] compressed read did not select exact ZIP member\n");
      failures++;
   }

   snprintf(archive_path, sizeof(archive_path), "%s", member_path);
   src = file_archive_entry_source_open(archive_path, &source_size);
   if (!src || source_size != (int64_t)strlen(rom_payload))
   {
      printf("[FAIL] entry source did not open exact ZIP member\n");
      failures++;
   }
   else
   {
      const uint8_t *view = file_archive_entry_source_view(src);
      if (view && memcmp(view, rom_payload, (size_t)source_size))
      {
         printf("[FAIL] mapped ZIP view differs from stored member\n");
         failures++;
      }
      if (view)
         printf("[SUCCESS] borrowed mapped ZIP member\n");
      source_read = file_archive_entry_source_read(src,
            source_bytes, sizeof(source_bytes));
      if (source_read != (int64_t)strlen(rom_payload)
            || memcmp(source_bytes, rom_payload, (size_t)source_read) != 0)
      {
         printf("[FAIL] entry source did not read exact ZIP member\n");
         failures++;
      }
   }

   if (failures == failures_before)
      printf("[SUCCESS] AppleDouble metadata ignored during ZIP member selection\n");

   if (src)
      file_archive_entry_source_close(src);
   if (read_buf)
      free(read_buf);
   remove(tmp_path);
}

/* Look up the same member after replacing its archive in place. The
 * second '#' belongs to the member, and the shorter prefix is absent. */
static void test_member_replacement(void)
{
   const char *path = "rarch_replace.zip";
   const char *member = "rarch_replace.zip#art/a#1.jpg";
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      uint8_t bytes[256], value = (uint8_t)(pass + 1), got = 0;
      uint32_t crc = encoding_crc32(0, &value, 1);
      size_t cd = write_stored_lfh(bytes, "art/a#1.jpg", &value, 1, crc);
      size_t len = cd + write_stored_cfh(bytes + cd, "art/a#1.jpg", 1, crc, 0);
      int64_t size = 0;
      void *buf = NULL;
      file_archive_entry_source_t *src;
      len += write_eocd(bytes + len, 1, (uint32_t)(len - cd), (uint32_t)cd);
      write_file(path, bytes, len);

      src = file_archive_entry_source_open("rarch_replace.zip#art/a", &size);
      if (src)
      {
         printf("[FAIL] entry source matched a member prefix\n");
         failures++;
         file_archive_entry_source_close(src);
      }
      src = file_archive_entry_source_open(member, &size);
      if (!src || size != 1 || file_archive_entry_source_read(src, &got, 1) != 1
            || got != value || !file_archive_compressed_read(member, &buf, NULL, &size)
            || size != 1 || !buf || *(uint8_t*)buf != value)
      {
         printf("[FAIL] replaced ZIP member on pass %u\n", pass);
         failures++;
      }
      if (src)
         file_archive_entry_source_close(src);
      free(buf);
   }
   remove(path);
}

static void test_init_failure_cleanup(void)
{
   uint8_t buf[22];
   int failures_before = failures;
   bool returnerr = true;
   const char *tmp_path = "rarch_zip_regression_test.zip";
   file_archive_transfer_t state;
   struct archive_extract_userdata userdata;

   memset(buf, 0, sizeof(buf));
   write_eocd(buf, 0, 20, 20);
   write_file(tmp_path, buf, sizeof(buf));

   memset(&state, 0, sizeof(state));
   memset(&userdata, 0, sizeof(userdata));
   state.type        = ARCHIVE_TRANSFER_INIT;
   userdata.transfer = &state;

   if (file_archive_parse_file_iterate(&state, &returnerr,
            tmp_path, NULL, NULL, &userdata) != -1
         || returnerr
         || state.type != ARCHIVE_TRANSFER_DEINIT_ERROR
         || state.archive_file
         || state.context
         || userdata.transfer)
   {
      printf("[FAIL] archive init failure did not clean up immediately\n");
      failures++;
   }
#ifdef VFS_HAVE_FILE_MAPPING
   if (state.archive_mmap_data)
   {
      printf("[FAIL] archive init failure retained the mapping\n");
      failures++;
   }
#endif

   if (state.archive_file)
      file_archive_parse_file_iterate_stop(&state);

   memset(&state, 0, sizeof(state));
   state.type = ARCHIVE_TRANSFER_INIT;

   if (file_archive_parse_file_iterate(&state, NULL,
            tmp_path, NULL, NULL, NULL) != -1
         || state.archive_file
         || state.context)
   {
      printf("[FAIL] archive init cleanup requires an error-result pointer\n");
      failures++;
   }

   if (state.archive_file)
      file_archive_parse_file_iterate_stop(&state);

   remove(tmp_path);

   if (failures == failures_before)
      printf("[SUCCESS] archive init failure cleaned up immediately\n");
}

/* file_archive_get_file_crc32_and_size() used to loop with no way out.
 * Its iterate call is guarded on the transfer still being in ITERATE,
 * but nothing broke once it left that state, and the name tests then
 * re-read a current_file_path that could no longer change - so asking
 * for a member the archive does not hold spun at full CPU forever.
 *
 * An archive that fails to open produces an empty walk and lands in
 * exactly the same place, which is how it was found: a directory of
 * 7z files stopped a scan dead rather than being skipped.
 *
 * A regression here does not fail this test so much as hang it. That
 * is deliberate - there is no portable way to bound the call from
 * inside - and a stuck test is a visible failure either way. */
static void test_missing_member_terminates(void)
{
   const char *tmp_path = "rarch_zip_regression_test.zip";
   uint8_t     buf[512];
   size_t      len = 0;
   char        member[256];
   uint64_t    size = 12345;
   uint32_t    crc;

   /* One stored entry named "present.bin", built the same way as the
    * cases above. */
   len += write_minimal_lfh(buf + len, "present.bin");
   len += write_eocd(buf + len, 1, 0, (uint32_t)len);

   write_file(tmp_path, buf, len);

   snprintf(member, sizeof(member), "%s#absent.bin", tmp_path);
   crc = file_archive_get_file_crc32_and_size(member, &size);
   remove(tmp_path);

   if (crc != 0 || size != 0)
   {
      printf("FAIL  missing member reported crc=%08X size=%llu, "
             "expected nothing\n", crc, (unsigned long long)size);
      failures++;
   }
   else
      printf("ok    missing member returns nothing rather than hanging\n");
}

/* path_get_archive_delim() recognises every archive extension the tree
 * knows, but a backend exists only for the codecs compiled in.  This
 * build carries HAVE_COMPRESSION alone, so '.7z' and '.zst' members
 * reach file_archive_compressed_read() with no backend behind them and
 * must be reported as read failures. */
static void test_missing_backend_reports_failure(void)
{
   static const char *cases[] = { "backendless.7z", "backendless.zst" };
   char tmp_path[1024];
   char member[1088];
   uint8_t buf[512];
   size_t len;
   size_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      void *read_buf  = NULL;
      int64_t read_len = -1;
      int ret;

      /* Contents are irrelevant: the lookup fails before any read. */
      len = 0;
      len += write_minimal_lfh(buf + len, "member.bin");
      len += write_eocd(buf + len, 1, 0, (uint32_t)len);

      snprintf(tmp_path, sizeof(tmp_path), "%s", cases[i]);
      write_file(tmp_path, buf, len);

      snprintf(member, sizeof(member), "%s#member.bin", tmp_path);
      ret = file_archive_compressed_read(member, &read_buf, NULL, &read_len);
      remove(tmp_path);
      free(read_buf);

      if (ret != 0 || read_len != 0)
      {
         printf("FAIL  \"%s\" without a backend returned ret=%d len=%lld, "
                "expected a clean failure\n", cases[i], ret,
                (long long)read_len);
         failures++;
      }
      else
         printf("ok    \"%s\" without a backend fails instead of "
                "dereferencing NULL\n", cases[i]);
   }
}

/* Members of different methods extracted through one transfer, which
 * keeps its inflate stream and read buffer from member to member: a
 * DEFLATE member spanning several 128 KiB input slices is followed by
 * small DEFLATE and STORED ones, and every member must come out
 * byte-exact.  Run again with every recorded CRC wrong, every member
 * must be refused and none written.  Run again through a VFS that
 * lends the first members in place: they are inflated from what it
 * lends, the large one through an entry source too, rather than read,
 * and the rest are read. */
#define SEQ_MEMBERS 7
#ifdef HAVE_RZSTD
#define SEQ_ZSTD    93
#else
#define SEQ_ZSTD    0
#endif

typedef struct
{
   uint8_t *data;
   uint8_t *packed;
   uint32_t size;
   uint32_t csize;
   uint32_t crc;
   unsigned method;
} seq_member_t;

static bool seq_deflate(seq_member_t *m)
{
   size_t bound = m->size + m->size / 8 + 1024;
   size_t done  = 0;
   void *z      = rdeflate_new(6, -15);

   if (!z || !(m->packed = (uint8_t*)malloc(bound)))
   {
      rdeflate_free(z);
      return false;
   }
   rdeflate_set_in(z, m->data, m->size);
   rdeflate_set_out(z, m->packed, bound);
   rdeflate_finish(z);
   for (;;)
   {
      size_t rd = 0, wr = 0;
      int st    = rdeflate_process(z, &rd, &wr);
      done     += wr;
      if (st == RDEFLATE_PROCESS_END)
         break;
      if (st == RDEFLATE_PROCESS_ERROR || (rd == 0 && wr == 0))
      {
         rdeflate_free(z);
         return false;
      }
   }
   rdeflate_free(z);
   m->csize = (uint32_t)done;
   return true;
}

#ifdef HAVE_RZSTD
static bool seq_zstd(seq_member_t *m)
{
   size_t bound = rzstd_compress_bound(m->size);
   size_t wrote = 0;
   if (     !(m->packed = (uint8_t*)malloc(bound))
         || rzstd_encode(m->packed, bound, m->data, m->size, 3, &wrote)
            != RZSTD_PROCESS_END)
      return false;
   m->csize = (uint32_t)wrote;
   return true;
}
#endif

static int seq_extract_cb(const char *name, const char *valid_exts,
      const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t checksum, struct archive_extract_userdata *userdata)
{
   char out[64];
   unsigned *n = (unsigned*)userdata->cb_data;

   snprintf(out, sizeof(out), "rarch_zip_seq_out_%s", name);
   if (file_archive_perform_mode(out, valid_exts, cdata, cmode,
            csize, size, checksum, userdata))
      (*n)++;
   return 1;
}

static void member_sequence(bool corrupt, bool lend)
{
   static const unsigned methods[SEQ_MEMBERS] = { 8, 0, 8, SEQ_ZSTD, 8, 0, 8 };
   static const uint32_t sizes[SEQ_MEMBERS]   =
      { 3000, 777, 512 * 1024, 20000, 5000, 777, 1 };
   const char *tmp_path = "rarch_zip_seq_test.zip";
   seq_member_t m[SEQ_MEMBERS];
   struct archive_extract_userdata userdata;
   file_archive_transfer_t state;
   uint32_t offsets[SEQ_MEMBERS];
   uint32_t lcg      = 1;
   uint8_t *buf      = NULL;
   size_t len        = 0;
   size_t cap        = 0;
   size_t cd_start;
   unsigned extracted = 0;
   unsigned i;
   bool ok           = true;
   bool returnerr    = true;

   memset(m, 0, sizeof(m));

   for (i = 0; i < SEQ_MEMBERS; i++)
   {
      uint32_t j;
      m[i].size   = sizes[i];
      m[i].method = methods[i];
      m[i].data   = (uint8_t*)malloc(m[i].size);
      /* Text-like for the small members, noise for the large one so
       * its compressed size spans several input slices. */
      for (j = 0; j < m[i].size; j++)
      {
         lcg = lcg * 1103515245u + 12345u;
         m[i].data[j] = (m[i].size > 65536)
            ? (uint8_t)(lcg >> 16)
            : (uint8_t)('a' + ((lcg >> 16) % 7) + i);
      }
      m[i].crc = encoding_crc32(0, m[i].data, m[i].size);
      if (corrupt)
         m[i].crc ^= 1;
      if (m[i].method == 8)
      {
         if (!seq_deflate(&m[i]))
            ok = false;
      }
#ifdef HAVE_RZSTD
      else if (m[i].method == SEQ_ZSTD)
      {
         if (!seq_zstd(&m[i]))
            ok = false;
      }
#endif
      else
         m[i].csize = m[i].size;
      cap += 30 + 46 + 2 * 16 + m[i].csize;
   }
   cap += 22;

   if (ok && m[2].csize <= 2 * 128 * 1024)
   {
      printf("FAIL  member sequence fixture: large member too small\n");
      failures++;
      ok = false;
   }

   if (ok && (buf = (uint8_t*)malloc(cap)))
   {
      char name[16];

      for (i = 0; i < SEQ_MEMBERS; i++)
      {
         size_t nl;
         snprintf(name, sizeof(name), "m%u.bin", i);
         nl         = strlen(name);
         offsets[i] = (uint32_t)len;
         put_u32(buf + len + 0,  LFH_SIG);
         put_u16(buf + len + 4,  20);
         put_u16(buf + len + 6,  0);
         put_u16(buf + len + 8,  (uint16_t)m[i].method);
         put_u16(buf + len + 10, 0);
         put_u16(buf + len + 12, 0);
         put_u32(buf + len + 14, m[i].crc);
         put_u32(buf + len + 18, m[i].csize);
         put_u32(buf + len + 22, m[i].size);
         put_u16(buf + len + 26, (uint16_t)nl);
         put_u16(buf + len + 28, 0);
         memcpy(buf + len + 30, name, nl);
         memcpy(buf + len + 30 + nl,
               m[i].packed ? m[i].packed : m[i].data, m[i].csize);
         len += 30 + nl + m[i].csize;
      }

      cd_start = len;
      for (i = 0; i < SEQ_MEMBERS; i++)
      {
         size_t nl;
         snprintf(name, sizeof(name), "m%u.bin", i);
         nl = strlen(name);
         len += write_stored_cfh(buf + len, name, m[i].size, m[i].crc,
               offsets[i]);
         /* write_stored_cfh writes method 0 and csize == size. */
         put_u16(buf + len - 46 - nl + 10, (uint16_t)m[i].method);
         put_u32(buf + len - 46 - nl + 20, m[i].csize);
      }
      len += write_eocd(buf + len, SEQ_MEMBERS,
            (uint32_t)(len - cd_start), (uint32_t)cd_start);

      write_file(tmp_path, buf, len);

      memset(&state, 0, sizeof(state));
      memset(&userdata, 0, sizeof(userdata));
      state.type       = ARCHIVE_TRANSFER_INIT;
      userdata.cb_data = &extracted;

      /* End the view inside a stored member so its remaining bytes
       * must come from the read fallback. */
      if (lend)
         lend_vfs(buf, (int64_t)offsets[6] - 123);

      while (file_archive_parse_file_iterate(&state, &returnerr, tmp_path,
               NULL, seq_extract_cb, &userdata) == 0) { }

      if (lend)
      {
         uint64_t iterate_read = lend_read;
         char     member[64];
         file_archive_entry_source_t *src;
         int64_t  usize = 0;
         uint8_t *got   = (uint8_t*)malloc(m[2].size);
         int64_t  done  = 0;


         /* the headers in the lent part are read, the members not */
         if (iterate_read > len - offsets[6] + 123 + 4096)
         {
            printf("FAIL  lent members: %llu octets read, not lent\n",
                  (unsigned long long)iterate_read);
            ok = false;
         }

         snprintf(member, sizeof(member), "%s#m2.bin", tmp_path);
         lend_read = 0;
         if (!got || !(src = file_archive_entry_source_open(member, &usize))
               || usize != (int64_t)m[2].size)
            ok = false;
         else
         {
            for (;;)
            {
               int64_t n = file_archive_entry_source_read(src,
                     got + done, 4096);
               if (n <= 0)
                  break;
               done += n;
            }
            file_archive_entry_source_close(src);
            if (done != (int64_t)m[2].size || memcmp(got, m[2].data, m[2].size))
            {
               printf("FAIL  lent entry source: %lld of %u octets right\n",
                     (long long)done, m[2].size);
               ok = false;
            }
            else if (lend_read >= m[2].csize)
            {
               printf("FAIL  lent entry source: %llu octets read, not lent\n",
                     (unsigned long long)lend_read);
               ok = false;
            }
         }
         /* Refuse every loan. Even with 251-byte reads, the member
          * only needs its initial seek. */
         lend_len = 0;
         done = 0;
         if (got && (src = file_archive_entry_source_open(member, &usize)))
         {
            int64_t n;
            lend_seeks = 0;
            while ((n = file_archive_entry_source_read(src, got + done, 4096)) > 0)
               done += n;
            if (lend_seeks > 1 || done != (int64_t)m[2].size
                  || memcmp(got, m[2].data, m[2].size))
            {
               printf("FAIL  short entry reads: %u seeks\n", lend_seeks);
               ok = false;
            }
            file_archive_entry_source_close(src);
         }
         else
            ok = false;
         free(got);
         lend_vfs(NULL, 0);
      }

      /* every member through an entry source, as content loads it; a
       * member decoded whole is checked against its CRC there too */
      if (!lend)
         for (i = 0; i < SEQ_MEMBERS; i++)
         {
            char     member[64];
            int64_t  usize = 0, done = 0, got_n;
            uint8_t *got   = (uint8_t*)malloc(m[i].size + 1);
            file_archive_entry_source_t *src;
            snprintf(member, sizeof(member), "%s#m%u.bin", tmp_path, i);
            if (!(src = file_archive_entry_source_open(member, &usize))
                  || usize != (int64_t)m[i].size)
            {
               printf("FAIL  member sequence: m%u.bin (method %u) opens no "
                      "entry source\n", i, m[i].method);
               ok = false;
            }
            else
            {
               while ((got_n = file_archive_entry_source_read(src,
                           got + done, 4096)) > 0)
                  done += got_n;
               if (corrupt && m[i].method == SEQ_ZSTD && SEQ_ZSTD && got_n >= 0)
               {
                  printf("FAIL  member sequence: m%u.bin (method %u) read "
                         "through an entry source despite a wrong CRC\n",
                         i, m[i].method);
                  ok = false;
               }
               else if (!corrupt && (done != (int64_t)m[i].size
                        || memcmp(got, m[i].data, m[i].size)))
               {
                  printf("FAIL  member sequence: m%u.bin (method %u) differs "
                         "through an entry source\n", i, m[i].method);
                  ok = false;
               }
            }
            if (src)
               file_archive_entry_source_close(src);
            free(got);
         }

      /* read whole, a member failing its CRC is no member, not an
       * empty one */
      if (corrupt)
         for (i = 0; i < SEQ_MEMBERS; i++)
         {
            char    member[64];
            void   *got = NULL;
            int64_t got_len = -1;
            snprintf(member, sizeof(member), "%s#m%u.bin", tmp_path, i);
            if (file_archive_compressed_read(member, &got, NULL, &got_len))
            {
               printf("FAIL  member sequence: m%u.bin (method %u) read "
                      "whole despite a wrong CRC, %lld octets\n", i,
                      m[i].method, (long long)got_len);
               ok = false;
            }
            free(got);
         }

      /* read to a file, as for a core that wants a path: written as it
       * is decoded, a stored member from where it lies, and with a
       * wrong CRC not written at all */
      for (i = 0; i < SEQ_MEMBERS; i++)
      {
         char    member[64];
         void   *got     = NULL;
         int64_t got_len = 0;
         int64_t rd;
         snprintf(member, sizeof(member), "%s#m%u.bin", tmp_path, i);
         remove("rarch_zip_seq_file.bin");
         rd = file_archive_compressed_read(member, NULL,
               "rarch_zip_seq_file.bin", &got_len);
         if (corrupt)
         {
            if (rd || path_is_valid("rarch_zip_seq_file.bin"))
            {
               printf("FAIL  member sequence: m%u.bin (method %u) read to "
                      "a file despite a wrong CRC\n", i, m[i].method);
               ok = false;
            }
         }
         else if (!rd || !filestream_read_file("rarch_zip_seq_file.bin",
                  &got, &got_len) || got_len != (int64_t)m[i].size
               || memcmp(got, m[i].data, m[i].size))
         {
            printf("FAIL  member sequence: m%u.bin (method %u) differs "
                   "read to a file\n", i, m[i].method);
            ok = false;
         }
         free(got);
         remove("rarch_zip_seq_file.bin");
      }

      remove(tmp_path);

      if (extracted != (corrupt ? 0 : SEQ_MEMBERS))
         ok = false;


      for (i = 0; i < SEQ_MEMBERS; i++)
      {
         char out[64];
         void *got      = NULL;
         int64_t gotlen = 0;

         snprintf(out, sizeof(out), "rarch_zip_seq_out_m%u.bin", i);
         if (corrupt)
         {
            if (path_is_valid(out))
            {
               printf("FAIL  member sequence: m%u.bin (method %u) "
                      "written despite a wrong CRC\n", i, m[i].method);
               ok = false;
            }
         }
         else if (!filestream_read_file(out, &got, &gotlen)
               || gotlen != (int64_t)m[i].size
               || memcmp(got, m[i].data, m[i].size))
         {
            printf("FAIL  member sequence: m%u.bin (method %u) differs\n",
                  i, m[i].method);
            ok = false;
         }
         free(got);
         remove(out);
      }
   }
   else
      ok = false;

   free(buf);
   for (i = 0; i < SEQ_MEMBERS; i++)
   {
      free(m[i].data);
      free(m[i].packed);
   }

   if (!ok)
   {
      printf("FAIL  member sequence%s: %u of %u members extracted, "
             "contents as reported above\n",
             corrupt ? " (wrong CRCs)" : "", extracted, SEQ_MEMBERS);
      failures++;
   }
   else if (corrupt)
      printf("ok    members failing their recorded CRC are refused\n");
   else if (lend)
      printf("ok    members are decoded from what the VFS lends\n");
   else
      printf("ok    mixed DEFLATE/STORED members extract intact through "
             "one transfer\n");
}

static void test_member_sequence_reuse(void)
{
   member_sequence(false, false);
}

static void test_member_crc_mismatch(void)
{
   member_sequence(true, false);
}

static void test_member_lent(void)
{
   member_sequence(false, true);
}

/* An entry source is opened only for a member that lies inside the
 * archive: a central directory claiming more than the archive holds -
 * a stored member longer than the file, a deflated one whose packed
 * size runs past it, a header offset past it - is refused at open,
 * not read from where the mapping ends. */
static void test_entry_source_bounds(void)
{
   static const char payload[] = "short member";
   const char *tmp_path = "rarch_zip_bounds_test.zip";
   unsigned    c;
   for (c = 0; c < 4; c++)
   {
      uint8_t  buf[512];
      size_t   len = 0, cd;
      int64_t  usize = 0;
      char     member[64];
      file_archive_entry_source_t *src;

      len += write_stored_lfh(buf, "m.bin", (const uint8_t*)payload,
            sizeof(payload) - 1, encoding_crc32(0, (const uint8_t*)payload,
               sizeof(payload) - 1));
      cd   = len;
      len += write_stored_cfh(buf + len, "m.bin", sizeof(payload) - 1,
            encoding_crc32(0, (const uint8_t*)payload, sizeof(payload) - 1), 0);
      switch (c)
      {
         case 1:   /* stored, and longer than the archive */
            put_u32(buf + cd + 20, 1u << 20);
            put_u32(buf + cd + 24, 1u << 20);
            break;
         case 2:   /* deflated, packed past the end */
            put_u16(buf + cd + 10, 8);
            put_u32(buf + cd + 20, 1u << 20);
            put_u32(buf + cd + 24, 64);
            break;
         case 3:   /* its header past the end */
            put_u32(buf + cd + 42, 1u << 20);
            break;
         default:  /* as it is: opens */
            break;
      }
      len += write_eocd(buf + len, 1, (uint32_t)(len - cd), (uint32_t)cd);
      write_file(tmp_path, buf, len);
      snprintf(member, sizeof(member), "%s#m.bin", tmp_path);
      src = file_archive_entry_source_open(member, &usize);
      if (c == 0 ? !src || usize != (int64_t)sizeof(payload) - 1 : src != NULL)
      {
         printf("[FAIL] entry source bounds, case %u: %s\n", c,
               src ? "opened" : "refused");
         failures++;
      }
      if (src)
         file_archive_entry_source_close(src);
      remove(tmp_path);
   }
   printf("[SUCCESS] entry sources open only for members inside the archive\n");
}

/* TorrentZip ends a zip with the comment TORRENTZIPPED- and a CRC; the
 * reader says so whether the end record is read or mapped. */
static void tz_check(const char *label, const char *comment, bool lend,
      bool want)
{
   static const uint8_t payload[4] = { 1, 2, 3, 4 };
   uint8_t      buf[256];
   const char  *tmp_path  = "rarch_zip_tz_test.zip";
   uint32_t     crc       = encoding_crc32(0, payload, sizeof(payload));
   size_t       clen      = comment ? strlen(comment) : 0;
   size_t       len, cd_start;
   bool         returnerr = true;
   file_archive_transfer_t         *state    = (file_archive_transfer_t*)
      calloc(1, sizeof(*state));
   struct archive_extract_userdata *userdata =
      (struct archive_extract_userdata*)calloc(1, sizeof(*userdata));

   if (!state || !userdata)
      abort();

   len       = write_stored_lfh(buf, "a.bin", payload, sizeof(payload), crc);
   cd_start  = len;
   len      += write_stored_cfh(buf + len, "a.bin", sizeof(payload), crc, 0);
   len      += write_eocd(buf + len, 1, (uint32_t)(len - cd_start),
         (uint32_t)cd_start);
   put_u16(buf + len - 2, (uint16_t)clen);
   if (clen)
      memcpy(buf + len, comment, clen);
   len      += clen;
   write_file(tmp_path, buf, len);
   if (lend)
      lend_vfs(buf, (int64_t)len);

   state->type = ARCHIVE_TRANSFER_INIT;
   file_archive_parse_file_iterate(state, &returnerr, tmp_path, NULL,
         NULL, userdata);
   if (state->type != ARCHIVE_TRANSFER_ITERATE || state->torrentzip != want)
   {
      printf("[FAIL] %s: torrentzip %d, want %d\n", label,
            (int)state->torrentzip, (int)want);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", label);
   file_archive_parse_file_iterate_stop(state);
   if (lend)
      lend_vfs(NULL, 0);
   remove(tmp_path);
   free(state);
   free(userdata);
}

static void test_torrentzip_comment(void)
{
   tz_check("TorrentZip comment, read", "TORRENTZIPPED-5C56B2DD",
         false, true);
   tz_check("other comment, read", "RVZSTD-250F05A8", false, false);
   tz_check("long TorrentZip comment, read", "TORRENTZIPPED-5C56B2DD0",
         false, false);
   tz_check("22-byte other comment, read", "TORRENTZIPPXD-5C56B2DD",
         false, false);
   tz_check("no comment, read", NULL, false, false);
#ifdef VFS_HAVE_FILE_MAPPING
   tz_check("TorrentZip comment, mapped", "TORRENTZIPPED-5C56B2DD",
         true, true);
   tz_check("other comment, mapped", "RVZSTD-250F05A8", true, false);
   tz_check("long TorrentZip comment, mapped", "TORRENTZIPPED-5C56B2DD0",
         true, false);
   tz_check("22-byte other comment, mapped", "TORRENTZIPPXD-5C56B2DD",
         true, false);
#endif
}

/* A transfer the zip reader last opened a TorrentZip with says no such
 * thing of the next archive, whichever backend opens it. */
static void test_torrentzip_not_carried(void)
{
   bool returnerr = false;
   file_archive_transfer_t *state =
      (file_archive_transfer_t*)calloc(1, sizeof(*state));
   struct archive_extract_userdata *userdata =
      (struct archive_extract_userdata*)calloc(1, sizeof(*userdata));

   if (!state || !userdata)
      abort();
   write_file("tz_carried.7z", (const uint8_t*)"7z", 2);
   state->torrentzip = true;
   state->type       = ARCHIVE_TRANSFER_INIT;
   file_archive_parse_file_iterate(state, &returnerr, "tz_carried.7z",
         NULL, NULL, userdata);
   if (state->torrentzip)
   {
      printf("[FAIL] TorrentZip flag carried over to the next archive\n");
      failures++;
   }
   else
      printf("[SUCCESS] TorrentZip flag not carried over\n");
   file_archive_parse_file_iterate_stop(state);
   remove("tz_carried.7z");
   free(state);
   free(userdata);
}

#ifdef __linux__
/* No file can be made beside the one a member replaces, and the new
 * contents do not fit: what was there stays. */
static void test_full_disk_keeps_old_file(void)
{
   static uint8_t data[6000], bytes[6500], was[3000];
   const char *path = "rarch_zip_full_test.zip";
   const char *out  = "rarch_zip_seq_out_full";
   unsigned pass;
   signal(SIGXFSZ, SIG_IGN);
   memset(data, 'n', sizeof(data));
   memset(was, 'o', sizeof(was));
   mkdir("rarch_zip_seq_out_full.tmp", 0777);
   for (pass = 0; pass < 3; pass++)
   {
      /* An old file it does not fit over, none, and one it does */
      bool there = pass != 1;
      bool fits  = pass == 2;
      struct archive_extract_userdata userdata;
      file_archive_transfer_t state;
      struct rlimit old, now;
      uint32_t crc     = encoding_crc32(0, data, sizeof(data));
      size_t cd        = write_stored_lfh(bytes, "full", data, sizeof(data), crc);
      size_t len       = cd + write_stored_cfh(bytes + cd, "full", sizeof(data), crc, 0);
      unsigned n       = 0;
      bool returnerr   = true;
      void *buf        = NULL;
      int64_t size     = 0;
      bool ok;
      len             += write_eocd(bytes + len, 1, (uint32_t)(len - cd), (uint32_t)cd);
      write_file(path, bytes, len);
      remove(out);
      if (there)
         write_file(out, was, sizeof(was));
      memset(&state, 0, sizeof(state));
      memset(&userdata, 0, sizeof(userdata));
      state.type        = ARCHIVE_TRANSFER_INIT;
      userdata.transfer = &state;
      userdata.cb_data  = &n;
      getrlimit(RLIMIT_FSIZE, &old);
      now               = old;
      now.rlim_cur      = fits ? old.rlim_cur : 4096;
      setrlimit(RLIMIT_FSIZE, &now);
      while (!file_archive_parse_file_iterate(&state, &returnerr, path,
               NULL, seq_extract_cb, &userdata));
      setrlimit(RLIMIT_FSIZE, &old);
      ok = n == (unsigned)fits && filestream_exists(out) == there;
      if (there)
         ok = ok && filestream_read_file(out, &buf, &size)
            && size == (int64_t)(fits ? sizeof(data) : sizeof(was))
            && !memcmp(buf, fits ? data : was, (size_t)size);
      free(buf);
      printf("[%s] full disk, extraction %u\n", ok ? "SUCCESS" : "FAIL", pass);
      if (!ok)
         failures++;
   }
   remove(out);
   remove(path);
   rmdir("rarch_zip_seq_out_full.tmp");
}
#endif

int main(void)
{
   test_truncated_entry();
   test_oversize_namelength();
   test_empty_filename();
   test_combined_offset_size_overflow();
   test_directory_size_overflow();
   test_appledouble_exact_member_selection();
   test_member_replacement();
   test_init_failure_cleanup();
   test_missing_member_terminates();
   test_missing_backend_reports_failure();
   test_member_sequence_reuse();
   test_member_crc_mismatch();
   test_member_lent();
   test_entry_source_bounds();
   test_torrentzip_comment();
   test_torrentzip_not_carried();
#ifdef __linux__
   test_full_disk_keeps_old_file();
#endif

   if (failures)
   {
      printf("\n%d test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll archive-zip regression tests passed.\n");
   return 0;
}
