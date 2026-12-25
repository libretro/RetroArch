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

static void hidpad_psxadapter_packet_handler(void *data,
      uint8_t *packet, uint16_t size)
{
   input_pad_view_t *view = (input_pad_view_t*)data;
   uint32_t buttons;
   bool digital;

   if (!view || !packet || size < 7)
      return;

   digital = packet[2] == 0x7f;
   buttons = hidpad_adapter_buttons(packet + 5);
   if (digital)
   {
      if (packet[3] == 0x00) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
      if (packet[3] == 0xff) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
      if (packet[4] == 0x00) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
      if (packet[4] == 0xff) buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
   }
   else
      buttons |= hidpad_simple_hat(packet[5]);
   view->buttons.data[0] = buttons;
   view->axes[0] = digital ? 0 : hidpad_simple_axis(packet[4]);
   view->axes[1] = digital ? 0 : hidpad_simple_axis(packet[5]);
   view->axes[2] = digital ? 0 : hidpad_simple_axis(packet[3]);
   view->axes[3] = digital ? 0 : hidpad_simple_axis(packet[2]);
}

const char * hidpad_psxadapter_get_name(void *data)
{
   return "PSX to PS3 Controller Adapter";
}

pad_connection_interface_t pad_connection_psxadapter = {
   hidpad_simple_init,
   hidpad_simple_deinit,
   hidpad_psxadapter_packet_handler,
   hidpad_simple_set_rumble,
   hidpad_simple_get_buttons,
   hidpad_simple_get_axis,
   hidpad_psxadapter_get_name,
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
