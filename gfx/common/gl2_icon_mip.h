/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_GL2_ICON_MIP_H
#define GFX_GL2_ICON_MIP_H

#include <stdint.h>
#include <string.h>

/* One square RGBA8 or BGRA8 level, 2..256 texels across. The output
 * may start at src since it always trails the unread input. Channels
 * are independent and ties round to the nearest even value. */
static void gl2_icon_mip_downsample(uint8_t *dst, const uint8_t *src,
      unsigned size)
{
   unsigned x, y, stride = size * 4;
   if (size & 1)
   {
      /* A destination pixel covers three source texels on each
       * axis. Scale the overlap weights by half to keep them integral:
       * half - x, half, x + 1 sum to size. */
      unsigned half = size / 2, area = size * size;
      for (y = 0; y < half; y++)
      {
         for (x = 0; x < half; x++)
         {
            const uint8_t *p = src + y * 2 * stride + x * 8;
            unsigned c;
            for (c = 0; c < 4; c++)
            {
               unsigned j, sum = 0;
               for (j = 0; j < 3; j++)
               {
                  const uint8_t *r = p + j * stride + c;
                  unsigned weight = j == 0 ? half - y : j == 1 ? half : y + 1;
                  sum += weight * (r[0] * (half - x) + r[4] * half + r[8] * (x + 1));
               }
               *dst++ = (uint8_t)((sum + area / 2) / area);
            }
         }
      }
   }
   else
      for (y = 0; y < size; y += 2)
      {
         const uint8_t *row = src + y * stride;
         for (x = 0; x < stride; x += 8)
         {
            /* Two independent 16-bit lanes hold the sums. */
            const uint32_t mask = 0x00ff00ffu;
            const uint32_t one  = 0x00010001u;
            uint32_t a, b, c, d, lo, hi, pixel;
            memcpy(&a, row + x, 4);
            memcpy(&b, row + x + 4, 4);
            memcpy(&c, row + x + stride, 4);
            memcpy(&d, row + x + stride + 4, 4);
            lo = (a & mask) + (b & mask) + (c & mask) + (d & mask);
            hi = ((a >> 8) & mask) + ((b >> 8) & mask)
               + ((c >> 8) & mask) + ((d >> 8) & mask);
            lo += one + ((lo >> 2) & one);
            hi += one + ((hi >> 2) & one);
            pixel = ((lo >> 2) & mask) | (((hi >> 2) & mask) << 8);
            memcpy(dst, &pixel, 4);
            dst += 4;
         }
      }
}

#endif
