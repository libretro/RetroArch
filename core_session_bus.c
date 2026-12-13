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
#include "verbosity.h"

#ifdef CORE_SESSION_BUS
#define CORE_SESSION_BUS_PROTOCOL 64
/* Console calls kept nested, as a SET_MEMORY_MAPS reading memory */
#define CORE_SESSION_BUS_NEST 16

enum core_session_bus_pair
{
   CORE_SESSION_BUS_PAIR_UNTRIED = 0,
   CORE_SESSION_BUS_PAIR_CABLED,
   CORE_SESSION_BUS_PAIR_REFUSED
};

/* A port of a console's list, or attached with none naming it; an id too
 * long to keep is never cabled */
struct core_session_bus_port
{
   char protocol[CORE_SESSION_BUS_PROTOCOL];
   unsigned number;
   unsigned max_ports;
   unsigned flags;
   /* with the next console's port of this number */
   enum core_session_bus_pair next;
   bool attached;
};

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
/* the bus released since the last load, and the console it names, plus
 * one, until told */
static bool core_session_bus_release_noted;
static unsigned core_session_bus_news;
static struct core_session_bus_port
   core_session_bus_ports[RUNLOOP_CONSOLES][CORE_SESSION_BUS_PORTS];
static unsigned core_session_bus_port_count[RUNLOOP_CONSOLES];
/* the consoles whose last ask gave no list */
static bool core_session_bus_unlisted[RUNLOOP_CONSOLES];
/* a list or an attach changed since the last cabling */
static bool core_session_bus_recable;
/* the consoles told they are not linked */
static unsigned core_session_bus_told;
static retro_link_attach_t core_session_bus_sched_attach;
static size_t core_session_bus_ceiling_bytes;
/* each bus made records its sends: for a test that reads them */
static bool core_session_bus_journaling;

static struct core_session_bus_port *core_session_bus_port_find(
      unsigned console, unsigned number)
{
   unsigned i;
   for (i = 0; i < core_session_bus_port_count[console]; i++)
      if (core_session_bus_ports[console][i].number == number)
         return &core_session_bus_ports[console][i];
   return NULL;
}

/* Console k's port number, else one learned, of max_ports and flags 0;
 * NULL past those kept */
static struct core_session_bus_port *core_session_bus_port_learn(
      unsigned k, unsigned number, const char *protocol_id)
{
   struct core_session_bus_port *p = core_session_bus_port_find(k, number);
   size_t len;

   if (p)
      return p;
   len = strlen(protocol_id);
   if (     core_session_bus_port_count[k] >= CORE_SESSION_BUS_PORTS
         || len >= CORE_SESSION_BUS_PROTOCOL)
      RARCH_WARN("[Session] Console %u: link port %u never cabled, past"
            " the first %d or with a protocol id of %d bytes or more.\n",
            k + 1, number, CORE_SESSION_BUS_PORTS,
            CORE_SESSION_BUS_PROTOCOL);
   if (core_session_bus_port_count[k] >= CORE_SESSION_BUS_PORTS)
      return NULL;
   p = &core_session_bus_ports[k][core_session_bus_port_count[k]++];
   if (len < sizeof(p->protocol))
      memcpy(p->protocol, protocol_id, len + 1);
   else
      p->protocol[0] = '\0';
   p->number    = number;
   p->max_ports = 0;
   p->flags     = 0;
   p->next      = CORE_SESSION_BUS_PAIR_UNTRIED;
   p->attached  = false;
   return p;
}

/* A port attached is noted for the cabling. A refused attach, from
 * another thread perhaps, reads nothing more. */
static retro_link_port_t *RETRO_CALLCONV core_session_bus_attach(
      unsigned port, const char *protocol_id, uint64_t clock_rate)
{
   retro_link_port_t *h = core_session_bus_sched_attach(port, protocol_id,
         clock_rate);
   struct core_session_bus_port *p;
   int k;

   if (!h)
      return NULL;
   k = link_sched_console(core_session_bus_scheduler);
   if (     k >= 0
         && (p = core_session_bus_port_learn((unsigned)k, port,
               protocol_id))
         && !p->attached)
   {
      p->attached              = true;
      core_session_bus_recable = true;
   }
   return h;
}

/* A repeat ask's list replaces the last, and the attached ports it does
 * not name stay; a port keeps its attach and its pair. The ports never
 * cabled, past those kept or with too long an id, counted. */
