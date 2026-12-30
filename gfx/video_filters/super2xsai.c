/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2010-2014 - Daniel De Matteis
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

/* Compile: gcc -o supertwoxsai.so -shared supertwoxsai.c -std=c99 -O3 -Wall -pedantic -fPIC */

#include "softfilter.h"
#include <stdlib.h>

/* Vector runs over blocks of one colour (see softfilter_copyrun.h) */
#include "softfilter_copyrun.h"

#ifdef RARCH_INTERNAL
#define softfilter_get_implementation supertwoxsai_get_implementation
#define softfilter_thread_data supertwoxsai_softfilter_thread_data
#define filter_data supertwoxsai_filter_data
#endif

#define SUPERTWOXSAI_SCALE 2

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
   /* frame rows below this worker's slice, which its neighbourhood
    * may read into */
   unsigned below;
};

struct filter_data
{
   unsigned threads;
   struct softfilter_thread_data *workers;
   unsigned in_fmt;
   /* The copy runs for this machine (NULL without a vector tier) */
   struct softfilter_copyrun copyrun;
};

static unsigned supertwoxsai_generic_input_fmts(void)
{
   return SOFTFILTER_FMT_RGB565 | SOFTFILTER_FMT_XRGB8888;
}

static unsigned supertwoxsai_generic_output_fmts(unsigned input_fmts)
{
   return input_fmts | SOFTFILTER_OUT_WRITE_ONLY;
}

static unsigned supertwoxsai_generic_threads(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;
   return filt->threads;
}

static void *supertwoxsai_generic_create(const struct softfilter_config *config,
      unsigned in_fmt, unsigned out_fmt,
      unsigned max_width, unsigned max_height,
      unsigned threads, softfilter_simd_mask_t simd, void *userdata)
{
   struct filter_data *filt = (struct filter_data*)calloc(1, sizeof(*filt));
   if (!filt)
      return NULL;

   if (!(filt->workers = (struct softfilter_thread_data*)calloc(threads, sizeof(struct softfilter_thread_data))))
   {
      free(filt);
      return NULL;
   }
   /* Apparently the code is not thread-safe,
    * so force single threaded operation... */
   filt->threads = threads;
   filt->in_fmt  = in_fmt;

   softfilter_copy3_pick(&filt->copyrun, simd);
   return filt;
}

static void supertwoxsai_generic_output(void *data, unsigned *out_width, unsigned *out_height,
      unsigned width, unsigned height)
{
   *out_width  = width * SUPERTWOXSAI_SCALE;
   *out_height = height * SUPERTWOXSAI_SCALE;
}

static void supertwoxsai_generic_destroy(void *data)
{
   struct filter_data *filt = (struct filter_data*)data;

   if (!filt)
      return;

   free(filt->workers);
   free(filt);
}

#define supertwoxsai_interpolate_xrgb8888(A, B) ((((A) & 0xFEFEFEFE) >> 1) + (((B) & 0xFEFEFEFE) >> 1) + ((A) & (B) & 0x01010101))

#define supertwoxsai_interpolate2_xrgb8888(A, B, C, D) ((((A) & 0xFCFCFCFC) >> 2) + (((B) & 0xFCFCFCFC) >> 2) + (((C) & 0xFCFCFCFC) >> 2) + (((D) & 0xFCFCFCFC) >> 2) + (((((A) & 0x03030303) + ((B) & 0x03030303) + ((C) & 0x03030303) + ((D) & 0x03030303)) >> 2) & 0x03030303))

#define supertwoxsai_interpolate_rgb565(A, B) ((((A) & 0xF7DE) >> 1) + (((B) & 0xF7DE) >> 1) + ((A) & (B) & 0x0821));

#define supertwoxsai_interpolate2_rgb565(A, B, C, D) ((((A) & 0xE79C) >> 2) + (((B) & 0xE79C) >> 2) + (((C) & 0xE79C) >> 2) + (((D) & 0xE79C) >> 2)  + (((((A) & 0x1863) + ((B) & 0x1863) + ((C) & 0x1863) + ((D) & 0x1863)) >> 2) & 0x1863))

