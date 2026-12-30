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

#include <string.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "companion_displays.h"
#include "../../configuration.h"
#include "../../gfx/video_driver.h"
#include "../../msg_hash_lbl_str.h"
#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_entries.h"
#include "../../menu/menu_setting.h"
#endif

#if defined(HAVE_MENU) && defined(HAVE_VIDEO_WINDOWS)
/* companion_live_screens_state() has eight bits for the screens */
typedef char companion_screens_fit[RETRO_VIDEO_VIEWS_MAX <= 8 ? 1 : -1];
typedef char companion_displays_fit[
      (  COMPANION_DISPLAYS_KEY_LEN == VIDEO_WINDOW_DISPLAY_NAME_SIZE
      && COMPANION_DISPLAYS_MAX >= VIDEO_LAYOUT_DISPLAYS_MAX
      && COMPANION_DISPLAYS_MAX >= VIDEO_HDR_DISPLAYS_MAX) ? 1 : -1];
#endif

const enum msg_hash_enums *companion_displays_rows(
      enum companion_displays_page page, size_t *count)
{
   static const enum msg_hash_enums layout[] = {
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_RATIO,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_POSITION,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_SIZE,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_GAP
   };
   static const enum msg_hash_enums hdr[] = {
      MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE,
      MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS,
      MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MENU_NITS
   };
   if (page == COMPANION_DISPLAYS_HDR)
   {
      *count = ARRAY_SIZE(hdr);
      return hdr;
   }
   *count = ARRAY_SIZE(layout);
   return layout;
}

#if defined(HAVE_MENU) && defined(HAVE_VIDEO_WINDOWS)
bool companion_displays_select(companion_displays_t *d,
      enum companion_displays_page page, unsigned i)
{
   size_t r, rows;
   const char *label              = NULL;
   struct menu_state *menu_st     = menu_state_get_ptr();
   const enum msg_hash_enums *ids = companion_displays_rows(page, &rows);
   if (     i >= d->count
         || !(page == COMPANION_DISPLAYS_HDR
            ? menu_setting_video_hdr_display_open(d->key[i])
            : menu_setting_video_layout_display_open(d->key[i])))
      return false;
   for (r = 0; r < rows; r++)
   {
      rarch_setting_t *setting = menu_setting_find_enum(ids[r]);
      if (setting && setting->actions && setting->actions->read)
         setting->actions->read(setting);
   }
   /* Where the menu shows the page, its title has moved too */
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   if (string_is_equal(label, page == COMPANION_DISPLAYS_HDR
            ? MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST_STR
            : MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST_STR))
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   companion_displays_refresh(d, page);
   return true;
}

bool companion_displays_refresh(companion_displays_t *d,
      enum companion_displays_page page)
{
   char keys[COMPANION_DISPLAYS_MAX][COMPANION_DISPLAYS_KEY_LEN];
   video_layout_values_t values;
   unsigned i, count, listed;
   bool own                               = false;
   int selected                           = -1;
   bool moved                             = false;
   bool hdr                               = page == COMPANION_DISPLAYS_HDR;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&listed);
   const char *open                       = hdr
      ? menu_setting_video_hdr_display_key()
      : menu_setting_video_layout_display_key();

   count = hdr
      ? menu_setting_video_hdr_displays(displays, listed, keys)
      : menu_setting_video_layout_displays(displays, listed, keys);
   for (i = 0; i < count; i++)
   {
      char name[COMPANION_DISPLAYS_NAME_LEN];
      size_t _len = strlcpy(name, keys[i], sizeof(name));
      if (_len < sizeof(name))
         menu_setting_video_display_suffix(displays, listed, keys[i],
               name + _len, sizeof(name) - _len);
      if (string_is_equal(keys[i], open))
         selected = (int)i;
      if (     i < d->count
            && string_is_equal(keys[i], d->key[i])
            && string_is_equal(name, d->name[i]))
         continue;
      strlcpy(d->key[i],  keys[i], sizeof(d->key[i]));
      strlcpy(d->name[i], name,    sizeof(d->name[i]));
      moved = true;
   }
   if (count != d->count)
      moved = true;
   d->count = count;

   if (count && !*open)
   {
      const char *main_key = video_driver_main_display_key();
      for (i = 0; i < count; i++)
         if (string_is_equal(keys[i], main_key))
            break;
      return companion_displays_select(d, page, i < count ? i : 0) || moved;
   }

   if (selected >= 0)
      own = hdr
         ? video_driver_hdr_display_slot(config_get_ptr(), keys[selected],
               NULL, 0, false) >= 0
         : video_driver_screen_layout_get(keys[selected], &values);
   if (selected != d->selected || own != d->own)
      moved = true;
   d->selected = selected;
   d->own      = own;
   return moved;
}
#else
bool companion_displays_select(companion_displays_t *d,
      enum companion_displays_page page, unsigned i)
{ (void)d; (void)page; (void)i; return false; }
bool companion_displays_refresh(companion_displays_t *d,
      enum companion_displays_page page)
{ (void)d; (void)page; return false; }
#endif

