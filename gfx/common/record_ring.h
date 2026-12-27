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


#ifndef __RECORD_RING_H
#define __RECORD_RING_H

#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

/* Which copy of a frame a GPU recording reads next. A driver copies each
 * frame it shows into a slot and reads it once the GPU is through, some
 * frames later: every read has the next one, none left out and none given
 * twice. A read with no frame shown since the last gives the last one
 * again; of several shown between two reads the last one counts. */

#define RECORD_RING_SLOTS 8
/* This many reads behind, the driver waits for the GPU instead: more
 * would be frames the recording's end cuts off */
#define RECORD_RING_FULL  6
/* As many may be lent to a recorder that takes each in turn: with more,
 * a full ring would have no slot for the next frame */
#define RECORD_RING_LENT (RECORD_RING_SLOTS - RECORD_RING_FULL)

typedef struct
{
   unsigned order[RECORD_RING_SLOTS];
   unsigned reads[RECORD_RING_SLOTS];  /* yet to be made of each */
   unsigned next_order;
   unsigned behind;                    /* all of the reads */
   int newest;                         /* -1 for none */
   bool shown;                         /* a frame, since the last read */
} record_ring_t;

static INLINE void record_ring_reset(record_ring_t *ring)
{
   memset(ring, 0, sizeof(*ring));
   ring->newest = -1;
}

/* The slot for the frame now shown, or -1. @busy has a bit for each the
 * GPU may be writing yet, @made for each that has its memory. */
static INLINE int record_ring_slot(const record_ring_t *ring,
      unsigned busy, unsigned made)
{
   int i;
   int slot = -1;
   if (ring->shown && !(busy & (1u << ring->newest)))
      return ring->newest;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (ring->reads[i] || i == ring->newest || (busy & (1u << i)))
         continue;
      if (made & (1u << i))
         return i;
      if (slot < 0)
         slot = i;
   }
   return slot;
}

/* @slot has it */
static INLINE void record_ring_shown(record_ring_t *ring, int slot)
{
   if (ring->shown)
   {
      if (slot == ring->newest)
         return;
      /* Not read yet: this one is shown in its place */
      ring->order[slot]         = ring->order[ring->newest];
      ring->reads[slot]         = ring->reads[ring->newest];
      ring->reads[ring->newest] = 0;
   }
   else
   {
      ring->order[slot]         = ring->next_order++;
      ring->reads[slot]         = 1;
      ring->behind++;
      ring->shown               = true;
   }
   ring->newest                 = slot;
}

/* The slot to read, once for each read, or -1 before the first frame.
 * record_ring_read() follows if it could be. */
static INLINE int record_ring_next(record_ring_t *ring)
{
   int i;
   int slot = -1;
   if (ring->newest < 0)
      return -1;
   if (!ring->shown)
   {
      ring->reads[ring->newest]++;
      ring->behind++;
   }
   ring->shown = false;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (     ring->reads[i]
            && (  slot < 0
               || (int)(ring->order[i] - ring->order[slot]) < 0))
         slot = i;
   return slot;
}

static INLINE void record_ring_read(record_ring_t *ring, int slot)
{
   ring->reads[slot]--;
   ring->behind--;
}

/* The newest slot yet to be read, but for those in @not_there, or -1:
 * for the threaded reader, that does not go by turns */
static INLINE int record_ring_newest(const record_ring_t *ring,
      unsigned not_there)
{
   int i;
   int slot = -1;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (     ring->reads[i] && !(not_there & (1u << i))
            && (  slot < 0
               || (int)(ring->order[i] - ring->order[slot]) > 0))
         slot = i;
   return slot;
}

/* @slot read, and those before it let go */
static INLINE void record_ring_skip(record_ring_t *ring, int slot)
{
   int i;
   unsigned order = ring->order[slot];
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (ring->reads[i] && (int)(ring->order[i] - order) <= 0)
      {
         ring->behind   -= ring->reads[i];
         ring->reads[i]  = 0;
      }
}

#endif
