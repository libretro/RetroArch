/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#include <stdint.h>
#include <string.h>

#include "core_session_bus.h"

#ifdef CORE_SESSION_BUS
/* Console calls kept nested, as a SET_MEMORY_MAPS reading memory */
#define CORE_SESSION_BUS_NEST 16

static link_bus_t *core_session_bus_link;
static link_sched_t *core_session_bus_scheduler;
static unsigned core_session_bus_consoles;
/* the console entered on the scheduler, -1 for none, and what each
 * enter found there */
static int core_session_bus_entered = -1;
static int core_session_bus_outer[CORE_SESSION_BUS_NEST];
static unsigned core_session_bus_depth;
/* each console's frame count to reach in this run */
static uint64_t core_session_bus_targets[RUNLOOP_CONSOLES];
/* the console a run left waiting in its frame, plus one */
static unsigned core_session_bus_waited;

bool core_session_bus_create(unsigned consoles, link_sched_run_t run)
{
   unsigned k;

   if (     consoles > RUNLOOP_CONSOLES
         || !(core_session_bus_link = link_bus_new(consoles))
         || !(core_session_bus_scheduler =
               link_sched_new(core_session_bus_link)))
   {
      core_session_bus_end();
      return false;
   }
   for (k = 0; k < consoles; k++)
      if (link_sched_add(core_session_bus_scheduler, run, (void*)(uintptr_t)k,
               CORE_SESSION_BUS_STACK) != (int)k)
      {
         core_session_bus_end();
         return false;
      }
   core_session_bus_consoles = consoles;
   runloop_state_get_ptr()->consoles_wrapped |= RUNLOOP_CONSOLES_LINK;
   return true;
}

bool core_session_bus_ask(unsigned console, void *data)
{
   int caller;

   if (!core_session_bus_scheduler)
      return false;
   caller = link_sched_console(core_session_bus_scheduler);
   if (caller < 0)
   {
      link_sched_enter(core_session_bus_scheduler, console);
      core_session_bus_entered = (int)console;
   }
   else if ((unsigned)caller != console)
      return false;
   return link_sched_environment(core_session_bus_scheduler, data);
}

void core_session_bus_enter(unsigned console)
{
   if (!core_session_bus_scheduler)
      return;
   if (core_session_bus_depth < CORE_SESSION_BUS_NEST)
      core_session_bus_outer[core_session_bus_depth] =
         core_session_bus_entered;
   core_session_bus_depth++;
   core_session_bus_entered = (int)console;
   link_sched_enter(core_session_bus_scheduler, console);
}

/* The outer call's console entered again; a call begun with no bus,
 * the first ask's, leaves */
void core_session_bus_leave(void)
{
   if (!core_session_bus_scheduler)
      return;
   if (core_session_bus_depth)
   {
      /* nested deeper than kept: left as it is */
      if (--core_session_bus_depth >= CORE_SESSION_BUS_NEST)
         return;
      core_session_bus_entered =
         core_session_bus_outer[core_session_bus_depth];
   }
   else
      core_session_bus_entered = -1;
   if (core_session_bus_entered >= 0)
      link_sched_enter(core_session_bus_scheduler,
            (unsigned)core_session_bus_entered);
   else
      link_sched_leave(core_session_bus_scheduler);
}

void core_session_bus_moved(unsigned console)
{
   link_bus_renumbered(core_session_bus_link, console);
}

void core_session_bus_gone(unsigned console)
{
   link_bus_console_gone(core_session_bus_link, console);
}

void core_session_bus_run(void)
{
   unsigned k;

   link_bus_journal_reset(core_session_bus_link);
   for (k = 0; k < core_session_bus_consoles; k++)
      core_session_bus_targets[k] =
         link_sched_frames(core_session_bus_scheduler, k) + 1;
   if (     link_sched_run(core_session_bus_scheduler, core_session_bus_targets)
         != LINK_SCHED_FRAME_WAITING)
      return;
   /* Equal spans never wait; released, every frame ends at its target */
   for (k = 0; k < core_session_bus_consoles; k++)
      if (link_sched_in_frame(core_session_bus_scheduler, k))
      {
         core_session_bus_waited = k + 1;
         break;
      }
   link_bus_release(core_session_bus_link);
   link_sched_run(core_session_bus_scheduler, core_session_bus_targets);
}

void core_session_bus_end(void)
{
   link_sched_free(core_session_bus_scheduler);
   link_bus_free(core_session_bus_link);
   core_session_bus_scheduler = NULL;
   core_session_bus_link      = NULL;
   core_session_bus_consoles  = 0;
   core_session_bus_entered   = -1;
   core_session_bus_depth     = 0;
   core_session_bus_waited    = 0;
   memset(core_session_bus_targets, 0, sizeof(core_session_bus_targets));
   runloop_state_get_ptr()->consoles_wrapped &= ~RUNLOOP_CONSOLES_LINK;
}

link_bus_t *core_session_bus_get(void)
{
   return core_session_bus_link;
}

link_sched_t *core_session_bus_sched(void)
{
   return core_session_bus_scheduler;
}
#endif
