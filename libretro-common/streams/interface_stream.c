/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (interface_stream.c).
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

#include <stdlib.h>

#include <string.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include "memory_stream_internal.h"
#ifdef HAVE_CHD
#include <streams/chd_stream.h>
#endif
#if defined(HAVE_COMPRESSION)
#include <streams/rzip_stream.h>
#endif
#include <encodings/crc32.h>

struct intfstream_internal
{
   /* Only one backend is active. The memory cursor lives here and
    * borrows the caller's bytes for the lifetime of the binding. */
   union
   {
      RFILE *file;
      memstream_t memory;
#ifdef HAVE_CHD
      struct
      {
         chdstream_t *fp;
         int32_t track;
      } chd;
#endif
#ifdef HAVE_COMPRESSION
      rzipstream_t *rzip;
#endif
      struct
      {
         RFILE   *fp;
         uint8_t *buf;
         uint64_t cap;
         uint64_t lo;   /* file offset of buf[0] */
         uint64_t hi;   /* one past the last resident byte */
         uint64_t pos;  /* logical read position */
         uint64_t size;
         bool     error;
      } buffered;
   } u;
   /* Scratch for sequential reads and CRC on streams whose bytes are not
    * addressable: allocated on the first step, kept for the rest,
    * freed with the stream.  It used to malloc 256 KB per step. */
   uint8_t *read_scratch;
   enum intfstream_type type;
   uint32_t read_capacity;
};

/* Bound every resident span by the opening length even if the file
 * grows. A short read still provides a usable span. */
static INLINE bool intfstream_buffered_fill(intfstream_internal_t *intf, uint64_t pos)
{
   int64_t got;
   uint64_t want;
   if (pos >= intf->u.buffered.size)
      return false;
   want = intf->u.buffered.size - pos;
   if (want > intf->u.buffered.cap)
      want = intf->u.buffered.cap;

   /* A failed backend may already have overwritten the old bytes. */
   intf->u.buffered.hi = intf->u.buffered.lo;
   if ((got = filestream_read_at(intf->u.buffered.fp, intf->u.buffered.buf,
               (int64_t)want, (int64_t)pos)) < 0)
   {
      if (filestream_seek(intf->u.buffered.fp, (int64_t)pos,
               RETRO_VFS_SEEK_POSITION_START) < 0)
      {
         intf->u.buffered.error = true;
         return false;
      }
      got = filestream_read(intf->u.buffered.fp, intf->u.buffered.buf,
            (int64_t)want);
   }
   if (got <= 0 || (uint64_t)got > want)
   {
      intf->u.buffered.error = true;
      return false;
   }

   intf->u.buffered.lo = pos;
   intf->u.buffered.hi = pos + (uint64_t)got;
   return true;
}

intfstream_t *intfstream_open_buffered(const char *path, uint64_t window)
{
   intfstream_internal_t *fd = NULL;
   RFILE                 *fp = NULL;
   int64_t                sz;

   if (!path || !*path || !window)
      return NULL;

   if (!(fp = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return NULL;

   if ((sz = filestream_get_size(fp)) < 0)
   {
      filestream_close(fp);
      return NULL;
   }

   /* No refill can use more than the file's opening length. */
   if (window > (uint64_t)sz)
      window = (uint64_t)sz;
   if (window > SIZE_MAX - sizeof(*fd)
         || !(fd = (intfstream_internal_t*)malloc(sizeof(*fd) + (size_t)window)))
   {
      filestream_close(fp);
      return NULL;
   }

   memset(fd, 0, sizeof(*fd));
   fd->type            = INTFSTREAM_BUFFERED;
   fd->u.buffered.fp   = fp;
   fd->u.buffered.buf  = (uint8_t*)(fd + 1);
   fd->u.buffered.cap  = window;
   fd->u.buffered.size = (uint64_t)sz;
   return fd;
}

int64_t intfstream_get_size(intfstream_internal_t *intf)
{
   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_get_size(intf->u.file);
      case INTFSTREAM_MEMORY:
         return (int64_t)intf->u.memory.size;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
        return chdstream_get_size(intf->u.chd.fp);
#else
        break;
#endif
      case INTFSTREAM_BUFFERED:
         return (int64_t)intf->u.buffered.size;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_get_size(intf->u.rzip);
#else
         break;
#endif
   }

   return 0;
}

bool intfstream_resize(intfstream_internal_t *intf,
      intfstream_info_t *info)
{
   if (!intf || !info || intf->type != INTFSTREAM_MEMORY)
      return false;
   return memstream_bind(&intf->u.memory, info->memory.buf.data,
         info->memory.buf.size, info->memory.writable);
}

bool intfstream_open(intfstream_internal_t *intf, const char *path,
      unsigned mode, unsigned hints)
{
   if (!intf)
      return false;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         intf->u.file = filestream_open(path, mode, hints);
         if (!intf->u.file)
            return false;
         break;
      case INTFSTREAM_MEMORY:
         break;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         intf->u.chd.fp = chdstream_open(path, intf->u.chd.track);
         if (!intf->u.chd.fp)
            return false;
         break;
#else
         return false;
#endif
      case INTFSTREAM_BUFFERED:
         if (!intf->u.buffered.fp)
            return false;
         break;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         intf->u.rzip = rzipstream_open(path, mode);
         if (!intf->u.rzip)
            return false;
         break;
#else
         return false;
#endif
   }

   return true;
}

