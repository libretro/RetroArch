/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_texture_scale.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
 * OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * What it implements: integer-factor point upscaling, capped
 * downscaling and a streaming box-filter row sink for 8/10-bit textures.
 *
 * What it does not implement: image decoding or arbitrary filter selection.
 */

#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <formats/image.h>
#include <gfx/scaler/scaler.h>

#define UPSCALE_MAX_PIXELS (256u * 1024u * 1024u)

static bool upscale_image(
      unsigned scale_factor,
      struct texture_image *image_src,
      struct texture_image *image_dst)
{
   struct scaler_ctx ctx;
   size_t total_pixels;

   /* Sanity check */
   if ((scale_factor < 2) || !image_src || !image_dst)
      return false;

   if (!image_src->pixels || (image_src->width < 1) || (image_src->height < 1))
      return false;

   if (image_src->width > UINT_MAX / scale_factor
         || image_src->height > UINT_MAX / scale_factor)
      return false;

   /* Get output dimensions */
   image_dst->width  = image_src->width  * scale_factor;
   image_dst->height = image_src->height * scale_factor;

   if (image_dst->width > UPSCALE_MAX_PIXELS / image_dst->height)
      return false;
   total_pixels = (size_t)image_dst->width * (size_t)image_dst->height;

   if (!(image_dst->pixels = (uint32_t*)malloc(total_pixels * sizeof(uint32_t))))
      return false;

   /* These factors are exact in the point scaler's 16.16 mapping. */
   if ((scale_factor & (scale_factor - 1)) == 0)
   {
      unsigned x, y, i;
      size_t row_bytes = (size_t)image_dst->width * sizeof(uint32_t);
      for (y = 0; y < image_src->height; y++)
      {
         const uint32_t *src = image_src->pixels + (size_t)y * image_src->width;
         uint32_t *row = image_dst->pixels
            + (size_t)y * scale_factor * image_dst->width;
         uint32_t *dst = row;
         for (x = 0; x < image_src->width; x++)
            for (i = 0; i < scale_factor; i++)
               *dst++ = src[x];
         for (i = 1; i < scale_factor; i++)
            memmove(row + (size_t)i * image_dst->width, row, row_bytes);
      }
      return true;
   }

   /* Duplicate rather than interpolate.
    *
    * This looks like the wrong choice in isolation - at 4x, point
    * sampling leaves 75% of pixels identical to their left neighbour
    * and steps edges 4 levels at once, where interpolation would step
    * 1 - and it was changed to bilinear on that reasoning.  But this
    * texture is not what anyone sees.  The menu hands it to the GPU,
    * which samples it bilinearly into a thumbnail box that is a
    * different size again, so whatever softening happens here happens
    * a second time on top.  Interpolating twice is measurably worse
    * than the GPU interpolating once, which makes upscaling actively
    * harmful: an Amiga save state screenshot drawn into a 960px box
    * came out 3.7% softer with the upscaler on than with it off, and
    * boxart the same way to a lesser degree.  The setting existed to
    * sharpen thumbnails and was blurring them.
    *
    * Duplication survives the GPU's pass instead of compounding with
    * it.  The hard steps land on texel boundaries the bilinear sample
    * then softens by exactly one output pixel, which is the crisp
    * look the setting is for - the same screenshot comes out 12.5%
    * sharper than with no upscaling at all, against -3.7% for
    * bilinear.  It is also the only faithful option for 10-bit, where
    * point sampling copies the packed words untouched.
    *
    * This is why the factor has to stay a whole number: at a
    * fractional ratio the runs come out uneven, some source pixels
    * doubled and some tripled, which is worse than either. */
   memset(&ctx, 0, sizeof(ctx));
   ctx.in_width    = image_src->width;
   ctx.in_height   = image_src->height;
   ctx.in_stride   = image_src->width  * sizeof(uint32_t);
   ctx.out_width   = image_dst->width;
   ctx.out_height  = image_dst->height;
   ctx.out_stride  = image_dst->width  * sizeof(uint32_t);
   ctx.in_fmt      = image_src->pix10
         ? SCALER_FMT_XRGB2101010 : SCALER_FMT_ARGB8888;
   ctx.out_fmt     = ctx.in_fmt;
   ctx.scaler_type = SCALER_TYPE_POINT;

