/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (link_sched.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <libco.h>
#include <memmap.h>
#include <retro_atomic.h>
#include <link/link_sched.h>

/* Not on PS2 or PSP: libco's cothreads are kernel threads there */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR) && !defined(PS2) && !defined(PSP)
#include <rthreads/rthreads.h>
#define LINK_SCHED_THREADS
#endif

#define LINK_SCHED_SEED 2463534242UL /* xorshift32 for a seed of 0 */
#define LINK_SCHED_ASK  (~(uint32_t)0) /* any value but WAKE_NONE asks */

enum link_sched_state
{
   LINK_SCHED_DONE = 0,  /* at an edge */
   LINK_SCHED_UNSTARTED,
   LINK_SCHED_RUNNING,
   LINK_SCHED_PARKED,    /* in an advance not grantable when it was made */
   LINK_SCHED_STALLED    /* parked for making no progress */
};

struct link_sched_mark   /* one entry of a console's previous advance */
{
   uint64_t local, grant;
};

struct link_sched_console
{
   cothread_t thread;
   void *stack;                          /* the guarded stack, NULL for co_create's */
   size_t stack_len;
   link_sched_run_t run;
   void *user;
   struct retro_link_wait *const *waits; /* the core's list of a parked advance's entries */
   struct link_sched_mark *marks;        /* its previous advance, for the no-progress count */
   uint64_t activity;                    /* link_bus_activity after that advance */
   uint64_t changes;                     /* link_bus_changes when it was last tested */
   uint64_t frames;                      /* finished since link_sched_add */
   uint64_t target;                      /* frames to reach in this run */
   unsigned count;                       /* entries in waits */
   unsigned marks_count, marks_cap;
   unsigned spins;                       /* advances in a row without progress */
   bool marked;                          /* marks holds an advance of this frame */
   bool ready;                           /* parked, and grantable when last tested */
   bool skipped;                         /* its last frame left a port's edge tick unknown */
   enum link_sched_state state;
};

struct link_sched
{
   link_bus_t *bus;
   struct link_sched_console *consoles;
   struct link_sched_stuck *stuck; /* one per console, filled at a release */
   cothread_t main;                /* where a run switches from */
   link_sched_done_t done;
   link_sched_resume_t resume;
   struct link_sched_stats stats;
   unsigned count, stuck_count;
   int running, entered;
   uint32_t rng;
   enum link_sched_pick pick;
#ifdef LINK_SCHED_THREADS
   retro_atomic_size_t home;       /* the thread that last made it active */
   retro_atomic_size_t foreign_calls;
   retro_atomic_int_t foreign;     /* set by a refused call, taken by a run's next pass */
   retro_atomic_ptr_t foreign_port; /* the first refused call's handle, or NULL */
#endif
   int last_ran;                   /* the console whose code ran last */
   int foreign_console;
   bool framing;                   /* inside a run */
};

/* The scheduler a console is running or entered in, read by the link
 * calls, which carry no context pointer: the running context, as
 * co_active is. */
#ifdef LINK_SCHED_THREADS
static retro_atomic_ptr_t link_sched_active;
/* the scheduler last made active, which takes a call from another
 * thread made while none is */
static retro_atomic_ptr_t link_sched_last;
#else
static link_sched_t *link_sched_active;
#endif

static link_sched_t *link_sched_get_active(void)
{
#ifdef LINK_SCHED_THREADS
   return (link_sched_t*)retro_atomic_load_acquire_ptr(&link_sched_active);
#else
   return link_sched_active;
#endif
}

static void link_sched_set_active(link_sched_t *s)
{
#ifdef LINK_SCHED_THREADS
   retro_atomic_store_release_ptr(&link_sched_active, s);
#else
   link_sched_active = s;
#endif
}

/* s takes the link calls of the calling thread alone */
static void link_sched_activate(link_sched_t *s)
{
#ifdef LINK_SCHED_THREADS
   retro_atomic_store_release_size(&s->home, (size_t)sthread_get_current_thread_id());
   retro_atomic_store_release_ptr(&link_sched_last, s);
#endif
   link_sched_set_active(s);
}

static bool link_sched_waiting(const struct link_sched_console *k)
{
   return k->state == LINK_SCHED_PARKED || k->state == LINK_SCHED_STALLED;
}

