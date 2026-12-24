/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018 - Krzysztof Haładyn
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

#ifndef _UWP_FUNC_H
#define _UWP_FUNC_H

#include <retro_miscellaneous.h>

#include "../../input/input_keymaps.h"

#ifdef __cplusplus
extern "C" {
#endif

void uwp_open_broadfilesystemaccess_settings(void);

void* uwp_get_corewindow(void);

bool is_running_on_xbox(void);

/* The size of the display in pixels as one word in VIDEO_SCALE_PACK's
 * layout; 0 until it can be read. */
unsigned uwp_get_dims(void);

const char* uwp_get_cpu_model_name(void);
enum retro_language uwp_get_language(void);

void uwp_visit_core_packages(void (*visit)(const char*, void*), void *ctx);

extern char uwp_dir_install[DIR_MAX_LENGTH];
extern char uwp_dir_data[DIR_MAX_LENGTH];
extern char uwp_device_family[128];


#ifdef __cplusplus
}
#endif

#endif /* _UWP_FUNC_H */
