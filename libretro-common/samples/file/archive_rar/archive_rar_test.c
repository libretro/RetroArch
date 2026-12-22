/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (archive_rar_test.c).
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

/* RAR archives through the archive layer, as the frontend reaches them:
 * a .rar path is an archive (the file browser's Open Archive / Load
 * Archive), "x.rar#member" names a member, the layer picks the RAR
 * backend, lists the members it can unpack, reads one into memory or
 * out to a file, and gives its CRC-32, computed where the archive has
 * none. The archives are the reader's own, in
 * ../../formats/rrar/archives. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/archive_file.h>
#include <file/file_path.h>
#include <encodings/crc32.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#include <libretro.h>
#include <string/stdstring.h>

static unsigned failures = 0;

static void fail(const char *what, const char *detail)
{
   fprintf(stderr, "FAIL %s: %s\n", what, detail ? detail : "");
   failures++;
}

static void archive_path(char *s, size_t len, const char *dir,
      const char *archive, const char *member)
{
   strlcpy(s, dir, len);
   strlcat(s, "/", len);
   strlcat(s, archive, len);
   if (member)
   {
      strlcat(s, "#", len);
      strlcat(s, member, len);
   }
}

static void check_borrowed_name(const char *dir)
{
   char path[2048];
   struct archive_extract_userdata userdata;
   file_archive_transfer_t state;
   bool returnerr = false;
   memset(&state, 0, sizeof(state));
   memset(&userdata, 0, sizeof(userdata));
   archive_path(path, sizeof(path), dir, "rar5_compressed.rar", NULL);
   state.type        = ARCHIVE_TRANSFER_INIT;
   state.borrow_name = true;
   file_archive_parse_file_iterate(&state, &returnerr, path, NULL,
         NULL, &userdata);
   file_archive_parse_file_iterate(&state, &returnerr, path, NULL,
         NULL, &userdata);
   if (!state.borrowed_name || strcmp(state.borrowed_name, "test.bin")
         || state.borrowed_name_len != strlen("test.bin")
         || userdata.current_file_path[0])
      fail("borrowed member name", path);
   file_archive_parse_file_iterate(&state, &returnerr, path, NULL,
         NULL, &userdata);
   if (state.borrowed_name)
      fail("stale member name", path);
   file_archive_parse_file_iterate_stop(&state);
}

/* A named CRC walk still reports preceding names, but must not
 * unpack their contents to supply a checksum. */
static void check_skipped_crc(const char *dir)
{
   char path[2048];
   struct archive_extract_userdata userdata = {0};
   file_archive_transfer_t state = {0};
   bool returnerr = false;

   archive_path(path, sizeof(path), dir, "rar5_blake2.rar", NULL);
   state.type          = ARCHIVE_TRANSFER_INIT;
   state.crc_target    = "other.txt";
   userdata.crc_wanted = true;
   file_archive_parse_file_iterate(&state, &returnerr, path, NULL,
         NULL, &userdata);
   file_archive_parse_file_iterate(&state, &returnerr, path, NULL,
         NULL, &userdata);
   if (strcmp(userdata.current_file_path, "cebula.txt") || userdata.crc)
      fail("skip unrelated BLAKE2 member CRC", path);
   file_archive_parse_file_iterate_stop(&state);
}

static void check_crc_metadata(const char *dir)
{
   char path[2048];
   char ext[16];
   uint64_t size;
   unsigned entries;

   archive_path(path, sizeof(path), dir, "rar5_blake2.rar", "cebula.txt");
   if (file_archive_get_file_crc32_size_and_ext(path, &size,
            ext, sizeof(ext), &entries) != 0x7e5ec49eu
         || size != 814 || !entries || strcmp(ext, "txt"))
      fail("named member CRC metadata", path);

   archive_path(path, sizeof(path), dir, "compress_best.rar",
         "LibarchiveAddingTest.html");
   if (file_archive_get_file_crc32_size_and_ext(path, &size,
            ext, sizeof(ext), &entries) != 0x5e05a663u
         || size != 20111 || entries < 2 || strcmp(ext, "html"))
      fail("multi-member CRC metadata", path);

   archive_path(path, sizeof(path), dir, "rar5_blake2.rar", "missing.txt");
   if (file_archive_get_file_crc32_size_and_ext(path, &size,
            ext, sizeof(ext), &entries) || size || entries || *ext)
      fail("missing member CRC metadata", path);
}