/* The scheduler and console a link call comes from; false for none. An
 * entry point of a parked console (its retro_serialize) makes no link call:
 * each counts as misplaced. A call from another thread, refused, reads
 * only atomics: the run releases the bus at its next pass, or with none
 * active the next run of the scheduler last made active. */
static bool link_sched_caller(link_sched_t **s, unsigned *console,
      retro_link_port_t *h)
{
   link_sched_t *a = link_sched_get_active();
   int c;
#ifdef LINK_SCHED_THREADS
   link_sched_t *t = a ? a
         : (link_sched_t*)retro_atomic_load_acquire_ptr(&link_sched_last);
   if (t && (size_t)sthread_get_current_thread_id()
         != retro_atomic_load_acquire_size(&t->home))
   {
      retro_atomic_fetch_add_size(&t->foreign_calls, 1);
      if (h)
         retro_atomic_cas_ptr(&t->foreign_port, NULL, h);
      retro_atomic_store_release_int(&t->foreign, 1);
      return false;
   }
#else
   (void)h;
#endif
   c = link_sched_console(a);
   if (c < 0)
      return false;
   if (a->running != c && link_sched_waiting(&a->consoles[c]))
   {
      link_bus_misplaced(a->bus);
      return false;
   }
   *s       = a;
   *console = (unsigned)c;
   return true;
}

static void link_sched_switch_out(link_sched_t *s, unsigned c, enum link_sched_state state)
{
   s->consoles[c].state = state;
   co_switch(s->main);
}

/* Copies an advance's local ticks and grants, the marks growing only when
 * a console lists more ports than before */
static bool link_sched_mark_all(struct link_sched_console *k,
      struct retro_link_wait *const *w, unsigned n)
{
   unsigned i;
   if (n > k->marks_cap)
   {
      struct link_sched_mark *m = (struct link_sched_mark*)realloc(k->marks,
            n * sizeof(*m)); /* smaller than the core's own entries */
      if (!m)
         return false;
      k->marks     = m;
      k->marks_cap = n;
   }
   for (i = 0; i < n; i++)
   {
      k->marks[i].local = w[i]->local_tick;
      k->marks[i].grant = w[i]->grant;
   }
   k->marks_count = n;
   return true;
}

/* An advance with the previous one's local ticks and grants, and no send
 * or recv between, makes no progress */
static bool link_sched_same(const link_sched_t *s, unsigned c,
      struct retro_link_wait *const *w, unsigned n)
{
   const struct link_sched_console *k = &s->consoles[c];
   bool same = k->marked && k->marks_count == n && k->activity == link_bus_activity(s->bus, c);
   unsigned i;
   for (i = 0; same && i < n; i++)
   {
      uint64_t grant;
      link_bus_preview(s->bus, c, &w[i], 1, &grant);
      same = k->marks[i].local == w[i]->local_tick && k->marks[i].grant == grant;
   }
   return same;
}

/* Parks console c on its cothread in an advance not yet granted */
static void link_sched_park(link_sched_t *s, unsigned c,
      struct retro_link_wait *const *w, unsigned n, enum link_sched_state state)
{
   struct link_sched_console *k = &s->consoles[c];
   k->waits   = w;
   k->count   = n;
   k->changes = link_bus_changes(s->bus, c);
   link_sched_switch_out(s, c, state);
   s->consoles[c].waits = NULL;
   s->consoles[c].count = 0;
}

/* publish; if not grantable, park until it is or until a release. At the
 * limit of advances in a row without progress, park until the console's
 * buses change. Both parks come before the grant, so a console saved there
 * still has its reports pending. */
static void link_sched_advance(link_sched_t *s, unsigned c,
      struct retro_link_wait *const *w, unsigned n)
{
   struct link_sched_console *k = &s->consoles[c];
   bool own                     = s->running == (int)c; /* on its cothread, so it may park */
   bool same                    = false;
   link_bus_publish(s->bus, c, w, n);
   if (own && !link_bus_grantable(s->bus, c, w, n))
   {
      s->stats.parks++;
      link_sched_park(s, c, w, n, LINK_SCHED_PARKED);
   }
   if (     own && (same = link_sched_same(s, c, w, n))
         && ++k->spins >= LINK_SCHED_SPIN_LIMIT && !link_bus_released(s->bus))
   {
      k->spins = 0;
      s->stats.spin_parks++;
      link_sched_park(s, c, w, n, LINK_SCHED_STALLED);
   }
   link_bus_grant(s->bus, c, w, n);
   if (own && !same)
   {
      k->spins    = 0;
      k->activity = link_bus_activity(s->bus, c);
      k->marked   = link_sched_mark_all(k, w, n);
   }
}

