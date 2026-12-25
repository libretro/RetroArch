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

#include "simple_pad.h"

#define RETRODE_MAX_PAD 4

/* The device is an array of ports. Its address also names the first
 * port and each port starts with the view read by the simple getters. */
typedef struct hidpad_retrode_pad_data
{
   input_pad_view_t view;
   joypad_connection_t *joypad;
} retrode_pad_data_t;

static void *hidpad_retrode_init(void *data, uint32_t slot, hid_driver_t *driver)
{
   (void)slot;
   (void)driver;
   return data ? calloc(RETRODE_MAX_PAD, sizeof(retrode_pad_data_t)) : NULL;
}

static int16_t retrode_axis_value(uint8_t raw)
{
   /* Digital directions at the adapter's original signed endpoints. */
   if (raw == 0x9c)
      return -32768;
   return raw == 0x64 ? 32512 : 0;
}

static void hidpad_retrode_packet_handler(void *device_data,
      uint8_t *packet, uint16_t len)
{
   retrode_pad_data_t *pads = (retrode_pad_data_t*)device_data;
   input_pad_view_t *view;
   uint32_t buttons = 0;
   uint8_t keys;

   /* Ports 1 and 2 are SNES, 3 and 4 Genesis/MD. */
   if (!pads || !packet || len < 4 || !packet[0] || packet[0] > RETRODE_MAX_PAD)
      return;

   view = &pads[packet[0] - 1].view;
   view->axes[0] = retrode_axis_value(packet[1]);
   view->axes[1] = retrode_axis_value(packet[2]);
   keys = packet[3];
   if (keys & 0x01) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_B;
   if (keys & 0x02) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;
   if (keys & 0x04) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
   if (keys & 0x08) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
   if (keys & 0x10) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_A;
   if (keys & 0x20) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_X;
   if (keys & 0x40) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L;
   if (keys & 0x80) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R;
   view->buttons.data[0] = buttons;
}

const char * hidpad_retrode_get_name(void *pad_data)
{
   (void)pad_data;
   /* For now we return a single static name */
   return "Retrode";
}

static void *hidpad_retrode_pad_init(void *device_data, int pad_index, joypad_connection_t *joypad)
{
   retrode_pad_data_t *pads = (retrode_pad_data_t*)device_data;

   if (!pads || pad_index < 0 || pad_index >= RETRODE_MAX_PAD
         || !joypad || pads[pad_index].joypad)
      return NULL;

   pads[pad_index].joypad = joypad;
   return &pads[pad_index];
}

static void hidpad_retrode_pad_deinit(void *pad_data)
{
   retrode_pad_data_t *pad = (retrode_pad_data_t *)pad_data;
   if (pad)
      pad->joypad = NULL;
}

static int8_t hidpad_retrode_status(void *device_data, int pad_index)
{
   retrode_pad_data_t *pads = (retrode_pad_data_t*)device_data;

   if (!pads || pad_index < 0 || pad_index >= RETRODE_MAX_PAD)
      return 0;

   return pads[pad_index].joypad ? PAD_CONNECT_IN_USE : PAD_CONNECT_READY;
}

static joypad_connection_t *hidpad_retrode_joypad(void *device_data, int pad_index)
{
   retrode_pad_data_t *pads = (retrode_pad_data_t*)device_data;

   if (!pads || pad_index < 0 || pad_index >= RETRODE_MAX_PAD)
      return 0;
   return pads[pad_index].joypad;
}

pad_connection_interface_t pad_connection_retrode = {
   hidpad_retrode_init,
   hidpad_simple_deinit,
   hidpad_retrode_packet_handler,
   hidpad_simple_set_rumble,
   hidpad_simple_get_buttons,
   hidpad_simple_get_axis,
   hidpad_retrode_get_name,
   hidpad_simple_button,
   true,
   RETRODE_MAX_PAD,
   hidpad_retrode_pad_init,
   hidpad_retrode_pad_deinit,
   hidpad_retrode_status,
   hidpad_retrode_joypad,
   NULL, /* set_player */
   hidpad_simple_view
};
