/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2018 - Daniel De Matteis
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

/* Compile: gcc -o normal2x.so -shared normal2x.c -std=c99 -O3 -Wall -pedantic -fPIC */

#include "softfilter.h"
#include <stdlib.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#ifdef RARCH_INTERNAL
#define softfilter_get_implementation normal2x_get_implementation
#define softfilter_thread_data normal2x_softfilter_thread_data
#define filter_data normal2x_filter_data
#endif

struct softfilter_thread_data
{
   void *out_data;
   const void *in_data;
   size_t out_pitch;
   size_t in_pitch;
   unsigned colfmt;
   unsigned width;
   unsigned height;
   int first;
   int last;
};

struct filter_data
{
   unsigned threads;
   struct softfilter_thread_data *workers;
   unsigned in_fmt;
};

static unsigned normal2x_generic_input_fmts(void)
{
   return SOFTFILTER_FMT_XRGB8888 | SOFTFILTER_FMT_RGB565;
}

static unsigned normal2x_generic_output_fmts(unsigned input_fmts)
{
   return input_fmts | SOFTFILTER_OUT_WRITE_ONLY;
}

static unsigned normal2x_generic_threads(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;
   return filt->threads;
}

static void *normal2x_generic_create(const struct softfilter_config *config,
      unsigned in_fmt, unsigned out_fmt,
      unsigned max_width, unsigned max_height,
      unsigned threads, softfilter_simd_mask_t simd, void *userdata)
{
   struct filter_data *filt = (struct filter_data*)calloc(1, sizeof(*filt));
   if (!filt)
      return NULL;
   if (!(filt->workers = (struct softfilter_thread_data*)calloc(threads ? threads : 1, sizeof(struct softfilter_thread_data))))
   {
      free(filt);
      return NULL;
   }
   /* Each output row comes from its own source row alone, so the
    * rows are split between the workers. */
   filt->threads = threads ? threads : 1;
   filt->in_fmt  = in_fmt;
   return filt;
}

static void normal2x_generic_output(void *data,
      unsigned *out_width, unsigned *out_height,
      unsigned width, unsigned height)
{
   *out_width  = width << 1;
   *out_height = height << 1;
}

static void normal2x_generic_destroy(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;
   if (!filt)
      return;
   free(filt->workers);
   free(filt);
}

static void normal2x_work_cb_xrgb8888(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   const uint32_t *input              = (const uint32_t*)thr->in_data;
   uint32_t *output                   = (uint32_t*)thr->out_data;
   size_t in_stride                   = thr->in_pitch >> 2;
   size_t out_stride                  = thr->out_pitch >> 2;
   uint32_t x, y;

   for (y = 0; y < thr->height; ++y)
   {
      /* Both output rows from the source: the output, which may be
       * memory slow to read, is never read back. */
      uint32_t *row0 = output;
      uint32_t *row1 = output + out_stride;
      x = 0;
#if defined(__SSE2__)
      for (; x + 4 <= thr->width; x += 4)
      {
         __m128i v = _mm_loadu_si128((const __m128i*)(input + x));
         __m128i l = _mm_unpacklo_epi32(v, v);
         __m128i h = _mm_unpackhi_epi32(v, v);
         _mm_storeu_si128((__m128i*)(row0 + 2 * x), l);
         _mm_storeu_si128((__m128i*)(row0 + 2 * x + 4), h);
         _mm_storeu_si128((__m128i*)(row1 + 2 * x), l);
         _mm_storeu_si128((__m128i*)(row1 + 2 * x + 4), h);
      }
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
      for (; x + 4 <= thr->width; x += 4)
      {
         uint32x4_t   v = vld1q_u32(input + x);
         uint32x4x2_t d = vzipq_u32(v, v);   /* portable on ARMv7+A64  */
         vst1q_u32(row0 + 2 * x,     d.val[0]);
         vst1q_u32(row0 + 2 * x + 4, d.val[1]);
         vst1q_u32(row1 + 2 * x,     d.val[0]);
         vst1q_u32(row1 + 2 * x + 4, d.val[1]);
      }
#endif
      for (; x < thr->width; ++x)
      {
         uint32_t color   = input[x];
         row0[2 * x]       = color;
         row0[2 * x + 1]   = color;
         row1[2 * x]       = color;
         row1[2 * x + 1]   = color;
      }

      input  += in_stride;
      output += out_stride << 1;
   }
}

