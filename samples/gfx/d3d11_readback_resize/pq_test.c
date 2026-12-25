/* Compare one full HDR10 row with the direct conversion of each pixel. */
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <math/float16.h>

typedef enum {
   DXGI_FORMAT_R10G10B10A2_UNORM,
   DXGI_FORMAT_R16G16B16A16_FLOAT
} DXGI_FORMAT;

#include "pq.inc"

/* Compare every binary16 code with direct conversion, including the
 * transition where the output reclaims its temporary table. */
static void test_half(void)
{
   enum { W = 257, H = 384, P = W + 2 };
   static uint16_t src[H][P][4];
   static uint16_t rgb[H][W * 3];
   static uint8_t sdr[H * (W + 1) * 4];
   static uint8_t row[W * 4];
   static uint16_t ref[W * 3];
   DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
   unsigned x, y, step;
   float peak, average;
   double sum = 0;
   for (y = 0; y < H; y++)
      for (x = 0; x < W; x++)
      {
         unsigned i = y * W + x;
         src[y][x + 1][0] = (uint16_t)i;
         src[y][x + 1][1] = (uint16_t)(i * 13);
         src[y][x + 1][2] = (uint16_t)~i;
      }

   assert(dxgi_hdr_readback_to_rgb16(fmt, src, sizeof(src[0]), 1, 0,
            W, H, &rgb[0][0], &peak, &average));
   for (y = 0; y < H; y++)
   {
      assert(dxgi_hdr_readback_to_rgb16(fmt, src, sizeof(src[0]), 1, y,
               W, 1, ref, NULL, NULL));
      assert(!memcmp(ref, rgb[H - 1 - y], sizeof(ref)));
      for (x = 0; x < W; x++)
      {
         unsigned ch;
         float level = 0;
         for (ch = 0; ch < 3; ch++)
         {
            float nits = retro_half_to_float(src[y][x + 1][ch]) * 80.0f;
            if (nits > level)
               level = nits;
         }
         sum += level > 10000.0f ? 10000.0f : level;
      }
   }
   assert(peak == 10000.0f && average == (float)(sum / (W * H)));

   for (step = 3; step <= 4; step++)
   {
      int stride = step == 3 ? -3 * W : 4 * W;
      uint8_t *start = sdr + (step == 3 ? (H - 1) * W * 3 : 0);
      assert(dxgi_hdr_readback(fmt, src, sizeof(src[0]), 1, W, H,
               203.0f, start, stride, step == 4));
      for (y = 0; y < H; y++)
      {
         assert(dxgi_hdr_readback(fmt, src[y], sizeof(src[0]), 1, W, 1,
                  203.0f, row, stride, step == 4));
         assert(!memcmp(row, start + (ptrdiff_t)y * stride, W * step));
      }
   }
   /* A clipped recording must leave neighbouring pixels untouched. */
   memset(sdr, 0x5a, sizeof(sdr));
   assert(dxgi_hdr_readback(fmt, src, sizeof(src[0]), 1, W, H,
            203.0f, sdr, (W + 1) * 4, true));
   for (y = 0; y < H; y++)
   {
      uint8_t *dst = sdr + y * (W + 1) * 4;
      assert(dxgi_hdr_readback(fmt, src[y], sizeof(src[0]), 1, W, 1,
               203.0f, row, W * 4, true));
      assert(!memcmp(row, dst, sizeof(row)));
      for (x = 0; x < 4; x++)
         assert(dst[W * 4 + x] == 0x5a);
   }
   puts("DXGI scRGB bulk and single-row conversion: passed");
}

int main(void)
{
   static uint32_t src[1026];
   static uint16_t rgb[1024 * 3];
   static uint8_t sdr[1024 * 4];
   unsigned i, step;
   float peak, average;
   double sum = 0;
   DXGI_FORMAT fmt = DXGI_FORMAT_R10G10B10A2_UNORM;
   for (i = 0; i < 1024; i++)
      src[i + 1] = i | ((i / 2) << 10) | ((i / 3) << 20) | (i << 30);

   assert(dxgi_hdr_readback_to_rgb16(fmt, src, sizeof(src), 1, 0,
            1024, 1, rgb, &peak, &average));
   for (i = 0; i < 1024; i++)
   {
      uint16_t pixel[3];
      float nits;
      assert(dxgi_hdr_readback_to_rgb16(fmt, src, sizeof(src), i + 1, 0,
               1, 1, pixel, &nits, NULL));
      assert(!memcmp(pixel, rgb + i * 3, sizeof(pixel)));
      sum += nits;
      assert(nits <= peak);
      if (i == 1023)
         assert(nits == peak);
   }
   assert((float)(sum / 1024) == average);

   for (step = 3; step <= 4; step++)
   {
      assert(dxgi_hdr_readback(fmt, src, sizeof(src), 1, 1024, 1,
               203.0f, sdr, 1024 * step, step == 4));
      for (i = 0; i < 1024; i++)
      {
         uint8_t pixel[4];
         assert(dxgi_hdr_readback(fmt, src, sizeof(src), i + 1, 1, 1,
                  203.0f, pixel, step, step == 4));
         assert(!memcmp(pixel, sdr + step * i, step));
      }
   }
   test_half();
   puts("DXGI HDR10 bulk and single-pixel conversion: passed");
   return 0;
}