static void check_paths(void)
{
   const char *p = "roms/set.rar#dir/game.bin";
   const struct file_archive_file_backend *b =
      file_archive_get_file_backend("roms/Set.RAR");

   if (!path_is_compressed_file("roms/set.rar"))
      fail("path_is_compressed_file", "set.rar is not an archive");
   if (!path_is_compressed_file("roms/SET.Rar"))
      fail("path_is_compressed_file", "SET.Rar is not an archive");
   if (path_is_compressed_file("roms/set.rarx"))
      fail("path_is_compressed_file", "set.rarx is an archive");
   if (path_get_archive_delim(p) != p + strlen("roms/set.rar"))
      fail("path_get_archive_delim", p);
   if (!b || b != file_archive_get_rar_file_backend()
         || !string_is_equal(b->ident, "rar"))
      fail("file_archive_get_file_backend", "not the RAR backend");
}

static bool list_has(const struct file_archive_paths *list, const char *name)
{
   const char *member;
   size_t i;
   for (i = 0, member = list ? list->names : NULL; list && i < list->size;
        i++, member += strlen(member) + 1)
      if (string_is_equal(member, name))
         return true;
   return false;
}

static void check_list(const char *dir)
{
   char path[2048];
   struct file_archive_paths *list;

   archive_path(path, sizeof(path), dir, "compress_best.rar", NULL);
   if (!(list = file_archive_read_paths(path, NULL)))
      fail("list compress_best.rar", "no list");
   else
   {
      if (     list->size != 4
            || !list_has(list, "LibarchiveAddingTest.html")
            || !list_has(list, "testlink")
            || !list_has(list, "testdir/test.txt")
            || !list_has(list, "testdir/LibarchiveAddingTest.html"))
         fail("list compress_best.rar", "not its four members");
      free(list);
   }

   /* Solid: only the first member stands alone, the rest are passed
    * over rather than listed and then refused. */
   archive_path(path, sizeof(path), dir, "rar5_multiple_files_solid.rar", NULL);
   if (!(list = file_archive_read_paths(path, NULL)))
      fail("list rar5_multiple_files_solid.rar", "no list");
   else
   {
      if (list->size != 1 || !list_has(list, "test1.bin"))
         fail("list rar5_multiple_files_solid.rar", "not its first member alone");
      free(list);
   }
}

static void check_read(const char *dir, const char *archive,
      const char *member, int64_t size, uint32_t crc)
{
   char path[2048];
   void *buf   = NULL;
   int64_t len = 0;

   archive_path(path, sizeof(path), dir, archive, member);
   if (!file_archive_compressed_read(path, &buf, NULL, &len) || !buf)
      fail("read", path);
   else if (len != size)
      fail("read size", path);
   else if (encoding_crc32(0, (const uint8_t*)buf, (size_t)len) != crc)
      fail("read CRC-32", path);
   free(buf);

   if (file_archive_get_file_crc32(path) != crc)
      fail("file_archive_get_file_crc32", path);
}

static void check_extract(const char *dir)
{
   char path[2048];
   const char *out = "archive_rar_test.out";
   void *buf       = NULL;
   int64_t len     = 0;

   filestream_delete(out);
   archive_path(path, sizeof(path), dir, "rar5_stored.rar", "helloworld.txt");
   if (!file_archive_compressed_read(path, NULL, out, &len))
      fail("extract", path);
   else if (!filestream_read_file(out, &buf, &len) || len != 29
         || encoding_crc32(0, (const uint8_t*)buf, (size_t)len) != 0x95a043b4u)
      fail("extracted file", out);
   free(buf);
   filestream_delete(out);
}

static int extract_cb(const char *name, const char *valid_exts,
      const uint8_t *cdata, unsigned cmode, uint64_t csize, uint64_t size,
      uint32_t checksum, struct archive_extract_userdata *userdata)
{
   if (file_archive_perform_mode((const char*)userdata->cb_data, valid_exts,
            cdata, cmode, csize, size, checksum, userdata))
      userdata->found_file = true;
   return 1;
}

/* @archive's member, through a transfer, into @out */
static bool extract_to(const char *archive, const char *out)
{
   struct archive_extract_userdata userdata;
   file_archive_transfer_t state;
   bool returnerr = true;
   memset(&state, 0, sizeof(state));
   memset(&userdata, 0, sizeof(userdata));
   state.type       = ARCHIVE_TRANSFER_INIT;
   userdata.cb_data = (void*)out;
   while (file_archive_parse_file_iterate(&state, &returnerr, archive,
            NULL, extract_cb, &userdata) == 0) { }
   return userdata.found_file;
}

