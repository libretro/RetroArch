/* input/common/wayland_common.c's wl_locked_motion_step(): relative
 * motion while the pointer is locked, in surface units, moving a
 * position kept in buffer pixels.
 *
 *  - a motion is scaled by the output's scale, fractional or whole,
 *    so a hand moving across the surface moves across the buffer;
 *  - the fraction of a pixel left over is carried to the next event,
 *    so motion slower than a pixel per event is not lost;
 *  - the same holds moving left or up, and a motion there and back
 *    returns to where it started;
 *  - it is all integers, so every total is exact and the remainder
 *    stays under a pixel, small enough to pack into one word.
 *
 * The code is taken out of wayland_common.c by extract_locked_motion.awk. */

#include <stdio.h>

#include "locked_motion_driver.h"

/* A pixel in the remainder's units */
#define PIXEL (256 * FRACTIONAL_SCALE_V1_DEN)

static int fails;

static void check(const char *what, int ok)
{
   if (!ok)
      fails++;
   printf("%s %s\n", ok ? "[pass]" : "[FAIL]", what);
}

/* n events of 'delta' (24.8 fixed point surface units) at a scale of
 * num/FRACTIONAL_SCALE_V1_DEN: the pixels moved; the remainder is
 * checked against a pixel after every event */
static int travel(int *rem, int n, wl_fixed_t delta, int num)
{
   int i;
   int pos = 0;
   for (i = 0; i < n; i++)
   {
      pos += wl_locked_motion_step(rem, delta, num);
      if (*rem <= -PIXEL || *rem >= PIXEL)
         fails++;
   }
   return pos;
}

int main(void)
{
   int rem = 0;
   int pos;

   check("one unit at 1x is one pixel",
         travel(&rem, 1, 256, 120) == 1 && rem == 0);

   rem = 0;
   check("1000 units at 2x cross 2000 pixels",
         travel(&rem, 1000, 256, 240) == 2000 && rem == 0);

   rem = 0;
   check("1000 units at 1.6x cross 1600 pixels, not 1000",
         travel(&rem, 1000, 256, 192) == 1600 && rem == 0);

   rem = 0;
   check("quarter-unit motion at 1.5x adds up to 375 pixels",
         travel(&rem, 1000, 64, 180) == 375 && rem == 0);

   rem = 0;
   check("and to -375 moving left",
         travel(&rem, 1000, -64, 180) == -375 && rem == 0);

   rem = 0;
   check("a 77/256 unit step at 1x, 100 times, is 30 pixels and the rest kept",
         travel(&rem, 100, 77, 120) == 30 && rem == (7700 - 30 * 256) * 120);

   rem = 0;
   pos  = travel(&rem, 333, 77, 150);
   pos += travel(&rem, 333, -77, 150);
   check("there and back again ends exactly where it began",
         pos == 0 && rem == 0);
   check("with every remainder under a pixel", !fails);

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
