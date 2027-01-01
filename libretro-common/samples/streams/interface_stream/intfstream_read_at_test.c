/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (intfstream_read_at_test.c).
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

/* intfstream_read_at on file, buffered and memory streams:
 *
 * - the bytes at the offset, a short count at the end, 0 past it, -1
 *   for a negative offset;
 * - the stream's position where it was, so a sequential reader
 *   carries on undisturbed, the buffered stream's window included;
 * - the buffered stream's wide reads and window refills are right
 *   after reads at offsets elsewhere;
 * - file and memory streams read this way from four threads at once
 *   give every thread its own bytes (run under TSan in CI);
 * - a memory stream lends its bytes in place through intfstream_view,
 *   and intfstream_resize points it at another buffer from its start.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <encodings/crc32.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>
#include <rthreads/rthreads.h>
#include <vfs/vfs_implementation.h>

#define FILE_BYTES  (256 * 1024)
#define WINDOW      4096
#define THREADS     4
#define ROUNDS      4000

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: check failed: %s\n", \
      __FILE__, __LINE__, #c); failures++; } } while (0)

static const char path[] = "intfstream_read_at.bin";
static uint8_t    data[FILE_BYTES];

/* Byte i of the fixture: position-dependent, so a read from the wrong
 * offset never passes */
static uint8_t at(uint64_t i)
{
   return (uint8_t)((i * 2654435761u) >> 13);
}

static int same(const uint8_t *p, uint64_t off, uint64_t n)
{
   uint64_t i;
   for (i = 0; i < n; i++)
      if (p[i] != at(off + i))
         return 0;
   return 1;
}

static void contract(intfstream_t *s, const char *what)
{
   uint8_t buf[9000];
   int64_t before, r;

   (void)what;
   CHECK(intfstream_seek(s, 100, SEEK_SET) >= 0);
   CHECK(intfstream_read(s, buf, 16) == 16 && same(buf, 100, 16));
   before = intfstream_tell(s);

   r = intfstream_read_at(s, buf, 777, 12345);
   CHECK(r == 777 && same(buf, 12345, 777));
   r = intfstream_read_at(s, buf, 8500, 100000);
   CHECK(r == 8500 && same(buf, 100000, 8500));
   r = intfstream_read_at(s, buf, 64, FILE_BYTES - 10);
   CHECK(r == 10 && same(buf, FILE_BYTES - 10, 10));
   CHECK(intfstream_read_at(s, buf, 64, FILE_BYTES + 5) == 0);
   CHECK(intfstream_read_at(s, buf, 64, -1) == -1);

   /* where it was, and the next sequential read follows on */
   CHECK(intfstream_tell(s) == before);
   CHECK(intfstream_read(s, buf, 32) == 32 && same(buf, 116, 32));
}

/* intfstream_read_at_direct(): where the stream reads at offsets
 * (@direct), as intfstream_read_at(); elsewhere -1. Either way the
 * stream is left where it stood. */
static void direct_contract(intfstream_t *s, int direct)
{
   uint8_t buf[9000];
   int64_t before;

   CHECK(intfstream_seek(s, 200, SEEK_SET) >= 0);
   before = intfstream_tell(s);
   if (direct)
   {
      CHECK(intfstream_read_at_direct(s, buf, 777, 12345) == 777
            && same(buf, 12345, 777));
      CHECK(intfstream_read_at_direct(s, buf, 8500, 100000) == 8500
            && same(buf, 100000, 8500));
      CHECK(intfstream_read_at_direct(s, buf, 64, FILE_BYTES - 10) == 10
            && same(buf, FILE_BYTES - 10, 10));
      CHECK(intfstream_read_at_direct(s, buf, 64, FILE_BYTES + 5) == 0);
   }
   else
      CHECK(intfstream_read_at_direct(s, buf, 777, 12345) == -1);
   CHECK(intfstream_read_at_direct(s, buf, 64, -1) == -1);
   CHECK(intfstream_tell(s) == before);
   CHECK(intfstream_read(s, buf, 32) == 32 && same(buf, 200, 32));
}

