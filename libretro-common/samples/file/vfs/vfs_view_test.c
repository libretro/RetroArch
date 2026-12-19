/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_view_test.c).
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

/* filestream_view(), a read that lends instead of copying: what it
 * lends is the file's, at the position, and the position moves past
 * it exactly as a read of as many octets would; -1 lends nothing and
 * moves nothing. Lent from the lookahead gets/getc fill, from a
 * mapping, and from a frontend VFS's mapping. sha1_calculate(), which
 * hashes through it, gives the file's digest either way.
 *
 * Built with MMAP=0 the mapped cases check the fallback instead: no
 * mapping, so nothing lent, and the reads still right. */

/* the shim installs the implementation's own functions as a frontend's */
#define VFS_FRONTEND

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <file/file_path.h>
#include <lrc_hash.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#define FILE_LEN   300000
#define FIXTURE    "vfs_view_fixture.bin"
#define FIXTURE_SHA1 "93AB28A4C60467112AFAD1AB7F7E3FD587812B83"

static int fails;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         fails++; \
      } \
   } while (0)

static uint8_t body[FILE_LEN];

static void make_body(void)
{
   uint32_t i;
   for (i = 0; i < FILE_LEN; i++)
      body[i] = (uint8_t)((i * 2654435761u) >> 11);
}

static bool lent_is(const uint8_t *ptr, int64_t n, size_t at)
{
   return n >= 0 && at + (size_t)n <= FILE_LEN
      && (!n || !memcmp(ptr, body + at, (size_t)n));
}

/* Lends from @f until the end, checking each run against the body
 * from @at, and that the position follows. */
static bool view_to_end(RFILE *f, size_t at, int64_t step)
{
   for (;;)
   {
      const uint8_t *ptr = NULL;
      int64_t        n   = filestream_view(f, step, &ptr);
      if (n < 0 || !lent_is(ptr, n, at) || n > step)
         return false;
      if (!n)
         return at == FILE_LEN;
      at += (size_t)n;
      if (filestream_tell(f) != (int64_t)at)
         return false;
   }
}

static void test_mapped(void)
{
   RFILE         *f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   const uint8_t *ptr = NULL;
   uint8_t        got[16];
   int64_t        n;

   CHECK(f != NULL, "fixture opens with the mapping hint");
   if (!f)
      return;
   if (!filestream_get_mapped_ptr(f, NULL))
   {
      printf("no mapping on this build: checking the fallback\n");
      CHECK(filestream_view(f, 100, &ptr) == -1,
            "nothing mapped, nothing lent");
      CHECK(filestream_tell(f) == 0, "and the position stays put");
      CHECK(filestream_read(f, got, 16) == 16 && !memcmp(got, body, 16),
            "a read after a refused lend reads from the start");
      filestream_close(f);
      return;
   }

   n = filestream_view(f, 100, &ptr);
   CHECK(n == 100 && lent_is(ptr, n, 0), "a lend runs from the start");
   CHECK(filestream_tell(f) == 100, "and moves the position past it");
   CHECK(view_to_end(f, 100, 1 << 20), "lends in place to the end");
   CHECK(filestream_view(f, 10, &ptr) == 0, "the end lends 0");

   CHECK(filestream_seek(f, 5000, RETRO_VFS_SEEK_POSITION_START) == 0,
         "seeks after lending");
   n = filestream_view(f, 7, &ptr);
   CHECK(n == 7 && lent_is(ptr, n, 5000), "a lend after a seek is there");
   CHECK(filestream_read(f, got, 16) == 16 && !memcmp(got, body + 5007, 16),
         "a read after a lend picks up after it");
   n = filestream_view(f, 3, &ptr);
   CHECK(n == 3 && lent_is(ptr, n, 5023), "a lend after a read too");
   filestream_close(f);
}

