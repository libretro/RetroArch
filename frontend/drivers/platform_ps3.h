/*  RetroArch - A frontend for libretro.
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

#ifndef RARCH_PLATFORM_PS3_H
#define RARCH_PLATFORM_PS3_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#if defined(__PSL1GHT__) && defined(HAVE_SYSUTILS) && !defined(IS_SALAMANDER)
/* Serves the system callbacks (the PS button) once per presented
 * frame, and tells the hang watchdog the frame thread is alive.
 * Never waits. */
void frontend_ps3_sysutil_pump(void);
#endif

#ifndef IS_SALAMANDER
/* Started to run a game, not to show the menu */
bool frontend_ps3_started_with_content(void);

/* The running SELF's own path, empty when the system gave none */
const char *frontend_ps3_self_path(void);
#endif

RETRO_END_DECLS

#endif
