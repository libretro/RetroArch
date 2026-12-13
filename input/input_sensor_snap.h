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

/* The sensor snapshot the shader backends read each frame, from the
 * video thread: gyro, accelerometer and rest, nine floats to a slot.
 *
 * Three slots - the poll fills one, the reader reads one, the newest
 * waits in the middle - handed over by an exchange of @middle, so
 * neither side ever waits or copies and a read never mixes two
 * publications. One writer and one reader. A header of its own so that
 * a test can drive the very same code.
 *
 * The indices are kept so that the zeroed state is a valid one: the
 * middle slot is the stored value ^ 1, the reader's ^ 2. */

#ifndef __INPUT_SENSOR_SNAP_H
#define __INPUT_SENSOR_SNAP_H

#include <stdint.h>
#include <retro_inline.h>
#include <retro_atomic.h>

#define INPUT_SENSOR_SNAP_FRESH 4

/* Where each vec3 lies in a slot */
#define INPUT_SENSOR_SNAP_GYRO  0
#define INPUT_SENSOR_SNAP_ACCEL 3
#define INPUT_SENSOR_SNAP_REST  6

typedef struct input_sensor_snap
{
   float slot[3][9];
   retro_atomic_int_t middle;
   uint64_t read_frame;  /* the reader's: frame + 1 it last took for */
   uint8_t write;        /* the writer's */
   uint8_t read;         /* the reader's */
   unsigned published;   /* the writer's: how many */
} input_sensor_snap_t;

/* The writer's slot, lent until input_sensor_snap_commit(). */
static INLINE float *input_sensor_snap_lend(input_sensor_snap_t *s)
{
   return s->slot[s->write];
}

/* The lent slot becomes the newest. */
static INLINE void input_sensor_snap_commit(input_sensor_snap_t *s)
{
   unsigned w = s->write;
   s->write   = (uint8_t)(((unsigned)retro_atomic_exchange_int(&s->middle,
               (int)((w ^ 1u) | INPUT_SENSOR_SNAP_FRESH)) & 3u) ^ 1u);
   s->published++;
}

/* The newest published, taken in exchange for the slot last borrowed
 * and lent to the reader until its next borrow. */
static INLINE const float *input_sensor_snap_borrow(input_sensor_snap_t *s)
{
   unsigned r = s->read ^ 2u;
   if (retro_atomic_load_acquire_int(&s->middle) & INPUT_SENSOR_SNAP_FRESH)
   {
      r       = ((unsigned)retro_atomic_exchange_int(&s->middle,
               (int)(r ^ 1u)) & 3u) ^ 1u;
      s->read = (uint8_t)(r ^ 2u);
   }
   return s->slot[r];
}

/* As input_sensor_snap_borrow(), but every borrow within @frame gives
 * the slot its first took, lent until a borrow for another frame. */
static INLINE const float *input_sensor_snap_borrow_frame(
      input_sensor_snap_t *s, uint64_t frame)
{
   if (s->read_frame == frame + 1)
      return s->slot[s->read ^ 2u];
   s->read_frame = frame + 1;
   return input_sensor_snap_borrow(s);
}

#endif