static void test_unmapped(void)
{
   RFILE         *f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   const uint8_t *ptr = NULL;
   uint8_t        got[64];

   CHECK(f != NULL, "fixture opens without the hint");
   if (!f)
      return;
   CHECK(filestream_seek(f, 1234, RETRO_VFS_SEEK_POSITION_START) == 0,
         "seeks");
   CHECK(filestream_view(f, 64, &ptr) == -1, "an unmapped file lends nothing");
   CHECK(filestream_tell(f) == 1234, "and the position stays put");
   CHECK(filestream_read(f, got, 64) == 64 && !memcmp(got, body + 1234, 64),
         "the read after it reads there");
   CHECK(filestream_view(NULL, 1, &ptr) == -1, "a NULL stream lends nothing");
   CHECK(filestream_view(f, 1, NULL) == -1, "nor without a pointer to fill");
   CHECK(filestream_view(f, -1, &ptr) == -1, "nor a negative length");
   CHECK(filestream_view(f, 0, &ptr) == 0, "a zero length lends 0");
   CHECK(filestream_tell(f) == 1298, "and none of them move the position");
   filestream_close(f);
}

/* gets/getc fill the lookahead; a lend drains it before anything else */
static void test_lookahead(void)
{
   RFILE         *f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   const uint8_t *ptr  = NULL;
   size_t         at   = 1;
   bool           ok   = true;
   uint8_t        got[64];

   CHECK(f != NULL, "fixture opens for the lookahead");
   if (!f)
      return;
   CHECK(filestream_getc(f) == body[0], "getc reads the first octet");
   for (;;)
   {
      int64_t n = filestream_view(f, 4096, &ptr);
      if (n < 0)
         break;
      if (!n || !lent_is(ptr, n, at))
      {
         ok = false;
         break;
      }
      at += (size_t)n;
   }
   CHECK(ok && at > 1, "the lookahead is lent, in order");
   CHECK(filestream_tell(f) == (int64_t)at, "and the position follows it");
   CHECK(filestream_read(f, got, 64) == 64 && !memcmp(got, body + at, 64),
         "a read after the lookahead is drained reads on from there");
   filestream_close(f);
}

/* Output then input needs a positioning call between them; a lend is
 * input. */
static void test_update_stream(void)
{
   static const char *path = "vfs_view_update.bin";
   RFILE         *f;
   const uint8_t *ptr = NULL;
   uint8_t        got[8];

   filestream_write_file(path, body, 4096);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL, "an update stream opens");
   if (!f)
      return;
   CHECK(filestream_write(f, "abcd", 4) == 4, "writes");
   CHECK(filestream_view(f, 8, &ptr) == -1, "an update stream lends nothing");
   CHECK(filestream_read(f, got, 8) == 8 && !memcmp(got, body + 4, 8),
         "the read after write and lend reads after the write");
   filestream_close(f);
   filestream_delete(path);
}

/* A frontend VFS that hands out its mapping through the callback */
static struct retro_vfs_interface shim_iface;
static const uint8_t *shim_map;
static int64_t        shim_map_len;

static const uint8_t *shim_mapped_ptr(void *hfile, int64_t *len)
{
   (void)hfile;
   *len = shim_map_len;
   return shim_map;
}

static unsigned shim_opens;
static unsigned shim_closes;

static int shim_close(libretro_vfs_implementation_file *file)
{
   shim_closes++;
   return retro_vfs_file_close_impl(file);
}

static libretro_vfs_implementation_file *shim_open(const char *path,
      unsigned mode, unsigned hints)
{
   shim_opens++;
   return retro_vfs_file_open_impl(path, mode, hints);
}

static void install_shim_vfs(bool on)
{
   struct retro_vfs_interface_info info;

   memset(&shim_iface, 0, sizeof(shim_iface));
   shim_iface.get_path = retro_vfs_file_get_path_impl;
   shim_iface.open     = shim_open;
   shim_iface.close    = shim_close;
   shim_iface.size     = retro_vfs_file_size_impl;
   shim_iface.tell     = retro_vfs_file_tell_impl;
   shim_iface.seek     = retro_vfs_file_seek_impl;
   shim_iface.read     = retro_vfs_file_read_impl;
   shim_iface.write    = retro_vfs_file_write_impl;
   shim_iface.flush    = retro_vfs_file_flush_impl;
   shim_iface.remove   = retro_vfs_file_remove_impl;
   shim_iface.rename   = retro_vfs_file_rename_impl;
   shim_iface.truncate = retro_vfs_file_truncate_impl;

   info.required_interface_version = on ? FILESTREAM_REQUIRED_VFS_VERSION : 0;
   info.iface                      = on ? &shim_iface : NULL;
   filestream_vfs_init(&info);
   filestream_set_mapped_ptr_cb(on ? shim_mapped_ptr : NULL);
}

