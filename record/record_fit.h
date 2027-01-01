/*  RetroArch - A frontend for libretro.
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


#ifndef __RECORD_FIT_H
#define __RECORD_FIT_H

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_environment.h>
#include <retro_inline.h>
#if defined(__SSE2__) && !defined(__GNUC__) && !defined(__clang__)
#include <emmintrin.h>
#endif
#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>

#include "../gfx/video_defines.h"

/* A viewport that is no longer the size a GPU recording was opened at:
 * read into a buffer of its own, and scaled into the recording's frame
 * from there, the whole of it, its aspect kept and black around it. */
#define RECORD_FIT_PAD 64

/* The row after the one being scaled, fetched meanwhile: the scaler
 * waits on a row of a large picture for longer than it works on it. */
#if defined(__GNUC__) || defined(__clang__)
#define RECORD_FIT_PREFETCH(p) __builtin_prefetch(p)
#elif defined(__SSE2__)
#define RECORD_FIT_PREFETCH(p) _mm_prefetch((const char*)(p), _MM_HINT_T0)
#else
#define RECORD_FIT_PREFETCH(p) ((void)(p))
#endif

typedef struct
{
   struct scaler_ctx scaler;
   uint8_t *source;
   uint32_t *rows;                  /* one in and one out, for BGR24 */
   size_t source_size;
   unsigned source_dims;            /* what the scaler is set up for */
   unsigned out_dims;
   bool bgrx;
} record_fit_t;

static INLINE void record_fit_free(record_fit_t *fit)
{
   scaler_ctx_gen_reset(&fit->scaler);
   free(fit->source);
   free(fit->rows);
   memset(fit, 0, sizeof(*fit));
}

/* Where to read the viewport of @vp_dims, for a frame of @dims, in B,G,R,X
 * with @bgrx, else BGR24. NULL when it cannot be done. */
static INLINE uint8_t *record_fit_source(record_fit_t *fit,
      unsigned vp_dims, unsigned dims, bool bgrx)
{
   struct scaler_ctx *ctx = &fit->scaler;
   unsigned bpp           = bgrx ? 4 : 3;
   unsigned vp_w          = VIDEO_SCALE_W(vp_dims);
   unsigned vp_h          = VIDEO_SCALE_H(vp_dims);
   unsigned out_w         = VIDEO_SCALE_W(dims);
   unsigned out_h         = VIDEO_SCALE_H(dims);
   size_t size;
   if (     !vp_w || !vp_h || vp_w > INT_MAX / 4 || vp_h > INT_MAX
         || (size_t)vp_w > (size_t)-1 / 4 / vp_h)
      return NULL;
   size = (size_t)vp_w * vp_h * bpp;
   if (size > fit->source_size)
   {
      uint8_t *source = (uint8_t*)realloc(fit->source, size);
      if (!source)
         return NULL;
      fit->source      = source;
      fit->source_size = size;
   }
   if (     fit->source_dims != vp_dims || fit->out_dims != dims
         || fit->bgrx != bgrx)
   {
      /* Rounded: a row short of the frame would be a black line in it */
      unsigned width, height;
      if ((uint64_t)vp_w * out_h > (uint64_t)vp_h * out_w)
      {
         width  = out_w;
         height = (unsigned)(((uint64_t)vp_h * width + vp_w / 2) / vp_w);
      }
      else
      {
         height = out_h;
         width  = (unsigned)(((uint64_t)vp_w * height + vp_h / 2) / vp_h);
      }
      scaler_ctx_gen_reset(ctx);
      ctx->in_width    = vp_w;
      ctx->in_height   = vp_h;
      ctx->in_stride   = vp_w * bpp;
      ctx->out_width   = width ? width : 1;
      ctx->out_height  = height ? height : 1;
      ctx->out_stride  = out_w * bpp;
      /* B,G,R,X bytes are a little-endian ARGB8888 word */
      ctx->scaler_type = SCALER_TYPE_BILINEAR;
      /* A failed rebuild must also invalidate the previous dimensions. */
      fit->source_dims = 0;
      free(fit->rows);
      fit->rows        = NULL;
      /* A row at a time, which needs no frame in between and leaves the
       * rows it works on in the cache. Not for a frame of the same size,
       * nor for one reduced beyond what it has room for. */
      ctx->in_fmt      = SCALER_FMT_ARGB8888;
      ctx->out_fmt     = SCALER_FMT_ARGB8888;
      if (scaler_ctx_gen_filter_stream(ctx))
      {
         if (!bgrx && !(fit->rows = (uint32_t*)malloc(
                     ((size_t)vp_w + ctx->out_width) * sizeof(uint32_t)
                     + RECORD_FIT_PAD)))
         {
            scaler_ctx_gen_reset(ctx);
            return NULL;
         }
      }
      else
      {
         ctx->in_fmt   = bgrx ? SCALER_FMT_ARGB8888 : SCALER_FMT_BGR24;
         ctx->out_fmt  = ctx->in_fmt;
         if (!scaler_ctx_gen_filter(ctx))
            return NULL;
      }
      fit->source_dims = vp_dims;
      fit->out_dims    = dims;
      fit->bgrx        = bgrx;
   }
   return fit->source;
}