   if (!scaler_ctx_gen_filter(&ctx))
   {
      free(image_dst->pixels);
      image_dst->pixels = NULL;
      return false;
   }

   scaler_ctx_scale(&ctx, image_dst->pixels, image_src->pixels);
   scaler_ctx_gen_reset(&ctx);

   return true;
}

static uint32_t box_average_wide(const uint32_t *src,
      unsigned stride, unsigned f, bool pix10)
{
   unsigned x, y;
   uint64_t a = 0, r = 0, g = 0, b = 0;
   uint64_t n = (uint64_t)f * f;
   for (y = 0; y < f; y++)
   {
      const uint32_t *row = src + (size_t)y * stride;
      if (pix10)
      {
         for (x = 0; x < f; x++)
         {
            uint32_t p = row[x];
            r += (p >> 20) & 0x3ff;
            g += (p >> 10) & 0x3ff;
            b += p & 0x3ff;
         }
      }
      else
      {
         for (x = 0; x < f; x++)
         {
            uint32_t p = row[x];
            a += (p >> 24) & 0xff;
            r += (p >> 16) & 0xff;
            g += (p >> 8) & 0xff;
            b += p & 0xff;
         }
      }
   }
   if (pix10)
      return 0xc0000000u | ((uint32_t)(r / n) << 20)
         | ((uint32_t)(g / n) << 10) | (uint32_t)(b / n);
   return ((uint32_t)(a / n) << 24) | ((uint32_t)(r / n) << 16)
      | ((uint32_t)(g / n) << 8) | (uint32_t)(b / n);
}

/* Box-average by f (2 or more) in place: each block is read whole
 * before its average is stored, and the store, at y*dw + x, lies below
 * every source pixel a later block reads - the next block in the row
 * starts at y*f*sw + (x+1)*f, and y*dw <= y*f*sw, x < (x+1)*f - so the
 * image is reduced in its own buffer, with no second one and no copy. */
static bool downscale_box(uint32_t *d,
      unsigned sw, unsigned sh, unsigned f, bool pix10,
      unsigned *out_w, unsigned *out_h)
{
   unsigned x, y, i, j, shift;
   unsigned n  = f * f;
   unsigned dw = sw / f;
   unsigned dh = sh / f;
   const uint32_t *src = d;

   if ((dw < 1) || (dh < 1) || f < 2 || (f & (f - 1)))
      return false;

   /* Keep 32-bit sums for safe power-of-two box sizes. */
   if (f > (pix10 ? 2048u : 4096u))
   {
      for (y = 0; y < dh; y++)
         for (x = 0; x < dw; x++)
            d[(size_t)y * dw + x] = box_average_wide(
                  src + (size_t)y * f * sw + x * f, sw, f, pix10);
      *out_w = dw;
      *out_h = dh;
      return true;
   }

   /* f is a power of two (downscale_image doubles it), so the block
    * holds 2^sh pixels and the averages are shifts.  A row's outputs
    * are made a run at a time in a small local array and then copied
    * out: built straight into d, which the compiler must assume can
    * alias the source it is still reading, the loop could not be
    * vectorised or have its loads hoisted, as it could when the output
    * was a buffer of its own. */
   for (shift = 0; (1u << shift) < n; shift++) ;
   for (y = 0; y < dh; y++)
   {
      uint32_t *drow = d + (size_t)y * dw;
      unsigned  x0;
      for (x0 = 0; x0 < dw; x0 += 64)
      {
         uint32_t tmp[64];
         unsigned xn = dw - x0 < 64 ? dw - x0 : 64;
         for (x = 0; x < xn; x++)
         {
            unsigned a = 0, r = 0, g = 0, b = 0;

            for (j = 0; j < f; j++)
            {
               const uint32_t *row = src + (size_t)(y * f + j) * sw
                  + (size_t)(x0 + x) * f;

               if (pix10)
               {
                  for (i = 0; i < f; i++)
                  {
                     uint32_t p  = row[i];
                     r          += (p >> 20) & 0x3ff;
                     g          += (p >> 10) & 0x3ff;
                     b          +=  p        & 0x3ff;
                  }
               }
               else
               {
                  for (i = 0; i < f; i++)
                  {
                     uint32_t p  = row[i];
                     a          += (p >> 24) & 0xff;
                     r          += (p >> 16) & 0xff;
                     g          += (p >>  8) & 0xff;
                     b          +=  p        & 0xff;
                  }
               }
            }

            if (pix10)
               tmp[x] = 0xc0000000u | ((r >> shift) << 20)
                     | ((g >> shift) << 10) | (b >> shift);
            else
               tmp[x] = ((a >> shift) << 24) | ((r >> shift) << 16)
                     | ((g >> shift) <<  8) |  (b >> shift);
         }
         /* Below every source pixel still to be read: see above. */
         memcpy(drow + x0, tmp, xn * sizeof(uint32_t));
      }
   }

   *out_w = dw;
   *out_h = dh;
   return true;
}

