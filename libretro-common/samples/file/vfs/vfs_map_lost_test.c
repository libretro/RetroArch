/* Copyright  (C) 2010-2027 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_map_lost_test.c).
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

/* A mapped file that is gone where it is read, as with a drive that is
 * pulled out: cut short here, which faults in the same way. Reads fail and
 * nothing is lent, and a fault of something else still ends the process.
 *
 * Built with the frontend's RARCH_INTERNAL, which has the guard. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <boolean.h>
#include <streams/file_stream.h>

#define FILENAME "vfs_map_lost_test.bin"
#define SIZE     (64 * 4096 + 100)

static int failures;
#define CHECK(x) do { if (!(x)) { \
   printf("[FAIL] %d: %s\n", __LINE__, #x); failures++; } } while (0)

static RFILE *open_mapped(void)
{
   size_t i;
   FILE *f = fopen(FILENAME, "wb");
   for (i = 0; i < SIZE; i++)
      fputc((int)(i % 251) + 1, f);
   fclose(f);
   return filestream_open(FILENAME, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
}

static void test_read(void)
{
   static uint8_t buf[SIZE];
   const uint8_t *ptr;
   int64_t len;
   RFILE *file  = open_mapped();
   RFILE *other = filestream_open(FILENAME, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   CHECK(filestream_get_mapped_ptr(file, &len) && len == SIZE);
   CHECK(filestream_read(file, buf, 5000) == 5000 && buf[250] == 251);
   CHECK(!truncate(FILENAME, 8192));
   CHECK(filestream_read(file, buf, 2000) == 2000);
   CHECK(filestream_read(file, buf, SIZE) < 0);
   CHECK(filestream_read(file, buf, 1) < 0);
   CHECK(filestream_view(file, 1, &ptr) < 0);
   CHECK(!filestream_get_mapped_ptr(file, &len));
   filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END);
   CHECK(filestream_read(file, buf, 1) < 0);
   CHECK(filestream_close(file) == 0);

   /* lent first: zeros where it is gone, and told of with what follows */
   CHECK(filestream_view(other, SIZE, &ptr) == SIZE);
   CHECK(ptr[100] == 101 && ptr[SIZE - 1] == 0 && ptr[20000] == 0);
   CHECK(filestream_view(other, 1, &ptr) < 0);
   CHECK(filestream_close(other) == 0);
}

/* More than are guarded, over and over: a place is given back */
static void test_places(void)
{
   uint8_t c;
   int i;
   for (i = 0; i < 200; i++)
   {
      RFILE *file = open_mapped();
      CHECK(!truncate(FILENAME, 0));
      CHECK(filestream_read(file, &c, 1) < 0);
      CHECK(filestream_close(file) == 0);
   }
}

static void test_not_ours(void)
{
   int status = 0;
   pid_t pid  = fork();
   if (!pid)
   {
      FILE *f = fopen(FILENAME, "wb+");
      volatile uint8_t *p = (volatile uint8_t*)mmap(NULL, 4096, PROT_READ,
            MAP_SHARED, fileno(f), 0);
      _exit(p[0] ? 1 : 2);
   }
   CHECK(waitpid(pid, &status, 0) == pid);
   CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGBUS);
}

int main(void)
{
   test_read();
   test_places();
   test_not_ours();
   remove(FILENAME);
   printf("%s vfs_map_lost_test\n", failures ? "[FAIL]" : "[pass]");
   return failures ? 1 : 0;
}