#ifdef HAVE_MENU
/* As menu_displaylist_build_list() picks the rows of
 * DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST */
static uint64_t companion_live_screens_state(void)
{
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned screens               = menu_setting_video_screens();
   uint64_t state                 = 1
      | (settings->uints.video_split_screens ? 2 : 0)
      | (video_st->screen_prefs.core_loaded  ? 4 : 0)
      | (video_st->screen_prefs.in_use       ? 8 : 0)
      | ((uint64_t)screens << 4)
      | ((uint64_t)(video_st->screens_insets & 0xff) << 8);
   for (i = 0; i < screens && i < video_st->views_screens.count; i++)
      if (video_st->views_screens.screens[i].show
            == RETRO_VIDEO_SCREEN_SHOW_LAYER)
         state |= (uint64_t)1 << (16 + i);
#ifdef HAVE_VIDEO_WINDOWS
   if (video_driver_test_all_flags(GFX_CTX_FLAGS_VIDEO_WINDOWS))
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      unsigned count;
      uint32_t names                         = 5381;
      const video_window_display_t *displays =
         video_driver_borrow_window_displays(&count);
      /* The Display rows' choices */
      for (i = 0; i < count; i++)
      {
         const char *c = key;
         video_windows_display_key(displays, i, key, sizeof(key));
         do
            names = names * 33 + (unsigned char)*c;
         while (*c++);
      }
      state |= (uint64_t)1 << 24
             | (uint64_t)((names ^ (names >> 16)) & 0xffff) << 48;
      if (settings->bools.video_windows_enable)
      {
         state |= (uint64_t)1 << 25;
#ifndef VIDEO_WINDOWS_PLACED
         for (i = 0; i < screens; i++)
         {
            video_screen_values_t values;
            if (!menu_setting_video_screen_window_own(i))
               continue;
            video_driver_screen_get(i, &values);
            state |= (uint64_t)(values.window_dims ? 3 : 1) << (32 + 2 * i);
         }
#endif
      }
   }
#endif
   return state;
}

uint64_t companion_live_list_state(enum companion_live_list list)
{
   if (list == COMPANION_LIVE_HDR)
   {
      if (!video_driver_hdr_menu_offered())
         return 0;
      return 1
         | (video_driver_hdr_any_display_on() ? 2 : 0)
         | (config_get_ptr()->bools.video_hdr_scanlines ? 4 : 0);
   }
   return companion_live_screens_state();
}

enum msg_hash_enums companion_game_layouts_label(void)
{
   switch (video_driver_game_layouts())
   {
      case VIDEO_GAME_LAYOUTS_CAN_SAVE:
         return MENU_ENUM_LABEL_VALUE_VIDEO_GAME_LAYOUTS_SAVE;
      case VIDEO_GAME_LAYOUTS_IN_USE:
         return MENU_ENUM_LABEL_VALUE_VIDEO_GAME_LAYOUTS_REMOVE;
      default:
         break;
   }
   return MSG_UNKNOWN;
}

bool companion_game_layouts_run(void)
{
   unsigned state = video_driver_game_layouts();
   return    state != VIDEO_GAME_LAYOUTS_NONE
          && menu_setting_video_game_layouts(
                state == VIDEO_GAME_LAYOUTS_CAN_SAVE);
}
#else
uint64_t companion_live_list_state(enum companion_live_list list)
{ (void)list; return 0; }
enum msg_hash_enums companion_game_layouts_label(void) { return MSG_UNKNOWN; }
bool companion_game_layouts_run(void) { return false; }
#endif