static retro_link_port_t *RETRO_CALLCONV link_sched_attach(unsigned port,
      const char *protocol_id, uint64_t clock_rate)
{
   link_sched_t *s;
   unsigned c;
   if (!link_sched_caller(&s, &c, NULL))
      return NULL;
   return link_bus_attach(s->bus, c, port, protocol_id, clock_rate);
}

static void RETRO_CALLCONV link_sched_detach(retro_link_port_t *handle)
{
   link_sched_t *s;
   unsigned c;
   if (link_sched_caller(&s, &c, handle))
      link_bus_detach(s->bus, c, handle);
}

static int RETRO_CALLCONV link_sched_peers(retro_link_port_t *handle, unsigned *count)
{
   link_sched_t *s;
   unsigned c;
   if (link_sched_caller(&s, &c, handle))
      return link_bus_peers(s->bus, c, handle, count);
   if (count)
      *count = 0;
   return -1;
}

static bool RETRO_CALLCONV link_sched_send(retro_link_port_t *handle, uint64_t tick,
      unsigned to, const void *buf, size_t len)
{
   link_sched_t *s;
   unsigned c;
   if (!link_sched_caller(&s, &c, handle))
      return false;
   return link_bus_send(s->bus, c, handle, tick, to, buf, len);
}

static bool RETRO_CALLCONV link_sched_recv(retro_link_port_t *handle, uint64_t *tick,
      unsigned *from, void *buf, size_t *len)
{
   link_sched_t *s;
   unsigned c;
   if (link_sched_caller(&s, &c, handle))
      return link_bus_recv(s->bus, c, handle, tick, from, buf, len);
   if (len)
      *len = 0;
   return false;
}

static const void *RETRO_CALLCONV link_sched_peek(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, size_t *len)
{
   link_sched_t *s;
   unsigned c;
   if (link_sched_caller(&s, &c, handle))
      return link_bus_peek(s->bus, c, handle, tick, from, len);
   if (len)
      *len = 0;
   return NULL;
}

static void RETRO_CALLCONV link_sched_advance_multi(struct retro_link_wait *const *waits,
      unsigned count)
{
   link_sched_t *s;
   unsigned c, i;
   if (link_sched_caller(&s, &c, count ? waits[0]->handle : NULL))
   {
      link_sched_advance(s, c, waits, count);
      return;
   }
   for (i = 0; i < count; i++)
   {
      waits[i]->grant      = RETRO_LINK_UNBOUNDED;
      waits[i]->wake_flags = waits[i]->wake_flags != RETRO_LINK_WAKE_NONE
         ? RETRO_LINK_WAKE_DETACHED : RETRO_LINK_WAKE_NONE;
   }
}

static uint64_t RETRO_CALLCONV link_sched_advance_one(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   struct retro_link_wait w;
   struct retro_link_wait *list = &w;
   w.handle       = handle;
   w.local_tick   = local_tick;
   w.safe_tick    = safe_tick;
   w.request_tick = request_tick;
   w.grant        = 0;
   w.wake_flags   = wake_flags ? LINK_SCHED_ASK : RETRO_LINK_WAKE_NONE;
   link_sched_advance_multi(&list, 1);
   if (wake_flags)
      *wake_flags = w.wake_flags;
   return w.grant;
}

/* Each console's cothread, for the scheduler's life */
static void link_sched_entry(void)
{
   link_sched_t *s = link_sched_get_active();
   unsigned c      = (unsigned)s->running;
   for (;;)
   {
      s->consoles[c].run(s->consoles[c].user);
      link_sched_switch_out(s, c, LINK_SCHED_DONE);
   }
}