static int64_t RETRO_CALLCONV reject_line_seek(struct retro_vfs_file_handle *file,
      int64_t offset, int origin)
{
   (void)file;
   (void)offset;
   (void)origin;
   return -1;
}

static void test_mapped_gets_seek_failure(void)
{
   struct retro_vfs_interface_info info;
   RFILE *f;
   char line[8];
   install_shim_vfs(true);
   shim_iface.seek = reject_line_seek;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface = &shim_iface;
   filestream_vfs_init(&info);
   shim_map = body;
   shim_map_len = FILE_LEN;
   filestream_set_mapped_ptr_cb(shim_mapped_ptr);
   f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(f != NULL, "mapped gets fixture opens");
   if (f)
   {
      CHECK(!filestream_gets(f, line, sizeof(line)) && !line[0]
            && filestream_error(f) && filestream_tell(f) == 0,
            "mapped gets rejects a line when its cursor cannot advance");
      filestream_close(f);
   }
   install_shim_vfs(false);
}

static void test_whole_file_mapping(void)
{
   unsigned i;
   int64_t lengths[] = { FILE_LEN, FILE_LEN - 1, 0 };
   install_shim_vfs(true);
   for (i = 0; i < 3; i++)
   {
      void *buf = NULL;
      RFILE *mapped = NULL;
      int64_t len = 0;
      shim_map     = lengths[i] ? body : NULL;
      shim_map_len = lengths[i];
      shim_opens = shim_closes = 0;
      CHECK(filestream_read_file_or_map(FIXTURE, &buf, &len,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK, &mapped)
            && len == FILE_LEN && buf && !memcmp(buf, body, FILE_LEN),
            "whole file: complete contents with or without a full view");
      CHECK(shim_opens == 1, "whole file: only one open");
      if (!i)
         CHECK(mapped && buf == body, "whole file: complete mapping borrowed");
      else
         CHECK(!mapped && buf && buf != body && !((char*)buf)[FILE_LEN],
               "whole file: fallback owns a terminated copy");
      if (mapped)
      {
         CHECK(!shim_closes && filestream_get_size(mapped) == FILE_LEN,
               "whole file: borrowed mapping keeps the handle open");
         CHECK(filestream_close(mapped) == 0, "whole file: owner closes cleanly");
      }
      else if (buf != body)
         free(buf);
      CHECK(shim_closes == 1, "whole file: exactly one close");
   }
   install_shim_vfs(false);
}

static void test_mapped_gets_prefix(void)
{
   RFILE *f;
   char line[17];

   /* The first 32 fixture bytes include a NUL but no newline. */
   shim_map = body;
   shim_map_len = 7;
   install_shim_vfs(true);
   f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL, "fixture opens for mapped prefix line reads");
   if (f)
   {
      CHECK(filestream_gets(f, line, sizeof(line)) == line
            && !memcmp(line, body, 16) && !line[16]
            && filestream_tell(f) == 16,
            "a line continues beyond a mapped prefix");
      CHECK(filestream_seek(f, 7, RETRO_VFS_SEEK_POSITION_START) == 0
            && filestream_gets(f, line, sizeof(line)) == line
            && !memcmp(line, body + 7, 16) && !line[16]
            && filestream_tell(f) == 23,
            "the end of a mapped prefix is not EOF");
      filestream_close(f);
   }
   install_shim_vfs(false);
}

static void test_frontend_mapping(void)
{
   RFILE         *f;
   const uint8_t *ptr = NULL;
   uint8_t        got[32];
   int64_t        n;

   /* the frontend maps only the first part: lent there, read after */
   shim_map     = body;
   shim_map_len = 70000;
   install_shim_vfs(true);
   f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL, "fixture opens through the frontend VFS");
   if (f)
   {
      filestream_seek(f, 69000, RETRO_VFS_SEEK_POSITION_START);
      n = filestream_view(f, 1 << 20, &ptr);
      CHECK(n == 1000 && ptr == body + 69000,
            "a frontend's mapping is lent, to its end");
      CHECK(filestream_tell(f) == 70000, "and the position follows");
      CHECK(filestream_view(f, 16, &ptr) == -1, "past it nothing is lent");
      CHECK(filestream_read(f, got, 32) == 32
            && !memcmp(got, body + 70000, 32),
            "and the read reads on from there");
      filestream_close(f);
   }

   shim_map = NULL;
   if ((f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      CHECK(filestream_view(f, 16, &ptr) == -1,
            "a frontend VFS without a mapping lends nothing");
      filestream_close(f);
   }
   install_shim_vfs(false);
}

