/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (scaler.h).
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
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_SCALER_H__
#define __LIBRETRO_SDK_SCALER_H__

#include <stdint.h>
#include <stddef.h>
#include <boolean.h>
#include <clamping.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum scaler_pix_fmt
{
   SCALER_FMT_ARGB8888 = 0,
   SCALER_FMT_ABGR8888,
   SCALER_FMT_0RGB1555,
   SCALER_FMT_RGB565,
   SCALER_FMT_BGR24,
   SCALER_FMT_YUYV,
   SCALER_FMT_RGBA4444,
   /* Packed 10-bit: A [31:30], R [29:20], G [19:10], B [9:0].
    * The layout the 10-bit upload paths and rpng agree on. */
   SCALER_FMT_XRGB2101010
};

/* Reducing by a large ratio in one step loses brightness.
 *
 * The filtered types accumulate with a mulhi that truncates on every
 * tap, and the sinc kernel widens with the ratio - 8 taps at 2:1, 128
 * at 16:1 - so the loss grows with it.  Measured at the centre of a
 * flat 8-bit field, output against input:
 *
 *    1.1:1     8 taps   -0.78%
 *    2:1      16 taps   -0.78%
 *    4:1      32 taps   -2.34%
 *    8:1      64 taps   -4.69%
 *   16:1     128 taps   -7.81%
 *
 * A uniform grey shrunk 16:1 comes back visibly darker.  Nothing
 * reports this - the scale succeeds and the image simply is not the
 * brightness it was - so it is worth knowing before it is diagnosed
 * as a decoder or upload bug.
 *
 * A caller reducing by more than about 2:1 should decimate first,
 * with an integer box average, and leave this a ratio under 2 (see
 * downscale_image() in tasks/task_image.c, or rgui_downscale_box()).
 * Averaging whole pixels is exact, so the staging costs nothing in
 * quality, and it is faster besides - the filter sees far fewer input
 * pixels.  What remains at 8 taps is a single LSB.
 *
 * SCALER_TYPE_POINT does not filter and is unaffected.
 *
 * Fixing this in the scaler would mean rounding rather than
 * truncating in the accumulate, in both the C and SSE2 paths, which
 * are deliberately bit-identical so the C version can test the SIMD
 * one.  SSE2 has no rounding mulhi (_mm_mulhrs_epi16 is SSSE3), so it
 * would cost roughly five instructions where there is now one, in the
 * inner loop of every video path.  Staging at the caller avoids the
 * error entirely and costs nothing per frame, which is why every
 * caller in tree does that instead. */
enum scaler_type
{
   SCALER_TYPE_UNKNOWN = 0,
   SCALER_TYPE_POINT,
   SCALER_TYPE_BILINEAR,
   SCALER_TYPE_SINC
};

struct scaler_filter
{
   int16_t *filter;
   int     *filter_pos;
   int      filter_len;
   int      filter_stride;
};

struct scaler_ctx
{
   void (*scaler_horiz)(const struct scaler_ctx*,
         const void*, int);
   void (*scaler_vert)(const struct scaler_ctx*,
         void*, int);
   void (*scaler_special)(const struct scaler_ctx*,
         void*, const void*, int, int, int, int, int, int);

   void (*in_pixconv)(void*, const void*, int, int, int, int);
   void (*out_pixconv)(void*, const void*, int, int, int, int);
   void (*direct_pixconv)(void*, const void*, int, int, int, int);
   /* Backing storage for the frame buffers (scaled, input, output) and
    * for the filter tables (horiz/vert filter and filter_pos). The
    * typed pointers below are 64-byte aligned views into these two
    * blocks and are never freed individually; scaler_ctx_gen_reset()
    * releases both. */
   void *frame_arena;                  /* ptr alignment */
   void *filter_arena;                 /* ptr alignment */
   struct scaler_filter horiz, vert;   /* ptr alignment */

   struct
   {
      uint32_t *frame;
      int stride;
   } input;

   struct
   {
      uint64_t *frame;
      int width;
      int height;
      int stride;
   } scaled;

   struct
   {
      uint32_t *frame;
      int stride;
   } output;

   int in_width;
   int in_height;
   int in_stride;

   int out_width;
   int out_height;
   int out_stride;

   enum scaler_pix_fmt in_fmt;
   enum scaler_pix_fmt out_fmt;
   enum scaler_type scaler_type;