int intfstream_flush(intfstream_internal_t *intf)
{
   if (!intf)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_flush(intf->u.file);
      case INTFSTREAM_MEMORY:
      case INTFSTREAM_CHD:
      case INTFSTREAM_BUFFERED:
         return 0;   /* read-only */
      case INTFSTREAM_RZIP:
         /* Should we stub this for these interfaces? */
         break;
   }

   return 0;
}

int intfstream_close(intfstream_internal_t *intf)
{
   if (!intf)
      return -1;

   if (intf->read_scratch)
   {
      free(intf->read_scratch);
      intf->read_scratch = NULL;
      intf->read_capacity = 0;
   }

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         if (intf->u.file)
            return filestream_close(intf->u.file);
         return 0;
      case INTFSTREAM_MEMORY:
         return 0;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         if (intf->u.chd.fp)
            chdstream_close(intf->u.chd.fp);
#endif
         return 0;
      case INTFSTREAM_BUFFERED:
         if (intf->u.buffered.fp)
            filestream_close(intf->u.buffered.fp);
         /* The window is part of the stream allocation. */
         intf->u.buffered.fp  = NULL;
         intf->u.buffered.buf = NULL;
         return 0;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         if (intf->u.rzip)
            return rzipstream_close(intf->u.rzip);
#endif
         return 0;
   }

   return -1;
}

void *intfstream_init(intfstream_info_t *info)
{
   intfstream_internal_t *intf = NULL;
   if (!info)
      return NULL;

   if (info->type == INTFSTREAM_MEMORY
         && !memstream_buffer_valid(info->memory.buf.data, info->memory.buf.size))
      return NULL;

   if (!(intf = (intfstream_internal_t*)malloc(sizeof(*intf))))
      return NULL;

   intf->type        = info->type;
   intf->read_scratch = NULL;
   intf->read_capacity = 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         intf->u.file = NULL;
         break;
      case INTFSTREAM_MEMORY:
         memstream_bind(&intf->u.memory, info->memory.buf.data,
               info->memory.buf.size, info->memory.writable);
         break;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         intf->u.chd.fp    = NULL;
         intf->u.chd.track = info->chd.track;
         break;
#else
         free(intf);
         return NULL;
#endif
      case INTFSTREAM_BUFFERED:
         memset(&intf->u.buffered, 0, sizeof(intf->u.buffered));
         break;
      case INTFSTREAM_RZIP:
#ifdef HAVE_COMPRESSION
         intf->u.rzip = NULL;
#endif
         break;
   }

   return intf;
}