static void normal2x_work_cb_rgb565(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   const uint16_t *input              = (const uint16_t*)thr->in_data;
   uint16_t *output                   = (uint16_t*)thr->out_data;
   size_t in_stride                   = thr->in_pitch >> 1;
   size_t out_stride                  = thr->out_pitch >> 1;
   unsigned x, y;

   for (y = 0; y < thr->height; ++y)
   {
      uint16_t *row0 = output;
      uint16_t *row1 = output + out_stride;
      x = 0;
#if defined(__SSE2__)
      for (; x + 8 <= thr->width; x += 8)
      {
         __m128i v = _mm_loadu_si128((const __m128i*)(input + x));
         __m128i l = _mm_unpacklo_epi16(v, v);
         __m128i h = _mm_unpackhi_epi16(v, v);
         _mm_storeu_si128((__m128i*)(row0 + 2 * x), l);
         _mm_storeu_si128((__m128i*)(row0 + 2 * x + 8), h);
         _mm_storeu_si128((__m128i*)(row1 + 2 * x), l);
         _mm_storeu_si128((__m128i*)(row1 + 2 * x + 8), h);
      }
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
      for (; x + 8 <= thr->width; x += 8)
      {
         uint16x8_t   v = vld1q_u16(input + x);
         uint16x8x2_t d = vzipq_u16(v, v);
         vst1q_u16(row0 + 2 * x,     d.val[0]);
         vst1q_u16(row0 + 2 * x + 8, d.val[1]);
         vst1q_u16(row1 + 2 * x,     d.val[0]);
         vst1q_u16(row1 + 2 * x + 8, d.val[1]);
      }
#endif
      for (; x < thr->width; ++x)
      {
         uint16_t color   = input[x];
         row0[2 * x]       = color;
         row0[2 * x + 1]   = color;
         row1[2 * x]       = color;
         row1[2 * x + 1]   = color;
      }

      input                    += in_stride;
      output                   += out_stride << 1;
   }
}

static void normal2x_generic_packets(void *data,
      struct softfilter_work_packet *packets,
      void *output, size_t output_stride,
      const void *input, unsigned width, unsigned height, size_t input_stride)
{
   unsigned i;
   struct filter_data *filt = (struct filter_data*)data;

   for (i = 0; i < filt->threads; i++)
   {
      struct softfilter_thread_data *thr = &filt->workers[i];
      unsigned y_start = (height * i) / filt->threads;
      unsigned y_end   = (height * (i + 1)) / filt->threads;

      thr->out_data  = (uint8_t*)output + (size_t)y_start * 2 * output_stride;
      thr->in_data   = (const uint8_t*)input + (size_t)y_start * input_stride;
      thr->out_pitch = output_stride;
      thr->in_pitch  = input_stride;
      thr->width     = width;
      thr->height    = y_end - y_start;

      if (filt->in_fmt == SOFTFILTER_FMT_XRGB8888)
         packets[i].work = normal2x_work_cb_xrgb8888;
      else if (filt->in_fmt == SOFTFILTER_FMT_RGB565)
         packets[i].work = normal2x_work_cb_rgb565;
      packets[i].thread_data = thr;
   }
}

static const struct softfilter_implementation normal2x_generic = {
   normal2x_generic_input_fmts,
   normal2x_generic_output_fmts,

   normal2x_generic_create,
   normal2x_generic_destroy,

   normal2x_generic_threads,
   normal2x_generic_output,
   normal2x_generic_packets,

   SOFTFILTER_API_VERSION,
   "Normal2x",
   "normal2x",
};

const struct softfilter_implementation *softfilter_get_implementation(
      softfilter_simd_mask_t simd)
{
   return &normal2x_generic;
}

#ifdef RARCH_INTERNAL
#undef softfilter_get_implementation
#undef softfilter_thread_data
#undef filter_data
#endif