/* Cap a decoded image to 'cap' pixels on its longest side, preserving
 * aspect ratio.
 *
 * The sidebar thumbnail and the fullscreen view share one texture -
 * going fullscreen only raises a flag and fades alpha, it never
 * re-requests the image - so the cap has to be the size the larger of
 * the two views can use, which is the display, not the sidebar box.
 * At display size the fullscreen view is unchanged, since it can
 * never be drawn larger than the panel, and the sidebar downsamples
 * from it on the GPU for free.  Sizing to the sidebar instead would
 * make the fullscreen view soft.
 *
 * Returns true if the image was replaced. */
/* What downscale_image does to a w x h image under 'cap': the target
 * dw x dh, and the power-of-two box f (1 for none) taking it to bw x bh
 * before the sinc stage.  False when the image is left as it is. */
static bool downscale_plan(unsigned w, unsigned h, unsigned cap,
      unsigned *dw, unsigned *dh, unsigned *f,
      unsigned *bw, unsigned *bh)
{
   double ratio;
   unsigned k;

   if (!cap || (w < 1) || (h < 1))
      return false;
   if ((w <= cap) && (h <= cap))
      return false;

   ratio = (w > h) ? (double)cap / (double)w : (double)cap / (double)h;
   *dw   = (unsigned)(w * ratio);
   *dh   = (unsigned)(h * ratio);

   if ((*dw < 1) || (*dh < 1))
      return false;

   /* Stage 1: decimate as far as can be done without undershooting
    * the target, leaving the sinc stage a ratio below 2 - and so its
    * minimum 8-tap kernel.  Stopping earlier (at a ratio of 2 or
    * more) widens the kernel to 16 taps or beyond, each doubling the
    * filter's work on every pixel it sees. */
   for (k = 1; (w / (k * 2)) >= *dw; k *= 2) ;

   if (k > 1 && (w / k) && (h / k))
   {
      *f  = k;
      *bw = w / k;
      *bh = h / k;
   }
   else
   {
      *f  = 1;
      *bw = w;
      *bh = h;
   }
   return true;
}

/* The sinc stage's buffer and filter, sw x sh to dw x dh, made before
 * anything that cannot be undone. */
static uint32_t *downscale_sinc_begin(struct scaler_ctx *ctx,
      unsigned sw, unsigned sh, unsigned dw, unsigned dh, bool pix10)
{
   uint32_t *out = (uint32_t*)malloc((size_t)dw * dh * sizeof(uint32_t));
   if (!out)
      return NULL;

   memset(ctx, 0, sizeof(*ctx));
   ctx->in_width    = sw;
   ctx->in_height   = sh;
   ctx->in_stride   = sw * sizeof(uint32_t);
   ctx->out_width   = dw;
   ctx->out_height  = dh;
   ctx->out_stride  = dw * sizeof(uint32_t);
   ctx->in_fmt      = pix10 ? SCALER_FMT_XRGB2101010 : SCALER_FMT_ARGB8888;
   ctx->out_fmt     = ctx->in_fmt;
   ctx->scaler_type = SCALER_TYPE_SINC;

   if (!scaler_ctx_gen_filter(ctx))
   {
      free(out);
      return NULL;
   }
   return out;
}

static void downscale_sinc_run(struct scaler_ctx *ctx, uint32_t *out,
      const uint32_t *in)
{
   scaler_ctx_scale(ctx, out, in);
   scaler_ctx_gen_reset(ctx);
}