/* A v7 frontend's own mapping, counted */
static int v7_maps;

static const uint8_t *v7_map(struct retro_vfs_file_handle *s, int64_t *len)
{
   v7_maps++;
   return retro_vfs_file_map_impl((libretro_vfs_implementation_file*)s, len);
}

static void install_v7_vfs(unsigned version)
{
   struct retro_vfs_interface_info info;

   install_shim_vfs(true);
   filestream_set_mapped_ptr_cb(NULL);
   shim_iface.map                  = v7_map;
   info.required_interface_version = version;
   info.iface                      = &shim_iface;
   filestream_vfs_init(&info);
}

/* filestream_get_mapped_ptr under a v7 frontend: its mapping of a file
 * opened to be mapped, and nothing for any other stream or from an
 * older frontend */
static void test_frontend_v7_mapping(void)
{
   RFILE         *f;
   const uint8_t *p;
   int64_t        len;

   install_v7_vfs(7);
   v7_maps = 0;
   f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   CHECK(f != NULL, "v7: a mapped open goes through the frontend");
   if (f)
   {
      p = filestream_get_mapped_ptr(f, &len);
#if defined(HAVE_MMAP) || defined(_WIN32)
      CHECK(p && len == FILE_LEN && !memcmp(p, body, FILE_LEN)
            && v7_maps == 1, "v7: the frontend's mapping is handed over");
      CHECK(filestream_get_mapped_ptr(f, &len) == p,
            "v7: and the same one again");
#else
      CHECK(!p && !len, "v7: no mapping without mmap");
#endif
      filestream_close(f);
   }
   v7_maps = 0;
   if ((f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      CHECK(!filestream_get_mapped_ptr(f, &len) && !len && !v7_maps,
            "v7: a stream not opened to be mapped is never mapped");
      filestream_close(f);
   }
   install_v7_vfs(6);
   if ((f = filestream_open(FIXTURE, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS)))
   {
      CHECK(!filestream_get_mapped_ptr(f, &len) && !len && !v7_maps,
            "v6: no mapping, and v7's map is never called");
      filestream_close(f);
   }
   install_shim_vfs(false);
}

static int64_t RETRO_CALLCONV short_read_cb(struct retro_vfs_file_handle *f,
      void *buf, uint64_t len)
{
   uint64_t limit = !strcmp(retro_vfs_file_get_path_impl(f), FIXTURE)
         ? 503 : 127;
   return retro_vfs_file_read_impl(f, buf, len < limit ? len : limit);
}

static int64_t RETRO_CALLCONV short_write_cb(struct retro_vfs_file_handle *f,
      const void *buf, uint64_t len)
{
   return retro_vfs_file_write_impl(f, buf, len < 211 ? len : 211);
}

static int64_t RETRO_CALLCONV failed_read_cb(struct retro_vfs_file_handle *f,
      void *buf, uint64_t len)
{
   (void)f;
   (void)buf;
   (void)len;
   return -1;
}

static unsigned match_tells;
static int64_t RETRO_CALLCONV match_tell(struct retro_vfs_file_handle *f)
{
   match_tells++;
   return retro_vfs_file_tell_impl(f);
}

static unsigned copy_views;
static bool lend_once;
static unsigned declined;
static int64_t RETRO_CALLCONV copy_view_cb(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   int64_t pos = retro_vfs_file_tell_impl(f);
   if (lend_once && copy_views)
   {
      declined++;
      return -1;
   }
   if (lend_once && len > 211)
      len = 211;
   if (pos < 0 || pos > FILE_LEN)
      return -1;
   if (len > (uint64_t)(FILE_LEN - pos))
      len = FILE_LEN - pos;
   if (retro_vfs_file_seek_impl(f, pos + len, RETRO_VFS_SEEK_POSITION_START) < 0)
      return -1;
   copy_views++;
   *ptr = body + pos;
   return (int64_t)len;
}

/* Only the fixture can lend. The other handle returns short reads. */
static int64_t RETRO_CALLCONV compare_view_cb(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   if (strcmp(retro_vfs_file_get_path_impl(f), FIXTURE))
   {
      declined++;
      return -1;
   }
   return copy_view_cb(f, len, ptr);
}

/* After three equal runs, the copy lends a short prefix of the
 * fixture's last run, then switches to reads. */
static int64_t RETRO_CALLCONV paired_view_cb(struct retro_vfs_file_handle *f,
      uint64_t len, const uint8_t **ptr)
{
   int64_t pos = retro_vfs_file_tell_impl(f);
   if (pos == 3 * 4096 && strcmp(retro_vfs_file_get_path_impl(f), FIXTURE))
      return copy_view_cb(f, len > 211 ? 211 : len, ptr);
   if (pos >= 3 * 4096)
      return compare_view_cb(f, len, ptr);
   return copy_view_cb(f, len > 4096 ? 4096 : len, ptr);
}

static unsigned cmp_opens, cmp_closes, cmp_fail_close;
static bool cmp_fail_size;

static struct retro_vfs_file_handle *RETRO_CALLCONV cmp_open(
      const char *path, unsigned mode, unsigned hints)
{
   cmp_opens++;
   if (!strcmp(path, "missing"))
      return NULL;
   return retro_vfs_file_open_impl(path, mode, hints);
}

static int64_t RETRO_CALLCONV cmp_size(struct retro_vfs_file_handle *f)
{
   return cmp_fail_size ? -1 : retro_vfs_file_size_impl(f);
}

static int RETRO_CALLCONV cmp_close(struct retro_vfs_file_handle *f)
{
   int ret = retro_vfs_file_close_impl(f);
   return ++cmp_closes == cmp_fail_close ? -1 : ret;
}

static void test_compare_cleanup(void)
{
   struct retro_vfs_interface_info info;
   install_shim_vfs(true);
   shim_iface.open  = cmp_open;
   shim_iface.size  = cmp_size;
   shim_iface.close = cmp_close;
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface = &shim_iface;
   filestream_vfs_init(&info);

   cmp_opens = cmp_closes = 0;
   cmp_fail_close = 1;
   CHECK(!filestream_exists(NULL) && !filestream_exists("") && !cmp_opens,
         "empty existence probes skip the backend");
   CHECK(!filestream_exists("missing") && cmp_opens == 1 && !cmp_closes,
         "failed existence probe has no handle to close");
   CHECK(filestream_exists(FIXTURE) && cmp_opens == 2 && cmp_closes == 1,
         "successful open establishes existence even if close fails");

   cmp_opens = cmp_closes = cmp_fail_close = 0;
   CHECK(filestream_cmp("missing", FIXTURE) == -1
         && cmp_opens == 1 && !cmp_closes, "missing source skips destination");
   cmp_opens = cmp_closes = 0;
   cmp_fail_size = true;
   CHECK(filestream_cmp(FIXTURE, FIXTURE) == -1
         && cmp_opens == 1 && cmp_closes == 1, "failed source size closes only source");
   cmp_fail_size = false;
   cmp_opens = cmp_closes = 0;
   CHECK(filestream_cmp(FIXTURE, "missing") == -1
         && cmp_opens == 2 && cmp_closes == 1, "missing destination closes source");
   for (cmp_fail_close = 1; cmp_fail_close <= 2; cmp_fail_close++)
   {
      const char *copy = "vfs_view_close_copy.bin";
      cmp_opens = cmp_closes = 0;
      CHECK(filestream_cmp(FIXTURE, FIXTURE) == -1
            && cmp_opens == 2 && cmp_closes == 2, "either close failure prevents equality");
      cmp_opens = cmp_closes = 0;
      CHECK(filestream_copy(FIXTURE, copy) == -1
            && cmp_opens == 2 && cmp_closes == 2,
            "fallback copy closes both handles and reports either failure");
      CHECK(!filestream_exists(copy), "failed copy removes its output");
   }
   install_shim_vfs(false);
}

static unsigned parent_probes;
static unsigned target_probes;
static size_t parent_len;
static const char *copy_target;

static int RETRO_CALLCONV copy_stat(const char *path, int32_t *size)
{
   (void)size;
   if (!strcmp(path, "missing"))
      return RETRO_VFS_STAT_IS_VALID;
   if (!strcmp(path, copy_target))
   {
      target_probes++;
      return 0;
   }
   parent_probes++;
   CHECK(strlen(path) == parent_len && !strncmp(path, copy_target, parent_len),
         "copy probes only the destination parent including the separator");
   return RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY;
}

static void test_copy_parent(void)
{
   static const size_t lengths[] = { 0, 1, 511, 512, 513, 1023, 1024, 1025 };
   char path[1027];
   unsigned i;
   struct retro_vfs_interface_info info;
   install_shim_vfs(true);
   shim_iface.stat = copy_stat;
   info.required_interface_version = PATH_REQUIRED_VFS_VERSION;
   info.iface = &shim_iface;
   path_vfs_init(&info);
   /* Reject the source open after path setup so no target is created. */
   shim_iface.open = cmp_open;
   filestream_vfs_init(&info);
   for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++)
   {
      parent_len = lengths[i];
      if (parent_len + 1 >= PATH_MAX_LENGTH)
         continue;
      memset(path, 'd', parent_len);
      if (parent_len)
         path[parent_len - 1] = '/';
      strcpy(path + parent_len, "x");
      copy_target = path;
      parent_probes = target_probes = 0;
      CHECK(filestream_copy("missing", path) == -1, "copy source refused");
      CHECK(target_probes == 1, "filename is never probed as its own parent");
      CHECK(parent_probes == (parent_len ? 1u : 0u), "copy parent probe count");
   }
   info.iface = NULL;
   path_vfs_init(&info);
   install_shim_vfs(false);
}

