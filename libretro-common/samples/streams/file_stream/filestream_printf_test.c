/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (filestream_printf_test.c).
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

/* filestream_printf(): a line of any length is written whole, lines
 * after a long one on the same stream too, and two threads printing to
 * two files at once each write only their own. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <rthreads/rthreads.h>
#define SKIP_STDIO_REDEFINES
#include <streams/file_stream_transforms.h>

#define LINES 2000

static int fails;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL: %s\n", msg); \
         fails++; \
      } \
   } while (0)

static char *slurp(const char *path, int64_t *len)
{
   void *buf = NULL;
   if (!filestream_read_file(path, &buf, len))
      return NULL;
   return (char*)buf;
}

/* @len octets of text and "|end\n" in one call, then a short line */
static bool long_line(const char *path, size_t len)
{
   char    *text = (char*)malloc(len + 1);
   char    *back;
   int64_t  got  = 0;
   RFILE   *f;
   bool     ok;
   size_t   i;

   if (!text)
      return false;
   for (i = 0; i < len; i++)
      text[i] = (char)('a' + i % 26);
   text[len] = '\0';
   if (!(f = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      free(text);
      return false;
   }
   ok = filestream_printf(f, "%s|%s\n", text, "end") == (int)len + 5
     && filestream_printf(f, "%d\n", 42) == 3;
   filestream_close(f);
   back = slurp(path, &got);
   ok   = ok && back && got == (int64_t)len + 8
            && !memcmp(back, text, len)
            && !memcmp(back + len, "|end\n42\n", 8);
   free(back);
   free(text);
   filestream_delete(path);
   return ok;
}

struct writer
{
   const char *path;
   char        tag;
   bool        ok;
};

static void write_lines(void *data)
{
   struct writer *w = (struct writer*)data;
   RFILE *f = filestream_open(w->path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   int    i;

   w->ok = f != NULL;
   for (i = 0; w->ok && i < LINES; i++)
      w->ok = filestream_printf(f, "%c%05d%c%c%c%c%c%c%c%c\n", w->tag, i,
            w->tag, w->tag, w->tag, w->tag, w->tag, w->tag, w->tag, w->tag)
         == 15;
   filestream_close(f);
}

static bool lines_are(const char *path, char tag)
{
   int64_t got  = 0;
   char   *back = slurp(path, &got);
   char    want[16];
   bool    ok   = back && got == (int64_t)LINES * 15;
   int     i;

   for (i = 0; ok && i < LINES; i++)
   {
      sprintf(want, "%c%05d%c%c%c%c%c%c%c%c\n", tag, i,
            tag, tag, tag, tag, tag, tag, tag, tag);
      ok = !memcmp(back + (size_t)i * 15, want, 15);
   }
   free(back);
   filestream_delete(path);
   return ok;
}

static unsigned calls, fault;
static size_t accepted;
static char captured[4096];

static int64_t RETRO_CALLCONV write_piece(struct retro_vfs_file_handle *file,
      const void *buf, uint64_t len)
{
   (void)file;
   if (++calls == 2 && fault)
      return fault == 1 ? 0 : fault == 2 ? -1 : (int64_t)len + 1;
   if (len > 7)
      len = 7;
   if (len > sizeof(captured) - accepted)
      return -1;
   memcpy(captured + accepted, buf, (size_t)len);
   accepted += (size_t)len;
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV read_piece(struct retro_vfs_file_handle *file,
      void *buf, uint64_t len)
{
   (void)file;
   if (++calls == 2 && fault)
      return fault == 1 ? 0 : fault == 2 ? -1 : (int64_t)len + 1;
   if (len > 7)
      len = 7;
   if (len > sizeof(captured) - accepted)
      return -1;
   memcpy(buf, captured + accepted, (size_t)len);
   accepted += (size_t)len;
   return (int64_t)len;
}

/* Seven-byte transfers split four-byte elements. A failure on the
 * second call must report just the one complete element. */
static void test_elements(RFILE *f)
{
   static const char text[] = "0123456789abcdef";
   char buf[16];
   calls = 0;
   CHECK(!rfread(buf, SIZE_MAX, 2, f) && !rfwrite(text, 2, SIZE_MAX, f)
         && !rfread(buf, 0, 3, f) && !rfwrite(text, 4, 0, f)
         && !rfgets(buf, -1, f) && !calls, "invalid sizes skip VFS calls");
   for (fault = 0; fault <= 3; fault++)
   {
      int expected = fault ? 1 : 4;
      size_t bytes = fault ? 7 : 16;
      calls = 0;
      accepted = 0;
      CHECK(rfwrite(text, 4, 4, f) == expected && accepted == bytes
            && !memcmp(captured, text, bytes), "write complete elements");
      calls = 0;
      accepted = 0;
      memset(buf, 0, sizeof(buf));
      CHECK(rfread(buf, 4, 4, f) == expected && accepted == bytes
            && !memcmp(buf, text, bytes), "read complete elements");
   }
   fault = 2;
   calls = 1;
   CHECK(!rfread(buf, 4, 4, f), "failed first read returns zero");
   calls = 1;
   CHECK(!rfwrite(text, 4, 4, f), "failed first write returns zero");
   fault = 0;
}

static void test_short_writes(void)
{
   const char *path = "filestream_printf_partial.txt";
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {FILESTREAM_REQUIRED_VFS_VERSION, &v};
   RFILE *f;
   v.read = read_piece;
   v.write = write_piece;
   filestream_vfs_init(&info);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE, 0);
   CHECK(f, "open for short writes");
   if (f)
   {
      int width;
      test_elements(f);
      for (width = 1022; width <= 4094; width += 32)
      {
         int i;
         accepted = 0;
         CHECK(filestream_printf(f, "%0*d!", width, 7) == width + 1
               && accepted == (size_t)width + 1
               && captured[width - 1] == '7' && captured[width] == '!',
               "a growing line survives short writes");
         for (i = 0; i < width - 1 && captured[i] == '0'; i++)
            ;
         CHECK(i == width - 1, "padding survived short writes");
      }
      for (fault = 1; fault <= 3; fault++)
      {
         calls = 0;
         accepted = 0;
         CHECK(filestream_printf(f, "%s", "abcdefghijk") == -1
               && calls == 2 && accepted == 7, "failed retry stops the line");
      }
      filestream_close(f);
      filestream_delete(path);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

static const char scan_text[] = "123456789 987654321!";

static int64_t RETRO_CALLCONV scan_read(struct retro_vfs_file_handle *file,
      void *buf, uint64_t len)
{
   size_t left = sizeof(scan_text) - 1 - accepted;
   (void)file;
   if (len > 7)
      len = 7;
   if (len > left)
      len = left;
   memcpy(buf, scan_text + accepted, (size_t)len);
   accepted += (size_t)len;
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV scan_tell(struct retro_vfs_file_handle *file)
{
   (void)file;
   return (int64_t)accepted;
}

static int64_t RETRO_CALLCONV scan_seek(struct retro_vfs_file_handle *file,
      int64_t off, int whence)
{
   (void)file;
   if (whence != RETRO_VFS_SEEK_POSITION_START
         || off < 0 || (uint64_t)off >= sizeof(scan_text))
      return -1;
   accepted = (size_t)off;
   return off;
}

static void test_scan_short_reads(void)
{
   const char *path = "filestream_scan_short.txt";
   struct retro_vfs_interface v = {0};
   struct retro_vfs_interface_info info = {FILESTREAM_REQUIRED_VFS_VERSION, &v};
   RFILE *f;
   v.read = scan_read;
   v.tell = scan_tell;
   v.seek = scan_seek;
   accepted = 0;
   filestream_vfs_init(&info);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE, 0);
   CHECK(f, "open for short scans");
   if (f)
   {
      int value = 0;
      CHECK(filestream_scanf(f, "%d", &value) == 1 && value == 123456789
            && filestream_tell(f) == 9, "first token spans short reads");
      CHECK(filestream_scanf(f, "%d", &value) == 1 && value == 987654321
            && filestream_getc(f) == '!' && filestream_getc(f) == EOF,
            "second token and trailing delimiter survive short reads");
      filestream_rewind(f);
      CHECK(filestream_scanf(f, "%d", &value) == 1 && value == 123456789,
            "rewinding after EOF starts a new scan window");
      filestream_close(f);
      filestream_delete(path);
   }
   info.iface = NULL;
   filestream_vfs_init(&info);
}

static void test_scan_window(void)
{
   const char *path = "filestream_scan_window.txt";
   static char text[5 * FILESTREAM_SCANF_WINDOW];
   static char token[FILESTREAM_SCANF_WINDOW];
   RFILE *f;
   int value = 0;
   size_t i;

   memset(text, 'x', FILESTREAM_SCANF_WINDOW - 1);
   text[FILESTREAM_SCANF_WINDOW - 1] = '!';
   for (i = FILESTREAM_SCANF_WINDOW; i < sizeof(text); i += 4)
      memcpy(text + i, " 123", 4);
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ_WRITE, 0);
   CHECK(f, "open formatted update stream");
   if (!f)
      return;
   CHECK(filestream_printf(f, "%c", '#') == 1
         && filestream_write(f, text, sizeof(text)) == sizeof(text),
         "write a scan window and successive numbers");
   filestream_rewind(f);
   CHECK(filestream_getc(f) == '#' && filestream_scanf(f, "%s", token) == 1
         && strlen(token) == FILESTREAM_SCANF_WINDOW - 1
         && !memcmp(token, text, FILESTREAM_SCANF_WINDOW - 1),
         "conversion stops at the window limit");
   CHECK(filestream_scanf(f, "%d", &value) == 0
         && filestream_tell(f) == FILESTREAM_SCANF_WINDOW
         && filestream_getc(f) == '!', "failed scan preserves the next byte");
   for (i = FILESTREAM_SCANF_WINDOW; i < sizeof(text); i += 4)
      if (filestream_scanf(f, "%d", &value) != 1 || value != 123)
         break;
   CHECK(i == sizeof(text) && filestream_scanf(f, "%d", &value) == EOF,
         "scan across read-ahead boundaries to EOF");
   CHECK(filestream_printf(f, "%d", 42) == 2,
         "reuse scan scratch for formatted output");
   filestream_close(f);
   filestream_delete(path);
}

int main(void)
{
   struct writer a, b;
   sthread_t    *ta, *tb;

   test_short_writes();
   test_scan_window();
   test_scan_short_reads();
   CHECK(long_line("filestream_printf_short.txt", 10),
         "a short line is written whole");
   CHECK(long_line("filestream_printf_edge.txt", 1019),
         "a line one octet past the first buffer is written whole");
   CHECK(long_line("filestream_printf_long.txt", 20000),
         "a line longer than any fixed buffer is written whole");

   a.path = "filestream_printf_a.txt"; a.tag = 'A'; a.ok = false;
   b.path = "filestream_printf_b.txt"; b.tag = 'B'; b.ok = false;
   ta = sthread_create(write_lines, &a);
   tb = sthread_create(write_lines, &b);
   if (!ta || !tb)
   {
      printf("FAIL: no threads\n");
      return 1;
   }
   sthread_join(ta);
   sthread_join(tb);
   CHECK(a.ok && b.ok, "both threads print every line");
   CHECK(lines_are(a.path, 'A') && lines_are(b.path, 'B'),
         "each file holds only its own thread's lines");

   if (fails)
   {
      printf("%d FAIL\n", fails);
      return 1;
   }
   printf("filestream_printf_test: PASS\n");
   return 0;
}