/* Cap a decoded image to 'cap' pixels on its longest side, preserving
 * aspect ratio.
 *
 * The sidebar thumbnail and the fullscreen view share one texture -
 * going fullscreen only raises a flag and fades alpha, it never
 * re-requests the image - so the cap has to be the size the larger of
 * the two views can use, which is the display, not the sidebar box.
 * At display size the fullscreen view is unchanged, since it can
 * never be drawn larger than the panel, and the sidebar downsamples
 * from it on the GPU for free.  Sizing to the sidebar instead would
 * make the fullscreen view soft.
 *
 * Returns true if the image was replaced. */
static bool downscale_image(unsigned cap, struct texture_image *img)
{
   struct scaler_ctx ctx;
   unsigned sw, sh, dw, dh, f;
   uint32_t *out = NULL;

   if (!img || !img->pixels)
      return false;
   if (!downscale_plan(img->width, img->height, cap, &dw, &dh, &f,
            &sw, &sh))
      return false;

   if (f > 1 && sw == dw && sh == dh)
   {
      downscale_box(img->pixels, img->width, img->height, f, img->pix10,
            &sw, &sh);
#if !defined(GEKKO)
      /* Hand back the tail the reduction left unused.  Not on GEKKO,
       * whose decoders memalign their output: realloc there need not
       * keep the alignment. */
      {
         uint32_t *shrunk = (uint32_t*)realloc(img->pixels,
               (size_t)dw * dh * sizeof(uint32_t));
         if (shrunk)
            img->pixels = shrunk;
      }
#endif
      img->width  = dw;
      img->height = dh;
      return true;
   }

   /* Stage 2: sinc to the exact target.  The box stage runs in place,
    * so nothing that can fail may follow it: the sinc stage's buffer
    * and filter are made first, sized for what the box will leave,
    * and if either fails the image is left as it was. */
   if (!(out = downscale_sinc_begin(&ctx, sw, sh, dw, dh, img->pix10)))
      return false;

   if (f > 1)
      downscale_box(img->pixels, img->width, img->height, f, img->pix10,
            &sw, &sh);

   downscale_sinc_run(&ctx, out, img->pixels);

   free(img->pixels);

   img->pixels = out;
   img->width  = dw;
   img->height = dh;

   return true;
}

/* ---- The box stage fed a row at a time ----------------------------- */

/* How the rows become the image: the box alone reaching the target;
 * the sinc stage fed as rows come (top-down or bottom-up), or the
 * whole box gathered for it first (rows in no such order, or a filter
 * the streaming scaler does not take) */
enum
{
   BOX_ROWS_EXACT = 0,
   BOX_ROWS_UNDECIDED,     /* streaming, the way the first row says */
   BOX_ROWS_STREAM,
   BOX_ROWS_BUFFERED
};

struct image_box_rows
{
   struct scaler_ctx    sc;      /* the streaming sinc stage */
   struct scaler_stream st;
   uint32_t *box;     /* bw x bh, the box stage's output (exact, buffered) */
   uint32_t *out;     /* dw x dh, the image the stream makes */
   uint32_t *work;    /* source words, or sums compacted to a stream row */
   unsigned  w, h;    /* the source */
   unsigned  f, shift;
   unsigned  bw, bh;  /* after the box */
   unsigned  dw, dh;  /* the target */
   unsigned  rows;    /* rows gathered into the current block */
   unsigned  blocks;  /* block rows made */
   int       mode;
   bool      failed;
};

