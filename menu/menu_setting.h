/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#ifndef _MENU_SETTING_H
#define _MENU_SETTING_H

#include <stdint.h>
#include <stdlib.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "menu_rows.h"

#include "../setting_list.h"
#include "../gfx/video_windows.h"

RETRO_BEGIN_DECLS

enum setting_list_flags
{
   SL_FLAG_MAIN_MENU                                =  (1 << 0),
   SL_FLAG_SETTINGS                                 =  (1 << 1),
   SL_FLAG_SETTINGS_DRIVER_OPTIONS                  =  (1 << 2),
   SL_FLAG_SETTINGS_CORE_OPTIONS                    =  (1 << 3),
   SL_FLAG_SETTINGS_CONFIGURATION_OPTIONS           =  (1 << 4),
   SL_FLAG_SETTINGS_REWIND_OPTIONS                  =  (1 << 5),
   SL_FLAG_SETTINGS_VIDEO_OPTIONS                   =  (1 << 6),
   SL_FLAG_SETTINGS_SHADER_OPTIONS                  =  (1 << 7),
   SL_FLAG_SETTINGS_FONT_OPTIONS                    =  (1 << 8),
   SL_FLAG_SETTINGS_AUDIO_OPTIONS                   =  (1 << 9),
   SL_FLAG_SETTINGS_INPUT_OPTIONS                   =  (1 << 10),
   SL_FLAG_SETTINGS_INPUT_HOTKEY_OPTIONS            =  (1 << 11),
   SL_FLAG_SETTINGS_OVERLAY_OPTIONS                 =  (1 << 12),
   SL_FLAG_SETTINGS_MENU_OPTIONS                    =  (1 << 13),
   SL_FLAG_SETTINGS_MULTIMEDIA_OPTIONS              =  (1 << 14),
   SL_FLAG_SETTINGS_UI_OPTIONS                      =  (1 << 15),
   SL_FLAG_SETTINGS_CHEEVOS_OPTIONS                 =  (1 << 16),
   SL_FLAG_SETTINGS_CORE_UPDATER_OPTIONS            =  (1 << 17),
   SL_FLAG_SETTINGS_NETPLAY_OPTIONS                 =  (1 << 18),
   SL_FLAG_SETTINGS_USER_OPTIONS                    =  (1 << 19),
   SL_FLAG_SETTINGS_DIRECTORY_OPTIONS               =  (1 << 20),
   SL_FLAG_SETTINGS_PRIVACY_OPTIONS                 =  (1 << 21),
   SL_FLAG_SETTINGS_PLAYLIST_OPTIONS                =  (1 << 22),
   SL_FLAG_SETTINGS_MENU_BROWSER_OPTIONS            =  (1 << 23),
   SL_FLAG_SETTINGS_PATCH_OPTIONS                   =  (1 << 24),
   SL_FLAG_SETTINGS_RECORDING_OPTIONS               =  (1 << 25),
   SL_FLAG_SETTINGS_FRAME_THROTTLE_OPTIONS          =  (1 << 26),
   SL_FLAG_SETTINGS_LOGGING_OPTIONS                 =  (1 << 27),
   SL_FLAG_SETTINGS_SAVING_OPTIONS                  =  (1 << 28),
   SL_FLAG_SETTINGS_SUB_ACCOUNTS_OPTIONS            =  (1 << 29),
   SL_FLAG_SETTINGS_ALL                             =  (1 << 30)
};

#define SL_FLAG_SETTINGS_GROUP_ALL (SL_FLAG_SETTINGS_ALL - SL_FLAG_MAIN_MENU)

int menu_setting_generic(rarch_setting_t *setting, size_t idx, bool wraparound);

int menu_setting_set(unsigned type, unsigned action, bool wraparound);

/**
 * menu_setting_find:
 * @name               : name of setting to search for
 *
 * Search for a setting with a specified name (@name).
 *
 * Returns: pointer to setting if found, NULL otherwise.
 **/
rarch_setting_t *menu_setting_find(const char *label);

/* The hotkey list's rows for entries and macros, made to show what
 * there is now. Return occupied rows, combinations in the low 16 bits
 * and macros in the high 16 bits. */
uint32_t menu_setting_entries_refresh(void);

