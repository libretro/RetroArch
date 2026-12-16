/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (link_sched.h).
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

#ifndef __LIBRETRO_SDK_LINK_SCHED_H
#define __LIBRETRO_SDK_LINK_SCHED_H

#include <libco.h>
#include <link/link_bus.h>

RETRO_BEGIN_DECLS

/* Runs the consoles of a link bus session on one OS thread, each on a libco
 * cothread of its own for the scheduler's life, and serves the link
 * interface over the bus. Each console runs to a frame target of its own.
 * An advance that cannot be granted yet parks its console and another
 * console runs; when none can, the run returns LINK_SCHED_FRAME_WAITING if
 * one is parked on a console standing at its target, or else releases the
 * bus. A link call from another thread is refused, answered as for a port
 * not attached, counted, and the bus released at the next switch, or with
 * no scheduler active at the next run of the one last made active (with
 * HAVE_THREADS and RETRO_ATOMIC_HAS_PTR, not on PS2 or PSP). No clock,
 * lock, thread or wait. */

/* A cothread's stack where none is asked for and the platform cannot
 * reserve memory; where it can, the stack is a thread's default (8 MiB,
 * on Windows the executable's own reserve) */
#define LINK_SCHED_DEFAULT_STACK 1048576
#define LINK_SCHED_SPIN_LIMIT    1024

typedef struct link_sched link_sched_t;
typedef void (*link_sched_run_t)(void *user);     /* calls the console's retro_run */

enum link_sched_pick
{
   LINK_SCHED_PICK_LOWEST = 0,
   LINK_SCHED_PICK_REVERSED,
   LINK_SCHED_PICK_SHUFFLED
};

enum link_sched_frame
{
   LINK_SCHED_FRAME_DONE = 0,
   LINK_SCHED_FRAME_RELEASED,
   LINK_SCHED_FRAME_WAITING  /* a console is parked on one standing at its target */
};

typedef void (*link_sched_done_t)(void *user);    /* after a console's frame ends, on the main context */
typedef void (*link_sched_resume_t)(void *user);  /* before a console's code runs, on the main context */

/* One parked console at a release, from link_bus_blocked_by. A console
 * parked for making no progress is its own bound_console, with port and
 * bound_port ~0u and the ticks of its first entry, the grant as bound. */
struct link_sched_stuck
{
   unsigned console, port;
   uint64_t local_tick, request_tick, bound;
   unsigned bound_console, bound_port;
   bool     edge_unknown;
};

struct link_sched_stats
{
   uint64_t switches, parks, spin_parks;
   uint64_t frames;        /* runs, not frames finished */
   uint64_t foreign_calls; /* refused for coming from another thread */
};

link_sched_t *link_sched_new(link_bus_t *bus);
void link_sched_free(link_sched_t *s);                      /* only after every core's retro_deinit: no core thread may still make a link call */
/* A cothread on a stack of stack_size bytes (0: a thread's default)
 * with an inaccessible page below it, so an overflow faults rather than
 * writing over the heap, where the platform can reserve memory and the
 * libco backend take it; else co_create's. What link_cothread_delete
 * is given back goes in *stack and *stack_len (NULL and 0 for
 * co_create's). NULL on failure. */
cothread_t link_cothread_create(size_t stack_size, void (*entry)(void),
      void **stack, size_t *stack_len);
void link_cothread_delete(cothread_t thread, void *stack, size_t stack_len);

int link_sched_add(link_sched_t *s, link_sched_run_t run, void *user, size_t stack_size); /* console number or -1; 0 = default stack */
void link_sched_set_pick(link_sched_t *s, enum link_sched_pick pick, uint32_t seed);
bool link_sched_environment(link_sched_t *s, void *data);   /* RETRO_ENVIRONMENT_GET_LINK_INTERFACE */
void link_sched_enter(link_sched_t *s, unsigned console);    /* around every other entry-point call; a parked console's entry point makes no link call */
void link_sched_leave(link_sched_t *s);
int link_sched_console(const link_sched_t *s);              /* the calling console, or -1 */
/* Runs every console not held until it has finished targets[c] frames or
 * is parked. A console at an edge below its target starts its next frame
 * at once, or resumes the frame a load left it inside. After a release the
 * run finishes each frame in progress and starts no new one. */
enum link_sched_frame link_sched_run(link_sched_t *s, const uint64_t *targets);
enum link_sched_frame link_sched_run_frame(link_sched_t *s); /* the journal started over, then every target one frame on */
uint64_t link_sched_frames(const link_sched_t *s, unsigned console); /* frames finished since link_sched_add */
bool link_sched_in_frame(const link_sched_t *s, unsigned console);   /* parked or stalled once a run returns, or loaded inside an advance */
void link_sched_set_done(link_sched_t *s, link_sched_done_t done);
void link_sched_set_resume(link_sched_t *s, link_sched_resume_t resume);   /* NULL: none */
/* Targets for one frame of console ref: for each other console not held,
 * its frame count at its first edge at or after ref's next edge; one frame
 * on where the bus cannot place a console or knows no span */
void link_sched_targets_to(const link_sched_t *s, unsigned ref, uint64_t *targets);
/* Releases the bus and finishes every frame in progress, one a load left
 * to resume included, counting none and calling no done hook, ahead of a
 * load; the bus stays released until one */
void link_sched_abandon(link_sched_t *s);
unsigned link_sched_stuck_report(const link_sched_t *s, struct link_sched_stuck *out, unsigned cap); /* returns the total */
void link_sched_get_stats(const link_sched_t *s, struct link_sched_stats *out);
/* After a run that returned LINK_SCHED_FRAME_RELEASED: the console of the
 * first refused call's port, else the console whose code ran last when a
 * refused call released the bus, or -1 */
int link_sched_foreign_console(const link_sched_t *s);

RETRO_END_DECLS

#endif