image_box_rows_t *image_box_rows_new(unsigned w, unsigned h, unsigned cap)
{
   image_box_rows_t *b;
   unsigned dw, dh, f, bw, bh;

   /* Only an image the downscale would reduce, with a box the 32-bit
    * sums of downscale_box cover */
   if (     !downscale_plan(w, h, cap, &dw, &dh, &f, &bw, &bh)
         || f > 4096u)
      return NULL;
   if (!(b = (image_box_rows_t*)calloc(1, sizeof(*b))))
      return NULL;
   for (b->shift = 0; (1u << b->shift) < f * f; b->shift++) ;
   b->w  = w;
   b->h  = h;
   b->f  = f;
   b->bw = bw;
   b->bh = bh;
   b->dw = dw;
   b->dh = dh;
   if (f > 1)
   {
      size_t bytes = f <= 16 ? sizeof(uint64_t) : 4 * sizeof(uint32_t);
      if (!(b->work = (uint32_t*)malloc((size_t)bw * bytes)))
         goto fail;
   }

   if (f > 1 && bw == dw && bh == dh)
   {
      b->mode = BOX_ROWS_EXACT;
      if (!(b->box = (uint32_t*)malloc((size_t)bw * bh * sizeof(uint32_t))))
         goto fail;
      return b;
   }

   b->sc.in_width    = bw;
   b->sc.in_height   = bh;
   b->sc.in_stride   = bw * sizeof(uint32_t);
   b->sc.out_width   = dw;
   b->sc.out_height  = dh;
   b->sc.out_stride  = dw * sizeof(uint32_t);
   b->sc.in_fmt      = SCALER_FMT_ARGB8888;
   b->sc.out_fmt     = SCALER_FMT_ARGB8888;
   b->sc.scaler_type = SCALER_TYPE_SINC;
   if (scaler_ctx_gen_filter_stream(&b->sc))
   {
      b->mode = BOX_ROWS_UNDECIDED;
      scaler_stream_init(&b->st);
      if (     !(b->out = (uint32_t*)malloc((size_t)dw * dh
                  * sizeof(uint32_t)))
            || (f == 1 && !(b->work = (uint32_t*)malloc(
                     (size_t)bw * sizeof(uint32_t)))))
         goto fail;
      return b;
   }
   /* No box and no stream: nothing to gain over the whole decode */
   if (f == 1)
      goto fail;
   b->mode = BOX_ROWS_BUFFERED;
   if (!(b->box = (uint32_t*)malloc((size_t)bw * bh * sizeof(uint32_t))))
      goto fail;
   return b;

fail:
   image_box_rows_free(b);
   return NULL;
}

/* A row of 4-byte pixels in memory order as pixel words: lane k is
 * bits 8k, as the decoders' surfaces hold them.  On a little-endian
 * host an aligned row already is that, and is used where it lies. */
static const uint32_t *box_rows_words(image_box_rows_t *b,
      const uint8_t *px, unsigned n)
{
   unsigned x;
#ifndef MSB_FIRST
   if (!((uintptr_t)px & 3))
      return (const uint32_t*)px;
#endif
   for (x = 0; x < n; x++, px += 4)
      b->work[x] = (uint32_t)px[0]         | ((uint32_t)px[1] <<  8)
                | ((uint32_t)px[2] << 16) | ((uint32_t)px[3] << 24);
   return b->work;
}

/* A box row made: into the stream, or kept */
static void box_rows_emit(image_box_rows_t *b, const uint32_t *row)
{
   if (     b->mode == BOX_ROWS_STREAM
         && !scaler_ctx_stream_push(&b->sc, &b->st, row, b->out, b->dw,
            NULL, NULL))
      b->failed = true;
   b->blocks++;
}

/* Row y of the source, as 4-byte pixels in memory order.  Rows come
 * once each, in top-down or bottom-up order, so a block's f rows come
 * together; the rows and columns past the last whole block are the
 * ones downscale_box leaves out.  Lane k of a pixel is bits 8k of the
 * pixel word, exactly as the decoders' surfaces hold it, and the sums
 * are the same integers downscale_box adds; the sinc stage, streamed or
 * not, is the scaler's own; so the result is the same, bit for bit. */
