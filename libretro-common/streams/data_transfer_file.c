/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (data_transfer_file.c).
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


/* The file side of data_transfer: formats/data_transfer.c reads only
 * through its reader callback, and this opens the file, supplies the
 * reader and closes the file with the transfer. */

#include <stdint.h>
#include <stdlib.h>

#include <streams/file_stream.h>
#include <streams/data_transfer_file.h>

/* A transfer reader treats a short result as terminal. Keep positive
 * short file reads in the destination and request just the remainder. */
static int64_t data_transfer_file_read(RFILE *f, uint8_t *dst, int64_t len)
{
   int64_t done = 0;
   do
   {
      int64_t got = filestream_read(f, dst + done, len - done);
      if (got > len - done)
         return -1;
      if (got <= 0)
         return done ? done : got;
      done += got;
   } while (done < len);
   return done;
}

/* Keep the retry loop's extra live registers off full reads. */
#if defined(__GNUC__) && (__GNUC__ >= 4)
__attribute__((noinline))
#endif
static int64_t data_transfer_file_read_slow(RFILE *f, int64_t offset,
      uint8_t *dst, int64_t len, int64_t got)
{
   if (got < 0)
   {
      if (filestream_seek(f, offset,
               RETRO_VFS_SEEK_POSITION_START) < 0)
         return -1;
      return data_transfer_file_read(f, dst, len);
   }
   if (got > len)
      return -1;
   /* The request is bounded by the signed file length at open.
    * Stay positional after progress so the stream cursor is untouched. */
   if (!got)
      return 0;
   while (got < len)
   {
      int64_t n = filestream_read_at(f, dst + got, len - got,
            offset + got);
      if (n <= 0 || n > len - got)
         break;
      got += n;
   }
   return got;
}

static int64_t data_transfer_file_read_at(void *ud, uint64_t offset,
      uint8_t *dst, size_t bytes)
{
   RFILE  *f = (RFILE*)ud;
   int64_t len = (int64_t)bytes;
   int64_t got;
   if (offset > (uint64_t)INT64_MAX)
      return -1;
   got = filestream_read_at(f, dst, len, (int64_t)offset);
   if (got != len)
      return data_transfer_file_read_slow(f, (int64_t)offset, dst, len, got);
   return got;
}

static void data_transfer_file_release(void *ud)
{
   filestream_close((RFILE*)ud);
}

/* The file at @path and its length, or NULL */
static RFILE *data_transfer_file_open(const char *path, size_t *len)
{
   int64_t l;
   RFILE  *f;
   if (!path || !(f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return NULL;
   l = filestream_get_size(f);
   if (l <= 0 || (uint64_t)l > SIZE_MAX)
   {
      filestream_close(f);
      return NULL;
   }
   *len = (size_t)l;
   return f;
}

#ifdef HAVE_ZIP_ASSETS
/* Ask only for an existing view. Opening an ordinary loose file must
 * not force a mapping. The transfer keeps the stream (and therefore
 * the archive generation and decoded entry) alive until teardown. */
static data_transfer_t *data_transfer_file_view(RFILE *f, size_t len,
      bool window)
{
   int64_t size;
   const uint8_t *data = filestream_get_mapped_ptr(f, &size);
   if (!data || size != (int64_t)len)
      return NULL;
   return window
      ? data_transfer_window_from_view(data, len, f, data_transfer_file_release)
      : data_transfer_from_view(data, len, f, data_transfer_file_release);
}
#endif

data_transfer_t *data_transfer_open_prefix(const char *path,
      size_t commit_cap)
{
   data_transfer_t *dt;
   size_t           len = 0;
   RFILE           *f   = data_transfer_file_open(path, &len);
   if (!f)
      return NULL;
#ifdef HAVE_ZIP_ASSETS
   if (!commit_cap && (dt = data_transfer_file_view(f, len, false)))
      return dt;
#endif
   if (!(dt = data_transfer_open_prefix_reader(len, commit_cap,
               data_transfer_file_read_at, f)))
   {
      filestream_close(f);
      return NULL;
   }
   data_transfer_set_release(dt, data_transfer_file_release);
   return dt;
}

data_transfer_t *data_transfer_open_window(const char *path, size_t keep)
{
   return data_transfer_open_window_ex(path, keep, 0);
}

data_transfer_t *data_transfer_open_window_ex(const char *path, size_t keep,
      size_t first_read)
{
   data_transfer_t *dt;
   size_t           len = 0;
   RFILE           *f   = data_transfer_file_open(path, &len);
   if (!f)
      return NULL;
#ifdef HAVE_ZIP_ASSETS
   if ((dt = data_transfer_file_view(f, len, true)))
      return dt;
#endif
   /* A single read would commit the whole reservation. Avoid the
    * reserve/commit/release cycle and let the view own the bytes.
    * An incomplete file falls back to the normal offset reader. */
   if (len <= first_read)
   {
      uint8_t *buf = (uint8_t*)malloc(len);
      if (buf)
      {
         if (data_transfer_file_read(f, buf, (int64_t)len) == (int64_t)len
               && (dt = data_transfer_window_from_view(buf, len, buf, free)))
         {
            filestream_close(f);
            return dt;
         }
         free(buf);
      }
   }
   if (!(dt = data_transfer_open_window_reader(len, keep,
               data_transfer_file_read_at, f)))
   {
      filestream_close(f);
      return NULL;
   }
   data_transfer_set_release(dt, data_transfer_file_release);
   return dt;
}
