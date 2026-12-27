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
#include <retro_inline.h>
#include <gfx/scaler/scaler.h>

#include "../gfx/video_defines.h"

/* A viewport that is no longer the size a GPU recording was opened at:
 * read into a buffer of its own, and scaled into the recording's frame
 * from there, the whole of it, its aspect kept and black around it. */
typedef struct
{
   struct scaler_ctx scaler;
   uint8_t *source;
   size_t source_size;
   unsigned source_dims;            /* what the scaler is set up for */
   unsigned out_dims;
   bool bgrx;
} record_fit_t;

static INLINE void record_fit_free(record_fit_t *fit)
{
   scaler_ctx_gen_reset(&fit->scaler);
   free(fit->source);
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
      ctx->in_fmt      = bgrx ? SCALER_FMT_ARGB8888 : SCALER_FMT_BGR24;
      ctx->out_fmt     = ctx->in_fmt;
      ctx->scaler_type = SCALER_TYPE_BILINEAR;
      /* A failed rebuild must also invalidate the previous dimensions. */
      fit->source_dims = 0;
      if (!scaler_ctx_gen_filter(ctx))
         return NULL;
      fit->source_dims = vp_dims;
      fit->out_dims    = dims;
      fit->bgrx        = bgrx;
   }
   return fit->source;
}

/* What was read, into the recording's frame, in the row order it has */
static INLINE void record_fit_scale(record_fit_t *fit, uint8_t *out)
{
   struct scaler_ctx *ctx = &fit->scaler;
   unsigned bpp           = fit->bgrx ? 4 : 3;
   unsigned x = (VIDEO_SCALE_W(fit->out_dims) - ctx->out_width)  / 2;
   unsigned y = (VIDEO_SCALE_H(fit->out_dims) - ctx->out_height) / 2;
   memset(out, 0, VIDEO_SCALE_AREA(fit->out_dims) * bpp);
   scaler_ctx_scale_direct(ctx, out
         + ((size_t)y * VIDEO_SCALE_W(fit->out_dims) + x) * bpp, fit->source);
}

#endif
