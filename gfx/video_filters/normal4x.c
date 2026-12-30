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

/* Compile: gcc -o normal4x.so -shared normal4x.c -std=c99 -O3 -Wall -pedantic -fPIC */

#include "softfilter.h"
#include <stdlib.h>

#include "softfilter_simd.h"

#ifdef RARCH_INTERNAL
#define softfilter_get_implementation normal4x_get_implementation
#define softfilter_thread_data normal4x_softfilter_thread_data
#define filter_data normal4x_filter_data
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

static unsigned normal4x_generic_input_fmts(void)
{
   return SOFTFILTER_FMT_XRGB8888 | SOFTFILTER_FMT_RGB565;
}

static unsigned normal4x_generic_output_fmts(unsigned input_fmts)
{
   return input_fmts | SOFTFILTER_OUT_WRITE_ONLY;
}

static unsigned normal4x_generic_threads(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;
   return filt->threads;
}

static void *normal4x_generic_create(const struct softfilter_config *config,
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

static void normal4x_generic_output(void *data,
      unsigned *out_width, unsigned *out_height,
      unsigned width, unsigned height)
{
   *out_width  = width << 2;
   *out_height = height << 2;
}

static void normal4x_generic_destroy(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;
   if (!filt)
      return;
   free(filt->workers);
   free(filt);
}

static void normal4x_work_cb_xrgb8888(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   const uint32_t *input              = (const uint32_t*)thr->in_data;
   uint32_t *output                   = (uint32_t*)thr->out_data;
   size_t in_stride                   = thr->in_pitch >> 2;
   size_t out_stride                  = thr->out_pitch >> 2;
   unsigned x, y, r;

   for (y = 0; y < thr->height; ++y)
   {
      /* All four output rows from the source: the output, which may be
       * memory slow to read, is never read back. */
      x = 0;
#if defined(SOFTFILTER_HAVE_SSE2)
      for (; x + 4 <= thr->width; x += 4)
      {
         uint32_t *out = output + 4 * x;
         __m128i v = _mm_loadu_si128((const __m128i*)(input + x));
         __m128i a = _mm_shuffle_epi32(v, 0x00);
         __m128i b = _mm_shuffle_epi32(v, 0x55);
         __m128i c = _mm_shuffle_epi32(v, 0xaa);
         __m128i d = _mm_shuffle_epi32(v, 0xff);
         for (r = 0; r < 4; r++, out += out_stride)
         {
            _mm_storeu_si128((__m128i*)out,        a);
            _mm_storeu_si128((__m128i*)(out + 4),  b);
            _mm_storeu_si128((__m128i*)(out + 8),  c);
            _mm_storeu_si128((__m128i*)(out + 12), d);
         }
      }
#elif defined(SOFTFILTER_HAVE_NEON)
      for (; x + 4 <= thr->width; x += 4)
      {
         uint32_t *out = output + 4 * x;
         uint32x4_t v = vld1q_u32(input + x);
         uint32x4_t a = vdupq_lane_u32(vget_low_u32(v),  0);
         uint32x4_t b = vdupq_lane_u32(vget_low_u32(v),  1);
         uint32x4_t c = vdupq_lane_u32(vget_high_u32(v), 0);
         uint32x4_t d = vdupq_lane_u32(vget_high_u32(v), 1);
         for (r = 0; r < 4; r++, out += out_stride)
         {
            vst1q_u32(out,      a);
            vst1q_u32(out + 4,  b);
            vst1q_u32(out + 8,  c);
            vst1q_u32(out + 12, d);
         }
      }
#endif
      for (; x < thr->width; ++x)
      {
         uint32_t color = input[x];
         uint32_t *out  = output + 4 * x;
         for (r = 0; r < 4; r++, out += out_stride)
         {
            out[0] = color;
            out[1] = color;
            out[2] = color;
            out[3] = color;
         }
      }

      input  += in_stride;
      output += out_stride << 2;
   }
}

static void normal4x_work_cb_rgb565(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   const uint16_t *input              = (const uint16_t*)thr->in_data;
   uint16_t *output                   = (uint16_t*)thr->out_data;
   size_t in_stride                   = thr->in_pitch >> 1;
   size_t out_stride                  = thr->out_pitch >> 1;
   unsigned x, y, r;

   for (y = 0; y < thr->height; ++y)
   {
      /* All four output rows from the source: the output, which may be
       * memory slow to read, is never read back. */
      x = 0;
#if defined(SOFTFILTER_HAVE_SSE2)
      for (; x + 8 <= thr->width; x += 8)
      {
         uint16_t *out = output + 4 * x;
         __m128i v = _mm_loadu_si128((const __m128i*)(input + x));
         __m128i l = _mm_unpacklo_epi16(v, v);
         __m128i h = _mm_unpackhi_epi16(v, v);
         __m128i a = _mm_unpacklo_epi32(l, l);
         __m128i b = _mm_unpackhi_epi32(l, l);
         __m128i c = _mm_unpacklo_epi32(h, h);
         __m128i d = _mm_unpackhi_epi32(h, h);
         for (r = 0; r < 4; r++, out += out_stride)
         {
            _mm_storeu_si128((__m128i*)out,        a);
            _mm_storeu_si128((__m128i*)(out + 8),  b);
            _mm_storeu_si128((__m128i*)(out + 16),  c);
            _mm_storeu_si128((__m128i*)(out + 24), d);
         }
      }
#elif defined(SOFTFILTER_HAVE_NEON)
      for (; x + 8 <= thr->width; x += 8)
      {
         uint16_t *out = output + 4 * x;
         uint16x8_t v   = vld1q_u16(input + x);
         uint16x8x2_t t = vzipq_u16(v, v);
         uint16x8x2_t l = vzipq_u16(t.val[0], t.val[0]);
         uint16x8x2_t h = vzipq_u16(t.val[1], t.val[1]);
         uint16x8_t a   = l.val[0];
         uint16x8_t b   = l.val[1];
         uint16x8_t c   = h.val[0];
         uint16x8_t d   = h.val[1];
         for (r = 0; r < 4; r++, out += out_stride)
         {
            vst1q_u16(out,      a);
            vst1q_u16(out + 8,  b);
            vst1q_u16(out + 16,  c);
            vst1q_u16(out + 24, d);
         }
      }
#endif
      for (; x < thr->width; ++x)
      {
         uint16_t color = input[x];
         uint16_t *out  = output + 4 * x;
         for (r = 0; r < 4; r++, out += out_stride)
         {
            out[0] = color;
            out[1] = color;
            out[2] = color;
            out[3] = color;
         }
      }

      input  += in_stride;
      output += out_stride << 2;
   }
}

static void normal4x_generic_packets(void *data,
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

      thr->out_data  = (uint8_t*)output + (size_t)y_start * 4 * output_stride;
      thr->in_data   = (const uint8_t*)input + (size_t)y_start * input_stride;
      thr->out_pitch = output_stride;
      thr->in_pitch  = input_stride;
      thr->width     = width;
      thr->height    = y_end - y_start;

      if (filt->in_fmt == SOFTFILTER_FMT_XRGB8888)
         packets[i].work = normal4x_work_cb_xrgb8888;
      else if (filt->in_fmt == SOFTFILTER_FMT_RGB565)
         packets[i].work = normal4x_work_cb_rgb565;
      packets[i].thread_data = thr;
   }
}

static const struct softfilter_implementation normal4x_generic = {
   normal4x_generic_input_fmts,
   normal4x_generic_output_fmts,

   normal4x_generic_create,
   normal4x_generic_destroy,

   normal4x_generic_threads,
   normal4x_generic_output,
   normal4x_generic_packets,

   SOFTFILTER_API_VERSION,
   "Normal4x",
   "normal4x",
};

const struct softfilter_implementation *softfilter_get_implementation(
      softfilter_simd_mask_t simd)
{
   return &normal4x_generic;
}

#ifdef RARCH_INTERNAL
#undef softfilter_get_implementation
#undef softfilter_thread_data
#undef filter_data
#endif
