/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#ifndef _LIST_SPECIAL_H
#define _LIST_SPECIAL_H

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum driver_option_type
{
   STRING_LIST_NONE = 0,
   STRING_LIST_MENU_DRIVERS,
   STRING_LIST_CAMERA_DRIVERS,
   STRING_LIST_BLUETOOTH_DRIVERS,
   STRING_LIST_WIFI_DRIVERS,
   STRING_LIST_UI_COMPANION_DRIVERS,
   STRING_LIST_LOCATION_DRIVERS,
   STRING_LIST_AUDIO_DRIVERS,
#ifdef HAVE_MICROPHONE
   STRING_LIST_MICROPHONE_DRIVERS,
#endif
   STRING_LIST_AUDIO_RESAMPLER_DRIVERS,
   STRING_LIST_VIDEO_DRIVERS,
   STRING_LIST_INPUT_DRIVERS,
   STRING_LIST_INPUT_JOYPAD_DRIVERS,
   STRING_LIST_INPUT_HID_DRIVERS,
   STRING_LIST_RECORD_DRIVERS,
   STRING_LIST_CLOUD_SYNC_DRIVERS,
#ifdef HAVE_LAKKA
   STRING_LIST_TIMEZONES,
#endif
   STRING_LIST_MIDI_DRIVERS
};

const char *char_list_new_special(enum driver_option_type type, void *data);
/* Returns storage on success, NULL when empty or too small. On success
 * written receives the byte count including the terminator, if non-NULL.
 * The caller owns storage. */
const char *char_list_special_into(enum driver_option_type type,
      char *storage, size_t storage_size, size_t *written);

RETRO_END_DECLS

#endif
