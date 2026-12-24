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

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../menu_displaylist.h"
#include "../menu_input.h"
#include "../menu_setting.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "../menu_shader.h"
#endif

#include "../../configuration.h"
#include "../../file_path_special.h"
#include "../../tasks/task_content.h"
#include "../../tasks/tasks_internal.h"
#include "../../core.h"
#include "../../core_info.h"
#include "../../core_option_manager.h"
#ifdef HAVE_CHEATS
#include "../../cheat_manager.h"
#endif
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../paths.h"
#include "../../performance_counters.h"
#include "../../playlist.h"
#include "../../manual_content_scan.h"
#include "../../msg_hash_lbl_str.h"

#include "../../audio/audio_driver.h"
#include "../../input/input_remapping.h"

#include "../../config.def.h"

#ifdef HAVE_BLUETOOTH
#include "../../bluetooth/bluetooth_driver.h"
#endif

#ifdef HAVE_NETWORKING
#include "../../core_updater_list.h"
#endif

#ifdef HAVE_CORE_SIGNATURES
#include "../../core_trust_runtime.h"
#endif

#ifndef BIND_ACTION_START
#define BIND_ACTION_START(cbs, name) (cbs)->action_start = (name)
#endif

/* Forward declarations */
int generic_action_ok_command(enum event_command cmd);
int action_ok_push_playlist_manager_settings(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx);
int action_ok_push_core_information_list(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx);

#ifdef HAVE_AUDIOMIXER
static int action_start_audio_mixer_stream_volume(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned offset = (type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN);
   if (offset < AUDIO_MIXER_MAX_STREAMS)
      audio_driver_mixer_set_stream_volume(offset, 1.0f);
   return 0;
}
#endif

static int action_start_remap_file_info(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st            = menu_state_get_ptr();
   const char *directory_input_remapping = config_get_ptr()->paths.directory_input_remapping;
   rarch_system_info_t *sys_info         = &runloop_state_get_ptr()->system;

   input_remapping_deinit(false);
   input_remapping_set_defaults(false);
   config_load_remap(directory_input_remapping, sys_info);

   /* Refresh menu */
   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;

   return 0;
}

static int action_start_override_file_info(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   uint8_t before[MAX_USERS];
   struct menu_state *menu_st      = menu_state_get_ptr();
   rarch_system_info_t *sys_info   = &runloop_state_get_ptr()->system;
   input_config_plays_as_players(before);
   config_load_override(sys_info);
   input_autoconfigure_plays_as_reread(before);

   /* Refresh menu */
   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_start_shader_preset_file_info(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   const char *current = video_shader_get_current_shader_preset();
   command_set_shader(NULL, current);
#endif
   return 0;
}

static int action_start_shader_parameters(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   generic_action_ok_displaylist_push(
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PARAMETERS),
         NULL,
         MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS_STR,
         MENU_SETTING_ACTION,
         idx, 0, ACTION_OK_DL_GENERIC);
#endif
   return 0;
}

static int action_start_video_filter_file_load(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (!settings)
      return -1;

   if (*settings->paths.path_softfilter_plugin)
   {
      struct menu_state *menu_st      = menu_state_get_ptr();
      /* Unload video filter; the driver gets the core's frames */
      settings->paths.path_softfilter_plugin[0] = '\0';
#ifdef HAVE_VIDEO_FILTER
      video_driver_filter_free();
      video_driver_filter_apply();
#endif

      /* Refresh menu */
      menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                      |  MENU_ST_FLAG_PREVENT_POPULATE;
   }

   return 0;
}

static int action_start_audio_dsp_plugin_file_load(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (!settings)
      return -1;

   if (*settings->paths.path_audio_dsp_plugin)
   {
      struct menu_state *menu_st      = menu_state_get_ptr();
      /* Unload DSP plugin filter */
      settings->paths.path_audio_dsp_plugin[0] = '\0';
      command_event(CMD_EVENT_DSP_FILTER_INIT, NULL);

      /* Refresh menu */
      menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                      |  MENU_ST_FLAG_PREVENT_POPULATE;
   }

   return 0;
}

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
static int action_start_vulkan_driver_path(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (!settings)
      return -1;

   if (*settings->paths.path_vulkan_driver)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      configuration_set_string(settings,
            settings->paths.path_vulkan_driver, "");
      /* Rebinds the sublabel too */
      menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                 |  MENU_ST_FLAG_PREVENT_POPULATE;
   }

   return 0;
}
#endif

