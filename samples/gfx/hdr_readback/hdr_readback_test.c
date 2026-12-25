/* gfx/common/hdr_readback.c: every half and every 10-bit code, against
 * SMPTE ST 2084 worked out in double. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

static unsigned reads;

static void read_pixels(int x, int y, unsigned w, unsigned h, float *p)
{
   unsigned i, j;
   reads++;
   CHECK(!((uintptr_t)p & 3), "aligned RGBA input");
   for (j = 0; j < h; j++)
      for (i = 0; i < w; i++, p += 4)
      {
         p[0] = (float)((x + i) % 17) / 8;
         p[1] = (float)((y + j) % 23) / 16;
         p[2] = p[0] + p[1];
         p[3] = 1;
      }
}

static void read_half(int x, int y, unsigned w, unsigned h, uint16_t *p)
{
   unsigned i, j;
   reads++;
   for (j = 0; j < h; j++)
      for (i = 0; i < w; i++, p += 4)
      {
         float r = (float)((x + i) % 17) / 8;
         float g = (float)((y + j) % 23) / 16;
         p[0] = retro_float_to_half(r);
         p[1] = retro_float_to_half(g);
         p[2] = retro_float_to_half(r + g);
         p[3] = 0x3c00;
      }
}

static void test_rect(unsigned w, unsigned h, unsigned offset)
{
   size_t bytes = (size_t)w * h * 6;
   uint16_t *base = (uint16_t*)malloc(bytes + offset * 2);
   uint16_t *expected = (uint16_t*)malloc(bytes);
   float *row = (float*)malloc(w * 4 * sizeof(float));
   hdr_readback_light_t ref = {0}, actual = {0};
   unsigned i;
   CHECK(base && expected && row, "rectangle allocation");
   if (base && expected && row)
   {
      base[0] = 0xbeef;
      for (i = 0; i < h; i++)
      {
         read_pixels(5, 7 + i, w, 1, row);
         hdr_readback_row_float(expected + i * w * 3, row, w, &ref);
      }
      reads = 0;
      i = hdr_readback_half_batches(base + offset, 5, 7, w, h, &actual, read_half);
      CHECK((i != 0) == ((size_t)w * h >= HDR_READBACK_HALF_MIN_PIXELS),
            "half batch selection");
      hdr_readback_float_rect(base + offset + i * w * 3, 5, 7 + i, w,
            h - i, &actual, read_pixels);
      CHECK(!offset || base[0] == 0xbeef, "rectangle prefix");
      CHECK(!memcmp(expected, base + offset, bytes), "batched RGB48");
      CHECK(actual.sum == ref.sum && actual.max == ref.max, "batched light");
      if (h >= 128)
         CHECK(reads < h / 2, "batched read count");
   }
   free(row);
   free(expected);
   free(base);
}

static void test_runs(void)
{
   uint16_t half[64 * 4], ref[64 * 3], out[64 * 3];
   float values[64 * 4];
   hdr_readback_light_t single = {0}, group = {0}, floats = {0};
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      unsigned j = i * 4;
      half[j]     = i < 31 ? 0x3c00 : 0x4000;
      half[j + 1] = i < 32 ? 0x7e00 : 0x3800;
      half[j + 2] = i < 33 ? 0x3400 : 0x3c00;
      half[j + 3] = i;
      values[j]     = retro_half_to_float(half[j]);
      values[j + 1] = retro_half_to_float(half[j + 1]);
      values[j + 2] = retro_half_to_float(half[j + 2]);
      values[j + 3] = (float)i;
      hdr_readback_row_half(ref + 3 * i, half + j, 1, &single);
   }
   hdr_readback_row_half(out, half, 64, &group);
   CHECK(!memcmp(out, ref, sizeof(out)) && single.sum == group.sum
         && single.max == group.max, "half runs with varying alpha");
   memset(out, 0, sizeof(out));
   hdr_readback_row_float(out, values, 64, &floats);
   CHECK(!memcmp(out, ref, sizeof(out)) && single.sum == floats.sum
         && single.max == floats.max, "float runs with varying alpha");
}

static void test_half_rect(unsigned w, unsigned h)
{
   size_t pitch = (size_t)w * 4 + 8;
   size_t bytes = (size_t)w * h * 6;
   uint16_t *src = (uint16_t*)malloc(h * pitch * sizeof(*src));
   uint16_t *dst = (uint16_t*)malloc(bytes);
   uint16_t *ref = (uint16_t*)malloc(bytes);
   unsigned x, y, flip;
   CHECK(src && dst && ref, "half rectangle allocation");
   if (src && dst && ref)
   {
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            uint16_t *p = src + y * pitch + x * 4;
            unsigned i = y * w + x;
            p[0] = (uint16_t)i;
            p[1] = (uint16_t)(i * 13);
            p[2] = (uint16_t)(i * 37);
            p[3] = 0;
         }
      for (flip = 0; flip < 2; flip++)
      {
         hdr_readback_light_t single = {0}, batch = {0};
         for (y = 0; y < h; y++)
            hdr_readback_row_half(ref + (flip ? h - 1 - y : y) * w * 3,
                  src + y * pitch, w, &single);
         hdr_readback_half_rect(dst, (const uint8_t*)src, pitch * sizeof(*src),
               w, h, flip != 0, &batch);
         CHECK(!memcmp(dst, ref, bytes), "half rectangle pixels");
         CHECK(single.sum == batch.sum && single.max == batch.max,
               "half rectangle brightness");
      }
   }
   free(src);
   free(dst);
   free(ref);
}

int main(void)
{
   hdr_readback_light_t light;
   struct rpng_hdr_metadata meta;
   uint32_t code;
   unsigned i, worst = 0, high = 0;
   uint16_t half[4], out[3], from_float[3];
   float value[4];

   test_runs();
   test_half_rect(257, 13);
   test_half_rect(1024, 512);
   test_half_rect(1031, 517);
   for (i = 1; i <= 19; i++)
   {
      test_rect(1, i, 0);
      test_rect(257, i, 1);
      test_rect(513, i, 0);
   }
   test_rect(1920, 128, 1);
   test_rect(1024, 512, 0);
   test_rect(1031, 517, 1);
   test_rect(17, 2160, 0);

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
   hdr_readback_meta_hdr10(&meta, &light, 3, 2);
   CHECK(   meta.colour_primaries == 9 && meta.transfer_function == 16
         && meta.max_cll == 500.0f && meta.max_fall == 100.0f
         && meta.write_mdcv && meta.primary_chromaticity[0][0] == 0.708f
         && meta.primary_chromaticity[1][1] == 0.797f
         && meta.primary_chromaticity[2][1] == 0.046f
         && meta.white_point[0] == 0.3127f, "an HDR10 PNG's description");
   printf("%s hdr_readback_test (off by %u of 65535 at most)\n",
         failures ? "FAIL" : "PASS", worst);
   return failures ? 1 : 0;
}