static int64_t copy_size_hint;
static uint64_t first_request, largest_request;

static int64_t RETRO_CALLCONV copy_size(struct retro_vfs_file_handle *f)
{
   (void)f;
   return copy_size_hint;
}

static int64_t RETRO_CALLCONV copy_read(struct retro_vfs_file_handle *f,
      void *buf, uint64_t len)
{
   if (!first_request)
      first_request = len;
   if (len > largest_request)
      largest_request = len;
   return short_read_cb(f, buf, len);
}

static void test_copy_size_hints(void)
{
   const char *copy = "vfs_view_hint_copy.bin";
   static const struct
   {
      int tail;
      int hint;
      unsigned request;
   } tails[] = {
      {    0, FILE_LEN, 1024 },
      {  511, FILE_LEN, 1024 },
      {  512, FILE_LEN - 511, 1024 },
      {  513, FILE_LEN - 512, 1024 },
      { 1006,       -1, 1024 },
      { 1024,       -1, 1024 },
      { 1024, FILE_LEN, 1024 },
      { 1025, FILE_LEN, 1025 },
      { 4096, FILE_LEN, 4096 },
      { 4096,        1, 1024 },
      { 4096,       -1, 1024 }
   };
   static const int hints[] = { -2, -1, 0, 1, 512, 513, 1023, 1024, 1025, 4096 };
   struct retro_vfs_interface_info info;
   unsigned i;
   install_shim_vfs(true);
   filestream_set_mapped_ptr_cb(NULL);
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface = &shim_iface;
   shim_iface.read = copy_read;
   shim_iface.write = short_write_cb;
   for (i = 0; i < sizeof(hints) / sizeof(hints[0]); i++)
   {
      copy_size_hint = hints[i];
      first_request = largest_request = 0;
      shim_iface.size = copy_size_hint == -2 ? NULL : copy_size;
      filestream_vfs_init(&info);
      CHECK(!filestream_copy(FIXTURE, copy), "copy reads beyond the size hint");
      if (copy_size_hint >= 0)
         CHECK(first_request == (copy_size_hint <= 1024
                  ? 1024 : (uint64_t)copy_size_hint),
               "initial read uses the stack window or reported size");
      CHECK(largest_request > 4096, "underreported size returns to bulk reads");
      shim_iface.size = retro_vfs_file_size_impl;
      filestream_vfs_init(&info);
      CHECK(filestream_matches_buf(copy, body, FILE_LEN),
            "short reads and writes preserve bytes across buffer growth");
   }
   /* The size hint includes bytes already written from the mapping. */
   shim_map = body;
   for (i = 0; i < sizeof(tails) / sizeof(tails[0]); i++)
   {
      copy_size_hint = tails[i].hint;
      shim_iface.size = copy_size_hint < 0 ? NULL : copy_size;
      filestream_vfs_init(&info);
      filestream_set_mapped_ptr_cb(shim_mapped_ptr);
      shim_map_len = FILE_LEN - tails[i].tail;
      first_request = largest_request = 0;
      CHECK(!filestream_copy(FIXTURE, copy), "copy resumes after mapped prefix");
      filestream_set_mapped_ptr_cb(NULL);
      if (tails[i].tail <= 1024)
         CHECK(largest_request <= 1024,
               "a short tail stays in the stack window through EOF");
      CHECK(first_request == tails[i].request,
            "only the remaining bytes determine the scratch window");
      shim_iface.size = retro_vfs_file_size_impl;
      filestream_vfs_init(&info);
      CHECK(filestream_matches_buf(copy, body, FILE_LEN),
            "mapped prefix and copied tail preserve the file");
   }
   install_shim_vfs(false);
   filestream_delete(copy);
}

