/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Alfred Agrell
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

#ifndef __STATE_MANAGER_H
#define __STATE_MANAGER_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>

#include "dynamic.h"

RETRO_BEGIN_DECLS

enum state_manager_rewind_st_flags
{
   STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED     = (1 << 0),
   STATE_MGR_REWIND_ST_FLAG_INIT_ATTEMPTED        = (1 << 1),
   STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_CHECKED    = (1 << 2),
   STATE_MGR_REWIND_ST_FLAG_HOTKEY_WAS_PRESSED    = (1 << 3),
   /* A load wants the buffer: it is set up on the frame after,
    * before the core runs, rather than inside the load */
   STATE_MGR_REWIND_ST_FLAG_INIT_PENDING          = (1 << 4),
   /* Set by the runloop ahead of the check while the preemptive
    * frames run: the frame's push is left for their save point, where
    * one serialize serves both */
   STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH            = (1 << 5),
   /* A push the check left for state_manager_push_deferred() */
   STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING          = (1 << 6)
};

struct state_manager_pool;

/* Main-thread lease: the pool owns storage until this is released. */
struct state_manager_lease
{
   struct state_manager_pool *pool;
   void *data;
   unsigned slot;
};

/* States the core keeps itself, and releases when it is told to: what it
 * saves is small, and changes from one to the next throughout. They are kept
 * as they are, in place of one and what it takes to get to the others. */
struct state_manager_keeper
{
   /* around a size, a save or a load */
   void (*begin)(void);
   void (*end)(void);
   /* @data: what the core saved */
   void (*release)(const void *data, size_t size);
   unsigned max_states;
};

struct state_manager
{
   struct state_manager_pool *pool;
   /* NULL for states that are the core's whole. Else data has kept_slots
    * of blocksize, a ring with entries of them from kept_first on. */
   const struct state_manager_keeper *keeper;
   unsigned kept_slots;
   unsigned kept_first;
   bool kept_popped;    /* the one behind those is not released yet */
   uint8_t *data;
   /* Reading and writing is done here here. */
   uint8_t *head;
   /* If head comes close to this, discard a frame. */
   uint8_t *tail;

   uint8_t *thisblock;
   uint8_t *nextblock;
#if STRICT_BUF_SIZE
   uint8_t *debugblock;
   size_t debugsize;
#endif

   size_t capacity;
   /* This one is rounded up from reset::blocksize. */
   size_t blocksize;
   /* size_t + (blocksize + 131071) / 131072 *
    * (blocksize + u16 + u16) + u16 + u32 + size_t
    * (yes, the math is a bit ugly). */
   size_t maxcompsize;

   unsigned entries;
   bool thisblock_valid;
   bool thisblock_initialized;
};

typedef struct state_manager state_manager_t;

struct state_manager_rewind_state
{
   /* Rewind support. */
   state_manager_t *state;
   size_t size;
   uint8_t flags;
   /* Cross-thread mirror of FRAME_IS_REVERSED. The flags word is
    * main-thread-only rewind logic; this atomic is what
    * state_manager_frame_is_reversed() reads, because its callers
    * include the video thread (every FrameDirection uniform, per
    * frame) and the task worker (task_save), while the writer is
    * check_rewind on main, per frame. Release-stored wherever the
    * flag bit changes, acquire-loaded by the reader. */
   retro_atomic_int_t frame_reversed_atomic;
   /* The core's state as it is now, where run-ahead saved it: the next
    * push takes that block in place of a serialize. NULL when there is
    * none, or the core moved on: see core_state_changed(). */
   struct state_manager_lease *live;
   /* NULL, or how the core keeps its states: for the next init */
   const struct state_manager_keeper *keeper;
   size_t live_size;
   int live_context;
};

bool state_manager_frame_is_reversed(void);

void state_manager_event_deinit(
      struct state_manager_rewind_state *rewind_st,
      struct retro_core_t *current_core);

void state_manager_event_init(struct state_manager_rewind_state *rewind_st,
      unsigned rewind_buffer_size);

/* Makes the pending push of a state that the core keeps and was asked for
 * before, in @context: @core is what it saved. Returns whether it is rewind's
 * to release now. With NULL there is none, and no push. */
bool state_manager_push_kept(struct state_manager_rewind_state *rewind_st,
      const void *core, size_t core_size, int context);

/* Releases the states that the core keeps. Rewind goes on from empty. */
void state_manager_release_kept(struct state_manager_rewind_state *rewind_st);

/**
 * check_rewind:
 * @pressed              : was rewind key pressed or held?
 *
 * Checks if rewind toggle/hold was being pressed and/or held.
 **/
bool state_manager_check_rewind(
      struct state_manager_rewind_state *rewind_st,
      struct retro_core_t *current_core,
      bool pressed,
      unsigned rewind_granularity, bool is_paused,
      char *s, size_t len, unsigned *time);

/**
 * state_manager_rewind_steps:
 * @rewind_st : the rewind state
 * @count     : how many saved states to step back
 *
 * Steps back @count of the states the rewind buffer holds at once, as
 * holding the rewind hotkey for that many frames does, and restores the
 * one it reaches. A buffer holding fewer goes back to its oldest.
 *
 * Restoring re-enters the core, so only with the core off the stack.
 *
 * Returns: the states stepped back; 0 when rewind is off or the buffer
 * is empty; -1 when the core refused the state reached, the states
 * stepped over being gone from the buffer all the same.
 **/
int state_manager_rewind_steps(
      struct state_manager_rewind_state *rewind_st,
      unsigned count);

/**
 * state_manager_push_deferred:
 * @core      : where the pushed state's core block is copied, or NULL.
 * @core_size : the size @core takes.
 *
 * Makes the push the frame's check left pending, if any. The pushed
 * state's core block is copied into @core when it is @core_size bytes,
 * so a caller saving the same state at the same point needs no second
 * serialize.
 *
 * Returns: true when @core holds the state, false when it does not and
 * the caller serializes for itself.
 **/
bool state_manager_push_deferred(
      struct state_manager_rewind_state *rewind_st,
      void *core, size_t core_size);

/* Configuration-time reserve; caller releases the returned pool reference.
 * Its slots replace the caller's history allocation. NULL declines sharing. */
struct state_manager_pool *state_manager_reserve_leases(
      struct state_manager_rewind_state *rewind_st,
      unsigned count, size_t core_size);
void state_manager_pool_release(struct state_manager_pool *pool);
void state_manager_lease_release(struct state_manager_lease *lease);
/* Acquires writable storage without allocating. Release the old lease first. */
bool state_manager_lease_acquire(struct state_manager_pool *pool,
      struct state_manager_lease *lease, size_t size);
/* Replaces a writable lease with the serialized block when its pool matches;
 * otherwise copies into @core. Failure leaves the writable lease available. */
bool state_manager_push_deferred_lend(
      struct state_manager_rewind_state *rewind_st,
      void *core, size_t core_size, struct state_manager_lease *lease);

/* Room for a core's state in a block a push can take as it is, in place of
 * what @lease held; NULL when there is none. @context: the savestate
 * context the core saves in. */
void *state_manager_live_acquire(
      struct state_manager_rewind_state *rewind_st,
      struct state_manager_lease *lease, size_t core_size, int context);

/* The state saved in @lease is the core's own until core_state_changed() */
void state_manager_live_set(
      struct state_manager_rewind_state *rewind_st,
      struct state_manager_lease *lease, size_t core_size);

RETRO_END_DECLS

#endif
