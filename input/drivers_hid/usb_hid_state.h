/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#ifndef RARCH_USB_HID_STATE_H
#define RARCH_USB_HID_STATE_H

#include <stdlib.h>
#include "../input_driver.h"
#include "../input_defines.h"
#include "../connect/joypad_connection.h"

static int16_t usb_hid_bound_axis(joypad_connection_t *slot,
      unsigned port, uint32_t joyaxis)
{
   int16_t val;
   /* the sticks, then what a handler has past them: a DualShock 3's
    * pressures */
   if (AXIS_NEG_GET(joyaxis) < 16)
   {
      val = pad_connection_get_axis(slot, port, AXIS_NEG_GET(joyaxis));
      return (val < 0) ? val : 0;
   }
   if (AXIS_POS_GET(joyaxis) < 16)
   {
      val = pad_connection_get_axis(slot, port, AXIS_POS_GET(joyaxis));
      return (val > 0) ? val : 0;
   }
   return 0;
}

/* USB reports may arrive on another thread. Keep one local button
 * snapshot for this query, and only take it on the first digital bind. */
static int16_t usb_hid_bound_state(joypad_connection_t *slot,
      const rarch_joypad_info_t *info, const uint16_t *joykeys,
      const uint32_t *joyaxes)
{
   input_bits_t buttons;
   bool have_buttons = false;
   int16_t result = 0;
   unsigned i;

   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      uint16_t key = joykeys[i];
      uint32_t axis = joyaxes[i];
      if (key < 256 && !GET_HAT_DIR(key))
      {
         if (!have_buttons)
         {
            pad_connection_get_buttons(slot, info->joy_idx, &buttons);
            have_buttons = true;
         }
         if (BIT256_GET(buttons, key))
         {
            result |= 1 << i;
            continue;
         }
      }
      if (axis != AXIS_NONE &&
            (float)abs(usb_hid_bound_axis(slot, info->joy_idx, axis))
            / 0x8000 > info->axis_threshold)
         result |= 1 << i;
   }
   return result;
}

#endif
