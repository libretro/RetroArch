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

static void hidpad_ps2adapter_packet_handler(void *data,
      uint8_t *packet, uint16_t size)
{
   input_pad_view_t *view = (input_pad_view_t*)data;
   uint32_t buttons;

   if (!view || !packet || size < 8 || packet[1] != 1)
      return;

   buttons = hidpad_adapter_buttons(packet + 6) | hidpad_simple_hat(packet[6]);
   view->buttons.data[0] = buttons;
   view->axes[0] = hidpad_simple_axis(packet[4]);
   view->axes[1] = hidpad_simple_axis(packet[5]);
   view->axes[2] = hidpad_simple_axis(packet[3]);
   view->axes[3] = hidpad_simple_axis(packet[2]);
}

const char * hidpad_ps2adapter_get_name(void *data)
{
   return "PS2/PSX Controller Adapter";
}

pad_connection_interface_t pad_connection_ps2adapter = {
   hidpad_simple_init,
   hidpad_simple_deinit,
   hidpad_ps2adapter_packet_handler,
   hidpad_simple_set_rumble,
   hidpad_simple_get_buttons,
   hidpad_simple_get_axis,
   hidpad_ps2adapter_get_name,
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
