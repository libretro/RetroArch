/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_ogg.h).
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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef AUDIO_TRANSFER_OGG_H
#define AUDIO_TRANSFER_OGG_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Validate the Ogg page at off and return its total size (header plus
 * body), or 0 if there is no valid page there.  On success the body
 * offset and segment count are stored. */
static size_t audio_transfer_ogg_page(const uint8_t *buf, size_t size,
      size_t off, size_t *body, unsigned *nsegs)
{
   size_t hdr, total;
   unsigned i, n;
   if (off + 27 > size)
      return 0;
   if (memcmp(buf + off, "OggS", 4) != 0 || buf[off + 4] != 0)
      return 0;
   n   = buf[off + 26];
   hdr = 27 + n;
   if (off + hdr > size)
      return 0;
   total = hdr;
   for (i = 0; i < n; i++)
      total += buf[off + 27 + i];
   if (off + total > size)
      return 0;
   if (body)
      *body = off + hdr;
   if (nsegs)
      *nsegs = n;
   return total;
}

#if defined(HAVE_ROPUS) || defined(HAVE_RVORBIS)
struct audio_ogg_scratch
{
   uint8_t *bytes;
   size_t capacity;
};

/* Return 1 for a packet, 0 at the end or -1 on a broken continuation
 * or assembly failure. Vorbis selects a serial, Opus passes NULL.
 * Borrow the first run until another page contributes actual bytes:
 * a zero lace on the next page can terminate a multiple of 255.
 * Pass NULL for data and len to advance without gathering payload. */
static int audio_transfer_ogg_packet(const uint8_t *buf, size_t size,
      const uint32_t *serial, size_t *page, unsigned *seg, size_t *body,
      struct audio_ogg_scratch *scratch, size_t cap, const uint8_t **data, uint32_t *len)
{
   const uint8_t *first = NULL;
   size_t used = 0;
   int assembled = 0;
   for (;;)
   {
      size_t start, run = 0, offset = 0;
      unsigned count = 0;
      size_t bytes = audio_transfer_ogg_page(buf, size, *page, &offset, &count);
      int done = 0;
      if (!bytes)
         return used ? -1 : 0;
      if (serial)
      {
         const uint8_t *p = buf + *page + 14;
         uint32_t id = (uint32_t)p[0] | ((uint32_t)p[1] << 8)
                     | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
         if (id != *serial)
         {
            *page += bytes;
            *seg = 0;
            continue;
         }
      }
      if (!*seg)
      {
         if (used && !(buf[*page + 5] & 1))
            return -1;
         *body = offset;
      }
      start = *body;
      while (*seg < count)
      {
         unsigned lace = buf[*page + 27 + *seg];
         (*seg)++;
         run += lace;
         if (lace < 255)
         {
            done = 1;
            break;
         }
      }
      *body += run;
      if (*seg >= count)
      {
         *page += bytes;
         *seg = 0;
      }
      if ((!done || used) && used + run > cap)
         return -1;
      if (data && !used)
         first = buf + start;
      else if (data && run)
      {
         if (used + run > scratch->capacity)
         {
            size_t capacity = scratch->capacity ? scratch->capacity : 512;
            uint8_t *bytes;
            while (capacity < used + run)
               capacity *= 2;
            if (capacity > cap)
               capacity = cap;
            bytes = (uint8_t*)realloc(scratch->bytes, capacity);
            if (!bytes)
               return -1;
            scratch->bytes = bytes;
            scratch->capacity = capacity;
         }
         if (!assembled)
         {
            memcpy(scratch->bytes, first, used);
            assembled = 1;
         }
         memcpy(scratch->bytes + used, buf + start, run);
      }
      used += run;
      if (done)
      {
         if (data)
            *data = assembled ? scratch->bytes : first;
         if (len)
            *len = (uint32_t)used;
         return 1;
      }
   }
}
#endif
#endif