static void link_sched_resume(link_sched_t *s, unsigned c)
{
   s->consoles[c].state = LINK_SCHED_RUNNING;
   s->consoles[c].ready = false;
   s->running           = (int)c;
   s->last_ran          = (int)c;
   s->stats.switches++;
   if (s->resume)
      s->resume(s->consoles[c].user);
   co_switch(s->consoles[c].thread);
   s->running = -1;
}

/* Tests a parked console again once its buses have changed */
static void link_sched_retest(link_sched_t *s, unsigned c)
{
   struct link_sched_console *k = &s->consoles[c];
   uint64_t changes;
   if (!link_sched_waiting(k) || k->ready)
      return;
   changes = link_bus_changes(s->bus, c);
   if (changes == k->changes)
      return;
   k->changes = changes;
   k->ready   = k->state == LINK_SCHED_STALLED
      || link_bus_grantable(s->bus, c, k->waits, k->count);
}

static bool link_sched_any_waiting(const link_sched_t *s)
{
   unsigned c;
   for (c = 0; c < s->count; c++)
      if (link_sched_waiting(&s->consoles[c]))
         return true;
   return false;
}

static bool link_sched_can_run(const struct link_sched_console *k, bool released)
{
   return k->state == LINK_SCHED_UNSTARTED
      || (link_sched_waiting(k) && (k->ready || released));
}

static int link_sched_pick_next(link_sched_t *s)
{
   unsigned c, n = 0;
   int lowest    = -1, highest = -1;
   bool released = link_bus_released(s->bus);
   for (c = 0; c < s->count; c++)
   {
      link_sched_retest(s, c);
      if (!link_sched_can_run(&s->consoles[c], released))
         continue;
      if (lowest < 0)
         lowest = (int)c;
      highest = (int)c;
      n++;
   }
   /* After a release every parked console runs in console order */
   if (!n || released || s->pick == LINK_SCHED_PICK_LOWEST)
      return lowest;
   if (s->pick == LINK_SCHED_PICK_REVERSED)
      return highest;
   s->rng ^= s->rng << 13;
   s->rng ^= s->rng >> 17;
   s->rng ^= s->rng << 5;
   n       = (unsigned)(s->rng % n);
   for (c = 0; ; c++)
      if (link_sched_can_run(&s->consoles[c], released) && !n--)
         return (int)c;
}

static void link_sched_record(link_sched_t *s, unsigned c, struct link_sched_stuck *out)
{
   const struct link_sched_console *k = &s->consoles[c];
   struct link_bus_blocker by;
   out->console = c;
   if (link_bus_blocked_by(s->bus, c, k->waits, k->count, &by))
   {
      out->port          = by.port;
      out->local_tick    = k->waits[by.entry]->local_tick;
      out->request_tick  = by.request;
      out->bound         = by.bound;
      out->bound_console = by.peer_console;
      out->bound_port    = by.peer_port;
      out->edge_unknown  = by.edge_unknown;
      return;
   }
   /* Parked for no progress: nothing but itself holds it */
   out->port          = UINT_MAX;
   out->local_tick    = k->count ? k->waits[0]->local_tick : 0;
   out->request_tick  = k->count ? k->waits[0]->request_tick : 0;
   out->bound         = 0;
   if (k->count)
      link_bus_preview(s->bus, c, k->waits, 1, &out->bound);
   out->bound_console = c;
   out->bound_port    = UINT_MAX;
   out->edge_unknown  = false;
}

/* Nothing can run while a console is parked: record each parked console,
 * then release the bus so every advance returns at once */
static void link_sched_release(link_sched_t *s)
{
   unsigned c;
   s->foreign_console = -1;
   s->stuck_count     = 0;
   for (c = 0; c < s->count; c++)
      if (link_sched_waiting(&s->consoles[c]))
         link_sched_record(s, c, &s->stuck[s->stuck_count++]);
   link_bus_release(s->bus);
}

/* Nothing can run: a parked console the bus would grant now is ready */
static bool link_sched_freed(link_sched_t *s)
{
   unsigned c;
   bool any = false;
   for (c = 0; c < s->count; c++)
   {
      struct link_sched_console *k = &s->consoles[c];
      if (     k->state == LINK_SCHED_PARKED && !k->ready
            && link_bus_grantable(s->bus, c, k->waits, k->count))
         k->ready = any = true;
   }
   return any;
}

