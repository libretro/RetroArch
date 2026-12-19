/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (memory_stream.c).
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory_stream_internal.h"

memstream_t *memstream_open(uint8_t *buf, uint64_t size, unsigned writing)
{
   memstream_t *stream;

   stream = (memstream_t*)malloc(sizeof(*stream));

   if (!stream)
      return NULL;

   stream->ptr       = 0;
   stream->max_ptr   = 0;
   stream->writing   = writing;
   stream->buf       = buf;
   stream->size      = size;

   return stream;
}

void memstream_close(memstream_t *stream)
{
   if (!stream)
      return;

   free(stream);
}

uint64_t memstream_get_ptr(memstream_t *stream)
{
   return stream->ptr;
}

int64_t memstream_view(memstream_t *stream, uint64_t len,
      const uint8_t **ptr)
{
   uint64_t avail;
   if (!stream || stream->ptr >= stream->size)
      return 0;
   avail = stream->size - stream->ptr;
   if (len > avail)
      len = avail;
   *ptr         = stream->buf + stream->ptr;
   stream->ptr += len;
   if (stream->ptr > stream->max_ptr)
      stream->max_ptr = stream->ptr;
   return (int64_t)len;
}

void memstream_set_buffer(memstream_t *stream, uint8_t *buf, uint64_t size,
      unsigned writing)
{
   stream->ptr     = 0;
   stream->max_ptr = 0;
   stream->writing = writing;
   stream->buf     = buf;
   stream->size    = size;
}

uint64_t memstream_get_size(memstream_t *stream)
{
   return stream->size;
}

uint64_t memstream_read(memstream_t *stream, void *data, uint64_t bytes)
{
   uint64_t pos, avail;

   if (!stream)
      return 0;
   pos   = stream->ptr;
   avail = stream->size - pos;
   if (bytes > avail)
      bytes = avail;

   stream->ptr = pos + bytes;
   stream->max_ptr = stream->ptr > stream->max_ptr
         ? stream->ptr : stream->max_ptr;
   /* Use the library copy for larger memory transfers. */
   if (bytes > 64)
      memcpy(data, stream->buf + pos, (size_t)bytes);
   else if (bytes)
      stream_copy_resident((uint8_t*)data, stream->buf + pos, (size_t)bytes);
   return bytes;
}

int64_t memstream_read_at(memstream_t *stream, void *data, uint64_t bytes,
      int64_t offset)
{
   uint64_t avail;
   if (!stream || offset < 0)
      return -1;
   if ((uint64_t)offset >= stream->size || !bytes)
      return 0;
   avail = stream->size - (uint64_t)offset;
   if (bytes > avail)
      bytes = avail;
   if (bytes > 128)
      memcpy(data, stream->buf + offset, (size_t)bytes);
   else
      stream_copy_resident((uint8_t*)data, stream->buf + offset, (size_t)bytes);
   return (int64_t)bytes;
}

uint64_t memstream_write(memstream_t *stream,
      const void *data, uint64_t bytes)
{
   uint64_t pos, avail;

   if (!stream)
      return 0;
   pos   = stream->ptr;
   avail = stream->size - pos;
   if (bytes > avail)
      bytes = avail;

   stream->ptr = pos + bytes;
   stream->max_ptr = stream->ptr > stream->max_ptr
         ? stream->ptr : stream->max_ptr;
   if (bytes > 128)
      memcpy(stream->buf + pos, data, (size_t)bytes);
   else if (bytes)
      stream_copy_resident(stream->buf + pos,
            (const uint8_t*)data, (size_t)bytes);
   return bytes;
}

int64_t memstream_seek(memstream_t *stream, int64_t offset, int whence)
{
   uint64_t ptr;

   switch (whence)
   {
      case SEEK_SET:
         ptr = offset;
         break;
      case SEEK_CUR:
         ptr = stream->ptr + offset;
         break;
      case SEEK_END:
         ptr = (stream->writing ? stream->max_ptr : stream->size) + offset;
         break;
      default:
         return -1;
   }

   if (ptr <= stream->size)
   {
      stream->ptr = ptr;
      return 0;
   }

   return -1;
}

void memstream_rewind(memstream_t *stream)
{
   memstream_seek(stream, 0L, SEEK_SET);
}

uint64_t memstream_pos(memstream_t *stream) { return stream->ptr; }

char *memstream_gets(memstream_t *stream, char *s, size_t len)
{
   const uint8_t *start, *nl;
   size_t n;

   if (!stream || !s || !len)
      return NULL;
   if (len == 1 || stream->ptr >= stream->size)
   {
      s[0] = '\0';
      return len == 1 ? s : NULL;
   }

   n = len - 1;
   if (n > stream->size - stream->ptr)
      n = (size_t)(stream->size - stream->ptr);
   start = stream->buf + stream->ptr;
   /* A blank line or a one-byte window needs neither library call. */
   if (*start == '\n' || n == 1)
   {
      s[0] = (char)*start;
      n = 1;
   }
   else
   {
      if ((nl = (const uint8_t*)memchr(start, '\n', n)))
         n = (size_t)(nl - start) + 1;
      if (n > 64)
         memcpy(s, start, n);
      else if (n >= 4)
         stream_copy_resident((uint8_t*)s, start, n);
      else
      {
         memcpy(s, start, 2);
         s[n - 1] = (char)start[n - 1];
      }
   }
   s[n] = '\0';
   stream->ptr += n;
   if (stream->ptr > stream->max_ptr)
      stream->max_ptr = stream->ptr;
   return s;
}

int memstream_getc(memstream_t *stream)
{
   uint64_t pos = stream->ptr;
   if (pos >= stream->size)
      return EOF;
   stream->ptr = pos + 1;
   stream->max_ptr = stream->ptr > stream->max_ptr
         ? stream->ptr : stream->max_ptr;
   return stream->buf[pos];
}

void memstream_putc(memstream_t *stream, int c)
{
   if (stream->ptr < stream->size)
      stream->buf[stream->ptr++] = c;

   if (stream->ptr > stream->max_ptr)
      stream->max_ptr = stream->ptr;
}