static void test_short_io(void)
{
   const char *copy = "vfs_view_copy.bin";
   struct retro_vfs_interface_info info;
   install_shim_vfs(true);
   filestream_set_mapped_ptr_cb(NULL);
   info.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface = &shim_iface;
   shim_iface.read = short_read_cb;
   shim_iface.write = short_write_cb;
   filestream_vfs_init(&info);
   CHECK(filestream_copy(FIXTURE, copy) == 0, "copy drains short writes");
   {
      RFILE *f;
      shim_iface.truncate = NULL;
      filestream_vfs_init(&info);
      f = filestream_open(copy, RETRO_VFS_FILE_ACCESS_READ_WRITE |
            RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, 0);
      CHECK(f && filestream_truncate(f, 0) < 0,
            "frontend without truncate keeps the file intact");
      if (f)
         filestream_close(f);
   }
   CHECK(filestream_cmp(FIXTURE, copy) == 0, "uneven short reads compare equal");
   CHECK(filestream_matches_buf(copy, body, FILE_LEN), "short reads match memory");
   info.required_interface_version = 7;
   shim_iface.view = paired_view_cb;
   filestream_vfs_init(&info);
   copy_views = declined = 0;
   CHECK(filestream_cmp(copy, FIXTURE) == 0 && copy_views == 8 && declined == 1,
         "keep the destination loan when the source switches to short reads");
   copy_views = declined = 0;
   CHECK(filestream_cmp(FIXTURE, copy) == 0 && copy_views == 8 && declined == 1,
         "keep the source loan when the destination switches to short reads");
   copy_views = declined = 0;
   shim_iface.view = compare_view_cb;
   filestream_vfs_init(&info);
   declined = 0;
   CHECK(filestream_cmp(copy, FIXTURE) == 0 && copy_views == 1 && declined == 1,
         "one destination loan spans all short source reads");
   copy_views = declined = 0;
   CHECK(filestream_cmp(FIXTURE, copy) == 0 && copy_views == 1 && declined == 1,
         "one source loan spans all short destination reads");
   copy_views = declined = 0;
   lend_once = true;
   CHECK(filestream_cmp(FIXTURE, copy) == 0 && copy_views == 1 && declined == 2,
         "each handle stops probing independently after a partial loan");
   lend_once = false;
   copy_views = 0;
   body[FILE_LEN - 2] ^= 1;
   if (body[FILE_LEN - 2] & 1)
      CHECK(filestream_cmp(copy, FIXTURE) < 0 && filestream_cmp(FIXTURE, copy) > 0,
            "late mismatch with larger fixture byte");
   else
      CHECK(filestream_cmp(copy, FIXTURE) > 0 && filestream_cmp(FIXTURE, copy) < 0,
            "late mismatch with smaller fixture byte");
   body[FILE_LEN - 2] ^= 1;
   copy_views = 0;
   shim_iface.view = NULL;
   shim_iface.read = failed_read_cb;
   filestream_vfs_init(&info);
   CHECK(filestream_cmp(FIXTURE, copy) != 0, "read error is not equality");
   shim_map = body;
   shim_map_len = FILE_LEN;
   filestream_set_mapped_ptr_cb(shim_mapped_ptr);
   shim_opens = shim_closes = 0;
   CHECK(filestream_cmp(FIXTURE, copy) == 0
         && shim_opens == 2 && shim_closes == 2,
         "two mapped handles compare and close without reads");
   shim_map_len = 70000;
   CHECK(filestream_cmp(FIXTURE, copy) != 0,
         "a mapped prefix alone cannot establish equality");
   shim_iface.read = short_read_cb;
   filestream_vfs_init(&info);
   CHECK(filestream_cmp(FIXTURE, copy) == 0,
         "both handles resume short reads after the mapped prefix");
   filestream_set_mapped_ptr_cb(NULL);
   shim_iface.read = failed_read_cb;
   /* No read callback can succeed. Each lend must survive all the
    * short writes on the destination before the next source call. */
   info.required_interface_version = 7;
   shim_iface.view = copy_view_cb;
   filestream_vfs_init(&info);
   CHECK(filestream_copy(FIXTURE, copy) == 0 && copy_views >= 2,
         "copy writes lent spans without reading into scratch");
   /* After one short loan the only available source is the mapping. */
   shim_iface.tell = match_tell;
   filestream_vfs_init(&info);
   shim_map = body;
   shim_map_len = FILE_LEN;
   filestream_set_mapped_ptr_cb(shim_mapped_ptr);
   copy_views = declined = match_tells = 0;
   lend_once = true;
   CHECK(filestream_matches_buf(FIXTURE, body, FILE_LEN)
         && copy_views == 1 && declined == 1 && !match_tells,
         "compare a mapped suffix without repositioning the stream");
   shim_map_len--;
   copy_views = declined = 0;
   CHECK(!filestream_matches_buf(FIXTURE, body, FILE_LEN),
         "partial mapping cannot supply missing bytes after a short loan");
   lend_once = false;
   install_shim_vfs(false);
   CHECK(filestream_matches_buf(copy, body, FILE_LEN), "lent copy contents");
   copy_views = 0;
   lend_once = true;
   shim_iface.view = copy_view_cb;
   shim_iface.read = short_read_cb;
   shim_iface.write = short_write_cb;
   filestream_vfs_init(&info);
   declined = 0;
   CHECK(filestream_matches_buf(FIXTURE, body, FILE_LEN)
         && copy_views == 1 && declined == 1,
         "compare switches once from a short loan to ordinary reads");
   copy_views = 0;
   body[FILE_LEN - 1] ^= 1;
   CHECK(!filestream_matches_buf(FIXTURE, body, FILE_LEN),
         "compare detects a mismatch after lending ends");
   body[FILE_LEN - 1] ^= 1;
   copy_views = 0;
   CHECK(filestream_copy(FIXTURE, copy) == 0 && copy_views == 1,
         "copy switches from a lent span to short reads");
   install_shim_vfs(false);
   CHECK(filestream_matches_buf(copy, body, FILE_LEN), "mixed copy contents");
   filestream_delete(copy);
}

