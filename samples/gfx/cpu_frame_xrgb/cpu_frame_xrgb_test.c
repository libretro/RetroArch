/* The frames the network and sixel drivers send (gfx/common/
 * cpu_frame_xrgb.h): packed XRGB8888 of a frame in any of the formats
 * they are given, at its size or another, each pixel the one at
 * width * x / out_width and the like down - and the frame's own memory
 * where it is that already. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/common/cpu_frame_xrgb.h"

static unsigned failures;

static void fail(const char *what, unsigned w, unsigned h, unsigned ow,
      unsigned oh, int fmt)
{
   if (failures++ < 10)
      fprintf(stderr, "FAIL %s: %ux%u to %ux%u, format %d\n", what, w, h,
            ow, oh, fmt);
}

static uint32_t want(const uint8_t *frame, unsigned x, unsigned y,
      unsigned pitch, enum scaler_pix_fmt fmt)
{
   unsigned p, r, g, b;
   if (fmt == SCALER_FMT_ARGB8888)
      return ((const uint32_t*)(frame + (size_t)y * pitch))[x];
   p = ((const uint16_t*)(frame + (size_t)y * pitch))[x];
   if (fmt == SCALER_FMT_RGB565)
   {
      r = ((p >> 11) << 3) | (p >> 13);
      g = (((p >> 5) & 63) << 2) | ((p >> 9) & 3);
      b = ((p & 31) << 3) | ((p >> 2) & 7);
   }
   else
   {
      r = (p >> 12) * 17;
      g = ((p >> 8) & 15) * 17;
      b = ((p >> 4) & 15) * 17;
   }
   return 0xff000000u | r << 16 | g << 8 | b;
}

int main(void)
{
   static const enum scaler_pix_fmt fmts[3] = {
      SCALER_FMT_ARGB8888, SCALER_FMT_RGB565, SCALER_FMT_RGBA4444 };
   cpu_frame_xrgb_t to = {0};
   unsigned i, n, x, y, as_is = 0;

   srand(7);
   for (i = 0; i < 6000; i++)
   {
      enum scaler_pix_fmt fmt = fmts[i % 3];
      unsigned bpp   = fmt == SCALER_FMT_ARGB8888 ? 4 : 2;
      unsigned w     = 1 + rand() % 70;
      unsigned h     = 1 + rand() % 20;
      unsigned ow    = (i & 1) ? w : 1 + rand() % 150;
      unsigned oh    = (i & 1) ? h : 1 + rand() % 50;
      unsigned pitch = (w + ((i & 2) ? rand() % 9 : 0)) * bpp;
      /* No slack after the last row */
      size_t size    = (size_t)pitch * (h - 1) + w * bpp;
      uint8_t *frame = (uint8_t*)malloc(size);
      const uint32_t *out;
      bool own       = fmt == SCALER_FMT_ARGB8888 && w == ow && h == oh
         && pitch == w * bpp;

      for (n = 0; n < size; n++)
         frame[n] = (uint8_t)rand();
      out = cpu_frame_xrgb(&to, VIDEO_SCALE_PACK(ow, oh), frame,
            VIDEO_SCALE_PACK(w, h), pitch, fmt);
      if (!out)
         fail("nothing", w, h, ow, oh, fmt);
      else if ((out == (const uint32_t*)frame) != own)
         fail("copied or not", w, h, ow, oh, fmt);
      else
         for (y = 0; y < oh; y++)
            for (x = 0; x < ow; x++)
               if (out[y * ow + x] != want(frame, w * x / ow, h * y / oh,
                        pitch, fmt))
               {
                  fail("pixel", w, h, ow, oh, fmt);
                  y = oh - 1;
                  break;
               }
      as_is += own;
      free(frame);
   }
   if (     cpu_frame_xrgb(&to, VIDEO_SCALE_PACK(4, 4), NULL,
               VIDEO_SCALE_PACK(4, 4), 16, SCALER_FMT_ARGB8888)
         || cpu_frame_xrgb(&to, 0, &to, VIDEO_SCALE_PACK(4, 4), 16,
               SCALER_FMT_ARGB8888))
      fail("no frame or no size", 4, 4, 0, 0, 0);
   cpu_frame_xrgb_free(&to);
   if (failures || !as_is)
      return 1;
   puts("[pass] cpu_frame_xrgb");
   return 0;
}
