/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (memory_stream_internal.h).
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

#ifndef LIBRETRO_MEMORY_STREAM_INTERNAL_H
#define LIBRETRO_MEMORY_STREAM_INTERNAL_H

#include <stdio.h>
#include <string.h>
#include <retro_inline.h>
#include <streams/memory_stream.h>

/* The stream owns its cursor, never the caller's backing buffer. */
struct memstream
{
   uint64_t size;
   uint64_t ptr;
   uint64_t max_ptr;
   uint8_t *buf;
   unsigned writing;
};

static INLINE int memstream_buffer_valid(const uint8_t *buf, uint64_t size)
{
   return size <= SIZE_MAX && (buf || !size);
}

static INLINE int memstream_bind(memstream_t *stream, uint8_t *buf,
      uint64_t size, unsigned writing)
{
   if (!stream || !memstream_buffer_valid(buf, size))
      return 0;
   stream->ptr     = 0;
   stream->max_ptr = 0;
   stream->writing = writing;
   stream->buf     = buf;
   stream->size    = size;
   return 1;
}

static INLINE int64_t memstream_seek_internal(memstream_t *stream, int64_t offset, int whence)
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

static INLINE int memstream_getc_internal(memstream_t *stream)
{
   uint64_t pos = stream->ptr;
   if (pos >= stream->size)
      return EOF;
   stream->ptr = pos + 1;
   stream->max_ptr = stream->ptr > stream->max_ptr
         ? stream->ptr : stream->max_ptr;
   return stream->buf[pos];
}

static INLINE void memstream_putc_internal(memstream_t *stream, int c)
{
   if (stream->ptr < stream->size)
      stream->buf[stream->ptr++] = c;

   if (stream->ptr > stream->max_ptr)
      stream->max_ptr = stream->ptr;
}

static INLINE int64_t memstream_view_internal(memstream_t *stream, uint64_t len,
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

/* The caller must supply at least one byte. For short fields, fixed-size
 * copies from the two ends cover the field without reading beyond it.
 * The stores may overlap each other and write the same bytes. */
static INLINE void stream_copy_resident(uint8_t *dst,
      const uint8_t *src, size_t n)
{
   if (n > 128)
      memcpy(dst, src, n);
   else if (n <= 16)
   {
      if (n > 8)
      {
         memcpy(dst, src, 8);
         memcpy(dst + n - 8, src + n - 8, 8);
      }
      else if (n >= 4)
      {
         memcpy(dst, src, 4);
         memcpy(dst + n - 4, src + n - 4, 4);
      }
      else
      {
         dst[0] = src[0];
         dst[n >> 1] = src[n >> 1];
         dst[n - 1] = src[n - 1];
      }
   }
   else if (n <= 32)
   {
      memcpy(dst, src, 16);
      memcpy(dst + n - 16, src + n - 16, 16);
   }
   else if (n <= 64)
   {
      memcpy(dst, src, 32);
      memcpy(dst + n - 32, src + n - 32, 32);
   }
   else
   {
      memcpy(dst, src, 64);
      memcpy(dst + n - 64, src + n - 64, 64);
   }
}

/* The line readers handle single bytes before searching for a newline.
 * Each remaining fragment contains at least two bytes. */
static INLINE void stream_copy_line_fragment(char *dst,
      const uint8_t *src, size_t n)
{
   if (n > 64)
      memcpy(dst, src, n);
   else if (n >= 4)
      stream_copy_resident((uint8_t*)dst, src, n);
   else
   {
      memcpy(dst, src, 2);
      dst[n - 1] = (char)src[n - 1];
   }
}

#endif
