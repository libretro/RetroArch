/* viewport_fold_test.c -- the area a picture keeps to on a display
 * folded across its width (iPhone Duo half open, held like a laptop).
 *
 * Runs video_viewport_fold_area() from gfx/video_driver.c (pulled out
 * by extract_fold.awk):
 *
 *   1. A wide picture keeps above the fold.
 *   2. A picture taller than wide (screens stacked) keeps the whole
 *      window, so it stays centred with its seam on the fold.
 *   3. Not folded, or a fold past the window: the whole window.
 *   4. A custom viewport stays where the user put it. */

#include <stdio.h>

#include <boolean.h>
#include <retro_common_api.h>
#include "gfx/video_defines.h"

#include "fold_driver.h"

static unsigned failures;

static void check(const char *what, unsigned got, unsigned want)
{
   if (got == want)
      return;
   printf("FAIL %s: %ux%u, want %ux%u\n", what,
         VIDEO_SCALE_W(got), VIDEO_SCALE_H(got),
         VIDEO_SCALE_W(want), VIDEO_SCALE_H(want));
   failures++;
}

int main(void)
{
   unsigned full = VIDEO_SCALE_PACK(2400, 1800);
   unsigned fold = VIDEO_SCALE_PACK(860, 940);

   check("wide picture", video_viewport_fold_area(full, fold,
         ASPECT_RATIO_CORE, 4.0f / 3.0f), VIDEO_SCALE_PACK(2400, 860));
   check("square picture", video_viewport_fold_area(full, fold,
         ASPECT_RATIO_SQUARE, 1.0f), VIDEO_SCALE_PACK(2400, 860));
   check("stacked screens", video_viewport_fold_area(full, fold,
         ASPECT_RATIO_CORE, 256.0f / 384.0f), full);
   check("not folded", video_viewport_fold_area(full, 0,
         ASPECT_RATIO_CORE, 4.0f / 3.0f), full);
   check("fold past the window", video_viewport_fold_area(full,
         VIDEO_SCALE_PACK(1800, 1900), ASPECT_RATIO_CORE, 4.0f / 3.0f),
         full);
   check("custom viewport", video_viewport_fold_area(full, fold,
         ASPECT_RATIO_CUSTOM, 4.0f / 3.0f), full);

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("viewport_fold_test: all passed\n");
   return 0;
}