void image_box_rows_put(image_box_rows_t *b, unsigned y, const uint8_t *px)
{
   unsigned  x, i;
   unsigned  f     = b->f;
   unsigned  bw    = b->bw;
   unsigned  shift = b->shift;

   if (b->failed || y >= b->bh * f)
      return;

   /* The order shows at the first row: the top row streams top-down,
    * the bottom one (of the rows the box takes) bottom-up; anything
    * else gathers the box (or, with no box, the image) for the
    * full-frame sinc stage */
   if (b->mode == BOX_ROWS_UNDECIDED)
   {
      if (y == 0)
         b->mode = BOX_ROWS_STREAM;
      else if (y == b->bh * f - 1)
      {
         scaler_stream_init_reverse(&b->st, &b->sc);
         b->mode = BOX_ROWS_STREAM;
      }
      else
      {
         scaler_ctx_gen_reset(&b->sc);
         free(b->out);
         b->out  = NULL;
         b->mode = BOX_ROWS_BUFFERED;
         if (!(b->box = (uint32_t*)malloc((size_t)bw * b->bh
                     * sizeof(uint32_t))))
         {
            b->failed = true;
            return;
         }
      }
   }

   if (f == 1)
   {
      if (b->mode == BOX_ROWS_STREAM)
         box_rows_emit(b, box_rows_words(b, px, bw));
      else
      {
         uint32_t *drow = b->box + (size_t)y * bw;
#ifndef MSB_FIRST
         memcpy(drow, px, (size_t)bw * sizeof(uint32_t));
#else
         memcpy(drow, box_rows_words(b, px, bw),
               (size_t)bw * sizeof(uint32_t));
#endif
         box_rows_emit(b, drow);
      }
      return;
   }

   if (f <= 16)
   {
      /* A whole block's sums fit 16 bits a lane (16 * 16 * 255 <
       * 65536), so the four lanes ride in one word: bytes 0 and 2 of
       * the pixel in the low half, 1 and 3 in the high, two adds a
       * pixel. */
      uint64_t *sum = (uint64_t*)b->work;
      if (!b->rows)
         memset(sum, 0, (size_t)bw * sizeof(uint64_t));
      for (x = 0; x < bw; x++)
      {
         uint64_t       v = sum[x];
         const uint8_t *p = px + (size_t)x * f * 4;
         for (i = 0; i < f; i++, p += 4)
         {
            uint32_t q = (uint32_t)p[0]         | ((uint32_t)p[1] <<  8)
                       | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            v += (uint64_t)(q & 0x00FF00FFu)
               | ((uint64_t)((q >> 8) & 0x00FF00FFu) << 32);
         }
         sum[x] = v;
      }
      if (++b->rows == f)
      {
         uint32_t *drow = b->mode == BOX_ROWS_STREAM ? b->work
                        : b->box + (size_t)(y / f) * bw;
         for (x = 0; x < bw; x++)
         {
            /* Each four-byte result overwrites only sums already read.
             * Load via memcpy since the output words alias packed sums. */
            uint64_t v;
            memcpy(&v, sum + x, sizeof(v));
            drow[x] =  (uint32_t)(( v        & 0xFFFFu) >> shift)
                  |   ((uint32_t)(((v >> 32) & 0xFFFFu) >> shift) <<  8)
                  |   ((uint32_t)(((v >> 16) & 0xFFFFu) >> shift) << 16)
                  |   ((uint32_t)( (v >> 48)            >> shift) << 24);
         }
         b->rows = 0;
         box_rows_emit(b, drow);
      }
      return;
   }

   {
      uint32_t *sum = b->work;
      if (!b->rows)
         memset(sum, 0, (size_t)bw * 4 * sizeof(uint32_t));
      for (x = 0; x < bw; x++)
      {
         uint32_t s0 = sum[x * 4 + 0], s1 = sum[x * 4 + 1];
         uint32_t s2 = sum[x * 4 + 2], s3 = sum[x * 4 + 3];
         const uint8_t *p = px + (size_t)x * f * 4;
         for (i = 0; i < f; i++, p += 4)
         {
            s0 += p[0];
            s1 += p[1];
            s2 += p[2];
            s3 += p[3];
         }
         sum[x * 4 + 0] = s0;
         sum[x * 4 + 1] = s1;
         sum[x * 4 + 2] = s2;
         sum[x * 4 + 3] = s3;
      }
      if (++b->rows == f)
      {
         uint32_t *drow = b->mode == BOX_ROWS_STREAM ? b->work
                        : b->box + (size_t)(y / f) * bw;
         for (x = 0; x < bw; x++)
            drow[x] =  (sum[x * 4 + 0] >> shift)
                  |   ((sum[x * 4 + 1] >> shift) <<  8)
                  |   ((sum[x * 4 + 2] >> shift) << 16)
                  |   ((sum[x * 4 + 3] >> shift) << 24);
         b->rows = 0;
         box_rows_emit(b, drow);
      }
   }
}