int64_t intfstream_seek(
      intfstream_internal_t *intf, int64_t offset, int whence)
{
   if (!intf)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         {
            int seek_position;
            switch (whence)
            {
               case SEEK_SET:
                  seek_position = RETRO_VFS_SEEK_POSITION_START;
                  break;
               case SEEK_CUR:
                  seek_position = RETRO_VFS_SEEK_POSITION_CURRENT;
                  break;
               case SEEK_END:
                  seek_position = RETRO_VFS_SEEK_POSITION_END;
                  break;
               default:
                  return -1;
            }
            return (int64_t)filestream_seek(intf->u.file, (int64_t)offset,
                  seek_position);
         }
      case INTFSTREAM_MEMORY:
         return memstream_seek_internal(&intf->u.memory, offset, whence);
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         return (int64_t)chdstream_seek(intf->u.chd.fp, offset, whence);
#else
         break;
#endif
      case INTFSTREAM_BUFFERED:
         {
            int64_t origin;
            switch (whence)
            {
               case RETRO_VFS_SEEK_POSITION_START:
                  origin = 0;
                  break;
               case RETRO_VFS_SEEK_POSITION_CURRENT:
                  origin = (int64_t)intf->u.buffered.pos;
                  break;
               case RETRO_VFS_SEEK_POSITION_END:
                  origin = (int64_t)intf->u.buffered.size;
                  break;
               default:
                  return -1;
            }
            if (offset < -origin || offset > (int64_t)intf->u.buffered.size - origin)
               return -1;
            /* Purely logical: a seek back into the window costs
             * nothing, and one outside it is paid for by the refill
             * on the next read rather than here. */
            intf->u.buffered.pos = (uint64_t)(origin + offset);
            return (int64_t)intf->u.buffered.pos;
         }
      case INTFSTREAM_RZIP:
         /* Unsupported */
         break;
   }

   return -1;
}

int64_t intfstream_truncate(intfstream_internal_t *intf, uint64_t len)
{
   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_truncate(intf->u.file, len);
      case INTFSTREAM_MEMORY:
         break;
      case INTFSTREAM_CHD:
         break;
      case INTFSTREAM_BUFFERED:
         return -1;  /* read-only */
      case INTFSTREAM_RZIP:
         break;
   }

   return 0;
}

/* Keep the refill loop and its register saves off the small-read
 * path. GCC can tail-call this on a miss. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int64_t intfstream_buffered_read_miss(intfstream_internal_t *intf,
      uint8_t *dst, uint64_t pos, uint64_t len)
{
   uint64_t at = pos;
   /* Use the resident suffix even when the request is wider than
    * the window. A miss guarantees the suffix fits in dst. */
   if (at >= intf->u.buffered.lo && at < intf->u.buffered.hi)
   {
      size_t take = (size_t)(intf->u.buffered.hi - at);
      memcpy(dst, intf->u.buffered.buf + (at - intf->u.buffered.lo), take);
      at += take;
   }

   /* Read the rest of a bulk request directly into caller storage. */
   if (len > intf->u.buffered.cap)
   {
      int64_t got;
      size_t prefix = (size_t)(at - pos);
      dst += prefix;
      len -= prefix;
      if ((got = filestream_read_at(intf->u.buffered.fp, dst,
                  (int64_t)len, (int64_t)at)) < 0)
      {
         if (filestream_seek(intf->u.buffered.fp, (int64_t)at,
                  RETRO_VFS_SEEK_POSITION_START) < 0)
         {
            intf->u.buffered.error = true;
            return -1;
         }
         got = filestream_read(intf->u.buffered.fp, dst, (int64_t)len);
      }
      if (got <= 0 || (uint64_t)got > len)
      {
         intf->u.buffered.error = true;
         return -1;
      }
      /* Keep the window intact for backward seeks. */
      intf->u.buffered.pos = at + (uint64_t)got;
      return (int64_t)prefix + got;
   }

   do
   {
      uint64_t take;
      if (!intfstream_buffered_fill(intf, at))
         return -1;
      take = intf->u.buffered.hi - at;
      if (take > pos + len - at)
         take = pos + len - at;
      memcpy(dst + (at - pos), intf->u.buffered.buf, (size_t)take);
      at += take;
   } while (at < pos + len);

   intf->u.buffered.pos = at;
   return (int64_t)len;
}

int64_t intfstream_read(intfstream_internal_t *intf, void *s, uint64_t len)
{
   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_read(intf->u.file, s, len);
      case INTFSTREAM_MEMORY:
         return memstream_read(&intf->u.memory, s, len);
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         return chdstream_read(intf->u.chd.fp, s, len);
#else
         break;
#endif
      case INTFSTREAM_BUFFERED:
         {
            uint64_t p = intf->u.buffered.pos;
            const uint8_t *src;
            uint64_t n = len;
            if (p >= intf->u.buffered.size)
               return 0;
            if (n > intf->u.buffered.size - p)
               n = intf->u.buffered.size - p;
            if (n == 0)
               return 0;
            /* Hit test inline: the callers this exists for issue on
             * the order of a million reads, so an out-of-line call on
             * the common path is itself measurable. */
            if (p < intf->u.buffered.lo || p + n > intf->u.buffered.hi)
               return intfstream_buffered_read_miss(intf, (uint8_t*)s, p, n);
            src = intf->u.buffered.buf + (p - intf->u.buffered.lo);
            intf->u.buffered.pos = p + n;
            stream_copy_resident((uint8_t*)s, src, (size_t)n);
            return (int64_t)n;
         }
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_read(intf->u.rzip, s, len);
#else
         break;
#endif
   }

   return -1;
}

