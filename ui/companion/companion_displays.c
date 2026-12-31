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
#include "../../menu/menu_cbs.h"
#include "../../runloop.h"
#endif

#if defined(HAVE_MENU) && defined(HAVE_VIDEO_WINDOWS)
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
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_GAP,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_ROTATION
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
static uint32_t companion_mix(uint32_t sum, uint32_t value)
{
   return (sum ^ value) * 16777619u;
}

uint32_t companion_lists_generation(void)
{
   unsigned i;
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t sum                   = 2166136261u;
   sum = companion_mix(sum, menu_setting_changes());
   sum = companion_mix(sum, video_driver_get_disp_flags());
   sum = companion_mix(sum, runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING);
   sum = companion_mix(sum, (uint32_t)(uintptr_t)video_st->data);
   sum = companion_mix(sum, video_st->screens_insets);
   sum = companion_mix(sum, menu_setting_video_screens()
         | (video_st->screen_prefs.core_loaded ? 0x100 : 0)
         | (video_st->screen_prefs.in_use      ? 0x200 : 0));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      sum = companion_mix(sum, (uint32_t)video_driver_screen_shown_stamp(i));
#ifdef HAVE_VIDEO_WINDOWS
   sum = companion_mix(sum, video_driver_window_displays_taken());
#endif
   return sum;
}

static bool companion_list_has(const enum msg_hash_enums *entries,
      size_t count, enum msg_hash_enums entry)
{
   size_t i;
   for (i = 0; i < count; i++)
      if (entries[i] == entry)
         return true;
   return false;
}

rarch_setting_t *companion_list_next(const menu_rows_t *list,
      const companion_list_part_t *part, size_t *i)
{
   bool in = *i || !part || part->from == MSG_UNKNOWN;
   while (*i < list->size)
   {
      rarch_setting_t *setting;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[(*i)++].actiondata;
      enum msg_hash_enums entry       = cbs
         ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      if (entry == MSG_UNKNOWN)
         continue;
      if (part)
      {
         if (!in && !(in = (entry == part->from)))
            continue;
         if (entry == part->to)
         {
            *i = list->size;
            break;
         }
         if (   (part->only_count
                  && !companion_list_has(part->only, part->only_count, entry))
               || companion_list_has(part->skip, part->skip_count, entry))
            continue;
      }
      if ((setting = menu_setting_find_enum(entry)))
         return setting;
   }
   return NULL;
}

uint32_t companion_list_stamp(const menu_rows_t *list,
      const companion_list_part_t *part)
{
   const rarch_setting_t *setting;
   size_t i     = 0;
   uint32_t sum = 2166136261u;
   while ((setting = companion_list_next(list, part, &i)))
   {
      sum = companion_mix(sum, (uint32_t)setting->enum_idx);
      if (setting->type == ST_STRING_OPTIONS && setting->aux.values)
      {
         const char *c = setting->aux.values;
         while (*c)
            sum = companion_mix(sum, (unsigned char)*c++);
      }
   }
   return sum;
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
uint32_t companion_lists_generation(void) { return 0; }
struct rarch_setting *companion_list_next(const struct menu_rows *list,
      const companion_list_part_t *part, size_t *i)
{ (void)list; (void)part; (void)i; return NULL; }
uint32_t companion_list_stamp(const struct menu_rows *list,
      const companion_list_part_t *part)
{ (void)list; (void)part; return 0; }
enum msg_hash_enums companion_game_layouts_label(void) { return MSG_UNKNOWN; }
bool companion_game_layouts_run(void) { return false; }
#endif