bool image_box_rows_finish(image_box_rows_t *b, uint32_t **pixels,
      unsigned *width, unsigned *height)
{
   struct scaler_ctx ctx;
   uint32_t *out;

   if (!b || b->failed || b->blocks != b->bh || b->rows)
      return false;
   switch (b->mode)
   {
      case BOX_ROWS_EXACT:
         *pixels = b->box;
         b->box  = NULL;
         break;
      case BOX_ROWS_STREAM:
         if (!scaler_stream_done(&b->st, &b->sc))
            return false;
         *pixels = b->out;
         b->out  = NULL;
         break;
      case BOX_ROWS_BUFFERED:
         if (!(out = downscale_sinc_begin(&ctx, b->bw, b->bh, b->dw, b->dh,
                     false)))
            return false;
         downscale_sinc_run(&ctx, out, b->box);
         *pixels = out;
         break;
      default:
         return false;
   }
   *width  = b->dw;
   *height = b->dh;
   return true;
}

void image_box_rows_free(image_box_rows_t *b)
{
   if (!b)
      return;
   scaler_ctx_gen_reset(&b->sc);
   free(b->box);
   free(b->out);
   free(b->work);
   free(b);
}

bool image_texture_scale(struct texture_image *img,
      unsigned upscale_threshold, unsigned downscale_cap)
{
   bool changed = false;
   if (!img || !img->pixels || !img->width || !img->height)
      return false;
   /* The resamplers know 8-bit and packed 10-bit texels; a still of
    * half floats is taken at its own size. */
   if (img->fp16)
      return false;
   if (     upscale_threshold > 0
         && (img->width < upscale_threshold || img->height < upscale_threshold))
   {
      unsigned min_size = (img->width < img->height) ? img->width : img->height;
      unsigned max_size = (img->width > img->height) ? img->width : img->height;
      unsigned scale_factor_int = (upscale_threshold + min_size - 1) / min_size;

      /* The factor comes from the shorter side, so the longer one
       * lands at the threshold times the aspect ratio - which on
       * anything wider than 1:1 can overshoot the cap the image is
       * about to be reduced to anyway, filtering pixels into existence
       * only to filter them away again. So the largest whole factor
       * that stays under the cap; whole, not fractional, so the
       * duplication runs stay even (see upscale_image). */
      if (downscale_cap > 0)
      {
         unsigned cap_factor = downscale_cap / max_size;
         if (scale_factor_int > cap_factor)
            scale_factor_int = cap_factor;
      }
      /* Nothing to gain below 2x: the source is already as large as
       * the cap allows */
      if (scale_factor_int > 1)
      {
         struct texture_image img_resampled;
         img_resampled.pixels = NULL;
         img_resampled.width  = 0;
         img_resampled.height = 0;
         if (upscale_image(scale_factor_int, img, &img_resampled))
         {
            free(img->pixels);
            img->pixels = img_resampled.pixels;
            img->width  = img_resampled.width;
            img->height = img_resampled.height;
            changed     = true;
         }
      }
   }
   /* Cap oversized images before they reach the GPU: an 11000x11000
    * PNG is 462 MB of RGBA for a few hundred pixels of screen. 10-bit
    * too - a 16-bit PNG, which rpng packs as XRGB2101010, is exactly
    * the kind of file that gets this large. */
   if (downscale_cap > 0 && downscale_image(downscale_cap, img))
      changed = true;
   return changed;
}

static void *image_box_rows_begin_sink(unsigned w, unsigned h, unsigned cap)
{
   return image_box_rows_new(w, h, cap);
}

static void image_box_rows_put_sink(void *b, unsigned y, const uint8_t *px)
{
   image_box_rows_put((image_box_rows_t*)b, y, px);
}

static bool image_box_rows_finish_sink(void *b, uint32_t **pixels,
      unsigned *width, unsigned *height)
{
   return image_box_rows_finish((image_box_rows_t*)b, pixels, width,
         height);
}

static void image_box_rows_free_sink(void *b)
{
   image_box_rows_free((image_box_rows_t*)b);
}

const struct image_row_sink image_texture_downscale_sink = {
   image_box_rows_begin_sink,
   image_box_rows_put_sink,
   image_box_rows_finish_sink,
   image_box_rows_free_sink
};
