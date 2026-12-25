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

#ifndef RARCH_HID_PAD_MOTORS_H
#define RARCH_HID_PAD_MOTORS_H

#include "joypad_connection.h"

/* First member of pads using hidpad_set_rumble. The frontend sets
 * each motor independently. Keep the full strength since even the low
 * byte can turn on a binary motor. Only the poll owns the last output. */
typedef struct hidpad_motors
{
   retro_atomic_u16_t strong;
   retro_atomic_u16_t weak;
} hidpad_motors_t;

static void hidpad_motors_init(hidpad_motors_t *motors)
{
   retro_atomic_u16_init(&motors->strong, 0);
   retro_atomic_u16_init(&motors->weak, 0);
}

static INLINE uint8_t hidpad_motor_byte(retro_atomic_u16_t *motor)
{
   return (uint8_t)(retro_atomic_load_relaxed_u16(motor) >> 8);
}

static void hidpad_set_rumble(void *data,
      enum retro_rumble_effect effect, uint16_t strength)
{
   hidpad_motors_t *motors = (hidpad_motors_t*)data;
   if (!motors)
      return;
   if (effect == RETRO_RUMBLE_STRONG)
      retro_atomic_store_relaxed_u16(&motors->strong, strength);
   else
      retro_atomic_store_relaxed_u16(&motors->weak, strength);
}

#endif
