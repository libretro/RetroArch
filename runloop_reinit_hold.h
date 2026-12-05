/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __RUNLOOP_REINIT_HOLD_H
#define __RUNLOOP_REINIT_HOLD_H

#include <boolean.h>
#include <retro_inline.h>

/* A video driver cannot come up without a window, so a driver reinit
 * asked for while the platform has none waits for one. */
typedef struct runloop_reinit_hold
{
   int  flags;     /* DRIVER_*_MASK */
   bool no_window;
} runloop_reinit_hold_t;

/* The flags to reinit now, or 0 when they are held */
static INLINE int runloop_reinit_hold_ask(runloop_reinit_hold_t *hold,
      int flags)
{
   if (!hold->no_window)
      return flags;
   hold->flags |= flags;
   return 0;
}

/* The held flags, once there is a window */
static INLINE int runloop_reinit_hold_take(runloop_reinit_hold_t *hold)
{
   int flags = 0;
   if (!hold->no_window)
   {
      flags       = hold->flags;
      hold->flags = 0;
   }
   return flags;
}

#endif
