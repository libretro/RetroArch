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

#ifndef _COCOA_POINTERS_H
#define _COCOA_POINTERS_H

#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>

#include "cocoa_input.h"

/* What the Cocoa input driver publishes of its mouse and touches each
 * poll, written into the frontend's own frames: nothing is copied, and
 * the frontend places a device or a touch in the viewport only when it
 * is read. No Apple types, so that samples/input/pointer_frame can
 * drive it.
 *
 * The one mouse is every port's. Its motion is in the view's points,
 * its place in the window's pixels (@scale pixels a point). The
 * touches down are the touch list; with none, the first place is the
 * pointer's, there and not pressed, so the pointer still reads where
 * it hovers. Each index reads its own touch and no mouse stands in for
 * one; a touch is pressed only inside what it is read against. The
 * lightgun aims at the mouse; its buttons are binds, answered by the
 * frontend with cocoa_bind_mouse_buttons() for the mouse. */
#define COCOA_POINTERS_FLAGS \
   (INPUT_POINTERS_TOUCH_SLOTS | INPUT_POINTERS_PRESSED_INSIDE)

static INLINE void cocoa_pointers_publish(cocoa_input_data_t *apple,
      float scale)
{
   unsigned i;
   unsigned held                = 0;
   unsigned touches             = apple->touch_count ? apple->touch_count : 1;
   uint32_t pos                 = apple->window_pos;
   uint32_t last                = apple->mouse_last;
   input_pointer_frame_t *frame = input_driver_pointers_lend();
   uint32_t *touch_pos          = input_driver_touches_lend();

   if (apple->mouse_buttons & 1)
      held                     |= INPUT_POINTER_LEFT;
   if (apple->mouse_buttons & 2)
      held                     |= INPUT_POINTER_RIGHT;
   frame->rel                   = COCOA_POS_PACK(
         COCOA_POS_X(pos) - COCOA_POS_X(last),
         COCOA_POS_Y(pos) - COCOA_POS_Y(last));
   frame->pos                   = COCOA_POS_PACK(
         (int)(COCOA_POS_X(pos) * scale),
         (int)(COCOA_POS_Y(pos) * scale));
   frame->buttons               = (uint16_t)held;
   apple->mouse_last            = pos;

   for (i = 0; i < touches; i++)
      touch_pos[i]              = COCOA_POS_PACK(
            (int)(COCOA_POS_X(apple->touch_pos[i]) * scale),
            (int)(COCOA_POS_Y(apple->touch_pos[i]) * scale));

   input_driver_publish_pointers(frame, 1, COCOA_POINTERS_FLAGS);
   input_driver_publish_touches(touch_pos, touches,
         (1u << touches) - 1, (1u << apple->touch_count) - 1);
}

#endif