static unsigned core_session_bus_keep_ports(unsigned console,
      const struct retro_link_port_info *const *ports)
{
   struct core_session_bus_port was[CORE_SESSION_BUS_PORTS];
   struct core_session_bus_port *kept = core_session_bus_ports[console];
   unsigned was_count = core_session_bus_port_count[console];
   unsigned n         = 0;
   unsigned dropped   = 0;
   unsigned i;
   unsigned j;

   memcpy(was, kept, was_count * sizeof(*was));
   for (i = 0; ports && ports[i] && ports[i]->protocol_id; i++)
   {
      struct core_session_bus_port *p;
      size_t len;
      if (n >= CORE_SESSION_BUS_PORTS)
      {
         dropped++;
         continue;
      }
      p            = &kept[n++];
      len          = strlen(ports[i]->protocol_id);
      p->number    = ports[i]->port;
      p->max_ports = ports[i]->max_ports;
      p->flags     = ports[i]->flags;
      p->next      = CORE_SESSION_BUS_PAIR_UNTRIED;
      p->attached  = false;
      if (len < sizeof(p->protocol))
         memcpy(p->protocol, ports[i]->protocol_id, len + 1);
      else
      {
         p->protocol[0] = '\0';
         dropped++;
      }
      for (j = 0; j < was_count; j++)
         if (was[j].number == p->number)
         {
            p->next     = was[j].next;
            p->attached = was[j].attached;
         }
   }
   for (j = 0; j < was_count; j++)
   {
      bool named = false;
      if (!was[j].attached)
         continue;
      for (i = 0; i < n; i++)
         if (kept[i].number == was[j].number)
            named = true;
      if (named)
         continue;
      if (n < CORE_SESSION_BUS_PORTS)
         kept[n++] = was[j];
      else
         dropped++;
   }
   core_session_bus_port_count[console] = n;
   core_session_bus_unlisted[console]   = !ports;
   core_session_bus_recable             = true;
   return dropped;
}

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
   link_bus_set_journal(core_session_bus_link, core_session_bus_journaling);
   core_session_bus_consoles = consoles;
   runloop_state_get_ptr()->consoles_wrapped |= RUNLOOP_CONSOLES_LINK;
   return true;
}

void core_session_bus_set_journal(bool on)
{
   core_session_bus_journaling = on;
   link_bus_set_journal(core_session_bus_link, on);
}

bool core_session_bus_ask(unsigned console, void *data)
{
   struct retro_link_interface *link = (struct retro_link_interface*)data;
   unsigned dropped;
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
   if (!link_sched_environment(core_session_bus_scheduler, data))
      return false;
   if ((dropped = core_session_bus_keep_ports(console, link->ports)))
      RARCH_WARN("[Session] Console %u: %u link ports never cabled, past"
            " the first %d or with a protocol id of %d bytes or more.\n",
            console + 1, dropped, CORE_SESSION_BUS_PORTS,
            CORE_SESSION_BUS_PROTOCOL);
   core_session_bus_sched_attach = link->attach;
   link->attach                  = core_session_bus_attach;
   return true;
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
   struct link_sched_stuck stuck;
   enum link_sched_frame result;
   unsigned k;
   int foreign = -1;

   link_bus_journal_reset(core_session_bus_link);
   for (k = 0; k < core_session_bus_consoles; k++)
      core_session_bus_targets[k] =
         link_sched_frames(core_session_bus_scheduler, k) + 1;
   result = link_sched_run(core_session_bus_scheduler,
         core_session_bus_targets);
   if (result == LINK_SCHED_FRAME_WAITING)
   {
      /* Equal spans never wait. Released, no console can park, so the
       * second run ends every frame at its target: its result is DONE. */
      for (k = 0; k < core_session_bus_consoles; k++)
         if (link_sched_in_frame(core_session_bus_scheduler, k))
         {
            core_session_bus_waited = k + 1;
            break;
         }
      link_bus_release(core_session_bus_link);
      link_sched_run(core_session_bus_scheduler, core_session_bus_targets);
   }
   if (     core_session_bus_release_noted
         || !link_bus_released(core_session_bus_link))
      return;
   core_session_bus_release_noted = true;
   /* Read only after the scheduler's own release: one the session makes
    * after a wait leaves the last refused call's console standing */
   if (result == LINK_SCHED_FRAME_RELEASED)
      foreign = link_sched_foreign_console(core_session_bus_scheduler);
   if (foreign >= 0)
      core_session_bus_news = (unsigned)foreign + 1;
   else if (core_session_bus_waited)
      core_session_bus_news = core_session_bus_waited;
   else if (link_sched_stuck_report(core_session_bus_scheduler, &stuck, 1))
      core_session_bus_news = stuck.console + 1;
}

int core_session_bus_released_news(void)
{
   int k                 = (int)core_session_bus_news - 1;
   core_session_bus_news = 0;
   return k;
}

