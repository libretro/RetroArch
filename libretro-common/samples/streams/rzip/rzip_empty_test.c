/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rzip_empty_test.c).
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

/* An empty file written through RZIP, with either codec, reads back
 * as 0 bytes: through rzipstream_read_file(), a stream and
 * rzipstream_matches_buf(). A header with no data after it is all the
 * writer leaves; one with data after it, a chunk size of 0 or above
 * the cap is still refused, and a short or unversioned one is still
 * read as plain bytes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <streams/rzip_stream.h>
#include <streams/file_stream.h>

#define EMPTY_PATH "rzip_empty_test.rzip"
#define CRAFT_PATH "rzip_empty_test_craft.rzip"
#define HEADER_SIZE 20

static unsigned failures = 0;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         failures++; \
      } \
   } while (0)

static long file_size(const char *path)
{
   long size;
   FILE *fp = fopen(path, "rb");
   if (!fp)
      return -1;
   fseek(fp, 0, SEEK_END);
   size = ftell(fp);
   fclose(fp);
   return size;
}

static void write_raw(const char *path, const uint8_t *data, size_t len)
{
   FILE *fp = fopen(path, "wb");
   if (!fp || fwrite(data, 1, len, fp) != len)
      abort();
   fclose(fp);
}

/* What rzipstream_read_file() reads from @path: -1 if refused. */
static int64_t read_len(const char *path)
{
   void *buf   = NULL;
   int64_t len = -1;
   if (!rzipstream_read_file(path, &buf, &len))
      return -1;
   free(buf);
   return len;
}

/* @path as written: an empty RZIP file, read every way. */
static void check_empty(const char *path, const char *how)
{
   char msg[128];
   uint8_t byte = 0;
   rzipstream_t *st;

   snprintf(msg, sizeof(msg), "%s: not header-only", how);
   CHECK(file_size(path) == HEADER_SIZE, msg);
   snprintf(msg, sizeof(msg), "%s: rzipstream_read_file not 0 bytes", how);
   CHECK(read_len(path) == 0, msg);
   snprintf(msg, sizeof(msg), "%s: does not match an empty buffer", how);
   CHECK(rzipstream_matches_buf(path, NULL, 0), msg);
   snprintf(msg, sizeof(msg), "%s: matches a byte", how);
   CHECK(!rzipstream_matches_buf(path, &byte, 1), msg);

   st = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   snprintf(msg, sizeof(msg), "%s: stream not opened", how);
   CHECK(st != NULL, msg);
   if (!st)
      return;
   snprintf(msg, sizeof(msg), "%s: stream not compressed, size 0", how);
   CHECK(     rzipstream_is_compressed(st)
         &&   rzipstream_get_size(st) == 0, msg);
   snprintf(msg, sizeof(msg), "%s: stream read not 0 at its end", how);
   CHECK(     rzipstream_read(st, &byte, 1) == 0
         &&   rzipstream_getc(st) == EOF
         &&   rzipstream_eof(st), msg);
   rzipstream_close(st);
}

int main(void)
{
   static const enum rzip_codec codecs[] = {
      RZIP_CODEC_DEFLATE, RZIP_CODEC_ZSTD };
   uint8_t file[HEADER_SIZE + 1];
   unsigned i;
   FILE *fp;

   for (i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++)
   {
      rzipstream_t *st;
      if (!rzipstream_codec_available(codecs[i]))
         continue;
      rzipstream_set_write_codec(codecs[i]);

      CHECK(rzipstream_write_file(EMPTY_PATH, "", 0),
            "rzipstream_write_file of 0 bytes failed");
      check_empty(EMPTY_PATH, codecs[i] ? "zstd write_file" : "deflate write_file");

      st = rzipstream_open(EMPTY_PATH, RETRO_VFS_FILE_ACCESS_WRITE);
      CHECK(st && rzipstream_close(st) == 0,
            "a stream closed with nothing written failed");
      check_empty(EMPTY_PATH, codecs[i] ? "zstd stream" : "deflate stream");
   }
   rzipstream_set_write_codec(RZIP_CODEC_DEFLATE);
   CHECK(rzipstream_write_file(EMPTY_PATH, "", 0),
         "rzipstream_write_file of 0 bytes failed");

   fp = fopen(EMPTY_PATH, "rb");
   if (!fp || fread(file, 1, HEADER_SIZE, fp) != HEADER_SIZE)
      abort();
   fclose(fp);

   /* Data after a size-0 header: refused, not read as empty. */
   file[HEADER_SIZE] = 0x55;
   write_raw(CRAFT_PATH, file, HEADER_SIZE + 1);
   CHECK(read_len(CRAFT_PATH) == -1, "size 0 with data after it read");

   /* Chunk size 0 or over the cap: refused. */
   memcpy(file + 8, "\0\0\0\0", 4);
   write_raw(CRAFT_PATH, file, HEADER_SIZE);
   CHECK(read_len(CRAFT_PATH) == -1, "size 0 with chunk size 0 read");
   memcpy(file + 8, "\0\0\0\x40", 4);
   write_raw(CRAFT_PATH, file, HEADER_SIZE);
   CHECK(read_len(CRAFT_PATH) == -1, "size 0 with a 1 GiB chunk read");

   /* Short, or an unknown version: plain bytes. */
   fp = fopen(EMPTY_PATH, "rb");
   if (!fp || fread(file, 1, HEADER_SIZE, fp) != HEADER_SIZE)
      abort();
   fclose(fp);
   write_raw(CRAFT_PATH, file, HEADER_SIZE - 1);
   CHECK(read_len(CRAFT_PATH) == HEADER_SIZE - 1,
         "a short header not read as plain bytes");
   file[6] = 9;
   write_raw(CRAFT_PATH, file, HEADER_SIZE);
   CHECK(read_len(CRAFT_PATH) == HEADER_SIZE,
         "an unknown version not read as plain bytes");

   remove(EMPTY_PATH);
   remove(CRAFT_PATH);

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("rzip empty file tests passed\n");
   return 0;
}