static void test_sha1(void)
{
   char digest[41];

   CHECK(sha1_calculate(FIXTURE, digest) == 0
         && !strcmp(digest, FIXTURE_SHA1),
         "sha1_calculate gives the file's digest");
   filestream_write_file("vfs_view_empty.bin", body, 0);
   CHECK(sha1_calculate("vfs_view_empty.bin", digest) == 0
         && !strcmp(digest, "DA39A3EE5E6B4B0D3255BFEF95601890AFD80709"),
         "and an empty file's");
   filestream_delete("vfs_view_empty.bin");
   CHECK(sha1_calculate("vfs_view_missing.bin", digest) == -1,
         "and fails on a missing one");
}

int main(void)
{
   /* a lend that never moves hangs a hash loop; show what failed first */
   setvbuf(stdout, NULL, _IONBF, 0);
   make_body();
   if (!filestream_write_file(FIXTURE, body, FILE_LEN))
   {
      printf("FAIL: could not write the fixture\n");
      return 1;
   }

   test_mapped();
   test_unmapped();
   test_lookahead();
   test_update_stream();
   test_mapped_gets_seek_failure();
   test_mapped_gets_prefix();
   test_whole_file_mapping();
   test_frontend_mapping();
   test_frontend_v7_mapping();
   test_compare_cleanup();
   test_copy_parent();
   test_copy_size_hints();
   test_short_io();
   test_sha1();

   filestream_delete(FIXTURE);
   if (fails)
   {
      printf("%d FAIL\n", fails);
      return 1;
   }
   printf("vfs_view_test: PASS\n");
   return 0;
}