#define supertwoxsai_result(A, B, C, D) (((A) != (C) || (A) != (D)) - ((B) != (C) || (B) != (D)))

#ifndef supertwoxsai_declare_variables
/* prevline/nextline/nextline2 are row offsets already clamped against
 * the top and bottom of the frame, and xm1/xp1/xp2 are column offsets
 * clamped against its left and right edge, so the sampled
 * neighbourhood never reaches outside the source. */
#define supertwoxsai_declare_variables(typename_t, in, prevline, nextline, nextline2, xm1, xp1, xp2) \
         typename_t product1a, product1b, product2a, product2b; \
         const typename_t colorB0 = *(in - prevline + xm1); \
         const typename_t colorB1 = *(in - prevline); \
         const typename_t colorB2 = *(in - prevline + xp1); \
         const typename_t colorB3 = *(in - prevline + xp2); \
         const typename_t color4  = *(in + xm1); \
         const typename_t color5  = *(in); \
         const typename_t color6  = *(in + xp1); \
         const typename_t colorS2 = *(in + xp2); \
         const typename_t color1  = *(in + nextline + xm1); \
         const typename_t color2  = *(in + nextline); \
         const typename_t color3  = *(in + nextline + xp1); \
         const typename_t colorS1 = *(in + nextline + xp2); \
         const typename_t colorA0 = *(in + nextline2 + xm1); \
         const typename_t colorA1 = *(in + nextline2); \
         const typename_t colorA2 = *(in + nextline2 + xp1); \
         const typename_t colorA3 = *(in + nextline2 + xp2)
#endif

#ifndef supertwoxsai_function
#define supertwoxsai_function(result_cb, interpolate_cb, interpolate2_cb) \
         if (color2 == color6 && color5 != color3) \
            product2b = product1b = color2; \
         else if (color5 == color3 && color2 != color6) \
            product2b = product1b = color5; \
         else if (color5 == color3 && color2 == color6) \
         { \
            int r = 0; \
            r += result_cb(color6, color5, color1, colorA1); \
            r += result_cb(color6, color5, color4, colorB1); \
            r += result_cb(color6, color5, colorA2, colorS1); \
            r += result_cb(color6, color5, colorB2, colorS2); \
            if (r > 0) \
               product2b = product1b = color6; \
            else if (r < 0) \
               product2b = product1b = color5; \
            else \
               product2b = product1b = interpolate_cb(color5, color6); \
         } \
         else \
         { \
            if (color6 == color3 && color3 == colorA1 && color2 != colorA2 && color3 != colorA0) \
               product2b = interpolate2_cb(color3, color3, color3, color2); \
            else if ((color5 == color2 && color2 == colorA2) & (colorA1 != color3 && color2 != colorA3)) \
               product2b = interpolate2_cb(color2, color2, color2, color3); \
            else \
               product2b = interpolate_cb(color2, color3); \
            if (color6 == color3 && color6 == colorB1 && color5 != colorB2 && color6 != colorB0) \
               product1b = interpolate2_cb(color6, color6, color6, color5); \
            else if (color5 == color2 && color5 == colorB2 && colorB1 != color6 && color5 != colorB3) \
               product1b = interpolate2_cb(color6, color5, color5, color5); \
            else \
               product1b = interpolate_cb(color5, color6); \
         } \
         if (color5 == color3 && color2 != color6 && color4 == color5 && color5 != colorA2) \
         { \
            product2a = interpolate_cb(color2, color5); \
         } \
         else if (color5 == color1 && color6 == color5 && color4 != color2 && color5 != colorA0) \
         { \
            product2a = interpolate_cb(color2, color5); \
         } \
         else \
            product2a = color2; \
         if (color2 == color6 && color5 != color3 && color1 == color2 && color2 != colorB2) \
         { \
            product1a = interpolate_cb(color2, color5); \
         } \
         else if (color4 == color2 && color3 == color2 && color1 != color5 && color2 != colorB0) \
         { \
            product1a = interpolate_cb(color2, color5); \
         } \
         else \
            product1a = color5; \
         out[0] = product1a; \
         out[1] = product1b; \
         out[dst_stride] = product2a; \
         out[dst_stride + 1] = product2b; \
         ++in; \
         out += 2
