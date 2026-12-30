/* What record_fit.h makes a row at a time, against the same picture
 * scaled as a whole onto a black frame: byte for byte, for any two sizes,
 * and with nothing written outside the frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/video_frame.h>

#include "../../../record/record_fit.h"

#define GUARD 64

static int fit_case(unsigned vw, unsigned vh, unsigned ow, unsigned oh,
      bool bgrx, unsigned *streamed)
{
   record_fit_t fit;
   struct scaler_ctx whole;
   unsigned x, y, frame;
   size_t i;
   unsigned bpp  = bgrx ? 4 : 3;
   size_t in     = (size_t)vw * vh * bpp;
   size_t size   = (size_t)ow * oh * bpp;
   uint8_t *got  = (uint8_t*)malloc(size + 2 * GUARD);
   uint8_t *want = (uint8_t*)malloc(size + 2 * GUARD);
   uint8_t *source;
   int failed    = 1;

   memset(&fit, 0, sizeof(fit));
   memset(&whole, 0, sizeof(whole));
   if (!got || !want)
      goto done;
   if (!(source = record_fit_source(&fit, VIDEO_SCALE_PACK(vw, vh),
               VIDEO_SCALE_PACK(ow, oh), bgrx)))
   {
      /* A picture a pixel wide or high has nothing to filter */
      failed = vw > 1 && vh > 1;
      goto done;
   }
   if (fit.scaler.streaming)
      (*streamed)++;
   whole.in_width    = vw;
   whole.in_height   = vh;
   whole.in_stride   = vw * bpp;
   whole.out_width   = fit.scaler.out_width;
   whole.out_height  = fit.scaler.out_height;
   whole.out_stride  = ow * bpp;
   whole.in_fmt      = bgrx ? SCALER_FMT_ARGB8888 : SCALER_FMT_BGR24;
   whole.out_fmt     = whole.in_fmt;
   whole.scaler_type = SCALER_TYPE_BILINEAR;
   if (!scaler_ctx_gen_filter(&whole))
      goto done;
   x = (ow - whole.out_width)  / 2;
   y = (oh - whole.out_height) / 2;
   /* Twice: a second frame starts over */
   for (frame = 0; frame < 2; frame++)
   {
      for (i = 0; i < in; i++)
         source[i] = (uint8_t)(((i + frame) * 2654435761u) >> 24);
      memset(got,  0x5a, size + 2 * GUARD);
      memset(want, 0x5a, size + 2 * GUARD);
      memset(want + GUARD, 0, size);
      record_fit_scale(&fit, got + GUARD);
      scaler_ctx_scale(&whole,
            want + GUARD + ((size_t)y * ow + x) * bpp, source);
      if (memcmp(got, want, size + 2 * GUARD))
         goto done;
   }
   failed = 0;
done:
   if (failed)
      printf("FAIL: %ux%u into %ux%u, %u bytes a pixel\n", vw, vh, ow, oh, bpp);
   scaler_ctx_gen_reset(&whole);
   record_fit_free(&fit);
   free(got);
   free(want);
   return failed;
}

int main(void)
{
   static const unsigned sizes[][4] = {
      { 640, 480, 320, 240 }, { 320, 240, 640, 480 }, { 320, 240, 320, 240 },
      { 300, 240, 320, 240 }, { 320, 200, 320, 240 }, { 640, 200, 320, 240 },
      { 200, 640, 320, 240 }, { 321, 241, 319, 239 }, {   2,   2,  97,  31 }
   };
   unsigned i, streamed = 0;
   int failed = 0;
   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]) * 2; i++)
      failed |= fit_case(sizes[i / 2][0], sizes[i / 2][1], sizes[i / 2][2],
            sizes[i / 2][3], i & 1, &streamed);
   srand(1);
   for (i = 0; i < 400; i++)
   {
      unsigned vw = 1 + rand() % 150, vh = 1 + rand() % 150;
      unsigned ow = 1 + rand() % 150, oh = 1 + rand() % 150;
      failed |= fit_case(vw, vh, ow, oh, i & 1, &streamed);
   }
   if (streamed < 300)
   {
      printf("FAIL: only %u went a row at a time\n", streamed);
      failed = 1;
   }
   if (!failed)
      puts("[pass] a resized viewport is scaled into the recording's frame");
   return failed;
}
