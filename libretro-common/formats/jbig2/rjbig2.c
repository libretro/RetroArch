/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: MIT
 */
#include <formats/rjbig2.h>
#include <stdlib.h>
#include <string.h>

#include "../rmq.h"
static uint32_t jb_u32(const uint8_t *p)
{
   return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static int jb_bitmap(uint8_t *out, unsigned w, unsigned h, const uint8_t *src, size_t len)
{
   uint8_t *contexts, *rows;
   unsigned pitch = w + 8, stride = (w + 7) / 8, x, y;
   struct rmq_decoder mq;
   if (len < 2 || src[len - 2] != 255 || src[len - 1] != 172)
      return 0;
   contexts = (uint8_t *)calloc(65536, 1);
   rows = (uint8_t *)calloc(3, pitch);
   if (!contexts || !rows)
   {
      free(rows);
      free(contexts);
      return 0;
   }
   mq.pos = src;
   mq.end = src + len;
   mq.c = (unsigned)*src << 16;
   mq.a = 0x8000;
   rmq_byte(&mq);
   mq.c <<= 7;
   mq.bits -= 7;
   /* Roll the three template rows. Padding supplies zero-valued edge pixels. */
   for (y = 0; y < h; y++)
   {
      uint8_t *row = rows + (y % 3) * pitch + 4;
      const uint8_t *prev = rows + ((y + 2) % 3) * pitch + 4;
      const uint8_t *older = rows + ((y + 1) % 3) * pitch + 4;
      unsigned left = 0, above = 0, top = 0;
      for (x = 0; x < 3; x++)
         above = (above << 1) | prev[x];
      for (x = 0; x < 2; x++)
         top = (top << 1) | older[x];
      for (x = 0; x < w; x++)
      {
         unsigned value;
         above = ((above << 1) | prev[x + 3]) & 127;
         top = ((top << 1) | older[x + 2]) & 31;
         value = rmq_symbol(&mq, &contexts[(top << 11) | (above << 4) | left]);
         row[x] = (uint8_t)value;
         left = ((left << 1) | value) & 15;
         out[(size_t)y * stride + x / 8] |= value << (7 - x % 8);
      }
   }
   free(contexts);
   free(rows);
   return 1;
}

uint8_t *rjbig2_decode(const uint8_t *p, size_t size, unsigned w, unsigned h)
{
   static const uint8_t nominal[8] = {3, 255, 253, 255, 2, 254, 254, 254};
   uint8_t *out = NULL;
   int info = 0;
   if (!p || !w || !h || w > 65536 || h > 65536 || w > 67108864u / h)
      return NULL;
   while (size >= 11)
   {
      unsigned type = p[4], length = jb_u32(p + 7);
      if (p[5] || p[6] != 1 || length > size - 11)
         goto fail;
      p += 11;
      size -= 11;
      if (type == 48 && !info && length == 19 && jb_u32(p) == w && jb_u32(p + 4) == h &&
          !(p[16] & 4))
         info = 1;
      else if ((type == 38 || type == 39) && info && !out && length >= 28 && jb_u32(p) == w &&
               jb_u32(p + 4) == h && !jb_u32(p + 8) && !jb_u32(p + 12) &&
               (p[16] == 0 || p[16] == 2 || p[16] == 4) && !p[17] &&
               !memcmp(p + 18, nominal, 8))
      {
         out = (uint8_t *)calloc(h, (w + 7) / 8);
         if (!out || !jb_bitmap(out, w, h, p + 26, length - 26))
            goto fail;
      }
      else if (type != 49 || length || !out)
         goto fail;
      p += length;
      size -= length;
   }
   if (!size)
      return out;
fail:
   free(out);
   return NULL;
}
