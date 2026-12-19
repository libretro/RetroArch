/*  RetroArch - A frontend for libretro.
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

#include <compat/strl.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../../file_path_special.h"
#ifdef HAVE_CHEATS
#include "../../cheat_manager.h"
#endif

#ifndef BIND_ACTION_LABEL
#define BIND_ACTION_LABEL(cbs, name) (cbs)->action_label = (name)
#endif

#define FILL_LABEL_MACRO(func, lbl) \
static int (func)(file_list_t *list, unsigned type, unsigned i, const char *label, const char *path, char *s, size_t len) \
{ \
   strlcpy(s, msg_hash_to_str(lbl), len); \
   return 0; \
}

static int action_bind_label_generic(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   return 0;
}

const char *menu_cbs_get_file_caption(const struct item_file *item)
{
   const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)item->actiondata;
   if (!cbs || cbs->setting || cbs->action_sublabel
         || cbs->file_extension_state != MENU_FILE_BROWSER_EXTENSION_STATE_FULL
         || (cbs->action_label && cbs->action_label != action_bind_label_generic)
         || !menu_entry_is_filename(item->type))
      return NULL;
   return item->path;
}

FILL_LABEL_MACRO(action_bind_label_rdb_entry_detail,         MENU_ENUM_LABEL_VALUE_RDB_ENTRY_DETAIL)
FILL_LABEL_MACRO(action_bind_label_internal_memory,          MSG_INTERNAL_STORAGE)
FILL_LABEL_MACRO(action_bind_label_removable_storage,        MSG_REMOVABLE_STORAGE)
FILL_LABEL_MACRO(action_bind_label_external_application_dir, MSG_EXTERNAL_APPLICATION_DIR)
FILL_LABEL_MACRO(action_bind_label_application_dir,          MSG_APPLICATION_DIR)
#if defined(VIDEO_WINDOWS_PLACED)
FILL_LABEL_MACRO(action_bind_label_video_windows_enable_android, MENU_ENUM_LABEL_VALUE_VIDEO_WINDOWS_ENABLE_ANDROID)
#endif

static int action_bind_label_playlist_collection_entry(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   if (path && *path)
   {
      const char *playlist_file = path_basename_nocompression(path);

      if (playlist_file && *playlist_file)
      {
         if (string_is_equal_noncase(path_get_extension(playlist_file),
                  "lpl"))
         {
            if (string_is_equal(playlist_file, FILE_PATH_CONTENT_HISTORY))
               strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB), len);
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_FAVORITES))
               strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB), len);
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_IMAGE_HISTORY))
               strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB), len);
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_MUSIC_HISTORY))
               strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB), len);
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_VIDEO_HISTORY))
               strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB), len);
            else
               fill_pathname(s, playlist_file, "", len);
         }
         /* This should never happen, but if it does just set
          * the label to the file name (it's better than nothing...) */
         else
            strlcpy(s, playlist_file, len);
      }
   }

   return 0;
}

#ifdef HAVE_CHEATS
static int action_bind_label_cheat_browse_address(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   snprintf(s, len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_BROWSE_MEMORY), cheat_manager_state.browse_address);
   return 0;
}
#endif

/* A screen's Display: "Display" on its page, the screen itself in Game
 * Screens */
static int action_bind_label_video_screen_display(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
   if (     video_driver_test_all_flags(GFX_CTX_FLAGS_VIDEO_WINDOWS)
         && config_get_ptr()->bools.video_windows_enable)
   {
      strlcpy(s, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_DISPLAY), len);
      return 0;
   }
#endif
   video_driver_screen_label(
         (unsigned)(cbs->enum_idx - MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SETTINGS),
         s, len);
   return 0;
}

