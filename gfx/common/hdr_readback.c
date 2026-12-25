/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <math.h>
#include <string.h>

#include <math/float16.h>

#include "hdr_readback.h"

/* SMPTE ST 2084 */
#define HDR_READBACK_M1 0.1593017578125f
#define HDR_READBACK_M2 78.84375f
#define HDR_READBACK_C1 0.8359375f
#define HDR_READBACK_C2 18.8515625f
#define HDR_READBACK_C3 18.6875f

/* A 10-bit PQ code in nits */
static float hdr_readback_nits[1024];
static bool hdr_readback_nits_made;

static void hdr_readback_make_nits(void)
{
   int i;
   for (i = 0; i < 1024; i++)
   {
      float e   = powf((float)i / 1023.0f, 1.0f / HDR_READBACK_M2);
      float num = e - HDR_READBACK_C1;
      float den = HDR_READBACK_C2 - HDR_READBACK_C3 * e;
      if (num < 0.0f)
         num = 0.0f;
      hdr_readback_nits[i] = powf(num / den, 1.0f / HDR_READBACK_M1)
         * 10000.0f;
   }
   hdr_readback_nits_made = true;
}

/* A NaN is black */
static float hdr_readback_scrgb_nits(float v)
{
   float nits = v * 80.0f;
   if (!(nits > 0.0f))
      return 0.0f;
   return nits > 10000.0f ? 10000.0f : nits;
}

static uint16_t hdr_readback_pq16(float nits)
{
   float y  = powf(nits / 10000.0f, HDR_READBACK_M1);
   float pq = powf((HDR_READBACK_C1 + HDR_READBACK_C2 * y)
         / (1.0f + HDR_READBACK_C3 * y), HDR_READBACK_M2);
   if (pq > 1.0f)
      pq = 1.0f;
   return (uint16_t)(pq * 65535.0f + 0.5f);
}

static float hdr_readback_scrgb(uint16_t *dst, float r, float g, float b,
      hdr_readback_light_t *light)
{
   float level;

   r      = hdr_readback_scrgb_nits(r);
   g      = hdr_readback_scrgb_nits(g);
   b      = hdr_readback_scrgb_nits(b);
   dst[0] = hdr_readback_pq16(r);
   dst[1] = hdr_readback_pq16(g);
   dst[2] = hdr_readback_pq16(b);
   level  = r > g ? r : g;
   if (b > level)
      level = b;
   if (level > light->max)
      light->max = level;
   light->sum += level;
   return level;
}

void hdr_readback_row_half(uint16_t *dst, const uint16_t *src,
      unsigned width, hdr_readback_light_t *light)
{
   while (width)
   {
      const uint16_t *first = dst;
      float level = hdr_readback_scrgb(dst, retro_half_to_float(src[0]),
            retro_half_to_float(src[1]), retro_half_to_float(src[2]), light);
      /* Alpha is discarded. Account for each repeated pixel in the
       * same order as the scalar conversion to keep MaxFALL exact. */
      while (--width && !memcmp(src, src + 4, 3 * sizeof(*src)))
      {
         memcpy(dst + 3, first, 3 * sizeof(*dst));
         light->sum += level;
         src += 4;
         dst += 3;
      }
      src += 4;
      dst += 3;
   }
}

static void hdr_readback_half_table(uint16_t *table)
{
   unsigned i;
   /* Negative values and NaNs are black. At 125 scRGB units
    * (binary16 0x57d0) brightness saturates at 10000 nits. */
   for (i = 0; i < 0x57d0; i++)
      table[i] = hdr_readback_pq16(hdr_readback_scrgb_nits(
               retro_half_to_float((uint16_t)i)));
   memset(table + 0x57d0, 0xff, (0x7c01 - 0x57d0) * sizeof(*table));
   memset(table + 0x7c01, 0, (65536 - 0x7c01) * sizeof(*table));
}