/* A parked console's chain of blockers ends at a console standing at its
 * target, whose next frame would free it; not at a parked console (a
 * cycle, or one parked for no progress), nor at one whose last frame did
 * not give the edge tick waited on */
static bool link_sched_on_target(const link_sched_t *s, unsigned c)
{
   unsigned i;
   for (i = 0; i < s->count; i++)
   {
      const struct link_sched_console *k = &s->consoles[c];
      const struct link_sched_console *q;
      struct link_bus_blocker by;
      if (     k->state != LINK_SCHED_PARKED
            || !link_bus_blocked_by(s->bus, c, k->waits, k->count, &by))
         return false;
      q = &s->consoles[by.peer_console];
      if (!link_sched_waiting(q))
         return !by.edge_unknown || !q->skipped;
      c = by.peer_console;
   }
   return false;
}

static bool link_sched_stalled(const link_sched_t *s)
{
   unsigned c;
   for (c = 0; c < s->count; c++)
      if (link_sched_waiting(&s->consoles[c]) && link_sched_on_target(s, c))
         return false;
   return true;
}

/* A console a load left inside an advance resumes that frame */
static void link_sched_start(link_sched_t *s, unsigned c)
{
   struct link_sched_console *k = &s->consoles[c];
   if (link_bus_resume_pending(s->bus, c))
      link_bus_frame_resume(s->bus, c);
   else
      link_bus_frame_start(s->bus, c);
   k->state  = LINK_SCHED_UNSTARTED;
   k->spins  = 0;
   k->marked = false;
}

/* On the main context once console c's retro_run has returned */
static void link_sched_close(link_sched_t *s, unsigned c)
{
   struct link_bus_counts before, after;
   link_bus_get_counts(s->bus, &before);
   link_bus_frame_end(s->bus, c);
   link_bus_get_counts(s->bus, &after);
   s->consoles[c].skipped = after.skipped_publish != before.skipped_publish;
}

/* Console c's frame ends and, below its target, the next starts unless this
 * run released */
static void link_sched_finish(link_sched_t *s, unsigned c, bool released)
{
   struct link_sched_console *k = &s->consoles[c];
   link_sched_close(s, c);
   k->frames++;
   if (s->done)
      s->done(k->user);
   if (!released && k->frames < k->target && !link_bus_is_held(s->bus, c))
      link_sched_start(s, c);
}

/* Runs to each console's target */
#ifdef LINK_SCHED_THREADS
/* A refused call's release, naming its port's console, else the one
 * whose code ran last */
static bool link_sched_take_foreign(link_sched_t *s)
{
   retro_link_port_t *h = (retro_link_port_t*)
      retro_atomic_exchange_ptr(&s->foreign_port, NULL);
   int k;
   if (link_bus_released(s->bus))
      return false;
   link_sched_release(s);
   k                  = link_bus_port_console(s->bus, h);
   s->foreign_console = k >= 0 ? k : s->last_ran;
   return true;
}
#endif

static enum link_sched_frame link_sched_go(link_sched_t *s)
{
   unsigned c;
   int next;
   bool released     = false, waiting = false;
   link_sched_t *was = link_sched_get_active();
   s->framing        = true;
   s->main           = co_active();
   link_sched_activate(s);
   for (c = 0; c < s->count; c++)
   {
      struct link_sched_console *k = &s->consoles[c];
      if (     k->state == LINK_SCHED_DONE && k->frames < k->target
            && !link_bus_is_held(s->bus, c))
         link_sched_start(s, c);
   }
   for (;;)
   {
#ifdef LINK_SCHED_THREADS
      if (     retro_atomic_load_acquire_int(&s->foreign)
            && retro_atomic_exchange_int(&s->foreign, 0)
            && link_sched_take_foreign(s))
         released = true;
#endif
      if ((next = link_sched_pick_next(s)) >= 0)
      {
         link_sched_resume(s, (unsigned)next);
         if (s->consoles[next].state == LINK_SCHED_DONE)
            link_sched_finish(s, (unsigned)next, released);
         continue;
      }
      if (!link_sched_any_waiting(s))
         break;
      if (link_sched_freed(s))
         continue;
      if (!link_sched_stalled(s))
      {
         waiting = true;
         break;
      }
      link_sched_release(s);
      released = true;
   }
   link_bus_step_end(s->bus);
   s->stats.frames++;
   s->framing = false;
   link_sched_set_active(was);
   if (released)
      return LINK_SCHED_FRAME_RELEASED;
   return waiting ? LINK_SCHED_FRAME_WAITING : LINK_SCHED_FRAME_DONE;
}

