/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2013-2014 - Jason Fetters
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

#ifndef RARCH_HID_SIMPLE_PAD_H
#define RARCH_HID_SIMPLE_PAD_H

#include <stdlib.h>
#include "joypad_connection.h"

/* Input-only pads with no state beyond the view. Decode each report
 * before returning it to the transport. Only the view lives until
 * deinit. Only the low button word and, on pads with Home, the
 * menu toggle can change. Other bits stay zero from allocation. */
static INLINE void *hidpad_simple_init(void *data, uint32_t slot, hid_driver_t *driver)
{
   (void)slot;
   (void)driver;
   return data ? calloc(1, sizeof(input_pad_view_t)) : NULL;
}

static void hidpad_simple_deinit(void *data)
{
   free(data);
}

static void hidpad_simple_set_rumble(void *data,
      enum retro_rumble_effect effect, uint16_t strength)
{
   (void)data;
   (void)effect;
   (void)strength;
}

static const input_pad_view_t *hidpad_simple_view(void *data)
{
   return (const input_pad_view_t*)data;
}

static void hidpad_simple_get_buttons(void *data, input_bits_t *state)
{
   const input_pad_view_t *view = hidpad_simple_view(data);
   if (view)
      *state = view->buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int32_t hidpad_simple_button(void *data, uint16_t joykey)
{
   const input_pad_view_t *view = hidpad_simple_view(data);
   return view && joykey < 256 && BIT256_GET(view->buttons, joykey);
}

static int16_t hidpad_simple_get_axis(void *data, unsigned axis)
{
   const input_pad_view_t *view = hidpad_simple_view(data);
   return view && axis < INPUT_PAD_VIEW_AXES ? view->axes[axis] : 0;
}

/* Signed 8.8 with the adapters' inclusive centre dead zone. */
static INLINE int16_t hidpad_simple_axis(uint8_t raw)
{
   int val = ((int)raw << 8) - 0x8000;
   return abs(val) > 0x1000 ? (int16_t)val : 0;
}

/* Clockwise from up. Values 8 through 15 are neutral. */
static INLINE uint32_t hidpad_simple_hat(uint8_t raw)
{
   unsigned hat = raw & 15;
   uint32_t buttons = 0;
   if (hat == 7 || hat <= 1)
      buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
   if (hat >= 1 && hat <= 3)
      buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
   if (hat >= 3 && hat <= 5)
      buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
   if (hat >= 5 && hat <= 7)
      buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
   return buttons;
}

/* PS2, PSX and DragonRise share these two bytes. The low nibble
 * of the first byte is a hat only in some modes. */
static INLINE uint32_t hidpad_adapter_buttons(const uint8_t *p)
{
   uint32_t buttons = 0;
   if (p[0] & 0x10) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_X;
   if (p[0] & 0x20) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_A;
   if (p[0] & 0x40) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_B;
   if (p[0] & 0x80) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;
   if (p[1] & 0x01) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;
   if (p[1] & 0x02) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;
   if (p[1] & 0x04) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L;
   if (p[1] & 0x08) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R;
   if (p[1] & 0x10) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
   if (p[1] & 0x20) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
   if (p[1] & 0x40) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L3;
   if (p[1] & 0x80) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R3;
   return buttons;
}

#endif
