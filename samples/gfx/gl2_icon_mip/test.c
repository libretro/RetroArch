/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -std=c99 -O2 test.c -o test && ./test */
#include <assert.h>
#include <stdio.h>
#include "../../../gfx/common/gl2_icon_mip.h"

/* Reference area average. Measure overlaps in units of 1/half of
 * a source texel, so the destination covers size units per axis. */
static unsigned overlap(unsigned a, unsigned b, unsigned c, unsigned d)
{
   return (b < d ? b : d) - (a > c ? a : c);
}

static uint8_t reference(const uint8_t *src, unsigned size,
      unsigned x, unsigned y, unsigned c)
{
   unsigned half = size / 2;
   unsigned x0 = x * size, y0 = y * size;
   unsigned i, j, sum = 0, area = size * size;
   for (j = y0 / half; j * half < y0 + size; j++)
   {
      unsigned h = overlap(y0, y0 + size, j * half, (j + 1) * half);
      for (i = x0 / half; i * half < x0 + size; i++)
      {
         unsigned w = overlap(x0, x0 + size, i * half, (i + 1) * half);
         sum += src[(j * size + i) * 4 + c] * w * h;
      }
   }
   return (uint8_t)(sum / area + (2 * (sum % area) > area
         || (2 * (sum % area) == area && (sum / area) % 2)));
}

int main(void)
{
   static uint8_t src[256 * 256 * 4], buf[sizeof(src) + 1];
   unsigned n, i, x, y, c;
   uint32_t seed = 7;
   for (i = 0; i < sizeof(src); i++)
   {
      seed = seed * 1664525u + 1013904223u;
      src[i] = (uint8_t)(seed >> 24);
   }
   for (n = 2; n <= 256; n++)
   {
      unsigned half = n / 2;
      unsigned bytes = half * half * 4;
      memcpy(buf + 1, src, n * n * 4);
      gl2_icon_mip_downsample(buf + 1, buf + 1, n);
      for (y = 0; y < half; y++)
         for (x = 0; x < half; x++)
            for (c = 0; c < 4; c++)
               assert(buf[1 + (y * half + x) * 4 + c]
                     == reference(src, n, x, y, c));
      assert(!memcmp(buf + 1 + bytes, src + bytes, n * n * 4 - bytes));
      gl2_icon_mip_downsample(buf + 1 + bytes, src, n);
      assert(!memcmp(buf + 1, buf + 1 + bytes, bytes));
#if defined(GL2_MIP_AVX2) && !defined(_MSC_VER)
      if (!(n & 15) && __builtin_cpu_supports("avx2"))
      {
         gl2_icon_mip_avx2(buf + 1 + bytes, src, n);
         assert(!memcmp(buf + 1, buf + 1 + bytes, bytes));
         memcpy(buf + 1, src, n * n * 4);
         gl2_icon_mip_avx2(buf + 1, buf + 1, n);
         assert(!memcmp(buf + 1 + bytes, src + bytes, n * n * 4 - bytes));
         gl2_icon_mip_downsample(buf + 1 + bytes, src, n);
         assert(!memcmp(buf + 1, buf + 1 + bytes, bytes));
      }
#endif
   }
   puts("GL2 icon mip levels passed for sizes 2 through 256");
   return 0;
}