int64_t intfstream_read_at(intfstream_internal_t *intf, void *s,
      uint64_t len, int64_t offset)
{
   int64_t got, save;

   if (!intf || offset < 0)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         if ((got = filestream_read_at(intf->u.file, s, (int64_t)len,
                     offset)) >= 0)
            return got;
         break;
      case INTFSTREAM_MEMORY:
         return memstream_read_at(&intf->u.memory, s, len, offset);
      case INTFSTREAM_BUFFERED:
         /* From the file: the window and the position are the
          * sequential reader's, and its seeks are logical, so the
          * file is the buffered reader's to move */
         if ((got = filestream_read_at(intf->u.buffered.fp, s, (int64_t)len,
                     offset)) >= 0)
            return got;
         if (filestream_seek(intf->u.buffered.fp, offset,
                  RETRO_VFS_SEEK_POSITION_START) < 0)
            return -1;
         return filestream_read(intf->u.buffered.fp, s, (int64_t)len);
      case INTFSTREAM_CHD:
         break;
      case INTFSTREAM_RZIP:
         return -1;
   }

   /* Sought there and back */
   if (     (save = intfstream_tell(intf)) < 0
         || intfstream_seek(intf, offset, SEEK_SET) < 0)
      return -1;
   got = intfstream_read(intf, s, len);
   if (intfstream_seek(intf, save, SEEK_SET) < 0)
      return -1;
   return got;
}

int64_t intfstream_read_at_direct(intfstream_internal_t *intf, void *s,
      uint64_t len, int64_t offset)
{
   if (!intf || offset < 0)
      return -1;
   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_read_at(intf->u.file, s, (int64_t)len, offset);
      case INTFSTREAM_MEMORY:
         return memstream_read_at(&intf->u.memory, s, len, offset);
      case INTFSTREAM_BUFFERED:
         return filestream_read_at(intf->u.buffered.fp, s, (int64_t)len,
               offset);
      case INTFSTREAM_CHD:
      case INTFSTREAM_RZIP:
         break;
   }
   return -1;
}

static INLINE int64_t intfstream_buffered_loan(intfstream_internal_t *intf,
      uint64_t pos, uint64_t len, const uint8_t **ptr)
{
   uint64_t avail = intf->u.buffered.hi - pos;
   if (len > avail)
      len = avail;
   *ptr = intf->u.buffered.buf + (pos - intf->u.buffered.lo);
   intf->u.buffered.pos = pos + len;
   return (int64_t)len;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int64_t intfstream_buffered_view_miss(intfstream_internal_t *intf,
      uint64_t pos, uint64_t len, const uint8_t **ptr)
{
   if (!intfstream_buffered_fill(intf, pos))
      return -1;
   return intfstream_buffered_loan(intf, pos, len, ptr);
}

static INLINE int64_t intfstream_view_internal(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr)
{
   if (!intf || !ptr)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_view(intf->u.file, (int64_t)len, ptr);
      case INTFSTREAM_BUFFERED:
         {
            uint64_t p = intf->u.buffered.pos;
            if (p >= intf->u.buffered.size || !len)
               return 0;
            if (p < intf->u.buffered.lo || p >= intf->u.buffered.hi)
               return intfstream_buffered_view_miss(intf, p, len, ptr);
            return intfstream_buffered_loan(intf, p, len, ptr);
         }
      case INTFSTREAM_MEMORY:
         return memstream_view_internal(&intf->u.memory, len, ptr);
      default:
         break;
   }

   return -1;
}

int64_t intfstream_view(intfstream_internal_t *intf, uint64_t len,
      const uint8_t **ptr)
{
   return intfstream_view_internal(intf, len, ptr);
}

int64_t intfstream_write(intfstream_internal_t *intf,
      const void *s, uint64_t len)
{
   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_write(intf->u.file, s, len);
      case INTFSTREAM_MEMORY:
         return memstream_write(&intf->u.memory, s, len);
      case INTFSTREAM_CHD:
         return -1;
      case INTFSTREAM_BUFFERED:
         return -1;  /* read-only */
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_write(intf->u.rzip, s, len);
#else
         return -1;
#endif
   }

   return 0;
}