static INLINE void hdr_readback_half_lookup(uint16_t *out, const uint16_t *p,
      unsigned width, const uint16_t *table, hdr_readback_light_t *light)
{
   unsigned x;
   for (x = 0; x < width; x++, p += 4, out += 3)
   {
      /* Positive half codes sort in brightness order. */
      unsigned peak = p[0] <= 0x7c00 ? p[0] : 0;
      float level;
      if (p[1] <= 0x7c00 && p[1] > peak) peak = p[1];
      if (p[2] <= 0x7c00 && p[2] > peak) peak = p[2];
      level = hdr_readback_scrgb_nits(retro_half_to_float((uint16_t)peak));
      if (level > light->max)
         light->max = level;
      light->sum += level;
      out[0] = table[p[0]];
      out[1] = table[p[1]];
      out[2] = table[p[2]];
   }
}

unsigned hdr_readback_half_batches(uint16_t *dst, int x, int y,
      unsigned width, unsigned height, hdr_readback_light_t *light,
      void (*read_pixels)(int, int, unsigned, unsigned, uint16_t *))
{
   size_t stride = (size_t)width * 3;
   unsigned row = 0;
   unsigned rows;
   uint16_t *table;
   if ((size_t)width * height < HDR_READBACK_HALF_MIN_PIXELS || height < 4)
      return 0;
   rows = height - (unsigned)(1 + 65535 / stride);
   table = dst + rows * stride;
   hdr_readback_half_table(table);
   while (rows - row >= 3)
   {
      /* Each pixel needs three output and four input components.
       * Keep both regions below the table and above earlier output. */
      unsigned n = (rows - row) * 3 / 7;
      unsigned count = n * width;
      uint16_t *src = dst + n * stride;
      read_pixels(x, y + (int)row, width, n, src);
      hdr_readback_half_lookup(dst, src, count, table, light);
      dst += n * stride;
      row += n;
   }
   return row;
}

void hdr_readback_half_rect(uint16_t *dst, const uint8_t *src, size_t pitch,
      unsigned width, unsigned height, bool flip, hdr_readback_light_t *light)
{
   size_t stride = (size_t)width * 3;
   unsigned y = 0;
   if (!width || !height)
      return;

   /* Borrow whole rows that will be written last. Each binary16 code
    * needs one RGB48 component. Keep small captures on the row path. */
   if ((size_t)width * height >= HDR_READBACK_HALF_MIN_PIXELS && height > 1)
   {
      unsigned rows = height - (unsigned)(1 + 65535 / stride);
      uint16_t *table = flip ? dst : dst + rows * stride;
      hdr_readback_half_table(table);
      for (; y < rows; y++)
      {
         const uint16_t *p = (const uint16_t*)(src + y * pitch);
         uint16_t *out = dst + (flip ? height - 1 - y : y) * stride;
         hdr_readback_half_lookup(out, p, width, table, light);
      }
   }
   for (; y < height; y++)
      hdr_readback_row_half(dst + (flip ? height - 1 - y : y) * stride,
            (const uint16_t*)(src + y * pitch), width, light);
}

void hdr_readback_row_float(uint16_t *dst, const float *src,
      unsigned width, hdr_readback_light_t *light)
{
   while (width)
   {
      const uint16_t *first = dst;
      float level = hdr_readback_scrgb(dst, src[0], src[1], src[2], light);
      while (--width && !memcmp(src, src + 4, 3 * sizeof(*src)))
      {
         memcpy(dst + 3, first, 3 * sizeof(*dst));
         light->sum += level;
         src += 4;
         dst += 3;
      }
      src += 4;
      dst += 3;
   }
}