typedef struct
{
   uint8_t *out;
   size_t stride;
} record_fit_rows_t;

static INLINE void record_fit_bgr24_row(void *user, const uint32_t *pixels,
      unsigned width, unsigned y)
{
   record_fit_rows_t *to = (record_fit_rows_t*)user;
   conv_argb8888_bgr24(to->out + y * to->stride, pixels, (int)width, 1,
         (int)width * 3, (int)width * 4);
}

/* What was read, into the recording's frame, in the row order it has */
static INLINE void record_fit_scale(record_fit_t *fit, uint8_t *out)
{
   struct scaler_ctx *ctx = &fit->scaler;
   unsigned bpp           = fit->bgrx ? 4 : 3;
   unsigned x = (VIDEO_SCALE_W(fit->out_dims) - ctx->out_width)  / 2;
   unsigned y = (VIDEO_SCALE_H(fit->out_dims) - ctx->out_height) / 2;
   size_t stride = (size_t)VIDEO_SCALE_W(fit->out_dims) * bpp;
   unsigned height = VIDEO_SCALE_H(fit->out_dims);
   uint8_t *to   = out + y * stride + (size_t)x * bpp;
   size_t past   = (size_t)(x + ctx->out_width) * bpp;
   unsigned i;

   /* Black where the picture does not come */
   memset(out, 0, y * stride);
   if (past - x * (size_t)bpp < stride)
      for (i = y; i < y + ctx->out_height; i++)
      {
         memset(out + i * stride, 0, (size_t)x * bpp);
         memset(out + i * stride + past, 0, stride - past);
      }
   i = y + ctx->out_height;
   memset(out + i * stride, 0, (height - i) * stride);

   if (ctx->streaming)
   {
      struct scaler_stream st;
      record_fit_rows_t rows;
      const uint8_t *in = fit->source;
      uint32_t *made    = fit->rows ? fit->rows + ctx->in_width : NULL;
      rows.out          = to;
      rows.stride       = stride;
      scaler_stream_init(&st);
      for (i = 0; i < (unsigned)ctx->in_height
            && !scaler_stream_done(&st, ctx); i++, in += ctx->in_stride)
      {
         int ahead;
         if (i + 1 < (unsigned)ctx->in_height)
            for (ahead = 0; ahead < ctx->in_stride; ahead += 64)
               RECORD_FIT_PREFETCH(in + ctx->in_stride + ahead);
         if (made)
         {
            conv_bgr24_argb8888(fit->rows, in, ctx->in_width, 1,
                  ctx->in_width * 4, ctx->in_stride);
            scaler_ctx_stream_push(ctx, &st, fit->rows, made, 0,
                  record_fit_bgr24_row, &rows);
         }
         else
            scaler_ctx_stream_push(ctx, &st, (const uint32_t*)in,
                  (uint32_t*)to, stride / sizeof(uint32_t), NULL, NULL);
      }
   }
   else
      scaler_ctx_scale(ctx, to, fit->source);
}

#endif