int intfstream_printf(intfstream_internal_t *intf,
      const char* format, ...)
{
   int ret;
   va_list vl;

   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         va_start(vl, format);
         ret = filestream_vprintf(intf->u.file, format, vl);
         va_end(vl);
         return ret;
      case INTFSTREAM_MEMORY:
         return -1;
      case INTFSTREAM_CHD:
         return -1;
      case INTFSTREAM_BUFFERED:
         return -1;  /* read-only */
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         va_start(vl, format);
         ret = rzipstream_vprintf(intf->u.rzip, format, vl);
         va_end(vl);
         return ret;
#else
         return -1;
#endif
   }

   return 0;
}

uint8_t *intfstream_writable_memory(intfstream_internal_t *intf, size_t *capacity)
{
   if (intf && intf->type == INTFSTREAM_MEMORY && intf->u.memory.writing)
   {
      *capacity = (size_t)intf->u.memory.size;
      return intf->u.memory.buf;
   }
   *capacity = 0;
   return NULL;
}

uint8_t *intfstream_reserve_write(intfstream_internal_t *intf, size_t len)
{
   memstream_t *mem;
   uint8_t *dst;
   if (!intf || intf->type != INTFSTREAM_MEMORY || !len)
      return NULL;
   mem = &intf->u.memory;
   if (!mem->writing || !mem->buf || mem->ptr > mem->size
         || len > mem->size - mem->ptr)
      return NULL;
   dst = mem->buf + mem->ptr;
   mem->ptr += len;
   if (mem->ptr > mem->max_ptr)
      mem->max_ptr = mem->ptr;
   return dst;
}

int64_t intfstream_get_ptr(intfstream_internal_t* intf)
{
   if (!intf)
      return 0;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return -1;
      case INTFSTREAM_MEMORY:
         return memstream_get_ptr(&intf->u.memory);
      case INTFSTREAM_CHD:
         return -1;
      case INTFSTREAM_BUFFERED:
         return (int64_t)intf->u.buffered.pos;
      case INTFSTREAM_RZIP:
         return -1;
   }

   return 0;
}

char *intfstream_gets(intfstream_internal_t *intf,
      char *s, uint64_t len)
{
   if (!intf || len > SIZE_MAX)
      return NULL;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_gets(intf->u.file,
               s, (size_t)len);
      case INTFSTREAM_MEMORY:
         return memstream_gets(&intf->u.memory,
               s, (size_t)len);
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         return chdstream_gets(intf->u.chd.fp, s, len);
#else
         break;
#endif
      case INTFSTREAM_BUFFERED:
         {
            uint64_t p = intf->u.buffered.pos;
            uint64_t done = 0;
            if (!s || !len)
               return NULL;
            len--;
            while (done < len)
            {
               const uint8_t *src, *nl;
               uint64_t take;
               if ((p < intf->u.buffered.lo || p >= intf->u.buffered.hi)
                     && !intfstream_buffered_fill(intf, p))
                  break;

               src = intf->u.buffered.buf + (p - intf->u.buffered.lo);
               take = intf->u.buffered.hi - p;
               if (take > len - done)
                  take = len - done;
               /* A blank line or a single available byte needs
                * neither a search nor a variable-size copy. */
               if (*src == '\n' || take == 1)
               {
                  s[done++] = (char)*src;
                  p++;
                  if (*src == '\n')
                     break;
                  continue;
               }
               nl = (const uint8_t*)memchr(src, '\n', (size_t)take);
               if (nl)
               {
                  take = (size_t)(nl - src) + 1;
                  stream_copy_line_fragment(s + done, src, (size_t)take);
                  done += take;
                  p += take;
                  break;
               }
               memcpy(s + done, src, (size_t)take);
               done += take;
               p += take;
            }
            intf->u.buffered.pos = p;
            s[done] = '\0';
            return done || !len ? s : NULL;
         }
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_gets(intf->u.rzip, s, (size_t)len);
#else
         break;
#endif
   }

   return NULL;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int intfstream_buffered_getc_miss(intfstream_internal_t *intf, uint64_t p)
{
   if (!intfstream_buffered_fill(intf, p))
      return EOF;
   intf->u.buffered.pos = p + 1;
   return intf->u.buffered.buf[0];
}

