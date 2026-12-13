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

#ifndef RARCH_D3D11_TURNS_H__
#define RARCH_D3D11_TURNS_H__

#include <windows.h>
#include <boolean.h>
#include <retro_inline.h>
#ifdef HAVE_THREADS
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#endif

/* libretro_d3d11.h version 2's lock on the immediate context, taken in
 * turns: a ticket lock, so whoever asks first gets in first. A core that
 * unlocks and locks again at once, thousands of times a frame, queues
 * behind a frontend already waiting instead of getting the context back
 * over it.
 *
 * It is recursive per thread, as the core's own lock nests and, with no
 * wrapper in front, the frame runs on the core's thread inside it: the
 * owning thread only counts levels, and the lock passes on when the
 * outermost one is left.
 *
 * A thread whose ticket is not being served parks on an eventcount. The
 * leaver's step of `serving` and its read of `next` against a waiter's
 * ticket and its read of `serving` are a Dekker pair, so a parked waiter
 * is always woken and nothing is notified while nobody holds a ticket.
 * Without threads only one thread ever takes it, and only the levels are
 * counted. */
typedef struct d3d11_turns
{
#ifdef HAVE_THREADS
   retro_eventcount_t turn;
   retro_atomic_int_t next;     /* tickets handed out */
   retro_atomic_int_t serving;  /* the ticket that holds the lock */
   retro_atomic_int_t owner;    /* its thread id, 0 when free */
#endif
   unsigned           depth;    /* the owner's levels */
} d3d11_turns_t;

static INLINE bool d3d11_turns_init(d3d11_turns_t *t)
{
   t->depth = 0;
#ifdef HAVE_THREADS
   retro_atomic_int_init(&t->next, 0);
   retro_atomic_int_init(&t->serving, 0);
   retro_atomic_int_init(&t->owner, 0);
   return retro_eventcount_init(&t->turn);
#else
   return true;
#endif
}

static INLINE void d3d11_turns_deinit(d3d11_turns_t *t)
{
#ifdef HAVE_THREADS
   retro_eventcount_free(&t->turn);
#endif
   t->depth = 0;
}

static INLINE void d3d11_turns_enter(d3d11_turns_t *t)
{
#ifdef HAVE_THREADS
   int self = (int)GetCurrentThreadId();
   int ticket;
   if (retro_atomic_load_acquire_int(&t->owner) == self)
   {
      t->depth++;
      return;
   }
   ticket = retro_atomic_fetch_add_seq_cst_int(&t->next, 1);
   while (retro_atomic_load_seq_cst_int(&t->serving) != ticket)
   {
      int key = retro_eventcount_prepare_wait(&t->turn);
      if (retro_atomic_load_seq_cst_int(&t->serving) == ticket)
      {
         retro_eventcount_cancel_wait(&t->turn);
         break;
      }
      retro_eventcount_commit_wait(&t->turn, key);
   }
   retro_atomic_store_release_int(&t->owner, self);
#endif
   t->depth++;
}

static INLINE void d3d11_turns_leave(d3d11_turns_t *t)
{
#ifdef HAVE_THREADS
   int served;
#endif
   if (!t->depth || --t->depth)
      return;
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&t->owner, 0);
   served = retro_atomic_fetch_add_seq_cst_int(&t->serving, 1) + 1;
   if (retro_atomic_load_seq_cst_int(&t->next) != served)
      retro_eventcount_notify(&t->turn);
#endif
}
#endif