/* The list of what a combination can do, opened for combination
 * @number: @pad the buttons held on its empty row, or 0 to change what
 * an entry there is does. */
void menu_setting_entry_target_pick(unsigned number, unsigned pad);
/* A list of the combination rows' waiting to be opened, opened: called
 * each pass of the menu. */
void menu_setting_entry_pending(void);

unsigned menu_setting_latency_request(enum msg_hash_enums id, unsigned value);

bool menu_setting_plain_integer(const rarch_setting_t *setting);

size_t menu_setting_float_repr(rarch_setting_t *setting, char *s, size_t len);

bool menu_setting_bind_draw(rarch_setting_t *setting, char *s, size_t len, uint32_t *key);
size_t menu_setting_string_repr(rarch_setting_t *setting, char *s, size_t len);

bool menu_setting_opens_choice_list(const rarch_setting_t *setting);
/* Borrow the last enum hit without building or running a read callback.
 * A Settings search page replays the read when consuming its scratch row. */
rarch_setting_t *menu_setting_cached_enum(enum msg_hash_enums id);

rarch_setting_t *menu_setting_find_enum(enum msg_hash_enums enum_idx);

int menu_action_handle_setting(rarch_setting_t *setting,
      unsigned type, unsigned action, bool wraparound);

/* Unbinds a bind setting's key, mouse button and controller input, a
 * hotkey's controllers' own included. */
void menu_setting_reset_port(unsigned port);
int menu_setting_bind_clear(rarch_setting_t *setting);

/* Format a refresh-rate choice without writing to the live setting. */
size_t menu_setting_format_headset_rate(unsigned rate, char *s, size_t len);

/* @port's device type set to @device, and handed to the core. */
void menu_setting_libretro_device_set(unsigned port, unsigned device);

/* @device's name on @port: the core's own for it, else the generic one.
 * Lent, not copied: the core's description or the label's own string,
 * good while the core stays loaded. */
const char *menu_setting_libretro_device_name(unsigned port,
      unsigned device);

enum setting_type menu_setting_get_browser_selection_type(
      rarch_setting_t *setting);

void setting_generic_handle_change(rarch_setting_t *setting);

/* How many settings that has changed. App thread. */
unsigned menu_setting_changes(void);

/* A menu driver taking over from another has settings of its own, and the
 * ones there were go. A frontend that keeps pointers to settings holds
 * them: they then stay until it holds the new ones, or none. App thread. */
void menu_setting_hold(bool hold);
/* Whether the ones held have been replaced, and by which is there */
bool menu_setting_held_replaced(void);
bool menu_setting_start_resets(const rarch_setting_t *setting);

bool menu_setting_reset_to_default(rarch_setting_t *setting);

/**
 * menu_setting_new:
 * @mask               : Bitmask of settings to include.
 *
 * Request a list of settings based on @mask.
 *
 * Returns: settings list composed of all requested
 * settings on success, otherwise NULL.
 **/
rarch_setting_t *menu_setting_new(void);

void menu_setting_free(rarch_setting_t *setting);

/* What Keyboard Index shows for @idx: "All" for 0, else the number and
 * name of the keyboard listed there. */
size_t menu_setting_keyboard_index_name(unsigned idx, char *s, size_t len);

/* What an output with outcome @word shows for the resolved @ask (0 Off,
 * 1 HDR10, 2 scRGB), @held when content holds the main window's mode;
 * "" for 0. Any thread. */
size_t menu_setting_video_hdr_outcome(unsigned word, unsigned ask,
      bool held, char *s, size_t len);
/* The mode menu_setting_video_hdr_outcome() would show as its bare
 * name, with no reason; -1 where it shows a reason or @word is 0 */
int menu_setting_video_hdr_outcome_plain(unsigned word, unsigned ask,
      bool held);

/* Rebuilds each display row's values: Auto, each listed display's key,
 * the Over value of each base on offer, then Off; Auto, the Over values
 * and Off without the screens' windows. App thread; the list is built
 * from it. */
void menu_setting_video_screen_display_values(void);

/* The screens the menu lists: Game Screens 1 and 2, and each further one
 * the core has */
unsigned menu_setting_video_screens(void);

/* Main thread, each iteration, before a desktop companion's pump and from
 * a row's action that changes what other rows show: the rows of each
 * screen whose published values moved since they last took them take them;
 * a Display row holding what it last read follows. */
