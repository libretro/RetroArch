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

/* Report 0x34, ID first. The driver exposes the buttons at 0x0B
 * through 0x0D. Its axes have always returned zero. */
#define WIIUPRO_REPORT_ID  0x34
#define WIIUPRO_REPORT_MIN 0x0E

static void *hidpad_wiiupro_init(void *data, uint32_t slot, hid_driver_t *driver)
{
   static uint8_t mode[] = { 0xa2, 0x12, 0x00, WIIUPRO_REPORT_ID };
   void *view;
   unsigned offset;

   if (!driver || !driver->send_control)
      return NULL;
   if (!(view = hidpad_simple_init(data, slot, driver)))
      return NULL;

   /* Request buttons once, omitting the HIDP header on ID-first
    * transports. No later report needs the transport handle. */
   offset = PAD_CONNECTION_IDS_FIRST(driver) ? 1 : 0;
   driver->send_control(data, mode + offset, sizeof(mode) - offset);
   return view;
}

static void hidpad_wiiupro_packet_handler(void *data,
      uint8_t *packet, uint16_t size)
{
   input_pad_view_t *view = (input_pad_view_t*)data;

   if (!view || !packet)
      return;
   /* a Bluetooth stack's DATA | INPUT header */
   if (size && packet[0] == 0xa1)
   {
      packet++;
      size--;
   }
   if (size < WIIUPRO_REPORT_MIN || packet[0] != WIIUPRO_REPORT_ID)
      return;

   /* the buttons are low when held; read where they lie, the report
    * left as it was given */
   {
      uint8_t c       = (uint8_t)~packet[0x0B];
      uint8_t d       = (uint8_t)~packet[0x0C];
      uint8_t e       = (uint8_t)~packet[0x0D];
      uint32_t b      = 0;
      if (d & 0x40) b |= 1u << RETRO_DEVICE_ID_JOYPAD_B;
      if (d & 0x10) b |= 1u << RETRO_DEVICE_ID_JOYPAD_A;
      if (d & 0x20) b |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;
      if (d & 0x08) b |= 1u << RETRO_DEVICE_ID_JOYPAD_X;
      if (c & 0x20) b |= 1u << RETRO_DEVICE_ID_JOYPAD_L;
      if (c & 0x02) b |= 1u << RETRO_DEVICE_ID_JOYPAD_R;
      if (d & 0x80) b |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;
      if (d & 0x04) b |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;
      if (c & 0x10) b |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      if (c & 0x04) b |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
      if (e & 0x02) b |= 1u << RETRO_DEVICE_ID_JOYPAD_L3;
      if (e & 0x01) b |= 1u << RETRO_DEVICE_ID_JOYPAD_R3;
      if (d & 0x02) b |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
      if (c & 0x80) b |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
      if (d & 0x01) b |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
      if (c & 0x40) b |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
      view->buttons.data[0] = b;
      if (c & 0x08)
         BIT256_SET(view->buttons, RARCH_MENU_TOGGLE);
      else
         BIT256_CLEAR(view->buttons, RARCH_MENU_TOGGLE);
   }
}

pad_connection_interface_t pad_connection_wiiupro = {
   hidpad_wiiupro_init,
   hidpad_simple_deinit,
   hidpad_wiiupro_packet_handler,
   hidpad_simple_set_rumble,
   hidpad_simple_get_buttons,
   hidpad_simple_get_axis,
   NULL, /* get_name */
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
