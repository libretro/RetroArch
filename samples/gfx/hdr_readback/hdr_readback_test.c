/* gfx/common/hdr_readback.c: every half and every 10-bit code, against
 * SMPTE ST 2084 worked out in double. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <math/float16.h>

#include "../../../gfx/common/hdr_readback.h"

static unsigned failures;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL: %s\n", s); failures++; } } while (0)

static double test_pq(double nits)
{
   double y = pow(nits / 10000.0, 0.1593017578125);
   return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

int main(void)
{
   hdr_readback_light_t light;
   struct rpng_hdr_metadata meta;
   uint32_t code;
   unsigned i, worst = 0, high = 0;
   uint16_t half[4], out[3], from_float[3];
   float value[4];

   memset(half, 0, sizeof(half));
   memset(value, 0, sizeof(value));
   for (i = 0; i < 0x10000; i++)
   {
      double nits;
      unsigned want, off;
      half[0]  = (uint16_t)i;
      value[0] = retro_half_to_float(half[0]);
      nits     = value[0] > 0.0f ? value[0] * 80.0 : 0.0;
      if (nits > 10000.0)
         nits  = 10000.0;
      want     = (unsigned)(test_pq(nits) * 65535.0 + 0.5);
      memset(&light, 0, sizeof(light));
      hdr_readback_row_half(out, half, 1, &light);
      off      = out[0] > want ? out[0] - want : want - out[0];
      if (off > worst)
         worst = off;
      if (fabs(light.max - nits) > nits * 1e-6 || light.sum != light.max)
         high++;
      hdr_readback_row_float(from_float, value, 1, &light);
      if (memcmp(out, from_float, sizeof(out)))
         high++;
   }
   CHECK(worst <= 4, "a half's PQ code");
   CHECK(!high, "a half's level, and the same from a float");

   high = 0;
   for (i = 0; i < 1024; i++)
   {
      code = i | (3u << 30);
      memset(&light, 0, sizeof(light));
      hdr_readback_row_pq10(out, &code, 1, false, &light);
      if (out[0] != ((i << 6) | (i >> 4)) || out[1] || out[2])
         high++;
      if (fabs(test_pq(light.max) - i / 1023.0) > 1e-5)
         high++;
      hdr_readback_row_pq10(out, &code, 1, true, &light);
      if (out[2] != ((i << 6) | (i >> 4)) || out[0] || out[1])
         high++;
   }
   CHECK(!high, "a 10-bit code's channels and level");

   light.sum = 600.0;
   light.max = 500.0f;
   CHECK(hdr_readback_average(&light, 3, 2) == 100.0f, "the average");
   CHECK(hdr_readback_average(&light, 0, 2) == 0.0f, "no pixels");
   hdr_readback_meta_scrgb(&meta, &light, 3, 2);
   CHECK(   meta.colour_primaries == 1 && meta.transfer_function == 16
         && meta.max_cll == 500.0f && meta.max_fall == 100.0f
         && meta.write_mdcv, "a PNG's description");
   printf("%s hdr_readback_test (off by %u of 65535 at most)\n",
         failures ? "FAIL" : "PASS", worst);
   return failures ? 1 : 0;
}
