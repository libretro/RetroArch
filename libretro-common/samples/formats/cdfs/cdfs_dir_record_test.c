/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (cdfs_dir_record_test.c).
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

/* The directory records of libretro-common/formats/cdfs/cdfs.c.
 *
 * A record's length, name length, extent and size are the disc image's
 * (.iso, .bin, .cue, .chd), and the sector they are in is walked in a
 * buffer of exactly its 2048 bytes: under ASan a step past it fails.
 *
 * The test includes cdfs.c and is the stream that it reads from.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../../../formats/cdfs/cdfs.c"

#define SECTOR_SIZE  2048
#define ROOT_SECTOR  18
#define SECTORS      32

static int      failures = 0;
static uint8_t  image[SECTORS * SECTOR_SIZE];
static int64_t  image_pos;
static unsigned reads;

int64_t intfstream_seek(intfstream_t *stream, int64_t offset, int whence)
{
   (void)stream; (void)whence;
   image_pos = offset;
   return offset <= (int64_t)sizeof(image) ? 0 : -1;
}
int64_t intfstream_read(intfstream_t *stream, void *s, uint64_t len)
{
   (void)stream;
   reads++;
   if (image_pos + (int64_t)len > (int64_t)sizeof(image))
      return -1;
   memcpy(s, image + image_pos, (size_t)len);
   return (int64_t)len;
}
int64_t intfstream_get_size(intfstream_t *stream)
{
   (void)stream;
   return sizeof(image);
}
uint32_t intfstream_get_frame_size(intfstream_t *stream)
{
   (void)stream;
   return 0;
}
int intfstream_close(intfstream_t *stream)
{
   (void)stream;
   return 0;
}

static void put32(uint8_t *at, uint32_t v)
{
   int i;
   for (i = 0; i < 4; i++)
      at[i] = (uint8_t)(v >> (i * 8));
}

static uint8_t *sector(unsigned n) { return image + n * SECTOR_SIZE; }

/* An empty disc whose root directory is @size bytes at ROOT_SECTOR */
static void new_disc(uint32_t size)
{
   memset(image, 0, sizeof(image));
   put32(sector(16) + 158, ROOT_SECTOR);
   put32(sector(16) + 166, size);
}

/* Writes a record for @name and returns its length */
static size_t build_record(uint8_t *out, const char *name,
      uint32_t extent, uint32_t size)
{
   size_t name_len = strlen(name);
   size_t total    = 33 + name_len;
   memset(out, 0, total);
   out[0]          = (uint8_t)total;
   put32(out + 2, extent);
   put32(out + 10, size);
   out[32]         = (uint8_t)name_len;
   memcpy(out + 33, name, name_len);
   return total;
}

/* The extent @path is found at, or -1 */
static int find(const char *path, uint64_t *size)
{
   static cdfs_file_t file;
   cdfs_track_t track;
   memset(&track, 0, sizeof(track));
   track.stream             = (intfstream_t*)&track;
   track.stream_sector_size = SECTOR_SIZE;
   reads                    = 0;
   if (!cdfs_open_file(&file, &track, path))
      return -1;
   if (size)
      *size = file.size;
   return file.first_sector;
}

static void check(const char *what, int cond)
{
   if (cond)
      printf("[SUCCESS] %s\n", what);
   else
   {
      printf("[ERROR] %s\n", what);
      failures++;
   }
}