int intfstream_getc(intfstream_internal_t *intf)
{
   if (!intf)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_getc(intf->u.file);
      case INTFSTREAM_MEMORY:
         return memstream_getc_internal(&intf->u.memory);
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         return chdstream_getc(intf->u.chd.fp);
#else
         break;
#endif
      case INTFSTREAM_BUFFERED:
         {
            /* Window hit inline, as intfstream_read() does for its
             * bulk path: getc-driven consumers issue enough calls
             * that the extra dispatch through intfstream_read() for
             * one byte is itself measurable. */
            uint64_t p = intf->u.buffered.pos;
            if (p < intf->u.buffered.lo || p >= intf->u.buffered.hi)
               return intfstream_buffered_getc_miss(intf, p);
            intf->u.buffered.pos = p + 1;
            return (int)intf->u.buffered.buf[p - intf->u.buffered.lo];
         }
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_getc(intf->u.rzip);
#else
         break;
#endif
   }

   return -1;
}

int64_t intfstream_tell(intfstream_internal_t *intf)
{
   if (!intf)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return (int64_t)filestream_tell(intf->u.file);
      case INTFSTREAM_MEMORY:
         return (int64_t)intf->u.memory.ptr;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         return (int64_t)chdstream_tell(intf->u.chd.fp);
#else
         break;
#endif
      case INTFSTREAM_BUFFERED:
         return (int64_t)intf->u.buffered.pos;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return (int64_t)rzipstream_tell(intf->u.rzip);
#else
         break;
#endif
   }

   return -1;
}

int intfstream_eof(intfstream_internal_t *intf)
{
   if (!intf)
      return -1;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return filestream_eof(intf->u.file);
      case INTFSTREAM_MEMORY:
         return intf->u.memory.ptr >= intf->u.memory.size;
      case INTFSTREAM_CHD:
         /* TODO: Add this functionality to
          * chd_stream interface */
         break;
      case INTFSTREAM_BUFFERED:
         return (intf->u.buffered.pos >= intf->u.buffered.size);
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_eof(intf->u.rzip);
#else
         break;
#endif
   }

   return -1;
}

int intfstream_error(intfstream_internal_t *intf)
{
   if (intf)
      switch (intf->type)
      {
         case INTFSTREAM_FILE:
            return filestream_error(intf->u.file);
         case INTFSTREAM_BUFFERED:
            return intf->u.buffered.error ? 1 : 0;
         case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
            return rzipstream_error(intf->u.rzip);
#else
            break;
#endif
         default:
            break;
      }
   return 0;
}

void intfstream_rewind(intfstream_internal_t *intf)
{
   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         filestream_rewind(intf->u.file);
         break;
      case INTFSTREAM_MEMORY:
         intf->u.memory.ptr = 0;
         break;
      case INTFSTREAM_CHD:
#ifdef HAVE_CHD
         chdstream_rewind(intf->u.chd.fp);
#endif
         break;
      case INTFSTREAM_BUFFERED:
         intf->u.buffered.pos   = 0;
         intf->u.buffered.error = false;
         return;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         rzipstream_rewind(intf->u.rzip);
#endif
         break;
   }
}

void intfstream_putc(intfstream_internal_t *intf, int c)
{
   if (!intf)
      return;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         filestream_putc(intf->u.file, c);
         break;
      case INTFSTREAM_MEMORY:
         memstream_putc_internal(&intf->u.memory, c);
         break;
      case INTFSTREAM_CHD:
         break;
      case INTFSTREAM_BUFFERED:
         return;     /* read-only */
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         rzipstream_putc(intf->u.rzip, c);
#else
         break;
#endif
   }
}

uint32_t intfstream_get_offset_to_start(intfstream_internal_t *intf)
{
   if (intf)
   {
#ifdef HAVE_CHD
      if (intf->type == INTFSTREAM_CHD)
         return chdstream_get_track_start(intf->u.chd.fp);
#endif
   }

   return 0;
}

uint32_t intfstream_get_frame_size(intfstream_internal_t *intf)
{
   if (intf)
   {
#ifdef HAVE_CHD
      if (intf->type == INTFSTREAM_CHD)
         return chdstream_get_frame_size(intf->u.chd.fp);
#endif
   }

   return 0;
}

