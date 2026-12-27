/* Hold unused overlay space, then release to leave Remote RetroPad. */
#ifndef INPUT_REMOTE_RETROPAD_HOLD_H
#define INPUT_REMOTE_RETROPAD_HOLD_H

#include <boolean.h>
#include <retro_timers.h>

struct remote_pad_hold
{
   retro_time_t start;
   int x, y;
   bool down, cancelled, ready, notify, leave;
};

/* Sample during overlay polling, but defer menu changes and overlay
 * teardown until the menu frame. A cancelled contact must lift first. */
static void remote_pad_hold_poll(struct remote_pad_hold *hold,
      unsigned count, bool occupied, int x, int y, retro_time_t now)
{
   if (!count)
   {
      if (hold->ready)
         hold->leave = true;
      hold->down = hold->cancelled = hold->ready = hold->notify = false;
      return;
   }
   if (!hold->down)
   {
      hold->down  = true;
      hold->start = now;
      hold->x     = x;
      hold->y     = y;
   }
   /* Positions span 65535 units. Allow about 3% drift on each axis. */
   if (count != 1 || occupied || x - hold->x > 2048 || hold->x - x > 2048
         || y - hold->y > 2048 || hold->y - y > 2048)
   {
      hold->cancelled = true;
      hold->ready = hold->notify = false;
   }
   if (!hold->cancelled && !hold->ready && now - hold->start >= 1500000)
      hold->ready = hold->notify = true;
}
#endif