link_sched_t *link_sched_new(link_bus_t *bus)
{
   link_sched_t *s;
   if (!bus || !(s = (link_sched_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->bus             = bus;
   s->running         = -1;
   s->entered         = -1;
   s->last_ran        = -1;
   s->foreign_console = -1;
   s->pick            = LINK_SCHED_PICK_LOWEST;
   s->rng             = (uint32_t)LINK_SCHED_SEED;
#ifdef LINK_SCHED_THREADS
   retro_atomic_size_init(&s->home, 0);
   retro_atomic_size_init(&s->foreign_calls, 0);
   retro_atomic_int_init(&s->foreign, 0);
   retro_atomic_ptr_init(&s->foreign_port, NULL);
#endif
   return s;
}

void link_sched_free(link_sched_t *s)
{
   unsigned c;
   if (!s)
      return;
   for (c = 0; c < s->count; c++)
   {
      link_cothread_delete(s->consoles[c].thread, s->consoles[c].stack,
            s->consoles[c].stack_len);
      free(s->consoles[c].marks);
   }
   free(s->consoles);
   free(s->stuck);
   if (link_sched_get_active() == s)
      link_sched_set_active(NULL);
#ifdef LINK_SCHED_THREADS
   if ((link_sched_t*)retro_atomic_load_acquire_ptr(&link_sched_last) == s)
      retro_atomic_store_release_ptr(&link_sched_last, NULL);
#endif
   free(s);
}

/* A thread's stack where none is asked for: the executable's reserve on
 * Windows, which is what its main thread has, else 8 MiB */
static size_t link_cothread_default_stack(void)
{
#if defined(_WIN32) && !defined(_XBOX)
   const unsigned char *image = (const unsigned char*)GetModuleHandleA(NULL);
   if (image)
   {
      const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER*)image;
      const IMAGE_NT_HEADERS *nt  = (const IMAGE_NT_HEADERS*)
         (image + dos->e_lfanew);
      if (     dos->e_magic == IMAGE_DOS_SIGNATURE
            && nt->Signature == IMAGE_NT_SIGNATURE
            && nt->OptionalHeader.SizeOfStackReserve)
         return (size_t)nt->OptionalHeader.SizeOfStackReserve;
   }
   return LINK_SCHED_DEFAULT_STACK;
#else
   return 8 * 1024 * 1024;
#endif
}

cothread_t link_cothread_create(size_t stack_size, void (*entry)(void),
      void **stack, size_t *stack_len)
{
   size_t page = mempagesize();
   cothread_t thread;
   unsigned char *base;

   *stack     = NULL;
   *stack_len = 0;
   if (!stack_size)
      stack_size = page ? link_cothread_default_stack()
                        : LINK_SCHED_DEFAULT_STACK;
   if (stack_size > UINT_MAX)
      return NULL;
   if (page)
   {
      size_t len = (stack_size + page - 1) & ~(page - 1);
      /* the guard: the lowest page, reserved and never committed */
      if (     len <= UINT_MAX && len + page > len
            && (base = (unsigned char*)memreserve_stack(len + page)))
      {
         if (     memcommit(base + page, len)
               && (thread = co_derive(base + page, (unsigned)len, entry)))
         {
            *stack     = base;
            *stack_len = len + page;
            return thread;
         }
         memrelease(base, len + page);
      }
   }
   return co_create((unsigned)stack_size, entry);
}

void link_cothread_delete(cothread_t thread, void *stack, size_t stack_len)
{
   if (stack)
      memrelease(stack, stack_len);
   else if (thread)
      co_delete(thread);
}

int link_sched_add(link_sched_t *s, link_sched_run_t run, void *user, size_t stack_size)
{
   struct link_sched_console *consoles, *k;
   struct link_sched_stuck *stuck;
   if (!s || !run || s->framing || s->count >= INT_MAX)
      return -1;
   if (stack_size > UINT_MAX)
      return -1;
   if (!(consoles = (struct link_sched_console*)realloc(s->consoles,
               (s->count + 1) * sizeof(*consoles))))
      return -1;
   s->consoles = consoles;
   if (!(stuck = (struct link_sched_stuck*)realloc(s->stuck,
               (s->count + 1) * sizeof(*stuck))))
      return -1;
   s->stuck = stuck;
   k        = &consoles[s->count];
   memset(k, 0, sizeof(*k));
   if (!(k->thread = link_cothread_create(stack_size, link_sched_entry,
               &k->stack, &k->stack_len)))
      return -1;
   k->run   = run;
   k->user  = user;
   k->state = LINK_SCHED_DONE;
   return (int)s->count++;
}

/* murmur3's fmix32: xorshift32's first outputs from a small seed are
 * multiples of it, so the first pick would hardly vary */
static uint32_t link_sched_mix(uint32_t x)
{
   x ^= x >> 16;
   x  = (uint32_t)(x * 0x85EBCA6BUL);
   x ^= x >> 13;
   x  = (uint32_t)(x * 0xC2B2AE35UL);
   x ^= x >> 16;
   return x;
}

void link_sched_set_pick(link_sched_t *s, enum link_sched_pick pick, uint32_t seed)
{
   if (!s)
      return;
   s->pick = pick;
   s->rng  = seed ? link_sched_mix(seed) : (uint32_t)LINK_SCHED_SEED;
}

bool link_sched_environment(link_sched_t *s, void *data)
{
   struct retro_link_interface *link = (struct retro_link_interface*)data;
   int c                             = link_sched_console(s);
   if (!link || !link->interface_version || c < 0)
      return false;
   if (!link_bus_set_ports(s->bus, (unsigned)c, link->ports))
      return false;
   link_bus_set_flags(s->bus, (unsigned)c, link->flags);
   if (link->interface_version > RETRO_LINK_INTERFACE_VERSION)
      link->interface_version = RETRO_LINK_INTERFACE_VERSION;
   link->attach        = link_sched_attach;
   link->detach        = link_sched_detach;
   link->peers         = link_sched_peers;
   link->send_msg      = link_sched_send;
   link->recv_msg      = link_sched_recv;
   link->advance       = link_sched_advance_one;
   link->advance_multi = link_sched_advance_multi;
   link->peek          = link_sched_peek;
   return true;
}

void link_sched_enter(link_sched_t *s, unsigned console)
{
   if (!s || console >= s->count)
      return;
   s->entered  = (int)console;
   s->last_ran = (int)console;
   link_sched_activate(s);
   if (s->resume)
      s->resume(s->consoles[console].user);
}

void link_sched_leave(link_sched_t *s)
{
   if (!s)
      return;
   s->entered = -1;
   if (!s->framing && link_sched_get_active() == s)
      link_sched_set_active(NULL);
}

int link_sched_console(const link_sched_t *s)
{
   if (!s)
      return -1;
   return s->running >= 0 ? s->running : s->entered;
}

enum link_sched_frame link_sched_run(link_sched_t *s, const uint64_t *targets)
{
   unsigned c;
   if (!s || !targets || s->framing)
      return LINK_SCHED_FRAME_DONE;
   for (c = 0; c < s->count; c++)
      s->consoles[c].target = targets[c];
   return link_sched_go(s);
}

enum link_sched_frame link_sched_run_frame(link_sched_t *s)
{
   unsigned c;
   if (!s || s->framing)
      return LINK_SCHED_FRAME_DONE;
   link_bus_journal_reset(s->bus);
   for (c = 0; c < s->count; c++)
      s->consoles[c].target = s->consoles[c].frames + 1;
   return link_sched_go(s);
}

uint64_t link_sched_frames(const link_sched_t *s, unsigned console)
{
   if (!s || console >= s->count)
      return 0;
   return s->consoles[console].frames;
}

bool link_sched_in_frame(const link_sched_t *s, unsigned console)
{
   return s && console < s->count && (s->consoles[console].state != LINK_SCHED_DONE
         || link_bus_resume_pending(s->bus, console));
}

void link_sched_set_done(link_sched_t *s, link_sched_done_t done)
{
   if (s)
      s->done = done;
}

void link_sched_set_resume(link_sched_t *s, link_sched_resume_t resume)
{
   if (s)
      s->resume = resume;
}

/* Edge j of a console whose edge 0 is the instant at, as ticks of rate,
 * stands before the instant end, as ticks of end_rate */
static bool link_sched_short(uint64_t at, uint64_t span, uint64_t rate, uint64_t j,
      uint64_t end, uint64_t end_rate)
{
   if (j && span > (~(uint64_t)0 - at) / j)
      return false;
   return link_bus_instant_before(at + j * span, rate, end, end_rate);
}

/* The first j whose edge stands at or after end */
static uint64_t link_sched_edges_to(uint64_t at, uint64_t span, uint64_t rate,
      uint64_t end, uint64_t end_rate)
{
   uint64_t lo = 0, hi = 1;
   if (!link_sched_short(at, span, rate, 0, end, end_rate))
      return 0;
   while (link_sched_short(at, span, rate, hi, end, end_rate))
   {
      lo = hi;
      if (hi > (~(uint64_t)0 >> 1))
         return hi;
      hi <<= 1;
   }
   while (hi - lo > 1)
   {
      uint64_t mid = lo + (hi - lo) / 2;
      if (link_sched_short(at, span, rate, mid, end, end_rate))
         lo = mid;
      else
         hi = mid;
   }
   return hi;
}

void link_sched_targets_to(const link_sched_t *s, unsigned ref, uint64_t *targets)
{
   uint64_t end = 0, span = 0, rate = 1;
   unsigned c;
   if (!s || !targets)
      return;
   /* ref's next edge */
   if (     ref < s->count && link_bus_console_edge(s->bus, ref, &end, &span, &rate)
         && span && end <= ~(uint64_t)0 - span)
      end += span;
   else
      span = 0;
   for (c = 0; c < s->count; c++)
   {
      uint64_t at, c_span, c_rate;
      const struct link_sched_console *k = &s->consoles[c];
      if (link_bus_is_held(s->bus, c))
         targets[c] = k->frames;
      else if (  c == ref || !span
              || !link_bus_console_edge(s->bus, c, &at, &c_span, &c_rate) || !c_span)
         targets[c] = k->frames + 1;
      else
         targets[c] = k->frames + link_sched_edges_to(at, c_span, c_rate, end, rate);
   }
}

void link_sched_abandon(link_sched_t *s)
{
   unsigned c;
   int next;
   link_sched_t *was;
   if (!s || s->framing)
      return;
   was        = link_sched_get_active();
   s->framing = true;
   s->main    = co_active();
   link_sched_activate(s);
   link_bus_release(s->bus);
   s->foreign_console = -1;
   for (c = 0; c < s->count; c++)
      if (link_bus_resume_pending(s->bus, c))
         link_sched_start(s, c);
   /* Released, every advance returns at once and each core ends its frame */
   while ((next = link_sched_pick_next(s)) >= 0)
   {
      link_sched_resume(s, (unsigned)next);
      if (s->consoles[next].state == LINK_SCHED_DONE)
         link_sched_close(s, (unsigned)next);
   }
   link_bus_step_end(s->bus);
   s->framing = false;
   link_sched_set_active(was);
}

unsigned link_sched_stuck_report(const link_sched_t *s, struct link_sched_stuck *out, unsigned cap)
{
   unsigned i;
   if (!s)
      return 0;
   for (i = 0; out && i < cap && i < s->stuck_count; i++)
      out[i] = s->stuck[i];
   return s->stuck_count;
}

void link_sched_get_stats(const link_sched_t *s, struct link_sched_stats *out)
{
   if (!out)
      return;
   if (s)
   {
      *out = s->stats;
#ifdef LINK_SCHED_THREADS
      out->foreign_calls = retro_atomic_load_acquire_size(
            (retro_atomic_size_t*)&s->foreign_calls);
#endif
   }
   else
      memset(out, 0, sizeof(*out));
}

int link_sched_foreign_console(const link_sched_t *s)
{
   return s ? s->foreign_console : -1;
}
