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

/* Keep one admission for the mask. A removal must not split a read
 * between the retiring pad and its replacement. Reports can still
 * arrive, so sample each bound control once, only when needed. */
static int16_t usb_hid_bound_state(joypad_connection_t *slot,
      const rarch_joypad_info_t *info, const uint16_t *joykeys,
      const uint32_t *joyaxes)
{
   const pad_connection_interface_t *iface;
   input_bits_t buttons;
   bool have_buttons = false;
   unsigned seen = 0, negative = 0, positive = 0;
   int16_t result = 0;
   unsigned i = 0;

   while (i < RARCH_FIRST_CUSTOM_BIND && joykeys[i] >= 256
         && joyaxes[i] == AXIS_NONE)
      i++;
   if (i == RARCH_FIRST_CUSTOM_BIND || !slot || !pad_connection_acquire(slot))
      return 0;

   iface = slot->iface;
   for (; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      uint16_t key = joykeys[i];
      uint32_t axis = joyaxes[i];
      if (key < 256 && iface && iface->get_buttons)
      {
         if (!have_buttons)
         {
            iface->get_buttons(slot->connection, &buttons);
            have_buttons = true;
         }
         if (BIT256_GET(buttons, key))
         {
            result |= 1 << i;
            continue;
         }
      }
      if (axis != AXIS_NONE)
      {
         bool neg = AXIS_NEG_GET(axis) < INPUT_PAD_VIEW_AXES;
         unsigned idx = neg ? AXIS_NEG_GET(axis) : AXIS_POS_GET(axis);
         unsigned bit;
         /* Even a neutral half-axis exceeds a negative threshold. */
         if (info->axis_threshold < 0)
         {
            result |= 1 << i;
            continue;
         }
         if (idx >= INPUT_PAD_VIEW_AXES || !iface || !iface->get_axis)
            continue;
         bit = 1u << idx;
         if (!(seen & bit))
         {
            int16_t value = iface->get_axis(slot->connection, idx);
            seen |= bit;
            if ((float)abs(value) / 0x8000 > info->axis_threshold)
            {
               if (value < 0)
                  negative |= bit;
               else
                  positive |= bit;
            }
         }
         if ((neg ? negative : positive) & bit)
            result |= 1 << i;
      }
   }
   pad_connection_release(slot);
   return result;
}

#endif