static int64_t RETRO_CALLCONV write_piece(struct retro_vfs_file_handle *f,
      const void *src, uint64_t len)
{
   return retro_vfs_file_write_impl((libretro_vfs_implementation_file*)f,
         src, len > 8191 ? 8191 : len);
}

/* A member bigger than its window and the room around it, extracted to
 * a file: it goes there as it is unpacked, not whole through memory,
 * and comes out right; with a byte of its data changed, no file is
 * left. */
static void check_extract_streamed(const char *dir)
{
   char        path[2048];
   const char *out = "archive_rar_test_big.out";
   const char *bad = "archive_rar_test_bad.rar";
   uint8_t    *chunk = (uint8_t*)malloc(1 << 20);
   void       *arc   = NULL;
   int64_t     len   = 0, got = 0, rd;
   uint32_t    crc   = 0;
   RFILE      *f;

   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info;
   iface.write = write_piece;
   info.iface = &iface;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   filestream_vfs_init(&info);
   archive_path(path, sizeof(path), dir, "ppmd_lzss_conversion.rar", NULL);
   filestream_delete(out);
   if (!extract_to(path, out))
      fail("streamed extract", path);
   info.iface = NULL;
   filestream_vfs_init(&info);
   if ((f = filestream_open(out, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      while ((rd = filestream_read(f, chunk, 1 << 20)) > 0)
      {
         crc  = encoding_crc32(crc, chunk, (size_t)rd);
         got += rd;
      }
      filestream_close(f);
   }
   if (got != 241647978 || crc != 0xf72b4477u)
      fail("streamed extract", out);
   filestream_delete(out);

   if (filestream_read_file(path, &arc, &len) && len > 1000)
   {
      ((uint8_t*)arc)[len / 2] ^= 0x10;
      if (filestream_write_file(bad, arc, len))
      {
         extract_to(bad, out);
         if (path_is_valid(out))
            fail("streamed extract, a byte changed", "file left");
      }
   }
   free(arc);
   free(chunk);
   filestream_delete(out);
   filestream_delete(bad);
}

static void check_refused(const char *dir)
{
   char path[2048];
   void *buf   = NULL;
   int64_t len = 0;
   RFILE *f;
   struct file_archive_paths *list;
   const char *junk = "archive_rar_test_junk.rar";

   archive_path(path, sizeof(path), dir, "rar5_multiple_files_solid.rar", "test2.bin");
   if (file_archive_compressed_read(path, &buf, NULL, &len))
      fail("solid member", "read where it cannot be unpacked alone");
   free(buf);

   /* Named .rar, not a RAR archive. */
   if ((f = filestream_open(junk, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      static const char not_rar[] = "PK\x03\x04 not a rar archive";
      filestream_write(f, not_rar, sizeof(not_rar) - 1);
      filestream_close(f);
   }
   list = file_archive_read_paths(junk, NULL);
   if (list && list->size)
      fail("junk.rar", "listed members");
   free(list);
   filestream_delete(junk);
}

int main(int argc, char *argv[])
{
   const char *dir = argc > 1 ? argv[1] : "../../formats/rrar/archives";

   check_paths();
   check_list(dir);
   check_borrowed_name(dir);
   check_skipped_crc(dir);
   check_crc_metadata(dir);
   check_read(dir, "compress_best.rar", "testdir/test.txt", 20, 0xbec8a242u);
   check_read(dir, "compress_best.rar", "LibarchiveAddingTest.html", 20111, 0x5e05a663u);
   check_read(dir, "rar5_compressed.rar", "test.bin", 1200, 0x7cca70cdu);
   check_read(dir, "rar5_arm.rar", "elf-Linux-ARMv7-ls", 90808, 0x886f91ebu);
   check_read(dir, "filter.rar", "bsdcat.exe", 204288, 0x4db10349u);
   /* BLAKE2 in place of a CRC: the CRC is had by unpacking */
   check_read(dir, "rar5_blake2.rar", "cebula.txt", 814, 0x7e5ec49eu);
   check_extract(dir);
   check_extract_streamed(dir);
   check_refused(dir);

   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("PASS archive_rar_test\n");
   return 0;
}