static int generic_action_start_performance_counters(struct retro_perf_counter **counters,
      unsigned offset, unsigned type, const char *label)
{
   if (counters[offset])
   {
      counters[offset]->total    = 0;
      counters[offset]->call_cnt = 0;
   }

   return 0;
}

static int action_start_performance_counters_core(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct retro_perf_counter **counters = retro_get_perf_counter_libretro();
   unsigned offset = type - MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN;

   return generic_action_start_performance_counters(counters, offset, type, label);
}

static int action_start_performance_counters_frontend(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct retro_perf_counter **counters = retro_get_perf_counter_rarch();
   unsigned offset = type - MENU_SETTINGS_PERF_COUNTERS_BEGIN;
   return generic_action_start_performance_counters(counters, offset, type, label);
}

static int action_start_input_desc(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings          = config_get_ptr();
   rarch_system_info_t *sys_info = &runloop_state_get_ptr()->system;

   if (settings && sys_info)
   {
      unsigned user_idx    = (type - MENU_SETTINGS_INPUT_DESC_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
      unsigned btn_idx     = (type - MENU_SETTINGS_INPUT_DESC_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;
      unsigned mapped_port = input_remapping_user_port(user_idx);

      if (     (user_idx    >= MAX_USERS)
            || (mapped_port >= MAX_USERS)
            || (btn_idx     >= RARCH_CUSTOM_BIND_LIST_END))
         return 0;

      /* Check whether core has defined this input */
      if (sys_info->input_desc_btn[mapped_port][btn_idx] && *sys_info->input_desc_btn[mapped_port][btn_idx])
      {
         input_config_set_remap_id(user_idx, btn_idx, btn_idx);
      }
      else
         input_config_set_remap_id(user_idx, btn_idx, RARCH_UNMAPPED);
   }

   return 0;
}

static int action_start_input_desc_kbd(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (settings)
   {
      unsigned user_idx = (type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
      unsigned btn_idx  = (type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;

      if ((user_idx >= MAX_USERS) || (btn_idx >= RARCH_CUSTOM_BIND_LIST_END))
         return 0;

      /* By default, inputs are unmapped */
      settings->uints.input_keymapper_ids[user_idx][btn_idx] = RETROK_FIRST;
   }

   return 0;
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static int action_start_shader_action_parameter_generic(
      unsigned type, unsigned offset)
{
   video_shader_ctx_t shader_info;
   struct video_shader_parameter *param = NULL;
   unsigned parameter                   = type - offset;

   video_shader_driver_get_current_shader(&shader_info);

   if (!shader_info.data)
      return 0;

   /* Reset to initial via the driver-level setter; initial and the
    * range are stable outside set_shader's blocking window. */
   param          = &shader_info.data->parameters
      [parameter];
   video_shader_driver_set_parameter(shader_info.data, parameter,
         MIN(MAX(param->minimum, param->initial), param->maximum));

   return menu_shader_manager_clear_parameter(menu_shader_get(), parameter);
}

static int action_start_shader_action_parameter(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return action_start_shader_action_parameter_generic(type, MENU_SETTINGS_SHADER_PARAMETER_0);
}

static int action_start_shader_action_preset_parameter(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return action_start_shader_action_parameter_generic(type, MENU_SETTINGS_SHADER_PRESET_PARAMETER_0);
}

static int action_start_shader_pass(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu       = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   menu->scratchpad.unsigned_var = type - MENU_SETTINGS_SHADER_PASS_0;

   menu_shader_manager_clear_pass_path(menu_shader_get(),
         menu->scratchpad.unsigned_var);

   return 0;
}

static int action_start_shader_scale_pass(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pass                         = type - MENU_SETTINGS_SHADER_PASS_SCALE_0;

   menu_shader_manager_clear_pass_scale(menu_shader_get(), pass);

   return 0;
}

static int action_start_shader_filter_pass(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pass                         = type - MENU_SETTINGS_SHADER_PASS_FILTER_0;
   return menu_shader_manager_clear_pass_filter(menu_shader_get(), pass);
}

#ifdef HAVE_SLANG
static int action_start_shader_simulated_res_pass(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned pass = type - MENU_SETTINGS_SHADER_PASS_SIMULATED_RES_0;
   struct video_shader *shader = menu_shader_get();

   if (!shader || pass >= shader->passes)
      return -1;

   shader->pass[pass].use_simulated_res = (pass == 0);
   shader->flags                       |= SHDR_FLAG_MODIFIED;

   return 0;
}
#endif
#endif

static int action_start_netplay_mitm_server(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   configuration_set_string(settings,
         settings->arrays.netplay_mitm_server,
         DEFAULT_NETPLAY_MITM_SERVER);
   return 0;
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static int action_start_shader_watch_for_changes(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   settings->bools.video_shader_watch_files = DEFAULT_VIDEO_SHADER_WATCH_FILES;
   return 0;
}

static int action_start_shader_num_passes(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return menu_shader_manager_clear_num_passes(menu_shader_get());
}
#endif

static int action_start_core_setting(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned core_idx               = type - MENU_SETTINGS_CORE_OPTION_START;
   core_option_manager_t *coreopts = NULL;

   if (retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts))
      core_option_manager_set_default(coreopts, core_idx, true);

   return 0;
}

static int action_start_playlist_association(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   /* Set default core path + name to DETECT */
   playlist_set_default_core_path(playlist, FILE_PATH_DETECT);
   playlist_set_default_core_name(playlist, FILE_PATH_DETECT);
   playlist_write_file(playlist);

   return 0;
}

static int action_start_playlist_label_display_mode(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   /* Set label display mode to the default */
   playlist_set_label_display_mode(playlist, LABEL_DISPLAY_MODE_DEFAULT);
   playlist_write_file(playlist);

   return 0;
}

static int action_start_playlist_right_thumbnail_mode(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   /* Set thumbnail_mode to default value */
   playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT, PLAYLIST_THUMBNAIL_MODE_DEFAULT);
   playlist_write_file(playlist);

   return 0;
}

static int action_start_playlist_left_thumbnail_mode(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   /* Set thumbnail_mode to default value */
   playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_LEFT, PLAYLIST_THUMBNAIL_MODE_DEFAULT);
   playlist_write_file(playlist);

   return 0;
}

static int action_start_state_slot(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();

   settings->ints.state_slot  = 0;

   if (menu_st->driver_ctx)
   {
      if (menu_st->driver_ctx->update_savestate_thumbnail_path)
         menu_st->driver_ctx->update_savestate_thumbnail_path(
               menu_st->userdata, (unsigned)menu_st->selection_ptr);
      if (menu_st->driver_ctx->update_savestate_thumbnail_image)
         menu_st->driver_ctx->update_savestate_thumbnail_image(menu_st->userdata);
   }

   return 0;
}

static int action_start_state_load(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   if (settings->bools.quick_menu_show_undo_save_load_state)
      return action_start_state_slot(path, label, type, idx, entry_idx);
   else
   {
      if (generic_action_ok_command(CMD_EVENT_UNDO_LOAD_STATE) == -1)
         return -1;
      return generic_action_ok_command(CMD_EVENT_RESUME);
   }

   return 0;
}

static int action_start_state_save(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   if (settings->bools.quick_menu_show_undo_save_load_state)
      return action_start_state_slot(path, label, type, idx, entry_idx);
   else
   {
      if (generic_action_ok_command(CMD_EVENT_UNDO_SAVE_STATE) == -1)
         return -1;
      return generic_action_ok_command(CMD_EVENT_RESUME);
   }

   return 0;
}

static int action_start_replay_slot(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;
   settings_t *settings       = config_get_ptr();

   settings->ints.replay_slot = 0;

   if (menu_st->driver_ctx)
   {
      if (menu_st->driver_ctx->update_savestate_thumbnail_path)
         menu_st->driver_ctx->update_savestate_thumbnail_path(
               menu_st->userdata, (unsigned)selection);
      if (menu_st->driver_ctx->update_savestate_thumbnail_image)
         menu_st->driver_ctx->update_savestate_thumbnail_image(menu_st->userdata);
   }

   return 0;
}

static int action_start_menu_wallpaper(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   settings->paths.path_menu_wallpaper[0] = '\0';

   /* Reset wallpaper by menu context rebuild */
   menu_driver_context_rebuild();

   return 0;
}

static int action_start_playlist_sort_mode(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   /* Set sort mode to the default */
   playlist_set_sort_mode(playlist, PLAYLIST_SORT_MODE_DEFAULT);
   playlist_write_file(playlist);

   return 0;
}

static int action_start_manual_content_scan_dir(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   /* Reset content directory */
   manual_content_scan_set_menu_content_dir("");
   /* Content Location's list drops the stored location's entry */
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_scan_method(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   manual_content_scan_set_menu_scan_method(MANUAL_CONTENT_SCAN_METHOD_AUTOMATIC);
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_scan_use_db(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   manual_content_scan_set_menu_scan_use_db(MANUAL_CONTENT_SCAN_USE_DB_STRICT);
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_scan_db_select(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   manual_content_scan_set_menu_scan_db_select(MANUAL_CONTENT_SCAN_SELECT_DB_AUTO, "");
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_manual_content_scan_system_name(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   /* Reset system name */
   manual_content_scan_set_menu_system_name(
         MANUAL_CONTENT_SCAN_SYSTEM_NAME_AUTO, "");
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_manual_content_scan_core_name(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   /* Reset core name */
   manual_content_scan_set_menu_core_name(
         MANUAL_CONTENT_SCAN_CORE_DETECT, "");
   return 0;
}

static int action_start_video_resolution(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned dims = 0;
   char desc[64] = {0};
#if defined(PS2)
   config_get_ptr()->uints.video_ps2_mode = 0;
#else
   settings_t *settings = config_get_ptr();

   /* The display's own mode */
   settings->uints.video_fullscreen_x = 0;
   settings->uints.video_fullscreen_y = 0;
#endif

   if (video_driver_get_video_output_size(&dims, desc, sizeof(desc)))
   {
      size_t _len;
      char msg[128];
#if defined(GEKKO) || defined(PS2) || defined(__PS3__)
      bool fullscreen = true;
#else
      /* The window state the frontend is in, as driver init reads it */
      bool fullscreen = config_get_ptr()->bools.video_fullscreen
            || (video_driver_get_disp_flags() & VIDEO_FLAG_FORCE_FULLSCREEN);
#endif
      msg[0] = '\0';

      /* PS3: the video output is configured at video init */
      generic_action_ok_command(CMD_EVENT_REINIT);
      video_driver_set_video_mode(dims, fullscreen);
#ifdef GEKKO
      if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
         _len = strlcpy_lit(msg, "Resetting to: DEFAULT", sizeof(msg));
      else
#endif
      {
         if (*desc)
            _len = snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SCREEN_RESOLUTION_RESETTING_DESC),
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), desc);
         else
            _len = snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SCREEN_RESOLUTION_RESETTING_NO_DESC),
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      }

      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   return 0;
}

static int action_start_load_core(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st  = menu_state_get_ptr();
   int ret                     = generic_action_ok_command(CMD_EVENT_UNLOAD_CORE);
   path_clear(RARCH_PATH_CORE_LAST);
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                               |  MENU_ST_FLAG_PREVENT_POPULATE;
   return ret;
}

static int action_start_restart_content(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path      = path_get(RARCH_PATH_CORE);
   const char *content_path   = path_get(RARCH_PATH_CONTENT);
   content_ctx_info_t content_info;

   content_info.argc          = 0;
   content_info.argv          = NULL;
   content_info.args          = NULL;
   content_info.environ_get   = NULL;

   return task_push_load_content_with_new_core_from_menu(
         core_path, content_path,
         &content_info,
         CORE_TYPE_PLAIN,
         NULL, NULL);
}

#ifdef HAVE_BLUETOOTH
static int action_start_bluetooth(const char *path, const char *label,
         unsigned menu_type, size_t idx, size_t entry_idx)
{
   driver_bluetooth_remove_device((unsigned)idx);

   return 0;
}
#endif

static int action_start_core_load(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   char core_path[PATH_MAX_LENGTH];

   fill_pathname_join_special(core_path,
         settings->paths.directory_libretro,
         path,
         sizeof(core_path));

   return action_ok_push_core_information_list(
         path_is_absolute(path) ? path : core_path,
         label, type, idx, entry_idx);
}

#ifdef HAVE_NETWORKING
static int action_start_core_updater_entry(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   core_updater_list_t *core_list         = core_updater_list_get_cached();
   const core_updater_list_entry_t *entry = NULL;

   /* If specified core is installed, go to core
    * information menu */
   if (   core_list
       && core_updater_list_get_filename(core_list, path, &entry)
       && (entry->local_core_path && *entry->local_core_path)
       && path_is_valid(entry->local_core_path))
      return action_ok_push_core_information_list(
            entry->local_core_path, label, type, idx, entry_idx);

   /* Otherwise do nothing */
   return 0;
}
#endif

static int action_start_core_lock(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path      = path;
   struct menu_state *menu_st = menu_state_get_ptr();
   int ret                    = 0;
   if (!core_path || !*core_path)
      return -1;
   /* Core should be unlocked by default
    * > If it is currently unlocked, do nothing */
   if (!core_info_get_core_lock(core_path, true))
      return ret;

   /* ...Otherwise, attempt to unlock it */
   if (!core_info_set_core_lock(core_path, false))
   {
      size_t _len;
      const char *core_name  = NULL;
      core_info_t *core_info = NULL;
      char msg[128];

      /* Need to fetch core name for error message */

      /* If core is found, use display name */
      if (core_info_find(core_path, &core_info) &&
          core_info->display_name)
         core_name = core_info->display_name;
      /* If not, use core file name */
      else
         core_name = path_basename_nocompression(core_path);

      /* Build error message */
      _len = strlcpy(msg, msg_hash_to_str(MSG_CORE_UNLOCK_FAILED), sizeof(msg));

      if (core_name && *core_name)
         _len += strlcpy(msg + _len, core_name, sizeof(msg) - _len);

      /* Generate log + notification */
      RARCH_ERR("[Core] %s\n", msg);

      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

      ret = -1;
   }

   /* Whenever lock status is changed, menu must be
    * refreshed - do this even in the event of an error,
    * since we don't want to leave the menu in an
    * undefined state */
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                               |  MENU_ST_FLAG_PREVENT_POPULATE;

   return ret;
}

#ifdef HAVE_CORE_SIGNATURES
static int action_start_core_signature_check(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   core_trust_runtime_set_checks(true);
   return 0;
}
#endif

static int action_start_core_set_standalone_exempt(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path = path;
   if (!core_path || !*core_path)
      return -1;
   /* Core should not be exempt by default
    * > If it is currently 'not exempt', do nothing */
   if (core_info_get_core_standalone_exempt(core_path))
   {
      /* ...Otherwise, attempt to unset the exempt flag */
      if (!core_info_set_core_standalone_exempt(core_path, false))
      {
         size_t _len;
         const char *core_name  = NULL;
         core_info_t *core_info = NULL;
         char msg[128];

         /* Need to fetch core name for error message */

         /* If core is found, use display name */
         if (core_info_find(core_path, &core_info) &&
               core_info->display_name)
            core_name = core_info->display_name;
         /* If not, use core file name */
         else
            core_name = path_basename_nocompression(core_path);

         /* Build error message */
         _len = strlcpy(msg,
               msg_hash_to_str(MSG_CORE_UNSET_STANDALONE_EXEMPT_FAILED),
               sizeof(msg));

         if (core_name && *core_name)
            _len += strlcpy(msg + _len, core_name, sizeof(msg) - _len);

         /* Generate log + notification */
         RARCH_ERR("[Core] %s\n", msg);

         runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

         return -1;
      }
   }

   return 0;
}

static int action_start_session_slot_clear(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (type >= MENU_SETTINGS_SESSION_SLOT_BASE
         && type <= MENU_SETTINGS_SESSION_SLOT_LAST)
      menu_session_setup_clear_rom(type - MENU_SETTINGS_SESSION_SLOT_BASE);
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_session_core_clear(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_session_setup_clear_core();
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_start_lookup_setting(
      const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return menu_setting_set(type, MENU_ACTION_START, false);
}

bool menu_cbs_start_resets_setting(const menu_file_list_cbs_t *cbs)
{
   return cbs && cbs->action_start == action_start_lookup_setting
         && menu_setting_start_resets(cbs->setting);
}

static int menu_cbs_init_bind_start_compare_label(menu_file_list_cbs_t *cbs)
{
   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_CORE_LIST:
         case MENU_ENUM_LABEL_CORE_LIST_UNLOAD:
            BIND_ACTION_START(cbs, action_start_load_core);
            break;
         case MENU_ENUM_LABEL_SESSION_ADD_ROM:
            BIND_ACTION_START(cbs, action_start_session_slot_clear);
            break;
         case MENU_ENUM_LABEL_SESSION_CORE:
            BIND_ACTION_START(cbs, action_start_session_core_clear);
            break;
         case MENU_ENUM_LABEL_RESTART_CONTENT:
            BIND_ACTION_START(cbs, action_start_restart_content);
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
         case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES:
            BIND_ACTION_START(cbs, action_start_shader_parameters);
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_FILE_INFO:
            BIND_ACTION_START(cbs, action_start_shader_preset_file_info);
            break;
         case MENU_ENUM_LABEL_REMAP_FILE_INFO:
            BIND_ACTION_START(cbs, action_start_remap_file_info);
            break;
         case MENU_ENUM_LABEL_OVERRIDE_FILE_INFO:
            BIND_ACTION_START(cbs, action_start_override_file_info);
            break;
         case MENU_ENUM_LABEL_VIDEO_FILTER:
            BIND_ACTION_START(cbs, action_start_video_filter_file_load);
            break;
         case MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN:
            BIND_ACTION_START(cbs, action_start_audio_dsp_plugin_file_load);
            break;
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         case MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH:
            BIND_ACTION_START(cbs, action_start_vulkan_driver_path);
            break;
#endif
         case MENU_ENUM_LABEL_VIDEO_SHADER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_START(cbs, action_start_shader_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_SCALE_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_START(cbs, action_start_shader_scale_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_FILTER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_START(cbs, action_start_shader_filter_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_RES_PASS:
#if defined(HAVE_SLANG)
            BIND_ACTION_START(cbs, action_start_shader_simulated_res_pass);
#endif
            break;
         case MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_START(cbs, action_start_shader_watch_for_changes);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_NUM_PASSES:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_START(cbs, action_start_shader_num_passes);
#endif
            break;
         case MENU_ENUM_LABEL_SCREEN_RESOLUTION:
            BIND_ACTION_START(cbs, action_start_video_resolution);
            break;
         case MENU_ENUM_LABEL_NETPLAY_MITM_SERVER:
            BIND_ACTION_START(cbs, action_start_netplay_mitm_server);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE:
            BIND_ACTION_START(cbs, action_start_playlist_association);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE:
            BIND_ACTION_START(cbs, action_start_playlist_label_display_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE:
            BIND_ACTION_START(cbs, action_start_playlist_right_thumbnail_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE:
            BIND_ACTION_START(cbs, action_start_playlist_left_thumbnail_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE:
            BIND_ACTION_START(cbs, action_start_playlist_sort_mode);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR:
            BIND_ACTION_START(cbs, action_start_manual_content_scan_dir);
            break;
         case MENU_ENUM_LABEL_SCAN_METHOD:
            BIND_ACTION_START(cbs, action_start_scan_method);
            break;
         case MENU_ENUM_LABEL_SCAN_USE_DB:
            BIND_ACTION_START(cbs, action_start_scan_use_db);
            break;
         case MENU_ENUM_LABEL_SCAN_DB_SELECT:
            BIND_ACTION_START(cbs, action_start_scan_db_select);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
            BIND_ACTION_START(cbs, action_start_manual_content_scan_system_name);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_CORE_NAME:
            BIND_ACTION_START(cbs, action_start_manual_content_scan_core_name);
            break;
#ifdef HAVE_BLUETOOTH
         case MENU_ENUM_LABEL_CONNECT_BLUETOOTH:
            BIND_ACTION_START(cbs, action_start_bluetooth);
            break;
#endif
         case MENU_ENUM_LABEL_STATE_SLOT:
            BIND_ACTION_START(cbs, action_start_state_slot);
            break;
         case MENU_ENUM_LABEL_REPLAY_SLOT:
            BIND_ACTION_START(cbs, action_start_replay_slot);
            break;
         case MENU_ENUM_LABEL_MENU_WALLPAPER:
            BIND_ACTION_START(cbs, action_start_menu_wallpaper);
            break;
         case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
         case MENU_ENUM_LABEL_GOTO_FAVORITES:
         case MENU_ENUM_LABEL_GOTO_IMAGES:
         case MENU_ENUM_LABEL_GOTO_MUSIC:
         case MENU_ENUM_LABEL_GOTO_VIDEO:
            BIND_ACTION_START(cbs, action_ok_push_playlist_manager_settings);
            break;
         default:
            return -1;
      }
   }
   else
      return -1;

   return 0;
}

static int menu_cbs_init_bind_start_compare_type(menu_file_list_cbs_t *cbs,
      unsigned type)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   if (     type >= MENU_SETTINGS_SHADER_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PARAMETER_LAST)
   {
      BIND_ACTION_START(cbs, action_start_shader_action_parameter);
   }
   else if (type >= MENU_SETTINGS_SHADER_PRESET_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PRESET_PARAMETER_LAST)
   {
      BIND_ACTION_START(cbs, action_start_shader_action_preset_parameter);
   }
   else
#endif
   if (     type >= MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN
         && type <= MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_END)
   {
      BIND_ACTION_START(cbs, action_start_performance_counters_core);
   }
   else if (type >= MENU_SETTINGS_INPUT_DESC_BEGIN
         && type <= MENU_SETTINGS_INPUT_DESC_END)
   {
      BIND_ACTION_START(cbs, action_start_input_desc);
   }
   else if (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN
         && type <= MENU_SETTINGS_INPUT_DESC_KBD_END)
   {
      BIND_ACTION_START(cbs, action_start_input_desc_kbd);
   }
   else if (type >= MENU_SETTINGS_PERF_COUNTERS_BEGIN
         && type <= MENU_SETTINGS_PERF_COUNTERS_END)
   {
      BIND_ACTION_START(cbs, action_start_performance_counters_frontend);
   }
   else if (   (type >= MENU_SETTINGS_CORE_OPTION_START)
            && (type < MENU_SETTINGS_CHEEVOS_START))
   {
      BIND_ACTION_START(cbs, action_start_core_setting);
   }
   else if (   (type >= MENU_SETTINGS_SESSION_SLOT_BASE)
            && (type <= MENU_SETTINGS_SESSION_SLOT_LAST))
   {
      BIND_ACTION_START(cbs, action_start_session_slot_clear);
   }
   else
   {
      switch (type)
      {
         case MENU_SETTINGS_SESSION_CORE:
            BIND_ACTION_START(cbs, action_start_session_core_clear);
            break;
         case FILE_TYPE_PLAYLIST_COLLECTION:
            BIND_ACTION_START(cbs, action_ok_push_playlist_manager_settings);
            break;
         case FILE_TYPE_CORE:
            BIND_ACTION_START(cbs, action_start_core_load);
            break;
#ifdef HAVE_NETWORKING
         case FILE_TYPE_DOWNLOAD_CORE:
            BIND_ACTION_START(cbs, action_start_core_updater_entry);
            break;
#endif
         case MENU_SETTING_ACTION_CORE_LOCK:
            BIND_ACTION_START(cbs, action_start_core_lock);
            break;
#ifdef HAVE_CORE_SIGNATURES
         case MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK:
            BIND_ACTION_START(cbs, action_start_core_signature_check);
            break;
#endif
         case MENU_SETTING_ACTION_CORE_SET_STANDALONE_EXEMPT:
            BIND_ACTION_START(cbs, action_start_core_set_standalone_exempt);
            break;
         case MENU_SETTING_ACTION_SAVESTATE:
            BIND_ACTION_START(cbs, action_start_state_save);
            break;
         case MENU_SETTING_ACTION_LOADSTATE:
            BIND_ACTION_START(cbs, action_start_state_load);
            break;
         case MENU_SETTING_ACTION_PLAYREPLAY:
         case MENU_SETTING_ACTION_RECORDREPLAY:
         case MENU_SETTING_ACTION_HALTREPLAY:
            BIND_ACTION_START(cbs, action_start_replay_slot);
            break;
         default:
            return -1;
      }
   }

   return 0;
}

int menu_cbs_init_bind_start(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

#ifdef HAVE_AUDIOMIXER
   if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN
         && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_END)
   {
      BIND_ACTION_START(cbs, action_start_audio_mixer_stream_volume);
      return 0;
   }
#endif

   BIND_ACTION_START(cbs, action_start_lookup_setting);

   if (menu_cbs_init_bind_start_compare_label(cbs) == 0)
      return 0;

   if (menu_cbs_init_bind_start_compare_type(cbs, type) == 0)
      return 0;

   return -1;
}