#endif

#ifdef SOFTFILTER_HAVE_COPYRUN
/* One pixel of xrgb8888, the plain loop's body: for pixels a copy run
 * finds are not in a block of one colour. */
static SOFTFILTER_FORCE_INLINE void supertwoxsai_full_xrgb8888(const uint32_t *row,
      unsigned x, unsigned width, unsigned prevline, unsigned nextline,
      unsigned nextline2, uint32_t *dst, unsigned dst_stride)
{
   const uint32_t *in = row + x;
   uint32_t *out      = dst + 2 * x;
   unsigned finish = width - x;
   {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint32_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint32_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_xrgb8888, supertwoxsai_interpolate2_xrgb8888);
         }
   }
   (void)in;
   (void)out;
}

/* Pixels x0 up to x1 of a row of xrgb8888, in the plain loop's own form */
static void supertwoxsai_seg_xrgb8888(const uint32_t *row, unsigned x0,
      unsigned x1, unsigned width, unsigned prevline, unsigned nextline,
      unsigned nextline2, uint32_t *dst, unsigned dst_stride)
{
   const uint32_t *in = row + x0;
   uint32_t *out      = dst + 2 * x0;
   unsigned finish;
   for (finish = width - x0; finish > width - x1; finish -= 1)
   {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint32_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint32_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_xrgb8888, supertwoxsai_interpolate2_xrgb8888);
         }
   }
}

static void supertwoxsai_vec_xrgb8888(const struct filter_data *filt,
      unsigned width, unsigned height, int first, unsigned below,
      const uint32_t *src, unsigned src_stride, uint32_t *dst,
      unsigned dst_stride)
{
   SOFTFILTER_COPYRUN_ROWS(uint32_t, supertwoxsai_full_xrgb8888, supertwoxsai_seg_xrgb8888,
         filt->copyrun.xrgb8888, filt->copyrun.lanes_xrgb8888)
}

/* One pixel of rgb565, the plain loop's body: for pixels a copy run
 * finds are not in a block of one colour. */
static SOFTFILTER_FORCE_INLINE void supertwoxsai_full_rgb565(const uint16_t *row,
      unsigned x, unsigned width, unsigned prevline, unsigned nextline,
      unsigned nextline2, uint16_t *dst, unsigned dst_stride)
{
   const uint16_t *in = row + x;
   uint16_t *out      = dst + 2 * x;
   unsigned finish = width - x;
   {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint16_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint16_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_rgb565, supertwoxsai_interpolate2_rgb565);
         }
   }
   (void)in;
   (void)out;
}

/* Pixels x0 up to x1 of a row of rgb565, in the plain loop's own form */
static void supertwoxsai_seg_rgb565(const uint16_t *row, unsigned x0,
      unsigned x1, unsigned width, unsigned prevline, unsigned nextline,
      unsigned nextline2, uint16_t *dst, unsigned dst_stride)
{
   const uint16_t *in = row + x0;
   uint16_t *out      = dst + 2 * x0;
   unsigned finish;
   for (finish = width - x0; finish > width - x1; finish -= 1)
   {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint16_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint16_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_rgb565, supertwoxsai_interpolate2_rgb565);
         }
   }
}

static void supertwoxsai_vec_rgb565(const struct filter_data *filt,
      unsigned width, unsigned height, int first, unsigned below,
      const uint16_t *src, unsigned src_stride, uint16_t *dst,
      unsigned dst_stride)
{
   SOFTFILTER_COPYRUN_ROWS(uint16_t, supertwoxsai_full_rgb565, supertwoxsai_seg_rgb565,
         filt->copyrun.rgb565, filt->copyrun.lanes_rgb565)
}