static void test_finds_records(void)
{
   uint64_t size = 0;
   uint8_t *at;

   new_disc(2 * SECTOR_SIZE);
   at  = sector(ROOT_SECTOR);
   at += build_record(at, "\1", ROOT_SECTOR, 2 * SECTOR_SIZE);
   at += build_record(at, "FOOBAR;1", 99, 1);
   at += build_record(at, "FOO;1", 0x123456, 1024);
   at += build_record(at, "DIR", 20, SECTOR_SIZE);
   build_record(sector(ROOT_SECTOR + 1), "LAST.BIN;1", 77, 5);
   build_record(sector(20), "IN.DIR", 78, 6);

   check("a file with a version",
         find("FOO", &size) == 0x123456 && size == 1024);
   check("in any case", find("foo", NULL) == 0x123456);
   check("in the directory's second sector",
         find("LAST.BIN", &size) == 77 && size == 5);
   check("in a directory, either slash",
         find("DIR/IN.DIR", &size) == 78 && size == 6
         && find("DIR\\IN.DIR", NULL) == 78);
   check("no part of a name, nor more than it",
         find("FO", NULL) < 0 && find("FOO;", NULL) < 0
         && find("FOO.X", NULL) < 0 && find("NODIR/IN.DIR", NULL) < 0
         && find("", NULL) < 0);
}

static void test_damaged_records(void)
{
   static const uint8_t lengths[] = { 1, 5, 32, 33 };
   uint8_t *root = sector(ROOT_SECTOR);
   size_t i, n;
   int ok = 1;

   /* Shorter than a record can be, all the way along the sector */
   for (i = 0; i < sizeof(lengths); i++)
   {
      new_disc(SECTOR_SIZE);
      memset(root, lengths[i], SECTOR_SIZE);
      ok &= find("FOO", NULL) < 0;
   }
   check("records too short", ok);

   /* A record that starts in the sector and ends past it, at every place
    * the end of the sector can cut it */
   for (ok = 1, n = 1; n < 40; n++)
   {
      uint8_t rec[64];
      size_t  at = 0;
      size_t  len = build_record(rec, "FOO;1", 50, 1);
      new_disc(SECTOR_SIZE);
      while (at < SECTOR_SIZE - n)
      {
         size_t pad = SECTOR_SIZE - n - at;
         if (pad > 200)
            pad = 100;
         if (pad < 34)
            break;
         root[at]      = (uint8_t)pad;
         root[at + 32] = 1;
         at           += pad;
      }
      memcpy(root + at, rec, SECTOR_SIZE - at < len ? SECTOR_SIZE - at : len);
      if (SECTOR_SIZE - at < len)
         ok &= find("FOO", NULL) < 0;
      else
         ok &= find("FOO", NULL) == 50;
   }
   check("records cut by the sector's end", ok);

   new_disc(SECTOR_SIZE);
   build_record(root, "FOO;1", 50, 1);
   root[32] = 255;
   check("a name longer than its record", find("FOO", NULL) < 0);

   new_disc(SECTOR_SIZE);
   build_record(root, "FOO;1", 0x80000000u, 1);
   check("an extent past any disc", find("FOO", NULL) < 0);

   new_disc(0xFFFFFFFFu);
   check("a directory longer than the disc",
         find("FOO", NULL) < 0 && reads <= SECTORS);
}

static void test_random_records(void)
{
   unsigned x = 2463534242u;
   int t;

   for (t = 0; t < 20000; t++)
   {
      uint8_t *at  = sector(ROOT_SECTOR);
      uint8_t *end = at + SECTOR_SIZE;
      new_disc(1 + t % SECTOR_SIZE);
      while (at < end)
      {
         size_t len;
         x ^= x << 13; x ^= x >> 17; x ^= x << 5;
         len = (x & 7) ? 34 + (x >> 8) % 30 : (x >> 8) & 0xff;
         if (!len)
            len = 1;
         at[0] = (uint8_t)len;
         if (end - at > 32)
            at[32] = (x & 0x700000) ? (uint8_t)(len - 33) : (uint8_t)(x >> 24);
         if (end - at > 40)
            memcpy(at + 33, "FOO;1", 5);
         at += len;
      }
      find("FOO", NULL);
      find("FOOBARFOOBAR", NULL);
   }
   printf("[SUCCESS] 20000 directories of random records\n");
}

int main(void)
{
   test_finds_records();
   test_damaged_records();
   test_random_records();

   if (failures)
   {
      printf("\n%d cdfs_dir_record test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll cdfs_dir_record tests passed.\n");
   return 0;
}
