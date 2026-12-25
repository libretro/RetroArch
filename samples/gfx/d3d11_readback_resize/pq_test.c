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
   puts("DXGI HDR10 bulk and single-pixel conversion: passed");
   return 0;
}
