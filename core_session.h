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

#ifndef __CORE_SESSION_H
#define __CORE_SESSION_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

#include "core_instance.h"

RETRO_BEGIN_DECLS

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* By console; console 0 keeps runloop_environment_cb. */
extern const retro_environment_t core_session_environment[RUNLOOP_CONSOLES];

/* Copies a change to console 0's options into every console's. */
void core_session_options_sync(void);
#endif

RETRO_END_DECLS

#endif