void menu_setting_video_screens_shown(void);

/* Gives the running game its own layouts, or removes them, and says how
 * that went. App thread. */
bool menu_setting_video_game_layouts(bool save);

/* Any thread: Game Screen @screen's Display row as it reads */
size_t menu_setting_video_screen_display_repr(unsigned screen, char *s,
      size_t len);

/* Any thread: a screen's Corner, Size, Opacity, Shader, Filter or
 * Integer Scale row as it reads; the row's own repr names the value it
 * holds, which may be a candidate */
size_t menu_setting_video_screen_row_repr(rarch_setting_t *setting,
      char *s, size_t len);

/* Any thread: a layout row's descriptor with its target rebound to the
 * published scalar in caller-owned @values. False for other rows. */
bool menu_setting_video_layout_draw_value(const rarch_setting_t *setting,
      rarch_setting_t *draw, video_layout_values_t *values);

/* Any thread. Why an edit of Rotation would show nothing now, of the one
 * on that page or the default's, for its description; 0 when one would. */
size_t menu_setting_video_rotation_unseen(bool page, char *s, size_t len);

#ifdef HAVE_VIDEO_WINDOWS
/* " (model WxH)", or what of it is known, for the display @displays
 * lists under @key; nothing for one not listed */
size_t menu_setting_video_display_suffix(
      const video_window_display_t *displays, unsigned count,
      const char *key, char *s, size_t len);

/* The displays Video > HDR has a row for, their keys to @keys: a lone
 * one only with values of its own. App thread. */
unsigned menu_setting_video_hdr_displays(
      const video_window_display_t *displays, unsigned count,
      char (*keys)[VIDEO_WINDOW_DISPLAY_NAME_SIZE]);

/* The same for Game Screens: none without a store, a lone one only with a
 * layout of its own. With none listed that is the last one known. */
unsigned menu_setting_video_layout_displays(
      const video_window_display_t *displays, unsigned count,
      char (*keys)[VIDEO_WINDOW_DISPLAY_NAME_SIZE]);

/* A display's HDR page follows @key, a listed display's, and keeps it if
 * that display goes; false, and "", for a key not listed. App thread. */
bool menu_setting_video_hdr_display_open(const char *key);
const char *menu_setting_video_hdr_display_key(void);

/* In a Video > HDR display row's entry_idx, beside its display's
 * ordinal: the main window is on that display */
#define MENU_HDR_DISPLAY_ROW_OWN 0x100

/* Game Screens lists its display rows: how many, each key and caption and,
 * from any thread, the layout it shows. App thread but for the last. */
unsigned menu_setting_video_layout_displays_list(void);
const char *menu_setting_video_layout_display_listed(unsigned row,
      char *name, size_t len);
size_t menu_setting_video_layout_display_repr(size_t row, char *s,
      size_t len);

/* A display's screen layout page follows @key, the display of one of
 * those rows, and keeps it if that display goes; false, and "", for any
 * other. App thread. */
bool menu_setting_video_layout_display_open(const char *key);
const char *menu_setting_video_layout_display_key(void);

/* That page lists its rows; false when there is nothing to list */
bool menu_setting_video_layout_display_list(void);

/* Any thread. Why an edit of Screen Layout would show nothing now, of the
 * one on that page or the default's, for its description; 0 when one
 * would. */
size_t menu_setting_video_layout_unseen(bool page, char *s, size_t len);

#ifndef ANDROID
/* Game Screen @screen has a window of its own by its Display setting
 * and the displays listed now; an inset or a LAYER has none. App
 * thread. */
bool menu_setting_video_screen_window_own(unsigned screen);

/* The screen whose Screen N row or page is @label, or
 * RETRO_VIDEO_VIEWS_MAX */
unsigned menu_setting_video_screen_page(const char *label);

/* The rows of screen windows the user moved show where they went; a
 * screen that has just got a size asks for a refresh that lists its X
 * and Y rows. App thread. */
void menu_setting_video_screen_windows_moved(void);
#endif

/* Whether Menu Follows offers this value: a screen the menu lists, or
 * Separate */
bool menu_setting_video_menu_follows_offered(unsigned follows);
#endif

RETRO_END_DECLS

#endif