/* The buffered stream's window survives reads at offsets, and its
 * wide-read and refill paths stay right around them */
static void buffered_window(intfstream_t *s)
{
   uint8_t *big = (uint8_t*)malloc(3 * WINDOW);
   uint8_t  buf[64];
   if (!big)
   {
      failures++;
      return;
   }
   CHECK(intfstream_seek(s, 1000, SEEK_SET) >= 0);
   CHECK(intfstream_read(s, buf, 8) == 8 && same(buf, 1000, 8));
   CHECK(intfstream_read_at(s, buf, 64, 200000) == 64
         && same(buf, 200000, 64));
   CHECK(intfstream_read(s, buf, 8) == 8 && same(buf, 1008, 8));
   /* wider than the window: straight from the file */
   CHECK(intfstream_read(s, big, 3 * WINDOW) == 3 * WINDOW
         && same(big, 1016, 3 * WINDOW));
   CHECK(intfstream_read_at(s, buf, 64, 50) == 64 && same(buf, 50, 64));
   /* and on past the window's end */
   CHECK(intfstream_read(s, buf, 64) == 64
         && same(buf, 1016 + 3 * WINDOW, 64));
   CHECK(intfstream_seek(s, 40000, SEEK_SET) >= 0);
   CHECK(intfstream_read(s, buf, 64) == 64 && same(buf, 40000, 64));
   /* Read unaligned fields ending at the last resident byte.
    * Guard both sides of the destination across copy-size cutoffs. */
   {
      uint8_t field[132];
      unsigned n;
      CHECK(intfstream_seek(s, FILE_BYTES - 256, SEEK_SET) == FILE_BYTES - 256);
      CHECK(intfstream_getc(s) == data[FILE_BYTES - 256]);
      for (n = 1; n <= 129; n++)
      {
         memset(field, 0xa5, sizeof(field));
         CHECK(intfstream_seek(s, FILE_BYTES - n, SEEK_SET) == FILE_BYTES - n);
         CHECK(intfstream_read(s, field + 1, n) == n);
         CHECK(field[0] == 0xa5 && field[n + 1] == 0xa5);
         CHECK(same(field + 1, FILE_BYTES - n, n));
         CHECK(intfstream_tell(s) == FILE_BYTES);
      }
   }
   free(big);
}

#ifdef HAVE_THREADS
struct worker
{
   intfstream_t *s;
   unsigned      seed;
   int           wrong;
};

static void work(void *ud)
{
   struct worker *w = (struct worker*)ud;
   uint8_t buf[512];
   unsigned x = w->seed, k;
   for (k = 0; k < ROUNDS; k++)
   {
      uint64_t off, n;
      x   = x * 1103515245u + 12345u;
      off = (x >> 4) % (FILE_BYTES - sizeof(buf));
      n   = 1 + ((x >> 20) % sizeof(buf));
      if (     intfstream_read_at(w->s, buf, n, (int64_t)off) != (int64_t)n
            || !same(buf, off, n))
         w->wrong++;
   }
}

static void threads(intfstream_t *s, const char *what)
{
   sthread_t    *t[THREADS];
   struct worker w[THREADS];
   int i, wrong = 0;
   for (i = 0; i < THREADS; i++)
   {
      w[i].s     = s;
      w[i].seed  = 7u + (unsigned)i * 977u;
      w[i].wrong = 0;
      t[i]       = sthread_create(work, &w[i]);
   }
   for (i = 0; i < THREADS; i++)
   {
      if (t[i])
         sthread_join(t[i]);
      else
         failures++;
      wrong += w[i].wrong;
   }
   printf("intfstream read_at: %s: %d reads on %d threads, %d wrong\n",
         what, THREADS * ROUNDS, THREADS, wrong);
   CHECK(wrong == 0);
}
#endif

