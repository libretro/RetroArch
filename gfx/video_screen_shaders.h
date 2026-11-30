/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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
#ifndef __VIDEO_SCREEN_SHADERS_H
#define __VIDEO_SCREEN_SHADERS_H

#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

/* The screens' own shader preset files. Main thread only. */
typedef struct video_screen_shaders
{
   /* Each screen's own file as the user picked it or the file holds it;
    * kept while its Shader is not File, for the row's Left and Right.
    * "" none. */
   char path[RETRO_VIDEO_SCREENS_MAX][PATH_MAX_LENGTH];
} video_screen_shaders_t;

/* Content unloaded: the paths cleared. */
void video_screen_shaders_unload(video_screen_shaders_t *store);

RETRO_END_DECLS

#endif