/* A shared medium joins by protocol, with no cable; a max_ports of 1
 * joins no bus */
static bool core_session_bus_cabled_kind(const struct core_session_bus_port *p)
{
   return    p->max_ports != 1
          && !(p->flags & RETRO_LINK_PORT_SHARED_MEDIUM);
}

/* Neither port missing, one protocol, both of a kind a cable joins */
static bool core_session_bus_pairable(const struct core_session_bus_port *a,
      const struct core_session_bus_port *b)
{
   return    a && b && a->protocol[0] && !strcmp(a->protocol, b->protocol)
          && core_session_bus_cabled_kind(a)
          && core_session_bus_cabled_kind(b);
}

/* No cable joins console k to k+1 on port number, nor will; a console
 * whose ask gave no list may still attach the port, of max_ports and
 * flags 0 */
static bool core_session_bus_unpaired(unsigned k, unsigned number)
{
   const struct core_session_bus_port *a;
   const struct core_session_bus_port *b;
   if (k + 1 >= core_session_bus_consoles)
      return true;
   a = core_session_bus_port_find(k, number);
   b = core_session_bus_port_find(k + 1, number);
   if (!a != !b && core_session_bus_unlisted[a ? k + 1 : k])
   {
      a = a ? a : b;
      return !a->protocol[0] || !core_session_bus_cabled_kind(a);
   }
   return    !core_session_bus_pairable(a, b)
          || a->next == CORE_SESSION_BUS_PAIR_REFUSED;
}

/* A pair waiting for an attach, a console with no list's included,
 * holds back the pairs after it, so the groups are the same whatever
 * order the ports attach in */
static void core_session_bus_cable_port(unsigned number)
{
   unsigned k;

   for (k = 0; k + 1 < core_session_bus_consoles; k++)
   {
      struct core_session_bus_port *a =
         core_session_bus_port_find(k, number);
      struct core_session_bus_port *b =
         core_session_bus_port_find(k + 1, number);
      if (!a != !b && !core_session_bus_unpaired(k, number))
         break;
      if (     !core_session_bus_pairable(a, b)
            || a->next != CORE_SESSION_BUS_PAIR_UNTRIED)
         continue;
      if (!a->attached || !b->attached)
         break;
      a->next = link_bus_cable(core_session_bus_link, k, number, k + 1,
            number) ? CORE_SESSION_BUS_PAIR_CABLED
         : CORE_SESSION_BUS_PAIR_REFUSED;
   }
}

/* Attached, with no pair on either side nor one to come */
static bool core_session_bus_left_out(unsigned k,
      const struct core_session_bus_port *p)
{
   return    p->attached
          && (!k || core_session_bus_unpaired(k - 1, p->number))
          && core_session_bus_unpaired(k, p->number);
}

/* Cabled to the console before or after */
static bool core_session_bus_has_cable(unsigned k,
      const struct core_session_bus_port *p)
{
   const struct core_session_bus_port *before =
      k ? core_session_bus_port_find(k - 1, p->number) : NULL;
   return    p->next == CORE_SESSION_BUS_PAIR_CABLED
          || (before && before->next == CORE_SESSION_BUS_PAIR_CABLED);
}

unsigned core_session_bus_cable(void)
{
   unsigned left = 0;
   unsigned k;
   unsigned i;

   if (!core_session_bus_recable)
      return 0;
   core_session_bus_recable = false;
   /* a number on several lists is cabled again to the same end */
   for (k = 0; k < core_session_bus_consoles; k++)
      for (i = 0; i < core_session_bus_port_count[k]; i++)
         core_session_bus_cable_port(core_session_bus_ports[k][i].number);
   /* told when left out on a port a cable could join, cabled on none */
   for (k = 0; k < core_session_bus_consoles; k++)
   {
      bool out = false;
      for (i = 0; i < core_session_bus_port_count[k]; i++)
      {
         const struct core_session_bus_port *p =
            &core_session_bus_ports[k][i];
         if (!core_session_bus_cabled_kind(p))
            continue;
         if (core_session_bus_has_cable(k, p))
            break;
         if (core_session_bus_left_out(k, p))
            out = true;
      }
      if (out && i == core_session_bus_port_count[k])
         left |= 1u << k;
   }
   left                  &= ~core_session_bus_told;
   core_session_bus_told |= left;
   return left;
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
   core_session_bus_release_noted = false;
   core_session_bus_news          = 0;
   core_session_bus_recable   = false;
   core_session_bus_told      = 0;
   core_session_bus_ceiling_bytes = 0;
   memset(core_session_bus_targets, 0, sizeof(core_session_bus_targets));
   memset(core_session_bus_port_count, 0,
         sizeof(core_session_bus_port_count));
   memset(core_session_bus_unlisted, 0, sizeof(core_session_bus_unlisted));
   runloop_state_get_ptr()->consoles_wrapped &= ~RUNLOOP_CONSOLES_LINK;
}

