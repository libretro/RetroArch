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

#ifndef _COCOA_KEY_STATE_H
#define _COCOA_KEY_STATE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

/* The key state the Cocoa input driver's reads answer from, as it was
 * at the last poll.
 *
 * Key events arrive between run loop iterations, and in-game the poll
 * runs inside the core's frame, after the frontend's hotkey checks.
 * Written as they arrived, a key read live and the poll's list of the
 * bound keys disagreed for a frame after every press and release
 * (issue #20210). So a change is queued as it arrives and applied at
 * the poll, as the other drivers apply theirs.
 *
 * Kept free of Apple types so samples/input/cocoa_key_state can build
 * it on a host. */

#define COCOA_KEY_QUEUE_SIZE 64

typedef struct
{
   uint16_t code[COCOA_KEY_QUEUE_SIZE];
   uint8_t  down[COCOA_KEY_QUEUE_SIZE];
   unsigned head;
   unsigned count;
} cocoa_key_queue_t;

/* A key's change, for the next poll; @code is an index into @state.
 * With the queue full the oldest change is applied now. */
static INLINE void cocoa_key_queue_push(cocoa_key_queue_t *q,
      bool *state, unsigned code, bool down)
{
   unsigned tail;

   if (q->count == COCOA_KEY_QUEUE_SIZE)
   {
      state[q->code[q->head]] = q->down[q->head] != 0;
      q->head                 = (q->head + 1) % COCOA_KEY_QUEUE_SIZE;
      q->count--;
   }

   tail          = (q->head + q->count) % COCOA_KEY_QUEUE_SIZE;
   q->code[tail] = (uint16_t)code;
   q->down[tail] = down ? 1 : 0;
   q->count++;
}

/* At the poll: every change since the last, in the order they came. */
static INLINE void cocoa_key_queue_apply(cocoa_key_queue_t *q,
      bool *state)
{
   while (q->count)
   {
      state[q->code[q->head]] = q->down[q->head] != 0;
      q->head                 = (q->head + 1) % COCOA_KEY_QUEUE_SIZE;
      q->count--;
   }
}

static INLINE void cocoa_key_queue_clear(cocoa_key_queue_t *q)
{
   q->head  = 0;
   q->count = 0;
}

#endif