uint32_t intfstream_get_first_sector(intfstream_internal_t* intf)
{
   if (intf)
   {
#ifdef HAVE_CHD
      if (intf->type == INTFSTREAM_CHD)
         return chdstream_get_first_track_sector(intf->u.chd.fp);
#endif
   }

   return 0;
}

bool intfstream_is_compressed(intfstream_internal_t *intf)
{
   if (!intf)
      return false;

   switch (intf->type)
   {
      case INTFSTREAM_FILE:
         return false;
      case INTFSTREAM_MEMORY:
         return false;
      case INTFSTREAM_CHD:
         return true;
      case INTFSTREAM_BUFFERED:
         return false;
      case INTFSTREAM_RZIP:
#if defined(HAVE_COMPRESSION)
         return rzipstream_is_compressed(intf->u.rzip);
#else
         break;
#endif
   }

   return false;
}

#define INTFSTREAM_CHUNK_MAX (256 * 1024)

/* Only streams without a loan need scratch. Start at the requested
 * quantum and grow geometrically. Let the allocator extend the buffer
 * in place, keeping the smaller buffer usable if growth fails. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t intfstream_read_grow(intfstream_internal_t *intf, size_t want, size_t limit)
{
   size_t cap = intf->read_capacity * 2;
   uint8_t *scratch;
   if (cap < want)
      cap = want;
   if (cap > limit)
      cap = limit;
   if (!(scratch = (uint8_t*)realloc(intf->read_scratch, cap)))
      return intf->read_capacity;
   intf->read_scratch = scratch;
   intf->read_capacity = (uint32_t)cap;
   return want;
}

/* Keep one copy of the backend dispatch across both CRC entry points. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
int64_t intfstream_read_chunk(intfstream_internal_t *intf, size_t max_bytes,
      const uint8_t **ptr)
{
   int64_t n;
   size_t limit = INTFSTREAM_CHUNK_MAX;
   size_t step_len;

   if (!intf || !ptr)
      return -1;
   *ptr = NULL;
   if (!max_bytes)
      return 0;

   if (intf->type == INTFSTREAM_BUFFERED)
   {
      uint64_t remaining = intf->u.buffered.size - intf->u.buffered.pos;
      if (!remaining)
         return 0;
      if (limit > remaining)
         limit = (size_t)remaining;
   }
   step_len = max_bytes < limit ? max_bytes : limit;

   /* Wider reads bypass the buffered window. Unlike intfstream_view(),
    * this call consumes everything lent, including sequential RZIP. */
   if (intf->type != INTFSTREAM_BUFFERED || step_len <= intf->u.buffered.cap)
   {
#ifdef HAVE_COMPRESSION
      if (intf->type == INTFSTREAM_RZIP)
      {
         n = rzipstream_view(intf->u.rzip, step_len, ptr);
         if (n < 0 && rzipstream_is_compressed(intf->u.rzip))
            return -1;
      }
      else
#endif
         n = intfstream_view_internal(intf, step_len, ptr);
      if (n >= 0)
         return (n && (!*ptr || (uint64_t)n > step_len)) ? -1 : n;
   }

   if (step_len > intf->read_capacity)
   {
      if (!intf->read_scratch)
      {
         if (!(intf->read_scratch = (uint8_t*)malloc(step_len)))
            return -1;
         intf->read_capacity = (uint32_t)step_len;
      }
      else
         step_len = intfstream_read_grow(intf, step_len, limit);
   }
   n = intfstream_read(intf, intf->read_scratch, step_len);
   if (n < 0 || (uint64_t)n > step_len)
      return -1;
   if (n)
      *ptr = intf->read_scratch;
   return n;
}

/**
 * intfstream_crc_step:
 *
 * Hash at most @max_bytes more of @intf into @accumulator, resuming
 * from wherever the previous call stopped.  Returns the number of
 * bytes hashed, 0 at end of stream, or -1 on read error.
 *
 * This exists so callers running inside a task handler can bound how
 * long one tick spends hashing.  intfstream_get_crc() consumes the
 * whole stream in a single call, so the cost of a tick that invokes
 * it is a function of file size and nothing else -- unbounded from
 * the frontend's point of view.  That is fine for a 2 MB core and
 * not fine for a 260 MB one, still less for a multi-gigabyte disc
 * image on the scan path, and least of all on the SD-card and
 * spinning-disk targets where the read rate is a tenth of a desktop's.
 *
 * Timing policy deliberately stays with the caller: it owns the
 * deadline and decides the quantum, exactly as the save-state
 * transfer loops in tasks/task_save.c do.  A stream-layer function
 * has no business deciding what a frame is worth.
 *
 * The caller is responsible for positioning the stream (normally
 * intfstream_rewind()) before the first step and for zeroing
 * @accumulator.
 **/
