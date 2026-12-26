/* The volume hotkeys, held for a while at several frame rates.
 *
 * runloop_volume_hotkey_step() is extracted from runloop.c between its
 * BEGIN/END markers. Each call is one frame. */

#include <stdio.h>
#include <stdint.h>

#include <boolean.h>
#include <libretro.h>

static unsigned failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("      FAIL: %s\n", msg); failures++; } } while (0)

#include "volume_hotkey_fragment.c"

/* Lets go for one frame, then holds the hotkey for this many ms. Every other
 * frame comes jitter us early. Returns the number of steps. */
static unsigned hold(unsigned fps, unsigned ms, unsigned jitter)
{
   static retro_time_t start = 1000000;
   unsigned i;
   unsigned steps  = 0;
   unsigned frames = fps * ms / 1000;

   runloop_volume_hotkey_step(false, start);
   for (i = 1; i <= frames; i++)
      steps += runloop_volume_hotkey_step(true, start
            + (retro_time_t)i * 1000000 / fps - ((i & 1) ? jitter : 0));
   start += (retro_time_t)(ms + 1000) * 1000;
   return steps;
}

int main(void)
{
   static const unsigned rates[] = { 60, 75, 90, 120, 144, 165, 240, 360, 1000 };
   unsigned i;

   printf("   one frame is one step\n");
   for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
      CHECK(hold(rates[i], 1000 / rates[i] + 1, 0) == 1, "a tap is not one step");

   printf("   a held hotkey is equally fast at any frame rate from 60 Hz\n");
   for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
   {
      unsigned steps = hold(rates[i], 2000, 0);
      printf("      %4u Hz: %u steps in 2 s\n", rates[i], steps);
      /* 6 steps in the first 20/60 s, then 60 per second */
      CHECK(steps >= 104 && steps <= 108, "too fast or too slow");
   }

   printf("   uneven frames at 60 Hz lose no steps\n");
   CHECK(hold(60, 2000, 500) + 1 >= hold(60, 2000, 0), "steps lost");

   printf("   below 60 Hz there is one step per frame\n");
   CHECK(hold(30, 2000, 0) >= 50 && hold(30, 2000, 0) <= 60, "not one per frame");

   if (failures)
      printf("%u failure(s)\n", failures);
   else
      printf("All tests passed\n");
   return failures ? 1 : 0;
}
