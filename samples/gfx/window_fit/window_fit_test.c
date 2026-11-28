/* gfx/video_driver.c's video_driver_window_fit_dims(), the size Fit
 * Window to Display asks for:
 *
 *  - the margin is taken from each edge, not once per axis;
 *  - a fixed aspect ratio gives the largest window of that shape
 *    inside what the margin leaves, any shape fills it;
 *  - a margin too large for the display gives way and leaves a
 *    quarter of each axis, so a larger margin never makes a larger
 *    window.
 *
 * The code is taken out of video_driver.c by extract_window_fit.awk. */

#include <stdio.h>

#include <retro_miscellaneous.h>
#include "gfx/video_defines.h"

#include "window_fit_driver.h"

static int fails;

static void check(const char *what, unsigned dims,
      unsigned want_w, unsigned want_h)
{
   int ok = VIDEO_SCALE_W(dims) == want_w && VIDEO_SCALE_H(dims) == want_h;
   if (!ok)
      fails++;
   printf("%s %s: %ux%u (want %ux%u)\n", ok ? "[pass]" : "[FAIL]", what,
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), want_w, want_h);
}

int main(void)
{
   unsigned m;
   unsigned prev_h = 0xffffu;
   int grew        = 0;

   check("any shape, margin on each edge",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1920, 1080),
            64, 0.0f), 1792, 952);
   check("no margin fills the display",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1920, 1080),
            0, 0.0f), 1920, 1080);
   check("4:3 is bound by the height",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1920, 1080),
            64, 4.0f / 3.0f), 1269, 952);
   check("32:9 is bound by the width",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1920, 1080),
            64, 32.0f / 9.0f), 1792, 504);
   check("a scaled desktop in its own units",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1707, 960),
            64, 0.0f), 1579, 832);
   check("a portrait display, square window",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1080, 1920),
            64, 1.0f), 952, 952);
   check("a margin past the display leaves a quarter",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1920, 1080),
            4096, 0.0f), 480, 270);
   check("a one-pixel display takes no margin",
         video_driver_window_fit_dims(VIDEO_SCALE_PACK(1, 1),
            64, 4.0f / 3.0f), 1, 1);

   /* Walking the margin up never makes the window taller */
   for (m = 0; m <= 1024; m += 8)
   {
      unsigned h = VIDEO_SCALE_H(video_driver_window_fit_dims(
               VIDEO_SCALE_PACK(1920, 960), m, 0.0f));
      if (h > prev_h)
         grew = 1;
      prev_h = h;
   }
   if (grew)
      fails++;
   printf("%s a larger margin never makes a larger window\n",
         grew ? "[FAIL]" : "[pass]");

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