void core_session_bus_up(void)
{
   size_t ports = 0;
   size_t reply = 0;
   unsigned k;
   unsigned i;

   for (k = 0; k < core_session_bus_consoles; k++)
      for (i = 0; i < core_session_bus_port_count[k]; i++)
         if (core_session_bus_ports[k][i].max_ports != 1)
         {
            ports++;
            if (core_session_bus_ports[k][i].flags
                  & RETRO_LINK_PORT_REPLY_ONLY)
               reply++;
         }
   core_session_bus_ceiling_bytes = link_bus_save_size(core_session_bus_link)
      + ports * CORE_SESSION_BUS_ALLOWANCE
      * (CORE_SESSION_BUS_QUEUED + RETRO_LINK_MAX_PAYLOAD)
      + reply * LINK_BUS_ASKED_ROOM;
   /* rewind's allowance in flight, and as much again for a load beside
    * it, each to every other console: play within it allocates nothing.
    * Past it the bus still grows as it must. */
   if (     ports && core_session_bus_consoles > 1
         && !link_bus_reserve_messages(core_session_bus_link,
               2 * ports * CORE_SESSION_BUS_ALLOWANCE,
               core_session_bus_consoles - 1))
      RARCH_WARN("[Session] The link bus could not reserve its messages up"
            " front.\n");
}

size_t core_session_bus_ceiling(void)
{
   return core_session_bus_ceiling_bytes;
}

#ifdef DEBUG
void core_session_bus_set_ceiling(size_t bytes)
{
   core_session_bus_ceiling_bytes = bytes;
}
#endif

/* Rewind sizes its blocks once, so its blob is padded to the ceiling */
size_t core_session_bus_state_size(bool rewind)
{
   if (!core_session_bus_link)
      return 0;
   return 8 + (rewind ? core_session_bus_ceiling_bytes
         : link_bus_save_size(core_session_bus_link));
}

/* Written in place, measured as it is: one walk of the bus. Past the
 * blob, rewind's padding is zero. A rewind block starts zeroed and holds
 * this block at one place, so its last blob's length is still there:
 * only the bytes that blob wrote past this one are zeroed, not the whole
 * padding every frame. A length that cannot be one zeroes all of it. */
bool core_session_bus_state_save(void *data, size_t len)
{
   unsigned char *out = (unsigned char*)data;
   uint64_t was       = 0;
   size_t was_end     = len;
   size_t blob;
   unsigned i;

   if (!core_session_bus_link || len < 8)
      return false;
   for (i = 8; i-- > 0; )
      was = (was << 8) | out[i];
   if (was <= len - 8)
      was_end = 8 + (size_t)was;
   if (!(blob = link_bus_save_blob(core_session_bus_link, out + 8, len - 8)))
   {
      /* a part may lie past the last blob: the next save zeroes it all */
      memset(out, 0xFF, 8);
      return false;
   }
   for (i = 0; i < 8; i++)
      out[i] = (unsigned char)((uint64_t)blob >> (8 * i));
   if (was_end > 8 + blob)
      memset(out + 8 + blob, 0, was_end - 8 - blob);
   return true;
}

bool core_session_bus_state_load(const void *data, size_t len)
{
   const unsigned char *in = (const unsigned char*)data;
   uint64_t blob           = 0;
   unsigned k;
   unsigned i;

   if (!core_session_bus_link || len < 8)
      return false;
   for (i = 8; i-- > 0; )
      blob = (blob << 8) | in[i];
   if (     blob > len - 8
         || !link_bus_load(core_session_bus_link, in + 8, (size_t)blob))
      return false;
   /* the blob's cables replace the bus's: the walk asks for each again */
   for (k = 0; k < core_session_bus_consoles; k++)
      for (i = 0; i < core_session_bus_port_count[k]; i++)
         if (core_session_bus_ports[k][i].next
               == CORE_SESSION_BUS_PAIR_CABLED)
            core_session_bus_ports[k][i].next =
               CORE_SESSION_BUS_PAIR_UNTRIED;
   core_session_bus_recable = true;
   /* the load ended any release: a release it ended is not told */
   core_session_bus_release_noted = false;
   core_session_bus_news          = 0;
   core_session_bus_waited        = 0;
   return true;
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
