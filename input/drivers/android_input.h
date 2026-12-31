/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2012-2015 - Michael Lelli
 *  Copyright (C) 2013-2014 - Steven Crowe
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

#ifndef __ANDROID_INPUT_H__
#define __ANDROID_INPUT_H__

#include <boolean.h>
#include <stddef.h>

/* Each writable filename-NUL-config record is borrowed during visit. */
void android_input_gamepad_profiles(const char *name, unsigned vid, unsigned pid,
      void (*visit)(void *, char *, size_t), void *userdata);

struct config_file;
void android_input_configure_gamepad(unsigned port, struct config_file *config);

/* True for ~2s after the last stylus event. */
bool android_input_stylus_recently_active(void);

#endif
