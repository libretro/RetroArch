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

#ifndef __COMPANION_DISPLAYS_H
#define __COMPANION_DISPLAYS_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#include "../../msg_hash.h"
#include "../../gfx/video_defines.h"

RETRO_BEGIN_DECLS

/* The settings each display can have of its own, for every frontend. The
 * menu has a page for them that is open for one display at a time, and
 * these are that page: a display picked here is the one the menu's page
 * shows, and the other way round. App thread. */
enum companion_displays_page
{
   COMPANION_DISPLAYS_LAYOUT = 0, /* its screen layout */
   COMPANION_DISPLAYS_HDR,
   COMPANION_DISPLAYS_PAGES
};

#define COMPANION_DISPLAYS_MAX      8
#define COMPANION_DISPLAYS_KEY_LEN  64
#define COMPANION_DISPLAYS_NAME_LEN 128

/* What a frontend last drew of a page; zeroed at first */
typedef struct companion_displays
{
   unsigned count;    /* none: the page is not offered */
   int      selected; /* -1 once the display it is open for has gone */
   bool     own;      /* that display has settings of its own */
   char     key[COMPANION_DISPLAYS_MAX][COMPANION_DISPLAYS_KEY_LEN];
   char     name[COMPANION_DISPLAYS_MAX][COMPANION_DISPLAYS_NAME_LEN];
} companion_displays_t;

/* The settings of @page, in order */
const enum msg_hash_enums *companion_displays_rows(
      enum companion_displays_page page, size_t *count);
/* Takes what is there now, opening a page that never was for RetroArch's
 * display. True when something in @d changed. */
bool companion_displays_refresh(companion_displays_t *d,
      enum companion_displays_page page);
/* Opens @page for display @i, whose values its settings then have */
bool companion_displays_select(companion_displays_t *d,
      enum companion_displays_page page, unsigned i);

/* The menu's lists whose rows depend on what is running or on their own
 * settings, which a frontend that keeps its page builds again */
enum companion_live_list
{
   COMPANION_LIVE_SCREENS = 0, /* Game Screens */
   COMPANION_LIVE_HDR,
   COMPANION_LIVE_LISTS
};

/* What @list's rows depend on, as one value: another one, other rows. 0
 * while it is not offered. App thread. */
uint64_t companion_live_list_state(enum companion_live_list list);

/* The running game's own layouts: the label of what can be done, to save
 * or to remove them, MSG_UNKNOWN for neither, and doing it */
enum msg_hash_enums companion_game_layouts_label(void);
bool companion_game_layouts_run(void);

RETRO_END_DECLS

#endif
