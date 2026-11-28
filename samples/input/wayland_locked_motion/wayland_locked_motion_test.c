/* input/common/wayland_common.c's wl_locked_motion_step(): relative
 * motion while the pointer is locked, in surface units, moving a
 * position kept in buffer pixels.
 *
 *  - a motion is scaled by the output's scale, fractional or whole,
 *    so a hand moving across the surface moves across the buffer;
 *  - the fraction of a pixel left over is carried to the next event,
 *    so motion slower than a pixel per event is not lost;
 *  - the same holds moving left or up, and a motion there and back
 *    returns to where it started.
 *
 * The code is taken out of wayland_common.c by extract_locked_motion.awk. */

#include <stdio.h>

#include "locked_motion_driver.h"

/* Float rounding over a thousand events may leave the total a pixel
 * either way; dropped scale or dropped fractions miss by hundreds */
#define NEAR(a, b) ((a) - (b) <= 1 && (b) - (a) <= 1)

static int fails;

static void check(const char *what, int ok)
{
   if (!ok)
      fails++;
   printf("%s %s\n", ok ? "[pass]" : "[FAIL]", what);
}

/* n events of 'delta' surface units at 'scale': the pixels moved */
static int travel(float *frac, int n, double delta, float scale)
{
   int i;
   int pos = 0;
   for (i = 0; i < n; i++)
      pos += wl_locked_motion_step(frac, delta, scale);
   return pos;
}

int main(void)
{
   float frac = 0.0f;
   int pos;

   check("one unit at 1x is one pixel",
         travel(&frac, 1, 1.0, 1.0f) == 1);

   frac = 0.0f;
   check("1000 units at 2x cross 2000 pixels",
         travel(&frac, 1000, 1.0, 2.0f) == 2000);

   frac = 0.0f;
   pos  = travel(&frac, 1000, 1.0, 1.6f);
   check("1000 units at 1.6x cross 1600 pixels, not 1000", NEAR(pos, 1600));

   frac = 0.0f;
   pos  = travel(&frac, 1000, 0.25, 1.5f);
   check("quarter-unit motion at 1.5x adds up to 375 pixels", NEAR(pos, 375));

   frac = 0.0f;
   pos  = travel(&frac, 1000, -0.25, 1.5f);
   check("and to -375 moving left", NEAR(pos, -375));

   frac = 0.0f;
   pos  = travel(&frac, 333, 0.3, 1.25f);
   pos += travel(&frac, 333, -0.3, 1.25f);
   check("there and back again ends where it began", NEAR(pos, 0));
   check("with less than a pixel left over",
         frac > -1.0f && frac < 1.0f);

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