void hdr_readback_float_rect(uint16_t *dst, int x, int y,
      unsigned width, unsigned height, hdr_readback_light_t *light,
      void (*read_pixels)(int, int, unsigned, unsigned, float *))
{
   unsigned row = 0;
   while (height - row >= 4)
   {
      unsigned n = (height - row) / 4;
      size_t pixels = (size_t)n * width;
      /* Four RGB48 pixels provide 24 bytes. Reserve six for output,
       * then align the 16-byte RGBA input using at most two more.
       * Keep the two regions disjoint throughout conversion. */
      uint16_t *tail = dst + pixels * 3;
      float *src = (float*)(tail + (((uintptr_t)tail & 2) != 0));
      read_pixels(x, y + (int)row, width, n, src);
      hdr_readback_row_float(dst, src, (unsigned)pixels, light);
      dst = tail;
      row += n;
   }

   /* Even a one-row viewport needs no heap storage. */
   for (; row < height; row++)
   {
      float scratch[256 * 4];
      unsigned col = 0;
      while (col < width)
      {
         unsigned n = width - col > 256 ? 256 : width - col;
         read_pixels(x + (int)col, y + (int)row, n, 1, scratch);
         hdr_readback_row_float(dst, scratch, n, light);
         dst += n * 3;
         col += n;
      }
   }
}

void hdr_readback_row_pq10(uint16_t *dst, const uint32_t *src,
      unsigned width, bool red_high, hdr_readback_light_t *light)
{
   unsigned x;
   unsigned red  = red_high ? 20 : 0;
   unsigned blue = 20 - red;

   if (!hdr_readback_nits_made)
      hdr_readback_make_nits();
   for (x = 0; x < width; x++, dst += 3)
   {
      uint32_t r = (src[x] >> red)  & 0x3FF;
      uint32_t g = (src[x] >> 10)   & 0x3FF;
      uint32_t b = (src[x] >> blue) & 0x3FF;
      uint32_t most;
      float level;

      /* The high bits again below, so that 0x3FF is 0xFFFF */
      dst[0] = (uint16_t)((r << 6) | (r >> 4));
      dst[1] = (uint16_t)((g << 6) | (g >> 4));
      dst[2] = (uint16_t)((b << 6) | (b >> 4));
      most   = r > g ? r : g;
      if (b > most)
         most = b;
      level  = hdr_readback_nits[most];
      if (level > light->max)
         light->max = level;
      light->sum += level;
   }
}

float hdr_readback_average(const hdr_readback_light_t *light,
      unsigned width, unsigned height)
{
   if (!width || !height)
      return 0.0f;
   return (float)(light->sum / ((double)width * (double)height));
}

void hdr_readback_meta_scrgb(struct rpng_hdr_metadata *meta,
      const hdr_readback_light_t *light, unsigned width, unsigned height)
{
   memset(meta, 0, sizeof(*meta));
   meta->colour_primaries           = 1;  /* BT.709 */
   meta->transfer_function          = 16; /* SMPTE ST 2084 (PQ) */
   meta->matrix_coefficients        = 0;  /* RGB */
   meta->video_full_range_flag      = 1;
   meta->max_cll                    = light->max;
   meta->max_fall                   = hdr_readback_average(light, width,
         height);
   meta->write_mdcv                 = 1;
   meta->primary_chromaticity[0][0] = 0.640f;
   meta->primary_chromaticity[0][1] = 0.330f;
   meta->primary_chromaticity[1][0] = 0.300f;
   meta->primary_chromaticity[1][1] = 0.600f;
   meta->primary_chromaticity[2][0] = 0.150f;
   meta->primary_chromaticity[2][1] = 0.060f;
   meta->white_point[0]             = 0.3127f; /* D65 */
   meta->white_point[1]             = 0.3290f;
   meta->max_luminance              = 1000.0f;
   meta->min_luminance              = 0.001f;
}

void hdr_readback_meta_hdr10(struct rpng_hdr_metadata *meta,
      const hdr_readback_light_t *light, unsigned width, unsigned height)
{
   hdr_readback_meta_scrgb(meta, light, width, height);
   meta->colour_primaries           = 9;  /* BT.2020 */
   meta->primary_chromaticity[0][0] = 0.708f;
   meta->primary_chromaticity[0][1] = 0.292f;
   meta->primary_chromaticity[1][0] = 0.170f;
   meta->primary_chromaticity[1][1] = 0.797f;
   meta->primary_chromaticity[2][0] = 0.131f;
   meta->primary_chromaticity[2][1] = 0.046f;
}