/* A screen's rows after its Display row, without "Game Screen N" */
static int action_bind_label_video_screen_page(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   static const enum msg_hash_enums rows[][2] = {
      { MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_CORNER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_SIZE },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_OPACITY },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_SHADER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_FILTER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_INTEGER },
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_FULLSCREEN },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_WINDOW_X },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_WINDOW_Y },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_WINDOW_WIDTH },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_WINDOW_HEIGHT }
#endif
   };
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   unsigned r;
   for (r = 0; r < ARRAY_SIZE(rows); r++)
      if (     cbs->enum_idx >= rows[r][0]
            && cbs->enum_idx <= rows[r][0] + RETRO_VIDEO_VIEWS_MAX)
      {
         strlcpy(s, msg_hash_to_str(rows[r][1]), len);
         break;
      }
   return 0;
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
/* Game Screens' row for a screen, as the core names it */
static int action_bind_label_video_screen_settings(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   video_driver_screen_label(
         (unsigned)(cbs->enum_idx - MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SETTINGS),
         s, len);
   return 0;
}
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* Video > HDR's row for a display: the display as a Display row names
 * it, kept in its path when the list was built; the label is drawn on
 * the video thread under threaded video, where the list is not read */
static int action_bind_label_video_hdr_display(
      file_list_t *list,
      unsigned type, unsigned i,
      const char *label, const char *path,
      char *s, size_t len)
{
   if (path)
      strlcpy(s, path, len);
   return 0;
}
#endif

int menu_cbs_init_bind_label(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   BIND_ACTION_LABEL(cbs, action_bind_label_generic);

   if (cbs->enum_idx == MSG_UNKNOWN)
      return 0;

   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY_LAST)
   {
      BIND_ACTION_LABEL(cbs, action_bind_label_video_screen_display);
      return 0;
   }
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER_LAST)
   {
      BIND_ACTION_LABEL(cbs, action_bind_label_video_screen_page);
      return 0;
   }
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT_LAST)
   {
      BIND_ACTION_LABEL(cbs, action_bind_label_video_screen_page);
      return 0;
   }
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_LAST)
   {
      BIND_ACTION_LABEL(cbs, action_bind_label_video_screen_settings);
      return 0;
   }
#endif
#ifdef HAVE_VIDEO_WINDOWS
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_LAST)
   {
      BIND_ACTION_LABEL(cbs, action_bind_label_video_hdr_display);
      return 0;
   }
#endif

   switch (cbs->enum_idx)
   {
      case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
      case MENU_ENUM_LABEL_GOTO_FAVORITES:
      case MENU_ENUM_LABEL_GOTO_IMAGES:
      case MENU_ENUM_LABEL_GOTO_MUSIC:
      case MENU_ENUM_LABEL_GOTO_VIDEO:
      case MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SETTINGS:
         BIND_ACTION_LABEL(cbs, action_bind_label_playlist_collection_entry);
         break;
      case MENU_ENUM_LABEL_CHEAT_BROWSE_MEMORY:
#ifdef HAVE_CHEATS
         BIND_ACTION_LABEL(cbs, action_bind_label_cheat_browse_address);
#endif
         break;
      case MSG_INTERNAL_STORAGE:
         BIND_ACTION_LABEL(cbs, action_bind_label_internal_memory);
         break;
      case MSG_REMOVABLE_STORAGE:
         BIND_ACTION_LABEL(cbs, action_bind_label_removable_storage);
         break;
      case MSG_APPLICATION_DIR:
         BIND_ACTION_LABEL(cbs, action_bind_label_application_dir);
         break;
      case MSG_EXTERNAL_APPLICATION_DIR:
         BIND_ACTION_LABEL(cbs, action_bind_label_external_application_dir);
         break;
      case MENU_ENUM_LABEL_RDB_ENTRY_DETAIL:
         BIND_ACTION_LABEL(cbs, action_bind_label_rdb_entry_detail);
         break;
      case MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE:
#if defined(VIDEO_WINDOWS_PLACED)
         BIND_ACTION_LABEL(cbs, action_bind_label_video_windows_enable_android);
#endif
         break;
      default:
         break;
   }

   return 0;
}
