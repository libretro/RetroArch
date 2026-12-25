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

static void hidpad_kade_packet_handler(void *data,
      uint8_t *packet, uint16_t size)
{
   input_pad_view_t *view = (input_pad_view_t*)data;
   uint32_t buttons;

   if (!view || !packet || size < 3)
      return;

   buttons = hidpad_simple_hat(packet[2]);
   if (packet[0] & 0x01) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;
   if (packet[0] & 0x02) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_B;
   if (packet[0] & 0x04) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_A;
   if (packet[0] & 0x08) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_X;
   if (packet[0] & 0x10) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L;
   if (packet[0] & 0x20) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R;
   if (packet[0] & 0x40) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;
   if (packet[0] & 0x80) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;
   if (packet[1] & 0x01) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
   if (packet[1] & 0x02) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
   view->buttons.data[0] = buttons;
}

const char* hidpad_kade_get_name(void* data)
{
   return "KADE: Kick Ass Dynamic Encoder";
}

pad_connection_interface_t pad_connection_kade = {
   hidpad_simple_init,
   hidpad_simple_deinit,
   hidpad_kade_packet_handler,
   hidpad_simple_set_rumble,
   hidpad_simple_get_buttons,
   hidpad_simple_get_axis,
   hidpad_kade_get_name,
   hidpad_simple_button,
   false, /* multi_pad */
   0,     /* max_pad */
   NULL,  /* pad_init */
   NULL,  /* pad_deinit */
   NULL,  /* status */
   NULL,  /* joypad */
   NULL,  /* set_player */
   hidpad_simple_view
};