static void stream_lines(size_t window)
{
   uint8_t data[] = "ab\r\n\nx\0y\nlast";
   char line[16];
   const uint8_t *span = NULL;
   intfstream_t *s;
   if (window)
   {
      CHECK(filestream_write_file(path, data, sizeof(data) - 1));
      s = intfstream_open_buffered(path, window);
   }
   else
      s = intfstream_open_memory(data, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE, sizeof(data) - 1);
   CHECK(s != NULL);
   if (!s)
      return;

   line[0] = '!';
   CHECK(!intfstream_gets(s, line, 0) && line[0] == '!');
   CHECK(intfstream_gets(s, line, 1) == line && !line[0]);
   CHECK(intfstream_tell(s) == 0);
   CHECK(intfstream_gets(s, line, 3) == line && !strcmp(line, "ab"));
   CHECK(intfstream_gets(s, line, 3) == line && !strcmp(line, "\r\n"));
   CHECK(intfstream_view(s, 1, &span) == 1 && span && *span == '\n');
   if (!window)
      CHECK(span == data + 4);
   CHECK(intfstream_gets(s, line, sizeof(line)) == line
         && !memcmp(line, "x\0y\n", 5));
   CHECK(intfstream_gets(s, line, sizeof(line)) == line && !strcmp(line, "last"));
   CHECK(!intfstream_gets(s, line, sizeof(line)) && !line[0]);
   CHECK(intfstream_gets(s, line, 1) == line && !line[0]);
   CHECK(intfstream_tell(s) == (int64_t)sizeof(data) - 1);
   CHECK(intfstream_seek(s, 0, SEEK_SET) >= 0);
   CHECK(intfstream_gets(s, line, 2) == line && !strcmp(line, "a"));
   CHECK(intfstream_tell(s) == 1);
   CHECK(intfstream_seek(s, 4, SEEK_SET) >= 0);
   CHECK(intfstream_gets(s, line, sizeof(line)) == line && !strcmp(line, "\n"));
   intfstream_close(s);
   free(s);
}

/* A memory stream's view is its own buffer, the position past what
 * it lends; resizing points the same stream at another buffer, from
 * its start, writable or not. Other streams refuse a resize. */