#else
static void supertwoxsai_generic_xrgb8888(unsigned width, unsigned height,
      int first, unsigned below, uint32_t *src,
      unsigned src_stride, uint32_t *dst, unsigned dst_stride)
{
   unsigned finish;
   unsigned row = 0;

   for (; height; height--, row++)
   {
      uint32_t *in             = (uint32_t*)src;
      uint32_t *out            = (uint32_t*)dst;
      /* Rows above are only unavailable on the frame's very first row;
       * a worker that does not start at the top can always read back
       * into the preceding slice. */
      unsigned prevline  = (first == 0 && row == 0) ? 0 : src_stride;
      /* Rows below this one in the frame: the rest of this slice and
       * the slices after it. Clamped against the frame, not the
       * slice: a worker whose slice ends a row above the bottom,
       * behind a one-row slice, would otherwise read past it. */
      unsigned rows_below = (height - 1) + below;
      unsigned nextline   = rows_below >= 1 ? src_stride : 0;
      unsigned nextline2  = rows_below >= 2 ? 2 * src_stride : nextline;

      for (finish = width; finish; finish -= 1)
      {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint32_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint32_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_xrgb8888, supertwoxsai_interpolate2_xrgb8888);
         }
      }

      src += src_stride;
      dst += 2 * dst_stride;
   }
}

static void supertwoxsai_generic_rgb565(unsigned width, unsigned height,
      int first, unsigned below, uint16_t *src,
      unsigned src_stride, uint16_t *dst, unsigned dst_stride)
{
   unsigned finish;
   unsigned row = 0;

   for (; height; height--, row++)
   {
      uint16_t *in             = (uint16_t*)src;
      uint16_t *out            = (uint16_t*)dst;
      /* Rows above are only unavailable on the frame's very first row;
       * a worker that does not start at the top can always read back
       * into the preceding slice. */
      unsigned prevline  = (first == 0 && row == 0) ? 0 : src_stride;
      /* Rows below this one in the frame: the rest of this slice and
       * the slices after it. Clamped against the frame, not the
       * slice: a worker whose slice ends a row above the bottom,
       * behind a one-row slice, would otherwise read past it. */
      unsigned rows_below = (height - 1) + below;
      unsigned nextline   = rows_below >= 1 ? src_stride : 0;
      unsigned nextline2  = rows_below >= 2 ? 2 * src_stride : nextline;

      for (finish = width; finish; finish -= 1)
      {
         /* finish counts down from width, so it doubles as the distance
          * to the right edge. */
         int xm1 = (finish < width) ? -1 : 0;
         int xp1 = (finish > 1) ? 1 : 0;
         int xp2 = (finish > 2) ? 2 : (int)finish - 1;

         /* A flat 2x2 block - the pixel and its right, lower and
          * lower-right neighbours all one colour - comes out as that
          * colour in all four pixels whichever rule applies (the
          * tie-break's terms all cancel, and the colour blended with
          * itself is the colour), so it is written without loading the
          * rest of the neighbourhood or running the rules. */
         uint16_t flat_ = *in;
         if (     flat_ == *(in + xp1)
               && flat_ == *(in + nextline)
               && flat_ == *(in + nextline + xp1))
         {
            out[0] = out[1] = out[dst_stride] = out[dst_stride + 1] = flat_;
            ++in;
            out += 2;
         }
         else
         {
            supertwoxsai_declare_variables(uint16_t, in, prevline, nextline, nextline2,
                  xm1, xp1, xp2);

            /*---------------------------    B1 B2
             *                             4  5  6 S2
             *                             1  2  3 S1
             *                               A1 A2
             *--------------------------------------
             */

            supertwoxsai_function(supertwoxsai_result, supertwoxsai_interpolate_rgb565, supertwoxsai_interpolate2_rgb565);
         }
      }

      src += src_stride;
      dst += 2 * dst_stride;
   }
}
#endif

