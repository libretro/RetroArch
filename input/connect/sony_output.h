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

#ifndef RARCH_HID_SONY_OUTPUT_H
#define RARCH_HID_SONY_OUTPUT_H

#include "joypad_connection.h"
#include "../common/sony_pad_output.h"

/* First member of both pad types, so their output callbacks can use
 * it directly. The frontend requests each effect independently. Only
 * the packet handler reads or writes the last report's values. */
typedef struct hidpad_sony_output
{
   retro_atomic_int_t player;
   retro_atomic_int_t motors[2];
   int sent_player;
   uint8_t sent_strong;
   uint8_t sent_weak;
} hidpad_sony_output_t;

static void hidpad_sony_output_init(hidpad_sony_output_t *output, uint32_t slot)
{
   /* sent_player starts at zero from calloc. The first report always
    * sets the lights, even when the frontend asks to put them out. */
   retro_atomic_int_init(&output->player, (int)(slot % 4) + 1);
   retro_atomic_int_init(&output->motors[0], 0);
   retro_atomic_int_init(&output->motors[1], 0);
}

static void hidpad_sony_set_rumble(void *data,
      enum retro_rumble_effect effect, uint16_t strength)
{
   hidpad_sony_output_t *output = (hidpad_sony_output_t*)data;
   unsigned idx = effect == RETRO_RUMBLE_STRONG ? 0 : 1;
   if (output)
      retro_atomic_store_relaxed_int(&output->motors[idx], strength >> 8);
}

static void hidpad_sony_set_player(void *data, unsigned player)
{
   hidpad_sony_output_t *output = (hidpad_sony_output_t*)data;
   if (output)
      retro_atomic_store_relaxed_int(&output->player, player ? (int)player : -1);
}

static void hidpad_sony_send(hidpad_sony_output_t *output,
      hid_driver_t *driver, void *connection, enum sony_pad_model model,
      bool bluetooth, bool vibration_v2, bool third_party_ds4)
{
   uint8_t report[SONY_PAD_REPORT_MAX];
   int player = retro_atomic_load_relaxed_int(&output->player);
   uint8_t strong = (uint8_t)retro_atomic_load_relaxed_int(&output->motors[0]);
   uint8_t weak = (uint8_t)retro_atomic_load_relaxed_int(&output->motors[1]);
   bool relight = player != output->sent_player;
   size_t len;

   if (!relight && strong == output->sent_strong && weak == output->sent_weak)
      return;
   if (!driver || !driver->send_control)
      return;
   /* Third-party DS4s need the light bar with every motor change. */
   len = sony_pad_output_report(report, sizeof(report), model, bluetooth,
         vibration_v2, strong, weak, relight || third_party_ds4 ? player : 0);
   if (!len)
      return;
   if (third_party_ds4 && !bluetooth)
      report[1] |= 0x04; /* blink off */

   /* A request arriving during send_control belongs to the next poll. */
   output->sent_player = player;
   output->sent_strong = strong;
   output->sent_weak   = weak;
   driver->send_control(connection, report, len);
}

#endif