static void memory_view_resize(void)
{
   static uint8_t   other[64];
   size_t capacity = 1;
   const uint8_t   *p = NULL;
   intfstream_info_t info;
   intfstream_t    *s = intfstream_open_memory(data,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE, 100);
   int64_t          n;
   uint8_t          b;
   uint32_t         sum = 0;
   CHECK(s);
   if (!s)
      return;
   CHECK(intfstream_read_chunk(s, 0, &p) == 0 && !p);
   CHECK(intfstream_read_chunk(s, 7, &p) == 7 && p == data);
   CHECK(intfstream_read_chunk(s, SIZE_MAX, &p) == 93 && p == data + 7);
   CHECK(!intfstream_read_chunk(s, 1, &p));
   CHECK(intfstream_seek(s, 10, SEEK_SET) == 0);
   CHECK(!intfstream_writable_memory(s, &capacity) && capacity == 0);
   CHECK(!intfstream_reserve_write(s, 1) && intfstream_tell(s) == 10);
   n = intfstream_view(s, 40, &p);
   CHECK(n == 40 && p == data + 10);
   CHECK(intfstream_tell(s) == 50);
   n = intfstream_view(s, 1000, &p);
   CHECK(n == 50 && p == data + 50);
   CHECK(intfstream_view(s, 1, &p) == 0);
   CHECK(intfstream_eof(s) == 1);

   memset(other, 0x5a, sizeof(other));
   info.type            = INTFSTREAM_MEMORY;
   info.memory.buf.data = other;
   info.memory.buf.size = 32;
   info.memory.writable = true;
   CHECK(intfstream_resize(s, &info));
   CHECK(intfstream_eof(s) == 0);
   CHECK(intfstream_writable_memory(s, &capacity) == other && capacity == 32);
   CHECK(!intfstream_reserve_write(s, 33) && intfstream_tell(s) == 0);
   CHECK(intfstream_reserve_write(s, 3) == other);
   CHECK(intfstream_reserve_write(s, 29) == other + 3);
   CHECK(!intfstream_reserve_write(s, 1) && intfstream_tell(s) == 32);
   CHECK(intfstream_seek(s, 0, SEEK_END) == 0 && intfstream_tell(s) == 32);
   CHECK(intfstream_resize(s, &info));
   CHECK(intfstream_tell(s) == 0 && intfstream_get_size(s) == 32);
   CHECK(intfstream_write(s, "ab", 2) == 2 && other[0] == 'a' && other[1] == 'b');
   /* Hash the whole binding from a nonzero cursor. A complete read
    * also moves the writable stream's end beyond the two bytes written. */
   CHECK(intfstream_get_crc(s, &sum) && sum == encoding_crc32(0, other, 32));
   CHECK(intfstream_tell(s) == 0);
   CHECK(intfstream_seek(s, 0, SEEK_END) == 0 && intfstream_tell(s) == 32);
   CHECK(intfstream_seek(s, 0, SEEK_SET) == 0);
   n = intfstream_view(s, 64, &p);
   CHECK(n == 32 && p == other);
   CHECK(intfstream_seek(s, 31, SEEK_SET) == 0
         && intfstream_read(s, &b, 1) == 1 && b == 0x5a);
   CHECK(intfstream_read(s, &b, 1) == 0);
   CHECK(intfstream_eof(s) == 1);
   intfstream_rewind(s);
   CHECK(intfstream_eof(s) == 0 && intfstream_getc(s) == 'a');
   info.memory.buf.data = NULL;
   info.memory.buf.size = 0;
   CHECK(intfstream_resize(s, &info) && intfstream_eof(s) == 1);
   CHECK(intfstream_get_crc(s, &sum) && !sum && intfstream_tell(s) == 0);
   intfstream_close(s);
   free(s);

   if ((s = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      CHECK(!intfstream_resize(s, &info));
      intfstream_close(s);
      free(s);
   }
}

static void crc_steps(intfstream_t *s)
{
   uint32_t sum = 0;
   uint32_t expected = encoding_crc32(0, data, FILE_BYTES);
   int64_t n;
   intfstream_rewind(s);
   CHECK(intfstream_crc_step(s, &sum, 0) == 0 && !sum);
   while ((n = intfstream_crc_step(s, &sum, 997)) > 0)
      CHECK(n <= 997);
   CHECK(!n && sum == expected && intfstream_tell(s) == FILE_BYTES);
   CHECK(intfstream_get_crc(s, &sum) && sum == expected);
   CHECK(intfstream_tell(s) == 0);
}

/* A frontend with no mapping or view forces scratch reads. Alternate
 * small and large budgets, including a short final transfer. */
static size_t crc_pos;
static int64_t RETRO_CALLCONV crc_read(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   (void)f;
   if (len > FILE_BYTES - crc_pos)
      len = FILE_BYTES - crc_pos;
   memcpy(dst, data + crc_pos, (size_t)len);
   crc_pos += (size_t)len;
   return (int64_t)len;
}

static void crc_budgets(void)
{
   static const size_t budgets[] = {1, 997, 998, 17, 150000, 65536, SIZE_MAX};
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info = {6, &iface};
   intfstream_t *s;
   iface.read = crc_read;
   filestream_vfs_init(&info);
   s = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(s != NULL);
   if (s)
   {
      size_t i;
      uint32_t sum = 0;
      crc_pos = 0;
      for (i = 0; i < sizeof(budgets) / sizeof(budgets[0]); i++)
      {
         size_t want = FILE_BYTES - crc_pos;
         if (want > budgets[i])
            want = budgets[i];
         CHECK(intfstream_crc_step(s, &sum, budgets[i]) == (int64_t)want);
         CHECK(sum == encoding_crc32(0, data, crc_pos));
      }
      CHECK(crc_pos == FILE_BYTES && !intfstream_crc_step(s, &sum, 1));
      /* Restart the fake reader. The checksum pass already paid for
       * scratch, and consecutive reads should reuse it. */
      {
         const uint8_t *first = NULL;
         const uint8_t *next = NULL;
         crc_pos = 0;
         CHECK(intfstream_read_chunk(s, 997, &first) == 997
               && first && !memcmp(first, data, 997));
         CHECK(intfstream_read_chunk(s, 997, &next) == 997
               && next && next == first && !memcmp(next, data + 997, 997));
      }
      intfstream_close(s);
      free(s);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

/* Force positive short refills, then invalidate the previous bytes
 * before reporting a failed refill. */
static unsigned short_calls;
static int64_t short_offset;
static uint64_t short_request;
static int64_t RETRO_CALLCONV short_at(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len, int64_t offset)
{
   (void)f;
   short_calls++;
   short_offset = offset;
   short_request = len;
   if (offset == WINDOW)
   {
      memset(dst, 0xff, (size_t)len);
      return 0;
   }
   if (offset < 0 || offset >= FILE_BYTES)
      return 0;
   if (len > 17)
      len = 17;
   if (len > (uint64_t)(FILE_BYTES - offset))
      len = FILE_BYTES - offset;
   memcpy(dst, data + offset, (size_t)len);
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV no_read(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   (void)f;
   (void)dst;
   (void)len;
   return -1;
}

static void short_window(void)
{
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info;
   const uint8_t *ptr = NULL;
   intfstream_t *s;
   iface.read = no_read;
   iface.read_at = short_at;
   info.iface = &iface;
   info.required_interface_version = 6;
   filestream_vfs_init(&info);
   s = intfstream_open_buffered(path, WINDOW);
   CHECK(s != NULL);
   if (s)
   {
      uint8_t buf[64];
      short_calls = 0;
      CHECK(intfstream_read(s, buf, 10) == 10 && same(buf, 0, 10));
      CHECK(intfstream_read(s, buf, 41) == 41 && same(buf, 10, 41));
      CHECK(short_calls == 3 && intfstream_tell(s) == 51);
      /* A wide read reuses seven resident bytes and counts them
       * together with the short direct read. */
      {
         static uint8_t wide[WINDOW + 1];
         CHECK(intfstream_seek(s, 44, SEEK_SET) == 44);
         CHECK(intfstream_read(s, wide, sizeof(wide)) == 24);
         CHECK(short_calls == 4 && short_offset == 51
               && short_request == sizeof(wide) - 7);
         CHECK(same(wide, 44, 24) && intfstream_tell(s) == 68);
         CHECK(intfstream_seek(s, 44, SEEK_SET) == 44);
         CHECK(intfstream_getc(s) == data[44] && short_calls == 4);

         /* A failed direct read leaves the window and the
          * logical cursor intact. */
         CHECK(intfstream_seek(s, WINDOW - 17, SEEK_SET) == WINDOW - 17);
         CHECK(intfstream_getc(s) == data[WINDOW - 17]);
         CHECK(intfstream_read(s, wide, sizeof(wide)) == -1);
         CHECK(short_offset == WINDOW && intfstream_tell(s) == WINDOW - 16);
         CHECK(intfstream_getc(s) == data[WINDOW - 16] && short_calls == 6);
      }
      CHECK(intfstream_seek(s, WINDOW - 17, SEEK_SET) == WINDOW - 17);
      CHECK(intfstream_read(s, buf, 18) == -1);
      CHECK(intfstream_tell(s) == WINDOW - 17);
      CHECK(intfstream_read(s, buf, 17) == 17 && same(buf, WINDOW - 17, 17));
      CHECK(intfstream_seek(s, 0, SEEK_SET) == 0);
      CHECK(intfstream_view(s, WINDOW, &ptr) == 17 && same(ptr, 0, 17));
      CHECK(intfstream_seek(s, WINDOW, SEEK_SET) == WINDOW);
      CHECK(intfstream_view(s, 1, &ptr) == -1);
      CHECK(intfstream_seek(s, 0, SEEK_SET) == 0);
      CHECK(intfstream_getc(s) == data[0]);
      /* A refill near EOF must never ask for a full window. */
      CHECK(intfstream_seek(s, FILE_BYTES - 3, SEEK_SET) == FILE_BYTES - 3);
      CHECK(intfstream_getc(s) == data[FILE_BYTES - 3]);
      CHECK(short_offset == FILE_BYTES - 3 && short_request == 3);
      CHECK(intfstream_view(s, UINT64_MAX, &ptr) == 2
            && same(ptr, FILE_BYTES - 2, 2));
      CHECK(intfstream_getc(s) == EOF && intfstream_tell(s) == FILE_BYTES);
      intfstream_close(s);
      free(s);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

static unsigned status_reads;
static bool status_fail;
static bool status_fail_at_6;
static bool status_seek_fail;

static int64_t RETRO_CALLCONV status_read(struct retro_vfs_file_handle *f,
      void *dst, uint64_t len)
{
   libretro_vfs_implementation_file *file = (libretro_vfs_implementation_file*)f;
   int64_t pos = retro_vfs_file_tell_impl(file);
   int64_t got;
   status_reads++;
   if (status_fail_at_6 && pos >= 6)
      return -1;
   got = retro_vfs_file_read_impl(file, dst, len);
   return !got && status_fail ? -1 : got;
}

static int64_t RETRO_CALLCONV status_seek(struct retro_vfs_file_handle *f,
      int64_t offset, int origin)
{
   if (status_seek_fail)
      return -1;
   return retro_vfs_file_seek_impl((libretro_vfs_implementation_file*)f,
         offset, origin);
}

static void read_status(void)
{
   const char *name = "intfstream_read_status.txt";
   const char text[] = "first\nlast";
   struct retro_vfs_interface iface = {0};
   struct retro_vfs_interface_info info = {6, &iface};
   intfstream_t *s;
   char line[16];
   unsigned fail;

   CHECK(filestream_write_file(name, text, sizeof(text) - 1));
   iface.read = status_read;
   iface.seek = status_seek;
   filestream_vfs_init(&info);
   s = intfstream_open_file(name, RETRO_VFS_FILE_ACCESS_READ, 0);
   CHECK(s);
   if (s)
   {
      for (fail = 0; fail < 2; fail++)
      {
         unsigned reads;
         int64_t pos;
         status_fail = fail != 0;
         intfstream_rewind(s);
         CHECK(!intfstream_error(s));
         CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
         reads = status_reads;
         pos = intfstream_tell(s);
         CHECK(!intfstream_error(s) && !intfstream_error(s)
               && status_reads == reads && intfstream_tell(s) == pos);
         CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "last"));
         CHECK(!intfstream_gets(s, line, sizeof(line)));
         reads = status_reads;
         pos = intfstream_tell(s);
         CHECK((intfstream_error(s) != 0) == status_fail
               && (intfstream_error(s) != 0) == status_fail
               && status_reads == reads && intfstream_tell(s) == pos);
      }
      intfstream_rewind(s);
      CHECK(!intfstream_error(s));
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      status_seek_fail = true;
      intfstream_rewind(s);
      CHECK(intfstream_error(s) && intfstream_tell(s) == 6);
      status_seek_fail = false;
      intfstream_rewind(s);
      CHECK(!intfstream_error(s) && intfstream_tell(s) == 0);
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      intfstream_close(s);
      free(s);
   }
   /* Buffered stream: underlying read failure clears on rewind. */
   s = intfstream_open_buffered(name, 2);
   CHECK(s);
   if (s)
   {
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      CHECK(!intfstream_error(s));
      status_fail_at_6 = true;
      CHECK(intfstream_getc(s) == EOF && intfstream_error(s));
      intfstream_rewind(s);
      CHECK(!intfstream_error(s) && intfstream_tell(s) == 0);
      status_fail_at_6 = false;
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "last"));
      CHECK(intfstream_getc(s) == EOF && !intfstream_error(s));
      intfstream_close(s);
      free(s);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
   /* Buffered stream over native read_at: premature 0-byte read before
    * opening size sets error on both refill and bulk miss, and rewind clears it. */
   s = intfstream_open_buffered(name, 2);
   CHECK(s);
   if (s)
   {
      RFILE *tr = filestream_open(name,
            RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      CHECK(tr && filestream_truncate(tr, 6) == 0);
      if (tr)
         filestream_close(tr);
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      CHECK(!intfstream_error(s));
      CHECK(intfstream_getc(s) == EOF && intfstream_error(s));
      intfstream_rewind(s);
      CHECK(!intfstream_error(s));
      CHECK(intfstream_seek(s, 6, SEEK_SET) == 6);
      CHECK(intfstream_read(s, line, 4) == -1 && intfstream_error(s));
      CHECK(filestream_write_file(name, text, sizeof(text) - 1));
      intfstream_rewind(s);
      CHECK(!intfstream_error(s));
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "first\n"));
      CHECK(intfstream_gets(s, line, sizeof(line)) && !strcmp(line, "last"));
      CHECK(intfstream_getc(s) == EOF && !intfstream_error(s));
      intfstream_close(s);
      free(s);
   }
   filestream_delete(name);
}

int main(void)
{
   intfstream_t *s;
   RFILE        *f;
   uint64_t      i;
   int           positional;
   uint8_t       one;

   for (i = 0; i < FILE_BYTES; i++)
      data[i] = at(i);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(f && filestream_write(f, data, FILE_BYTES) == FILE_BYTES);
   filestream_close(f);

   short_window();
   crc_budgets();
   read_status();

   /* threads only where the file reads at offsets */
   f          = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   positional = f && filestream_read_at(f, &one, 1, 0) == 1;
   filestream_close(f);

   if ((s = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      crc_steps(s);
      contract(s, "file");
      direct_contract(s, positional);
#ifdef HAVE_THREADS
      if (positional)
         threads(s, "file");
#endif
      intfstream_close(s);
      free(s);
   }
   else
      failures++;

   if ((s = intfstream_open_buffered(path, WINDOW)))
   {
      crc_steps(s);
      contract(s, "buffered");
      direct_contract(s, positional);
      buffered_window(s);
#ifdef HAVE_THREADS
      if (positional)
         threads(s, "buffered");
#endif
      intfstream_close(s);
      free(s);
   }
   else
      failures++;

   if ((s = intfstream_open_memory(data, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE, FILE_BYTES)))
   {
      crc_steps(s);
      contract(s, "memory");
      direct_contract(s, 1);
#ifdef HAVE_THREADS
      threads(s, "memory");
#endif
      intfstream_close(s);
      free(s);
   }
   else
      failures++;

   /* the descriptor path the scanner's readers open */
   if ((s = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
   {
      crc_steps(s);
      contract(s, "descriptor");
      direct_contract(s, positional);
      intfstream_close(s);
      free(s);
   }
   else
      failures++;

   stream_lines(0);
   memory_view_resize();

   /* An oversized window is bounded by the file, including at EOF. */
   s = intfstream_open_buffered(path, UINT64_MAX);
   CHECK(s != NULL);
   if (s)
   {
      crc_steps(s);
      intfstream_close(s);
      free(s);
   }
   /* Split CRLF, embedded NULs and the final line at each boundary. */
   for (i = 1; i <= 16; i++)
      stream_lines((size_t)i);
   CHECK(filestream_write_file(path, data, 0));
   s = intfstream_open_buffered(path, UINT64_MAX);
   CHECK(s != NULL);
   if (s)
   {
      uint32_t sum = 1;
      CHECK(intfstream_get_crc(s, &sum) && !sum);
      intfstream_close(s);
      free(s);
   }



   remove(path);
   printf("intfstream read_at: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