int64_t intfstream_crc_step(intfstream_internal_t *intf,
      uint32_t *accumulator, size_t max_bytes)
{
   const uint8_t *ptr;
   int64_t n;
   if (!intf || !accumulator)
      return -1;
   if (!max_bytes)
      return 0;
   if (intf->type == INTFSTREAM_MEMORY)
      n = memstream_view_internal(&intf->u.memory,
            max_bytes < INTFSTREAM_CHUNK_MAX ? max_bytes : INTFSTREAM_CHUNK_MAX, &ptr);
   else
      n = intfstream_read_chunk(intf, max_bytes, &ptr);
   if (n > 0)
      *accumulator = encoding_crc32(*accumulator, ptr, (size_t)n);
   return n;
}

bool intfstream_get_crc(intfstream_internal_t *intf, uint32_t *crc)
{
   int64_t data_read    = 0;
   uint32_t accumulator = 0;

   if (!intf || !crc)
      return false;

   /* The entire memory binding is already addressable. Match a
    * complete read followed by rewind, including SEEK_END on writable
    * streams, without stepping through the buffer in 256 KiB loans. */
   if (intf->type == INTFSTREAM_MEMORY)
   {
      memstream_t *mem = &intf->u.memory;
      if (mem->size > SIZE_MAX || (!mem->buf && mem->size))
         return false;
      mem->ptr     = 0;
      mem->max_ptr = mem->size;
      *crc = mem->size ? encoding_crc32(0, mem->buf, (size_t)mem->size) : 0;
      return true;
   }

   /* Ensure we start at the beginning of the file */
   intfstream_rewind(intf);

   /* Other backends use the same bounded reads as incremental callers. */
   while ((data_read = intfstream_crc_step(intf, &accumulator,
               (size_t)-1)) > 0)
      ;

   if (data_read < 0)
      return false;

   *crc = accumulator;

   /* Reset file to the beginning */
   intfstream_rewind(intf);

   return true;
}

intfstream_t* intfstream_open_file(const char *path,
      unsigned mode, unsigned hints)
{
   intfstream_info_t info;
   intfstream_t *fd = NULL;

   info.type        = INTFSTREAM_FILE;
   fd               = (intfstream_t*)intfstream_init(&info);

   if (!fd)
      return NULL;

   if (intfstream_open(fd, path, mode, hints))
      return fd;

   intfstream_close(fd);
   free(fd);
   return NULL;
}

intfstream_t *intfstream_open_memory(void *data,
      unsigned mode, unsigned hints, uint64_t size)
{
   intfstream_info_t info;

   (void)hints;
   info.type            = INTFSTREAM_MEMORY;
   info.memory.buf.data = (uint8_t*)data;
   info.memory.buf.size = size;
   info.memory.writable = (mode & RETRO_VFS_FILE_ACCESS_WRITE) != 0;

   /* Initialization binds the caller's storage. No file to open. */
   return (intfstream_t*)intfstream_init(&info);
}

intfstream_t *intfstream_open_writable_memory(void *data,
      unsigned mode, unsigned hints, uint64_t size)
{
   return intfstream_open_memory(data, mode | RETRO_VFS_FILE_ACCESS_WRITE, hints, size);
}

intfstream_t *intfstream_open_chd_track(const char *path,
      unsigned mode, unsigned hints, int32_t track)
{
   intfstream_info_t info;
   intfstream_t *fd = NULL;

   info.type        = INTFSTREAM_CHD;
   info.chd.track   = track;

   if (!(fd = (intfstream_t*)intfstream_init(&info)))
      return NULL;

   if (intfstream_open(fd, path, mode, hints))
      return fd;

   intfstream_close(fd);
   free(fd);
   return NULL;
}

intfstream_t* intfstream_open_rzip_file(const char *path,
      unsigned mode)
{
   intfstream_info_t info;
   intfstream_t *fd = NULL;

   info.type        = INTFSTREAM_RZIP;
   fd               = (intfstream_t*)intfstream_init(&info);

   if (!fd)
      return NULL;

   if (intfstream_open(fd, path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE))
      return fd;

   intfstream_close(fd);
   free(fd);
   return NULL;
}
