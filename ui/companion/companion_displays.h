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

/* A frontend that keeps a page built from the menu's lists builds one again
 * when its rows change: which rows a list has depends on the settings, the
 * drivers and what is running. App thread. */
struct menu_rows;
struct rarch_setting;
/* The rows of a list that a group of the page has. The two arrays are kept
 * as pointers for as long as the group is. */
typedef struct companion_list_part
{
   const enum msg_hash_enums *skip; /* left out */
   const enum msg_hash_enums *only; /* none: every other */
   size_t skip_count;
   size_t only_count;
   enum msg_hash_enums from;        /* its first row, MSG_UNKNOWN: the list's */
   enum msg_hash_enums to;          /* the row after, MSG_UNKNOWN: none */
} companion_list_part_t;
/* The setting of the next row of @list that is in @part (NULL: all are),
 * from row @i, 0 at first. NULL after the last. */
struct rarch_setting *companion_list_next(const struct menu_rows *list,
      const companion_list_part_t *part, size_t *i);
/* Changes whenever a list may have other rows; cheap enough for each frame */
uint32_t companion_lists_generation(void);
/* @part's rows of @list and their choices as one value */
uint32_t companion_list_stamp(const struct menu_rows *list,
      const companion_list_part_t *part);

/* The running game's own layouts: the label of what can be done, to save
 * or to remove them, MSG_UNKNOWN for neither, and doing it */
enum msg_hash_enums companion_game_layouts_label(void);
bool companion_game_layouts_run(void);

RETRO_END_DECLS

#endif
