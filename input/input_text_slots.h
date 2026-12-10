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

/* The text slots: text an IME has committed waits here, as the UTF-16
 * it came in, for the frontend's thread to put it in the line being
 * typed. input_driver.c is its one user; it is a header of its own so
 * that a test can drive the very same code.
 *
 * The key lane carries a keyboard event a slot of 32 bits; a word or a
 * phrase does not fit, and as an event a character it would cost a
 * slot of the lane each - and a phrase longer than the lane would lose
 * its end. So the text goes in one of these, and one event goes through
 * the key lane to say which and how long (INPUT_TEXT_MARK): the text
 * keeps its place among the keys.
 *
 * Many writers, one reader, no lock. A writer claims a free slot with a
 * compare-and-swap, has the text written into it where it lies - by
 * Windows, for one - and sends the mark. The reader takes the text from
 * the slot straight into the line and frees the slot. Nobody waits: a
 * writer that finds no slot free drops the text.
 *
 * The claim is acquire-release and the free a release: a writer sees a
 * slot's last reader done with it before it writes there. The key
 * lane's hand-over is release-acquire: the reader sees the text the
 * mark says is there. */

#ifndef __INPUT_TEXT_SLOTS_H
#define __INPUT_TEXT_SLOTS_H

#include <stdint.h>
#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>
#include <retro_atomic.h>

#define INPUT_TEXT_SLOTS       4   /* a power of two, up to 256 */
#define INPUT_TEXT_SLOT_UNITS  256 /* UTF-16 units; up to 0xFFFF */

/* A keyboard event's character that is a mark: the high byte says so,
 * bits 8 to 23 hold how many units the text is and the low byte which
 * slot it is in. Its high byte is one input_keyboard_line_event() would
 * take for the end of a composition, were it ever given one. */
#define INPUT_TEXT_MARK             0x50000000u
#define INPUT_TEXT_IS_MARK(c)       (((c) & 0xFF000000u) == INPUT_TEXT_MARK)
#define INPUT_TEXT_MARK_OF(slot, units) \
   (INPUT_TEXT_MARK | ((uint32_t)(units) << 8) | (uint32_t)(slot))
#define INPUT_TEXT_MARK_SLOT(c)     ((unsigned)((c) & (INPUT_TEXT_SLOTS - 1)))
#define INPUT_TEXT_MARK_UNITS(c)    ((size_t)(((c) >> 8) & 0xFFFFu))

/* For tests: called by a writer that has seen slot @i free, before it
 * claims it. */
#ifndef INPUT_TEXT_SLOTS_AFTER_LOOK
#define INPUT_TEXT_SLOTS_AFTER_LOOK(s, i) ((void)0)
#endif

typedef struct input_text_slots
{
   retro_atomic_int_t busy[INPUT_TEXT_SLOTS];
   uint16_t           text[INPUT_TEXT_SLOTS][INPUT_TEXT_SLOT_UNITS];
} input_text_slots_t;

/* A writer's: a free slot, for INPUT_TEXT_SLOT_UNITS units of text to
 * be written into. NULL if every slot is in use. */
static INLINE uint16_t *input_text_slots_claim(input_text_slots_t *s,
      unsigned *slot)
{
   unsigned i;
   for (i = 0; i < INPUT_TEXT_SLOTS; i++)
   {
      if (retro_atomic_load_relaxed_int(&s->busy[i]))
         continue;
      INPUT_TEXT_SLOTS_AFTER_LOOK(s, i);
      if (retro_atomic_cas_int(&s->busy[i], 0, 1))
      {
         *slot = i;
         return s->text[i];
      }
   }
   return NULL;
}

/* The reader's, once it has taken the text; or the writer's, if it
 * sends none after all. */
static INLINE void input_text_slots_free(input_text_slots_t *s,
      unsigned slot)
{
   retro_atomic_store_release_int(&s->busy[slot], 0);
}

#endif
