/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_seek_inplace_test.c).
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

/* A core that seeks before every block it reads, mostly to where the
 * stream already stands. Some C libraries drop their read-ahead on any
 * fseek(), so on a read-only regular file such a seek must not reach
 * stdio. Every other seek must: one to somewhere else, one that clears
 * the end of the file, and one between a read and a write. The seeks
 * stdio sees are counted (seek_hook.h) rather than timed. */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <vfs/vfs_implementation.h>

#define FIXTURE    "seek_inplace.bin"
#define BLOCK      2048
#define BLOCKS     100
#define FILE_BYTES (BLOCK * BLOCKS)

static int     seeks;
static int     failures;
static uint8_t buf[BLOCK];

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: check failed: %s\n", \
      __FILE__, __LINE__, #c); failures++; } } while (0)

int vfs_seek_inplace_seek(FILE *fp, int64_t offset, int whence)
{
   seeks++;
   return fseek(fp, (long)offset, whence);
}

static uint8_t at(uint32_t i)
{
   return (uint8_t)((i * 2654435761u) >> 11);
}

static int same(const uint8_t *p, uint32_t off, uint32_t n)
{
   uint32_t i;
   for (i = 0; i < n; i++)
      if (p[i] != at(off + i))
         return 0;
   return 1;
}

static int make_fixture(void)
{
   uint32_t i;
   FILE *fp = fopen(FIXTURE, "wb");
   if (!fp)
      return 0;
   for (i = 0; i < FILE_BYTES; i++)
      fputc(at(i), fp);
   return fclose(fp) == 0;
}

static libretro_vfs_implementation_file *open_stream(unsigned mode)
{
   libretro_vfs_implementation_file *f = retro_vfs_file_open_impl(FIXTURE,
         mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f != NULL);
   seeks = 0;
   return f;
}

static void test_read_only(void)
{
   uint32_t i;
   FILE *fp;
   uint8_t added = 0x5a;
   libretro_vfs_implementation_file *f =
      open_stream(RETRO_VFS_FILE_ACCESS_READ);
   if (!f)
      return;

   for (i = 0; i < BLOCKS; i++)
   {
      CHECK(retro_vfs_file_seek_impl(f, (int64_t)i * BLOCK,
               RETRO_VFS_SEEK_POSITION_START) == 0);
      CHECK(retro_vfs_file_read_impl(f, buf, BLOCK) == BLOCK);
      CHECK(same(buf, i * BLOCK, BLOCK));
   }
#ifndef _WIN32
   /* Windows streams have a buffer of their own; on its C runtime every
    * seek goes through */
   CHECK(seeks == 0);
#endif

   /* somewhere else */
   seeks = 0;
   CHECK(retro_vfs_file_seek_impl(f, 5 * BLOCK + 1,
            RETRO_VFS_SEEK_POSITION_START) == 0);
   CHECK(seeks == 1);
   CHECK(retro_vfs_file_read_impl(f, buf, BLOCK) == BLOCK);
   CHECK(same(buf, 5 * BLOCK + 1, BLOCK));

   /* at the end of the file: what is added there later is read */
   CHECK(retro_vfs_file_seek_impl(f, FILE_BYTES,
            RETRO_VFS_SEEK_POSITION_START) == 0);
   CHECK(retro_vfs_file_read_impl(f, buf, 1) == 0);
   fp = fopen(FIXTURE, "ab");
   CHECK(fp != NULL);
   if (fp)
   {
      CHECK(fwrite(&added, 1, 1, fp) == 1);
      CHECK(fclose(fp) == 0);
   }
   seeks = 0;
   CHECK(retro_vfs_file_seek_impl(f, FILE_BYTES,
            RETRO_VFS_SEEK_POSITION_START) == 0);
   CHECK(seeks == 1);
   CHECK(retro_vfs_file_read_impl(f, buf, 1) == 1 && buf[0] == added);

   CHECK(retro_vfs_file_close_impl(f) == 0);
}

/* C wants a seek between a read and a write of one stream */
static void test_update(void)
{
   uint8_t in[4], out[4];
   uint32_t i;
   libretro_vfs_implementation_file *f = open_stream(
         RETRO_VFS_FILE_ACCESS_READ_WRITE
         | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING);
   if (!f)
      return;

   memset(out, 0xc3, sizeof(out));
   for (i = 0; i < 8; i++)
   {
      int64_t pos = (int64_t)i * 8;
      CHECK(retro_vfs_file_seek_impl(f, pos,
               RETRO_VFS_SEEK_POSITION_START) == 0);
      CHECK(retro_vfs_file_read_impl(f, in, 4) == 4);
      CHECK(same(in, i * 8, 4));
      CHECK(retro_vfs_file_seek_impl(f, pos + 4,
               RETRO_VFS_SEEK_POSITION_START) == 0);
      CHECK(retro_vfs_file_write_impl(f, out, 4) == 4);
   }
   CHECK(seeks == 16);
   CHECK(retro_vfs_file_close_impl(f) == 0);

   if (!(f = open_stream(RETRO_VFS_FILE_ACCESS_READ)))
      return;
   for (i = 0; i < 8; i++)
   {
      CHECK(retro_vfs_file_read_impl(f, in, 4) == 4);
      CHECK(same(in, i * 8, 4));
      CHECK(retro_vfs_file_read_impl(f, in, 4) == 4);
      CHECK(memcmp(in, out, 4) == 0);
   }
   CHECK(retro_vfs_file_close_impl(f) == 0);
}

int main(void)
{
   if (!make_fixture())
   {
      fprintf(stderr, "cannot write %s\n", FIXTURE);
      return 1;
   }
   test_read_only();
   if (make_fixture())
      test_update();
   else
      CHECK(0);
   remove(FIXTURE);
   if (failures)
      return 1;
   printf("[pass] vfs_seek_inplace_test\n");
   return 0;
}
