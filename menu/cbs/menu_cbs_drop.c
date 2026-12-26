/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Daniel De Matteis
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
#include <formats/image.h>
#include <string/stdstring.h>

#include "../menu_driver.h"
#include "../menu_displaylist.h"
#include "../menu_cbs.h"
#include "../menu_setting.h"
#include "../../manual_content_scan.h"
#include "../../tasks/tasks_internal.h"
#include "../../frontend/frontend_driver.h"
#include "../../paths.h"
#include "../../msg_hash_lbl_str.h"
#include "../../retroarch.h"

#ifndef BIND_ACTION_DROP
#define BIND_ACTION_DROP(cbs, name) (cbs)->action_drop = (name)
#endif

static int action_drop_setting_path(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   rarch_setting_t *setting = menu_setting_find(label);
   if (count != 1 || !menu_path_setting_store(setting, first_path))
      return -1;
   return menu_path_setting_apply(setting);
}

static int action_drop_content_location(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   const char *location = first_path;
   int stat;
   if (count != 1 || strlen(location) >= PATH_MAX_LENGTH)
      return -1;
   stat = path_stat(location);
   if (!(stat & RETRO_VFS_STAT_IS_VALID))
      return -1;
   return manual_content_scan_set_menu_content_dir_kind(location,
         (stat & RETRO_VFS_STAT_IS_DIRECTORY) ? MANUAL_CONTENT_SCAN_PATH_FOLDER
         : MANUAL_CONTENT_SCAN_PATH_FILE) ? 0 : -1;
}

static int action_drop_content_scan(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   manual_content_scan_saved_t *saved;
   bool started;
   if (task_dbscan_chain_refuse())
      return -1;
   saved = manual_content_scan_save_settings();
   if (!saved)
      return -1;
   manual_content_scan_reset_settings();
   started = action_drop_content_location(path, label, type, idx, entry_idx,
         first_path, count) == 0 && task_push_manual_content_scan(true, NULL, NULL);
   manual_content_scan_restore_settings(saved);
   return started ? 0 : -1;
}

static bool menu_drop_is_core(const char *file)
{
   char extensions[32], ext[16];
   size_t ext_len = strlcpy(ext, path_get_extension(file), sizeof(ext));
   size_t len = frontend_driver_get_core_extension(extensions, sizeof(extensions));
   return len && len < sizeof(extensions) && ext_len && ext_len < sizeof(ext)
         && string_ext_list_find(extensions, len, string_to_lower(ext), ext_len);
}

static int action_drop_load_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   const char *file = first_path;
   if (count != 1 || !menu_drop_is_core(file)
         || !path_is_valid(file) || path_is_directory(file))
      return -1;
   return menu_load_core_path(file);
}

static int action_drop_session(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   struct menu_state *menu = menu_state_get_ptr();
   const char *file = first_path;
   if (count != 1 || strlen(file) >= PATH_MAX_LENGTH
         || !path_is_valid(file) || path_is_directory(file)
         || menu_drop_is_core(file) != (type == MENU_SETTINGS_SESSION_CORE))
      return -1;

   if (type == MENU_SETTINGS_SESSION_CORE)
      menu_session_setup_set_core(file, NULL);
   else if (!menu_session_setup_set_rom(type - MENU_SETTINGS_SESSION_SLOT_BASE, file))
      return -1;

   menu->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

int menu_load_content_file(const char *file, const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx, bool file_reference)
{
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;

   if (     !menu
         || !path_is_valid(file))
      return -1;

   if (path_is_directory(file))
   {
      filebrowser_set_type(FILEBROWSER_SELECT_FILE);
      return generic_action_ok_displaylist_push(path, file, MENU_ENUM_LABEL_FAVORITES_STR,
            FILE_TYPE_DIRECTORY, idx, entry_idx, ACTION_OK_DL_CONTENT_LIST);
   }

   /* Movies need the same player activation as picking the file in
    * its directory, even if a core was previously selected. */
   if (image_texture_get_type(file) == IMAGE_TYPE_WEBM && menu_driver_media_open(file))
      return 0;

#ifdef HAVE_IMAGEVIEWER
   if (file_reference && retroarch_builtin_core_type(file) == CORE_TYPE_IMAGEVIEWER)
      return menu_driver_open_external_image(file) ? 0 : menu_load_content_path(file, CORE_TYPE_IMAGEVIEWER);
#else
   if (file_reference && config_get_ptr()->bools.multimedia_builtin_imageviewer_enable
         && path_is_media_type(file) == RARCH_CONTENT_IMAGE
         && menu_driver_open_external_image(file))
      return 0;
#endif
#ifdef HAVE_DYNAMIC
   /* Load Core can select a library outside the scanned core directory. */
   if (!path_is_empty(RARCH_PATH_CORE_LAST) && !path_is_empty(RARCH_PATH_CORE)
         && !config_get_ptr()->bools.core_suggest_always)
      return menu_load_content_path(file, CORE_TYPE_PLAIN);
#endif
   {
      enum rarch_core_type builtin = retroarch_builtin_core_type(file);
      if (builtin != CORE_TYPE_PLAIN)
         return menu_load_content_path(file, builtin);
   }

   fill_pathname_basedir(menu->scratch2_buf, file,
         sizeof(menu->scratch2_buf));
   strlcpy(menu->scratch_buf, path_basename(file),
         sizeof(menu->scratch_buf));

   return action_ok_load_archive_detect_core(path, label, type,
         idx, entry_idx);
}

static int action_drop_load_content(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   return menu_load_content_file(first_path, path,
         label, type, idx, entry_idx, true);
}

#ifdef HAVE_AUDIOMIXER
static int action_drop_mixer_slot(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx,
      const char *first_path, size_t count)
{
   return count == 1 && menu_mixer_load_slot(
         type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN, first_path)
         ? 0 : -1;
}
#endif

int menu_cbs_init_bind_drop(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   if (type == MENU_SETTINGS_SESSION_CORE
         || (type >= MENU_SETTINGS_SESSION_SLOT_BASE && type <= MENU_SETTINGS_SESSION_SLOT_LAST))
   {
      BIND_ACTION_DROP(cbs, action_drop_session);
      return 0;
   }

#ifdef HAVE_AUDIOMIXER
   if (type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN < AUDIO_MIXER_MAX_STREAMS)
   {
      BIND_ACTION_DROP(cbs, action_drop_mixer_slot);
      return 0;
   }
#endif
   if (cbs->enum_idx == MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST)
   {
      BIND_ACTION_DROP(cbs, action_drop_content_scan);
      return 0;
   }

   if (cbs->enum_idx == MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR)
   {
      BIND_ACTION_DROP(cbs, action_drop_content_location);
      return 0;
   }

   if (menu_path_setting_supported(cbs->setting))
   {
      BIND_ACTION_DROP(cbs, action_drop_setting_path);
      return 0;
   }

   if (cbs->enum_idx == MENU_ENUM_LABEL_CORE_LIST)
   {
      BIND_ACTION_DROP(cbs, action_drop_load_core);
      return 0;
   }

   if (cbs->enum_idx == MENU_ENUM_LABEL_LOAD_CONTENT_LIST)
   {
      BIND_ACTION_DROP(cbs, action_drop_load_content);
      return 0;
   }

   BIND_ACTION_DROP(cbs, NULL);

   return -1;
}