static void supertwoxsai_work_cb_rgb565(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   uint16_t *input                    = (uint16_t*)thr->in_data;
   uint16_t *output                   = (uint16_t*)thr->out_data;
   unsigned width                     = thr->width;
   unsigned height                    = thr->height;
#ifdef SOFTFILTER_HAVE_COPYRUN
   supertwoxsai_vec_rgb565((const struct filter_data*)data, width, height,
         thr->first, thr->below, input,
        (unsigned)(thr->in_pitch / SOFTFILTER_BPP_RGB565),
        output,
        (unsigned)(thr->out_pitch / SOFTFILTER_BPP_RGB565));
#else
   supertwoxsai_generic_rgb565(width, height,
         thr->first, thr->below, input,
        (unsigned)(thr->in_pitch / SOFTFILTER_BPP_RGB565),
        output,
        (unsigned)(thr->out_pitch / SOFTFILTER_BPP_RGB565));
#endif
}

static void supertwoxsai_work_cb_xrgb8888(void *data, void *thread_data)
{
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   uint32_t *input                    = (uint32_t*)thr->in_data;
   uint32_t *output                   = (uint32_t*)thr->out_data;
   unsigned width                     = thr->width;
   unsigned height                    = thr->height;
#ifdef SOFTFILTER_HAVE_COPYRUN
   supertwoxsai_vec_xrgb8888((const struct filter_data*)data, width, height,
         thr->first, thr->below, input,
	 (unsigned)(thr->in_pitch / SOFTFILTER_BPP_XRGB8888),
	 output,
	 (unsigned)(thr->out_pitch / SOFTFILTER_BPP_XRGB8888));
#else
   supertwoxsai_generic_xrgb8888(width, height,
         thr->first, thr->below, input,
	 (unsigned)(thr->in_pitch / SOFTFILTER_BPP_XRGB8888),
	 output,
	 (unsigned)(thr->out_pitch / SOFTFILTER_BPP_XRGB8888));
#endif
}

static void supertwoxsai_generic_packets(void *data,
      struct softfilter_work_packet *packets,
      void *output, size_t output_stride,
      const void *input, unsigned width, unsigned height, size_t input_stride)
{
   unsigned i;
   struct filter_data *filt = (struct filter_data*)data;

   for (i = 0; i < filt->threads; i++)
   {
      struct softfilter_thread_data *thr = (struct softfilter_thread_data*)&filt->workers[i];

      unsigned y_start       = (height * i) / filt->threads;
      unsigned y_end         = (height * (i + 1)) / filt->threads;
      thr->out_data          = (uint8_t*)output + y_start * SUPERTWOXSAI_SCALE * output_stride;
      thr->in_data           = (const uint8_t*)input + y_start * input_stride;
      thr->out_pitch         = output_stride;
      thr->in_pitch          = input_stride;
      thr->width             = width;
      thr->height            = y_end - y_start;

      /* Workers need to know if they can access pixels 
       * outside their given buffer. */
      thr->first             = y_start;
      thr->below             = height - y_end;

      if (filt->in_fmt == SOFTFILTER_FMT_RGB565)
         packets[i].work     = supertwoxsai_work_cb_rgb565;
      else if (filt->in_fmt == SOFTFILTER_FMT_XRGB8888)
         packets[i].work     = supertwoxsai_work_cb_xrgb8888;
      packets[i].thread_data = thr;
   }
}

static const struct softfilter_implementation supertwoxsai_generic = {
   supertwoxsai_generic_input_fmts,
   supertwoxsai_generic_output_fmts,

   supertwoxsai_generic_create,
   supertwoxsai_generic_destroy,

   supertwoxsai_generic_threads,
   supertwoxsai_generic_output,
   supertwoxsai_generic_packets,
   SOFTFILTER_API_VERSION,
   "Super2xSaI",
   "super2xsai",
};

const struct softfilter_implementation *softfilter_get_implementation(softfilter_simd_mask_t simd)
{
   return &supertwoxsai_generic;
}

#ifdef RARCH_INTERNAL
#undef softfilter_get_implementation
#undef softfilter_thread_data
#undef filter_data
#endif