   bool unscaled;
   bool streaming; /* Tap-sized workspace; use only scale_stream_rows. */
};

bool scaler_ctx_gen_filter(struct scaler_ctx *ctx);

void scaler_ctx_gen_reset(struct scaler_ctx *ctx);

/**
 * scaler_ctx_scale:
 * @ctx          : pointer to scaler context object.
 * @output       : pointer to output image.
 * @input        : pointer to input image.
 *
 * Scales an input image to an output image.
 **/
void scaler_ctx_scale(struct scaler_ctx *ctx,
      void *output, const void *input);

/* ARGB8888 bilinear/sinc output, one borrowed row per callback in y order.
 * Scratch holds out_width pixels, aliases no input/workspace, and is reused
 * after each callback returns. Unscaled input rows are borrowed directly
 * and need no scratch buffer. Keep input/context unchanged during callbacks.
 * Unsupported contexts or inadequate scratch return false without callbacks. */
typedef void (*scaler_row_callback_t)(void *user, const uint32_t *pixels,
      unsigned width, unsigned y);
bool scaler_ctx_scale_rows(struct scaler_ctx *ctx, uint32_t *scratch,
      size_t scratch_bytes, const void *input,
      scaler_row_callback_t callback, void *user);

/* Filter caller-produced ARGB rows without an intermediate source image.
 * source is called once per input row, in order; each aligned row contains
 * in_width pixels and stays valid until the next source call. The filter
 * consumes it before requesting the next row.
 * All input loans finish before output callbacks start; scratch may therefore
 * also back source rows. NULL/misaligned source rows return false without any
 * output callbacks (the internal workspace may have been partially written).
 * Other restrictions match scale_rows; unscaled contexts are unsupported.
 * Keep the context unchanged throughout both callbacks. */
typedef const uint32_t *(*scaler_row_source_t)(void *user, unsigned y);
bool scaler_ctx_scale_rows_from(struct scaler_ctx *ctx, uint32_t *scratch,
      size_t scratch_bytes, scaler_row_source_t source, void *source_user,
      scaler_row_callback_t callback, void *user);

/* ARGB bilinear/sinc streaming mode: allocate only the live vertical taps,
 * never a whole horizontal frame. Unsupported tap counts/formats return false
 * with an inert context; callers can retry ordinary filter generation.
 * Streaming contexts must only be used with scale_stream_rows below. */
bool scaler_ctx_gen_filter_stream(struct scaler_ctx *ctx);
/* Inputs are requested in ascending order and consumed immediately; output
 * callbacks interleave once their taps are ready. One scratch buffer may serve
 * input and output. Callbacks must not change the context. A failed input loan
 * returns false; output rows already delivered remain valid. No allocations
 * or pixel copies occur while scaling; the cache is overwritten in place. */
bool scaler_ctx_scale_stream_rows(struct scaler_ctx *ctx, uint32_t *scratch,
      size_t scratch_bytes, scaler_row_source_t source, void *source_user,
      scaler_row_callback_t callback, void *user);

/* scale_stream_rows the other way round: the caller pushes input rows,
 * 0 to in_height - 1 in order (or the reverse, see below), as it makes
 * them, and each output row
 * goes out the moment its taps are all in - written at out + y *
 * out_stride pixels (0: every row to @out, as a scratch row), then told
 * to @callback if one is given.  Pushes past the last output row's taps
 * do nothing.  @pixels is aligned, in_width pixels, and needed only
 * during the call.  False for a context not made by
 * gen_filter_stream or bad arguments, with nothing pushed. */
struct scaler_stream
{
   int next;    /* the input row to be pushed next */
   int y;       /* the output row to be made next */
   int reverse; /* bottom up */
};
void scaler_stream_init(struct scaler_stream *st);
/* Rows pushed bottom up instead, in_height - 1 down to 0: each output
 * row goes out once the rows it reads are in, from the last up, the
 * same pixels as top down */
void scaler_stream_init_reverse(struct scaler_stream *st,
      const struct scaler_ctx *ctx);
/* Every output row made */
bool scaler_stream_done(const struct scaler_stream *st,
      const struct scaler_ctx *ctx);
bool scaler_ctx_stream_push(struct scaler_ctx *ctx, struct scaler_stream *st,
      const uint32_t *pixels, uint32_t *out, size_t out_stride,
      scaler_row_callback_t callback, void *user);

RETRO_END_DECLS

#endif
