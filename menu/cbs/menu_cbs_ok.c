/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2016-2019 - Andrés Suárez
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

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <math.h>
#include <compat/strl.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif
#include <file/file_path.h>
#include <file/archive_mount.h>
#include <encodings/crc32.h>
#include <string/stdstring.h>
#include <string/rstrtod.h>
#include <streams/file_stream.h>

#ifdef HAVE_NETWORKING
#include <net/net_http.h>
#endif

#include <vfs/vfs_implementation.h>
#ifdef HAVE_CDROM
#include <vfs/vfs_implementation_cdrom.h>
#endif
#ifdef HAVE_SMBCLIENT
#include "../vfs/vfs_implementation_smb.h"
#endif

#ifdef HAVE_DISCORD
#include "../../network/discord.h"
#endif

#include "../../config.def.h"
#include "../../gfx/gfx_surface.h"
#include "../../gfx/gfx_thumbnail_results.h"
#ifdef HAVE_GFX_WIDGETS
#include "../../gfx/gfx_widgets.h"
#endif
#include "../../driver.h"
#include "../../file_path_special.h"

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../menu_displaylist.h"
#include "../menu_entries.h"
#include "../menu_setting.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "../menu_shader.h"
#endif
#include "../menu_input.h"
#include "../menu_media_browser.h"

#include "../../core.h"
#include "../../configuration.h"
#include "../../input/overlay_v2_builtin.h"
#include "../../input/overlay_editor.h"
#include "../../input/input_driver.h"
#include "../../core_info.h"
#include "../../core_session.h"
#include "../../audio/audio_driver.h"
#include "../../record/record_driver.h"
#ifdef HAVE_PYROWAVE
#include "../../record/record_pyrowave_lan.h"
#include "../../record/record_pyrowave_receiver.h"
#endif
#include "../../frontend/frontend_driver.h"
#include "../../defaults.h"
#include "../../core_option_manager.h"
#include "../../msg_hash_lbl_str.h"
#ifdef HAVE_CHEATS
#include "../../cheat_manager.h"
#endif
#ifdef HAVE_AUDIOMIXER
#include "../../tasks/task_audio_mixer.h"
#endif
#include "../../tasks/task_content.h"
#include "../../tasks/task_file_transfer.h"
#include "../../tasks/tasks_internal.h"
#include "../../input/input_remapping.h"
#include "../../input/common/input_ignore_devices.h"
#include "../../paths.h"
#include "../../playlist.h"
#include "../../retroarch.h"
#include "../../runloop.h"
#include "../../verbosity.h"
#include "../../os/lakka/lakka.h"
#ifdef HAVE_BLUETOOTH
#include "../../bluetooth/bluetooth_driver.h"
#endif
#include "../../gfx/video_display_server.h"
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
#include "../../gfx/common/vulkan_custom_driver.h"
#endif
#ifdef HAVE_CORE_SIGNATURES
#include "../../core_install_check.h"
#include "../../core_trust_runtime.h"
#endif
#ifdef HAVE_CORE_LOAD_CHECK
#include "../../core_load_check.h"
#endif
#include "../../manual_content_scan.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay.h"
#ifdef HAVE_WIFI
#include "../../network/wifi_driver.h"
#endif
#endif

#ifdef __WINRT__
#include "../../os/uwp/uwp_func.h"
#endif
#if TARGET_OS_IPHONE
#include "../../ui/drivers/cocoa/apple_platform.h"
#endif

#if defined(ANDROID)
#include "../../file_path_special.h"
#include "../../os/android/play_feature_delivery.h"
#endif

#if defined(HAVE_LIBNX)
#include "../../os/libnx/switch_performance_profiles.h"
#endif

#ifdef HAVE_MIST
#include "../../steam/steam.h"
#endif

#include "../../input/drivers_hid/winusb_bind.h"

enum
{
   ACTION_OK_LOAD_PRESET = 0,
   ACTION_OK_LOAD_SHADER_PASS,
   ACTION_OK_LOAD_STREAM_CONFIGFILE,
   ACTION_OK_LOAD_RECORD_CONFIGFILE,
   ACTION_OK_LOAD_REMAPPING_FILE,
   ACTION_OK_LOAD_OVERRIDE_FILE,
   ACTION_OK_LOAD_CHEAT_FILE,
   ACTION_OK_SUBSYSTEM_ADD,
   ACTION_OK_SESSION_ADD_ROM,
   ACTION_OK_LOAD_CONFIG_FILE,
   ACTION_OK_LOAD_CORE,
   ACTION_OK_LOAD_WALLPAPER,
   ACTION_OK_SET_PATH,
   ACTION_OK_SET_PATH_AUDIO_FILTER,
   ACTION_OK_SET_PATH_VIDEO_FILTER,
   ACTION_OK_SET_PATH_OVERLAY,
   ACTION_OK_SET_PATH_OSK_OVERLAY,
   ACTION_OK_SET_PATH_VIDEO_FONT,
   ACTION_OK_SET_PATH_NFC_TAG,
   ACTION_OK_SET_DIRECTORY,
   ACTION_OK_SHOW_WIMP,
   ACTION_OK_LOAD_CHEAT_FILE_APPEND,
   ACTION_OK_LOAD_RGUI_MENU_THEME_PRESET,
   ACTION_OK_LOAD_VULKAN_DRIVER,
   ACTION_OK_LOAD_VIDEO_SCREEN_SHADER,
   ACTION_OK_SET_MANUAL_CONTENT_SCAN_DAT_FILE
};

enum
{
   ACTION_OK_REMAP_FILE_SAVE_AS = 0,
   ACTION_OK_REMAP_FILE_SAVE_CORE,
   ACTION_OK_REMAP_FILE_SAVE_CONTENT_DIR,
   ACTION_OK_REMAP_FILE_SAVE_GAME,
   ACTION_OK_REMAP_FILE_REMOVE_CORE,
   ACTION_OK_REMAP_FILE_REMOVE_CONTENT_DIR,
   ACTION_OK_REMAP_FILE_REMOVE_GAME
};

#ifndef BIND_ACTION_OK
#define BIND_ACTION_OK(cbs, name) (cbs)->action_ok = (name)
#endif

#ifdef HAVE_NETWORKING

#ifndef INET6_ADDRSTRLEN
#define INET6_ADDRSTRLEN 46
#endif

#endif

#define ACTION_OK_DL_LBL(a, b) \
   info.directory_ptr = idx; \
   info.type          = type; \
   info_path          = path; \
   info_label         = msg_hash_to_str(a); \
   info.enum_idx      = a; \
   dl_type            = b;


#define DEFAULT_ACTION_OK_SET(funcname, _id, _flush) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok(path, label, type, idx, entry_idx, _id, _flush); \
}

#define DEFAULT_ACTION_DIALOG_START_TYPE(funcname, _label, _idx, _cb, _text_type) \
static int (funcname)(const char *path, const char *label_setting, unsigned type, size_t idx, size_t entry_idx) \
{ \
   menu_input_ctx_line_t line = {0}; \
   line.label         = _label; \
   line.label_setting = label_setting; \
   line.type          = type; \
   line.idx           = (_idx); \
   line.text_type     = (_text_type); \
   line.cb            = _cb; \
   if (!menu_input_dialog_start(&line)) \
      return -1; \
   return 0; \
}

#define DEFAULT_ACTION_DIALOG_START(funcname, _label, _idx, _cb) \
   DEFAULT_ACTION_DIALOG_START_TYPE(funcname, _label, _idx, _cb, MENU_INPUT_DIALOG_KB_TYPE_TEXT)


#define DEFAULT_ACTION_OK_START_BUILTIN_CORE(funcname, _id) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   content_ctx_info_t content_info; \
   content_info.argc                   = 0; \
   content_info.argv                   = NULL; \
   content_info.args                   = NULL; \
   content_info.environ_get            = NULL; \
   if (!task_push_start_builtin_core(&content_info, _id, NULL, NULL)) \
      return -1; \
   return 0; \
}

#define DEFAULT_ACTION_OK_LIST(funcname, _id) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok_network(path, label, type, idx, entry_idx, _id); \
}

#define DEFAULT_ACTION_OK_DOWNLOAD(funcname, _id) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return action_ok_download_generic(path, label, NULL, type, idx, entry_idx,_id); \
}

#define STATIC_DEFAULT_ACTION_OK_CMD_FUNC(func_name, cmd) \
static int (func_name)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok_command(cmd); \
}

#define STATIC_DEFAULT_ACTION_OK_FUNC(func_name, lbl) \
static int (func_name)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok_displaylist_push(path, NULL, label, type, idx, entry_idx, lbl); \
}

#define DEFAULT_ACTION_OK_FUNC(func_name, lbl) \
int (func_name)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok_displaylist_push(path, NULL, label, type, idx, entry_idx, lbl); \
}

#define DEFAULT_ACTION_OK_DL_PUSH(funcname, _fbid, _id, _path) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   settings_t            *settings   = config_get_ptr(); \
   (void)settings; \
   filebrowser_set_type(_fbid); \
   return generic_action_ok_displaylist_push(path, _path, label, type, idx, entry_idx, _id); \
}

#define DEFAULT_ACTION_OK_HELP(funcname, _id, _id2) \
static int (funcname)(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx) \
{ \
   return generic_action_ok_help(path, label, type, idx, entry_idx, _id, _id2); \
}

static enum msg_hash_enums action_ok_dl_to_enum(unsigned lbl)
{
   switch (lbl)
   {
      case ACTION_OK_DL_REMAPPINGS_PORT_LIST:
         return MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PARAMETER:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PRESET_PARAMETER:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SPECIAL:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_RESOLUTION:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_RESOLUTION;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_AUDIO_DEVICE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_AUDIO_DEVICE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MIDI_DEVICE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MIDI_DEVICE;
#ifdef HAVE_MICROPHONE
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE;
#endif
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_METHOD:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_METHOD;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_USE_DB:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_USE_DB;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_DB_SELECT:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_DB_SELECT;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_DISK_INDEX:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD;
#ifdef ANDROID
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD;
#endif
#ifdef HAVE_NETWORKING
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER:
         return MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER;
#endif
      case ACTION_OK_DL_MIXER_STREAM_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MIXER_STREAM_SETTINGS_LIST;
      case ACTION_OK_DL_ACCOUNTS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_LIST;
      case ACTION_OK_DL_ACHIEVEMENTS_SUBMENU_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACHIEVEMENTS_SUBMENU_LIST;
      case ACTION_OK_DL_INPUT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_MENU_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_MENU_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_TURBO_FIRE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_TURBO_FIRE_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_SENSOR_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_SENSOR_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_PORT_SETUP_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_SETUP_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_MAPPING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_MAPPING_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_PERIPHERAL_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PERIPHERAL_SETTINGS_LIST;
      case ACTION_OK_DL_MANAGE_DRIVES:
         return MSG_MANAGE_DRIVES;
      case ACTION_OK_DL_INPUT_BEHAVIOR_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_BEHAVIOR_SETTINGS_LIST;
      case ACTION_OK_DL_NETPLAY_REQUEST_DEVICES_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETPLAY_REQUEST_DEVICES_LIST;
      case ACTION_OK_DL_LINK_PLAY:
         return MSG_LINK_PLAY;
      case ACTION_OK_DL_REMOTE_PAD_MENU:
         return MSG_REMOTE_PAD_MENU;
      case ACTION_OK_DL_REMOTE_PAD_LAYOUT:
         return MSG_REMOTE_PAD_LAYOUT;
      case ACTION_OK_DL_REMOTE_PAD_RECEIVE:
         return MSG_REMOTE_PAD_RECEIVE;
      case ACTION_OK_DL_NETWORK_REMOTE_USERS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETWORK_REMOTE_USERS_LIST;
      case ACTION_OK_DL_LATENCY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST;
      case ACTION_OK_DL_DRIVER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_DRIVER_SETTINGS_LIST;
      case ACTION_OK_DL_CORE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST;
      case ACTION_OK_DL_CORE_INFORMATION_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_LIST;
#ifdef HAVE_MIST
      case ACTION_OK_DL_CORE_INFORMATION_STEAM_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_STEAM_LIST;
#endif
      case ACTION_OK_DL_CORE_RESTORE_BACKUP_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_RESTORE_BACKUP_LIST;
      case ACTION_OK_DL_CORE_DELETE_BACKUP_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_DELETE_BACKUP_LIST;
      case ACTION_OK_DL_VIDEO_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_SYNCHRONIZATION_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_SYNCHRONIZATION_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_WINDOWED_MODE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_WINDOWED_MODE_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_SCALING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_HDR_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_STEREO_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_STEREO_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_GAME_SCREENS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_VIEWS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST;
      case ACTION_OK_DL_VIDEO_LAYOUT_NEXT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_HEADSET_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_HEADSET_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_DLSS_NR_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_DLSS_NR_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_OUTPUT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST;
      case ACTION_OK_DL_VIDEO_THREADING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_THREADING_SETTINGS_LIST;
      case ACTION_OK_DL_CRT_SWITCHRES_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CRT_SWITCHRES_SETTINGS_LIST;
      case ACTION_OK_DL_CONFIGURATION_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CONFIGURATION_SETTINGS_LIST;
      case ACTION_OK_DL_SAVING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST;
      case ACTION_OK_DL_CLOUD_SYNC_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST;
      case ACTION_OK_DL_LOGGING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST;
      case ACTION_OK_DL_FRAME_THROTTLE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST;
      case ACTION_OK_DL_FRAME_TIME_COUNTER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_FRAME_TIME_COUNTER_SETTINGS_LIST;
      case ACTION_OK_DL_REWIND_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST;
      case ACTION_OK_DL_CHEAT_DETAILS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CHEAT_DETAILS_SETTINGS_LIST;
      case ACTION_OK_DL_CHEAT_SEARCH_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CHEAT_SEARCH_SETTINGS_LIST;
      case ACTION_OK_DL_ONSCREEN_DISPLAY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ONSCREEN_DISPLAY_SETTINGS_LIST;
      case ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST;
      case ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST;
      case ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST;
      case ACTION_OK_DL_OSK_OVERLAY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST;
      case ACTION_OK_DL_OVERLAY_LIGHTGUN_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_OVERLAY_LIGHTGUN_SETTINGS_LIST;
      case ACTION_OK_DL_OVERLAY_PARAMETERS_LIST:
      case ACTION_OK_DL_OVERLAY_EDITOR_LIST:
         return MENU_ENUM_LABEL_DEFERRED_OVERLAY_EDITOR_LIST;
      case ACTION_OK_DL_OVERLAY_MOUSE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_OVERLAY_MOUSE_SETTINGS_LIST;
      case ACTION_OK_DL_MENU_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST;
#ifdef _3DS
      case ACTION_OK_DL_MENU_BOTTOM_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MENU_BOTTOM_SETTINGS_LIST;
#endif
      case ACTION_OK_DL_MENU_VIEWS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MENU_VIEWS_SETTINGS_LIST;
      case ACTION_OK_DL_SETTINGS_VIEWS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_SETTINGS_VIEWS_SETTINGS_LIST;
      case ACTION_OK_DL_QUICK_MENU_VIEWS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST;
      case ACTION_OK_DL_QUICK_MENU_OVERRIDE_OPTIONS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_OVERRIDE_OPTIONS;
      case ACTION_OK_DL_USER_INTERFACE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST;
      case ACTION_OK_DL_AI_SERVICE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AI_SERVICE_SETTINGS_LIST;
#ifdef HAVE_SMBCLIENT
      case ACTION_OK_DL_SMB_CLIENT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST;
#endif
#ifdef HAVE_NFSCLIENT
      case ACTION_OK_DL_NFS_CLIENT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST;
#endif
      case ACTION_OK_DL_ACCESSIBILITY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCESSIBILITY_SETTINGS_LIST;
      case ACTION_OK_DL_POWER_MANAGEMENT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_POWER_MANAGEMENT_SETTINGS_LIST;
      case ACTION_OK_DL_CPU_PERFPOWER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CPU_PERFPOWER_LIST;
      case ACTION_OK_DL_CPU_POLICY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CPU_POLICY_ENTRY;
      case ACTION_OK_DL_MENU_SOUNDS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MENU_SOUNDS_LIST;
      case ACTION_OK_DL_MENU_FILE_BROWSER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MENU_FILE_BROWSER_SETTINGS_LIST;
      case ACTION_OK_DL_MEDIA_PLAYER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MEDIA_PLAYER_SETTINGS_LIST;
      case ACTION_OK_DL_RETRO_ACHIEVEMENTS_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST;
      case ACTION_OK_DL_CHEEVOS_APPEARANCE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CHEEVOS_APPEARANCE_SETTINGS_LIST;
      case ACTION_OK_DL_CHEEVOS_VISIBILITY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CHEEVOS_VISIBILITY_SETTINGS_LIST;
      case ACTION_OK_DL_UPDATER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_UPDATER_SETTINGS_LIST;
      case ACTION_OK_DL_NETWORK_HOSTING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETWORK_HOSTING_SETTINGS_LIST;
      case ACTION_OK_DL_NETPLAY_KICK_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETPLAY_KICK_LIST;
      case ACTION_OK_DL_NETPLAY_BAN_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETPLAY_BAN_LIST;
      case ACTION_OK_DL_NETPLAY_LOBBY_FILTERS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETPLAY_LOBBY_FILTERS_LIST;
      case ACTION_OK_DL_SUBSYSTEM_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_SUBSYSTEM_SETTINGS_LIST;
      case ACTION_OK_DL_SESSION_SETUP:
         return MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP;
      case ACTION_OK_DL_SESSION_CORE_LIST:
         return MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST;
      case ACTION_OK_DL_NETWORK_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST;
      case ACTION_OK_DL_BLUETOOTH_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_BLUETOOTH_SETTINGS_LIST;
      case ACTION_OK_DL_WIFI_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_WIFI_SETTINGS_LIST;
      case ACTION_OK_DL_WIFI_NETWORKS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_WIFI_NETWORKS_LIST;
      case ACTION_OK_DL_LAKKA_SERVICES_LIST:
         return MENU_ENUM_LABEL_DEFERRED_LAKKA_SERVICES_LIST;
#ifdef HAVE_LAKKA_SWITCH
      case ACTION_OK_DL_LAKKA_SWITCH_OPTIONS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_LAKKA_SWITCH_OPTIONS_LIST;
#endif
      case ACTION_OK_DL_USER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_USER_SETTINGS_LIST;
      case ACTION_OK_DL_DIRECTORY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST;
      case ACTION_OK_DL_PRIVACY_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_PRIVACY_SETTINGS_LIST;
      case ACTION_OK_DL_MIDI_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MIDI_SETTINGS_LIST;
      case ACTION_OK_DL_CAMERA_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST;
      case ACTION_OK_DL_AUDIO_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST;
      case ACTION_OK_DL_AUDIO_OUTPUT_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AUDIO_OUTPUT_SETTINGS_LIST;
      case ACTION_OK_DL_AUDIO_THREADING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AUDIO_THREADING_SETTINGS_LIST;
#ifdef HAVE_MICROPHONE
      case ACTION_OK_DL_MICROPHONE_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MICROPHONE_SETTINGS_LIST;
#endif
      case ACTION_OK_DL_AUDIO_SYNCHRONIZATION_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AUDIO_SYNCHRONIZATION_SETTINGS_LIST;
      case ACTION_OK_DL_AUDIO_MIXER_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_AUDIO_MIXER_SETTINGS_LIST;
      case ACTION_OK_DL_INPUT_RETROPAD_BINDS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_RETROPAD_BINDS_LIST;
      case ACTION_OK_DL_INPUT_PORT_CONTROLLERS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_CONTROLLERS_LIST;
      case ACTION_OK_DL_INPUT_PORT_ANALOG_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_ANALOG_LIST;
      case ACTION_OK_DL_INPUT_PORT_OPTIONS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_OPTIONS_LIST;
      case ACTION_OK_DL_INPUT_PORT_PERIPHERALS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_PERIPHERALS_LIST;
      case ACTION_OK_DL_INPUT_CONTROLLERS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_CONTROLLERS_LIST;
      case ACTION_OK_DL_INPUT_HEADSET_CONTROLS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_HEADSET_CONTROLS_LIST;
      case ACTION_OK_DL_INPUT_HOTKEY_BINDS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_INPUT_HOTKEY_BINDS_LIST;
      case ACTION_OK_DL_RECORDING_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST;
      case ACTION_OK_DL_PLAYLIST_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST;
      case ACTION_OK_DL_PLAYLIST_MANAGER_LIST:
         return MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST;
      case ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS:
         return MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_SETTINGS;
      case ACTION_OK_DL_ACCOUNTS_CHEEVOS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_CHEEVOS_LIST;
      case ACTION_OK_DL_ACCOUNTS_TWITCH_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_TWITCH_LIST;
      case ACTION_OK_DL_ACCOUNTS_FACEBOOK_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_FACEBOOK_LIST;
      case ACTION_OK_DL_ACCOUNTS_KICK_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_KICK_LIST;
      case ACTION_OK_DL_DUMP_DISC_LIST:
         return MENU_ENUM_LABEL_DEFERRED_DUMP_DISC_LIST;
#ifdef HAVE_LAKKA
      case ACTION_OK_DL_EJECT_DISC:
         return MENU_ENUM_LABEL_DEFERRED_EJECT_DISC;
#endif
      case ACTION_OK_DL_LOAD_DISC_LIST:
         return MENU_ENUM_LABEL_DEFERRED_LOAD_DISC_LIST;
      case ACTION_OK_DL_ACCOUNTS_YOUTUBE_LIST:
         return MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_YOUTUBE_LIST;
      case ACTION_OK_DL_PLAYLIST_COLLECTION:
         return MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST;
      case ACTION_OK_DL_FAVORITES_LIST:
         return MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST;
      case ACTION_OK_DL_BROWSE_URL_LIST:
         return MENU_ENUM_LABEL_DEFERRED_BROWSE_URL_LIST;
      case ACTION_OK_DL_MUSIC_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST;
      case ACTION_OK_DL_IMAGES_LIST:
         return MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST;
      case ACTION_OK_DL_CDROM_INFO_DETAIL_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CDROM_INFO_LIST;
      case ACTION_OK_DL_SHADER_PRESET_MANAGER_LIST:
         return MENU_ENUM_LABEL_DEFERRED_VIDEO_SHADER_PRESET_MANAGER_LIST;
      case ACTION_OK_DL_MANUAL_CONTENT_SCAN_LIST:
         return MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST;
      case ACTION_OK_DL_CORE_MANAGER_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_LIST;
#ifdef HAVE_MIST
      case ACTION_OK_DL_STEAM_SETTINGS_LIST:
         return MENU_ENUM_LABEL_DEFERRED_STEAM_SETTINGS_LIST;
      case ACTION_OK_DL_CORE_MANAGER_STEAM_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_STEAM_LIST;
#endif
      case ACTION_OK_DL_CORE_OPTION_OVERRIDE_LIST:
         return MENU_ENUM_LABEL_DEFERRED_CORE_OPTION_OVERRIDE_LIST;
      case ACTION_OK_DL_REMAP_FILE_MANAGER_LIST:
         return MENU_ENUM_LABEL_DEFERRED_REMAP_FILE_MANAGER_LIST;
      case ACTION_OK_DL_ADD_TO_PLAYLIST:
         return MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_LIST;
      case ACTION_OK_DL_ADD_TO_PLAYLIST_QUICKMENU:
         return MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_QUICKMENU;
      default:
         break;
   }

   return MSG_UNKNOWN;
}

static void action_ok_get_file_browser_start_path(
      const char *current_path, const char *default_path,
      char *s, size_t len, bool set_pending)
{
   const char *pending_selection = NULL;
   bool current_path_valid       = false;

   if (!s || (len < 1))
      return;

   /* Parse current path */
   if (current_path && *current_path)
   {
      /* Start path is the parent directory of
       * the current path */
      fill_pathname_parent_dir(s, current_path, len);
      /* 'Pending selection' is the basename of
       * the current path - either a file name
       * or a directory name */
      pending_selection = path_basename(current_path);
      /* Check if current path is valid */
      if (    path_is_directory(s)
          && (pending_selection && *pending_selection))
         current_path_valid = true;
   }

   /* If current path is invalid, use default path */
   if (!current_path_valid)
   {
      if (  (!default_path || !*default_path)
          || !path_is_directory(default_path))
      {
         s[0] = '\0';
         return;
      }

      strlcpy(s, default_path, len);
      return;
   }
   /* Current path is valid - set pending selection,
    * if required */
   else if (set_pending)
      menu_driver_set_pending_selection(pending_selection);
}

static void menu_driver_set_last_start_content(struct menu_state *menu_st, const char *start_content_path)
{
   char archive_path[PATH_MAX_LENGTH];
   menu_handle_t *menu         = menu_st->driver_data;
   settings_t *settings        = config_get_ptr();
   bool use_last               = settings->bools.use_last_start_directory;
   const char *archive_delim   = NULL;
   const char *file_name       = NULL;

   if (!menu)
      return;

   /* Reset existing cache */
   menu->last_start_content.directory[0] = '\0';
   menu->last_start_content.file_name[0] = '\0';

   /* If 'use_last_start_directory' is disabled or
    * path is empty, do nothing */
   if (    !use_last
       || (!start_content_path || !*start_content_path))
      return;

   /* Cache directory */
   fill_pathname_parent_dir(menu->last_start_content.directory,
         start_content_path, sizeof(menu->last_start_content.directory));

   /* Cache file name */
   if ((archive_delim = path_get_archive_delim(start_content_path)))
   {
      /* If path references a file inside an
       * archive, must extract the string segment
       * before the archive delimiter (i.e. path of
       * 'parent' archive file) */
      size_t _len     = (size_t)(1 + archive_delim - start_content_path);
      if (_len >= PATH_MAX_LENGTH)
         _len         = PATH_MAX_LENGTH;

      strlcpy(archive_path, start_content_path, _len * sizeof(char));

      file_name       = path_basename(archive_path);
   }
   else
      file_name       = path_basename_nocompression(start_content_path);

   if (file_name && *file_name)
      strlcpy(menu->last_start_content.file_name, file_name,
            sizeof(menu->last_start_content.file_name));
}

static const char *menu_driver_get_last_start_file_name(void)
{
   struct menu_state *menu_st  = menu_state_get_ptr();
   menu_handle_t *menu         = menu_st->driver_data;
   settings_t *settings        = config_get_ptr();
   bool use_last               = settings->bools.use_last_start_directory;
   /* Return NULL if there is no last 'file name' */
   if (!menu || !use_last || !*menu->last_start_content.file_name)
      return NULL;
   return menu->last_start_content.file_name;
}

static const char *menu_driver_get_last_start_directory(void)
{
   struct menu_state *menu_st    = menu_state_get_ptr();
   menu_handle_t *menu           = menu_st->driver_data;
   settings_t *settings          = config_get_ptr();
   bool use_last                 = settings->bools.use_last_start_directory;
   const char *default_directory = settings->paths.directory_menu_content;
   const char *a = path_get(RARCH_PATH_CONTENT);

   /* Also treat content launched from CLI as last start content */
   if (menu && use_last && !*menu->last_start_content.file_name
         && a && *a)
      menu_driver_set_last_start_content(menu_st, a);

   /* Return default directory if there is no
    * last directory or it's invalid */
   if (   !menu
       || !use_last
       || !*menu->last_start_content.directory
       || !path_is_directory(menu->last_start_content.directory))
      return default_directory;

   return menu->last_start_content.directory;
}

static int menu_session_rom_path_error(void)
{
   const char *msg = msg_hash_to_str(MSG_SESSION_INVALID_CONTENT);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   return 0;
}

static int menu_session_stage_rom(const char *path, size_t len)
{
   if (len >= PATH_MAX_LENGTH
         || !menu_session_setup_set_rom(menu_session_setup_get_active_slot(), path))
      return menu_session_rom_path_error();
   filebrowser_clear_type();
   menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR, 0);
   return 0;
}

#ifdef HAVE_OVERLAY
/* Keep the assignment destination on the stack, including while browsing
 * files. The ordinary library has no scope and keeps its management tiles. */
static const char *const overlay_scope_paths[OVERLAY_ASSIGN_COUNT] = {
   "builtin:assign-game", "builtin:assign-core", "builtin:assign-system"
};

const char *menu_overlay_picker_path(unsigned scope)
{
   return scope && scope <= OVERLAY_ASSIGN_COUNT
         ? overlay_scope_paths[scope - 1] : OVERLAY_V2_PICKER_PATH;
}

unsigned menu_overlay_picker_scope(const char *path)
{
   unsigned i;
   for (i = 0; i < OVERLAY_ASSIGN_COUNT; i++)
      if (string_is_equal(path, overlay_scope_paths[i]))
         return i + 1;
   return 0;
}

bool menu_overlay_is_chooser(const char *path)
{
   return string_is_equal(path, OZ_OVERLAY_TEMPLATE_PATH)
         || menu_overlay_picker_scope(path) != 0;
}

bool menu_overlay_apply_assignment(unsigned scope, const char *path)
{
   bool ok = input_overlay_assign(scope, path);
   const char *msg = msg_hash_to_str(!ok ? MSG_OZONE_LAYOUT_ASSIGN_ERROR :
         path ? MSG_OZONE_LAYOUT_ASSIGNED : MSG_OZONE_LAYOUT_CLEARED);
   runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, ok ? MESSAGE_QUEUE_CATEGORY_INFO : MESSAGE_QUEUE_CATEGORY_ERROR);
   if (ok)
      menu_driver_request_entries_refresh();
   return ok;
}
#endif

int generic_action_ok_displaylist_push(
      const char *path, const char *new_path,
      const char *label, unsigned type,
      size_t idx, size_t entry_idx,
      unsigned action_type)
{
   menu_displaylist_info_t info;
   char tmp[PATH_MAX_LENGTH];
   char parent_dir[DIR_MAX_LENGTH];
   enum menu_displaylist_ctl_state dl_type = DISPLAYLIST_NONE;
   const char           *menu_label        = NULL;
   const char            *menu_path        = NULL;
   const char          *content_path       = NULL;
   const char          *info_label         = NULL;
   const char          *info_path          = NULL;
   struct menu_state *menu_st              = menu_state_get_ptr();
   menu_dialog_t        *p_dialog          = &menu_st->dialog_st;
   menu_handle_t *menu                     = menu_st->driver_data;
   menu_list_t *menu_list                  = menu_st->entries.list;
   settings_t            *settings         = config_get_ptr();
   const char *menu_ident                  = (menu_st->driver_ctx && menu_st->driver_ctx->ident) ? menu_st->driver_ctx->ident : NULL;
   menu_rows_t           *menu_stack       = MENU_LIST_GET(menu_list, 0);
#ifdef HAVE_AUDIOMIXER
   bool audio_enable_menu                  = settings->bools.audio_enable_menu;
   bool audio_enable_menu_ok               = settings->bools.audio_enable_menu_ok;
#endif
   const char *dir_menu_content            = settings->paths.directory_menu_content;
   const char *dir_libretro                = settings->paths.directory_libretro;
   recording_state_t *recording_st         = recording_state_get_ptr();

   if (!menu || string_is_equal(menu_ident, "null"))
      return -1;

#ifdef HAVE_AUDIOMIXER
   if (audio_enable_menu && audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   menu_displaylist_info_init(&info);

   info.list                               = menu_stack;

   tmp[0] = parent_dir[0] = '\0';

   menu_entries_get_last_stack(&menu_path, &menu_label, NULL, NULL, NULL);

#ifdef HAVE_REMOTE_RETROPAD
   if (action_type == ACTION_OK_DL_REMOTE_PAD_MENU)
      input_remote_pad_find_close();
#endif
#ifdef HAVE_OVERLAY
   if (action_type == ACTION_OK_DL_OVERLAY_EDITOR_LIST ||
         action_type == ACTION_OK_DL_OVERLAY_PARAMETERS_LIST)
   {
#ifdef HAVE_REMOTE_RETROPAD
      bool toolbar = string_is_equal(label, "remote_pad_toolbar");
      overlay_editor_remote(toolbar || string_is_equal(label, "remote_pad_editor")
            || string_is_equal(label, "remote_pad_editor_from"),
            toolbar ? path : NULL);
#endif
      menu_st->overlay_canvas_action = 0;
      if (string_is_equal(label, "remote_pad_editor_from") || string_is_equal(label, "overlay_editor_from"))
      {
         if (!overlay_editor_target(path, entry_idx != 0 && entry_idx != MSG_OVERLAY_QR_SHARE_PAGE
                  && entry_idx != MSG_OZONE_LAYOUT_TRY))
            return -1;
         menu_st->overlay_canvas_action = (unsigned)entry_idx;
      }
      else if (!overlay_editor_target(NULL, false))
         return -1;
      menu_st->overlay_canvas_pending = action_type == ACTION_OK_DL_OVERLAY_EDITOR_LIST;
   }
#endif
   switch (action_type)
   {
      case ACTION_OK_DL_BROWSE_URL_START:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_BROWSE_URL_START_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_BROWSE_URL_START;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_VIDEO_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_EXPLORE_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_CONTENTLESS_CORES_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_REMAPPINGS_PORT_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info.path          = strdup(label);
         info_label         = MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SPECIAL:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PARAMETER:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PRESET_PARAMETER:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_RESOLUTION:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_RESOLUTION_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_RESOLUTION;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_METHOD:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_METHOD_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_METHOD;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_USE_DB:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_USE_DB_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_USE_DB;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_DB_SELECT:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_DB_SELECT_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_DB_SELECT;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_DISK_INDEX:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
#ifdef ANDROID
       case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD:
           info.type          = type;
           info.directory_ptr = idx;
           info_path          = path;
           info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD_STR;
           info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD;
           dl_type            = DISPLAYLIST_GENERIC;
           break;
#endif
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_AUDIO_DEVICE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_AUDIO_DEVICE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_AUDIO_DEVICE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MIDI_DEVICE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MIDI_DEVICE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MIDI_DEVICE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
#ifdef HAVE_MICROPHONE
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
#endif
#ifdef HAVE_NETWORKING
      case ACTION_OK_DL_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
#endif
      case ACTION_OK_DL_USER_BINDS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_VIDEO_SCREEN_SETTINGS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_VIDEO_HDR_DISPLAY_SETTINGS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_VIDEO_SCREEN_SHADER_LIST:
         {
            /* @path is the row's enum; the menu keeps its screen while
             * the list goes through directories */
            const char *file;
            unsigned screen = (unsigned)string_to_unsigned(path)
               - MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER;
            if (screen >= RETRO_VIDEO_SCREENS_MAX)
               return -1;
            menu->scratchpad.unsigned_var = screen;
            filebrowser_clear_type();
            file = video_state_get_ptr()->screen_shaders.path[screen];
            /* A relative one is the shader directory's */
            if (*file && !path_is_absolute(file))
            {
               fill_pathname_join_special(tmp,
                     settings->paths.directory_video_shader, file,
                     sizeof(tmp));
               file = tmp;
            }
            action_ok_get_file_browser_start_path(file,
                  settings->paths.directory_video_shader,
                  parent_dir, sizeof(parent_dir), true);
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = parent_dir;
            info_label         = MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST_STR;
            info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST;
            dl_type            = DISPLAYLIST_GENERIC;
         }
         break;
      case ACTION_OK_DL_MUSIC:
         if (path && *path)
            strlcpy(menu->scratch_buf, path, sizeof(menu->scratch_buf));
         if (menu_path && *menu_path)
            strlcpy(menu->scratch2_buf, menu_path, sizeof(menu->scratch2_buf));

         info_label         = MENU_ENUM_LABEL_DEFERRED_MUSIC_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_MUSIC;
         info_path          = path;
         info.type          = type;
         info.directory_ptr = idx;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_OPEN_ARCHIVE_DETECT_CORE:
         if (menu)
         {
#if TARGET_OS_IPHONE
            fill_pathname_expand_special(tmp, menu->scratch2_buf, sizeof(tmp));
            menu_path    = tmp;
#else
            menu_path    = menu->scratch2_buf;
#endif
            content_path = menu->scratch_buf;
         }
         if (content_path)
         {
            if (path_is_absolute(content_path))
               strlcpy(menu->detect_content_path, content_path, sizeof(menu->detect_content_path));
            else
               fill_pathname_join_special(menu->detect_content_path,
                     menu_path, content_path,
                     sizeof(menu->detect_content_path));
         }

         info_label         = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE;
         info_path          = content_path ? menu->detect_content_path : path;
         info.type          = type;
         info.directory_ptr = idx;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_OPEN_ARCHIVE:
         if (menu)
         {
            menu_path    = menu->scratch2_buf;
            content_path = menu->scratch_buf;
         }
         if (content_path)
         {
            if (path_is_absolute(content_path))
               strlcpy(menu->detect_content_path, content_path, sizeof(menu->detect_content_path));
            else
               fill_pathname_join_special(menu->detect_content_path,
                     menu_path, content_path, sizeof(menu->detect_content_path));
         }

         info_label         = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN;
         info_path          = content_path ? menu->detect_content_path : path;
         info.type          = type;
         info.directory_ptr = idx;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_HELP:
         info_label             = label;
         dl_type                = DISPLAYLIST_HELP;
         p_dialog->current_type = (enum menu_dialog_type)type;
         p_dialog->pending_push = true;
         break;
      case ACTION_OK_DL_PLAYLIST_VIEW_FOLDER:
         info.type = FILE_TYPE_DIRECTORY;
         info_label = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER_STR;
         info.enum_idx = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER;
         info.directory_ptr = idx;
         info_path = label;
         dl_type = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_PLAYLIST_VIEW_OPTIONS:
         info_label = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_OPTIONS_STR;
         info.enum_idx = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_OPTIONS;
         info.directory_ptr = idx;
         info_path = NULL;
         dl_type = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_PLAYLIST_VIEW_SORT:
         info_label = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT_STR;
         info.enum_idx = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT;
         info.directory_ptr = idx;
         info_path = NULL;
         dl_type = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_PLAYLIST_VIEW_GROUP:
         info_label = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_GROUP_STR;
         info.enum_idx = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_GROUP;
         info.directory_ptr = idx;
         info_path = NULL;
         dl_type = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_PLAYLIST_VIEW_EDIT:
         info_label = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT_STR;
         info.enum_idx = MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT;
         info.directory_ptr = idx;
         info_path = NULL;
         dl_type = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_RPL_ENTRY:
         fill_pathname_expand_special(menu->deferred_path, label, sizeof(menu->deferred_path));
         info_label = MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR;
         info.enum_idx                 = MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS;
         info.directory_ptr            = idx;
         menu->rpl_entry_selection_ptr = (unsigned)entry_idx;
         dl_type                       = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_AUDIO_DSP_PLUGIN:
         filebrowser_clear_type();
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN_STR;
         info.enum_idx      = MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

         action_ok_get_file_browser_start_path(
               settings->paths.path_audio_dsp_plugin,
               settings->paths.directory_audio_filter,
               parent_dir, sizeof(parent_dir), true);

         info_path          = parent_dir;
         break;
      case ACTION_OK_DL_VIDEO_FILTER:
         filebrowser_clear_type();
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_VIDEO_FILTER_STR;
         info.enum_idx      = MENU_ENUM_LABEL_VIDEO_FILTER;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

         action_ok_get_file_browser_start_path(
               settings->paths.path_softfilter_plugin,
               settings->paths.directory_video_filter,
               parent_dir, sizeof(parent_dir), true);

         info_path          = parent_dir;
         break;
      case ACTION_OK_DL_OVERLAY_PRESET:
         filebrowser_set_type(FILEBROWSER_SELECT_OVERLAY);
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_OVERLAY_PRESET_STR;
         info.enum_idx      = MENU_ENUM_LABEL_OVERLAY_PRESET;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
#ifdef HAVE_OVERLAY
         if (type != FILE_TYPE_OVERLAY_BROWSE)
         {
            info_path = menu_overlay_is_chooser(path) ? path : OVERLAY_V2_PICKER_PATH;
            break;
         }
#endif

         {
            char expanded[PATH_MAX_LENGTH];
            /* Expand ~ so path_is_directory works on iOS */
            fill_pathname_expand_special(expanded,
                  settings->paths.path_overlay, sizeof(expanded));
#ifdef HAVE_COMPRESSION
            {
               /* For archive paths (zip#inner/file.cfg), use just
                * the zip path so the browser starts in the right dir */
               char *delim = (char*)path_get_archive_delim(expanded);
               if (delim)
                  *delim = '\0';
            }
#endif
            action_ok_get_file_browser_start_path(
                  !strncmp(expanded, "builtin:", 8) ? NULL : expanded,
                  settings->paths.directory_overlay,
                  parent_dir, sizeof(parent_dir), true);
         }

         info_path          = parent_dir;
         break;
      case ACTION_OK_DL_OSK_OVERLAY_PRESET:
         filebrowser_clear_type();
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_OSK_OVERLAY_PRESET_STR;
         info.enum_idx      = MENU_ENUM_LABEL_OSK_OVERLAY_PRESET;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
#ifdef HAVE_OVERLAY
         if (type != FILE_TYPE_OSK_BROWSE)
         {
            info_path = OVERLAY_V2_OSK_PICKER_PATH;
            break;
         }
#endif
         action_ok_get_file_browser_start_path(
               settings->paths.path_osk_overlay,
               settings->paths.directory_osk_overlay,
               parent_dir, sizeof(parent_dir), true);
         info_path = parent_dir;
         break;
      case ACTION_OK_DL_VIDEO_FONT:
         filebrowser_set_type(FILEBROWSER_SELECT_VIDEO_FONT);
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_VIDEO_FONT_PATH_STR;
         info.enum_idx      = MENU_ENUM_LABEL_VIDEO_FONT_PATH;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

         action_ok_get_file_browser_start_path(
               settings->paths.path_font,
               settings->paths.directory_assets,
               parent_dir, sizeof(parent_dir), true);

         info_path          = parent_dir;
         break;
      case ACTION_OK_DL_SHADER_PARAMETERS:
         info.type          = MENU_SETTING_ACTION;
         info.directory_ptr = idx;
         info_label         = label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_GENERIC:
         if (path)
            strlcpy(menu->deferred_path, path,
                  sizeof(menu->deferred_path));

         info.type          = type;
         info.directory_ptr = idx;
         info_label         = label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_FILE_BROWSER_SELECT_FILE:
         if (path)
            strlcpy(menu->deferred_path, path,
                  sizeof(menu->deferred_path));

         info.type          = type;
         info.directory_ptr = idx;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         break;
      case ACTION_OK_DL_FILE_BROWSER_SELECT_DIR:
         if (path)
            strlcpy(menu->deferred_path, path,
                  sizeof(menu->deferred_path));

         info.type          = type;
         info.directory_ptr = idx;
         info_label         = label;
         info_path          = new_path;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_DIR;
         break;
      case ACTION_OK_DL_PUSH_DEFAULT:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = label;
         info_label         = label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_SHADER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            const char *shader_file_name = NULL;

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            menu_driver_get_last_shader_pass_path(&info_path, &shader_file_name);
            menu_driver_set_pending_selection(shader_file_name);
         }
#endif
         break;
      case ACTION_OK_DL_SHADER_PRESET:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            const char *shader_file_name = NULL;

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            menu_driver_get_last_shader_preset_path(&info_path, &shader_file_name);
            menu_driver_set_pending_selection(shader_file_name);
         }
#endif
         break;
      case ACTION_OK_DL_SHADER_PRESET_PREPEND:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            const char *shader_file_name = NULL;

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            menu_driver_get_last_shader_preset_path(&info_path, &shader_file_name);
            menu_driver_set_pending_selection(shader_file_name);
         }
#endif
         break;
      case ACTION_OK_DL_SHADER_PRESET_APPEND:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            const char *shader_file_name = NULL;

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            menu_driver_get_last_shader_preset_path(&info_path, &shader_file_name);
            menu_driver_set_pending_selection(shader_file_name);
         }
#endif
         break;
      case ACTION_OK_DL_CONTENT_LIST:
         info.type          = FILE_TYPE_DIRECTORY;
         info.directory_ptr = idx;
         info_path          = new_path;
         info_label         = label;
         dl_type            = DISPLAYLIST_GENERIC;

         /* If this is the 'Start Directory' content
          * list, use last selected directory/file */
         if (  (type == MENU_SETTING_ACTION_FAVORITES_DIR)
             && settings->bools.use_last_start_directory)
         {
            info_path       = menu_driver_get_last_start_directory();
            menu_driver_set_pending_selection(
                  menu_driver_get_last_start_file_name());
         }
         break;
      case ACTION_OK_DL_SCAN_DIR_LIST:
         filebrowser_set_type(FILEBROWSER_SCAN_DIR);
         info.type          = FILE_TYPE_DIRECTORY;
         info.directory_ptr = idx;
         info_path          = new_path;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SCAN_DIR;
         break;
      case ACTION_OK_DL_MANUAL_SCAN_DIR_LIST:
         filebrowser_set_type(FILEBROWSER_MANUAL_SCAN_DIR);
         info.type          = FILE_TYPE_DIRECTORY;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_DIR;
         info.directory_ptr = idx;
         info_label         = MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR_STR;
         info_path          = new_path;

         /* The stored location's own entry reopens it; the other
          * places open at their root */
         if (type == MENU_SETTING_MANUAL_CONTENT_SCAN_DIR)
         {
            const char *stored = manual_content_scan_get_content_dir_ptr();
            info_path          = parent_dir;
#if defined(HAVE_NFSCLIENT) || defined(HAVE_SMBCLIENT)
            /* Nothing above a network root can be browsed */
            if (menu_displaylist_is_network_root(stored))
               info_path       = stored;
            else
#endif
               action_ok_get_file_browser_start_path(stored,
                     new_path, parent_dir, sizeof(parent_dir), true);
         }
         break;
      case ACTION_OK_DL_MANUAL_CONTENT_SCAN_DAT_FILE:
         filebrowser_clear_type();
         info.type          = type;
         info.directory_ptr = idx;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

         action_ok_get_file_browser_start_path(
               manual_content_scan_get_dat_file_path_ptr(),
               dir_menu_content, parent_dir, sizeof(parent_dir), true);

         info_path          = parent_dir;
         break;
      case ACTION_OK_DL_REMAP_FILE:
         {
            struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;
            const char *core_name             = sysinfo ? sysinfo->library_name : NULL;

            if (core_name && *core_name
                && *settings->paths.directory_input_remapping)
            {
               fill_pathname_join_special(tmp,
                     settings->paths.directory_input_remapping, core_name, sizeof(tmp));
               if (!path_is_directory(tmp))
                  tmp[0] = '\0';
            }

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = *tmp ? tmp : settings->paths.directory_input_remapping;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_OVERRIDE_FILE:
         {
            struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;
            const char *core_name             = sysinfo ? sysinfo->library_name : NULL;

            if (core_name && *core_name)
            {
               fill_pathname_join_special(tmp,
                     settings->paths.directory_menu_config,
                     core_name, sizeof(tmp));
               if (!path_is_directory(tmp))
                  tmp[0] = '\0';
            }

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = *tmp ? tmp : settings->paths.directory_menu_config;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_STREAM_CONFIGFILE:
         {
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = recording_st->config_dir;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_RECORD_CONFIGFILE:
         filebrowser_clear_type();
         {
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = recording_st->config_dir;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_DISK_IMAGE_APPEND_LIST:
         {
            const char *a = path_get(RARCH_PATH_CONTENT);
            filebrowser_clear_type();
            fill_pathname_basedir(tmp, a, sizeof(tmp));

            info.type          = type;
            info.directory_ptr = idx;
            info_path          = *tmp ? tmp : dir_menu_content;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            /* Focus on current content entry */
            {
               char path_content[PATH_MAX_LENGTH];
               strlcpy(path_content, a, sizeof(path_content));
               /* Remove archive browsed file from the path */
               {
                  char *delim = path_content;
                  while (*delim && *delim != '#')
                     delim++;
                  if (delim)
                     *delim = '\0';
               }
               menu_driver_set_pending_selection(path_basename(path_content));
            }
         }
         break;
      case ACTION_OK_DL_SUBSYSTEM_ADD_LIST:
         {
            filebrowser_clear_type();
            if (content_get_subsystem_rom_id() > 0)
               fill_pathname_basedir(tmp,
                     content_get_subsystem_rom(content_get_subsystem_rom_id() - 1),
                     sizeof(tmp));
            else
               fill_pathname_basedir(tmp,
                     path_get(RARCH_PATH_CONTENT), sizeof(tmp));

            if (content_get_subsystem() != (int)type - MENU_SETTINGS_SUBSYSTEM_ADD)
               content_clear_subsystem();
            content_set_subsystem(type - MENU_SETTINGS_SUBSYSTEM_ADD);
            filebrowser_set_type(FILEBROWSER_SELECT_FILE_SUBSYSTEM);
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = *tmp ? tmp : dir_menu_content;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_SUBSYSTEM_LOAD:
         {
            content_ctx_info_t content_info = {0};
            filebrowser_clear_type();
            task_push_load_subsystem_with_core(
                  NULL, NULL, &content_info,
                  CORE_TYPE_PLAIN, NULL, NULL);
         }
         break;
      case ACTION_OK_DL_SESSION_ADD_ROM:
         {
            unsigned slot = (type >= MENU_SETTINGS_SESSION_SLOT_BASE
                  && type <= MENU_SETTINGS_SESSION_SLOT_LAST)
               ? (type - MENU_SETTINGS_SESSION_SLOT_BASE) : 0;
            menu_session_setup_set_active_slot(slot);
            filebrowser_set_type(FILEBROWSER_SELECT_FILE_SESSION);
            menu_session_setup_browse_dir(slot, tmp, sizeof(tmp));
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = *tmp ? tmp : dir_menu_content;
            info_label         = MENU_ENUM_LABEL_SESSION_ADD_ROM_STR;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
         break;
      case ACTION_OK_DL_CHEAT_FILE:
      case ACTION_OK_DL_CHEAT_FILE_APPEND:
#ifdef HAVE_CHEATS
         info.type          = type;
         info.directory_ptr = idx;
         if (     type == MENU_SETTING_ACTION
               && cheat_manager_user_dir_active(
                     settings->paths.path_cheat_database,
                     settings->paths.path_cheat_user))
         {
            info_path       = label;
            info_label      = MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_LIST_STR;
            info.enum_idx   = MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_LIST;
            if (action_type == ACTION_OK_DL_CHEAT_FILE_APPEND)
            {
               info_label    = MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_APPEND_LIST_STR;
               info.enum_idx = MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_APPEND_LIST;
            }
            dl_type         = DISPLAYLIST_GENERIC;
         }
         else
         {
            filebrowser_clear_type();
            info_path       = settings->paths.path_cheat_database;
            if (     type == MENU_SETTING_ACTION_CHEAT_USER_DIR
                  || type == MENU_SETTING_ACTION_CHEAT_DOWNLOADED_DIR)
               info_path    = cheat_manager_browse_dir(
                     settings->paths.path_cheat_database,
                     settings->paths.path_cheat_user,
                     type == MENU_SETTING_ACTION_CHEAT_USER_DIR);
            info_label      = label;
            dl_type         = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         }
#endif
         break;
      case ACTION_OK_DL_RGUI_MENU_THEME_PRESET:
         {
            char rgui_assets_dir[DIR_MAX_LENGTH];

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            fill_pathname_join_special(rgui_assets_dir,
                  settings->paths.directory_assets, "rgui",
                  sizeof(rgui_assets_dir));

            action_ok_get_file_browser_start_path(
                  settings->paths.path_rgui_theme_preset,
                  rgui_assets_dir,
                  parent_dir, sizeof(parent_dir), true);

            info_path          = parent_dir;
         }
         break;
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      case ACTION_OK_DL_VULKAN_DRIVER:
         {
            char drivers_dir[DIR_MAX_LENGTH];

            filebrowser_clear_type();
            info.type          = type;
            info.directory_ptr = idx;
            info_label         = label;
            dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;

            fill_pathname_join_special(drivers_dir,
                  settings->paths.directory_system, "vulkan_drivers",
                  sizeof(drivers_dir));
            if (     *settings->paths.directory_system
                  && !path_is_directory(drivers_dir))
               path_mkdir(drivers_dir);

            action_ok_get_file_browser_start_path(
                  settings->paths.path_vulkan_driver,
                  drivers_dir,
                  parent_dir, sizeof(parent_dir), true);

            info_path          = parent_dir;
         }
         break;
#endif
      case ACTION_OK_DL_CORE_LIST:
         filebrowser_clear_type();
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = dir_libretro;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_CORE;
         break;
      case ACTION_OK_DL_SIDELOAD_CORE_LIST:
         filebrowser_clear_type();
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = settings->paths.directory_core_assets;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_FILE;
         break;
      case ACTION_OK_DL_SAVESTATE_LIST:
      case ACTION_OK_DL_CORE_OPTIONS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_CONTENT_COLLECTION_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = settings->paths.directory_playlist;
         info_label         = label;
         dl_type            = DISPLAYLIST_FILE_BROWSER_SELECT_COLLECTION;
         break;
      case ACTION_OK_DL_RDB_ENTRY:
         filebrowser_clear_type();
         fill_pathname_join_delim(tmp,
               MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL_STR,
               path, '|', sizeof(tmp));

         info.directory_ptr = idx;
         info_path          = label;
         info_label         = tmp;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_CONFIGURATIONS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         if (!*settings->paths.directory_menu_config)
            info_path        = label;
         else
            info_path        = settings->paths.directory_menu_config;
         info_label          = label;
         dl_type             = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH_DETECT_CORE:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION_DETECT_CORE_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION_DETECT_CORE;

         if (path && *path)
            strlcpy(menu->scratch_buf, path, sizeof(menu->scratch_buf));
         if (menu_path && *menu_path)
            strlcpy(menu->scratch2_buf, menu_path, sizeof(menu->scratch2_buf));
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH:
         if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
               && (   string_is_empty(path)
                   || strlen(path) >= sizeof(menu->scratch_buf)
                   || (   !path_is_absolute(path) && menu_path
                       && strlen(menu_path) >= sizeof(menu->scratch2_buf))))
            return menu_session_rom_path_error();
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION;

         if (path && *path)
            strlcpy(menu->scratch_buf, path, sizeof(menu->scratch_buf));
         if (menu_path && *menu_path)
            strlcpy(menu->scratch2_buf, menu_path, sizeof(menu->scratch2_buf));
         dl_type                 = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_PARENT_DIRECTORY_PUSH:
         parent_dir[0]  = '\0';

         if (path && menu_path)
         {
#if TARGET_OS_IPHONE
            fill_pathname_expand_special(parent_dir, menu_path, sizeof(parent_dir));
            fill_pathname_join_special(tmp,
                  parent_dir, path, sizeof(tmp));
#else
            fill_pathname_join_special(tmp,
                  menu_path, path, sizeof(tmp));
#endif
         }

         /* TODO/FIXME - do we need the recursive calls here? */
         fill_pathname_parent_dir(parent_dir,
               tmp, sizeof(parent_dir));
         fill_pathname_parent_dir(parent_dir,
               parent_dir, sizeof(parent_dir));

#if TARGET_OS_IPHONE
         fill_pathname_abbreviate_special(tmp, parent_dir, sizeof(tmp));
         strlcpy(parent_dir, tmp, sizeof(parent_dir));
#endif
#if defined(HAVE_NFSCLIENT) || defined(HAVE_SMBCLIENT)
         if (menu_path && menu_displaylist_is_network_root(menu_path))
         {
            parent_dir[0] = '\0';
#ifdef HAVE_SMBCLIENT
            if (string_starts_with_size(menu_path, "smb://", STRLEN_CONST("smb://")))
            {
               const char *host = menu_path + STRLEN_CONST("smb://");
               const char *slash = strchr(host, '/');
               if (*host && (!slash || !slash[1]))
                  strlcpy_lit(parent_dir, "smb://", sizeof(parent_dir));
            }
#endif
         }
#endif

         /* Returning to the browser level we came from restores its
          * cursor and avoids adding the same folder to the stack twice. */
         if (parent_dir[0] && menu_stack && menu_stack->size >= 2)
         {
            const struct menu_row *previous = &menu_stack->list[menu_stack->size - 2];
            if (previous->path && *previous->path
                  && string_is_equal(previous->label, menu_label))
            {
               size_t len = strlen(previous->path);
               size_t parent_len = strlen(parent_dir);
               if (string_is_equal(previous->path, parent_dir)
                     || (parent_len == len + 1
                        && PATH_CHAR_IS_SLASH(parent_dir[len])
                        && !memcmp(previous->path, parent_dir, len)))
               {
                  menu_entries_pop_stack(&menu_st->selection_ptr, 0, true);
                  return 0;
               }
            }
         }

         info.type          = type;
         info.directory_ptr = idx;
         info_path          = parent_dir;
         info_label         = menu_label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DIRECTORY_PUSH:
         if (string_is_equal(menu_label,MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR) &&
               menu_quick_shader_collection(label))
         {
            info.type          = type;
            info.directory_ptr = idx;
            info_path          = label;
            info_label         = menu_label;
            dl_type            = DISPLAYLIST_GENERIC;
            break;
         }
#ifdef HAVE_SMBCLIENT
         if (string_is_equal(menu_path, "smb://") && path && *path
               && !strchr(path, '/') && !strchr(path, '\\'))
         {
            strlcpy(settings->arrays.smb_client_server_address, path,
                  sizeof(settings->arrays.smb_client_server_address));
            retroarch_smb_init();
         }
#endif
         if (path && *path)
         {
            if (menu_path && *menu_path)
               fill_pathname_join_special(
                     tmp, menu_path, path, sizeof(tmp));
            else
               strlcpy(tmp, path, sizeof(tmp));
         }

         info.type          = type;
         info.directory_ptr = idx;
         info_path          = tmp;
         info_label         = menu_label;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DATABASE_MANAGER_LIST:
         {
            char lpl_basename[NAME_MAX_LENGTH];
            filebrowser_clear_type();
            fill_pathname_join_special(tmp,
                  settings->paths.path_content_database,
                  path, sizeof(tmp));
            fill_pathname(lpl_basename, path_basename(path), "",
                  sizeof(lpl_basename));
            gfx_thumbnail_set_system(menu_st->thumbnail_path_data, lpl_basename,
                  playlist_get_cached());

            info.directory_ptr = idx;
            info_path          = tmp;
            info_label         = MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST_STR;
            info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST;
            dl_type            = DISPLAYLIST_GENERIC;
         }
         break;
         /* Pending clear */
      case ACTION_OK_DL_CORE_UPDATER_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_PL_THUMBNAILS_UPDATER_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_PL_THUMBNAILS_UPDATER_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_PL_THUMBNAILS_UPDATER_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_CORE_CONTENT_DIRS_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_CORE_CONTENT_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_LAKKA_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_LAKKA_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_LAKKA_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_CORE_SYSTEM_FILES_LIST:
         info.type          = type;
         info.directory_ptr = idx;
         info_path          = path;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST;
         dl_type            = DISPLAYLIST_PENDING_CLEAR;
         break;
      case ACTION_OK_DL_DEFERRED_CORE_LIST:
         info.directory_ptr = idx;
         info_path          = dir_libretro;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_LIST_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_LIST;
         dl_type            = DISPLAYLIST_GENERIC;
         break;
      case ACTION_OK_DL_DEFERRED_CORE_LIST_SET:
         info.directory_ptr = idx;
         info_path          = dir_libretro;
         info_label         = MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET_STR;
         info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET;
         dl_type            = DISPLAYLIST_GENERIC;

         /* Required for writing to correct playlist entry */
         menu->scratchpad.unsigned_var = (unsigned)type;
         break;
      case ACTION_OK_DL_CHEAT_DETAILS_SETTINGS_LIST:
#ifdef HAVE_CHEATS
         {
            rarch_setting_t *setting = NULL;

            cheat_manager_copy_idx_to_working(type-MENU_SETTINGS_CHEAT_BEGIN);
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_IDX);
            if (setting)
               setting->aux.range.max = cheat_manager_get_size()-1;
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_VALUE);
            if (setting)
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size);
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_RUMBLE_VALUE);
            if (setting)
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size);
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_ADDRESS_BIT_POSITION);
            if (setting)
            {
               int max_bit_position = cheat_manager_state.working_cheat.memory_search_size<3 ? 7 : 0;
               setting->aux.range.max = max_bit_position;
            }
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_ADDRESS);
            if (setting)
               cheat_manager_state.browse_address = *setting->value.target.unsigned_integer;
            ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         }
#endif
         break;
      case ACTION_OK_DL_CHEAT_SEARCH_SETTINGS_LIST:
#ifdef HAVE_CHEATS
         {
            rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT);
            if (setting)
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS);
            if (setting)
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS);
            if (setting)
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         }
#endif
         break;
      case ACTION_OK_DL_MIXER_STREAM_SETTINGS_LIST:
      {
         unsigned player_no = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN;
         ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         info.type          = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_BEGIN + player_no;
      }
         break;
      case ACTION_OK_DL_ACCOUNTS_LIST:
      case ACTION_OK_DL_ACHIEVEMENTS_SUBMENU_LIST:
      case ACTION_OK_DL_INPUT_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_MENU_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_TURBO_FIRE_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_SENSOR_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_PORT_SETUP_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_MAPPING_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_PERIPHERAL_SETTINGS_LIST:
      case ACTION_OK_DL_MANAGE_DRIVES:
      case ACTION_OK_DL_INPUT_BEHAVIOR_SETTINGS_LIST:
      case ACTION_OK_DL_NETPLAY_REQUEST_DEVICES_LIST:
      case ACTION_OK_DL_LINK_PLAY:
      case ACTION_OK_DL_REMOTE_PAD_MENU:
      case ACTION_OK_DL_REMOTE_PAD_LAYOUT:
      case ACTION_OK_DL_REMOTE_PAD_RECEIVE:
      case ACTION_OK_DL_NETWORK_REMOTE_USERS_LIST:
      case ACTION_OK_DL_LATENCY_SETTINGS_LIST:
      case ACTION_OK_DL_DRIVER_SETTINGS_LIST:
      case ACTION_OK_DL_CORE_SETTINGS_LIST:
      case ACTION_OK_DL_CORE_INFORMATION_LIST:
#ifdef HAVE_MIST
      case ACTION_OK_DL_CORE_INFORMATION_STEAM_LIST:
#endif
      case ACTION_OK_DL_VIDEO_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_HDR_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_STEREO_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_GAME_SCREENS_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_VIEWS_LIST:
      case ACTION_OK_DL_VIDEO_LAYOUT_NEXT_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_HEADSET_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_DLSS_NR_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_SYNCHRONIZATION_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_WINDOWED_MODE_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_SCALING_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_OUTPUT_SETTINGS_LIST:
      case ACTION_OK_DL_VIDEO_THREADING_SETTINGS_LIST:
      case ACTION_OK_DL_CRT_SWITCHRES_SETTINGS_LIST:
      case ACTION_OK_DL_CONFIGURATION_SETTINGS_LIST:
      case ACTION_OK_DL_SAVING_SETTINGS_LIST:
      case ACTION_OK_DL_CLOUD_SYNC_SETTINGS_LIST:
      case ACTION_OK_DL_LOGGING_SETTINGS_LIST:
      case ACTION_OK_DL_FRAME_THROTTLE_SETTINGS_LIST:
      case ACTION_OK_DL_FRAME_TIME_COUNTER_SETTINGS_LIST:
      case ACTION_OK_DL_REWIND_SETTINGS_LIST:
      case ACTION_OK_DL_ONSCREEN_DISPLAY_SETTINGS_LIST:
      case ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST:
      case ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST:
      case ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST:
      case ACTION_OK_DL_OSK_OVERLAY_SETTINGS_LIST:
      case ACTION_OK_DL_OVERLAY_PARAMETERS_LIST:
      case ACTION_OK_DL_OVERLAY_EDITOR_LIST:
      case ACTION_OK_DL_OVERLAY_LIGHTGUN_SETTINGS_LIST:
      case ACTION_OK_DL_OVERLAY_MOUSE_SETTINGS_LIST:
      case ACTION_OK_DL_MENU_SETTINGS_LIST:
#ifdef _3DS
      case ACTION_OK_DL_MENU_BOTTOM_SETTINGS_LIST:
#endif
      case ACTION_OK_DL_MENU_VIEWS_SETTINGS_LIST:
      case ACTION_OK_DL_SETTINGS_VIEWS_SETTINGS_LIST:
      case ACTION_OK_DL_QUICK_MENU_VIEWS_SETTINGS_LIST:
      case ACTION_OK_DL_QUICK_MENU_OVERRIDE_OPTIONS_LIST:
      case ACTION_OK_DL_USER_INTERFACE_SETTINGS_LIST:
      case ACTION_OK_DL_AI_SERVICE_SETTINGS_LIST:
#ifdef HAVE_SMBCLIENT
      case ACTION_OK_DL_SMB_CLIENT_SETTINGS_LIST:
#endif
#ifdef HAVE_NFSCLIENT
      case ACTION_OK_DL_NFS_CLIENT_SETTINGS_LIST:
#endif
      case ACTION_OK_DL_ACCESSIBILITY_SETTINGS_LIST:
      case ACTION_OK_DL_POWER_MANAGEMENT_SETTINGS_LIST:
      case ACTION_OK_DL_CPU_PERFPOWER_SETTINGS_LIST:
      case ACTION_OK_DL_CPU_POLICY_SETTINGS_LIST:
      case ACTION_OK_DL_MENU_SOUNDS_LIST:
      case ACTION_OK_DL_MENU_FILE_BROWSER_SETTINGS_LIST:
      case ACTION_OK_DL_MEDIA_PLAYER_SETTINGS_LIST:
      case ACTION_OK_DL_RETRO_ACHIEVEMENTS_SETTINGS_LIST:
      case ACTION_OK_DL_CHEEVOS_APPEARANCE_SETTINGS_LIST:
      case ACTION_OK_DL_CHEEVOS_VISIBILITY_SETTINGS_LIST:
      case ACTION_OK_DL_UPDATER_SETTINGS_LIST:
      case ACTION_OK_DL_NETWORK_SETTINGS_LIST:
      case ACTION_OK_DL_NETWORK_HOSTING_SETTINGS_LIST:
      case ACTION_OK_DL_NETPLAY_KICK_LIST:
      case ACTION_OK_DL_NETPLAY_BAN_LIST:
      case ACTION_OK_DL_NETPLAY_LOBBY_FILTERS_LIST:
      case ACTION_OK_DL_SUBSYSTEM_SETTINGS_LIST:
         ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         break;
      case ACTION_OK_DL_SESSION_SETUP:
         if (     menu_session_setup_get_core_path()[0] == '\0'
               && !string_is_equal(label, MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT_STR))
            menu_session_setup_set_core(NULL, NULL);
         ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         break;
      case ACTION_OK_DL_SESSION_CORE_LIST:
      case ACTION_OK_DL_BLUETOOTH_SETTINGS_LIST:
      case ACTION_OK_DL_WIFI_SETTINGS_LIST:
      case ACTION_OK_DL_WIFI_NETWORKS_LIST:
      case ACTION_OK_DL_LAKKA_SERVICES_LIST:
#ifdef HAVE_LAKKA_SWITCH
      case ACTION_OK_DL_LAKKA_SWITCH_OPTIONS_LIST:
#endif
      case ACTION_OK_DL_USER_SETTINGS_LIST:
      case ACTION_OK_DL_DIRECTORY_SETTINGS_LIST:
      case ACTION_OK_DL_PRIVACY_SETTINGS_LIST:
      case ACTION_OK_DL_MIDI_SETTINGS_LIST:
      case ACTION_OK_DL_CAMERA_SETTINGS_LIST:
      case ACTION_OK_DL_AUDIO_SETTINGS_LIST:
      case ACTION_OK_DL_AUDIO_SYNCHRONIZATION_SETTINGS_LIST:
      case ACTION_OK_DL_AUDIO_OUTPUT_SETTINGS_LIST:
      case ACTION_OK_DL_AUDIO_THREADING_SETTINGS_LIST:
#ifdef HAVE_MICROPHONE
      case ACTION_OK_DL_MICROPHONE_SETTINGS_LIST:
#endif
      case ACTION_OK_DL_AUDIO_MIXER_SETTINGS_LIST:
      case ACTION_OK_DL_INPUT_RETROPAD_BINDS_LIST:
      case ACTION_OK_DL_INPUT_PORT_CONTROLLERS_LIST:
      case ACTION_OK_DL_INPUT_PORT_ANALOG_LIST:
      case ACTION_OK_DL_INPUT_PORT_OPTIONS_LIST:
      case ACTION_OK_DL_INPUT_PORT_PERIPHERALS_LIST:
      case ACTION_OK_DL_INPUT_CONTROLLERS_LIST:
      case ACTION_OK_DL_INPUT_HEADSET_CONTROLS_LIST:
      case ACTION_OK_DL_INPUT_HOTKEY_BINDS_LIST:
      case ACTION_OK_DL_RECORDING_SETTINGS_LIST:
      case ACTION_OK_DL_PLAYLIST_SETTINGS_LIST:
      case ACTION_OK_DL_PLAYLIST_MANAGER_LIST:
      case ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS:
      case ACTION_OK_DL_ACCOUNTS_CHEEVOS_LIST:
      case ACTION_OK_DL_ACCOUNTS_YOUTUBE_LIST:
      case ACTION_OK_DL_ACCOUNTS_TWITCH_LIST:
      case ACTION_OK_DL_ACCOUNTS_FACEBOOK_LIST:
      case ACTION_OK_DL_ACCOUNTS_KICK_LIST:
      case ACTION_OK_DL_PLAYLIST_COLLECTION:
      case ACTION_OK_DL_FAVORITES_LIST:
      case ACTION_OK_DL_BROWSE_URL_LIST:
      case ACTION_OK_DL_MUSIC_LIST:
      case ACTION_OK_DL_IMAGES_LIST:
      case ACTION_OK_DL_LOAD_DISC_LIST:
      case ACTION_OK_DL_DUMP_DISC_LIST:
#ifdef HAVE_LAKKA
      case ACTION_OK_DL_EJECT_DISC:
#endif
      case ACTION_OK_DL_SHADER_PRESET_MANAGER_LIST:
      case ACTION_OK_DL_CDROM_INFO_LIST:
      case ACTION_OK_DL_MANUAL_CONTENT_SCAN_LIST:
      case ACTION_OK_DL_CORE_MANAGER_LIST:
#ifdef HAVE_MIST
      case ACTION_OK_DL_STEAM_SETTINGS_LIST:
      case ACTION_OK_DL_CORE_MANAGER_STEAM_LIST:
#endif
      case ACTION_OK_DL_CORE_OPTION_OVERRIDE_LIST:
      case ACTION_OK_DL_REMAP_FILE_MANAGER_LIST:
      case ACTION_OK_DL_ADD_TO_PLAYLIST:
      case ACTION_OK_DL_ADD_TO_PLAYLIST_QUICKMENU:
         ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         break;
      case ACTION_OK_DL_CDROM_INFO_DETAIL_LIST:
      case ACTION_OK_DL_CORE_RESTORE_BACKUP_LIST:
      case ACTION_OK_DL_CORE_DELETE_BACKUP_LIST:
         ACTION_OK_DL_LBL(action_ok_dl_to_enum(action_type), DISPLAYLIST_GENERIC);
         info_path          = label;
         break;
      case ACTION_OK_DL_CONTENT_SETTINGS:
         info.list          = MENU_LIST_GET_SELECTION(menu_list, 0);
         info_path          = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS);
         info_label         = MENU_ENUM_LABEL_CONTENT_SETTINGS_STR;
         info.enum_idx      = MENU_ENUM_LABEL_CONTENT_SETTINGS;
         menu_entries_append(menu_stack, info_path, info_label,
               MENU_ENUM_LABEL_CONTENT_SETTINGS,
               0, idx, 0, NULL);
         dl_type            = DISPLAYLIST_CONTENT_SETTINGS;
         break;
   }

   if (info_label)
      info.label = strdup(info_label);
   if (info_path)
      info.path  = strdup(info_path);

   if (menu_displaylist_ctl(dl_type, &info, settings))
   {
      /* Keep the directory in path for the file loader. */
      if (action_type == ACTION_OK_DL_CORE_LIST && type == FILE_TYPE_CORE_CATEGORY
            && menu_stack->size)
         menu_rows_set_alt_at_offset(menu_stack, menu_stack->size - 1, path);
      if (menu_displaylist_process(&info))
      {
         menu_displaylist_info_free(&info);
#ifdef HAVE_REMOTE_RETROPAD
         if (action_type == ACTION_OK_DL_REMOTE_PAD_MENU)
            input_remote_pad_reconnect();
#endif
         return 0;
      }
   }

   menu_displaylist_info_free(&info);
   return -1;
}

/* Data-driven displaylist-push actions: the former ~114
 * STATIC_DEFAULT_ACTION_OK_FUNC wrappers each tail-called
 * generic_action_ok_displaylist_push with a constant list id.
 * This table carries { label enum, list id } and one handler
 * dispatches from it. */
typedef struct ok_dl_map
{
   msg_hash_id_t enum_idx;
   uint16_t      dl_id;
} ok_dl_map_t;

static const ok_dl_map_t ok_dl_map[] = {
   { MENU_ENUM_LABEL_CHEAT_START_OR_CONT, ACTION_OK_DL_CHEAT_SEARCH_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET, ACTION_OK_DL_SHADER_PRESET },
   { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND, ACTION_OK_DL_SHADER_PRESET_PREPEND },
   { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND, ACTION_OK_DL_SHADER_PRESET_APPEND },
   { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_MANAGER, ACTION_OK_DL_SHADER_PRESET_MANAGER_LIST },
   { MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS, ACTION_OK_DL_AUDIO_MIXER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST, ACTION_OK_DL_PL_THUMBNAILS_UPDATER_LIST },
   { MENU_ENUM_LABEL_VIDEO_FONT_PATH, ACTION_OK_DL_VIDEO_FONT },
   { MENU_ENUM_LABEL_GOTO_FAVORITES, ACTION_OK_DL_FAVORITES_LIST },
   { MENU_ENUM_LABEL_GOTO_MUSIC, ACTION_OK_DL_MUSIC_LIST },
   { MENU_ENUM_LABEL_GOTO_IMAGES, ACTION_OK_DL_IMAGES_LIST },
   { MENU_ENUM_LABEL_GOTO_VIDEO, ACTION_OK_DL_VIDEO_LIST },
   { MENU_ENUM_LABEL_GOTO_EXPLORE, ACTION_OK_DL_EXPLORE_LIST },
   { MENU_ENUM_LABEL_GOTO_CONTENTLESS_CORES, ACTION_OK_DL_CONTENTLESS_CORES_LIST },
   { MENU_ENUM_LABEL_BROWSE_START, ACTION_OK_DL_BROWSE_URL_START },
   { MENU_ENUM_LABEL_ADD_TO_PLAYLIST, ACTION_OK_DL_ADD_TO_PLAYLIST },
   { MENU_ENUM_LABEL_ADD_TO_PLAYLIST_QUICKMENU, ACTION_OK_DL_ADD_TO_PLAYLIST_QUICKMENU },
   { MENU_ENUM_LABEL_ACCOUNTS_LIST, ACTION_OK_DL_ACCOUNTS_LIST },
   { MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS, ACTION_OK_DL_ACCESSIBILITY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_AI_SERVICE_SETTINGS, ACTION_OK_DL_AI_SERVICE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_SETTINGS, ACTION_OK_DL_INPUT_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_MENU_SETTINGS, ACTION_OK_DL_INPUT_MENU_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS, ACTION_OK_DL_INPUT_TURBO_FIRE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS, ACTION_OK_DL_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS, ACTION_OK_DL_INPUT_SENSOR_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_PORT_SETUP_SETTINGS, ACTION_OK_DL_INPUT_PORT_SETUP_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_MAPPING_SETTINGS, ACTION_OK_DL_INPUT_MAPPING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_INPUT_PERIPHERAL_SETTINGS, ACTION_OK_DL_INPUT_PERIPHERAL_SETTINGS_LIST },
   { MSG_MANAGE_DRIVES, ACTION_OK_DL_MANAGE_DRIVES },
   { MENU_ENUM_LABEL_INPUT_BEHAVIOR_SETTINGS, ACTION_OK_DL_INPUT_BEHAVIOR_SETTINGS_LIST },
#ifdef HAVE_NETWORKING
   { MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES, ACTION_OK_DL_NETPLAY_REQUEST_DEVICES_LIST },
   { MENU_ENUM_LABEL_START_NET_RETROPAD, ACTION_OK_DL_REMOTE_PAD_MENU },
   { MSG_LINK_PLAY, ACTION_OK_DL_LINK_PLAY },
   { MSG_REMOTE_PAD_LAYOUT, ACTION_OK_DL_REMOTE_PAD_LAYOUT },
   { MSG_REMOTE_PAD_RECEIVE, ACTION_OK_DL_REMOTE_PAD_RECEIVE },
   { MENU_ENUM_LABEL_NETWORK_REMOTE_USERS, ACTION_OK_DL_NETWORK_REMOTE_USERS_LIST },
#endif
   { MENU_ENUM_LABEL_DRIVER_SETTINGS, ACTION_OK_DL_DRIVER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_SETTINGS, ACTION_OK_DL_VIDEO_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS, ACTION_OK_DL_VIDEO_SYNCHRONIZATION_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS, ACTION_OK_DL_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS, ACTION_OK_DL_VIDEO_WINDOWED_MODE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS, ACTION_OK_DL_VIDEO_SCALING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS, ACTION_OK_DL_VIDEO_HDR_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS, ACTION_OK_DL_VIDEO_STEREO_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS, ACTION_OK_DL_VIDEO_GAME_SCREENS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS, ACTION_OK_DL_VIDEO_LAYOUT_NEXT_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_HEADSET_SETTINGS, ACTION_OK_DL_VIDEO_HEADSET_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_DLSS_NR_SETTINGS, ACTION_OK_DL_VIDEO_DLSS_NR_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS, ACTION_OK_DL_VIDEO_OUTPUT_SETTINGS_LIST },
   { MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS, ACTION_OK_DL_VIDEO_THREADING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS, ACTION_OK_DL_CRT_SWITCHRES_SETTINGS_LIST },
   { MENU_ENUM_LABEL_AUDIO_SETTINGS, ACTION_OK_DL_AUDIO_SETTINGS_LIST },
   { MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS, ACTION_OK_DL_AUDIO_SYNCHRONIZATION_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST, ACTION_OK_DL_MANUAL_CONTENT_SCAN_LIST },
   { MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS, ACTION_OK_DL_AUDIO_OUTPUT_SETTINGS_LIST },
   { MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS, ACTION_OK_DL_AUDIO_THREADING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_LATENCY_SETTINGS, ACTION_OK_DL_LATENCY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CORE_SETTINGS, ACTION_OK_DL_CORE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CONFIGURATION_SETTINGS, ACTION_OK_DL_CONFIGURATION_SETTINGS_LIST },
   { MENU_ENUM_LABEL_PLAYLIST_SETTINGS, ACTION_OK_DL_PLAYLIST_SETTINGS_LIST },
   { MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST, ACTION_OK_DL_PLAYLIST_MANAGER_LIST },
   { MENU_ENUM_LABEL_RECORDING_SETTINGS, ACTION_OK_DL_RECORDING_SETTINGS_LIST },
#ifdef HAVE_PYROWAVE
   { MENU_ENUM_LABEL_PYROWAVE_DEVICES, ACTION_OK_DL_RECORDING_SETTINGS_LIST },
#endif
   { MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS, ACTION_OK_DL_INPUT_RETROPAD_BINDS_LIST },
   { MENU_ENUM_LABEL_INPUT_CONTROLLERS, ACTION_OK_DL_INPUT_CONTROLLERS_LIST },
   { MENU_ENUM_LABEL_INPUT_HEADSET_CONTROLS, ACTION_OK_DL_INPUT_HEADSET_CONTROLS_LIST },
   { MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS, ACTION_OK_DL_INPUT_HOTKEY_BINDS_LIST },
   { MENU_ENUM_LABEL_ACCOUNTS_YOUTUBE, ACTION_OK_DL_ACCOUNTS_YOUTUBE_LIST },
   { MENU_ENUM_LABEL_ACCOUNTS_TWITCH, ACTION_OK_DL_ACCOUNTS_TWITCH_LIST },
   { MENU_ENUM_LABEL_ACCOUNTS_FACEBOOK, ACTION_OK_DL_ACCOUNTS_FACEBOOK_LIST },
   { MENU_ENUM_LABEL_ACCOUNTS_KICK, ACTION_OK_DL_ACCOUNTS_KICK_LIST },
   { MENU_ENUM_LABEL_DUMP_DISC, ACTION_OK_DL_DUMP_DISC_LIST },
   { MENU_ENUM_LABEL_LOAD_DISC, ACTION_OK_DL_LOAD_DISC_LIST },
   { MENU_ENUM_LABEL_SAVESTATE_LIST, ACTION_OK_DL_SAVESTATE_LIST },
   { MENU_ENUM_LABEL_STATE_SLOT_RUN, ACTION_OK_DL_SAVESTATE_LIST },
   { MENU_ENUM_LABEL_CORE_OPTIONS, ACTION_OK_DL_CORE_OPTIONS_LIST },
   { MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_LIST, ACTION_OK_DL_CORE_OPTION_OVERRIDE_LIST },
   { MENU_ENUM_LABEL_REMAP_FILE_MANAGER_LIST, ACTION_OK_DL_REMAP_FILE_MANAGER_LIST },
   { MENU_ENUM_LABEL_BROWSE_URL_LIST, ACTION_OK_DL_BROWSE_URL_LIST },
   { MENU_ENUM_LABEL_CORE_LIST, ACTION_OK_DL_CORE_LIST },
   { MENU_ENUM_LABEL_SIDELOAD_CORE_LIST, ACTION_OK_DL_SIDELOAD_CORE_LIST },
   { MENU_ENUM_LABEL_SUBSYSTEM_LOAD, ACTION_OK_DL_SUBSYSTEM_LOAD },
   { MENU_ENUM_LABEL_CONFIGURATIONS, ACTION_OK_DL_CONFIGURATIONS_LIST },
   { MENU_ENUM_LABEL_SAVING_SETTINGS, ACTION_OK_DL_SAVING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CLOUD_SYNC_SETTINGS, ACTION_OK_DL_CLOUD_SYNC_SETTINGS_LIST },
   { MENU_ENUM_LABEL_LOGGING_SETTINGS, ACTION_OK_DL_LOGGING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS, ACTION_OK_DL_FRAME_THROTTLE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS, ACTION_OK_DL_FRAME_TIME_COUNTER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_REWIND_SETTINGS, ACTION_OK_DL_REWIND_SETTINGS_LIST },
   { MENU_ENUM_LABEL_ONSCREEN_DISPLAY_SETTINGS, ACTION_OK_DL_ONSCREEN_DISPLAY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_SETTINGS, ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS, ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS, ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS, ACTION_OK_DL_OVERLAY_LIGHTGUN_SETTINGS_LIST },
   { MENU_ENUM_LABEL_OVERLAY_EDITOR, ACTION_OK_DL_OVERLAY_EDITOR_LIST },
   { MENU_ENUM_LABEL_OVERLAY_PARAMETERS, ACTION_OK_DL_OVERLAY_PARAMETERS_LIST },
   { MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS, ACTION_OK_DL_OVERLAY_MOUSE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS, ACTION_OK_DL_OSK_OVERLAY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MENU_SETTINGS, ACTION_OK_DL_MENU_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MENU_VIEWS_SETTINGS, ACTION_OK_DL_MENU_VIEWS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS, ACTION_OK_DL_QUICK_MENU_OVERRIDE_OPTIONS_LIST },
   { MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS, ACTION_OK_DL_SETTINGS_VIEWS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS, ACTION_OK_DL_QUICK_MENU_VIEWS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS, ACTION_OK_DL_USER_INTERFACE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS, ACTION_OK_DL_POWER_MANAGEMENT_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CPU_PERFPOWER, ACTION_OK_DL_CPU_PERFPOWER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CPU_POLICY_ENTRY, ACTION_OK_DL_CPU_POLICY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MENU_SOUNDS, ACTION_OK_DL_MENU_SOUNDS_LIST },
   { MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS, ACTION_OK_DL_MENU_FILE_BROWSER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS, ACTION_OK_DL_MEDIA_PLAYER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS, ACTION_OK_DL_RETRO_ACHIEVEMENTS_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS, ACTION_OK_DL_CHEEVOS_APPEARANCE_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SETTINGS, ACTION_OK_DL_CHEEVOS_VISIBILITY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_UPDATER_SETTINGS, ACTION_OK_DL_UPDATER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_BLUETOOTH_SETTINGS, ACTION_OK_DL_BLUETOOTH_SETTINGS_LIST },
   { MENU_ENUM_LABEL_WIFI_SETTINGS, ACTION_OK_DL_WIFI_SETTINGS_LIST },
   { MENU_ENUM_LABEL_WIFI_NETWORK_SCAN, ACTION_OK_DL_WIFI_NETWORKS_LIST },
   { MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS, ACTION_OK_DL_NETWORK_HOSTING_SETTINGS_LIST },
   { MENU_ENUM_LABEL_NETPLAY_KICK, ACTION_OK_DL_NETPLAY_KICK_LIST },
   { MENU_ENUM_LABEL_NETPLAY_BAN, ACTION_OK_DL_NETPLAY_BAN_LIST },
   { MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS, ACTION_OK_DL_NETPLAY_LOBBY_FILTERS_LIST },
   { MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS, ACTION_OK_DL_SUBSYSTEM_SETTINGS_LIST },
   { MENU_ENUM_LABEL_SESSION_SETUP, ACTION_OK_DL_SESSION_SETUP },
   { MENU_ENUM_LABEL_SESSION_CORE, ACTION_OK_DL_SESSION_CORE_LIST },
   { MENU_ENUM_LABEL_NETWORK_SETTINGS, ACTION_OK_DL_NETWORK_SETTINGS_LIST },
   { MENU_ENUM_LABEL_LAKKA_SERVICES, ACTION_OK_DL_LAKKA_SERVICES_LIST },
   { MENU_ENUM_LABEL_USER_SETTINGS, ACTION_OK_DL_USER_SETTINGS_LIST },
   { MENU_ENUM_LABEL_DIRECTORY_SETTINGS, ACTION_OK_DL_DIRECTORY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_PRIVACY_SETTINGS, ACTION_OK_DL_PRIVACY_SETTINGS_LIST },
   { MENU_ENUM_LABEL_MIDI_SETTINGS, ACTION_OK_DL_MIDI_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CAMERA_SETTINGS, ACTION_OK_DL_CAMERA_SETTINGS_LIST },
   { MENU_ENUM_LABEL_CORE_MANAGER_LIST, ACTION_OK_DL_CORE_MANAGER_LIST },
};

static enum msg_hash_enums ok_dl_row_id(const void *rows, size_t i)
{
   return (enum msg_hash_enums)((const ok_dl_map_t*)rows)[i].enum_idx;
}

static int ok_dl_find(enum msg_hash_enums id)
{
   static uint16_t buckets[256];
   static menu_label_index_t ix = MENU_LABEL_INDEX(buckets);
   return menu_enum_index_find(&ix, ok_dl_map, ARRAY_SIZE(ok_dl_map),
         ok_dl_row_id, id);
}

static int action_ok_dl_from_map(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t i;
   /* The ok callback signature carries no enum_idx, so fetch the
    * entry's cbs and key on the same cbs->enum_idx the bind path
    * matched on. The entry's label string is not a usable key:
    * saved Explore views are appended under
    * MENU_ENUM_LABEL_GOTO_EXPLORE with the .lvw path in the label
    * slot, so a string compare against the canonical label misses
    * and falls through to the archive/file browser. */
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = menu_list
         ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   menu_file_list_cbs_t *cbs  = selection_buf
         ? (menu_file_list_cbs_t*)
           menu_rows_get_actiondata_at_offset(selection_buf, idx) : NULL;

   if (cbs && cbs->enum_idx != MSG_UNKNOWN)
   {
      int row = ok_dl_find((enum msg_hash_enums)cbs->enum_idx);
      if (row >= 0)
         return generic_action_ok_displaylist_push(path, NULL,
               label, type, idx, entry_idx,
               (unsigned)ok_dl_map[row].dl_id);
   }

   /* Entries reachable without a live selection buffer still
    * resolve when their label is the canonical one. */
   for (i = 0; i < ARRAY_SIZE(ok_dl_map); i++)
      if (string_is_equal(label,
            msg_hash_to_str((enum msg_hash_enums)ok_dl_map[i].enum_idx)))
         return generic_action_ok_displaylist_push(path, NULL,
               label, type, idx, entry_idx,
               (unsigned)ok_dl_map[i].dl_id);
   return generic_action_ok_displaylist_push(path, NULL,
         label, type, idx, entry_idx, ACTION_OK_DL_OPEN_ARCHIVE);
}


/**
 * menu_content_find_first_core:
 * @core_info            : Core info list handle.
 * @dir                  : Directory. Gets joined with @path.
 * @path                 : Path. Gets joined with @dir.
 * @menu_label           : Label identifier of menu setting.
 * @s                    : Deferred core path. Will be filled in
 *                         by function.
 * @len                  : Size of @s.
 *
 * Gets deferred core.
 *
 * Returns: false if there are multiple deferred cores and a
 * selection needs to be made from a list, otherwise
 * returns true and fills in @s with path to core.
 **/
static bool menu_content_find_first_core(
      menu_content_ctx_defer_info_t *def_info,
      bool load_content_with_current_core, char *s, size_t len)
{
   const core_info_t *info          = NULL;
   size_t supported                 = 0;
   core_info_list_t *core_info      = (core_info_list_t*)def_info->data;
   const char *default_info_dir     = def_info->dir;

   if (default_info_dir && *default_info_dir)
   {
      const char *default_info_path = def_info->path;
      size_t default_info_length    = def_info->len;

      if (default_info_path && *default_info_path)
         fill_pathname_join_special(def_info->s,
               default_info_dir, default_info_path,
               default_info_length);

#ifdef HAVE_COMPRESSION
      if (path_is_compressed_file(default_info_dir))
      {
         size_t _len = strlen(default_info_dir);
         /* In case of a compressed archive, we have to join with a hash */
         /* We are going to write at the position of dir: */
         def_info->s[_len] = '#';
      }
#endif
   }

   if (core_info)
      core_info_list_get_supported_cores(core_info,
            def_info->s, &info,
            &supported);

#ifdef HAVE_DYNAMIC
   /* Don't suggest cores if a core is manually loaded. */
   if (     !path_is_empty(RARCH_PATH_CORE_LAST)
         && !config_get_ptr()->bools.core_suggest_always)
      load_content_with_current_core = true;
#endif

   /* We started the menu with 'Load Content', we are
    * going to use the current core to load this. */
   if (load_content_with_current_core)
   {
      core_info_t *current = NULL;
      core_info_get_current_core(&current);
      /* Until core_info_load() has matched the loaded core against
       * the info list, the current-core entry is a zeroed shell
       * with no path (core_info_init_current_core()); it cannot be
       * used to load content, so fall back to the scanned list. */
      if (current && current->path && *current->path)
      {
         info      = current;
         supported = 1;
      }
   }

   /* There are multiple deferred cores and a
    * selection needs to be made from a list, return 0. */
   if (supported != 1 || !info || !info->path || !*info->path)
      return false;

   strlcpy(s, info->path, len);

   return true;
}

static int file_load_with_detect_core_wrapper(
      enum msg_hash_enums enum_label_idx,
      size_t idx, size_t entry_idx,
      const char *path, const char *label,
      unsigned type, bool is_carchive)
{
   int ret                             = 0;
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;

   if (!menu)
      return -1;

   {
      menu_content_ctx_defer_info_t def_info;
#if TARGET_OS_IPHONE
      char tmp_path[PATH_MAX_LENGTH];
#endif
      char menu_path_new[PATH_MAX_LENGTH];
      char new_core_path[PATH_MAX_LENGTH];
      const char *menu_path                  = NULL;
      const char *menu_label                 = NULL;
      core_info_list_t *list                 = NULL;
      new_core_path[0]    = menu_path_new[0] = '\0';

      menu_entries_get_last_stack(&menu_path, &menu_label, NULL, NULL, NULL);

#if TARGET_OS_IPHONE
      if (menu_path)
      {
         fill_pathname_expand_special(tmp_path, menu_path, sizeof(tmp_path));
         menu_path = tmp_path;
      }
#endif

      if (menu_path && *menu_path)
         strlcpy(menu_path_new, menu_path, sizeof(menu_path_new));

      if (string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR))
      {
         if (path_is_absolute(menu->scratch_buf))
            strlcpy(menu_path_new, menu->scratch_buf, sizeof(menu_path_new));
         else
         {
#if TARGET_OS_IPHONE
            fill_pathname_join_special(tmp_path,
                  menu->scratch2_buf, menu->scratch_buf, sizeof(tmp_path));
            fill_pathname_expand_special(menu_path_new, tmp_path, sizeof(menu_path_new));
#else
            fill_pathname_join_special(menu_path_new,
                  menu->scratch2_buf, menu->scratch_buf, sizeof(menu_path_new));
#endif
         }
      }
      else if (string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR))
      {
         if (path_is_absolute(menu->scratch_buf))
            strlcpy(menu_path_new, menu->scratch_buf, sizeof(menu_path_new));
         else
            fill_pathname_join_special(menu_path_new,
                  menu->scratch2_buf, menu->scratch_buf, sizeof(menu_path_new));
      }

      core_info_get_list(&list);

      /* If loading a directory, use only path */
      if (!path && *menu_path_new)
      {
         strlcpy(menu->deferred_path, menu_path_new,
                 sizeof(menu->deferred_path));
         strlcpy(menu->detect_content_path, menu_path_new,
                 sizeof(menu->detect_content_path));
         path = menu->detect_content_path;
         menu_path_new[0] = '\0';
      }

      def_info.data       = list;
      def_info.dir        = menu_path_new;
      def_info.path       = path;
      def_info.menu_label = menu_label;
      def_info.s          = menu->deferred_path;
      def_info.len        = sizeof(menu->deferred_path);

      if (menu_content_find_first_core(&def_info, false, new_core_path,
               sizeof(new_core_path)))
         ret = -1;

      if (     !is_carchive
            && (path && *path)
            && *menu_path_new)
         fill_pathname_join_special(menu->detect_content_path,
               menu_path_new, path,
               sizeof(menu->detect_content_path));

      /* Return to idx 0 */
      if (enum_label_idx == MENU_ENUM_LABEL_COLLECTION)
         return generic_action_ok_displaylist_push(
               path, NULL,
               NULL, menu->rpl_entry_selection_ptr,
               0, entry_idx,
               ACTION_OK_DL_DEFERRED_CORE_LIST_SET);

      switch (ret)
      {
         case -1:
            {
               content_ctx_info_t content_info;

               content_info.argc        = 0;
               content_info.argv        = NULL;
               content_info.args        = NULL;
               content_info.environ_get = NULL;

               if (!task_push_load_content_with_new_core_from_menu(
                        new_core_path, def_info.s,
                        &content_info,
                        CORE_TYPE_PLAIN,
                        NULL, NULL))
                  return -1;

               menu_driver_set_last_start_content(menu_st, def_info.s);

               ret = 0;
               break;
            }
         case 0:
            ret = generic_action_ok_displaylist_push(
                  path, NULL,
                  label, type,
                  idx, entry_idx,
                  ACTION_OK_DL_DEFERRED_CORE_LIST);
            break;
         default:
            break;
      }
   }

   return ret;
}

static int action_ok_file_load_with_detect_core_carchive(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   fill_pathname_join_delim(menu->detect_content_path,
         menu->detect_content_path, path,
         '#', sizeof(menu->detect_content_path));

   type  = 0;
   label = NULL;

   return file_load_with_detect_core_wrapper(
         MSG_UNKNOWN, idx, entry_idx,
         path, label, type, true);
}

static int action_ok_file_load_with_detect_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   bool is_dir = (entry_idx == FILE_TYPE_USE_DIRECTORY
         && string_is_equal(label,
                  MENU_ENUM_LABEL_USE_THIS_DIRECTORY_STR));
   if (is_dir)
      path     = NULL;

   type        = 0;
   label       = NULL;
   return file_load_with_detect_core_wrapper(
         MSG_UNKNOWN, idx, entry_idx,
         path, label, type, false);
}

static int action_ok_file_load_with_detect_core_collection(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   type  = 0;
   label = NULL;

   return file_load_with_detect_core_wrapper(
         MENU_ENUM_LABEL_COLLECTION,
         idx, entry_idx,
         path, label, type, false);
}

void menu_apply_wallpaper_path(const char *path)
{
   struct menu_state *menu = menu_state_get_ptr();
   settings_t *settings = config_get_ptr();
   settings->uints.menu_xmb_shader_pipeline = XMB_SHADER_PIPELINE_WALLPAPER;
   if (path != settings->paths.path_menu_wallpaper)
      configuration_set_string(settings, settings->paths.path_menu_wallpaper, path);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   if (menu->driver_ctx && menu->driver_ctx->environ_cb
         && menu->driver_ctx->environ_cb(MENU_ENVIRON_SET_WALLPAPER,
               settings->paths.path_menu_wallpaper, menu->userdata) == 0)
      return;
   task_push_image_load(settings->paths.path_menu_wallpaper,
         gfx_surface_wants_rgba(), 0, menu_display_wallpaper_cap(),
         menu_display_handle_wallpaper_upload, NULL);
}

static int set_path_generic(const char *label, const char *action_path)
{
   rarch_setting_t *setting = menu_setting_find(label);

   if (setting)
   {
      if (setting->value.target.string)
         strlcpy(setting->value.target.string, action_path, setting->size);
      /* menu_setting_generic() runs the change handler; it was run
       * here as well, and the row's command fired twice */
      return menu_setting_generic(setting, 0, false);
   }

   return 0;
}

int generic_action_ok_command(enum event_command cmd)
{
#ifdef HAVE_AUDIOMIXER
   settings_t *settings      = config_get_ptr();
   bool audio_enable_menu    = settings->bools.audio_enable_menu;
   bool audio_enable_menu_ok = settings->bools.audio_enable_menu_ok;

   if (audio_enable_menu && audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   if (!command_event(cmd, NULL))
      return -1;
   return 0;
}

/* The label of the list a screen's Shader row is in, below each
 * directory the row's list went through */
static const char *action_ok_video_screen_shader_row_list(void)
{
   menu_rows_t *stack = MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0);
   size_t i           = stack ? stack->size : 0;
   while (i-- > 0)
      if (!string_is_equal(stack->list[i].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST_STR))
         return stack->list[i].label;
   return NULL;
}

int menu_load_core_path(const char *action_path)
{
   int ret = 0;
   content_ctx_info_t content_info;

   if (task_content_session_load_pending())
      return 0;

   content_info.argc        = 0;
   content_info.argv        = NULL;
   content_info.args        = NULL;
   content_info.environ_get = NULL;

   if (!task_push_load_new_core(
            action_path, NULL,
            &content_info,
            CORE_TYPE_PLAIN,
            NULL, NULL))
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* Held back for its check: loads after it, or asks */
      task_content_park_core_load(action_path);
#endif
#ifndef HAVE_DYNAMIC
      ret = -1;
#endif
   }
   menu_entries_flush_stack(NULL, MENU_SETTINGS);
   return ret;
}

static int generic_action_ok(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned id, enum msg_hash_enums flush_id)
{
#if TARGET_OS_IPHONE
   char tmp_path[PATH_MAX_LENGTH];
#endif
   char action_path[PATH_MAX_LENGTH];
   unsigned flush_type               = 0;
   int ret                           = 0;
   enum msg_hash_enums enum_idx      = MSG_UNKNOWN;
   const char             *menu_path = NULL;
   const char            *menu_label = NULL;
   const char *flush_char            = NULL;
   struct menu_state *menu_st        = menu_state_get_ptr();
   menu_handle_t *menu               = menu_st->driver_data;
   settings_t *settings              = config_get_ptr();
#ifdef HAVE_AUDIOMIXER
   bool audio_enable_menu            = settings->bools.audio_enable_menu;
   bool audio_enable_menu_ok         = settings->bools.audio_enable_menu_ok;
   if (audio_enable_menu && audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   if (!menu)
      return -1;

   menu_entries_get_last_stack(&menu_path,
         &menu_label, NULL, &enum_idx, NULL);

#if TARGET_OS_IPHONE
   fill_pathname_expand_special(tmp_path, menu_path, sizeof(tmp_path));
   menu_path = tmp_path;
#endif

   if (id == ACTION_OK_SESSION_ADD_ROM)
   {
      size_t len;
      if (string_is_empty(path))
         return menu_session_rom_path_error();
      if (path_is_absolute(path))
         return menu_session_stage_rom(path, strlen(path));
      len = fill_pathname_join_special(action_path,
            menu_path, path, sizeof(action_path));
      return menu_session_stage_rom(action_path, len);
   }

   if (id == ACTION_OK_LOAD_PRESET && path && menu_quick_shader_collection(menu_path))
      strlcpy(action_path,path,sizeof(action_path));
   else if (path && *path)
      fill_pathname_join_special(action_path,
            menu_path, path, sizeof(action_path));
   else
      strlcpy(action_path, menu_path, sizeof(action_path));

   switch (id)
   {
      case ACTION_OK_LOAD_WALLPAPER:
         flush_char = MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST_STR;
         if (filestream_exists(action_path))
         {
            menu_apply_wallpaper_path(action_path);
         }
         break;
      case ACTION_OK_LOAD_CORE:
         return menu_load_core_path(action_path);
      case ACTION_OK_LOAD_CONFIG_FILE:
#ifdef HAVE_CONFIGFILE
         {
            struct menu_state *menu_st      = menu_state_get_ptr();
            flush_type                      = MENU_SETTINGS;

            disp_get_ptr()->flags          |= GFX_DISP_FLAG_MSG_FORCE;

            /* config_replace() performs a full driver/menu
             * reinitialisation and may switch the active menu driver,
             * freeing the current menu instance. Performing it here -
             * from within the menu action dispatch - would invalidate
             * the menu lists (selection_buf/menu_stack) still in use by
             * generic_menu_entry_action() and its callers, leading to a
             * use-after-free. Defer it: runloop_check_state() performs
             * the load on the next frame, before the menu is iterated. */
            strlcpy(menu_st->pending_config_path, action_path,
                  sizeof(menu_st->pending_config_path));
            menu_st->flags                 |= MENU_ST_FLAG_PENDING_CONFIG_REPLACE;
         }
#endif
         break;
      case ACTION_OK_LOAD_PRESET:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            struct video_shader      *shader  = menu_shader_get();
            flush_char = msg_hash_to_str(flush_id);

            /* Cache selected shader parent directory/file name */
            menu_driver_set_last_shader_preset_path(action_path);

            /* Check whether this a load or append action */
            if (string_is_equal(menu_label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND_STR) ||
                string_is_equal(menu_label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND_STR))
               menu_shader_manager_append_preset(shader, action_path,
                                                 string_is_equal(menu_label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND_STR));
            else if (menu_shader_manager_set_preset(shader,
                     menu_driver_get_last_shader_preset_type(),
                     action_path, true)
                  && menu_st->driver_ctx && menu_st->driver_ctx->environ_cb
                  && menu_st->driver_ctx->environ_cb(
                     MENU_ENVIRON_FULLSCREEN_PRESET_APPLIED, NULL,
                     menu_st->userdata) == 0)
               return 0; /* The viewer already popped the shader stack. */
         }
#endif
         break;
      case ACTION_OK_LOAD_SHADER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            struct video_shader *shader           = menu_shader_get();
            struct video_shader_pass *shader_pass = shader ? &shader->pass[menu->scratchpad.unsigned_var] : NULL;
            flush_char                            = msg_hash_to_str((enum msg_hash_enums)flush_id);

            if (shader_pass)
            {
               /* Cache selected shader parent directory/file name */
               menu_driver_set_last_shader_pass_path(action_path);

               strlcpy(
                     shader_pass->source.path,
                     action_path,
                     sizeof(shader_pass->source.path));
               video_shader_resolve_parameters(shader);

               shader->flags |= SHDR_FLAG_MODIFIED;
            }
         }
#endif
         break;
      case ACTION_OK_LOAD_STREAM_CONFIGFILE:
         flush_char       = msg_hash_to_str(flush_id);
         if (settings)
         {
            configuration_set_string(settings,
                  settings->paths.path_stream_config, action_path);
         }
         break;
      case ACTION_OK_LOAD_RECORD_CONFIGFILE:
         flush_char           = msg_hash_to_str(flush_id);
         if (settings)
         {
            configuration_set_string(settings,
                  settings->paths.path_record_config, action_path);
         }
         break;
      case ACTION_OK_LOAD_REMAPPING_FILE:
         flush_char = msg_hash_to_str(flush_id);
         menu_remap_file_load(action_path);
         break;
      case ACTION_OK_LOAD_OVERRIDE_FILE:
#ifdef HAVE_CONFIGFILE
         flush_char = msg_hash_to_str(flush_id);
         if (!menu_override_file_load(action_path))
            return -1;
#endif
         break;
      case ACTION_OK_LOAD_CHEAT_FILE:
#ifdef HAVE_CHEATS
         flush_char = msg_hash_to_str(flush_id);
         cheat_manager_state_free();

         if (!cheat_manager_load(action_path, false))
            return -1;
#endif
         break;
      case ACTION_OK_LOAD_CHEAT_FILE_APPEND:
#ifdef HAVE_CHEATS
         flush_char = msg_hash_to_str(flush_id);

         if (!cheat_manager_load(action_path, true))
            return -1;
#endif
         break;
      case ACTION_OK_LOAD_RGUI_MENU_THEME_PRESET:
         flush_char = MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST_STR;
         if (settings)
         {
            configuration_set_string(settings,
                  settings->paths.path_rgui_theme_preset, action_path);
         }
         break;
      case ACTION_OK_LOAD_VIDEO_SCREEN_SHADER:
         flush_char = action_ok_video_screen_shader_row_list();
         video_driver_screen_set_shader(menu->scratchpad.unsigned_var,
               action_path);
         break;
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      case ACTION_OK_LOAD_VULKAN_DRIVER:
         flush_char = MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST_STR;
         if (type == FILE_TYPE_VULKAN_DRIVER_SYSTEM)
         {
            if (settings && *settings->paths.path_vulkan_driver)
               configuration_set_string(settings,
                     settings->paths.path_vulkan_driver, "");
         }
         else if (settings)
         {
            configuration_set_string(settings,
                  settings->paths.path_vulkan_driver, action_path);
            vulkan_custom_driver_picked(settings->paths.path_vulkan_driver);
         }
         break;
#endif
      case ACTION_OK_SUBSYSTEM_ADD:
         /* Return to the subsystem list (which rebuilds to offer the
          * next required ROM, or the Load entry once all are set)
          * instead of flushing all the way back to the main menu. */
         flush_char = MENU_ENUM_LABEL_DEFERRED_SUBSYSTEM_SETTINGS_LIST_STR;
         content_add_subsystem(action_path);
         break;
      case ACTION_OK_SET_DIRECTORY:
         flush_char = MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST_STR;
#ifdef HAVE_COCOATOUCH
         /* For iOS, set the path using realpath because the
          * path name can start with /private and this ensures
          * the path starts with it.
          *
          * This will allow the path to be properly substituted
          * when fill_pathname_expand_special
          * is called.
          */
         {
            char real_action_path[PATH_MAX_LENGTH];
            real_action_path[0] = '\0';
            realpath(action_path, real_action_path);
            strlcpy(action_path, real_action_path, sizeof(action_path));
         }
#endif
         ret        = set_path_generic(menu->filebrowser_label, action_path);
         break;
      case ACTION_OK_SET_PATH_VIDEO_FILTER:
         flush_char = MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH_AUDIO_FILTER:
         flush_char = MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH_OVERLAY:
#ifdef HAVE_OVERLAY
         if (menu_st->overlay_picker_depth)
         {
            menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
            size_t depth = menu_st->overlay_picker_depth;
            unsigned assignment = menu_st->overlay_picker_assignment;
            menu_st->overlay_picker_depth = 0;
            menu_st->overlay_picker_assignment = 0;
            if (depth < stack->size)
            {
               const struct menu_row *picker = &stack->list[depth - 1];
               bool remote = string_is_equal(picker->label, msg_hash_to_str(MSG_REMOTE_PAD_LAYOUT));
               unsigned scope = menu_overlay_picker_scope(picker->path);
               if (remote || string_is_equal(picker->path, OVERLAY_V2_PICKER_PATH)
                     || (!assignment && (string_is_equal(picker->path, OZ_OVERLAY_HOME_PATH)
                           || string_is_equal(picker->path, OZ_OVERLAY_TEMPLATE_PATH)))
                     || (scope && scope == assignment))
               {
                  while (stack->size > depth)
                  {
                     size_t before = stack->size;
                     menu_entries_pop_stack(&menu_st->selection_ptr, 0, false);
                     if (stack->size >= before)
                        return -1;
                  }
                  if (assignment)
                  {
                     if (menu_overlay_apply_assignment(assignment - 1, action_path) && scope)
                        menu_entries_pop_stack(&menu_st->selection_ptr, 0, true);
                     return 0;
                  }
                  return generic_action_ok_displaylist_push(action_path, NULL,
                        remote ? "remote_pad_editor_from" : "overlay_editor_from",
                        MENU_SETTING_ACTION, menu_st->selection_ptr, MSG_OZONE_LAYOUT_COPY,
                        ACTION_OK_DL_OVERLAY_EDITOR_LIST);
               }
            }
            /* A stale picker must never replace the global overlay. */
            return -1;
         }
#endif
         flush_char = MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR;
         retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL);
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH_OSK_OVERLAY:
         flush_char = MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH_VIDEO_FONT:
         flush_char = MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_MANUAL_CONTENT_SCAN_DAT_FILE:
         flush_char = MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH_NFC_TAG:
         flush_char = MENU_ENUM_LABEL_CONTENT_SETTINGS_STR;
         ret        = set_path_generic(menu_label, action_path);
         break;
      case ACTION_OK_SET_PATH:
         flush_type = MENU_SETTINGS;
         ret        = set_path_generic(menu_label, action_path);
         break;
      default:
         flush_char = msg_hash_to_str(flush_id);
         break;
   }

   menu_entries_flush_stack(flush_char, flush_type);

   return ret;
}

int menu_load_content_path(const char *_path, unsigned _type)
{
   content_ctx_info_t content_info;
   struct menu_state *menu_st          = menu_state_get_ptr();
   content_info.argc                   = 0;
   content_info.argv                   = NULL;
   content_info.args                   = NULL;
   content_info.environ_get            = NULL;
   if (!task_push_load_content_with_core(
            _path, &content_info,
            (enum rarch_core_type)_type, NULL, NULL))
      return -1;
   menu_driver_set_last_start_content(menu_st, _path);
   return 0;
}

static int default_action_ok_load_content_from_playlist_from_menu(const char *_path,
      const char *path, const char *entry_label)
{
   content_ctx_info_t content_info;
   content_info.argc                   = 0;
   content_info.argv                   = NULL;
   content_info.args                   = NULL;
   content_info.environ_get            = NULL;
   if (!task_push_load_content_from_playlist_from_menu(
            _path, path, entry_label,
            &content_info,
            NULL, NULL))
      return -1;
   return 0;
}

DEFAULT_ACTION_OK_SET(action_ok_set_path_audiofilter, ACTION_OK_SET_PATH_AUDIO_FILTER, MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_set_path_videofilter, ACTION_OK_SET_PATH_VIDEO_FILTER, MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_set_path_overlay,     ACTION_OK_SET_PATH_OVERLAY,      MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_set_path_osk_overlay, ACTION_OK_SET_PATH_OSK_OVERLAY,  MSG_UNKNOWN)

#ifdef HAVE_OVERLAY
static int action_ok_builtin_overlay(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   int ret;
   if (type == FILE_TYPE_OSK_BUILTIN)
   {
      if (entry_idx >= ARRAY_SIZE(overlay_builtin_keyboards))
         return -1;
      ret = set_path_generic(MENU_ENUM_LABEL_OSK_OVERLAY_PRESET_STR,
            overlay_builtin_keyboards[entry_idx].path);
      menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST_STR, 0);
      return ret;
   }
   if (entry_idx > ARRAY_SIZE(overlay_builtin_pads)
         || (entry_idx == ARRAY_SIZE(overlay_builtin_pads) && !path_is_valid(path)))
      return -1;
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL);
   ret = set_path_generic(MENU_ENUM_LABEL_OVERLAY_PRESET_STR,
         entry_idx == ARRAY_SIZE(overlay_builtin_pads) ? path : overlay_builtin_pads[entry_idx].path);
   menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR, 0);
   return ret;
}
#endif

#ifdef HAVE_COMPRESSION
static int action_ok_compressed_archive_push_overlay(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_handle_t *menu        = menu_st->driver_data;
   menu_list_t *menu_list     = menu_st->entries.list;
   const char *menu_path      = NULL;
   settings_t *settings       = config_get_ptr();

   if (!menu)
      return -1;

   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);

   /* Set scratch buffers so deferred_archive_open can build
    * the full archive path (same as COMPRESSED_ARCHIVE_PUSH) */
   if (path && *path)
      strlcpy(menu->scratch_buf, path, sizeof(menu->scratch_buf));
   if (menu_path && *menu_path)
      strlcpy(menu->scratch2_buf, menu_path, sizeof(menu->scratch2_buf));

   /* Build detect_content_path for later use by the
    * in-archive file selection handler */
   if (menu_path && path)
      fill_pathname_join_special(menu->detect_content_path,
            menu_path, path,
            sizeof(menu->detect_content_path));

   /* Go directly to browsing the archive contents */
   menu_displaylist_info_init(&info);
   info.list          = MENU_LIST_GET(menu_list, 0);
   info.type          = type;
   info.directory_ptr = idx;
   info.label         = strdup(MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR);
   info.path          = strdup(path);
   info.enum_idx      = MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN;

   if (menu_displaylist_ctl(DISPLAYLIST_GENERIC, &info, settings))
   {
      if (menu_displaylist_process(&info))
      {
         menu_displaylist_info_free(&info);
         return 0;
      }
   }

   menu_displaylist_info_free(&info);
   return -1;
}

static int action_ok_set_path_overlay_carchive(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   rarch_setting_t *setting;
   char action_path[PATH_MAX_LENGTH];
   menu_handle_t *menu    = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   /* detect_content_path holds the path to the archive,
    * set when "Open Archive" was selected */
   if (path && *path)
      fill_pathname_join_delim(action_path,
            menu->detect_content_path, path,
            '#', sizeof(action_path));
   else
      strlcpy(action_path,
            menu->detect_content_path, sizeof(action_path));

   RARCH_LOG("[Overlay] Setting overlay from archive: \"%s\"\n",
         action_path);

   retroarch_override_setting_set(
         RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL);

   setting = menu_setting_find_enum(MENU_ENUM_LABEL_OVERLAY_PRESET);
   if (setting)
   {
      if (setting->value.target.string)
         strlcpy(setting->value.target.string,
               action_path, setting->size);
      if (setting->actions->change)
         setting->actions->change(setting);
   }

   menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR, 0);
   return 0;
}
#endif
DEFAULT_ACTION_OK_SET(action_ok_set_path_video_font,  ACTION_OK_SET_PATH_VIDEO_FONT,   MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_set_path,             ACTION_OK_SET_PATH,              MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_set_path_nfc_tag,     ACTION_OK_SET_PATH_NFC_TAG,      MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_load_core,            ACTION_OK_LOAD_CORE,             MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_config_load,          ACTION_OK_LOAD_CONFIG_FILE,      MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_subsystem_add,        ACTION_OK_SUBSYSTEM_ADD,         MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_session_add_rom,      ACTION_OK_SESSION_ADD_ROM,       MSG_UNKNOWN)
DEFAULT_ACTION_OK_SET(action_ok_cheat_file_load,      ACTION_OK_LOAD_CHEAT_FILE,       MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS)
DEFAULT_ACTION_OK_SET(action_ok_cheat_file_load_append,      ACTION_OK_LOAD_CHEAT_FILE_APPEND,       MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS)
DEFAULT_ACTION_OK_SET(action_ok_record_configfile_load,      ACTION_OK_LOAD_RECORD_CONFIGFILE,       MENU_ENUM_LABEL_RECORDING_SETTINGS)
DEFAULT_ACTION_OK_SET(action_ok_stream_configfile_load,      ACTION_OK_LOAD_STREAM_CONFIGFILE,       MENU_ENUM_LABEL_RECORDING_SETTINGS)
DEFAULT_ACTION_OK_SET(action_ok_remap_file_load,      ACTION_OK_LOAD_REMAPPING_FILE,   MENU_ENUM_LABEL_DEFERRED_REMAP_FILE_MANAGER_LIST)
DEFAULT_ACTION_OK_SET(action_ok_override_file_load,   ACTION_OK_LOAD_OVERRIDE_FILE,    MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_OVERRIDE_OPTIONS)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
DEFAULT_ACTION_OK_SET(action_ok_shader_preset_load,   ACTION_OK_LOAD_PRESET,           MENU_ENUM_LABEL_SHADER_OPTIONS)
DEFAULT_ACTION_OK_SET(action_ok_shader_pass_load,     ACTION_OK_LOAD_SHADER_PASS,      MENU_ENUM_LABEL_SHADER_OPTIONS)
DEFAULT_ACTION_OK_SET(action_ok_video_screen_shader_load, ACTION_OK_LOAD_VIDEO_SCREEN_SHADER, MSG_UNKNOWN)
#endif
DEFAULT_ACTION_OK_SET(action_ok_rgui_menu_theme_preset_load,  ACTION_OK_LOAD_RGUI_MENU_THEME_PRESET,  MENU_ENUM_LABEL_MENU_SETTINGS)
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
DEFAULT_ACTION_OK_SET(action_ok_vulkan_driver_load,  ACTION_OK_LOAD_VULKAN_DRIVER,  MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST)
#endif
DEFAULT_ACTION_OK_SET(action_ok_set_manual_content_scan_dat_file, ACTION_OK_SET_MANUAL_CONTENT_SCAN_DAT_FILE, MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST)

static int action_ok_file_load(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char menu_path_new[PATH_MAX_LENGTH];
   char full_path_new[PATH_MAX_LENGTH];
   const char *menu_label              = NULL;
   const char *menu_path               = NULL;
   rarch_setting_t *setting            = NULL;
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;
   menu_list_t *menu_list              = menu_st->entries.list;
   menu_rows_t *menu_stack             = MENU_LIST_GET(menu_list, 0);

   if (     filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SUBSYSTEM
         || filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
   {
      bool is_session = (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION);
      const char *dir;
      size_t dir_len;
      size_t full_len;

      if (!menu)
         return -1;

      dir = menu->scratch_buf;
      if (is_session && path_is_absolute(dir))
         dir_len = strlen(dir);
      else
      {
         dir_len = fill_pathname_join_special(menu_path_new,
               menu->scratch2_buf, dir,
               sizeof(menu_path_new));
         dir     = menu_path_new;
      }
      if (is_session && dir_len >= sizeof(menu_path_new))
         return menu_session_rom_path_error();
      switch (type)
      {
         case FILE_TYPE_IN_CARCHIVE:
            /* The join clamps its result even when '#' or the member is lost. */
            if (is_session && (!path
                  || strlen(path) >= sizeof(full_path_new) - dir_len - 1))
               return menu_session_rom_path_error();
            full_len = fill_pathname_join_delim(full_path_new, dir, path,
                  '#', sizeof(full_path_new));
            break;
         default:
            full_len = fill_pathname_join_special(full_path_new, dir, path,
                  sizeof(full_path_new));
            break;
      }

      if (is_session)
         return menu_session_stage_rom(full_path_new, full_len);
      content_add_subsystem(full_path_new);
      menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_SUBSYSTEM_SETTINGS_LIST_STR, 0);
      return 0;
   }

   if (menu_stack && menu_stack->size)
   {
      menu_path  = menu_stack->list[menu_stack->size - 1].path;
      menu_label = menu_stack->list[menu_stack->size - 1].label;
   }

   if (menu_label && *menu_label)
      setting = menu_setting_find(menu_label);

   /* Its row is in the Quick Menu, not under Settings */
   if (setting && setting->enum_idx == MENU_ENUM_LABEL_NFC_TAG)
      return action_ok_set_path_nfc_tag(path, label, type, idx, entry_idx);

   if (setting && setting->type == ST_PATH)
      return action_ok_set_path(path, label, type, idx, entry_idx);

   if (menu_label && (string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR)
            || string_is_equal(menu_label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)))
   {
      if (!menu)
         return -1;
      fill_pathname_join_special(menu_path_new,
            menu->scratch2_buf, menu->scratch_buf, sizeof(menu_path_new));
      menu_path = menu_path_new;
   }
   else if (!menu_path)
      menu_path = "";

   switch (type)
   {
      case FILE_TYPE_IN_CARCHIVE:
         fill_pathname_join_delim(full_path_new, menu_path, path,
               '#', sizeof(full_path_new));
         break;
      default:
         fill_pathname_join_special(full_path_new, menu_path, path,
               sizeof(full_path_new));
         break;
   }

   return menu_load_content_path(full_path_new,
         CORE_TYPE_PLAIN);
}

static bool playlist_entry_path_is_valid(const char *entry_path)
{
   const char *archive_delim = NULL;
   if (!entry_path || !*entry_path)
      return false;
   archive_delim = path_get_archive_delim(entry_path);
   if (archive_delim)
   {
      char buf[PATH_MAX_LENGTH];
      /* Archive path: validate the portion before the delimiter */
      size_t __len = (size_t)(archive_delim - entry_path);
      if (__len == 0 || __len >= sizeof(buf))
         return false;
      memcpy(buf, entry_path, __len);
      buf[__len] = '\0';
      return path_is_valid(buf);
   }

   return path_is_valid(entry_path);
}

static int action_ok_playlist_entry_collection(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char content_path[PATH_MAX_LENGTH];
   char content_label[NAME_MAX_LENGTH];
   char core_path[PATH_MAX_LENGTH];
   size_t selection_ptr                   = entry_idx;
   bool playlist_initialized              = false;
   playlist_t *playlist                   = NULL;
   playlist_t *tmp_playlist               = NULL;
   const struct playlist_entry *entry     = NULL;
   core_info_t* core_info                 = NULL;
   bool core_is_builtin                   = false;
   menu_handle_t *menu                    = menu_state_get_ptr()->driver_data;
   settings_t *settings                   = config_get_ptr();
   bool playlist_sort_alphabetical        = settings->bools.playlist_sort_alphabetical;
   const char *path_content_history       = settings->paths.path_content_history;
   const char *path_content_image_history = settings->paths.path_content_image_history;
   const char *path_content_music_history = settings->paths.path_content_music_history;
   const char *path_content_video_history = settings->paths.path_content_video_history;

   content_path[0]  = '\0';
   content_label[0] = '\0';
   core_path[0]     = '\0';

   if (!menu)
      goto error;

   /* Get playlist */
   if (!(tmp_playlist = playlist_get_cached()))
   {
      playlist_config_t playlist_config;
      enum playlist_sort_mode current_sort_mode;
      /* If playlist is not cached, have to load
       * it here
       * > Since the menu will always sort playlists
       *   based on current user config, have to do
       *   the same here - otherwise entry_idx may
       *   go out of sync... */
      bool is_content_history =    string_is_equal(menu->db_playlist_file, path_content_history)
                                || string_is_equal(menu->db_playlist_file, path_content_image_history)
                                || string_is_equal(menu->db_playlist_file, path_content_music_history)
                                || string_is_equal(menu->db_playlist_file, path_content_video_history);

      playlist_config.capacity               = COLLECTION_SIZE;
      playlist_config.old_format             = settings->bools.playlist_use_old_format;
      playlist_config.compress               = settings->bools.playlist_compression;
      playlist_config.fuzzy_archive_match    = settings->bools.playlist_fuzzy_archive_match;
      playlist_config_set_base_content_directory(&playlist_config, settings->bools.playlist_portable_paths ? settings->paths.directory_menu_content : NULL);
      playlist_config_set_path(&playlist_config, menu->db_playlist_file);

      if (!(tmp_playlist = playlist_init(&playlist_config)))
         goto error;

      current_sort_mode = playlist_get_sort_mode(tmp_playlist);

      if (     !is_content_history
          && ((playlist_sort_alphabetical && (current_sort_mode == PLAYLIST_SORT_MODE_DEFAULT))
          ||  (current_sort_mode == PLAYLIST_SORT_MODE_ALPHABETICAL)))
         playlist_qsort(tmp_playlist);

      playlist_initialized = true;
   }

   playlist = tmp_playlist;

   /* Get playlist entry */
   playlist_get_index(playlist, selection_ptr, &entry);
   if (!entry)
      goto error;

   /* Cache entry path */
   if (entry->path && *entry->path)
   {
      strlcpy(content_path, entry->path, sizeof(content_path));
      playlist_resolve_path(PLAYLIST_LOAD, false, content_path, sizeof(content_path));
   }

   /* Cache entry label */
   if (entry->label && *entry->label)
      strlcpy(content_label, entry->label, sizeof(content_label));

   /* Get core path */
   if (!playlist_entry_has_core(entry))
   {
      struct playlist_entry update_entry = {0};

      /* Entry core is not set - attempt to use
       * playlist default */
      core_info = playlist_get_default_core_info(playlist);

      /* If default core is not set, prompt user
       * to select one */
      if (!core_info)
      {
         /* TODO: figure out if this should refer to the inner or outer content_path */
         int ret = action_ok_file_load_with_detect_core_collection(content_path,
               label, type, selection_ptr, entry_idx);

         if (playlist_initialized && tmp_playlist)
         {
            playlist_free(tmp_playlist);
            tmp_playlist = NULL;
            playlist     = NULL;
         }

         return ret;
      }

      /* Update playlist entry */
      strlcpy(core_path, core_info->path, sizeof(core_path));
      playlist_resolve_path(PLAYLIST_SAVE, true, core_path, sizeof(core_path));
      update_entry.core_path = core_path;
      update_entry.core_name = core_info->display_name;

      command_playlist_update_write(
            playlist,
            selection_ptr,
            &update_entry);

      /* Cache core path */
      strlcpy(core_path, core_info->path, sizeof(core_path));
   }
   else
   {
      /* Entry does have a core assignment
       * > If core is 'built-in' (imageviewer, etc.),
       *   then copy the path without modification
       * > If this is a standard core, ensure
       *   it has a corresponding core info entry */
      if (string_ends_with_size(entry->core_path, "builtin",
               strlen(entry->core_path),
               STRLEN_CONST("builtin")))
      {
         strlcpy(core_path, entry->core_path, sizeof(core_path));
         core_is_builtin = true;
      }
      else
      {
         core_info = playlist_entry_get_core_info(entry);

         if (core_info && core_info->path && *core_info->path)
            strlcpy(core_path, core_info->path, sizeof(core_path));
         else
            /* Core path is invalid - just copy what we have
             * and hope for the best... */
         {
            strlcpy(core_path, entry->core_path, sizeof(core_path));
            playlist_resolve_path(PLAYLIST_LOAD, true, core_path, sizeof(core_path));
         }

         /* The entry names a core that is no longer installed, so
          * the association it carries cannot load anything. The
          * playlist's own default core takes over where one is set
          * and present, and the entry is rebound to it the same way
          * an entry that never had a core is - otherwise the whole
          * playlist stays unloadable behind an association pointing
          * at a core the user has removed. */
         if (!path_is_valid(core_path))
         {
            core_info_t *default_core_info =
               playlist_get_default_core_info(playlist);

            if (     default_core_info
                  && default_core_info->path
                  && *default_core_info->path
                  && path_is_valid(default_core_info->path))
            {
               size_t _len;
               struct playlist_entry update_entry = {0};
               char msg[NAME_MAX_LENGTH];

               strlcpy(core_path, default_core_info->path, sizeof(core_path));
               playlist_resolve_path(PLAYLIST_SAVE, true,
                     core_path, sizeof(core_path));
               update_entry.core_path = core_path;
               update_entry.core_name = default_core_info->display_name;

               command_playlist_update_write(
                     playlist, selection_ptr, &update_entry);

               /* Cache core path */
               strlcpy(core_path, default_core_info->path, sizeof(core_path));

               /* The core actually used differs from the one the
                * entry asked for, and which core ran the content
                * decides which save data and options it sees, so
                * say so rather than switching silently. */
               _len  = strlcpy(msg,
                     msg_hash_to_str(MSG_SET_CORE_ASSOCIATION), sizeof(msg));
               _len += strlcpy(msg + _len,
                     default_core_info->display_name, sizeof(msg) - _len);
               runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            }
         }
      }
   }

   /* Ensure core path is valid */
   if (   !*core_path
       || (!core_is_builtin && !path_is_valid(core_path)))
      goto error;

   /* Subsystem codepath */
   if (entry->subsystem_ident && *entry->subsystem_ident)
   {
      size_t i;
      content_ctx_info_t content_info = {0};
      task_push_load_new_core(core_path, NULL,
            &content_info, CORE_TYPE_PLAIN, NULL, NULL);
      content_clear_subsystem();

      if (!content_set_subsystem_by_name(entry->subsystem_ident))
      {
#ifdef HAVE_CORE_LOAD_CHECK
         if (task_content_core_refused_notify(core_path))
            goto refused;
#endif
         RARCH_LOG("[Playlist] Subsystem not found in implementation.\n");
         goto error;
      }

      for (i = 0; i < entry->subsystem_roms->size; i++)
         content_add_subsystem(subsystem_path_at(entry->subsystem_roms, i));

      task_push_load_subsystem_with_core(
            NULL, content_label, &content_info,
            CORE_TYPE_PLAIN, NULL, NULL);

      /* TODO: update playlist entry? move to first position I guess? */
      if (playlist_initialized && tmp_playlist)
      {
         playlist_free(tmp_playlist);
         tmp_playlist = NULL;
         playlist     = NULL;
      }
      return 1;
   }

   /* Ensure entry path is valid */
   if (!playlist_entry_path_is_valid(content_path))
      goto error;

   /* Free temporary playlist, if required */
   if (playlist_initialized && tmp_playlist)
   {
      playlist_free(tmp_playlist);
      tmp_playlist = NULL;
      playlist     = NULL;
   }

   /* Note: Have to use cached entry label, since entry
    * may be free()'d by above playlist_free() - but need
    * to pass NULL explicitly if label is empty */
   return default_action_ok_load_content_from_playlist_from_menu(
         core_path, content_path, *content_label ? content_label : NULL);

error:
   {
      const char *_msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_FROM_PLAYLIST);
      RARCH_ERR("[Content] %s\n", _msg);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
#ifdef HAVE_CORE_LOAD_CHECK
refused:
#endif

   /* Single-click playlist return */
   if (menu_playlist_direct_launch(settings))
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;

   if (playlist_initialized && tmp_playlist)
   {
      playlist_free(tmp_playlist);
      tmp_playlist = NULL;
      playlist     = NULL;
   }

   return -1;
}

#ifdef HAVE_AUDIOMIXER
static int action_ok_mixer_stream_action_play(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned stream_id           = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_BEGIN;
   enum audio_mixer_state state = audio_driver_mixer_get_stream_state(stream_id);
   if (state == AUDIO_STREAM_STATE_STOPPED)
      audio_driver_mixer_play_stream(stream_id);
   return 0;
}

static int action_ok_mixer_stream_action_play_looped(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned stream_id           = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_BEGIN;
   enum audio_mixer_state state = audio_driver_mixer_get_stream_state(stream_id);
   if (state == AUDIO_STREAM_STATE_STOPPED)
      audio_driver_mixer_play_stream_looped(stream_id);
   return 0;
}

static int action_ok_mixer_stream_action_play_sequential(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned stream_id = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_BEGIN;
   enum audio_mixer_state state = audio_driver_mixer_get_stream_state(stream_id);
   if (state == AUDIO_STREAM_STATE_STOPPED)
      audio_driver_mixer_play_stream_sequential(stream_id);
   return 0;
}

static int action_ok_mixer_stream_action_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned stream_id = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_BEGIN;
   enum audio_mixer_state state = audio_driver_mixer_get_stream_state(stream_id);
   switch (state)
   {
      case AUDIO_STREAM_STATE_PLAYING:
      case AUDIO_STREAM_STATE_PLAYING_LOOPED:
      case AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL:
      case AUDIO_STREAM_STATE_STOPPED:
         audio_driver_mixer_remove_stream(stream_id);
         break;
      case AUDIO_STREAM_STATE_NONE:
         break;
   }
   return 0;
}

static int action_ok_mixer_stream_action_stop(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned stream_id           = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_BEGIN;
   enum audio_mixer_state state = audio_driver_mixer_get_stream_state(stream_id);

   switch (state)
   {
      case AUDIO_STREAM_STATE_PLAYING:
      case AUDIO_STREAM_STATE_PLAYING_LOOPED:
      case AUDIO_STREAM_STATE_PLAYING_SEQUENTIAL:
         audio_driver_mixer_stop_stream(stream_id);
         break;
      case AUDIO_STREAM_STATE_STOPPED:
      case AUDIO_STREAM_STATE_NONE:
         break;
   }
   return 0;
}
#endif

static int action_ok_load_cdrom(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#ifdef HAVE_CDROM
   struct retro_system_info *sysinfo;
   char cdrom_path[64];
   enum rarch_core_type disc_core = CORE_TYPE_PLAIN;

   if (!cdrom_drive_has_media(label[0]))
   {
      const char *_msg = msg_hash_to_str(MSG_NO_DISC_INSERTED);
      RARCH_LOG("[CDROM] %s\n", _msg);

      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      return -1;
   }

   sysinfo = &runloop_state_get_ptr()->system.info;
   if (!cdrom_device_fillcontentpath(cdrom_path, sizeof(cdrom_path), label[0]))
      return -1;
#ifdef HAVE_MENU_DVD
   if (string_is_equal_noncase(path_get_extension(cdrom_path), "iso")
         && (!sysinfo || !sysinfo->library_name || !*sysinfo->library_name))
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      if (menu_st->driver_ctx && menu_st->driver_ctx->environ_cb
            && menu_st->driver_ctx->environ_cb(MENU_ENVIRON_OPEN_DVD,
               cdrom_path, menu_st->userdata) == 0)
         return 0;
   }
#endif
#if defined(HAVE_RDVDPLAYER) && defined(HAVE_WEBMPLAYER)
   if (string_is_equal_noncase(path_get_extension(cdrom_path), "iso")
         && (!sysinfo || !sysinfo->library_name || !*sysinfo->library_name
            || string_is_equal(sysinfo->library_name, "media")))
      disc_core = CORE_TYPE_WEBM;
#endif

   if (disc_core != CORE_TYPE_PLAIN || (sysinfo && (sysinfo->library_name && *sysinfo->library_name)))
   {

      RARCH_LOG("[CDROM] Loading disc from path: \"%s\".\n", cdrom_path);

      path_clear(RARCH_PATH_CONTENT);
      if (*cdrom_path)
         path_set(RARCH_PATH_CONTENT, cdrom_path);

#if defined(HAVE_DYNAMIC)
      {
         content_ctx_info_t content_info;

         content_info.argc        = 0;
         content_info.argv        = NULL;
         content_info.args        = NULL;
         content_info.environ_get = NULL;

         task_push_load_content_with_core(cdrom_path, &content_info, disc_core, NULL, NULL);
      }
#else
      frontend_driver_set_fork(FRONTEND_FORK_CORE_WITH_ARGS);
#endif
   }
   else
   {
      const char *_msg = msg_hash_to_str(MSG_LOAD_CORE_FIRST);
      RARCH_LOG("[CDROM] Cannot load disc without a core.\n");

      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      return -1;
   }
#endif
   return 0;
}

static int action_ok_dump_cdrom(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (!label || !*label)
      return -1;
#ifdef HAVE_CDROM
   if (!cdrom_drive_has_media(label[0]))
   {
      const char *_msg = msg_hash_to_str(MSG_NO_DISC_INSERTED);
      RARCH_LOG("[CDROM] No media is inserted or drive is not ready.\n");

      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true,
            NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      return -1;
   }

   task_push_cdrom_dump(label);
#endif
   return 0;
}

#ifdef HAVE_LAKKA
static int action_ok_eject_disc(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#ifdef HAVE_CDROM
   system("nohup eject 2>&1 >/dev/null & exit");
#endif /* HAVE_CDROM */
   return 0;
}
#endif /* HAVE_LAKKA */

static int action_ok_lookup_setting(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return menu_setting_set(type, MENU_ACTION_OK, false);
}

#ifdef HAVE_AUDIOMIXER
static int action_ok_audio_add_to_mixer(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *tmp_playlist            = playlist_get_cached();
   const struct playlist_entry *entry  = NULL;

   if (!tmp_playlist)
      return -1;

   playlist_get_index(tmp_playlist, entry_idx, &entry);

   if (filestream_exists(entry->path))
      task_push_audio_mixer_load(entry->path,
            NULL, NULL, false,
            AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC,
            0
            );

   return 0;
}

static int action_ok_audio_add_to_mixer_and_play(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *tmp_playlist            = playlist_get_cached();
   const struct playlist_entry *entry  = NULL;

   if (!tmp_playlist)
      return -1;

   playlist_get_index(tmp_playlist, entry_idx, &entry);

   if (filestream_exists(entry->path))
      task_push_audio_mixer_load_and_play(entry->path,
            NULL, NULL, false,
            AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC,
            0);

   return 0;
}

static int action_ok_audio_add_to_mixer_and_collection(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char combined_path[PATH_MAX_LENGTH];
   struct playlist_entry entry = {0};
   menu_handle_t *menu         = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   fill_pathname_join_special(combined_path, menu->scratch2_buf,
         menu->scratch_buf, sizeof(combined_path));

   /* The push function reads our entry as const,
      so these casts are safe */
   entry.path      = combined_path;
   entry.core_path = (char*)"builtin";
   entry.core_name = (char*)"musicplayer";

   command_playlist_push_write(g_defaults.music_history, &entry);

   if (filestream_exists(combined_path))
      task_push_audio_mixer_load(combined_path,
            NULL, NULL, false,
            AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC,
            0);

   return 0;
}

static int action_ok_audio_add_to_mixer_and_collection_and_play(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char combined_path[PATH_MAX_LENGTH];
   struct playlist_entry entry = {0};
   menu_handle_t *menu         = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   fill_pathname_join_special(combined_path, menu->scratch2_buf,
         menu->scratch_buf, sizeof(combined_path));

   /* the push function reads our entry as const, so these casts are safe */
   entry.path      = combined_path;
   entry.core_path = (char*)"builtin";
   entry.core_name = (char*)"musicplayer";

   command_playlist_push_write(g_defaults.music_history, &entry);

   if (filestream_exists(combined_path))
      task_push_audio_mixer_load_and_play(combined_path,
            NULL, NULL, false,
            AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC,
            0);

   return 0;
}
#endif

static int action_ok_menu_wallpaper(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   filebrowser_set_type(FILEBROWSER_SELECT_IMAGE);
   return action_ok_lookup_setting(path, label, type, idx, entry_idx);
}

static int action_ok_menu_wallpaper_load(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   filebrowser_clear_type();
   return generic_action_ok(path, label, type, idx, entry_idx,
         ACTION_OK_LOAD_WALLPAPER, MSG_UNKNOWN);
}

int  generic_action_ok_help(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      enum msg_hash_enums id, enum menu_dialog_type id2)
{
   const char               *lbl  = msg_hash_to_str(id);

   return generic_action_ok_displaylist_push(
         path, NULL,
         lbl, id2,
         idx, entry_idx,
         ACTION_OK_DL_HELP);
}

#ifdef HAVE_BLUETOOTH
static int action_ok_bluetooth(const char *path, const char *label,
         unsigned type, size_t idx, size_t entry_idx)
{
   driver_bluetooth_connect_device((unsigned)idx);

   return 0;
}

static int action_ok_bluetooth_scan(const char *path, const char *label,
         unsigned type, size_t idx, size_t entry_idx)
{
   menu_displaylist_bluetooth_scan();
   return 0;
}
#endif

#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
static void menu_input_wifi_cb(void *userdata, const char *passphrase)
{
   struct menu_state *menu_st   = menu_state_get_ptr();
   unsigned idx                 = menu_st->input_dialog_kb_idx;
   wifi_network_scan_t *scan    = driver_wifi_get_ssids();

   if (scan && idx < scan->count && passphrase)
   {
      wifi_network_info_t *netinfo = &scan->net_list[idx];
      /* Need to fill in the passphrase that we got from the user! */
      strlcpy(netinfo->passphrase, passphrase, sizeof(netinfo->passphrase));
      task_push_wifi_connect(NULL, netinfo);
   }

   menu_input_dialog_end();
}

static int action_ok_wifi(const char *path, const char *label_setting,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   wifi_network_scan_t* scan = driver_wifi_get_ssids();
   if (!scan || idx >= scan->count)
      return -1;

   /* No need to ask for a password, should be stored */
   if (scan->net_list[idx].saved_password)
      task_push_wifi_connect(NULL, &scan->net_list[idx]);
   else
   {
      /* Show password input dialog */
      line.label         = "Passphrase";
      line.label_setting = label_setting;
      line.type          = type;
      line.idx           = (unsigned)idx;
      line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_PASSWORD;
      line.cb            = menu_input_wifi_cb;
      if (!menu_input_dialog_start(&line))
         return -1;
   }

   return 0;
}
#endif
#endif

static void menu_input_st_string_cb_rename_entry(void *userdata,
      const char *str)
{
   if (str && *str)
   {
      const char        *label    = menu_input_dialog_get_buffer();

      if (label && *label)
      {
         struct playlist_entry entry  = {0};
         struct menu_state *menu_st   = menu_state_get_ptr();
         unsigned idx                 = menu_st->input_dialog_kb_idx;

         /* the update function reads our entry as const,
          * so these casts are safe */
         entry.label                  = (char*)label;
         command_playlist_update_write(NULL, idx, &entry);

         menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                         |  MENU_ST_FLAG_PREVENT_POPULATE;
      }
   }

   menu_input_dialog_end();
}

static void menu_input_st_string_cb_disable_kiosk_mode(void *userdata,
      const char *str)
{
   if (str && *str)
   {
      const char *label    = menu_input_dialog_get_buffer();
      settings_t *settings = config_get_ptr();
      const char *password = settings->paths.kiosk_mode_password;

      if (string_is_equal(label, password))
      {
         const char *_msg = msg_hash_to_str(MSG_INPUT_KIOSK_MODE_PASSWORD_OK);

         settings->bools.kiosk_mode_enable = false;

         /* Refresh menu tabs list and current page */
         {
            struct menu_state *menu_st  = menu_state_get_ptr();
            menu_st->selection_ptr      = 0;
            menu_st->flags             |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;

            if (menu_st->driver_ctx->environ_cb)
               menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
                     NULL, menu_st->userdata);
         }

         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_INPUT_KIOSK_MODE_PASSWORD_NOK);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
   }

   menu_input_dialog_end();
}

static void menu_input_st_string_cb_enable_settings(void *userdata,
      const char *str)
{
   if (str && *str)
   {
      const char *label    = menu_input_dialog_get_buffer();
      settings_t *settings = config_get_ptr();
      const char *password = settings->paths.menu_content_show_settings_password;

      if (string_is_equal(label, password))
      {
         const char *_msg = msg_hash_to_str(MSG_INPUT_ENABLE_SETTINGS_PASSWORD_OK);

         settings->bools.menu_content_show_settings = true;

         /* Refresh menu tabs list and current page */
         {
            struct menu_state *menu_st  = menu_state_get_ptr();
            menu_st->selection_ptr      = 0;
            menu_st->flags             |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;

            if (menu_st->driver_ctx->environ_cb)
               menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
                     NULL, menu_st->userdata);
         }

         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_INPUT_ENABLE_SETTINGS_PASSWORD_NOK);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
   }

   menu_input_dialog_end();
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static int action_ok_shader_pass(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu       = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   menu->scratchpad.unsigned_var = type - MENU_SETTINGS_SHADER_PASS_0;
   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_SHADER_PASS);
}

static void menu_input_st_string_cb_save_preset(void *userdata,
      const char *str)
{
   if (str && *str)
   {
      rarch_setting_t *setting     = NULL;
      const char *label            = input_driver_text_entry_label();

      if (label && *label)
         setting = menu_setting_find(label);

      if (label && *label && !setting)
         menu_shader_preset_save_as(str);
      else
      {
         const char *_msg = msg_hash_to_str(MSG_ERROR_SAVING_SHADER_PRESET);
         if (setting)
         {
            if (setting->value.target.string)
               strlcpy(setting->value.target.string, str, setting->size);
            if (setting->actions->change)
               setting->actions->change(setting);
            menu_setting_generic(setting, 0, false);
         }
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
   }

   menu_input_dialog_end();
}

DEFAULT_ACTION_DIALOG_START(action_ok_shader_preset_save_as,
   msg_hash_to_str(MSG_INPUT_PRESET_FILENAME),
   (unsigned)idx,
   menu_input_st_string_cb_save_preset)

enum
{
   ACTION_OK_SHADER_PRESET_SAVE_CURRENT = 0,
   ACTION_OK_SHADER_PRESET_SAVE_GLOBAL,
   ACTION_OK_SHADER_PRESET_SAVE_CORE,
   ACTION_OK_SHADER_PRESET_SAVE_PARENT,
   ACTION_OK_SHADER_PRESET_SAVE_GAME
};

enum
{
   ACTION_OK_SHADER_PRESET_REMOVE_GLOBAL = 0,
   ACTION_OK_SHADER_PRESET_REMOVE_CORE,
   ACTION_OK_SHADER_PRESET_REMOVE_PARENT,
   ACTION_OK_SHADER_PRESET_REMOVE_GAME
};

static int generic_action_ok_shader_preset_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned action_type)
{
   enum auto_shader_type preset_type;
   settings_t         *settings = config_get_ptr();
   const char *dir_video_shader = settings->paths.directory_video_shader;
   const char *dir_menu_config  = settings->paths.directory_menu_config;

   switch (action_type)
   {
      case ACTION_OK_SHADER_PRESET_REMOVE_GLOBAL:
         preset_type = SHADER_PRESET_GLOBAL;
         break;
      case ACTION_OK_SHADER_PRESET_REMOVE_CORE:
         preset_type = SHADER_PRESET_CORE;
         break;
      case ACTION_OK_SHADER_PRESET_REMOVE_PARENT:
         preset_type = SHADER_PRESET_PARENT;
         break;
      case ACTION_OK_SHADER_PRESET_REMOVE_GAME:
         preset_type = SHADER_PRESET_GAME;
         break;
      default:
         return 0;
   }

   if (menu_shader_manager_remove_auto_preset(preset_type,
         dir_video_shader, dir_menu_config))
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      const char *_msg = msg_hash_to_str(MSG_SHADER_PRESET_REMOVED_SUCCESSFULLY);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
      menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
   else
   {
      const char *_msg = msg_hash_to_str(MSG_ERROR_REMOVING_SHADER_PRESET);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   return 0;
}

static int generic_action_ok_shader_preset_save(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned action_type)
{
   enum auto_shader_type preset_type;
   settings_t      *settings     = config_get_ptr();
   const char *dir_video_shader  = settings->paths.directory_video_shader;
   const char *dir_menu_config   = settings->paths.directory_menu_config;

   switch (action_type)
   {
      case ACTION_OK_SHADER_PRESET_SAVE_CURRENT:
         preset_type = SHADER_PRESET_CURRENT;
         break;
      case ACTION_OK_SHADER_PRESET_SAVE_GLOBAL:
         preset_type = SHADER_PRESET_GLOBAL;
         break;
      case ACTION_OK_SHADER_PRESET_SAVE_CORE:
         preset_type = SHADER_PRESET_CORE;
         break;
      case ACTION_OK_SHADER_PRESET_SAVE_PARENT:
         preset_type = SHADER_PRESET_PARENT;
         break;
      case ACTION_OK_SHADER_PRESET_SAVE_GAME:
         preset_type = SHADER_PRESET_GAME;
         break;
      default:
         return 0;
   }

   /* Save Auto Preset and have it immediately reapply the preset
    * TODO: This seems necessary so that the loaded shader gains a link to the file saved
    * But this is slow and seems like a redundant way to do this
    * It seems like it would be better to just set the path and shader_preset_loaded
    * on the current shader */
   if (menu_shader_manager_save_auto_preset(menu_shader_get(), preset_type,
            dir_video_shader, dir_menu_config,
            true))
   {
      const char *_msg = msg_hash_to_str(MSG_SHADER_PRESET_SAVED_SUCCESSFULLY);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
   }
   else
   {
      const char *_msg = msg_hash_to_str(MSG_ERROR_SAVING_SHADER_PRESET);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   return 0;
}

static int action_ok_shader_preset_save_current(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_save(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_SAVE_CURRENT);
}

static int action_ok_shader_preset_save_global(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_save(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_SAVE_GLOBAL);
}

static int action_ok_shader_preset_save_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_save(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_SAVE_CORE);
}

static int action_ok_shader_preset_save_parent(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_save(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_SAVE_PARENT);
}

static int action_ok_shader_preset_save_game(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_save(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_SAVE_GAME);
}

static int action_ok_shader_preset_remove_global(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_remove(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_REMOVE_GLOBAL);
}

static int action_ok_shader_preset_remove_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_remove(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_REMOVE_CORE);
}

static int action_ok_shader_preset_remove_parent(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_remove(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_REMOVE_PARENT);
}

static int action_ok_shader_preset_remove_game(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_shader_preset_remove(path, label, type,
         idx, entry_idx, ACTION_OK_SHADER_PRESET_REMOVE_GAME);
}
#endif

static int action_ok_video_filter_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#ifdef HAVE_VIDEO_FILTER
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   if (!settings)
      return -1;
   if (*settings->paths.path_softfilter_plugin)
   {
      /* Unload video filter; the driver gets the core's frames */
      settings->paths.path_softfilter_plugin[0] = '\0';
      video_driver_filter_free();
      video_driver_filter_apply();
      /* Refresh menu */
      menu_st->flags         |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                             |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif
   return 0;
}

static int action_ok_audio_dsp_plugin_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   if (!settings)
      return -1;
   if (*settings->paths.path_audio_dsp_plugin)
   {
      /* Unload DSP plugin filter */
      settings->paths.path_audio_dsp_plugin[0] = '\0';
      command_event(CMD_EVENT_DSP_FILTER_INIT, NULL);

      /* Refresh menu */
      menu_st->flags         |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                             |  MENU_ST_FLAG_PREVENT_POPULATE;
   }

   return 0;
}

#ifdef HAVE_CHEATS
static void menu_input_st_string_cb_cheat_file_save_as(
      void *userdata, const char *str)
{
   if (str && *str)
   {
      rarch_setting_t *setting        = NULL;
      const char *label               = input_driver_text_entry_label();
      settings_t *settings            = config_get_ptr();
      const char *path_cheat_database = settings->paths.path_cheat_database;
      const char *path_cheat_user     = settings->paths.path_cheat_user;
      if (label && *label)
         setting = menu_setting_find(label);
      if (setting)
      {
         if (setting->value.target.string)
            strlcpy(setting->value.target.string, str, setting->size);
         if (setting->actions->change)
            setting->actions->change(setting);
         menu_setting_generic(setting, 0, false);
      }
      else if (label && *label)
         cheat_manager_save_as(str, path_cheat_database,
               path_cheat_user);
   }

   menu_input_dialog_end();
}
#endif

DEFAULT_ACTION_DIALOG_START_TYPE(action_ok_enable_settings,
   msg_hash_to_str(MSG_INPUT_ENABLE_SETTINGS_PASSWORD),
   (unsigned)entry_idx,
   menu_input_st_string_cb_enable_settings,
   MENU_INPUT_DIALOG_KB_TYPE_PASSWORD)
#ifdef HAVE_CHEATS
DEFAULT_ACTION_DIALOG_START(action_ok_cheat_file_save_as,
   msg_hash_to_str(MSG_INPUT_CHEAT_FILENAME),
   (unsigned)idx,
   menu_input_st_string_cb_cheat_file_save_as)
#endif
DEFAULT_ACTION_DIALOG_START_TYPE(action_ok_disable_kiosk_mode,
   msg_hash_to_str(MSG_INPUT_KIOSK_MODE_PASSWORD),
   (unsigned)entry_idx,
   menu_input_st_string_cb_disable_kiosk_mode,
   MENU_INPUT_DIALOG_KB_TYPE_PASSWORD)
static int action_ok_rename_entry(const char *path,
      const char *label_setting, unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   playlist_t *playlist;
   const struct playlist_entry *entry = NULL;

   line.label                         = msg_hash_to_str(MSG_INPUT_RENAME_ENTRY);
   line.label_setting                 = label_setting;
   line.type                          = type;
   line.idx                           = (unsigned)entry_idx;
   line.text_type                     = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb                            = menu_input_st_string_cb_rename_entry;
   line.dialog_type                   = MENU_INPUT_DIALOG_TYPE_EDIT;

   if ((playlist = playlist_get_cached()))
      playlist_get_index(playlist, entry_idx, &entry);
   if (entry)
      line.initial_text = entry->label;

   if (!menu_input_dialog_start(&line))
      return -1;

   return 0;
}


bool menu_remap_file_load(const char *path)
{
   bool ret = false;
#ifdef HAVE_CONFIGFILE
   config_file_t *conf = config_file_new_from_path_to_string(path);

   if (!conf)
      return false;
   if ((ret = input_remapping_load_file(conf, path)))
   {
      char conf_key[64];
      unsigned port;
      size_t _len = strlcpy_lit(conf_key, "input_libretro_device_p",
            sizeof(conf_key));
      /* the device types the file sets are handed to the core */
      for (port = 0; port < MAX_USERS; port++)
      {
         retro_ctx_controller_info_t pad;
         int conf_val = 0;
         snprintf(conf_key + _len, sizeof(conf_key) - _len, "%u", port + 1);
         if (!config_get_int(conf, conf_key, &conf_val))
            continue;
         pad.port   = port;
         pad.device = input_config_get_device(port);
         input_config_set_device(port, pad.device);
         core_set_controller_port_device(&pad);
      }
   }
   config_file_free(conf);
#endif
   return ret;
}

static int generic_action_ok_remap_file_operation(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned action_type)
{
#ifdef HAVE_CONFIGFILE
   char remap_file_path[PATH_MAX_LENGTH];
   char remap_path[PATH_MAX_LENGTH];
   struct menu_state *menu_st             = menu_state_get_ptr();
   rarch_system_info_t *sys_info          = &runloop_state_get_ptr()->system;
   const char *core_name                  = sys_info ? sys_info->info.library_name : NULL;
   const char *rarch_path_basename        = path_get(RARCH_PATH_BASENAME);
   bool has_content                       = (rarch_path_basename && *rarch_path_basename);
   settings_t *settings                   = config_get_ptr();
   unsigned joypad_port                   = settings->uints.input_joypad_index[0];
   bool sort_remaps_by_controller         = settings->bools.input_remap_sort_by_controller_enable;
   const char *directory_input_remapping  = settings->paths.directory_input_remapping;

   remap_file_path[0] = '\0';

   /* Cannot perform remap file operation if we
    * have no core */
   if (!core_name || !*core_name)
      return -1;

   fill_pathname_join_sanitized(remap_path, core_name,
         sort_remaps_by_controller
            ? input_config_get_device_display_name(joypad_port) : NULL,
         sizeof(remap_path));

   switch (action_type)
   {
      case ACTION_OK_REMAP_FILE_SAVE_AS:
         fill_pathname_join_special_ext(remap_file_path,
               directory_input_remapping, remap_path,
               path,
               FILE_PATH_REMAP_EXTENSION,
               sizeof(remap_file_path));
         break;
      case ACTION_OK_REMAP_FILE_SAVE_CORE:
      case ACTION_OK_REMAP_FILE_REMOVE_CORE:
         fill_pathname_join_special_ext(remap_file_path,
               directory_input_remapping, remap_path,
               core_name,
               FILE_PATH_REMAP_EXTENSION,
               sizeof(remap_file_path));
         break;
      case ACTION_OK_REMAP_FILE_SAVE_GAME:
      case ACTION_OK_REMAP_FILE_REMOVE_GAME:
         if (has_content)
            fill_pathname_join_special_ext(remap_file_path,
                  directory_input_remapping, remap_path,
                  path_basename(rarch_path_basename),
                  FILE_PATH_REMAP_EXTENSION,
                  sizeof(remap_file_path));
         break;
      case ACTION_OK_REMAP_FILE_SAVE_CONTENT_DIR:
      case ACTION_OK_REMAP_FILE_REMOVE_CONTENT_DIR:
         if (has_content)
         {
            char content_dir_name[DIR_MAX_LENGTH];
            fill_pathname_parent_dir_name(content_dir_name,
                  rarch_path_basename, sizeof(content_dir_name));
            fill_pathname_join_special_ext(remap_file_path,
                  directory_input_remapping, remap_path,
                  content_dir_name,
                  FILE_PATH_REMAP_EXTENSION,
                  sizeof(remap_file_path));
         }
         break;
   }

   if (action_type < ACTION_OK_REMAP_FILE_REMOVE_CORE)
   {
      const char *_msg;
      bool missed = config_file_is_missed(remap_file_path);
      if (  *remap_file_path && !missed
          && input_remapping_save_file(remap_file_path))
      {
         switch (action_type)
         {
            case ACTION_OK_REMAP_FILE_SAVE_CORE:
               retroarch_ctl(RARCH_CTL_SET_REMAPS_CORE_ACTIVE, NULL);
               break;
            case ACTION_OK_REMAP_FILE_SAVE_GAME:
               retroarch_ctl(RARCH_CTL_SET_REMAPS_GAME_ACTIVE, NULL);
               break;
            case ACTION_OK_REMAP_FILE_SAVE_CONTENT_DIR:
               retroarch_ctl(RARCH_CTL_SET_REMAPS_CONTENT_DIR_ACTIVE, NULL);
               break;
         }

         _msg = msg_hash_to_str(MSG_REMAP_FILE_SAVED_SUCCESSFULLY);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
         RARCH_LOG("[Remap] %s: \"%s\".\n", _msg, remap_file_path);
      }
      else
      {
         _msg = msg_hash_to_str(missed
               ? MSG_FILE_UNREAD_NOT_SAVED : MSG_ERROR_SAVING_REMAP_FILE);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         RARCH_ERR("[Remap] %s: \"%s\".\n", _msg, remap_file_path);
      }
   }
   else
   {
      if (   *remap_file_path
          && (filestream_delete(remap_file_path) == 0))
      {
         const char *_msg;
         uint32_t flags = runloop_get_flags();
         switch (action_type)
         {
            case ACTION_OK_REMAP_FILE_REMOVE_CORE:
               if (flags & RUNLOOP_FLAG_REMAPS_CORE_ACTIVE)
                  input_remapping_deinit(false);
               break;
            case ACTION_OK_REMAP_FILE_REMOVE_GAME:
               if (flags & RUNLOOP_FLAG_REMAPS_GAME_ACTIVE)
                  input_remapping_deinit(false);
               break;
            case ACTION_OK_REMAP_FILE_REMOVE_CONTENT_DIR:
               if (flags & RUNLOOP_FLAG_REMAPS_CONTENT_DIR_ACTIVE)
                  input_remapping_deinit(false);
               break;
         }

         _msg = msg_hash_to_str(MSG_REMAP_FILE_REMOVED_SUCCESSFULLY);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

         /* After removing a remap file, attempt to
          * load any remaining remap file with the
          * next highest priority */
         config_load_remap(directory_input_remapping, sys_info);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_ERROR_REMOVING_REMAP_FILE);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
   }

   /* Refresh menu */
   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;
#endif
   return 0;
}

int menu_remap_file_save_as(const char *name)
{
   return generic_action_ok_remap_file_operation(name, NULL, 0, 0, 0,
         ACTION_OK_REMAP_FILE_SAVE_AS);
}

static void menu_input_st_string_cb_remap_file_save_as(
      void *userdata, const char *str)
{
#ifdef HAVE_CONFIGFILE
   if (str && *str)
   {
      rarch_setting_t *setting        = NULL;
      const char *label               = input_driver_text_entry_label();
      if (label && *label)
         setting = menu_setting_find(label);
      if (setting)
      {
         if (setting->value.target.string)
            strlcpy(setting->value.target.string, str, setting->size);
         if (setting->actions->change)
            setting->actions->change(setting);
         menu_setting_generic(setting, 0, false);
      }
      else if (label && *label)
         generic_action_ok_remap_file_operation(str, label, 0,
               0, 0, ACTION_OK_REMAP_FILE_SAVE_AS);
   }

   menu_input_dialog_end();
#endif
}

DEFAULT_ACTION_DIALOG_START(action_ok_remap_file_save_as,
   msg_hash_to_str(MSG_INPUT_REMAP_FILENAME),
   (unsigned)idx,
   menu_input_st_string_cb_remap_file_save_as)

static int action_ok_remap_file_save_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_SAVE_CORE);
}

static int action_ok_remap_file_save_content_dir(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_SAVE_CONTENT_DIR);
}

static int action_ok_remap_file_save_game(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_SAVE_GAME);
}

static int action_ok_remap_file_remove_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_REMOVE_CORE);
}

static int action_ok_remap_file_remove_content_dir(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_REMOVE_CONTENT_DIR);
}

static int action_ok_remap_file_remove_game(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_remap_file_operation(path, label, type,
         idx, entry_idx, ACTION_OK_REMAP_FILE_REMOVE_GAME);
}

static int action_ok_video_game_layouts_save(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_setting_video_game_layouts(true);
   return 0;
}

static int action_ok_video_game_layouts_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_setting_video_game_layouts(false);
   return 0;
}

static int action_ok_remap_file_reset(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *_msg = msg_hash_to_str(MSG_REMAP_FILE_RESET);
   input_remapping_set_defaults(false);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   return 0;
}

static int action_ok_input_remap_find(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   /* the entry carries its port */
   menu_input_remap_find_begin((unsigned)entry_idx);
   return 0;
}

static int action_ok_remap_file_flush(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *path_remapfile  = runloop_st->name.remapfile;
   const char *remapfile       = NULL;
   bool ret                    = false;

   msg[0] = '\0';

   /* Check if a remap file is active */
   if (path_remapfile && *path_remapfile)
   {
      /* Update existing remap file */
      ret = input_remapping_save_file(path_remapfile);
      /* Get remap file name for display purposes */
      remapfile = path_basename_nocompression(path_remapfile);
   }

   if (!remapfile || !*remapfile)
      remapfile = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN);

   /* Log result */
   if (ret)
   {
      RARCH_LOG(
            "[Remap] Saved input remapping options to \"%s\".\n",
            path_remapfile ? path_remapfile : "UNKNOWN");
      _len = snprintf(msg, sizeof(msg), "%s \"%s\"",
            msg_hash_to_str(MSG_REMAP_FILE_FLUSHED),
            remapfile);
   }
   else
   {
      RARCH_LOG(
            "[Remap] Failed to save input remapping options to \"%s\".\n",
            path_remapfile ? path_remapfile : "UNKNOWN");
      _len = snprintf(msg, sizeof(msg), "%s \"%s\"",
            msg_hash_to_str(MSG_REMAP_FILE_FLUSH_FAILED),
            remapfile);
   }

   runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT,
         ret ? MESSAGE_QUEUE_CATEGORY_SUCCESS : MESSAGE_QUEUE_CATEGORY_ERROR);

   return 0;
}

static void menu_input_st_string_cb_config_file_save_as(
      void *userdata, const char *str)
{
#ifdef HAVE_CONFIGFILE
   if (str && *str)
   {
      rarch_setting_t *setting        = NULL;
      const char *label               = input_driver_text_entry_label();
      if (label && *label)
         setting = menu_setting_find(label);
      if (setting)
      {
         if (setting->value.target.string)
            strlcpy(setting->value.target.string, str, setting->size);
         if (setting->actions->change)
            setting->actions->change(setting);
         menu_setting_generic(setting, 0, false);
      }
      else if (label && *label)
         command_event(CMD_EVENT_MENU_SAVE_AS_CONFIG, (void*)str);
   }

   menu_input_dialog_end();
#endif
}

DEFAULT_ACTION_DIALOG_START(action_ok_save_as_config,
   msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SAVE_AS_CONFIG),
   (unsigned)idx,
   menu_input_st_string_cb_config_file_save_as)

static void menu_override_file_report(int ret)
{
   const char *msg_str;
   enum message_queue_category msg_cat;
   switch (ret)
   {
      case 1:
         msg_str = msg_hash_to_str(MSG_OVERRIDES_SAVED_SUCCESSFULLY);
         msg_cat = MESSAGE_QUEUE_CATEGORY_SUCCESS;
         break;
      case -1:
         msg_str = msg_hash_to_str(MSG_OVERRIDES_NOT_SAVED);
         msg_cat = MESSAGE_QUEUE_CATEGORY_WARNING;
         break;
      case -2:
         msg_str = msg_hash_to_str(MSG_FILE_UNREAD_NOT_SAVED);
         msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
         break;
      default:
         msg_str = msg_hash_to_str(MSG_OVERRIDES_ERROR_SAVING);
         msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
         break;
   }
   runloop_msg_queue_push(msg_str, strlen(msg_str), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, msg_cat);
}

int menu_override_file_save_as(const char *name)
{
   int ret = 0;
#ifdef HAVE_CONFIGFILE
   ret = config_save_overrides(OVERRIDE_AS,
         &runloop_state_get_ptr()->system, false, name);
   menu_override_file_report(ret);
#endif
   return ret;
}

bool menu_override_file_load(const char *path)
{
   bool ret = false;
#ifdef HAVE_CONFIGFILE
   uint8_t before[MAX_USERS];
   input_config_plays_as_players(before);
   config_unload_override();
   ret = config_load_override_file(path);
   input_autoconfigure_plays_as_reread(before);
#endif
   return ret;
}

bool menu_shader_preset_save_as(const char *name)
{
   bool ret                     = false;
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   settings_t *settings         = config_get_ptr();
   const char *_msg;

   ret  = menu_shader_manager_save_preset(menu_shader_get(), name,
         settings->paths.directory_video_shader,
         settings->paths.directory_menu_config, true);
   _msg = msg_hash_to_str(ret ? MSG_SHADER_PRESET_SAVED_SUCCESSFULLY
         : MSG_ERROR_SAVING_SHADER_PRESET);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, ret ? MESSAGE_QUEUE_CATEGORY_SUCCESS
         : MESSAGE_QUEUE_CATEGORY_ERROR);
#endif
   return ret;
}

static void menu_input_st_string_cb_override_file_save_as(
      void *userdata, const char *str)
{
#ifdef HAVE_CONFIGFILE
   if (str && *str)
   {
      rarch_setting_t *setting        = NULL;
      const char *label               = input_driver_text_entry_label();
      if (label && *label)
         setting = menu_setting_find(label);
      if (label && *label && !setting)
         menu_override_file_save_as(str);
      else
      {
         if (setting)
         {
            if (setting->value.target.string)
               strlcpy(setting->value.target.string, str, setting->size);
            if (setting->actions->change)
               setting->actions->change(setting);
            menu_setting_generic(setting, 0, false);
         }
         menu_override_file_report(0);
      }
   }

   menu_input_dialog_end();
#endif
}

DEFAULT_ACTION_DIALOG_START(action_ok_override_file_save_as,
   msg_hash_to_str(MSG_INPUT_OVERRIDE_FILENAME),
   (unsigned)idx,
   menu_input_st_string_cb_override_file_save_as)

static int action_ok_override_unload(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#ifdef HAVE_CONFIGFILE
   uint8_t before[MAX_USERS];
   input_config_plays_as_players(before);
   if (config_unload_override())
   {
      const char *_msg = msg_hash_to_str(MSG_OVERRIDES_UNLOADED_SUCCESSFULLY);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
   }
   input_autoconfigure_plays_as_reread(before);
#endif
   return 0;
}

int action_ok_path_use_directory(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   filebrowser_clear_type();
   return generic_action_ok(NULL, label, type, idx, entry_idx,
         ACTION_OK_SET_DIRECTORY, MSG_UNKNOWN);
}

#ifdef HAVE_LIBRETRODB
static int action_ok_path_scan_directory(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_scan_directory(NULL, label, type, idx);
}
#endif

static void action_ok_manual_content_scan_set_dir_kind(
      const char *content_dir, enum manual_content_scan_path_kind kind)
{
#ifdef HAVE_COCOATOUCH
   /* For iOS, set the path using realpath because the path name
    * can start with /private and this ensures the path starts with it.
    * This will allow the path to be properly substituted when
    * fill_pathname_expand_special() is called. */
   char tmp_dir[PATH_MAX_LENGTH];
   char *real_dir = NULL;
   fill_pathname_expand_special(tmp_dir, content_dir, sizeof(tmp_dir));
   if ((real_dir = realpath(tmp_dir, NULL)))
      content_dir = real_dir;
#endif

   /* 'Reset' file browser */
   filebrowser_clear_type();

   /* Update manual content scan settings */
   manual_content_scan_set_menu_content_dir_kind(content_dir, kind);
#ifdef HAVE_COCOATOUCH
   free(real_dir);
#endif

   /* Return to 'manual content scan' menu */
   menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST_STR, 0);
}

/* Also called by the Apple file pickers opened from Content Location. */
void action_ok_manual_content_scan_set_dir(const char *content_dir)
{
   action_ok_manual_content_scan_set_dir_kind(content_dir,
         MANUAL_CONTENT_SCAN_PATH_UNKNOWN);
}

/* Whether Content Location's list of places or its browser, or a
 * folder entered from it, is the current menu. Back leaves the browser
 * type set; a folder entered keeps the browser's label. */
bool action_ok_manual_content_scan_dir_browsing(void)
{
   const char *menu_label = NULL;
   if (filebrowser_get_type() != FILEBROWSER_MANUAL_SCAN_DIR)
      return false;
   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);
   return string_is_equal(menu_label,
         MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR_STR)
       || string_is_equal(menu_label,
         MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST_STR);
}

#ifdef HAVE_LIBRETRODB
/* Scan File: OK on a file scans it, as the Scan action does. */
static int action_ok_path_scan_file(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_scan_file(path, label, type, idx);
}
#endif

static int action_ok_path_manual_scan_directory(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#if TARGET_OS_IPHONE
   char dir_path[DIR_MAX_LENGTH];
#endif
   char content_dir[PATH_MAX_LENGTH];
   const char *menu_path  = NULL;

   content_dir[0]         = '\0';

   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);

   /* The folder entry picks the folder, any other entry its file */
   if (type == FILE_TYPE_MANUAL_SCAN_DIRECTORY)
   {
      if (menu_path && *menu_path)
         strlcpy(content_dir, menu_path, sizeof(content_dir));
   }
   else
   {
#if TARGET_OS_IPHONE
      fill_pathname_expand_special(dir_path, menu_path, sizeof(dir_path));
      menu_path = dir_path;
#endif
      /* A path that does not fit is refused, not cut short */
      if (   !menu_path
          || fill_pathname_join_special(content_dir, menu_path, path,
               sizeof(content_dir)) >= sizeof(content_dir))
         return 0;
   }

   action_ok_manual_content_scan_set_dir_kind(content_dir,
         type == FILE_TYPE_MANUAL_SCAN_DIRECTORY
         ? MANUAL_CONTENT_SCAN_PATH_FOLDER : MANUAL_CONTENT_SCAN_PATH_FILE);
   return 0;
}

static int action_ok_core_deferred_set(const char *new_core_path,
      const char *content_label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   char resolved_core_path[PATH_MAX_LENGTH];
   struct menu_state *menu_st    = menu_state_get_ptr();
   struct playlist_entry entry   = {0};
   size_t selection              = menu_st->selection_ptr;
   menu_handle_t *menu           = menu_st->driver_data;
   core_info_t *core_info        = NULL;
   const char *core_display_name = NULL;

   if (    !menu
       || (!new_core_path || !*new_core_path))
      return -1;

   /* Get core display name */
   if (core_info_find(new_core_path, &core_info))
      core_display_name = core_info->display_name;

   if (!core_display_name || !*core_display_name)
      core_display_name = path_basename_nocompression(new_core_path);

   /* Get 'real' core path */
   strlcpy(resolved_core_path, new_core_path, sizeof(resolved_core_path));
   playlist_resolve_path(PLAYLIST_SAVE, true, resolved_core_path, sizeof(resolved_core_path));

   /* the update function reads our entry
    * as const, so these casts are safe */
   entry.core_path = (char*)resolved_core_path;
   entry.core_name = (char*)core_display_name;

   command_playlist_update_write(
         NULL,
         menu->scratchpad.unsigned_var,
         &entry);

   /* Provide visual feedback */
   _len  = strlcpy(msg, msg_hash_to_str(MSG_SET_CORE_ASSOCIATION), sizeof(msg));
   _len += strlcpy(msg + _len, core_display_name, sizeof(msg) - _len);
   runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   menu_entries_pop_stack(&selection, 0, 1);
   menu_st->selection_ptr = selection;

   return 0;
}

static int action_ok_deferred_list_stub(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return 0;
}

#if defined(HAVE_LIBNX)
static int action_ok_set_switch_cpu_profile(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char command[PATH_MAX_LENGTH] = {0};
   unsigned profile_clock        = SWITCH_CPU_SPEEDS_VALUES[entry_idx];
   settings_t *settings          = config_get_ptr();

   settings->uints.libnx_overclock = entry_idx;

#ifdef __SWITCH2__
   libnx_apply_overclock();
#else
   if (hosversionBefore(8, 0, 0))
      pcvSetClockRate(PcvModule_CpuBus, (u32)profile_clock);
   else
   {
      ClkrstSession session = {0};
      clkrstOpenSession(&session, PcvModuleId_CpuBus, 3);
      clkrstSetClockRate(&session, profile_clock);
      clkrstCloseSession(&session);
   }
#endif
   /* TODO/FIXME - localize */
   _len  = strlcpy_lit(command, "Current clock set to ", sizeof(command));
   _len += snprintf(command + _len, sizeof(command) - _len, "%u", profile_clock);

   runloop_msg_queue_push(command, _len, 1, 90, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   return -1;
}
#endif

static int action_ok_load_core_deferred(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   content_ctx_info_t content_info;
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;

   content_info.argc                   = 0;
   content_info.argv                   = NULL;
   content_info.args                   = NULL;
   content_info.environ_get            = NULL;

   if (!menu)
      return -1;

   if (!task_push_load_content_with_new_core_from_menu(
            path, menu->deferred_path,
            &content_info,
            CORE_TYPE_PLAIN,
            NULL, NULL))
      return -1;
   menu_driver_set_last_start_content(menu_st, path);

   return 0;
}

#ifdef HAVE_REMOTE_RETROPAD
static int action_ok_remote_pad_address(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return menu_remote_pad_prompt(NULL) ? 0 : -1;
}

static void remote_pad_network_error(void)
{
   const char *msg = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETWORK_ERROR);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static int action_ok_remote_pad_find(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   if (!input_remote_pad_find())
      remote_pad_network_error();
   return 0;
}

static int action_ok_remote_pad_nearby(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   unsigned player;
   const char *address = input_remote_pad_found((unsigned)entry_idx, &player);
   if (!address || !input_remote_pad_start(address))
      remote_pad_network_error();
   return 0;
}

static int action_ok_remote_pad_recent(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   if (entry_idx < ARRAY_SIZE(settings->arrays.remote_pad_recent)
         && !input_remote_pad_start(settings->arrays.remote_pad_recent[entry_idx]))
      remote_pad_network_error();
   return 0;
}

static void remote_pad_name_cb(void *userdata, const char *line)
{
   settings_t *settings = config_get_ptr();
   if (line && remote_pad_name_valid(line))
   {
      configuration_set_string(settings, settings->arrays.remote_pad_name, line);
      menu_driver_request_entries_refresh();
   }
   else if (line)
   {
      const char *msg = msg_hash_to_str(MSG_REMOTE_PAD_NAME_INVALID);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   menu_input_dialog_end();
}

static int action_ok_remote_pad_name(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   line.label = msg_hash_to_str(MSG_REMOTE_PAD_NAME);
   line.label_setting = "no_setting";
   line.cb = remote_pad_name_cb;
   line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
   line.initial_text = config_get_ptr()->arrays.remote_pad_name;
   return menu_input_dialog_start(&line) ? 0 : -1;
}

static int action_ok_remote_pad_auto(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   configuration_set_string(settings, settings->arrays.remote_pad_auto,
         *settings->arrays.remote_pad_auto ? "" : settings->arrays.remote_pad_recent[0]);
   menu_driver_request_entries_refresh();
   return 0;
}

static int action_ok_remote_pad_forget(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   memset(settings->arrays.remote_pad_recent, 0, sizeof(settings->arrays.remote_pad_recent));
   memset(settings->arrays.remote_pad_names, 0, sizeof(settings->arrays.remote_pad_names));
   settings->arrays.remote_pad_auto[0] = 0;
   settings->flags |= SETTINGS_FLG_MODIFIED;
   menu_driver_request_entries_refresh();
   return 0;
}

static int action_ok_remote_pad_player(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   if (!input_remote_pad_toggle_player((unsigned)entry_idx))
      remote_pad_network_error();
   menu_driver_request_entries_refresh();
   return 0;
}

#ifdef HAVE_OVERLAY
static int action_ok_remote_pad_layout(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   if (entry_idx <= ARRAY_SIZE(overlay_builtin_pads) + 1
         || (entry_idx == ARRAY_SIZE(overlay_builtin_pads) + 2 && path_is_valid(path)))
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      const char *preset = !entry_idx ? settings->paths.path_overlay :
         entry_idx == 1 ? "" : entry_idx == ARRAY_SIZE(overlay_builtin_pads) + 2
         ? path : overlay_builtin_pads[entry_idx - 2].path;
      configuration_set_string(settings, settings->paths.remote_pad_overlay, preset);
      menu_entries_pop_stack(&menu_st->selection_ptr, 0, true);
      menu_driver_request_entries_refresh();
   }
   return 0;
}
#endif

#ifdef HAVE_RQR
static int action_ok_remote_pad_scan(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   if (!menu_remote_pad_qr(NULL))
      menu_remote_pad_prompt(NULL);
   return 0;
}

static int action_ok_remote_pad_show(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   if (!menu_remote_pad_qr(label))
      remote_pad_network_error();
   return 0;
}
#endif
#endif

DEFAULT_ACTION_OK_START_BUILTIN_CORE(action_ok_start_video_processor_core, CORE_TYPE_VIDEO_PROCESSOR)

#if defined(HAVE_FFMPEG_CORE) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
static int action_ok_file_load_ffmpeg(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char new_path[PATH_MAX_LENGTH];
   const char *menu_path           = NULL;
   struct menu_state *menu_st      = menu_state_get_ptr();
   menu_list_t *menu_list          = menu_st->entries.list;
   menu_rows_t *menu_stack         = MENU_LIST_GET(menu_list, 0);

   if (menu_stack && menu_stack->size)
      menu_path = menu_stack->list[menu_stack->size - 1].path;

   if (!menu_path || !*menu_path)
      return -1;
   fill_pathname_join_special(new_path, menu_path, path,
         sizeof(new_path));

   /* TODO/FIXME - should become runtime optional */
#if defined(HAVE_RDVDPLAYER) && defined(HAVE_WEBMPLAYER)
   if (string_is_equal_noncase(path_get_extension(new_path), "ifo")
         || string_is_equal_noncase(path_get_extension(new_path), "vob"))
      return menu_load_content_path(new_path, CORE_TYPE_WEBM);
#endif
#if defined(HAVE_MPV)
   return menu_load_content_path(
         new_path, CORE_TYPE_MPV);
#elif defined(HAVE_FFMPEG_CORE)
   return menu_load_content_path(
         new_path, CORE_TYPE_FFMPEG);
#else
   return menu_load_content_path(
         new_path, CORE_TYPE_WEBM);
#endif
}
#endif

static int action_ok_audio_run(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char combined_path[PATH_MAX_LENGTH];
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;
   if (!menu)
      return -1;

   fill_pathname_join_special(combined_path, menu->scratch2_buf,
         menu->scratch_buf, sizeof(combined_path));

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (menu_driver_media_open(combined_path)) return 0;
#endif

   /* TODO/FIXME - should become runtime optional */
#ifdef HAVE_MPV
   return menu_load_content_path(
         combined_path, CORE_TYPE_MPV);
#elif defined(HAVE_FFMPEG_CORE)
   return menu_load_content_path(
         combined_path, CORE_TYPE_FFMPEG);
#else
   return -1;
#endif
}

int action_ok_core_option_dropdown_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char option_path_str[64];
   char option_lbl_str[64];
   core_option_manager_t *coreopts = NULL;
   struct core_option *option      = NULL;
   const char *value_label_0       = NULL;
   const char *value_label_1       = NULL;
   size_t option_index             = type - MENU_SETTINGS_CORE_OPTION_START;

   option_lbl_str[0]               = '\0';

   /* Boolean options are toggled directly,
    * without the use of a drop-down list */

   /* > Get current option index */
   if (type < MENU_SETTINGS_CORE_OPTION_START)
      goto push_dropdown_list;

   /* > Get core options struct */
   if (!retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts) ||
       (option_index >= coreopts->size))
      goto push_dropdown_list;

   /* > Get current option, and check whether
    *   it has exactly 2 values (i.e. on/off) */
   option = (struct core_option*)&coreopts->opts[option_index];

   if (   (!option)
       ||  (option->num_values != 2)
       || ((option->index != 0)
       &&  (option->index != 1))
      )
      goto push_dropdown_list;

   /* > Check whether option values correspond
    *   to a boolean toggle */
   value_label_0 = core_option_value_label(option, 0);
   value_label_1 = core_option_value_label(option, 1);

   if (   (!value_label_0 || !*value_label_0)
       || (!value_label_1 || !*value_label_1)
       || !( (  string_is_equal(value_label_0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON))
          &&    string_is_equal(value_label_1, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
          || (  string_is_equal(value_label_0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF))
          &&    string_is_equal(value_label_1, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)))))
      goto push_dropdown_list;

   /* > Update value and return */
   core_option_manager_set_val(coreopts, option_index,
         (option->index == 0) ? 1 : 0, true);

   return 0;

push_dropdown_list:
   /* If this option is not a boolean toggle,
    * push drop-down list */
   _len = strlcpy_lit(option_path_str, "core_option_",
         sizeof(option_path_str));
   snprintf(option_path_str      + _len,
         sizeof(option_path_str) - _len,
         "%d", (int)option_index);
   snprintf(option_lbl_str, sizeof(option_lbl_str),
         "%d", type);

   /* TODO/FIXME: This should be refactored to make
    * use of a core-option-specific drop-down list,
    * rather than hijacking the generic one... */
   generic_action_ok_displaylist_push(
         option_path_str, NULL,
         option_lbl_str, 0,
         idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST);

   return 0;
}

#ifdef HAVE_CHEATS
static int action_ok_cheat_reload_cheats(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st      = menu_state_get_ptr();
   settings_t           *settings  = config_get_ptr();
   const char *path_cheat_database = settings->paths.path_cheat_database;
   const char *path_cheat_user     = settings->paths.path_cheat_user;

   cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);

   cheat_manager_load_game_specific_cheats(
         path_cheat_database, path_cheat_user);

   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg,
         msg_hash_to_str(MSG_CHEAT_RELOAD_ALL_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}
#endif

/* Information > Input Information: the controller on the entry's port
 * made to connect to this computer over Bluetooth. */
static int action_ok_input_bt_pair(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char msg[128];
   uint8_t host[6];
   size_t _len;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool paired                = input_bluetooth_host_address(host, NULL, 0)
      && input_driver_set_bt_host((unsigned)entry_idx, host);

   _len = snprintf(msg, sizeof(msg), msg_hash_to_str(paired
            ? MSG_INPUT_BT_PAIRED : MSG_INPUT_BT_PAIR_FAILED),
         (unsigned)entry_idx + 1);
   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

/* Information > Input Information: the model of controller on the
 * entry's port left out, or one left out read again; the controller
 * driver is restarted for it, as only a connect looks. */
static int action_ok_input_device_ignore_change(size_t entry_idx,
      bool ignore)
{
   char msg[128];
   size_t _len               = 0;
   uint16_t vid              = 0;
   uint16_t pid              = 0;
   settings_t *settings      = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   char *list                = settings->arrays.input_ignore_devices;

   if (ignore)
   {
      vid = input_config_get_device_vid((unsigned)entry_idx);
      pid = input_config_get_device_pid((unsigned)entry_idx);
      if (     (!vid && !pid)
            || !input_ignore_devices_add(list,
               sizeof(settings->arrays.input_ignore_devices), vid, pid))
         return 0;
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_INPUT_DEVICE_IGNORED),
            (unsigned)entry_idx + 1, (unsigned)vid, (unsigned)pid);
   }
   else
   {
      if (!input_ignore_devices_at(list, (unsigned)entry_idx, &vid, &pid))
         return 0;
      input_ignore_devices_remove(list, vid, pid);
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_INPUT_DEVICE_UNIGNORED),
            (unsigned)vid, (unsigned)pid);
   }
   settings->flags |= SETTINGS_FLG_MODIFIED;
   joypad_driver_reinit(input_driver_current_data(),
         settings->arrays.input_joypad_driver);
   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_input_device_ignore(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_input_device_ignore_change(entry_idx, true);
}

static int action_ok_input_device_unignore(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_input_device_ignore_change(entry_idx, false);
}

#ifdef HAVE_WINUSB_BIND
/* Information > Input Information: every DualShock 3 plugged in moved
 * to WinUSB, or given back to Windows' own driver. */
static int action_ok_input_ds3_enable(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   winusb_bind_request(WINUSB_BIND_DS3, true);
   return 0;
}

static int action_ok_input_ds3_restore(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   winusb_bind_request(WINUSB_BIND_DS3, false);
   return 0;
}

/* Information > Input Information: the Wii U GameCube adapters plugged
 * in moved to WinUSB. */
static int action_ok_input_gca_enable(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   winusb_bind_request(WINUSB_BIND_GCA, true);
   return 0;
}

static int action_ok_input_xid_enable(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   winusb_bind_request(WINUSB_BIND_XID, true);
   return 0;
}
#endif

static int action_ok_start_recording(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   streaming_set_state(false);
   command_event(CMD_EVENT_RECORD_INIT, NULL);
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

#ifdef HAVE_PYROWAVE
static int action_ok_pyrowave_send(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path; (void)type; (void)idx; (void)entry_idx;
   if (!record_pyrowave_lan_send(label)) return -1;
   return generic_action_ok_command(CMD_EVENT_RESUME);
}
static int action_ok_pyrowave_accept(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path; (void)label; (void)type; (void)idx; (void)entry_idx;
   if (!record_pyrowave_receiver_consent(true)) return -1;
   return generic_action_ok_command(CMD_EVENT_RESUME);
}
static int action_ok_pyrowave_decline(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path; (void)label; (void)type; (void)idx; (void)entry_idx;
   return record_pyrowave_receiver_consent(false) ? 0 : -1;
}
static int action_ok_pyrowave_stop(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path; (void)label; (void)type; (void)idx; (void)entry_idx;
   if (record_pyrowave_lan_sending()) command_event(CMD_EVENT_RECORD_DEINIT, NULL);
   record_pyrowave_lan_stop();
   record_pyrowave_receiver_stop();
   return 0;
}
#endif

static int action_ok_start_streaming(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   streaming_set_state(true);
   command_event(CMD_EVENT_RECORD_INIT, NULL);
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

static int action_ok_stop_recording(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   command_event(CMD_EVENT_RECORD_DEINIT, NULL);
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

static int action_ok_stop_streaming(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   command_event(CMD_EVENT_RECORD_DEINIT, NULL);
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

#ifdef HAVE_CHEATS
static int action_ok_cheat_add_top(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st      = menu_state_get_ptr();

   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;
   cheat_manager_insert(0, (unsigned)-1, CHEAT_HANDLER_TYPE_EMU);

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_ADD_TOP_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_add_bottom(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st      = menu_state_get_ptr();
   unsigned int new_size           = cheat_manager_get_size() + 1;

   menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   |  MENU_ST_FLAG_PREVENT_POPULATE;
   cheat_manager_realloc(new_size, CHEAT_HANDLER_TYPE_EMU);

   _len = strlcpy(msg,
         msg_hash_to_str(MSG_CHEAT_ADD_BOTTOM_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_delete_all(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st       = menu_state_get_ptr();

   cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_DELETE_ALL_SUCCESS),
          sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_add_new_after(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned at                = cheat_manager_working_index();

   cheat_manager_insert(at + 1, (unsigned)-1, CHEAT_HANDLER_TYPE_EMU);
   menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_ADD_AFTER_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_add_new_before(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned at                = cheat_manager_working_index();

   cheat_manager_insert(at, (unsigned)-1, CHEAT_HANDLER_TYPE_EMU);
   if (at < cheat_manager_state.size)
      cheat_manager_state.working_cheat = cheat_manager_state.cheats[at];
   menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_ADD_BEFORE_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_copy_before(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned at                = cheat_manager_working_index();

   cheat_manager_insert(at, at, CHEAT_HANDLER_TYPE_RETRO);
   if (at < cheat_manager_state.size)
      cheat_manager_state.working_cheat = cheat_manager_state.cheats[at];
   menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_COPY_BEFORE_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_copy_after(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned at                = cheat_manager_working_index();

   cheat_manager_insert(at + 1, at, CHEAT_HANDLER_TYPE_RETRO);
   menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_PREVENT_POPULATE;

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_COPY_AFTER_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   return 0;
}

static int action_ok_cheat_delete(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   size_t new_selection_ptr   = 0;
   struct menu_state *menu_st = menu_state_get_ptr();

   cheat_manager_remove(cheat_manager_working_index());

   _len = strlcpy(msg, msg_hash_to_str(MSG_CHEAT_DELETE_SUCCESS), sizeof(msg));

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   new_selection_ptr      = menu_st->selection_ptr;
   menu_entries_pop_stack(&new_selection_ptr, 0, 1);
   menu_st->selection_ptr = new_selection_ptr;

   return 0;
}
#endif

static int action_ok_file_load_imageviewer(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char fullpath[PATH_MAX_LENGTH];
   const char *menu_path           = NULL;
   struct menu_state *menu_st      = menu_state_get_ptr();
   menu_list_t *menu_list          = menu_st->entries.list;
   menu_rows_t *menu_stack         = MENU_LIST_GET(menu_list, 0);

   if (menu_stack && menu_stack->size)
      menu_path = menu_stack->list[menu_stack->size - 1].path;

   if (menu_path && *menu_path)
      fill_pathname_join_special(fullpath, menu_path, path,
            sizeof(fullpath));
   else
      fullpath[0] = '\0';

#ifdef HAVE_IMAGEVIEWER
   return menu_load_content_path(fullpath, CORE_TYPE_IMAGEVIEWER);
#else
   return menu_driver_open_external_image(fullpath) ? 0 : -1;
#endif
}

static int action_ok_file_load_current_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;
   if (!menu)
      return -1;
   return menu_load_content_path(
         menu->detect_content_path, CORE_TYPE_PLAIN);
}

static int action_ok_file_load_detect_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   content_ctx_info_t content_info;
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;

   if (!menu)
      return -1;

   content_info.argc                   = 0;
   content_info.argv                   = NULL;
   content_info.args                   = NULL;
   content_info.environ_get            = NULL;

   if (!task_push_load_content_with_new_core_from_menu(
            path, menu->detect_content_path,
            &content_info,
            CORE_TYPE_PLAIN,
            NULL, NULL))
      return -1;
   menu_driver_set_last_start_content(menu_st, menu->detect_content_path);

   return 0;
}

static int action_ok_load_state(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   bool resume          = settings->bools.menu_savestate_resume;

   if (generic_action_ok_command(CMD_EVENT_LOAD_STATE) == -1)
      return -1;

   if (resume)
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_save_state(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   bool resume          = settings->bools.menu_savestate_resume;

   if (generic_action_ok_command(CMD_EVENT_SAVE_STATE) == -1)
      return -1;

   if (resume)
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_play_replay(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   bool resume          = settings->bools.menu_savestate_resume;

   if (generic_action_ok_command(CMD_EVENT_PLAY_REPLAY) == -1)
      return -1;

   if (resume)
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_record_replay(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   bool resume          = settings->bools.menu_savestate_resume;

   if (generic_action_ok_command(CMD_EVENT_RECORD_REPLAY) == -1)
      return -1;

   if (resume)
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_halt_replay(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   bool resume          = settings->bools.menu_savestate_resume;

   if (generic_action_ok_command(CMD_EVENT_HALT_REPLAY) == -1)
      return -1;

   if (resume)
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_core_category(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_label = NULL;
   bool load;
   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);
   load = string_is_equal(menu_label, MENU_ENUM_LABEL_CORE_LIST_STR);
   if (type == FILE_TYPE_CORE_VIEW)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      settings_t *settings = config_get_ptr();
      if (load)
      {
         configuration_set_bool(settings, settings->bools.load_core_categories, true);
      }
      else
      {
         configuration_set_bool(settings, settings->bools.core_updater_categories, true);
      }
      menu_st->selection_ptr = 0;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return 0;
   }
   if (load)
      return generic_action_ok_displaylist_push(path, NULL, menu_label,
            type, idx, entry_idx, ACTION_OK_DL_CORE_LIST);
#ifdef HAVE_NETWORKING
   return generic_action_ok_displaylist_push(path, NULL, label,
         type, idx, entry_idx, ACTION_OK_DL_CORE_UPDATER_LIST);
#else
   return 0;
#endif
}

static int action_ok_close_submenu(const char* path,
   const char* label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_cancel_pop_default(path, label, type, idx);
}

#ifdef HAVE_CHEEVOS
static int action_ok_cheevos_toggle_hardcore_mode(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   generic_action_ok_command(CMD_EVENT_CHEEVOS_HARDCORE_MODE_TOGGLE);
   action_cancel_pop_default(path, label, type, idx);
   return generic_action_ok_command(CMD_EVENT_RESUME);
}
#endif

static int action_ok_undo_load_state(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (generic_action_ok_command(CMD_EVENT_UNDO_LOAD_STATE) == -1)
      return -1;
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

static int action_ok_undo_save_state(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (generic_action_ok_command(CMD_EVENT_UNDO_SAVE_STATE) == -1)
      return -1;
   return generic_action_ok_command(CMD_EVENT_RESUME);
}

#ifdef HAVE_NETWORKING

#if defined(HAVE_COMPRESSION) || defined(HAVE_ASSET_MOUNTS)
static void refresh_downloaded_bundle(unsigned enum_idx)
{
   if (enum_idx == MENU_ENUM_LABEL_CB_UPDATE_ASSETS)
   {
      /* Icons and fonts are loaded when the menu context is built. */
      menu_driver_context_rebuild();
#ifdef HAVE_GFX_WIDGETS
      gfx_widgets_reload_assets();
#endif
   }
   else
   {
      /* Apply updated profiles to devices already connected. */
      unsigned i;
      for (i = 0; i < MAX_INPUT_DEVICES; i++)
         input_autoconfigure_reconnect(i);
   }
}
#endif

#ifdef HAVE_COMPRESSION
static bool download_skips_unchanged(enum msg_hash_enums enum_idx);

static void cb_decompressed(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   const decompress_task_data_t *dec = (const decompress_task_data_t*)task_data;

   if (dec && !err)
   {
      unsigned enum_idx = (unsigned)(uintptr_t)user_data;

      switch (enum_idx)
      {
         case MENU_ENUM_LABEL_CB_UPDATE_ASSETS:
         case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
            refresh_downloaded_bundle(enum_idx);
            break;
         case MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES:
            {
               /* Forced: info files just changed on disk. Direct
                * command_event() instead of generic_action_ok_command()
                * so the force flag can be passed; the menu 'ok' sound
                * is intentionally dropped here, as this is an async
                * download-complete callback rather than a direct
                * user action. */
               bool refresh = true;
               command_event(CMD_EVENT_CORE_INFO_INIT, &refresh);
            }
            break;
         default:
            break;
      }
   }

   if (err)
      RARCH_ERR("[Updater] %s\n", err);

   if (dec)
   {
      if (filestream_exists(dec->source_file))
         filestream_delete(dec->source_file);
   }
   /* An updater bundle is downloaded anew the next time: one that did
    * not fit the disk is not to go on filling it. Content is kept, as
    * it can be of use as it is. */
   else if (task && task->state
         && download_skips_unchanged((enum msg_hash_enums)(uintptr_t)user_data))
      filestream_delete(((decompress_state_t*)task->state)->source_file);
}
#endif

static int action_ok_core_updater_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   /* Get cached core updater list, initialising
    * it if required */
   core_updater_list_t *core_list = core_updater_list_get_cached();

   if (!core_list)
   {
      core_updater_list_init_cached();
      if (!(core_list = core_updater_list_get_cached()))
         return -1;
   }

#if defined(ANDROID)
   if (play_feature_delivery_enabled())
   {
      settings_t *settings                = config_get_ptr();
      const char *path_dir_libretro       = settings->paths.directory_libretro;
      const char *path_libretro_info      = settings->paths.path_libretro_info;
      /* Core downloads are handled via play
       * feature delivery
       * > Core list can be populated directly
       *   using the play feature delivery
       *   interface */
      char **available_cores =
         play_feature_delivery_available_cores();
      bool ret                            = false;

      if (!available_cores)
         return -1;

      core_updater_list_reset(core_list);

      ret = core_updater_list_parse_pfd_data(
            core_list,
            path_dir_libretro,
            path_libretro_info,
            available_cores);

      play_feature_delivery_free_cores(available_cores);

      if (!ret)
         return -1;

      /* Ensure network is initialised */
      generic_action_ok_command(CMD_EVENT_NETWORK_INIT);
   }
   else
#endif
   {
      /* Initial setup... */
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
      generic_action_ok_command(CMD_EVENT_NETWORK_INIT);

      /* Push core list update task */
      task_push_get_core_updater_list(core_list, false, true);
   }

   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_CORE_UPDATER_LIST);
}

/* The buffer a network list of this kind is fetched into, its
 * length and its newest transfer.  The Content Downloader's directory
 * index has a buffer of its own so that backing out of a category
 * rebuilds it without a new fetch. */
static char **menu_net_list_buf(menu_handle_t *menu,
      enum msg_hash_enums enum_idx, size_t **len, const void ***transfer)
{
   if (enum_idx == MENU_ENUM_LABEL_CB_CORE_CONTENT_DIRS_LIST)
   {
      *len      = &menu->core_dirs_len;
      *transfer = &menu->core_dirs_buf_transfer;
      return &menu->core_dirs_buf;
   }
   *len      = &menu->core_len;
   *transfer = &menu->core_buf_transfer;
   return &menu->core_buf;
}

static void cb_net_generic(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   http_transfer_data_t *data     = (http_transfer_data_t*)task_data;
   file_transfer_t *state         = (file_transfer_t*)user_data;
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_handle_t *menu            = menu_st->driver_data;
   char **buf                     = NULL;
   size_t *buf_len                = NULL;
   const void **transfer          = NULL;

   if (!menu || !state)
      goto finish;

   buf = menu_net_list_buf(menu, state->enum_idx, &buf_len, &transfer);

   /* Superseded: leaving a category and entering another before the
    * first index arrived.  The newer fetch fills the list and ends
    * the nonblocking refresh, not this one. */
   if (*transfer != state)
      goto finish;

   *transfer = NULL;
   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;

   if (*buf)
      free(*buf);
   *buf     = NULL;
   *buf_len = 0;

   if (!data || err || !data->data || !data->len)
      goto finish;

   /* The body is taken rather than copied: the task frees only what
    * is still left in data->data.  print_buf_lines() is bounded by the
    * length, so no terminator is needed.  The receive buffer is 64 KiB
    * or more and an index a few hundred bytes, so it is trimmed to the
    * body: a shrinking realloc stays in place, no copy either. */
   {
      char *trimmed = (char*)realloc(data->data, data->len);
      *buf          = trimmed ? trimmed : data->data;
      *buf_len      = data->len;
      data->data    = NULL;
   }

finish:
   if (state)
      free(state);
}

static int generic_action_ok_network(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      enum msg_hash_enums enum_idx)
{
   char url_path[PATH_MAX_LENGTH];
   char url_path_encoded[PATH_MAX_LENGTH];
   unsigned type_id2                       = 0;
   file_transfer_t *transf                 = NULL;
   const char *url_label                   = NULL;
   retro_task_callback_t callback          = NULL;
   bool suppress_msg                       = false;
   settings_t *settings                    = config_get_ptr();
   struct menu_state *menu_st              = menu_state_get_ptr();
   menu_handle_t *menu                     = menu_st->driver_data;
   const void **pending                    = NULL;
   const char *network_buildbot_assets_url =
      settings->paths.network_buildbot_assets_url;

   url_path[0]         = '\0';
   url_path_encoded[0] = '\0';

   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_DIRS_LIST:
         if (!network_buildbot_assets_url || !*network_buildbot_assets_url)
            return -1;
         fill_pathname_join_special(url_path,
               network_buildbot_assets_url,
               "cores/" FILE_PATH_INDEX_DIRS_URL,
               sizeof(url_path));
         url_label    = msg_hash_to_str(enum_idx);
         type_id2     = ACTION_OK_DL_CORE_CONTENT_DIRS_LIST;
         callback     = cb_net_generic;
         suppress_msg = true;
         break;
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_LIST:
         fill_pathname_join_special(url_path, path,
               FILE_PATH_INDEX_URL, sizeof(url_path));
         url_label    = msg_hash_to_str(enum_idx);
         type_id2     = ACTION_OK_DL_CORE_CONTENT_LIST;
         callback     = cb_net_generic;
         suppress_msg = true;
         break;
      case MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_LIST:
         if (!network_buildbot_assets_url || !*network_buildbot_assets_url)
            return -1;
         fill_pathname_join_special(url_path,
               network_buildbot_assets_url,
               "system/" FILE_PATH_INDEX_URL,
               sizeof(url_path));
         url_label    = msg_hash_to_str(enum_idx);
         type_id2     = ACTION_OK_DL_CORE_SYSTEM_FILES_LIST;
         callback     = cb_net_generic;
         suppress_msg = true;
         break;
#ifdef HAVE_LAKKA
      case MENU_ENUM_LABEL_CB_LAKKA_LIST:
         /* TODO unhardcode this path */
         fill_pathname_join_special(url_path,
               FILE_PATH_LAKKA_URL,
               LAKKA_PROJECT, sizeof(url_path));
         /* overlapping buffers */
         fill_pathname_join(url_path, url_path,
               FILE_PATH_INDEX_URL,
               sizeof(url_path));
         url_label    = msg_hash_to_str(enum_idx);
         type_id2     = ACTION_OK_DL_LAKKA_LIST;
         callback     = cb_net_generic;
         break;
#endif
      default:
         break;
   }

   generic_action_ok_command(CMD_EVENT_NETWORK_INIT);

   /* The list is pushed before its index arrives: drop the previous
    * one so the push shows no entries rather than another list's
    * (category A's files under B, downloading into B's folder). */
   if (callback == cb_net_generic && menu)
   {
      size_t *buf_len;
      char **buf = menu_net_list_buf(menu, enum_idx, &buf_len, &pending);
      if (*buf)
         free(*buf);
      *buf     = NULL;
      *buf_len = 0;
   }

   /* On OOM, or a transfer that could not be queued, the displaylist
    * push below still runs and shows an empty list until the user
    * retries.  The nonblocking refresh is only left raised for a
    * transfer that will end it: no callback would ever clear it
    * otherwise, holding back every later menu refresh. */
   if ((transf = file_transfer_new(url_path, NULL)))
   {
      const file_transfer_t *prev = pending
         ? (const file_transfer_t*)*pending : NULL;

      transf->enum_idx = enum_idx;

      net_http_urlencode_full(url_path_encoded, url_path, sizeof(url_path_encoded));

      if (pending)
         *pending     = transf;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;

      if (!task_push_http_transfer_file(url_path_encoded, suppress_msg,
               url_label, callback, transf))
      {
         free(transf);
         /* Refused as a duplicate: backing out of a list and entering
          * it again before its index arrived.  The fetch still in
          * flight is the same one, so it fills the list. */
         if (prev && string_is_equal(prev->path, url_path))
            *pending      = prev;
         else
         {
            if (pending)
               *pending   = NULL;
            menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
         }
      }
   }
   else
   {
      /* A fetch this one supersedes no longer ends the refresh */
      if (pending)
         *pending     = NULL;
      menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
   }

   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         type_id2);
}

DEFAULT_ACTION_OK_LIST(action_ok_core_content_list, MENU_ENUM_LABEL_CB_CORE_CONTENT_LIST)
DEFAULT_ACTION_OK_LIST(action_ok_core_content_dirs_list, MENU_ENUM_LABEL_CB_CORE_CONTENT_DIRS_LIST)
DEFAULT_ACTION_OK_LIST(action_ok_core_system_files_list, MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_LIST)
DEFAULT_ACTION_OK_LIST(action_ok_lakka_list, MENU_ENUM_LABEL_CB_LAKKA_LIST)

/* A Content Downloader category: '<assets>/cores/<path>', pushed
 * here with the entry's index so going back returns to it. */
static int action_ok_core_content_category(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char url[PATH_MAX_LENGTH];
   const char *assets_url =
      config_get_ptr()->paths.network_buildbot_assets_url;

   if (!assets_url || !*assets_url || !path || !*path)
      return -1;

   fill_pathname_join_special(url, assets_url, "cores", sizeof(url));
   _len = fill_pathname_slash(url, sizeof(url));
   strlcpy(url + _len, path, sizeof(url) - _len);

   return generic_action_ok_network(url, url, 0, idx, entry_idx,
         MENU_ENUM_LABEL_CB_CORE_CONTENT_LIST);
}

/* Directory a transfer of this kind lands in, resolved from the
 * current settings.  Shared by the push site, which streams the body
 * straight into it, and the completion callback, which extracts from
 * it.  'buf' backs the cases that have to build a path.  NULL for an
 * unknown kind, or when a directory that has to be created cannot
 * be. */
static const char *download_dir_for_transfer(
      enum msg_hash_enums enum_idx, settings_t *settings,
      char *buf, size_t len)
{
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD:
         return settings->paths.directory_core_assets;
      case MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_DOWNLOAD:
         return settings->paths.directory_system;
      case MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES:
         return settings->paths.path_libretro_info;
      case MENU_ENUM_LABEL_CB_UPDATE_ASSETS:
         return settings->paths.directory_assets;
      case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
         return settings->paths.directory_autoconfig;
      case MENU_ENUM_LABEL_CB_UPDATE_DATABASES:
         return settings->paths.path_content_database;
      case MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS:
         return settings->paths.directory_overlay;
      case MENU_ENUM_LABEL_CB_UPDATE_CHEATS:
         return settings->paths.path_cheat_database;
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            const char *dirname = NULL;

            switch (enum_idx)
            {
               case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG:
                  dirname = "shaders_cg";
                  break;
               case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL:
                  dirname = "shaders_glsl";
                  break;
               default:
                  dirname = "shaders_slang";
                  break;
            }

            fill_pathname_join_special(buf,
                  settings->paths.directory_video_shader, dirname, len);

            if (     !path_is_directory(buf)
                  && (path_dir_is_away(settings->paths.directory_video_shader)
                     || !path_mkdir(buf)))
               return NULL;

            return buf;
         }
#else
         return NULL;
#endif
      case MENU_ENUM_LABEL_CB_LAKKA_DOWNLOAD:
         return LAKKA_UPDATE_DIR;
      case MENU_ENUM_LABEL_CB_DISCORD_AVATAR:
         fill_pathname_application_special(buf, len,
               APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_DISCORD_AVATARS);
         return buf;
      default:
         break;
   }
   return NULL;
}

/* The kinds of transfer whose destination is known at push time and
 * whose body is streamed straight to it.  These are the bundles -
 * assets.zip, cheats.zip - that run to tens or hundreds of megabytes:
 * holding one in memory until the transfer completes is a large
 * contiguous allocation on top of everything the menu already has,
 * which on a console is what fails or starves the GPU allocator.  The
 * rest are small and keep the in-memory hand-off. */
static bool download_streams_to_disk(enum msg_hash_enums enum_idx)
{
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD:
      case MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_DOWNLOAD:
      case MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES:
      case MENU_ENUM_LABEL_CB_UPDATE_ASSETS:
      case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
      case MENU_ENUM_LABEL_CB_UPDATE_DATABASES:
      case MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS:
      case MENU_ENUM_LABEL_CB_UPDATE_CHEATS:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG:
      case MENU_ENUM_LABEL_CB_LAKKA_DOWNLOAD:
         return true;
      default:
         break;
   }
   return false;
}

#if defined(HAVE_COMPRESSION)
/* Online Updater bundles, whose files rarely change between updates */
static bool download_skips_unchanged(enum msg_hash_enums enum_idx)
{
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CB_UPDATE_ASSETS:
      case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
      case MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES:
      case MENU_ENUM_LABEL_CB_UPDATE_DATABASES:
      case MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS:
      case MENU_ENUM_LABEL_CB_UPDATE_CHEATS:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL:
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG:
         return true;
      default:
         break;
   }
   return false;
}
#endif

/* expects http_transfer_t*, file_transfer_t* */
void cb_generic_download(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   char output_path[PATH_MAX_LENGTH];
   char buf[PATH_MAX_LENGTH];
   char dir_buf[PATH_MAX_LENGTH];
#if defined(HAVE_COMPRESSION)
   bool extract               = true;
#endif
   const char *dir_path       = NULL;
   const char *subdir         = NULL;
   file_transfer_t *transf    = (file_transfer_t*)user_data;
   settings_t *settings       = config_get_ptr();
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   bool streamed              = transf && transf->sink_path;

   if (!data || !transf)
      goto finish;
   /* Streamed bodies arrive on disk and data->data stays NULL by
    * design; anything else has to have a body here. */
   if (!streamed && !data->data)
      goto finish;
#ifdef HAVE_ASSET_MOUNTS
   if (transf->keep_zip)
   {
      unsigned slot = transf->enum_idx == MENU_ENUM_LABEL_CB_UPDATE_ASSETS ? 0 : 1;
      uint8_t *body = (uint8_t*)data->data;
      if (data->status == 304 && !err)
         goto finish;
      if (err || data->status != 200)
      {
         err = "ZIP download failed.";
         goto finish;
      }
      data->data = NULL;
      if (!file_archive_install_take(slot, slot ? settings->paths.directory_autoconfig :
               settings->paths.directory_assets, slot ? FILE_PATH_AUTOCONFIG_ZIP :
               FILE_PATH_ASSETS_ZIP, body, data->len, transf->zip_source,
               net_http_header_value(data->headers, "ETag")))
         err = "Could not install ZIP archive.";
      else
         refresh_downloaded_bundle(transf->enum_idx);
      goto finish;
   }
#endif

   output_path[0] = '\0';

   if (streamed)
   {
      /* The push site removes the partial file unless the transfer
       * finished cleanly, so an error means there is nothing on disk. */
      if (err && *err)
         goto finish;

      if (data->status < 200 || data->status > 299)
      {
         err = "Download failed.";
         goto finish;
      }
   }

   /* The extraction parameters are read here, at completion, so a
    * setting changed during the transfer is honoured for the extract. */
   switch (transf->enum_idx)
   {
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD:
#if defined(HAVE_COMPRESSION)
         extract  = settings->bools.network_buildbot_auto_extract_archive;
#endif
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
         /* Extract autoconf profiles only for available drivers */
         {
            const char *subdir_options = config_get_joypad_driver_options();

            /* Add trailing "|" for extracting directories in
             * separate directories even with one driver.
             * See: 'file_decompressed_subdir()' */
            if (subdir_options && *subdir_options)
            {
               size_t __len = strlcpy(buf, subdir_options, sizeof(buf));
               strlcpy_lit(buf + __len, "|", sizeof(buf) - __len);
               subdir = buf;
            }
         }
         break;
      default:
         break;
   }

   if (streamed)
   {
      /* The archive is wherever it was streamed to; extract beside
       * it, so a destination changed mid-transfer cannot split the
       * archive from its contents. */
      strlcpy(output_path, transf->sink_path, sizeof(output_path));
      fill_pathname_basedir(dir_buf, output_path, sizeof(dir_buf));
      dir_path = dir_buf;
   }
   else
   {
      dir_path = download_dir_for_transfer(transf->enum_idx, settings,
            dir_buf, sizeof(dir_buf));

      if (!dir_path)
      {
         RARCH_WARN("[Download] No destination for transfer type '%s', bailing out.\n",
               msg_hash_to_str(transf->enum_idx));
         goto finish;
      }

      if (*dir_path)
         fill_pathname_join_special(output_path, dir_path,
               transf->path, sizeof(output_path));

      /* Make sure the directory exists
       * This function is horrible. It mutates the original path
       * so after operating we'll have to set the path to the intended
       * location again...
       */
      path_basedir_wrapper(output_path);

      if (path_dir_is_away(dir_path) || !path_mkdir(output_path))
      {
         err = msg_hash_to_str(MSG_FAILED_TO_CREATE_THE_DIRECTORY);
         goto finish;
      }

      if (*dir_path)
         fill_pathname_join_special(output_path, dir_path,
               transf->path, sizeof(output_path));

#ifdef HAVE_COMPRESSION
      if (path_is_compressed_file(output_path))
      {
         if (task_check_decompress(output_path))
         {
            err = msg_hash_to_str(MSG_DECOMPRESSION_ALREADY_IN_PROGRESS);
            goto finish;
         }
      }
#endif

      if (!filestream_write_file_staged(output_path, data->data, data->len))
      {
         err = "Write failed.";
         goto finish;
      }
   }

#if defined(HAVE_COMPRESSION)
   if (!extract)
      goto finish;

   if (path_is_compressed_file(output_path))
   {
      retro_task_t *decompress_task = NULL;

      /* Content from the Content Downloader is saved into a category
       * sub-directory. Make sure to extract it to the same directory.
       * (A streamed transfer already extracts beside the archive.) */
      if (     !streamed
            && transf->enum_idx == MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD)
      {
         fill_pathname_basedir(dir_buf, output_path, sizeof(dir_buf));
         dir_path = dir_buf;
      }

      decompress_task = (retro_task_t*)(
            download_skips_unchanged(transf->enum_idx)
            ? task_push_decompress_skip_unchanged
            : task_push_decompress)(
            output_path,
            dir_path,
            NULL,
            subdir,
            NULL,
            cb_decompressed,
            (void*)(uintptr_t)transf->enum_idx,
            NULL,
            false);

      if (!decompress_task)
      {
         err = msg_hash_to_str(MSG_DECOMPRESSION_FAILED);
         goto finish;
      }
#ifdef HAVE_GFX_WIDGETS
      /* Rebind before a delayed extraction can inherit expiration. */
      gfx_widgets_task_transfer(task, decompress_task);
#endif
   }
#endif

finish:
   if (err)
   {
      RARCH_ERR("[Updater] Download of \"%s\" failed: %s.\n",
            (transf ? transf->path : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN)), err);
   }
   else
   {
      RARCH_LOG("[Updater] Download \"%s\".\n",
            (transf ? transf->path : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN)));

      /* Content Downloader: Mark downloaded content label with a "[#]". */
      if (transf && transf->enum_idx == MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD)
      {
         struct menu_state *menu_st = menu_state_get_ptr();
         const char *menu_label = NULL;
         menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);

         if (string_is_equal(menu_label, MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_LIST_STR))
         {
            menu_list_t *menu_list     = menu_st->entries.list;
            menu_rows_t *selection_buf = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
            const char *filename       = path_basename(transf->path);

            if (selection_buf && filename && *filename)
            {
               size_t i;
               for (i = 0; i < selection_buf->size; i++)
               {
                  const char *entry_path = selection_buf->list[i].path;
                  if (entry_path && string_is_equal(entry_path, filename))
                  {
                     menu_rows_set_label_at_offset(selection_buf, i, "[#]");
                     break;
                  }
               }
            }
         }
      }

#ifdef HAVE_DISCORD
      if (transf && transf->enum_idx == MENU_ENUM_LABEL_CB_DISCORD_AVATAR)
         discord_avatar_set_ready(true);
#endif
   }

   if (transf)
      free(transf);
}

static int action_ok_download_generic(const char *path,
      const char *label, const char *menu_label,
      unsigned type, size_t idx, size_t entry_idx,
      enum msg_hash_enums enum_idx)
{
   char s[PATH_MAX_LENGTH];
   char s2[PATH_MAX_LENGTH];
   char s3[PATH_MAX_LENGTH];
   file_transfer_t *transf;
   const char *sink_path       = NULL;
   bool keep_zip               = false;
   /* The subdirectory where the file will be downloaded to. */
   const char *content_subdir   = NULL;
   bool suppress_msg            = false;
   retro_task_callback_t cb     = cb_generic_download;
   /* Most kinds fetch from '<assets>/frontend'; the ones that build
    * their own base clear this, so that base is only written once. */
   bool frontend_base           = true;
   settings_t *settings         = config_get_ptr();
   const char *network_buildbot_assets_url =
      settings->paths.network_buildbot_assets_url;
   const char *network_buildbot_url = settings->paths.network_buildbot_url;

   s3[0] = '\0';

   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD:
         {
            const char *end = strchr(menu_label, ';');
            frontend_base   = false;
            if (end)
               strlcpy(s, menu_label,
               MIN((size_t)(end - menu_label + 1), sizeof(s)));
            else
               strlcpy(s, menu_label, sizeof(s));
            /* Figure out the subdirectory from the given path, using the label. */
            content_subdir = path_basename(s);
         }
         break;
      case MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_DOWNLOAD:
         frontend_base = false;
         fill_pathname_join_special(s,
               network_buildbot_assets_url,
               "system", sizeof(s));
         break;
      case MENU_ENUM_LABEL_CB_LAKKA_DOWNLOAD:
#ifdef HAVE_LAKKA
         /* TODO unhardcode this path*/
         frontend_base = false;
         fill_pathname_join_special(s, FILE_PATH_LAKKA_URL,
               LAKKA_PROJECT, sizeof(s));
#endif
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_ASSETS:
         path = FILE_PATH_ASSETS_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES:
         path = FILE_PATH_AUTOCONFIG_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES:
         path = FILE_PATH_CORE_INFO_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_CHEATS:
         path = FILE_PATH_CHEATS_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS:
         path = FILE_PATH_OVERLAYS_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_DATABASES:
         path = FILE_PATH_DATABASE_RDB_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL:
         path = FILE_PATH_SHADERS_GLSL_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG:
         path = FILE_PATH_SHADERS_SLANG_ZIP;
         break;
      case MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG:
         path = FILE_PATH_SHADERS_CG_ZIP;
         break;
      default:
         frontend_base = false;
         strlcpy(s, network_buildbot_url, sizeof(s));
         break;
   }

   if (frontend_base)
      fill_pathname_join_special(s, network_buildbot_assets_url,
            "frontend", sizeof(s));

   fill_pathname_join_special(s2, s, path, sizeof(s2));

   if (string_is_equal(path, s))
      net_http_urlencode_full(s3, s, sizeof(s3));
   else
      net_http_urlencode_full(s3, s2, sizeof(s3));

   /* The encoded URL is in s3. Reuse s2 for the local name before
    * reusing s, which may still contain content_subdir. */
   if (content_subdir && *content_subdir)
      fill_pathname_join_special(s2, content_subdir, path, sizeof(s2));
   else
      strlcpy(s2, path, sizeof(s2));

   /* Bundles go straight to disk as they arrive.  The destination is
    * resolved now rather than at completion; the extraction settings
    * still are (see cb_generic_download). */
#ifdef HAVE_ASSET_MOUNTS
   keep_zip = settings->bools.keep_assets_in_zip &&
         (enum_idx == MENU_ENUM_LABEL_CB_UPDATE_ASSETS ||
          enum_idx == MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES);
   /* Switching off before restart still leaves a live mapping. Neither
    * the streaming sink nor its buffered fallback may truncate it. */
   if (!keep_zip)
   {
      if (enum_idx == MENU_ENUM_LABEL_CB_UPDATE_ASSETS && file_archive_mounted(0))
         strlcpy_lit(s2, "assets-extract.zip", sizeof(s2));
      if (enum_idx == MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES && file_archive_mounted(1))
         strlcpy_lit(s2, "autoconfig-extract.zip", sizeof(s2));
   }
#endif
   if (download_streams_to_disk(enum_idx) && !keep_zip)
   {
      const char *dir_path = download_dir_for_transfer(enum_idx,
            settings, s, sizeof(s));
      if (dir_path && *dir_path)
      {
         fill_pathname_join_special(s, dir_path, s2, sizeof(s));
         sink_path = s;
      }
   }

   if (!(transf = file_transfer_new(s2, sink_path)))
      return 0;
   transf->enum_idx = enum_idx;
   transf->keep_zip = keep_zip;
#if defined(HAVE_ASSET_MOUNTS) && !defined(__EMSCRIPTEN__)
   if (transf->keep_zip)
   {
      char tag[128];
      unsigned slot = enum_idx == MENU_ENUM_LABEL_CB_UPDATE_ASSETS ? 0 : 1;
      transf->zip_source = encoding_crc32(0, (const uint8_t*)s3, strlen(s3));
      if (file_archive_validator(slot, slot ? settings->paths.directory_autoconfig :
               settings->paths.directory_assets, path, transf->zip_source, tag, sizeof(tag)))
      {
         if (!task_push_http_zip_update(s3, suppress_msg, slot, tag, cb, transf))
            free(transf);
         return 0;
      }
   }
#endif
   if (transf->sink_path)
   {
      size_t _len;

      /* The sink truncates its file when the task is pushed, so
       * an archive still being extracted must not be the target. */
#ifdef HAVE_COMPRESSION
      if (     path_is_compressed_file(transf->sink_path)
            && task_check_decompress(transf->sink_path))
      {
         free(transf);
         return 0;
      }
#endif

      strlcpy(s2, transf->sink_path, sizeof(s2));
      path_basedir_wrapper(s2);

      if (!path_dir_is_away(s2) && path_mkdir(s2))
      {
         _len = strlcpy(s2, msg_hash_to_str(MSG_DOWNLOADING), sizeof(s2));
         _len += strlcpy(s2 + _len, ": ", sizeof(s2) - _len);
         strlcpy(s2 + _len, transf->path, sizeof(s2) - _len);

         if (task_push_http_download_file(s3, transf->sink_path,
                  suppress_msg, s2, cb, transf))
            return 0;
      }

      /* Could not stream; fall back to the in-memory transfer. */
      transf->sink_path = NULL;
   }

   if (!task_push_http_transfer_file(s3, suppress_msg,
            msg_hash_to_str(enum_idx), cb, transf))
      free(transf);
   return 0;
}

static int action_ok_core_content_download(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_path   = NULL;
   const char *menu_label  = NULL;
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;

   menu_entries_get_last_stack(&menu_path, &menu_label,
         NULL, &enum_idx, NULL);

   return action_ok_download_generic(path, label,
         menu_path, type, idx, entry_idx,
         MENU_ENUM_LABEL_CB_CORE_CONTENT_DOWNLOAD);
}

static int action_ok_core_updater_download(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_updater_list_t *core_list    = core_updater_list_get_cached();
   settings_t          *settings     = config_get_ptr();
   bool auto_backup                  = settings->bools.core_updater_auto_backup;
   unsigned auto_backup_history_size = settings->uints.core_updater_auto_backup_history_size;
   const char *path_dir_libretro     = settings->paths.directory_libretro;
   const char *path_dir_core_assets  = settings->paths.directory_core_assets;

   if (!core_list)
      return -1;

#if defined(ANDROID)
   /* Play Store builds install cores via
    * the play feature delivery interface */
   if (play_feature_delivery_enabled())
      task_push_play_feature_delivery_core_install(
            core_list, path, false);
   else
#endif
      task_push_core_updater_download(
            core_list, path, 0, false,
            auto_backup, (size_t)auto_backup_history_size,
            path_dir_libretro, path_dir_core_assets);

   return 0;
}

static int action_ok_update_installed_cores(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t          *settings     = config_get_ptr();
   bool auto_backup                  = settings->bools.core_updater_auto_backup;
   unsigned auto_backup_history_size = settings->uints.core_updater_auto_backup_history_size;
   const char *path_dir_libretro     = settings->paths.directory_libretro;
   const char *path_dir_core_assets  = settings->paths.directory_core_assets;

   /* Ensure networking is initialised */
   generic_action_ok_command(CMD_EVENT_NETWORK_INIT);

   /* Push update task */
   task_push_update_installed_cores(
         auto_backup, auto_backup_history_size,
         path_dir_libretro, path_dir_core_assets);

   return 0;
}

#if defined(ANDROID)
static int action_ok_switch_installed_cores_pfd(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t          *settings     = config_get_ptr();
   const char *path_dir_libretro     = settings->paths.directory_libretro;
   const char *path_libretro_info    = settings->paths.path_libretro_info;

   /* Ensure networking is initialised */
   generic_action_ok_command(CMD_EVENT_NETWORK_INIT);

   /* Push core switch/update task */
   task_push_play_feature_delivery_switch_installed_cores(
         path_dir_libretro, path_libretro_info);

   return 0;
}
#endif
#endif

static int action_ok_sideload_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_path    = NULL;
   bool core_loaded         = false;
   bool pushed;
   menu_handle_t *menu      = menu_state_get_ptr()->driver_data;
   settings_t *settings     = config_get_ptr();
   const char *dir_libretro = settings->paths.directory_libretro;

   if ((!path || !*path) || !menu)
      return -1;

   /* Get path of source (core 'backup') file */
   menu_entries_get_last_stack(
         &menu_path, NULL, NULL, NULL, NULL);

   if (menu_path && *menu_path)
   {
      char backup_path[PATH_MAX_LENGTH];
      fill_pathname_join_special(
            backup_path, menu_path, path, sizeof(backup_path));
      pushed = task_push_core_restore(backup_path, dir_libretro,
            &core_loaded, false, NULL);
   }
   else
      pushed = task_push_core_restore(path, dir_libretro, &core_loaded,
            false, NULL);

   /* Flush stack
    * > Since the 'sideload core' option is present
    *   in several locations, can't flush to a predefined
    *   level - just go to the top
    * > Only for a sideload that started: one refused leaves the
    *   user where they were, with the reason on screen */
   if (pushed)
      menu_entries_flush_stack(NULL, 0);

   return 0;
}

#ifdef HAVE_NETWORKING
/* An Online Updater bundle (assets, autoconfig, core info, databases,
 * overlays...) by its CB enum, for callers outside a menu entry */
int action_ok_download_bundle(enum msg_hash_enums enum_idx)
{
   return action_ok_download_generic("", "", NULL, 0, 0, 0, enum_idx);
}

DEFAULT_ACTION_OK_DOWNLOAD(action_ok_core_system_files_download, MENU_ENUM_LABEL_CB_CORE_SYSTEM_FILES_DOWNLOAD)
#ifdef HAVE_LAKKA
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_lakka_download, MENU_ENUM_LABEL_CB_LAKKA_DOWNLOAD)
#endif
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_assets, MENU_ENUM_LABEL_CB_UPDATE_ASSETS)
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_core_info_files, MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES)
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_overlays, MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_shaders_cg, MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG)
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_shaders_glsl, MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL)
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_shaders_slang, MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG)
#endif
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_databases, MENU_ENUM_LABEL_CB_UPDATE_DATABASES)
#ifdef HAVE_CHEATS
#ifdef HAVE_NETWORKING
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_cheats, MENU_ENUM_LABEL_CB_UPDATE_CHEATS)
#endif
#endif
DEFAULT_ACTION_OK_DOWNLOAD(action_ok_update_autoconfig_profiles, MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES)
#endif

static int action_ok_game_specific_core_options_create(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st       = menu_state_get_ptr();
   core_options_create_override(true);
   /* Refresh menu */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_folder_specific_core_options_create(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st       = menu_state_get_ptr();
   core_options_create_override(false);
   /* Refresh menu */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_game_specific_core_options_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st       = menu_state_get_ptr();
   core_options_remove_override(true);
   /* Refresh menu */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_folder_specific_core_options_remove(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st       = menu_state_get_ptr();
   core_options_remove_override(false);
   /* Refresh menu */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_core_options_reset(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_options_reset(label);
   return 0;
}

static int action_ok_core_options_flush(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_options_flush();
   return 0;
}

#if defined(_MSC_VER) && _MSC_VER == 1400
/* VC8's optimizer crashes on this function in Griffin builds. */
#pragma optimize("", off)
#endif
static int action_ok_dialog_init(struct menu_state *menu_st)
{
   menu_displaylist_info_t info;
   menu_list_t *menu_list        = menu_st->entries.list;
   menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);
   size_t selection              = menu_st->selection_ptr;
   settings_t *settings          = config_get_ptr();
#ifdef HAVE_AUDIOMIXER
   bool audio_enable_menu        = settings->bools.audio_enable_menu;
   bool audio_enable_menu_notice = settings->bools.audio_enable_menu_notice;
#endif

   menu_displaylist_info_init(&info);

   info.list                    = menu_stack;
   info.directory_ptr           = selection;
   info.enum_idx                = MENU_ENUM_LABEL_INFO_SCREEN;
   info.label                   = strdup(MENU_ENUM_LABEL_INFO_SCREEN_STR);

   if (!menu_displaylist_ctl(DISPLAYLIST_HELP, &info, settings))
      goto error;

#ifdef HAVE_AUDIOMIXER
   if (audio_enable_menu && audio_enable_menu_notice)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_NOTICE);
#endif

   if (!menu_displaylist_process(&info))
      goto error;

   menu_displaylist_info_free(&info);
   return 0;

error:
   menu_displaylist_info_free(&info);
   /* Never shown, it can't take a later OK */
   menu_dialog_confirm_clear(menu_st);
   return -1;
}

#if defined(_MSC_VER) && _MSC_VER == 1400
#pragma optimize("", on)
#endif

int menu_confirm_port_reset(unsigned port)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_dialog_confirm_set(menu_st, MSG_CONFIRM_PORT_RESET, MENU_CONFIRM_PORT_RESET);
   menu_st->dialog_st.reset_port = port;
   menu_st->dialog_st.button_highlight = 0;
   return action_ok_dialog_init(menu_st);
}

#ifdef HAVE_RQR
int menu_profile_qr_confirm(const char *text)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_dialog_confirm_set(st, MSG_PROFILE_QR_CONFIRM, MENU_CONFIRM_QR_PROFILE);
   st->dialog_st.confirm_text = text;
   st->dialog_st.button_highlight = 0;
   return action_ok_dialog_init(st);
}

static int action_ok_profile_qr(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_profile_qr_open(type, (unsigned)entry_idx);
   return 0;
}
#endif

int action_delete_savestate(const char *path, const char *label, unsigned type, size_t idx)
{
   /* The dialog borrows this text until it closes. */
   static char prompt[MENU_LABEL_MAX_LENGTH];
   static char target[PATH_MAX_LENGTH];
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *action = msg_hash_to_str(MSG_CONFIRM_DELETE_STATE);
   int current = config_get_ptr()->ints.state_slot;
   bool dropdown;
   int slot = menu_savestate_row_slot(menu_st->selection_ptr, current, &dropdown);
   char number[16];

   /* Match command_event_delete_state even outside the slot picker. */
   if (!dropdown)
      slot = current;
   /* Only probe on an explicit delete request. A preview is optional
    * and the file may have changed since the picker was populated. */
   if (!runloop_savestate_name_slot_path(target, sizeof(target),
            runloop_state_get_ptr()->name.savestate, slot) || !path_is_valid(target))
   {
      /* An external removal can leave a cached date and Delete
       * action visible. Leave already empty slots alone. */
      if (runloop_state_slot_mtime(runloop_state_get_ptr()->name.savestate, slot))
      {
         runloop_savestate_files_changed();
         command_event_refresh_savestate_thumbnail();
      }
      return 0;
   }
   if (slot >= 0)
      snprintf(number, sizeof(number), "#%d", slot);
   if (action == msg_hash_to_str_us(MSG_CONFIRM_DELETE_STATE))
      action = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DELETE);
   snprintf(prompt, sizeof(prompt), "%s\n%s %s", action,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STATE_SLOT),
         slot < 0 ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO) : number);
   menu_dialog_confirm_set(menu_st, MSG_CONFIRM_DELETE_STATE, CMD_EVENT_DELETE_STATE);
   menu_st->dialog_st.delete_state_path = target;
   menu_st->dialog_st.confirm_text = prompt;
   return action_ok_dialog_init(menu_st);
}

int action_ok_quit(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   if (settings->bools.menu_show_confirm && settings->bools.confirm_quit)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_dialog_confirm_set(menu_st, MSG_PIX16_QUIT_CONFIRM, CMD_EVENT_QUIT);
      return action_ok_dialog_init(menu_st);
   }
   return generic_action_ok_command(CMD_EVENT_QUIT);
}

int action_ok_restart_content(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   if (settings->bools.menu_show_confirm && settings->bools.confirm_reset)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_dialog_confirm_set(menu_st, MSG_PRESS_AGAIN_TO_RESET, CMD_EVENT_RESET);
      return action_ok_dialog_init(menu_st);
   }
   return generic_action_ok_command(CMD_EVENT_RESET);
}

int action_ok_close_content(const char *path, const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings       = config_get_ptr();

   if (settings->bools.menu_show_confirm && settings->bools.confirm_close)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_dialog_confirm_set(menu_st, MSG_PRESS_AGAIN_TO_CLOSE_CONTENT, CMD_EVENT_CLOSE_CONTENT);
      return action_ok_dialog_init(menu_st);
   }
   return generic_action_ok_command(CMD_EVENT_CLOSE_CONTENT);
}

#ifdef HAVE_CORE_SIGNATURES
int action_ok_core_signature_check(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *msg;
   switch (core_trust_runtime_toggle_checks())
   {
      /* Always asks, whatever menu_show_confirm says */
      case CORE_TRUST_TOGGLE_CONFIRM_OFF:
         menu_dialog_confirm_set(menu_st,
               MSG_CORE_SIGNATURE_CHECK_OFF_CONFIRM,
               CMD_EVENT_CORE_SIGNATURE_CHECK_OFF);
         return action_ok_dialog_init(menu_st);
      case CORE_TRUST_TOGGLE_READ_ONLY:
         msg = msg_hash_to_str(core_trust_runtime_newer()
               ? MSG_CORE_TRUST_NEWER
               : MSG_CORE_TRUST_READ_ONLY);
         runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         break;
      default:
         break;
   }
   return 0;
}
#endif

STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_cheat_apply_changes,      CMD_EVENT_CHEATS_APPLY)
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_save_new_config,          CMD_EVENT_MENU_SAVE_CONFIG)
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_save_main_config,         CMD_EVENT_MENU_SAVE_MAIN_CONFIG)
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_resume_content,           CMD_EVENT_RESUME)
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_screenshot,               CMD_EVENT_TAKE_SCREENSHOT)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_shader_apply_changes,     CMD_EVENT_SHADERS_APPLY_CHANGES)
#endif
STATIC_DEFAULT_ACTION_OK_CMD_FUNC(action_ok_show_wimp,                CMD_EVENT_UI_COMPANION_TOGGLE)

static int action_ok_set_core_association(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   /* TODO/FIXME - menu->rpl_entry_selection_ptr - find
    * a way so that we can remove this temporary state
    * required for playlist entry write */
   return generic_action_ok_displaylist_push(
         path, NULL,
         NULL, menu->rpl_entry_selection_ptr,
         idx, entry_idx,
         ACTION_OK_DL_DEFERRED_CORE_LIST_SET);
}

static int action_ok_reset_core_association(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t playlist_index;
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   playlist_index = (size_t)menu->rpl_entry_selection_ptr;

   if (!command_event(CMD_EVENT_RESET_CORE_ASSOCIATION,
            (void *)&playlist_index))
      return -1;
   return 0;
}

/* Shared by the quick menu's favorites and playlist actions. */
static int action_ok_add_running_content(enum event_command event,
      const char *destination)
{
   const char *content_path = path_get(RARCH_PATH_CONTENT);
   int ret = 0;

   /* Error checking
    * > If content path is empty, cannot do anything... */
   if (content_path && *content_path)
   {
      struct playlist_entry incoming = {0};
      struct command_playlist_add add;
      char core_name[NAME_MAX_LENGTH];
      char content_label[NAME_MAX_LENGTH];
      char core_path[PATH_MAX_LENGTH];
      runloop_state_t *runloop_st       = runloop_state_get_ptr();
      struct retro_system_info *sysinfo = &runloop_st->system.info;
      const char *crc32                 = NULL;
      const char *db_name               = NULL;

      core_path[0]     = '\0';
      core_name[0]     = '\0';

      /* Determine playlist parameters */

      /* > content_label */
      if (*runloop_st->name.label)
         strlcpy(content_label, runloop_st->name.label,
               sizeof(content_label));
      else
         content_label[0] = '\0';

      /* Label is empty - use file name instead */
      if (!*content_label)
         fill_pathname(content_label,
               path_basename(content_path), "",
               sizeof(content_label));

      /* > core_path + core_name */
      if (sysinfo)
      {
         const char *a = path_get(RARCH_PATH_CORE);
         if (a && *a)
         {
            core_info_t *core_info = NULL;

            /* >> core_path */
            strlcpy(core_path, a, sizeof(core_path));
            /* >> core_name
             * (always use display name, if available) */
            if (core_info_find(core_path, &core_info))
               if (core_info->display_name && *core_info->display_name)
                  strlcpy(core_name, core_info->display_name,
                        sizeof(core_name));
         }

         /* >> core_name (continued) */
         if (      !*core_name
               && (sysinfo->library_name && *sysinfo->library_name))
            strlcpy(core_name, sysinfo->library_name, sizeof(core_name));
      }

      if (!*core_path || !*core_name)
      {
         strlcpy(core_path, FILE_PATH_DETECT, sizeof(core_path));
         strlcpy(core_name, FILE_PATH_DETECT, sizeof(core_name));
      }

      /* > crc32 + db_name */
      {
         menu_handle_t *menu = menu_state_get_ptr()->driver_data;
         if (menu)
         {
            playlist_t *playlist_curr = playlist_get_cached();

            if (playlist_index_is_valid(playlist_curr,
                     menu->rpl_entry_selection_ptr,
                     content_path, core_path))
            {
               playlist_get_crc32(playlist_curr,
                     menu->rpl_entry_selection_ptr, &crc32);
               playlist_get_db_name(playlist_curr,
                     menu->rpl_entry_selection_ptr, &db_name);
            }
         }
      }

      incoming.path      = (char*)content_path;
      incoming.label     = content_label;
      incoming.core_path = core_path;
      incoming.core_name = core_name;
      incoming.crc32     = (char*)crc32;
      incoming.db_name   = (char*)db_name;

      add.entry         = &incoming;
      add.playlist_path = destination;
      if (!command_event(event, &add))
         ret = -1;
   }

   return ret;
}

static int action_ok_add_to_favorites(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_add_running_content(CMD_EVENT_ADD_TO_FAVORITES, NULL);
}

/* This function is called when selecting 'add to playlist'
 * while viewing the quick menu (i.e. content is running) */
static int action_ok_add_entry_to_playlist_quickmenu(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_add_running_content(CMD_EVENT_ADD_TO_PLAYLIST, label);
}

/* Shared by the selected playlist entry's favorites and playlist actions. */
static int action_ok_add_selected_content(enum event_command event,
      const char *destination)
{
   playlist_t *playlist_curr           = playlist_get_cached();
   const struct playlist_entry *entry  = NULL;
   menu_handle_t *menu                 = menu_state_get_ptr()->driver_data;
   int ret                             = 0;

   if (!playlist_curr)
      return 0;
   if (!menu)
      return -1;
   if (event == CMD_EVENT_ADD_TO_PLAYLIST && !destination)
      return 0;

   /* Read current playlist parameters */
   playlist_get_index(playlist_curr, menu->rpl_entry_selection_ptr, &entry);

   /* Error checking
    * > If content path is empty, cannot do anything... */
   if (entry->path && *entry->path)
   {
      struct playlist_entry incoming = {0};
      struct command_playlist_add add;
      char fallback_content_label[PATH_MAX_LENGTH];
      char core_display_name[NAME_MAX_LENGTH];
      char core_name[NAME_MAX_LENGTH];
      char core_path[PATH_MAX_LENGTH];

      core_display_name[0] = '\0';
      core_path[0]         = '\0';
      core_name[0]         = '\0';

      /* > content_path */
      incoming.path = entry->path;

      /* > content_label */
      if (entry->label && *entry->label)
         incoming.label = entry->label;
      else
      {
         /* Label is empty - use file name instead */
         fallback_content_label[0] = '\0';
         fill_pathname(fallback_content_label,
               path_basename(entry->path), "",
               sizeof(fallback_content_label));
         incoming.label = fallback_content_label;
      }

      /* Replace "DETECT" with default_core_path + name if available */
      if (     (entry->core_path && *entry->core_path)
            && (entry->core_name && *entry->core_name))
      {
         if (     string_is_equal(entry->core_path, FILE_PATH_DETECT)
               && string_is_equal(entry->core_name, FILE_PATH_DETECT))
         {
            const char *default_core_path = playlist_get_default_core_path(playlist_curr);
            const char *default_core_name = playlist_get_default_core_name(playlist_curr);

            if (     (default_core_path && *default_core_path)
                  && (default_core_name && *default_core_name))
            {
               strlcpy(core_path, default_core_path, sizeof(core_path));
               strlcpy(core_name, default_core_name, sizeof(core_name));
            }
         }
         else
         {
            strlcpy(core_path, entry->core_path, sizeof(core_path));
            strlcpy(core_name, entry->core_name, sizeof(core_name));
         }
      }

      /* > core_path + core_name */
      if (*core_path && *core_name)
      {
         core_info_t *core_info = NULL;

         /* >> core_path */
         incoming.core_path = core_path;

         /* >> core_name
          * (always use display name, if available) */
         if (core_info_find(core_path, &core_info))
            if (core_info->display_name && *core_info->display_name)
               strlcpy(core_display_name, core_info->display_name, sizeof(core_display_name));

         if (*core_display_name)
            incoming.core_name = core_display_name;
         else
            incoming.core_name = core_name;
      }
      else
      {
         incoming.core_path = (char*)FILE_PATH_DETECT;
         incoming.core_name = (char*)FILE_PATH_DETECT;
      }

      incoming.crc32   = entry->crc32;
      incoming.db_name = entry->db_name;

      add.entry         = &incoming;
      add.playlist_path = destination;
      if (!command_event(event, &add))
         ret = -1;
   }

   return ret;
}

static int action_ok_add_entry_to_playlist(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_add_selected_content(CMD_EVENT_ADD_TO_PLAYLIST, label);
}

static void action_input_add_entry_to_new_playlist(void *userdata, const char *line)
{
   char path[PATH_MAX_LENGTH];
   settings_t *settings       = config_get_ptr();
   size_t _len                = 0;

   menu_input_dialog_end();

   if (!line)
      return;

   /* Create path for new file */
   _len = fill_pathname_join_special(path, settings->paths.directory_playlist, line, sizeof(path));
   strlcpy_lit(path + _len, ".lpl",  sizeof(path) - _len);
   action_ok_add_entry_to_playlist(NULL, path, 0, 0, 0);
}

static void action_input_add_entry_to_new_playlist_quickmenu(void *userdata, const char *line)
{
   char path[PATH_MAX_LENGTH];
   settings_t *settings       = config_get_ptr();
   size_t _len                = 0;

   menu_input_dialog_end();

   if (!line)
      return;

   /* Create path for new file */
   _len = fill_pathname_join_special(path, settings->paths.directory_playlist, line, sizeof(path));
   strlcpy_lit(path + _len, ".lpl",  sizeof(path) - _len);
   action_ok_add_entry_to_playlist_quickmenu(NULL, path, 0, 0, 0);
}

static int action_ok_add_entry_to_new_playlist(const char *path,
   const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t line = {0};
   line.label                 = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CREATE_NEW_PLAYLIST);
   line.label_setting         = NULL;
   line.type                  = 0;
   line.idx                   = 0;
   line.text_type             = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb                    = (string_is_equal(label, (char*)MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST_STR) ?
                                      action_input_add_entry_to_new_playlist :
                                      action_input_add_entry_to_new_playlist_quickmenu);
   menu_input_dialog_start(&line);

   return 0;
}

/* This function is called when selecting 'add to favorites'
 * while viewing a playlist entry */
static int action_ok_add_to_favorites_playlist(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_add_selected_content(CMD_EVENT_ADD_TO_FAVORITES, NULL);
}

static int action_ok_delete_entry(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   size_t new_selection_ptr;
   char *conf_path           = NULL;
   char *def_conf_path       = NULL;
   char *def_conf_music_path = NULL;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
   char *def_conf_video_path = NULL;
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   char *def_conf_img_path   = NULL;
#endif
   char *def_conf_fav_path   = NULL;
   playlist_t *playlist      = playlist_get_cached();
   struct menu_state *menu_st= menu_state_get_ptr();
   menu_handle_t *menu       = menu_st->driver_data;

   if (!menu)
      return -1;

   conf_path                 = playlist_get_conf_path(playlist);
   def_conf_path             = playlist_get_conf_path(g_defaults.content_history);
   def_conf_music_path       = playlist_get_conf_path(g_defaults.music_history);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
   def_conf_video_path       = playlist_get_conf_path(g_defaults.video_history);
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   def_conf_img_path         = playlist_get_conf_path(g_defaults.image_history);
#endif
   def_conf_fav_path         = playlist_get_conf_path(g_defaults.content_favorites);

   if (string_is_equal(conf_path, def_conf_path))
      playlist               = g_defaults.content_history;
   else if (string_is_equal(conf_path, def_conf_music_path))
      playlist               = g_defaults.music_history;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
   else if (string_is_equal(conf_path, def_conf_video_path))
      playlist               = g_defaults.video_history;
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   else if (string_is_equal(conf_path, def_conf_img_path))
      playlist               = g_defaults.image_history;
#endif
   else if (string_is_equal(conf_path, def_conf_fav_path))
      playlist               = g_defaults.content_favorites;

   if (playlist)
   {
      playlist_delete_index(playlist, menu->rpl_entry_selection_ptr);
      menu_playlist_write(playlist);
#if TARGET_OS_TV
      update_topshelf();
#endif
   }

   new_selection_ptr      = menu_st->selection_ptr;
   menu_entries_pop_stack(&new_selection_ptr, 0, 1);
   menu_st->selection_ptr = new_selection_ptr;

   /* Thumbnail must be refreshed */
   if (menu_st->driver_ctx && menu_st->driver_ctx->refresh_thumbnail_image)
      menu_st->driver_ctx->refresh_thumbnail_image(
            menu_st->userdata, (unsigned)new_selection_ptr, MENU_THUMBNAIL_REFRESH_CONTENT);

   return 0;
}

STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_cdrom_info_list, ACTION_OK_DL_CDROM_INFO_DETAIL_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_core_restore_backup_list, ACTION_OK_DL_CORE_RESTORE_BACKUP_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_core_delete_backup_list, ACTION_OK_DL_CORE_DELETE_BACKUP_LIST)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_shader_preset_manager, ACTION_OK_DL_SHADER_PRESET_MANAGER_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_shader_parameters, ACTION_OK_DL_SHADER_PARAMETERS)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_parent_directory_push, ACTION_OK_DL_PARENT_DIRECTORY_PUSH)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_directory_push, ACTION_OK_DL_DIRECTORY_PUSH)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_database_manager_list, ACTION_OK_DL_DATABASE_MANAGER_LIST)
#ifdef HAVE_BLUETOOTH
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_bluetooth_list, ACTION_OK_DL_BLUETOOTH_SETTINGS_LIST)
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_wifi_list, ACTION_OK_DL_WIFI_SETTINGS_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_wifi_networks_list, ACTION_OK_DL_WIFI_NETWORKS_LIST)
#endif
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_compressed_archive_push, ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_compressed_archive_push_detect_core, ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH_DETECT_CORE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_cheat, ACTION_OK_DL_CHEAT_DETAILS_SETTINGS_LIST)
#ifdef _3DS
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_menu_bottom_list, ACTION_OK_DL_MENU_BOTTOM_SETTINGS_LIST)
#endif
#ifdef HAVE_LAKKA_SWITCH
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_lakka_switch_options, ACTION_OK_DL_LAKKA_SWITCH_OPTIONS_LIST)

/* Left/Right cycles the payload selection; OK does nothing. */
static int action_ok_reboot_payload(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return 0;
}
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_rdb_entry, ACTION_OK_DL_RDB_ENTRY)
#ifdef HAVE_AUDIOMIXER
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_mixer_stream_actions, ACTION_OK_DL_MIXER_STREAM_SETTINGS_LIST)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_cheat_file, ACTION_OK_DL_CHEAT_FILE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_cheat_file_append, ACTION_OK_DL_CHEAT_FILE_APPEND)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_playlist_collection, ACTION_OK_DL_PLAYLIST_COLLECTION)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_disk_image_append_list, ACTION_OK_DL_DISK_IMAGE_APPEND_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_subsystem_add_list, ACTION_OK_DL_SUBSYSTEM_ADD_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_session_add_rom_list, ACTION_OK_DL_SESSION_ADD_ROM)

static int action_ok_session_core_select(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (!path || !*path)
      return -1;

   menu_session_setup_set_core(path, NULL);
   filebrowser_clear_type();
   menu_entries_flush_stack(MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR, 0);
   return 0;
}

static int action_ok_session_clear(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_session_setup_clear_roms();
   if (menu_st->selection_ptr > CORE_SESSION_MAX)
      menu_st->selection_ptr = 0;
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static void action_ok_session_start_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   (void)task;
   (void)task_data;

   if (!error && (uintptr_t)user_data == menu_session_setup_get_revision())
      menu_session_setup_clear_roms();
}

static int action_ok_session_start(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   content_ctx_info_t content_info;
   const char *packed_roms[CORE_SESSION_MAX];
   const char *core_path = menu_session_setup_get_core_path();
   unsigned count;

   if (menu_session_setup_core_check_pending())
      return 0;

   if (!core_path || !*core_path)
   {
      const char *msg = msg_hash_to_str(MSG_SESSION_NO_CORE);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return 0;
   }

   memset(&content_info, 0, sizeof(content_info));
   count = menu_session_setup_pack_roms(packed_roms, CORE_SESSION_MAX);
   filebrowser_clear_type();

   task_push_load_session_with_core(core_path, packed_roms, count,
         &content_info, action_ok_session_start_cb,
         (void*)menu_session_setup_get_revision());

   return 0;
}

static int action_ok_session_start_with_content(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist_curr          = playlist_get_cached();
   const struct playlist_entry *entry = NULL;
   const char *core_path              = NULL;
   menu_handle_t *menu                = menu_state_get_ptr()->driver_data;

   if (!menu || !playlist_curr)
      return -1;

   playlist_get_index(playlist_curr, menu->rpl_entry_selection_ptr, &entry);
   if (!entry || !entry->path || !*entry->path)
      return -1;

   core_path = entry->core_path;
   if (!core_path || !*core_path || string_is_equal(core_path, FILE_PATH_DETECT))
   {
      const char *default_core = playlist_get_default_core_path(playlist_curr);
      if (     default_core && *default_core
            && !string_is_equal(default_core, FILE_PATH_DETECT))
         core_path = default_core;
   }

   if (!menu_session_setup_seed_from_playlist(entry->path, core_path))
      return -1;

   return generic_action_ok_displaylist_push(path, NULL, label, type,
         idx, entry_idx, ACTION_OK_DL_SESSION_SETUP);
}
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_record_configfile, ACTION_OK_DL_RECORD_CONFIGFILE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_stream_configfile, ACTION_OK_DL_STREAM_CONFIGFILE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_remap_file, ACTION_OK_DL_REMAP_FILE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_override_file, ACTION_OK_DL_OVERRIDE_FILE)
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_shader_preset, ACTION_OK_DL_SHADER_PRESET)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_shader_preset_prepend, ACTION_OK_DL_SHADER_PRESET_PREPEND)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_shader_preset_append, ACTION_OK_DL_SHADER_PRESET_APPEND)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_generic_list, ACTION_OK_DL_GENERIC)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_audio_dsp_plugin, ACTION_OK_DL_AUDIO_DSP_PLUGIN)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_video_filter, ACTION_OK_DL_VIDEO_FILTER)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_overlay_preset, ACTION_OK_DL_OVERLAY_PRESET)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_osk_overlay_preset, ACTION_OK_DL_OSK_OVERLAY_PRESET)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_rpl_entry, ACTION_OK_DL_RPL_ENTRY)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_open_archive, ACTION_OK_DL_OPEN_ARCHIVE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_open_archive_detect_core, ACTION_OK_DL_OPEN_ARCHIVE_DETECT_CORE)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_file_load_music, ACTION_OK_DL_MUSIC)
#ifdef HAVE_MICROPHONE
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_microphone_settings_list, ACTION_OK_DL_MICROPHONE_SETTINGS_LIST)
#endif
#ifdef HAVE_AUDIOMIXER
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_audio_mixer_settings_list, ACTION_OK_DL_AUDIO_MIXER_SETTINGS_LIST)
#endif
#ifdef HAVE_SMBCLIENT
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_smb_client_settings_list, ACTION_OK_DL_SMB_CLIENT_SETTINGS_LIST)
#endif
#ifdef HAVE_NFSCLIENT
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_nfs_client_settings_list, ACTION_OK_DL_NFS_CLIENT_SETTINGS_LIST)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_user_binds_list, ACTION_OK_DL_USER_BINDS_LIST)
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_video_screen_settings_list, ACTION_OK_DL_VIDEO_SCREEN_SETTINGS_LIST)
#endif
#ifdef HAVE_VIDEO_WINDOWS
/* The page follows the display the row was built for, by the key in its
 * alt; a row whose display has gone builds the list again instead */
static int action_ok_push_video_hdr_display_settings_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = menu_list
         ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   const char *key            = (selection_buf && idx < selection_buf->size)
         ? selection_buf->list[idx].alt : NULL;
   if (!menu_setting_video_hdr_display_open(key))
   {
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE;
      return 0;
   }
   return generic_action_ok_displaylist_push(
         menu_setting_video_hdr_display_key(), NULL, label, type, idx,
         entry_idx, ACTION_OK_DL_VIDEO_HDR_DISPLAY_SETTINGS_LIST);
}

/* The same for Game Screens' row of a display and its layout page */
static int action_ok_push_video_layout_display_settings_list(
      const char *path, const char *label, unsigned type, size_t idx,
      size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = menu_list
         ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   const char *key            = (selection_buf && idx < selection_buf->size)
         ? selection_buf->list[idx].alt : NULL;
   if (!menu_setting_video_layout_display_open(key))
   {
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE;
      return 0;
   }
   return generic_action_ok_displaylist_push(
         menu_setting_video_layout_display_key(), NULL, label, type, idx,
         entry_idx, ACTION_OK_DL_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST);
}
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_accounts_cheevos_list, ACTION_OK_DL_ACCOUNTS_CHEEVOS_LIST)
#ifdef HAVE_LAKKA
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_eject_disc, ACTION_OK_DL_EJECT_DISC)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_rgui_menu_theme_preset, ACTION_OK_DL_RGUI_MENU_THEME_PRESET)
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_vulkan_driver, ACTION_OK_DL_VULKAN_DRIVER)
#endif
#ifdef HAVE_NETWORKING
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_pl_thumbnails_updater_list, ACTION_OK_DL_PL_THUMBNAILS_UPDATER_LIST)
#endif
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_manual_content_scan_dat_file, ACTION_OK_DL_MANUAL_CONTENT_SCAN_DAT_FILE)
#ifdef HAVE_MIST
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_steam_settings_list, ACTION_OK_DL_STEAM_SETTINGS_LIST)
STATIC_DEFAULT_ACTION_OK_FUNC(action_ok_push_core_manager_steam_list, ACTION_OK_DL_CORE_MANAGER_STEAM_LIST)
#endif
#ifdef HAVE_CHEEVOS
DEFAULT_ACTION_OK_FUNC(action_ok_push_achievements_submenu, ACTION_OK_DL_ACHIEVEMENTS_SUBMENU_LIST)
#endif
DEFAULT_ACTION_OK_FUNC(action_ok_push_core_information_list, ACTION_OK_DL_CORE_INFORMATION_LIST)
#ifdef HAVE_MIST
DEFAULT_ACTION_OK_FUNC(action_ok_push_core_information_steam_list, ACTION_OK_DL_CORE_INFORMATION_STEAM_LIST)
#endif

int action_ok_push_playlist_manager_settings(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (settings->bools.kiosk_mode_enable)
      return 0;

   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS);
}

static int action_ok_open_uwp_permission_settings(const char *path,
   const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#ifdef __WINRT__
   uwp_open_broadfilesystemaccess_settings();
#endif
   return 0;
}

static int action_ok_open_picker(const char *path,
   const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#if TARGET_OS_IOS
   ios_show_file_sheet();
   return 0;
#elif TARGET_OS_OSX && defined(HAVE_APPLE_STORE)
   osx_show_file_sheet();
   return 0;
#elif defined(ANDROID) && defined(HAVE_SAF)
   android_show_saf_tree_picker();
   return 0;
#else
   char *new_path = NULL;
   int ret        = generic_action_ok_displaylist_push(
         path, new_path,
         MENU_ENUM_LABEL_FAVORITES_STR,
         MENU_SETTING_ACTION_FAVORITES_DIR,
         idx, entry_idx,
         ACTION_OK_DL_CONTENT_LIST);

   free(new_path);
   return ret;
#endif
}

#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
static void wifi_menu_refresh_callback(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   struct menu_state *menu_st       = menu_state_get_ptr();

   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
}

static int action_ok_wifi_disconnect(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   task_push_wifi_disconnect(wifi_menu_refresh_callback);
   return true;
}
#endif

static int action_ok_netplay_connect_room(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   char hostname[512];
   struct netplay_room *room;
   net_driver_state_t *net_st = networking_state_get_ptr();
   unsigned room_index        = type - MENU_SETTINGS_NETPLAY_ROOMS_START;

   if (room_index >= (unsigned)net_st->room_count)
      return -1;

   room = &net_st->room_list[room_index];

   if (room->host_method == NETPLAY_HOST_METHOD_MITM)
      snprintf(hostname, sizeof(hostname), "%s|%d|%s",
         room->mitm_address, room->mitm_port, room->mitm_session);
   else
      snprintf(hostname, sizeof(hostname), "%s|%d", room->address, room->port);

   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE, NULL))
   {
      netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
      command_event(CMD_EVENT_NETPLAY_INIT_DIRECT, (void*)hostname);
      menu_input_dialog_end();
      retroarch_menu_running_finished(false);
   }
   else
      task_push_netplay_crc_scan(room->gamecrc, room->gamename,
         room->subsystem_name, room->corename, hostname);

   return 0;
}

static void netplay_refresh_rooms_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   char *room_data              = NULL;
   const char *path             = NULL;
   const char *label            = NULL;
   unsigned menu_type           = 0;
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;
   http_transfer_data_t *data   = (http_transfer_data_t*)task_data;
   net_driver_state_t *net_st   = networking_state_get_ptr();
   struct menu_state *menu_st   = menu_state_get_ptr();

   free(net_st->room_list);
   net_st->room_list  = NULL;
   net_st->room_count = 0;

   menu_entries_get_last_stack(&path, &label, &menu_type, &enum_idx, NULL);

   /* Don't push the results if we left the netplay menu */
   if (     !string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_TAB_STR)
         && !string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_STR))
      return;

   if (err)
   {
      RARCH_ERR("[Netplay] %s: %s.\n", msg_hash_to_str(MSG_DOWNLOAD_FAILED), err);
      goto done;
   }
   if (!data || !data->data || !data->len || data->status != 200)
   {
      RARCH_ERR("[Netplay] %s.\n", msg_hash_to_str(MSG_DOWNLOAD_FAILED));
      goto done;
   }

   room_data = (char*)malloc(data->len + 1);
   if (!room_data)
      goto done;
   memcpy(room_data, data->data, data->len);
   room_data[data->len] = '\0';

   if (room_data && *room_data)
   {
      int room_count;

      netplay_rooms_parse(room_data, strlen(room_data));

      if ((room_count = netplay_rooms_get_count()) > 0)
      {
         net_st->room_list = (struct netplay_room*)calloc(room_count,
            sizeof(*net_st->room_list));
         if (net_st->room_list)
         {
            int i;

            net_st->room_count = room_count;
            for (i = 0; i < room_count; i++)
               memcpy(&net_st->room_list[i], netplay_room_get(i),
                  sizeof(*net_st->room_list));
         }
      }

      netplay_rooms_free();
   }

   free(room_data);

done:
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
}

static int action_ok_push_netplay_refresh_rooms(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   task_push_http_transfer(FILE_PATH_LOBBY_LIBRETRO_URL "list", true, NULL,
      netplay_refresh_rooms_cb, NULL);

   return 0;
}

#ifdef HAVE_NETPLAYDISCOVERY
static void netplay_refresh_lan_cb(const void *data)
{
   int i;
   const char *path                      = NULL;
   const char *label                     = NULL;
   unsigned menu_type                    = 0;
   enum msg_hash_enums enum_idx          = MSG_UNKNOWN;
   const struct netplay_host_list *hosts =
      (const struct netplay_host_list*)data;
   net_driver_state_t *net_st            = networking_state_get_ptr();
   struct menu_state *menu_st            = menu_state_get_ptr();

   free(net_st->room_list);
   net_st->room_list  = NULL;
   net_st->room_count = 0;

   menu_entries_get_last_stack(&path, &label, &menu_type, &enum_idx, NULL);

   /* Don't push the results if we left the netplay menu */
   if (     !string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_TAB_STR)
         && !string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_STR))
      return;

   if (!hosts || !hosts->size)
      goto done;

   net_st->room_list  =
      (struct netplay_room*)calloc(hosts->size, sizeof(*net_st->room_list));
   if (!net_st->room_list)
      goto done;
   net_st->room_count = (int)hosts->size;

   for (i = 0; i < net_st->room_count; i++)
   {
      struct netplay_host *host = &hosts->hosts[i];
      struct netplay_room *room = &net_st->room_list[i];

      room->gamecrc = host->content_crc;
      room->port    = host->port;

      strlcpy(room->nickname, host->nick, sizeof(room->nickname));
      strlcpy(room->frontend, host->frontend, sizeof(room->frontend));
      strlcpy(room->corename, host->core, sizeof(room->corename));
      strlcpy(room->coreversion, host->core_version,
         sizeof(room->coreversion));
      strlcpy(room->retroarch_version, host->retroarch_version,
         sizeof(room->retroarch_version));
      strlcpy(room->gamename, host->content, sizeof(room->gamename));
      strlcpy(room->subsystem_name, host->subsystem_name,
         sizeof(room->subsystem_name));
      strlcpy(room->address, host->address, sizeof(room->address));

      room->has_password          = host->has_password;
      room->has_spectate_password = host->has_spectate_password;

      room->connectable  = true;
      room->is_retroarch = true;
      room->lan          = true;
   }

done:
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
}

static int action_ok_push_netplay_refresh_lan(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   task_push_netplay_lan_scan(netplay_refresh_lan_cb, 800);

   return 0;
}
#endif

static int action_ok_push_netplay_kick(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   netplay_client_info_t client;

   client.id = (int)strtol(label, NULL, 10);
   strlcpy(client.name, path, sizeof(client.name));

   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_KICK_CLIENT, &client))
      _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_NETPLAY_KICKED_CLIENT_S), client.name);
   else
      _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_NETPLAY_FAILED_TO_KICK_CLIENT_S), client.name);

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
      MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_netplay_ban(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   size_t _len;
   char msg[128];
   netplay_client_info_t client;

   client.id = (int)strtol(label, NULL, 10);
   strlcpy(client.name, path, sizeof(client.name));

   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_BAN_CLIENT, &client))
      _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_NETPLAY_BANNED_CLIENT_S), client.name);
   else
      _len = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_NETPLAY_FAILED_TO_BAN_CLIENT_S), client.name);

   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
      MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}
#endif

DEFAULT_ACTION_OK_DL_PUSH(action_ok_content_collection_list, FILEBROWSER_SELECT_COLLECTION, ACTION_OK_DL_CONTENT_COLLECTION_LIST, NULL)
DEFAULT_ACTION_OK_DL_PUSH(action_ok_push_content_list, FILEBROWSER_SELECT_FILE, ACTION_OK_DL_CONTENT_LIST, settings->paths.directory_menu_content)
DEFAULT_ACTION_OK_DL_PUSH(action_ok_push_scan_file, FILEBROWSER_SCAN_FILE, ACTION_OK_DL_CONTENT_LIST, settings->paths.directory_menu_content)

static int action_ok_scan_directory_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t            *settings   = config_get_ptr();
   const char *dir_menu_content      = settings->paths.directory_menu_content;

   filebrowser_clear_type();
   return generic_action_ok_displaylist_push(
         path, dir_menu_content,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_SCAN_DIR_LIST);
}

static int action_ok_push_random_dir(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(
         path, path,
         MENU_ENUM_LABEL_FAVORITES_STR, type,
         idx, entry_idx,
         ACTION_OK_DL_CONTENT_LIST);
}

static int action_ok_push_downloads_dir(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t            *settings   = config_get_ptr();
   const char *dir_core_assets       = settings->paths.directory_core_assets;

   filebrowser_set_type(FILEBROWSER_SELECT_FILE);
   return generic_action_ok_displaylist_push(
         path, dir_core_assets,
         MENU_ENUM_LABEL_FAVORITES_STR, type,
         idx, entry_idx,
         ACTION_OK_DL_CONTENT_LIST);
}

int action_ok_push_filebrowser_list_dir_select(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_row_view source;
   char source_value[NAME_MAX_LENGTH];
   const char *current_value;
#if TARGET_OS_IPHONE
   char tmp[PATH_MAX_LENGTH];
#endif
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_handle_t *menu        = menu_st->driver_data;
   rarch_setting_t *setting   = menu_setting_find(label);

   if (!menu)
      return -1;

   /* Start browsing from current directory */
   if (setting && setting->value.target.string)
      current_value = setting->value.target.string;
   else
   {
      MENU_ENTRY_INITIALIZE(source);
      source.value_buffer = source_value;
      source.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get(&source, 0, menu_st->selection_ptr, NULL, true);
      current_value = source.value;
   }
#if TARGET_OS_IPHONE
   fill_pathname_expand_special(tmp, current_value, sizeof(tmp));
   if (!path_is_directory(tmp))
#else
   if (!path_is_directory(current_value))
#endif
      current_value = "";
   filebrowser_set_type(FILEBROWSER_SELECT_DIR);
   strlcpy(menu->filebrowser_label, label, sizeof(menu->filebrowser_label));
   return generic_action_ok_displaylist_push(
         path, current_value,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_FILE_BROWSER_SELECT_DIR);
}

int action_ok_push_filebrowser_list_file_select(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_handle_t *menu       = menu_state_get_ptr()->driver_data;

   if (!menu)
      return -1;

   filebrowser_set_type(FILEBROWSER_SELECT_FILE);
   strlcpy(menu->filebrowser_label, label, sizeof(menu->filebrowser_label));
   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_FILE_BROWSER_SELECT_DIR);
}

int action_ok_push_manual_content_scan_dir_select(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t            *settings   = config_get_ptr();
   const char *dir_menu_content      = settings->paths.directory_menu_content;

   filebrowser_clear_type();
   return generic_action_ok_displaylist_push(
         path, dir_menu_content,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_MANUAL_SCAN_DIR_LIST);
}

/* The browser type lets an Apple file picker opened from the list
 * set the location */
static int action_ok_push_manual_content_scan_dir_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   filebrowser_set_type(FILEBROWSER_MANUAL_SCAN_DIR);
   return generic_action_ok_displaylist_push(
         path, NULL,
         MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST_STR, type,
         idx, entry_idx,
         ACTION_OK_DL_PUSH_DEFAULT);
}

DEFAULT_ACTION_OK_DL_PUSH(action_ok_manual_content_scan_dir_start, FILEBROWSER_MANUAL_SCAN_DIR, ACTION_OK_DL_MANUAL_SCAN_DIR_LIST, settings->paths.directory_menu_content)
DEFAULT_ACTION_OK_DL_PUSH(action_ok_manual_content_scan_dir_downloads, FILEBROWSER_MANUAL_SCAN_DIR, ACTION_OK_DL_MANUAL_SCAN_DIR_LIST, settings->paths.directory_core_assets)
DEFAULT_ACTION_OK_DL_PUSH(action_ok_manual_content_scan_dir_drive, FILEBROWSER_MANUAL_SCAN_DIR, ACTION_OK_DL_MANUAL_SCAN_DIR_LIST, path)

/* TODO/FIXME */
static int action_ok_push_dropdown_setting_core_options_item_special(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_option_manager_t *coreopts = NULL;
   int core_option_idx             = (int)atoi(label);

   retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts);

   if (!coreopts)
      return -1;

   core_option_manager_set_val(coreopts,
         core_option_idx, idx, false);
   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_setting_core_options_item(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_option_manager_t *coreopts = NULL;
   int core_option_idx             = (int)atoi(label);

   retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts);

   if (!coreopts)
      return -1;

   core_option_manager_set_val(coreopts,
         core_option_idx, idx, false);
   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

/* TODO/FIXME */

static int action_ok_push_dropdown_setting_uint_item_special(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned value;
   enum msg_hash_enums enum_idx = (enum msg_hash_enums)atoi(label);
   rarch_setting_t     *setting = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   value = (unsigned)(idx + setting->detail.offset_by);

   if (path && *path)
   {
      unsigned path_value = atoi(path);
      if (path_value != value)
         value = path_value;
   }

   setting_uint_set(setting, value);

   if (setting->actions->change)
      setting->actions->change(setting);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int generic_action_ok_dropdown_setting(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   enum msg_hash_enums enum_idx = (enum msg_hash_enums)atoi(label);
   rarch_setting_t     *setting = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   switch (setting->type)
   {
      /* Int lists are built from the minimum (0 unless the range
       * enforces one) in whole steps, so entry @idx is that value;
       * the value is taken back the same way, not from offset_by,
       * which only some settings set to their minimum. */
      case ST_INT:
         {
            int32_t i_min  = (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
               ? (int32_t)setting->aux.range.min : 0;
            int32_t i_step = (int32_t)setting->data.number.step;
            int32_t value;
            if (i_step < 1)
               i_step = 1;
            value = i_min + (int32_t)idx * i_step;
            if (     (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
                  && value > (int32_t)setting->aux.range.max)
               value = (int32_t)setting->aux.range.max;
            setting_int_set(setting, value);
         }
         break;
      case ST_UINT:
         /* Each entry carries its value: a list may leave values out */
         setting_uint_set(setting, (unsigned)entry_idx);
         break;
      case ST_FLOAT:
         {
            /* path is the row label. A setting with a representation
             * prints something other than its value - the OSD colours
             * show 0-255 for a 0..1 fraction - so the value comes from
             * the index, stepped off min exactly as the list was
             * built. Without one the label is the value. */
            if (setting->actions->repr)
            {
               float min = (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
                  ? setting->aux.range.min : 0.00f;
               float val = min + ((float)idx * setting->data.number.step);

               if (     (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
                     && (val > setting->aux.range.max))
                  val    = setting->aux.range.max;
               *setting->value.target.fraction = val;
            }
            else
               *setting->value.target.fraction = rstrtof(path, NULL);
         }
         break;
      case ST_STRING_OPTIONS:
         if (setting->actions->repr)
         {
            const char *tok       = setting->aux.values;
            unsigned tok_idx      = 0;

            while (tok)
            {
               const char *next = strchr(tok, '|');
               if (idx == tok_idx)
               {
                  size_t __len = next ? (size_t)(next - tok) : strlen(tok);
                  if (__len >= setting->size)
                     __len = setting->size - 1;
                  memcpy(setting->value.target.string, tok, __len);
                  setting->value.target.string[__len] = '\0';
                  break;
               }

               tok = next ? next + 1 : NULL;
               tok_idx++;
            }
            break;
         }
         /* fallthrough */
      case ST_STRING:
      case ST_PATH:
      case ST_DIR:
         strlcpy(setting->value.target.string, path,
               setting->size);
         break;
      default:
         break;
   }

   if (setting->actions->change)
      setting->actions->change(setting);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return 0;
}

int action_cb_push_dropdown_item_resolution(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char *end            = NULL;
   unsigned dims        = 0;
   unsigned width       = 0;
   unsigned height      = 0;
   float refreshrate    = 0.0f;

   if (!path)
      return -1;

   /* Each axis is parsed into a local first: VIDEO_SCALE_PACK reads
    * its arguments twice, so a strtoul() written inside it runs twice,
    * and the second call for the height parsed on from where the first
    * had left 'end' - every mode picked from the list went out as Wx0 */
   width  = (unsigned)strtoul(path, &end, 0);
   if (end == path || *end != 'x')
      return -1;

   ++end;
   height = (unsigned)strtoul(end, &end, 0);
   dims   = VIDEO_SCALE_PACK(width, height);
   /* Skip whitespace and opening parenthesis: "2160 (120 Hz)" → "120 Hz)" */
   while (*end == ' ' || *end == '(')
      ++end;

   refreshrate = (float)rstrtod(end, NULL);


   if (video_display_server_set_resolution(dims,
         floor(refreshrate), refreshrate, 0, 0, 0, 0))
   {
      settings_t *settings = config_get_ptr();
#ifdef _MSC_VER
      float num            = refreshrate / 60.0f;
      unsigned refresh_mod = num > 0 ? (unsigned)(floorf(num + 0.5f)) : (unsigned)(ceilf(num - 0.5f));
#else
      unsigned refresh_mod = (unsigned)lroundf((float)(refreshrate / 60.0f));
#endif
      float refresh_exact  = refreshrate;

      /* 59Hz is an inaccurate representation of the real value (59.94Hz)
       * In case at this point we only have the integer to work with,
       * the exact float needs to be calculated for 'video_refresh_rate' */
      if (refreshrate == (60.0f * refresh_mod) - 1)
         refresh_exact = 59.94f * refresh_mod;

      /* Apply through driver_ctl rather than calling
       * video_monitor_set_refresh_rate() directly.  Updating the
       * config float is only half the job: the driver_ctl case also
       * resets the resampler ratio, re-runs
       * driver_adjust_system_rates() and recomputes the DRC
       * threshold.  Skipping those leaves the audio resampler
       * converting for the previous refresh rate until something
       * else happens to re-adjust the rates - on a 120 Hz -> 60 Hz
       * switch the ratio is wrong by 2x and the output is audibly
       * garbled.  Every refresh-rate case in menu_setting.c already
       * applies changes this way. */
      driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_exact);

      settings->uints.video_fullscreen_x = VIDEO_SCALE_W(dims);
      settings->uints.video_fullscreen_y = VIDEO_SCALE_H(dims);

      action_cancel_pop_default(NULL, NULL, 0, 0);
   }

   return 0;
}

static int action_ok_push_dropdown_item_video_shader_num_pass(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   struct video_shader *shader = menu_shader_get();

   if (!shader)
      return -1;

   shader->passes  = (unsigned)idx;

   video_shader_resolve_parameters(shader);

   shader->flags  |= SHDR_FLAG_MODIFIED;

   return action_cancel_pop_default(NULL, NULL, 0, 0);
#else
   return 0;
#endif
}

static int action_ok_push_dropdown_item_video_shader_param_generic(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      size_t setting_offset)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   video_shader_ctx_t shader_info;
   unsigned offset                           = (unsigned)setting_offset;
   float val                                 = rstrtof(path, NULL);
   struct video_shader *shader               = menu_shader_get();
   struct video_shader_parameter *param_menu = NULL;
   struct video_shader_parameter *param_prev = NULL;

   video_shader_driver_get_current_shader(&shader_info);

   if (!shader || !shader_info.data || entry_idx < offset
         || entry_idx - offset >= shader->num_parameters
         || entry_idx - offset >= shader_info.data->num_parameters)
      return -1;
   param_menu = &shader->parameters[entry_idx - offset];

   /* Clamp against the live parameter's stable range, then submit
    * through the driver-level setter (see menu_cbs_right.c). */
   param_prev           = &shader_info.data->parameters[entry_idx - offset];
   val                  = MIN(MAX(param_prev->minimum, val),
         param_prev->maximum);
   video_shader_driver_set_parameter(shader_info.data,
         (unsigned)(entry_idx - offset), val);
   video_shader_param_set(param_menu, val);

   shader->flags       |= SHDR_FLAG_MODIFIED;

   return action_cancel_pop_default(NULL, NULL, 0, 0);
#else
   return 0;
#endif
}

static int action_ok_push_dropdown_item_video_shader_param(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_push_dropdown_item_video_shader_param_generic(
         path, label, type,
         idx, entry_idx, MENU_SETTINGS_SHADER_PARAMETER_0);
}

static int action_ok_push_dropdown_item_video_shader_preset_param(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return action_ok_push_dropdown_item_video_shader_param_generic(
         path, label, type,
         idx, entry_idx, MENU_SETTINGS_SHADER_PRESET_PARAMETER_0);
}

static int action_ok_push_dropdown_item_resolution(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   /* TODO/FIXME - menu drivers like XMB don't rescale
    * automatically */
   if (action_cb_push_dropdown_item_resolution(path,
            label, type, idx, entry_idx) == 1)
      return -1;
   return 0;
}

/* The super width the engine is asked for. The values are widths, not
 * an index - 0 and 1 mean native and best-fit - so the row carries
 * the value and the entry index only orders the list. */
static int action_ok_push_dropdown_item_crt_super_resolution(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   static const unsigned values[] = { 0, 1, 1920, 2560, 3840 };

   if (idx >= sizeof(values) / sizeof(values[0]))
      return -1;

   configuration_set_uint(settings,
         settings->uints.crt_switch_resolution_super, values[idx]);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

/* The values are Auto, Headset's Choice and rates in Hz, not an
 * index, so they are rebuilt as the list was and the row picks one. */
static int action_ok_push_dropdown_item_headset_refresh_rate(
      const char *path, const char *label, unsigned type, size_t idx,
      size_t entry_idx)
{
   unsigned values[2 + VIDEO_HEADSET_MAX_RATES];
   unsigned n;
   settings_t *settings = config_get_ptr();

   n = video_driver_headset_rate_choices(values,
         sizeof(values) / sizeof(values[0]));
   if (idx >= n)
      return -1;

   configuration_set_uint(settings,
         settings->uints.video_openxr_refresh_rate, values[idx]);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

/* @label is the Shader row's enum, @entry_idx the value picked: kept for
 * the running core even where the core would give the same */
static int action_ok_push_dropdown_item_video_screen_shader(
      const char *path, const char *label, unsigned type, size_t idx,
      size_t entry_idx)
{
   video_screen_values_t values;
   unsigned screen = (unsigned)string_to_unsigned(label)
      - MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER;
   if (screen >= RETRO_VIDEO_VIEWS_MAX || entry_idx > VIDEO_SCREEN_SHADER_NONE)
      return -1;
   video_driver_screen_get(screen, &values);
   values.shader = (unsigned char)entry_idx;
   video_driver_screen_set(screen,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER), &values);
   menu_entries_flush_stack(action_ok_video_screen_shader_row_list(), 0);
   return 0;
}

static int action_ok_push_dropdown_item_playlist_default_core(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   core_info_list_t *core_info_list = NULL;
   playlist_t *playlist             = playlist_get_cached();
   const char* core_name            = path;

   /* Get core list */
   core_info_get_list(&core_info_list);

   if (!core_info_list || !playlist)
      return -1;

   /* Handle N/A or empty path input */
   if (   (!core_name || !*core_name)
       || string_is_equal(core_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE)))
   {
      playlist_set_default_core_path(playlist, FILE_PATH_DETECT);
      playlist_set_default_core_name(playlist, FILE_PATH_DETECT);
   }
   else
   {
      size_t i;

      /* Loop through cores until we find a match */
      for (i = 0; i < core_info_list->count; i++)
      {
         core_info_t *core_info = core_info_get(core_info_list, i);

         if (core_info)
         {
            const char *core_info_display_name   = core_info->display_name;
            const char *core_info_path           = core_info->path;
            if (string_is_equal(core_name, core_info_display_name))
            {
               /* Update playlist */
               playlist_set_default_core_path(playlist, core_info_path);
               playlist_set_default_core_name(playlist, core_info_display_name);
               goto end;
            }
         }
      }

      /* if we couldn't find a match, add this fallback... */
      playlist_set_default_core_path(playlist, FILE_PATH_DETECT);
      playlist_set_default_core_name(playlist, FILE_PATH_DETECT);
   }

end:
   /* In all cases, update file on disk */
   menu_playlist_write(playlist);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}


static int action_ok_push_dropdown_item_playlist_label_display_mode(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   playlist_set_label_display_mode(playlist,
         (enum playlist_label_display_mode)idx);

   /* In all cases, update file on disk */
   menu_playlist_write(playlist);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int generic_set_thumbnail_mode(
      enum playlist_thumbnail_id thumbnail_id, size_t idx)
{
   playlist_t *playlist = playlist_get_cached();

   if (!playlist)
      return -1;

   playlist_set_thumbnail_mode(playlist, thumbnail_id,
         (enum playlist_thumbnail_mode)idx);
   menu_playlist_write(playlist);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_playlist_right_thumbnail_mode(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_set_thumbnail_mode(PLAYLIST_THUMBNAIL_RIGHT, idx);
}

static int action_ok_push_dropdown_item_playlist_left_thumbnail_mode(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_set_thumbnail_mode(PLAYLIST_THUMBNAIL_LEFT, idx);
}

static int action_ok_playlist_view_choice(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   bool group = type == MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_GROUP;
   if (type == MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_EDIT)
   {
      settings_t *settings = config_get_ptr();
      if (idx >= XMB_PLAYLIST_LAYOUT_LAST || settings->bools.kiosk_mode_enable)
         return 0;
      configuration_set_uint(settings, settings->uints.xmb_playlist_layout, (unsigned)idx);
      /* Return to the same entry without changing playlist data or grouping. */
      action_cancel_pop_default(NULL, NULL, 0, 0);
      action_cancel_pop_default(NULL, NULL, 0, 0);
      menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return 0;
   }
   if (!playlist)
      return 0;
   if (group)
      playlist_set_view_group_mode(playlist, (enum playlist_view_group_mode)idx);
   else
      playlist_set_view_sort_mode(playlist, (enum playlist_view_sort_mode)idx);
   menu_playlist_write(playlist);
   action_cancel_pop_default(NULL, NULL, 0, 0);
   action_cancel_pop_default(NULL, NULL, 0, 0);
   if (group && stack->size && string_is_equal(
            stack->list[stack->size - 1].label,
            MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER_STR))
   {
      size_t selection = menu_st->selection_ptr;
      /* Leave the folder, including its search scope, in one pop. */
      menu_entries_pop_stack(&selection, 0, true);
   }
   menu_st->selection_ptr = 0;
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_ok_push_dropdown_item_playlist_sort_mode(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist = playlist_get_cached();

   playlist_set_sort_mode(playlist, (enum playlist_sort_mode)idx);
   menu_playlist_write(playlist);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_scan_method(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   manual_content_scan_set_menu_scan_method((enum manual_content_scan_method)idx);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_scan_use_db(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   manual_content_scan_set_menu_scan_use_db((enum manual_content_scan_db_usage)idx);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_scan_db_select(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   manual_content_scan_set_menu_scan_db_select((enum manual_content_scan_db_selection)idx, path);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_manual_content_scan_system_name(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char* system_name                                    = path;
   enum manual_content_scan_system_name_type system_name_type =
         MANUAL_CONTENT_SCAN_SYSTEM_NAME_DATABASE;

   /* Get system name type (i.e. check if setting is
    * 'use content directory' or 'use custom') */
   switch (idx)
   {
      case MANUAL_CONTENT_SCAN_SYSTEM_NAME_CONTENT_DIR:
      case MANUAL_CONTENT_SCAN_SYSTEM_NAME_CUSTOM:
      case MANUAL_CONTENT_SCAN_SYSTEM_NAME_AUTO:
         system_name_type = (enum manual_content_scan_system_name_type)idx;
         break;
      default:
         break;
   }

   /* Set system name */
   manual_content_scan_set_menu_system_name(
      system_name_type, system_name);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_manual_content_scan_core_name(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char* core_name                        = path;
   enum manual_content_scan_core_type core_type =
         MANUAL_CONTENT_SCAN_CORE_SET;

   /* Get core type (i.e. check if setting is
    * DETECT/Unspecified) */
   if (idx == (size_t)MANUAL_CONTENT_SCAN_CORE_DETECT)
      core_type = MANUAL_CONTENT_SCAN_CORE_DETECT;

   /* Set core name */
   manual_content_scan_set_menu_core_name(
      core_type, core_name);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_disk_index(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned disk_index           = (unsigned)idx;
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   settings_t *settings          = config_get_ptr();
   bool menu_insert_disk_resume  = settings->bools.menu_insert_disk_resume;

#ifdef HAVE_AUDIOMIXER
   if (settings->bools.audio_enable_menu && settings->bools.audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   if (   !menu_driver_disk_index_selectable()
       || !command_event(CMD_EVENT_DISK_INDEX, &disk_index))
      return 0;

   /* An automatic insert completes only while content runs */
   if (runloop_st->pending_disk_control_insert && menu_insert_disk_resume)
      generic_action_ok_command(CMD_EVENT_RESUME);

   menu_entries_flush_stack(MENU_ENUM_LABEL_DISK_OPTIONS_STR, 0);

   return 0;
}

static int action_ok_push_dropdown_item_audio_device(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   enum msg_hash_enums enum_idx;
   rarch_setting_t     *setting;
   const char *menu_path        = NULL;
   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
   enum_idx = (enum msg_hash_enums)atoi(menu_path);
   setting  = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   strlcpy(setting->value.target.string, label, setting->size);

   command_event(CMD_EVENT_AUDIO_REINIT, NULL);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

#ifdef HAVE_MICROPHONE
static int action_ok_push_dropdown_item_microphone_device(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_path        = NULL;
   enum msg_hash_enums enum_idx;
   rarch_setting_t     *setting;
   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
   enum_idx = (enum msg_hash_enums)atoi(menu_path);
   setting  = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   strlcpy(setting->value.target.string, label, setting->size);

   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}
#endif

static int action_ok_push_dropdown_item_input_retropad_bind(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   rarch_setting_t *setting;
   enum msg_hash_enums enum_idx;

   const char *menu_path        = NULL;
   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
   enum_idx = (enum msg_hash_enums)atoi(menu_path);
   setting  = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   if ((int)entry_idx < 0)
      *setting->value.target.integer = -1;
   else
      *setting->value.target.integer = input_config_bind_order[entry_idx];

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_input_device_type(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   rarch_setting_t *setting;
   enum msg_hash_enums enum_idx;
   retro_ctx_controller_info_t pad;
   unsigned port                = 0;
   unsigned device              = 0;

   const char *menu_path        = NULL;
   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
   enum_idx = (enum msg_hash_enums)atoi(menu_path);
   setting  = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   port   = setting->index_offset;
   device = atoi(label);

   input_config_set_device(port, device);

   pad.port   = port;
   pad.device = device;

   core_set_controller_port_device(&pad);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_input_select_reserved_device(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
    int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
    unsigned user;
    const char *no_device;
    const char *reserved_device_name;
    enum msg_hash_enums enum_idx;
    rarch_setting_t *setting     = NULL;
    settings_t *settings         = config_get_ptr();
    const char *menu_path        = NULL;
    struct menu_state *menu_st   = menu_state_get_ptr();

    menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
    enum_idx = (enum msg_hash_enums)atoi(menu_path);
    setting  = menu_setting_find_enum(enum_idx);
    user     = enum_idx - MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME;

    if (!setting)
        return -1;

    reserved_device_name = path;
    no_device = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);

    if (string_is_equal(reserved_device_name, no_device))
       settings->arrays.input_reserved_devices[user][0] = '\0';
    else
    {
       int i;
       for (i = 0; i < MAX_INPUT_DEVICES; i++)
       {
          const char* device_name = input_config_get_device_display_name(i)
                                    ? input_config_get_device_display_name(i)
                                    : input_config_get_device_name(i);

          if (string_starts_with(reserved_device_name, device_name))
          {
             uint16_t vendor_id = input_config_get_device_vid(i);
             uint16_t product_id = input_config_get_device_pid(i);
             snprintf(settings->arrays.input_reserved_devices[user],
                   sizeof(settings->arrays.input_reserved_devices[user]),
                   "%04x:%04x %s",
                   vendor_id, product_id, device_name);
             break;
          }
       }
    }

    settings->flags |= SETTINGS_FLG_MODIFIED;

    command_event(CMD_EVENT_REINIT, &reinit_flags);

    /* Refresh menu */
    menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                     | MENU_ST_FLAG_PREVENT_POPULATE;

    return action_cancel_pop_default(NULL, NULL, 0, 0);
}


#ifdef ANDROID
static int action_ok_push_dropdown_item_input_select_physical_keyboard(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
    char* keyboard;
    const char *no_keyboard;
    const char *keyboard_name;
    enum msg_hash_enums enum_idx;
    rarch_setting_t *setting     = NULL;
    settings_t *settings         = config_get_ptr();
    const char *menu_path        = NULL;
    struct menu_state *menu_st   = menu_state_get_ptr();
    menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
    enum_idx = (enum msg_hash_enums)atoi(menu_path);
    setting  = menu_setting_find_enum(enum_idx);

    if (!setting)
        return -1;

    keyboard_name = path;
    no_keyboard   = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE);
    if (string_is_equal(keyboard_name, no_keyboard))
        settings->arrays.input_android_physical_keyboard[0] = '\0';
    else
    {
       int i;
       for (i = 0; i < MAX_INPUT_DEVICES; i++)
       {
          const char* device_name = input_config_get_device_name(i);
          if (string_is_equal(device_name, keyboard_name))
          {
             uint16_t vendor_id = input_config_get_device_vid(i);
             uint16_t product_id = input_config_get_device_pid(i);
             snprintf(settings->arrays.input_android_physical_keyboard,
                   sizeof(settings->arrays.input_android_physical_keyboard),
                   "%04x:%04x %s",
                   vendor_id, product_id, keyboard_name);
             break;
          }
       }
       /*
        * if we did not find the selected device, do nothing, the user has chosen to keep
        * the previous configuration, which is to use a device that is either not plugged right
        * now or already working as the physical keyboard.
        */
    }
    settings->flags |= SETTINGS_FLG_MODIFIED;

    command_event(CMD_EVENT_REINIT, NULL);

    /* Refresh menu */
    menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                     | MENU_ST_FLAG_PREVENT_POPULATE;

    return action_cancel_pop_default(NULL, NULL, 0, 0);
}

#endif

static int action_ok_push_dropdown_item_input_plays_as(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned row_type = string_to_unsigned(label);

   if (     row_type < MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN
         || row_type > MENU_SETTINGS_INPUT_PLAYS_AS_END)
      return -1;
   menu_input_plays_as_change(row_type - MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN,
         (unsigned)entry_idx);
   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_input_plays_as_add(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned p_user = string_to_unsigned(label);

   if (p_user >= MAX_USERS || entry_idx >= MAX_INPUT_DEVICES)
      return -1;
   menu_input_plays_as_change((unsigned)entry_idx, p_user + 1);
   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_input_description(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned remap_idx   = (unsigned)entry_idx;
   unsigned entry_type  = string_to_unsigned(label);
   settings_t *settings = config_get_ptr();
   unsigned user_idx;
   unsigned btn_idx;

   if (     !settings
       ||  (entry_type < MENU_SETTINGS_INPUT_DESC_BEGIN)
       || ((remap_idx >= RARCH_CUSTOM_BIND_LIST_END)
       &&  (remap_idx != RARCH_UNMAPPED)))
      return -1;

   /* Determine user/button indices */
   user_idx = (entry_type - MENU_SETTINGS_INPUT_DESC_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
   btn_idx  = (entry_type - MENU_SETTINGS_INPUT_DESC_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;

   if ((user_idx >= MAX_USERS) || (btn_idx >= RARCH_CUSTOM_BIND_LIST_END))
      return -1;

   /* Assign new mapping */
   input_config_set_remap_id(user_idx, btn_idx, remap_idx);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_push_dropdown_item_input_description_kbd(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   unsigned key_id      = (unsigned)entry_idx;
   unsigned entry_type  = string_to_unsigned(label);
   settings_t *settings = config_get_ptr();
   unsigned user_idx;
   unsigned btn_idx;

   if (   (!settings)
       || (entry_type < MENU_SETTINGS_INPUT_DESC_KBD_BEGIN)
       || (key_id >= (RARCH_MAX_KEYS + MENU_SETTINGS_INPUT_DESC_KBD_BEGIN)))
      return -1;

   /* Determine user/button indices */
   user_idx = (entry_type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
   btn_idx  = (entry_type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;

   if ((user_idx >= MAX_USERS) || (btn_idx >= RARCH_CUSTOM_BIND_LIST_END))
      return -1;

   /* Assign new mapping */
   settings->uints.input_keymapper_ids[user_idx][btn_idx] = key_id;

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

#ifdef HAVE_NETWORKING
static int action_ok_push_dropdown_item_netplay_mitm_server(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_path        = NULL;
   enum msg_hash_enums enum_idx;
   rarch_setting_t     *setting;

   menu_entries_get_last_stack(&menu_path, NULL, NULL, NULL, NULL);
   enum_idx = (enum msg_hash_enums)atoi(menu_path);
   setting  = menu_setting_find_enum(enum_idx);

   if (!setting)
      return -1;

   strlcpy(setting->value.target.string, label, setting->size);

   return action_cancel_pop_default(NULL, NULL, 0, 0);
}
#endif

static int action_ok_push_default(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   filebrowser_clear_type();
   return generic_action_ok_displaylist_push(
         path, NULL,
         label, type,
         idx, entry_idx,
         ACTION_OK_DL_PUSH_DEFAULT);
}

static int action_ok_start_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   content_ctx_info_t content_info;
   struct menu_state *menu_st          = menu_state_get_ptr();

   content_info.argc                   = 0;
   content_info.argv                   = NULL;
   content_info.args                   = NULL;
   content_info.environ_get            = NULL;

   /* We are going to push a new menu; ensure
    * that the current one is cached for animation
    * purposes */
   if (menu_st->driver_ctx && menu_st->driver_ctx->list_cache)
      menu_st->driver_ctx->list_cache(menu_st->userdata,
            MENU_LIST_PLAIN, MENU_ACTION_NOOP);

   if (!task_push_start_current_core(&content_info))
      return -1;

   return 0;
}

static int action_ok_unload_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st  = menu_state_get_ptr();
   generic_action_ok_command(CMD_EVENT_UNLOAD_CORE);
   path_clear(RARCH_PATH_CORE_LAST);
   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                               |  MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

static int action_ok_contentless_core_run(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path      = path;
   struct menu_state *menu_st = menu_state_get_ptr();
   /* TODO/FIXME: If this function succeeds, the
    * quick menu will be pushed on the subsequent
    * frame via the RARCH_MENU_CTL_SET_PENDING_QUICK_MENU
    * command. The way this is implemented 'breaks' the
    * menu stack record, so when leaving the quick
    * menu via a 'cancel' operation, the last selected
    * menu index is lost. We therefore have to cache
    * the current selection here, and reapply it manually
    * when building the contentless cores list... */
   size_t selection           = menu_st->selection_ptr;
   uint32_t flags             = runloop_get_flags();
   if (!core_path || !*core_path)
      return -1;
   /* If core is already running, open quick menu */
   if (   retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path)
       && (flags & RUNLOOP_FLAG_CORE_RUNNING))
   {
      bool flush_menu               = false;
      menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU, &flush_menu);
      menu_st->contentless_core_ptr = selection;
      menu_st->selection_ptr        = 0;
      return 0;
   }

   /* Cache current menu selection *before* attempting
    * to start the core, to ensure consistent menu
    * navigation (i.e. running a core will in general
    * cause a redraw of the menu, so must record current
    * position even if the operation fails) */
   menu_st->contentless_core_ptr    = selection;

   /* Load and start core */
   if (!task_push_load_contentless_core_from_menu(core_path))
   {
      if (retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path))
         generic_action_ok_command(CMD_EVENT_UNLOAD_CORE);
      return -1;
   }

   return 0;
}

static int action_ok_state_slot_run(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t new_selection_ptr   = 0;

   menu_entries_pop_stack(&new_selection_ptr, 0, 0);
   menu_st->selection_ptr     = 0;

   menu_st->driver_data->state_slot_run         = idx - 1;
   menu_st->driver_data->state_slot_run_pending = true;

   menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;

   action_ok_playlist_entry_collection(path, label, type, idx,
         menu_st->driver_data->rpl_entry_selection_ptr);
   return 0;
}


static int action_ok_load_archive(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *menu_path           = NULL;
   const char *content_path        = NULL;
   struct menu_state *menu_st      = menu_state_get_ptr();
   menu_handle_t *menu             = menu_st->driver_data;

   if (!menu)
      return -1;

   if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
   {
      size_t len;
      if (path_is_absolute(menu->scratch_buf))
         return menu_session_stage_rom(menu->scratch_buf, strlen(menu->scratch_buf));
      len = fill_pathname_join_special(menu->detect_content_path,
            menu->scratch2_buf, menu->scratch_buf,
            sizeof(menu->detect_content_path));
      return menu_session_stage_rom(menu->detect_content_path, len);
   }

   /* Load Content opens archives via ARCHIVE_ACTION (not DETECT_CORE).
    * With no core loaded, loading "with current core" leaves a broken
    * runloop state (or appears to hang).  Fall through to detect-core. */
   if (path_is_empty(RARCH_PATH_CORE))
      return action_ok_load_archive_detect_core(
            path, label, type, idx, entry_idx);

   menu_path    = menu->scratch2_buf;
   content_path = menu->scratch_buf;

   fill_pathname_join_special(menu->detect_content_path,
         menu_path, content_path,
         sizeof(menu->detect_content_path));

   generic_action_ok_command(CMD_EVENT_LOAD_CORE);

   return menu_load_content_path(
         menu->detect_content_path,
         CORE_TYPE_PLAIN);
}

int action_ok_load_archive_detect_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char new_core_path[PATH_MAX_LENGTH];
   menu_content_ctx_defer_info_t def_info;
   int ret                             = 0;
   core_info_list_t *list              = NULL;
   const char *menu_path               = NULL;
   const char *content_path            = NULL;
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;

   if (!menu)
      return -1;

   menu_path           = menu->scratch2_buf;
   content_path        = menu->scratch_buf;

#if TARGET_OS_IPHONE
   char tmp_path[PATH_MAX_LENGTH];
   fill_pathname_expand_special(tmp_path, menu_path, sizeof(tmp_path));
   menu_path = tmp_path;
#endif

   core_info_get_list(&list);

   def_info.data       = list;
   def_info.dir        = menu_path;
   def_info.path       = content_path;
   def_info.menu_label = label;
   def_info.s          = menu->deferred_path;
   def_info.len        = sizeof(menu->deferred_path);

   new_core_path[0]    = '\0';

   if (menu_content_find_first_core(&def_info, false,
            new_core_path, sizeof(new_core_path)))
      ret = -1;

   if (path_is_absolute(content_path))
      strlcpy(menu->detect_content_path, content_path, sizeof(menu->detect_content_path));
   else
      fill_pathname_join_special(
            menu->detect_content_path, menu_path, content_path,
            sizeof(menu->detect_content_path));

   switch (ret)
   {
      case -1:
         {
            content_ctx_info_t content_info;

            content_info.argc                   = 0;
            content_info.argv                   = NULL;
            content_info.args                   = NULL;
            content_info.environ_get            = NULL;

            ret                                 = 0;

            if (!task_push_load_content_with_new_core_from_menu(
                     new_core_path, def_info.s,
                     &content_info,
                     CORE_TYPE_PLAIN,
                     NULL, NULL))
               ret = -1;
            else
               menu_driver_set_last_start_content(menu_st, def_info.s);
         }
         break;
      case 0:
         idx = menu_st->selection_ptr;
         ret = generic_action_ok_displaylist_push(
               path, NULL,
               label, type,
               idx, entry_idx,
               ACTION_OK_DL_DEFERRED_CORE_LIST);
         break;
      default:
         break;
   }

   return ret;
}

DEFAULT_ACTION_OK_HELP(action_ok_help, MENU_ENUM_LABEL_HELP, MENU_DIALOG_WELCOME)

static int generic_dropdown_box_list(size_t idx, unsigned lbl)
{
   generic_action_ok_displaylist_push(
         NULL, NULL,
         NULL, 0,
         idx, 0,
         lbl);
   return 0;
}

static int action_ok_video_resolution(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#if defined(PS2)
   unsigned dims    = 0;
   char desc[64]    = {0};

   if (video_driver_get_video_output_size(&dims, desc, sizeof(desc)))
   {
      size_t _len;
      char msg[128];
      msg[0] = '\0';

      video_driver_set_video_mode(dims, true);
      {
         if (*desc)
            _len = snprintf(msg, sizeof(msg),
                  msg_hash_to_str(MSG_SCREEN_RESOLUTION_APPLYING_DESC),
                  VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), desc);
         else
            _len = snprintf(msg, sizeof(msg),
                  msg_hash_to_str(MSG_SCREEN_RESOLUTION_APPLYING_NO_DESC),
                  VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      }
      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   return 0;
#else
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_RESOLUTION);
#endif
}

static int action_ok_playlist_default_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE);
}

static int action_ok_playlist_label_display_mode(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE);
}

static int action_ok_playlist_right_thumbnail_mode(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE);
}

static int action_ok_playlist_left_thumbnail_mode(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE);
}

int menu_action_ok_playlist_view_options(size_t idx)
{
   return generic_dropdown_box_list(idx, ACTION_OK_DL_PLAYLIST_VIEW_OPTIONS);
}

static int action_ok_playlist_view_folder(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(path, NULL, label, type,
         idx, entry_idx, ACTION_OK_DL_PLAYLIST_VIEW_FOLDER);
}

static int action_ok_playlist_view_sort(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(path, NULL, label, type,
         idx, entry_idx, ACTION_OK_DL_PLAYLIST_VIEW_SORT);
}

static int action_ok_playlist_view_group(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(path, NULL, label, type,
         idx, entry_idx, ACTION_OK_DL_PLAYLIST_VIEW_GROUP);
}
static int action_ok_playlist_view_edit(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(path, NULL, label, type,
         idx, entry_idx, ACTION_OK_DL_PLAYLIST_VIEW_EDIT);
}

static int action_ok_playlist_sort_mode(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE);
}

static int action_ok_remappings_port_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   generic_action_ok_displaylist_push(
         path, NULL,
         label, 0,
         idx, 0,
         ACTION_OK_DL_REMAPPINGS_PORT_LIST);
   return 0;
}

static int action_ok_shader_parameter_dropdown_box_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   bool preset = type >= MENU_SETTINGS_SHADER_PRESET_PARAMETER_0;
   unsigned index = type - (preset ? MENU_SETTINGS_SHADER_PRESET_PARAMETER_0
                                  : MENU_SETTINGS_SHADER_PARAMETER_0);
   video_shader_ctx_t live = {0};
   const struct video_shader_parameter *p;
   video_shader_driver_get_current_shader(&live);
   if (!live.data || index >= live.data->num_parameters)
      return 0;
   p = &live.data->parameters[index];
   if (p->maximum > p->minimum && p->step > 0.0f)
      generic_action_ok_displaylist_push(NULL, NULL, NULL, type, idx, 0,
            preset ? ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PRESET_PARAMETER
                   : ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PARAMETER);
#endif
   return 0;
}

static int action_ok_scan_method(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_METHOD);
}

static int action_ok_scan_use_db(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_USE_DB);
}

static int action_ok_scan_db_select(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_DB_SELECT);
}

static int action_ok_manual_content_scan_system_name(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME);
}

static int action_ok_manual_content_scan_core_name(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME);
}

static int action_ok_video_shader_num_passes_dropdown_box_list(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES);
}

static int action_ok_disk_index_dropdown_box_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (!menu_driver_disk_index_selectable())
      return 0;
   return generic_dropdown_box_list(idx,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_DISK_INDEX);
}

static int action_ok_input_description_dropdown_box_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(
      path, NULL,
      label, type,
      idx, entry_idx,
      ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION);
}

static int action_ok_input_plays_as_dropdown_box_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(
      path, NULL,
      label, type,
      idx, entry_idx,
      ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS);
}

static int action_ok_push_input_port_controllers_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char port_str[12];
   unsigned action = ACTION_OK_DL_INPUT_PORT_CONTROLLERS_LIST;
   if (string_is_equal(label, MENU_ENUM_LABEL_INPUT_PORT_ANALOG_STR))
      action = ACTION_OK_DL_INPUT_PORT_ANALOG_LIST;
   else if (string_is_equal(label, MENU_ENUM_LABEL_INPUT_PORT_OPTIONS_STR))
      action = ACTION_OK_DL_INPUT_PORT_OPTIONS_LIST;
   else if (string_is_equal(label, MENU_ENUM_LABEL_INPUT_PORT_PERIPHERALS_STR))
      action = ACTION_OK_DL_INPUT_PORT_PERIPHERALS_LIST;
   snprintf(port_str, sizeof(port_str), "%u", (unsigned)entry_idx);
   return generic_action_ok_displaylist_push(port_str, NULL,
         label, type, idx, entry_idx, action);
}

static int action_ok_input_plays_as_add_dropdown_box_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char user_str[12];
   /* the list reads the player's user from its path */
   snprintf(user_str, sizeof(user_str), "%u", (unsigned)entry_idx);
   return generic_action_ok_displaylist_push(
      user_str, NULL,
      label, type,
      idx, entry_idx,
      ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD);
}

static int action_ok_input_description_kbd_dropdown_box_list(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   return generic_action_ok_displaylist_push(
      path, NULL,
      label, type,
      idx, entry_idx,
      ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD);
}

static int action_ok_disk_cycle_tray_status(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   rarch_system_info_t *sys_info = &runloop_state_get_ptr()->system;
   settings_t *settings          = config_get_ptr();
   bool menu_insert_disk_resume  = settings->bools.menu_insert_disk_resume;
   bool verbosity                = false;
   bool disk_ejected;

   if (!settings || !sys_info)
      return -1;

#ifdef HAVE_AUDIOMIXER
   if (settings->bools.audio_enable_menu && settings->bools.audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   /* Only want to display a notification if we are
    * going to resume content immediately after
    * inserting a disk (i.e. if quick menu remains
    * open, there is sufficient visual feedback
    * without a notification) */
   verbosity = menu_insert_disk_resume;
   disk_ejected = disk_control_get_eject_state(&sys_info->disk_control);

   if (!command_event(CMD_EVENT_DISK_EJECT_TOGGLE, &verbosity))
      return 0;

   if (menu_insert_disk_resume && disk_ejected)
      generic_action_ok_command(CMD_EVENT_RESUME);

   return 0;
}

static int action_ok_disk_image_append(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   rarch_system_info_t *sys_info = &runloop_state_get_ptr()->system;
   struct menu_state *menu_st    = menu_state_get_ptr();
   menu_handle_t *menu           = menu_st->driver_data;
   settings_t *settings          = config_get_ptr();
   bool menu_insert_disk_resume  = settings->bools.menu_insert_disk_resume;
   const char *menu_path         = NULL;

   if (!menu || !settings || !sys_info)
      return -1;

#ifdef HAVE_AUDIOMIXER
   if (settings->bools.audio_enable_menu && settings->bools.audio_enable_menu_ok)
      audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
#endif

   /* Get file path of new disk image */
   menu_entries_get_last_stack(&menu_path,
         NULL, NULL, NULL, NULL);

   if (menu_path && *menu_path)
   {
      char image_path[PATH_MAX_LENGTH];
      bool is_dir = entry_idx == FILE_TYPE_USE_DIRECTORY
            && string_is_equal(label, MENU_ENUM_LABEL_USE_THIS_DIRECTORY_STR);

      if (is_dir)
      {
         size_t past_slash;
         strlcpy(image_path, menu_path, sizeof(image_path));
         past_slash = fill_pathname_slash(image_path, sizeof(image_path));
         if (past_slash > 1)
            image_path[past_slash - 1] = '\0';
      }
      else if (path && *path)
         fill_pathname_join_special(image_path,
               menu_path, path, sizeof(image_path));
      else
         strlcpy(image_path, menu_path, sizeof(image_path));

      /* Append image */
      command_event(CMD_EVENT_DISK_APPEND_IMAGE, image_path);
   }

   if (menu_insert_disk_resume && !disk_control_get_eject_state(&sys_info->disk_control))
      generic_action_ok_command(CMD_EVENT_RESUME);

   /* In all cases, return to the disk options menu */
   menu_entries_flush_stack(MENU_ENUM_LABEL_DISK_OPTIONS_STR, 0);

   return 0;
}

static int action_ok_manual_content_scan_start(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_config_t playlist_config;
   settings_t *settings                = config_get_ptr();
   if (task_dbscan_chain_refuse())
      return 0;
   /* Note: playlist_config.path will set by the
    * task itself */
   playlist_config.capacity            = COLLECTION_SIZE;
   playlist_config.old_format          = settings->bools.playlist_use_old_format;
   playlist_config.compress            = settings->bools.playlist_compression;
   playlist_config.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
   playlist_config_set_base_content_directory(&playlist_config,
         settings->bools.playlist_portable_paths ?
               settings->paths.directory_menu_content : NULL);

   task_push_manual_content_scan(true, NULL, NULL);
   return 0;
}

#ifdef HAVE_NETWORKING
#ifdef HAVE_OZONE
static int action_ok_clear_room_filters(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   configuration_set_bool(settings, settings->bools.netplay_show_only_connectable, false);
   configuration_set_bool(settings, settings->bools.netplay_show_only_installed_cores, false);
   configuration_set_bool(settings, settings->bools.netplay_show_passworded, true);
   menu_driver_request_entries_refresh();
   return 0;
}
#endif

static int action_ok_netplay_enable_host(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   if (command_event(CMD_EVENT_NETPLAY_ENABLE_HOST, NULL))
      return generic_action_ok_command(CMD_EVENT_RESUME);

   return -1;
}

static void action_ok_netplay_enable_client_hostname_cb(void *userdata,
      const char *line)
{
   if (line && *line)
   {
      if (netplay_driver_ctl(RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE, NULL))
      {
         netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
         command_event(CMD_EVENT_NETPLAY_INIT_DIRECT, (void*)line);
         menu_input_dialog_end();
         retroarch_menu_running_finished(false);
      }
      else if (!task_push_netplay_content_reload(line))
      {
#ifdef HAVE_DYNAMIC
         const char *_msg = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_START_WHEN_LOADED);
         command_event(CMD_EVENT_NETPLAY_DEINIT, NULL);
         netplay_driver_ctl(RARCH_NETPLAY_CTL_ENABLE_CLIENT, NULL);
         command_event(CMD_EVENT_NETPLAY_INIT_DIRECT_DEFERRED, (void*)line);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 480, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
#else
         const char *_msg = msg_hash_to_str(MSG_NETPLAY_NEED_CONTENT_LOADED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 480, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
#endif
         menu_input_dialog_end();
      }
      else
      {
         menu_input_dialog_end();
         retroarch_menu_running_finished(false);
      }
   }
   else
      menu_input_dialog_end();
}

static int action_ok_netplay_enter_address(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_input_ctx_line_t hostname = {0};
   hostname.label         = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETPLAY_IP_ADDRESS);
   hostname.label_setting = "no_setting";
   hostname.cb            = action_ok_netplay_enable_client_hostname_cb;
   return menu_input_dialog_start(&hostname) ? 0 : -1;
}

static int action_ok_netplay_enable_client(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *netplay_server = config_get_ptr()->paths.netplay_server;
   if (!*netplay_server)
      return action_ok_netplay_enter_address(path, label, type, idx, entry_idx);
   action_ok_netplay_enable_client_hostname_cb(NULL, netplay_server);
   return 0;
}

static int action_ok_netplay_disconnect(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   command_event(CMD_EVENT_NETPLAY_DISCONNECT, NULL);

   return generic_action_ok_command(CMD_EVENT_RESUME);
}
#endif

static int action_ok_core_create_backup(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path             = label;
   settings_t *settings              = config_get_ptr();
   unsigned auto_backup_history_size = settings->uints.core_updater_auto_backup_history_size;
   const char *dir_core_assets       = settings->paths.directory_core_assets;
   if (!core_path || !*core_path)
      return -1;
   task_push_core_backup(core_path, NULL, 0, CORE_BACKUP_MODE_MANUAL,
         (size_t)auto_backup_history_size, dir_core_assets, false,
         NULL, NULL);
   return 0;
}

static int action_ok_core_restore_backup(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *backup_path  = label;
   bool core_loaded         = false;
   settings_t *settings     = config_get_ptr();
   const char *dir_libretro = settings->paths.directory_libretro;
   if (!backup_path || !*backup_path)
      return -1;
   /* If core to be restored is currently loaded, the task
    * will unload it
    * > In this case, must flush the menu stack
    *   (otherwise user will be faced with 'no information
    *   available' when popping the stack - this would be
    *   confusing/ugly) */
   if (   task_push_core_restore(backup_path, dir_libretro, &core_loaded,
            true, NULL)
       && core_loaded)
      menu_entries_flush_stack(NULL, 0);
   return 0;
}

static int action_ok_core_delete_backup(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st       = menu_state_get_ptr();
   const char *backup_path          = label;
   if (!backup_path || !*backup_path)
      return -1;
   /* Delete backup file (if it exists) */
   if (path_is_valid(backup_path))
      filestream_delete(backup_path);
#ifdef HAVE_CORE_SIGNATURES
   core_install_drop_sig(backup_path);
#endif
   /* Refresh menu */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   return 0;
}

/* Do not declare this static - it is also used
 * in menu_cbs_left.c and menu_cbs_right.c */
int action_ok_core_lock(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *core_path      = path;
   bool lock                  = false;
   int ret                    = 0;
   if (!core_path || !*core_path)
      return -1;
   /* Simply toggle current lock status */
   lock = !core_info_get_core_lock(core_path, true);

   if (!core_info_set_core_lock(core_path, lock))
   {
      size_t _len;
      const char *core_name = NULL;
      core_info_t *core_info = NULL;
      char msg[128];

      /* Need to fetch core name for error message */

      /* If core is found, use display name */
      if (
             core_info_find(core_path, &core_info)
          && core_info->display_name)
         core_name = core_info->display_name;
      /* If not, use core file name */
      else
         core_name = path_basename_nocompression(core_path);

      /* Build error message */
      _len = strlcpy(msg,
            msg_hash_to_str(lock
                  ? MSG_CORE_LOCK_FAILED : MSG_CORE_UNLOCK_FAILED),
            sizeof(msg));

      if (core_name && *core_name)
         _len += strlcpy(msg + _len, core_name, sizeof(msg) - _len);

      /* Generate log + notification */
      RARCH_ERR("[Core] %s\n", msg);

      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      ret = -1;
   }

   /* Whenever lock status is changed, menu must be
    * refreshed - do this even in the event of an error,
    * since we don't want to leave the menu in an
    * undefined state */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;

   return ret;
}

#ifdef HAVE_CORE_SIGNATURES
static int action_ok_core_trust(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *msg;
   bool kept;
   /* A row built before the trust changed shows what is so now */
   menu_st->flags                  |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                    | MENU_ST_FLAG_PREVENT_POPULATE;
   /* Does nothing else unless the core is Trusted by you */
   if (!core_trust_runtime_forget(path))
      return 0;
   kept = core_trust_runtime_can_save();
   msg  = msg_hash_to_str(kept
         ? MSG_CORE_TRUST_FORGOTTEN
         : MSG_CORE_TRUST_FORGOTTEN_CANT_SAVE);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, kept
         ? MESSAGE_QUEUE_CATEGORY_INFO
         : MESSAGE_QUEUE_CATEGORY_WARNING);
   if (!kept)
      core_trust_runtime_cant_save_told();
   return 0;
}
#endif

/* Do not declare this static - it is also used
 * in menu_cbs_left.c and menu_cbs_right.c */
int action_ok_core_set_standalone_exempt(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path = path;
   bool exempt           = false;
   if (!core_path || !*core_path)
      return -1;
   /* Simply toggle current 'exempt' status */
   exempt = !core_info_get_core_standalone_exempt(core_path);
   if (!core_info_set_core_standalone_exempt(core_path, exempt))
   {
      size_t _len;
      const char *core_name  = NULL;
      core_info_t *core_info = NULL;
      char msg[128];

      /* Need to fetch core name for error message */

      /* If core is found, use display name */
      if (
             core_info_find(core_path, &core_info)
          && core_info->display_name)
         core_name = core_info->display_name;
      /* If not, use core file name */
      else
         core_name = path_basename_nocompression(core_path);

      /* Build error message */
      _len = strlcpy(msg,
            msg_hash_to_str(exempt ?
                  MSG_CORE_SET_STANDALONE_EXEMPT_FAILED :
                  MSG_CORE_UNSET_STANDALONE_EXEMPT_FAILED),
            sizeof(msg));

      if (core_name && *core_name)
         _len += strlcpy(msg + _len, core_name, sizeof(msg) - _len);

      /* Generate log + notification */
      RARCH_ERR("[Core] %s\n", msg);

      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

      return -1;
   }

   return 0;
}

static int action_ok_core_delete(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   const char *core_path = label;
   if (!core_path || !*core_path)
      return -1;
   /* Check whether core is locked */
   if (core_info_get_core_lock(core_path, true))
   {
      size_t _len;
      const char *core_name  = NULL;
      core_info_t *core_info = NULL;
      char msg[128];

      /* Need to fetch core name for notification */

      /* If core is found, use display name */
      if (
               core_info_find(core_path, &core_info)
            && core_info->display_name)
         core_name = core_info->display_name;
      /* If not, use core file name */
      else
         core_name = path_basename_nocompression(core_path);

      /* Build notification message */
      _len = strlcpy(msg, msg_hash_to_str(MSG_CORE_DELETE_DISABLED), sizeof(msg));
      if (core_name && *core_name)
         _len += strlcpy(msg + _len, core_name, sizeof(msg) - _len);

      runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

      /* We do not consider this an 'error' - we are
       * merely telling the user that this operation
       * is not currently supported */
      return 0;
   }

   /* Check if core to be deleted is currently
    * loaded - if so, unload it */
   if (retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path))
      generic_action_ok_command(CMD_EVENT_UNLOAD_CORE);

#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_release_held();
#endif
#ifdef HAVE_CORE_SIGNATURES
   core_trust_runtime_forget(core_path);
#endif

   /* Delete core file */
#if defined(ANDROID)
   /* If this is a Play Store build and the
    * core is currently installed via
    * play feature delivery, must delete
    * the core via the play feature delivery
    * interface */
   if (play_feature_delivery_enabled())
   {
      size_t _len;
      const char *core_filename = path_basename_nocompression(core_path);
      char backup_core_path[PATH_MAX_LENGTH];

      if (play_feature_delivery_core_installed(core_filename))
         play_feature_delivery_delete(core_filename);
      else
         filestream_delete(core_path);

      /* When installing cores via play feature
       * delivery, there is a low probability of
       * backup core files being left behind if
       * something interrupts the install process
       * (i.e. a crash or user exit while the
       * install task is running). To prevent the
       * accumulation of mess, additionally check
       * for and remove any such backups when deleting
       * a core */
      _len = strlcpy(backup_core_path, core_path,
            sizeof(backup_core_path));
      strlcpy(backup_core_path + _len, FILE_PATH_BACKUP_EXTENSION,
            sizeof(backup_core_path) - _len);

      if (  *backup_core_path
          && path_is_valid(backup_core_path))
         filestream_delete(backup_core_path);
   }
   else
#endif
      filestream_delete(core_path);

   /* Reload core info files
    * > Forced: a core file changed on disk */
   {
      bool refresh = true;
      command_event(CMD_EVENT_CORE_INFO_INIT, &refresh);
   }

   /* Force reload of contentless cores icons */
   menu_contentless_cores_free();

   /* Return to higher level menu */
   return action_cancel_pop_default(NULL, NULL, 0, 0);
}

static int action_ok_delete_playlist(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t       *playlist = playlist_get_cached();
   struct menu_state *menu_st = menu_state_get_ptr();
   struct menu_row_view entry;

   if (!playlist)
      return -1;

   path = playlist_get_conf_path(playlist);

   filestream_delete(path);
   gfx_thumbnail_results_forget(path);

   if (menu_st->driver_ctx->environ_cb)
      menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
               NULL, menu_st->userdata);

   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, 0, NULL, false);

   /* Ozone sidebar quick manager needs 'MENU_ACTION_CANCEL' instead
    * of 'action_cancel_pop_default' to return back to sidebar cleanly */
   return menu_entry_action(&entry, 0, MENU_ACTION_CANCEL);
}

#ifdef HAVE_NETWORKING
static int action_ok_pl_content_thumbnails(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();

   if (settings)
   {
      const char *path_dir_playlist       = settings->paths.directory_playlist;

      if (path_dir_playlist && *path_dir_playlist)
      {
         playlist_config_t playlist_config;
         char playlist_path[PATH_MAX_LENGTH];
         const char *path_dir_thumbnails     = settings->paths.directory_thumbnails;

         playlist_config.capacity            = COLLECTION_SIZE;
         playlist_config.old_format          = settings->bools.playlist_use_old_format;
         playlist_config.compress            = settings->bools.playlist_compression;
         playlist_config.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;

         fill_pathname_join_special(
               playlist_path, path_dir_playlist, label,
               sizeof(playlist_path));
         playlist_config_set_path(&playlist_config, playlist_path);

         task_push_pl_thumbnail_download(path, &playlist_config,
               path_dir_thumbnails);

         return 0;
      }
   }
   return -1;
}

static int action_ok_pl_entry_content_thumbnails(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_state *menu_st  = menu_state_get_ptr();
   playlist_t *playlist        = playlist_get_cached();
   menu_handle_t *menu         = menu_st->driver_data;
   if (!playlist || !menu)
      return -1;
   task_push_pl_entry_thumbnail_download(
         menu_st->thumbnail_path_data->system,
         playlist, menu->rpl_entry_selection_ptr,
         true, false);
   return 0;
}
#endif

static int action_ok_playlist_reset_cores(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist               = playlist_get_cached();
   playlist_config_t *playlist_config = NULL;
   if (!playlist)
      return -1;
   playlist_config = playlist_get_config(playlist);
   if (!playlist_config || !*playlist_config->path)
      return -1;
   task_push_pl_manager_reset_cores(playlist_config);
   return 0;
}

static int action_ok_playlist_clean(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   playlist_t *playlist               = playlist_get_cached();
   playlist_config_t *playlist_config = NULL;
   if (!playlist)
      return -1;
   playlist_config = playlist_get_config(playlist);
   if (!playlist_config || !*playlist_config->path)
      return -1;
   task_push_pl_manager_clean_playlist(playlist_config);
   return 0;
}

static int action_ok_file_browser_retry(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int action_ok_playlist_refresh(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   enum manual_content_scan_playlist_refresh_status stat;
   playlist_config_t *playlist_config = NULL;
   playlist_t *playlist               = playlist_get_cached();
   settings_t *settings               = config_get_ptr();
   if (!playlist || !settings)
      return -1;
   playlist_config = playlist_get_config(playlist);
   if (!playlist_config || !*playlist_config->path)
      return -1;
   if (task_dbscan_chain_refuse())
      return 0;
   stat = manual_content_scan_set_menu_from_playlist(playlist,
         settings->paths.path_content_database,
         settings->bools.show_hidden_files);
   if (stat != MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_OK)
   {
      size_t _len;
      char msg[128];
      char system_name[256];
      const char *msg_prefix  = NULL;
      const char *msg_subject = NULL;
      const char *log_text    = NULL;

      switch (stat)
      {
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_CONTENT_DIR:
            msg_prefix     = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_INVALID_CONTENT_DIR);
            msg_subject    = playlist_get_scan_content_dir(playlist);
            log_text       = "[Playlist Refresh] Invalid content directory: \"%s\".\n";
            break;
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_SYSTEM_NAME:
            {
               const char *playlist_file = NULL;
               if ((playlist_file = path_basename(playlist_config->path)))
                  fill_pathname(system_name, playlist_file, "",
                        sizeof(system_name));
               else
                  system_name[0] = '\0';

               msg_prefix  = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_INVALID_SYSTEM_NAME);
               msg_subject = system_name;
               log_text    = "[Playlist Refresh] Invalid system name: \"%s\".\n";
            }
            break;
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_CORE:
            msg_prefix     = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_INVALID_CORE);
            msg_subject    = playlist_get_default_core_name(playlist);
            log_text       = "[Playlist Refresh] Invalid core name: \"%s\".\n";
            break;
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_INVALID_DAT_FILE:
            msg_prefix     = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_INVALID_DAT_FILE);
            msg_subject    = playlist_get_scan_dat_file_path(playlist);
            log_text       = "[Playlist Refresh] Invalid arcade dat file: \"%s\".\n";
            break;
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_DAT_FILE_TOO_LARGE:
            msg_prefix     = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_DAT_FILE_TOO_LARGE);
            msg_subject    = playlist_get_scan_dat_file_path(playlist);
            log_text       = "[Playlist Refresh] Arcade dat file too large: \"%s\".\n";
            break;
         case MANUAL_CONTENT_SCAN_PLAYLIST_REFRESH_MISSING_CONFIG:
         default:
            msg_prefix     = msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_MISSING_CONFIG);
            msg_subject    = path_basename(playlist_config->path);
            log_text       = "[Playlist Refresh] No scan record found: \"%s\".\n";
            break;
      }

      /* Log errors in the event of an invalid
       * scan record */
      if (!msg_subject || !*msg_subject)
         msg_subject = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);
      _len = fill_pathname_join_special(msg, msg_prefix, msg_subject, sizeof(msg));
      RARCH_ERR(log_text, msg_subject);
      runloop_msg_queue_push(msg, _len, 1, 150, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      /* Even though this is a failure condition, we
       * let it fall-through to 0 here to suppress
       * any refreshing of the menu (this can appear
       * ugly, depending on the active menu driver...) */
   }
   else
   {
      /* Perform manual scan
       * > Since we are refreshing the playlist,
       *   additionally ensure that all pertinent
       *   'playlist_config' parameters are synchronised
       *   with the current settings struct */
      playlist_config->capacity            = COLLECTION_SIZE;
      playlist_config->old_format          = settings->bools.playlist_use_old_format;
      playlist_config->compress            = settings->bools.playlist_compression;
      playlist_config->fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
      playlist_config_set_base_content_directory(playlist_config,
            settings->bools.playlist_portable_paths ?
            settings->paths.directory_menu_content : NULL);

      task_push_manual_content_scan(false, NULL, NULL);
   }
   return 0;
}

static void action_ok_playlist_refresh_all_cb(
      const task_dbscan_chain_result_t *res, void *user_data)
{
   char msg[128];
   int  n = snprintf(msg, sizeof(msg),
         msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_ALL_DONE),
         res->ran, res->skipped, res->failed);
   /* the length written, not the one a translation asked for */
   size_t _len = n < 0 ? 0 : (size_t)n >= sizeof(msg) ? sizeof(msg) - 1 : (size_t)n;
   runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static int action_ok_playlist_refresh_all(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   task_dbscan_item_t *item = NULL;
   if (task_dbscan_chain_refuse_start())
      return 0;
   if ((item = (task_dbscan_item_t*)calloc(1, sizeof(*item))))
   {
      item->kind = TASK_DBSCAN_ITEM_REFRESH_ALL;
      task_push_dbscan_chain(item, 1, NULL,
            action_ok_playlist_refresh_all_cb, NULL);
   }
   return 0;
}

#ifdef HAVE_MIST
static int action_ok_core_steam_install(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   steam_core_dlc_list_t *core_dlc_list = NULL;
   steam_core_dlc_t *core_dlc = NULL;

   if (MIST_IS_ERROR(steam_get_core_dlcs(&core_dlc_list, true))) return 0;

   core_dlc = steam_get_core_dlc_by_name(core_dlc_list, label);
   if (core_dlc == NULL) return 0;

   steam_install_core_dlc(core_dlc);

   return 0;
}

static int action_ok_core_steam_uninstall(
      const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   steam_core_dlc_list_t *core_dlc_list = NULL;
   steam_core_dlc_t *core_dlc = NULL;

   if (MIST_IS_ERROR(steam_get_core_dlcs(&core_dlc_list, true))) return 0;

   core_dlc = steam_get_core_dlc_by_name(core_dlc_list, label);
   if (core_dlc == NULL) return 0;

#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_release_held();
#endif
   steam_uninstall_core_dlc(core_dlc);

   return 0;
}
#endif

#ifdef HAVE_NFSCLIENT
static int action_ok_nfs_browse(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   char nfs_path[PATH_MAX_LENGTH];
   const char *menu_label = NULL;

   if (!menu_displaylist_build_nfs_root(nfs_path, sizeof(nfs_path)))
   {
      runloop_msg_queue_push(
            "NFS server address not configured.",
            0, 100, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_ERROR);
      return -1;
   }

   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);
   if (string_is_equal(menu_label,
            MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST_STR))
      return generic_action_ok_displaylist_push(
            nfs_path, nfs_path, label, type, idx, entry_idx,
            ACTION_OK_DL_MANUAL_SCAN_DIR_LIST);

   filebrowser_set_type(FILEBROWSER_SELECT_FILE);
   return generic_action_ok_displaylist_push(
      nfs_path,
      nfs_path,
      msg_hash_to_str(MENU_ENUM_LABEL_FAVORITES),
      type, idx, entry_idx,
      ACTION_OK_DL_CONTENT_LIST);
}
#endif

#ifdef HAVE_SMBCLIENT
static int action_ok_smb_browse(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *settings = config_get_ptr();
   const char *menu_label = NULL;
   char smb_path[PATH_MAX_LENGTH];

   if (!settings->bools.smb_client_enable)
   {
      runloop_msg_queue_push(
            "SMB is not enabled. Enable it in Network Settings.",
            STRLEN_CONST("SMB is not enabled. Enable it in Network Settings."), 100, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_INFO);
      return -1;
   }

   if (!menu_displaylist_build_smb_root(smb_path, sizeof(smb_path)))
   {
      runloop_msg_queue_push(
            "Cannot open SMB browser: the configured path is too long.",
            STRLEN_CONST("Cannot open SMB browser: the configured path is too long."), 100, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_ERROR);
      return -1;
   }

   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);
   if (string_is_equal(menu_label,
            MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST_STR))
      return generic_action_ok_displaylist_push(
            smb_path, smb_path, label, type, idx, entry_idx,
            ACTION_OK_DL_MANUAL_SCAN_DIR_LIST);

   /* Push as a content list under the same label Load Content uses:
    * files inside then bind to the detect-core handler instead of
    * "load with current core", which fatals when no core is loaded */
   filebrowser_set_type(FILEBROWSER_SELECT_FILE);
   return generic_action_ok_displaylist_push(
      smb_path,
      smb_path,
      msg_hash_to_str(MENU_ENUM_LABEL_FAVORITES),
      FILE_TYPE_DIRECTORY,
      idx,
      entry_idx,
      ACTION_OK_DL_CONTENT_LIST);
}
#endif

typedef struct menu_cbs_ok_label
{
   enum msg_hash_enums type;
   int (*cb)(const char *path, const char *label, unsigned type,
         size_t idx, size_t entry_idx);
} menu_cbs_ok_label_t;

static enum msg_hash_enums menu_cbs_ok_label_row(const void *rows, size_t i)
{
   return ((const menu_cbs_ok_label_t*)rows)[i].type;
}

static int menu_cbs_init_bind_ok_compare_label(menu_file_list_cbs_t *cbs,
      const char *label)
{
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_LAST)
   {
      BIND_ACTION_OK(cbs, action_ok_push_video_screen_settings_list);
      return 0;
   }
#endif
#ifdef HAVE_VIDEO_WINDOWS
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_LAST)
   {
      BIND_ACTION_OK(cbs, action_ok_push_video_hdr_display_settings_list);
      return 0;
   }
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS_LAST)
   {
      BIND_ACTION_OK(cbs, action_ok_push_video_layout_display_settings_list);
      return 0;
   }
#endif

   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      const char     *str = msg_hash_to_str((enum msg_hash_enums)cbs->enum_idx);

      if (str)
      {
         if (string_ends_with_size(str, "input_binds_list",
                  strlen(str),
                  STRLEN_CONST("input_binds_list")))
         {
            unsigned i;
            unsigned first_char = atoi(&str[0]);

            for (i = 0; i < MAX_USERS; i++)
            {
               if (first_char != ((i+1)))
                  continue;

               BIND_ACTION_OK(cbs, action_ok_push_user_binds_list);
               return 0;
            }
         }
      }
   }

   if (menu_setting_get_browser_selection_type(cbs->setting) == ST_DIR)
   {
      BIND_ACTION_OK(cbs, action_ok_push_filebrowser_list_dir_select);
      return 0;
   }

   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      static uint16_t buckets[512];
      static menu_label_index_t ix = MENU_LABEL_INDEX(buckets);
      int row;
      static const menu_cbs_ok_label_t ok_list[] = {
#ifdef HAVE_PYROWAVE
         {MENU_ENUM_LABEL_PYROWAVE_SEND, action_ok_pyrowave_send},
         {MENU_ENUM_LABEL_PYROWAVE_ACCEPT, action_ok_pyrowave_accept},
         {MENU_ENUM_LABEL_PYROWAVE_DECLINE, action_ok_pyrowave_decline},
         {MENU_ENUM_LABEL_PYROWAVE_STOP, action_ok_pyrowave_stop},
#endif
         {MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING,          action_ok_start_recording},
         {MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING,          action_ok_start_streaming},
         {MENU_ENUM_LABEL_QUICK_MENU_STOP_RECORDING,           action_ok_stop_recording},
         {MENU_ENUM_LABEL_QUICK_MENU_STOP_STREAMING,           action_ok_stop_streaming},
#ifdef HAVE_CHEATS
         {MENU_ENUM_LABEL_CHEAT_ADD_NEW_TOP,                   action_ok_cheat_add_top},
         {MENU_ENUM_LABEL_CHEAT_RELOAD_CHEATS,                 action_ok_cheat_reload_cheats},
         {MENU_ENUM_LABEL_CHEAT_ADD_NEW_BOTTOM,                action_ok_cheat_add_bottom},
         {MENU_ENUM_LABEL_CHEAT_DELETE_ALL,                    action_ok_cheat_delete_all},
         {MENU_ENUM_LABEL_CHEAT_ADD_NEW_AFTER,                 action_ok_cheat_add_new_after},
         {MENU_ENUM_LABEL_CHEAT_ADD_NEW_BEFORE,                action_ok_cheat_add_new_before},
         {MENU_ENUM_LABEL_CHEAT_COPY_AFTER,                    action_ok_cheat_copy_after},
         {MENU_ENUM_LABEL_CHEAT_COPY_BEFORE,                   action_ok_cheat_copy_before},
         {MENU_ENUM_LABEL_CHEAT_DELETE,                        action_ok_cheat_delete},
#endif
         {MENU_ENUM_LABEL_RUN_MUSIC,                           action_ok_audio_run},
         {MENU_ENUM_LABEL_INPUT_BT_PAIR,                       action_ok_input_bt_pair},
         {MENU_ENUM_LABEL_INPUT_DEVICE_IGNORE,                 action_ok_input_device_ignore},
         {MENU_ENUM_LABEL_INPUT_DEVICE_UNIGNORE,               action_ok_input_device_unignore},
#ifdef HAVE_WINUSB_BIND
         {MENU_ENUM_LABEL_INPUT_DS3_ENABLE,                    action_ok_input_ds3_enable},
         {MENU_ENUM_LABEL_INPUT_DS3_RESTORE,                   action_ok_input_ds3_restore},
         {MENU_ENUM_LABEL_INPUT_GCA_ENABLE,                    action_ok_input_gca_enable},
         {MENU_ENUM_LABEL_INPUT_XID_ENABLE,                    action_ok_input_xid_enable},
#endif
#ifdef HAVE_AUDIOMIXER
         {MENU_ENUM_LABEL_ADD_TO_MIXER_AND_COLLECTION,         action_ok_audio_add_to_mixer_and_collection},
         {MENU_ENUM_LABEL_ADD_TO_MIXER_AND_COLLECTION_AND_PLAY,action_ok_audio_add_to_mixer_and_collection_and_play},
         {MENU_ENUM_LABEL_ADD_TO_MIXER,                        action_ok_audio_add_to_mixer},
         {MENU_ENUM_LABEL_ADD_TO_MIXER_AND_PLAY,               action_ok_audio_add_to_mixer_and_play},
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {MENU_ENUM_LABEL_VIDEO_SHADER_PASS,                   action_ok_shader_pass},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET,                 action_ok_shader_preset},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND,         action_ok_shader_preset_prepend},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND,          action_ok_shader_preset_append},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS,             action_ok_shader_parameters},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PARAMETERS,      action_ok_shader_parameters},
         {MENU_ENUM_LABEL_SHADER_APPLY_CHANGES,                action_ok_shader_apply_changes},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_MANAGER,         action_ok_shader_preset_manager},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CURRENT,    action_ok_shader_preset_save_current},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS,         action_ok_shader_preset_save_as},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL,     action_ok_shader_preset_save_global},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CORE,       action_ok_shader_preset_save_core},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_PARENT,     action_ok_shader_preset_save_parent},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GAME,       action_ok_shader_preset_save_game},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GLOBAL,   action_ok_shader_preset_remove_global},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_CORE,     action_ok_shader_preset_remove_core},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_PARENT,   action_ok_shader_preset_remove_parent},
         {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GAME,     action_ok_shader_preset_remove_game},
#ifdef HAVE_NETWORKING
         {MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS,                 action_ok_update_shaders_glsl},
         {MENU_ENUM_LABEL_UPDATE_CG_SHADERS,                   action_ok_update_shaders_cg},
         {MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS,                action_ok_update_shaders_slang},
#endif
#endif
#ifdef HAVE_AUDIOMIXER
         {MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS,                action_ok_push_audio_mixer_settings_list},
#endif
#ifdef HAVE_NETWORKING
         {MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT,               action_ok_core_content_list},
         {MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS,          action_ok_core_content_dirs_list},
         {MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES,          action_ok_core_system_files_list},
         {MENU_ENUM_LABEL_CORE_UPDATER_LIST,                   action_ok_core_updater_list},
         {MENU_ENUM_LABEL_UPDATE_INSTALLED_CORES,              action_ok_update_installed_cores},
#if defined(ANDROID)
         {MENU_ENUM_LABEL_SWITCH_INSTALLED_CORES_PFD,          action_ok_switch_installed_cores_pfd},
#endif
         {MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST,          action_ok_pl_thumbnails_updater_list},
         {MENU_ENUM_LABEL_DOWNLOAD_PL_ENTRY_THUMBNAILS,        action_ok_pl_entry_content_thumbnails},
         {MENU_ENUM_LABEL_UPDATE_LAKKA,                        action_ok_lakka_list},
         {MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS,               action_ok_push_netplay_refresh_rooms},
#ifdef HAVE_NETPLAYDISCOVERY
         {MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN,                 action_ok_push_netplay_refresh_lan},
#endif
#endif
#if defined(HAVE_LIBNX)
         {MENU_ENUM_LABEL_SWITCH_CPU_PROFILE,                  action_ok_push_default},
#endif
         {MENU_ENUM_LABEL_MENU_WALLPAPER,                      action_ok_menu_wallpaper},
         {MENU_ENUM_LABEL_FILE_BROWSER_CORE,                   action_ok_load_core},
         {MENU_ENUM_LABEL_FILE_BROWSER_CORE_SELECT_FROM_COLLECTION,action_ok_core_deferred_set},
         {MENU_ENUM_LABEL_FILE_BROWSER_CORE_SELECT_FROM_COLLECTION_CURRENT_CORE,action_ok_core_deferred_set},
         {MENU_ENUM_LABEL_CORE_LIST_UNLOAD,                    action_ok_unload_core},
         {MENU_ENUM_LABEL_START_CORE,                          action_ok_start_core},
#ifdef HAVE_REMOTE_RETROPAD
         {MSG_REMOTE_PAD_FIND, action_ok_remote_pad_find},
         {MSG_REMOTE_PAD_NEARBY, action_ok_remote_pad_nearby},
         {MSG_REMOTE_PAD_ADDRESS, action_ok_remote_pad_address},
         {MSG_REMOTE_PAD_RECENT,  action_ok_remote_pad_recent},
         {MSG_REMOTE_PAD_NAME, action_ok_remote_pad_name},
         {MSG_REMOTE_PAD_AUTO_ON, action_ok_remote_pad_auto},
         {MSG_REMOTE_PAD_AUTO_OFF, action_ok_remote_pad_auto},
         {MSG_REMOTE_PAD_FORGET,  action_ok_remote_pad_forget},
         {MSG_REMOTE_PAD_ENABLE,  action_ok_remote_pad_player},
         {MSG_REMOTE_PAD_DISABLE, action_ok_remote_pad_player},
#ifdef HAVE_OVERLAY
         {MSG_REMOTE_PAD_CURRENT, action_ok_remote_pad_layout},
#endif
#ifdef HAVE_RQR
         {MSG_REMOTE_PAD_SCAN, action_ok_remote_pad_scan},
         {MSG_REMOTE_PAD_SHOW, action_ok_remote_pad_show},
#endif
#endif
         {MENU_ENUM_LABEL_START_VIDEO_PROCESSOR,               action_ok_start_video_processor_core},
         {MENU_ENUM_LABEL_OPEN_ARCHIVE_DETECT_CORE,            action_ok_open_archive_detect_core},
         {MENU_ENUM_LABEL_OPEN_ARCHIVE,                        action_ok_open_archive},
         {MENU_ENUM_LABEL_LOAD_ARCHIVE_DETECT_CORE,            action_ok_load_archive_detect_core},
         {MENU_ENUM_LABEL_LOAD_ARCHIVE,                        action_ok_load_archive},
         {MENU_ENUM_LABEL_CUSTOM_BIND_ALL,                     action_ok_lookup_setting},
         {MENU_ENUM_LABEL_SAVE_STATE,                          action_ok_save_state},
         {MENU_ENUM_LABEL_LOAD_STATE,                          action_ok_load_state},
         {MENU_ENUM_LABEL_UNDO_LOAD_STATE,                     action_ok_undo_load_state},
         {MENU_ENUM_LABEL_UNDO_SAVE_STATE,                     action_ok_undo_save_state},
         {MENU_ENUM_LABEL_RECORD_REPLAY,                       action_ok_record_replay},
         {MENU_ENUM_LABEL_PLAY_REPLAY,                         action_ok_play_replay},
         {MENU_ENUM_LABEL_HALT_REPLAY,                         action_ok_halt_replay},
         {MENU_ENUM_LABEL_RESUME_CONTENT,                      action_ok_resume_content},
         {MENU_ENUM_LABEL_DISK_INSERT_PENDING,                 action_ok_resume_content},
         {MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST,           action_ok_add_to_favorites_playlist},
         {MENU_ENUM_LABEL_ADD_ENTRY_TO_PLAYLIST,               action_ok_add_entry_to_playlist},
         {MENU_ENUM_LABEL_ADD_ENTRY_TO_PLAYLIST_QUICKMENU,     action_ok_add_entry_to_playlist_quickmenu},
         {MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST,                 action_ok_add_entry_to_new_playlist},
         {MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST_QUICKMENU,       action_ok_add_entry_to_new_playlist},
         {MENU_ENUM_LABEL_SET_CORE_ASSOCIATION,                action_ok_set_core_association},
         {MENU_ENUM_LABEL_RESET_CORE_ASSOCIATION,              action_ok_reset_core_association},
         {MENU_ENUM_LABEL_ADD_TO_FAVORITES,                    action_ok_add_to_favorites},
         {MENU_ENUM_LABEL_RESTART_CONTENT,                     action_ok_restart_content},
         {MENU_ENUM_LABEL_TAKE_SCREENSHOT,                     action_ok_screenshot},
         {MENU_ENUM_LABEL_RENAME_ENTRY,                        action_ok_rename_entry},
         {MENU_ENUM_LABEL_DELETE_ENTRY,                        action_ok_delete_entry},
         {MENU_ENUM_LABEL_MENU_DISABLE_KIOSK_MODE,             action_ok_disable_kiosk_mode},
         {MENU_ENUM_LABEL_XMB_MAIN_MENU_ENABLE_SETTINGS,       action_ok_enable_settings},
         {MENU_ENUM_LABEL_SHOW_WIMP,                           action_ok_show_wimp},
         {MENU_ENUM_LABEL_QUIT_RETROARCH,                      action_ok_quit},
         {MENU_ENUM_LABEL_CLOSE_CONTENT,                       action_ok_close_content},
         {MENU_ENUM_LABEL_SAVE_NEW_CONFIG,                     action_ok_save_new_config},
         {MENU_ENUM_LABEL_SAVE_MAIN_CONFIG,                    action_ok_save_main_config},
         {MENU_ENUM_LABEL_SAVE_AS_CONFIG,                      action_ok_save_as_config},
         {MENU_ENUM_LABEL_HELP,                                action_ok_help},
#ifdef HAVE_CHEATS
         {MENU_ENUM_LABEL_CHEAT_FILE_LOAD,                     action_ok_cheat_file},
         {MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND,              action_ok_cheat_file_append},
#ifdef HAVE_NETWORKING
         {MENU_ENUM_LABEL_UPDATE_CHEATS,                       action_ok_update_cheats},
#endif
         {MENU_ENUM_LABEL_CHEAT_ADD_MATCHES,                   cheat_manager_add_matches},
#endif
         {MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN,                    action_ok_audio_dsp_plugin},
         {MENU_ENUM_LABEL_VIDEO_FILTER,                        action_ok_video_filter},
         {MENU_ENUM_LABEL_OVERLAY_PRESET,                      action_ok_overlay_preset},
         {MENU_ENUM_LABEL_OSK_OVERLAY_PRESET,                  action_ok_osk_overlay_preset},
         {MENU_ENUM_LABEL_RECORD_CONFIG,                       action_ok_record_configfile},
         {MENU_ENUM_LABEL_STREAM_CONFIG,                       action_ok_stream_configfile},
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         {MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH,            action_ok_vulkan_driver},
#endif
#ifdef HAVE_RGUI
         {MENU_ENUM_LABEL_RGUI_MENU_THEME_PRESET,              action_ok_rgui_menu_theme_preset},
#endif
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR,             action_ok_push_manual_content_scan_dir_list},
         {MENU_ENUM_LABEL_SCAN_METHOD,                         action_ok_scan_method},
         {MENU_ENUM_LABEL_SCAN_USE_DB,                         action_ok_scan_use_db},
         {MENU_ENUM_LABEL_SCAN_DB_SELECT,                      action_ok_scan_db_select},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME,     action_ok_manual_content_scan_system_name},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_CORE_NAME,       action_ok_manual_content_scan_core_name},
         {MENU_ENUM_LABEL_VIDEO_SHADER_NUM_PASSES,             action_ok_video_shader_num_passes_dropdown_box_list},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE,        action_ok_manual_content_scan_dat_file},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_START,           action_ok_manual_content_scan_start},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE, action_ok_playlist_label_display_mode},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE,action_ok_playlist_right_thumbnail_mode},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE,action_ok_playlist_left_thumbnail_mode},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_FOLDER, action_ok_playlist_view_folder},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_SORT, action_ok_playlist_view_sort},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_GROUP, action_ok_playlist_view_group},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_EDIT, action_ok_playlist_view_edit},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE,          action_ok_playlist_sort_mode},
#ifdef HAVE_NETWORKING
         {MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES,              action_ok_update_core_info_files},
         {MENU_ENUM_LABEL_UPDATE_OVERLAYS,                     action_ok_update_overlays},
         {MENU_ENUM_LABEL_UPDATE_DATABASES,                    action_ok_update_databases},
         {MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES,          action_ok_update_autoconfig_profiles},
         {MENU_ENUM_LABEL_UPDATE_ASSETS,                       action_ok_update_assets},
#ifdef HAVE_OZONE
         {MSG_OZONE_JOIN_ADDRESS,                              action_ok_netplay_enter_address},
         {MSG_OZONE_FILTER_CLEAR,                              action_ok_clear_room_filters},
#endif
         {MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST,                 action_ok_netplay_enable_host},
         {MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT,               action_ok_netplay_enable_client},
         {MENU_ENUM_LABEL_NETPLAY_DISCONNECT,                  action_ok_netplay_disconnect},
#endif
#ifdef HAVE_SMBCLIENT
         {MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS,                 action_ok_push_smb_client_settings_list},
         {MENU_ENUM_LABEL_SMB_CLIENT_BROWSE,                   action_ok_smb_browse},
#endif
#ifdef HAVE_NFSCLIENT
         {MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS,                 action_ok_push_nfs_client_settings_list},
         {MENU_ENUM_LABEL_NFS_CLIENT_BROWSE,                   action_ok_nfs_browse},
#endif
         {MENU_ENUM_LABEL_CORE_DELETE,                         action_ok_core_delete},
         {MENU_ENUM_LABEL_CORE_CREATE_BACKUP,                  action_ok_core_create_backup},
         {MENU_ENUM_LABEL_DELETE_PLAYLIST,                     action_ok_delete_playlist},
#ifdef HAVE_CHEEVOS
         {MENU_ENUM_LABEL_CHEEVOS_MENU_SUBMENU,                action_ok_push_achievements_submenu},
         {MENU_ENUM_LABEL_ACHIEVEMENT_PAUSE_MENU,              action_ok_push_default},
         {MENU_ENUM_LABEL_ACHIEVEMENT_PAUSE,                   action_ok_cheevos_toggle_hardcore_mode},
         {MENU_ENUM_LABEL_ACHIEVEMENT_PAUSE_CANCEL,            action_ok_close_submenu},
         {MENU_ENUM_LABEL_ACHIEVEMENT_RESUME,                  action_ok_cheevos_toggle_hardcore_mode},
         {MENU_ENUM_LABEL_ACHIEVEMENT_RESUME_CANCEL,           action_ok_close_submenu },
         {MENU_ENUM_LABEL_ACHIEVEMENT_RESUME_REQUIRES_RELOAD,  action_ok_close_submenu },
#endif
#ifdef HAVE_MICROPHONE
         {MENU_ENUM_LABEL_MICROPHONE_SETTINGS,                 action_ok_push_microphone_settings_list},
#endif
         {MENU_ENUM_LABEL_CORE_INFORMATION,                    action_ok_push_core_information_list},
         {MENU_ENUM_LABEL_CORE_MANAGER_ENTRY,                  action_ok_push_core_information_list},
#ifdef HAVE_MIST
         {MENU_ENUM_LABEL_CORE_MANAGER_STEAM_ENTRY,            action_ok_push_core_information_steam_list},
#endif
         {MENU_ENUM_LABEL_CORE_RESTORE_BACKUP_LIST,            action_ok_push_core_restore_backup_list},
         {MENU_ENUM_LABEL_CORE_DELETE_BACKUP_LIST,             action_ok_push_core_delete_backup_list},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS,           action_ok_push_playlist_manager_settings},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_RESET_CORES,        action_ok_playlist_reset_cores},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_CLEAN_PLAYLIST,     action_ok_playlist_clean},
         {MENU_ENUM_LABEL_VALUE_FILE_BROWSER_RETRY,            action_ok_file_browser_retry},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST,   action_ok_playlist_refresh},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_ALL_PLAYLISTS, action_ok_playlist_refresh_all},
         {MENU_ENUM_LABEL_ACCOUNTS_RETRO_ACHIEVEMENTS,         action_ok_push_accounts_cheevos_list},
#ifdef HAVE_LAKKA
         {MENU_ENUM_LABEL_EJECT_DISC,                          action_ok_push_eject_disc},
#endif
         {MENU_ENUM_LABEL_SHADER_OPTIONS,                      action_ok_push_default},
         {MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS,                  action_ok_push_default},
         {MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS,        action_ok_push_default},
         {MENU_ENUM_LABEL_DISC_INFORMATION,                    action_ok_push_default},
         {MENU_ENUM_LABEL_SYSTEM_INFORMATION,                  action_ok_push_default},
         {MENU_ENUM_LABEL_DISPLAY_INFORMATION,                 action_ok_push_default},
         {MENU_ENUM_LABEL_DISPLAY_EDID_INFORMATION,            action_ok_push_default},
         {MENU_ENUM_LABEL_INPUT_INFORMATION,                   action_ok_push_default},
         {MENU_ENUM_LABEL_NETWORK_INFORMATION,                 action_ok_push_default},
         {MENU_ENUM_LABEL_ACHIEVEMENT_LIST,                    action_ok_push_default},
         {MENU_ENUM_LABEL_DISK_OPTIONS,                        action_ok_push_default},
         {MENU_ENUM_LABEL_SETTINGS,                            action_ok_push_default},
         {MENU_ENUM_LABEL_FRONTEND_COUNTERS,                   action_ok_push_default},
         {MENU_ENUM_LABEL_CORE_COUNTERS,                       action_ok_push_default},
         {MENU_ENUM_LABEL_ONLINE_UPDATER,                      action_ok_push_default},
         {MENU_ENUM_LABEL_NETPLAY,                             action_ok_push_default},
         {MENU_ENUM_LABEL_LOAD_CONTENT_LIST,                   action_ok_push_default},
         {MENU_ENUM_LABEL_ADD_CONTENT_LIST,                    action_ok_push_default},
         {MENU_ENUM_LABEL_CONFIGURATIONS_LIST,                 action_ok_push_default},
         {MENU_ENUM_LABEL_INFORMATION_LIST,                    action_ok_push_default},
         {MENU_ENUM_LABEL_INFORMATION,                         action_ok_push_default},
         {MENU_ENUM_LABEL_CONTENT_SETTINGS,                    action_ok_push_default},
         {MENU_ENUM_LABEL_LOAD_CONTENT_SPECIAL,                action_ok_push_filebrowser_list_file_select},
         {MENU_ENUM_LABEL_SCAN_DIRECTORY,                      action_ok_scan_directory_list},
         {MENU_ENUM_LABEL_SCAN_FILE,                           action_ok_push_scan_file},
         {MENU_ENUM_LABEL_FAVORITES,                           action_ok_push_content_list},
         {MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR,      action_ok_push_random_dir},
         {MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST,    action_ok_push_downloads_dir},
         {MENU_ENUM_LABEL_DETECT_CORE_LIST_OK,                 action_ok_file_load_detect_core},
         {MENU_ENUM_LABEL_DETECT_CORE_LIST_OK_CURRENT_CORE,    action_ok_file_load_current_core},
         {MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY,                action_ok_push_generic_list},
         {MENU_ENUM_LABEL_DATABASE_MANAGER_LIST,               action_ok_push_generic_list},
#ifdef HAVE_CHEATS
         {MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES,                 action_ok_cheat_apply_changes},
         {MENU_ENUM_LABEL_CHEAT_FILE_SAVE_AS,                  action_ok_cheat_file_save_as},
#endif
         {MENU_ENUM_LABEL_REMAP_FILE_LOAD,                     action_ok_remap_file},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_AS,                  action_ok_remap_file_save_as},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_CORE,                action_ok_remap_file_save_core},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_CONTENT_DIR,         action_ok_remap_file_save_content_dir},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_GAME,                action_ok_remap_file_save_game},
         {MENU_ENUM_LABEL_REMAP_FILE_REMOVE_CORE,              action_ok_remap_file_remove_core},
         {MENU_ENUM_LABEL_REMAP_FILE_REMOVE_CONTENT_DIR,       action_ok_remap_file_remove_content_dir},
         {MENU_ENUM_LABEL_REMAP_FILE_REMOVE_GAME,              action_ok_remap_file_remove_game},
         {MENU_ENUM_LABEL_REMAP_FILE_RESET,                    action_ok_remap_file_reset},
         {MENU_ENUM_LABEL_VIDEO_GAME_LAYOUTS_SAVE,             action_ok_video_game_layouts_save},
         {MENU_ENUM_LABEL_VIDEO_GAME_LAYOUTS_REMOVE,           action_ok_video_game_layouts_remove},
         {MENU_ENUM_LABEL_INPUT_REMAP_FIND,                    action_ok_input_remap_find},
         {MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS,              action_ok_push_input_port_controllers_list},
         {MENU_ENUM_LABEL_INPUT_PORT_ANALOG,              action_ok_push_input_port_controllers_list},
         {MENU_ENUM_LABEL_INPUT_PORT_OPTIONS,              action_ok_push_input_port_controllers_list},
         {MENU_ENUM_LABEL_INPUT_PORT_PERIPHERALS,              action_ok_push_input_port_controllers_list},
         {MENU_ENUM_LABEL_INPUT_PLAYS_AS_ADD,                  action_ok_input_plays_as_add_dropdown_box_list},
         {MENU_ENUM_LABEL_REMAP_FILE_FLUSH,                    action_ok_remap_file_flush},
         {MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD,                  action_ok_override_file},
         {MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS,               action_ok_override_file_save_as},
         {MENU_ENUM_LABEL_OVERRIDE_UNLOAD,                     action_ok_override_unload},
         {MENU_ENUM_LABEL_PLAYLISTS_TAB,                       action_ok_content_collection_list},
         {MENU_ENUM_LABEL_DISK_IMAGE_APPEND,                   action_ok_disk_image_append_list},
         {MENU_ENUM_LABEL_SUBSYSTEM_ADD,                       action_ok_subsystem_add_list},
         {MENU_ENUM_LABEL_SESSION_ADD_ROM,                     action_ok_session_add_rom_list},
         {MENU_ENUM_LABEL_SESSION_CLEAR,                       action_ok_session_clear},
         {MENU_ENUM_LABEL_SESSION_START,                       action_ok_session_start},
         {MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT,          action_ok_session_start_with_content},
#ifdef _3DS
         {MENU_ENUM_LABEL_MENU_BOTTOM_SETTINGS,                action_ok_menu_bottom_list},
#endif
         {MENU_ENUM_LABEL_FILE_BROWSER_OPEN_UWP_PERMISSIONS,   action_ok_open_uwp_permission_settings},
         {MENU_ENUM_LABEL_FILE_BROWSER_OPEN_PICKER,            action_ok_open_picker},
#ifdef HAVE_BLUETOOTH
         {MENU_ENUM_LABEL_BLUETOOTH_SETTINGS,                  action_ok_bluetooth_list},
         {MENU_ENUM_LABEL_BLUETOOTH_SCAN,                      action_ok_bluetooth_scan},
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
         {MENU_ENUM_LABEL_WIFI_SETTINGS,                       action_ok_wifi_list},
         {MENU_ENUM_LABEL_WIFI_NETWORK_SCAN,                   action_ok_wifi_networks_list},
         {MENU_ENUM_LABEL_WIFI_DISCONNECT,                     action_ok_wifi_disconnect},
#endif
         {MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM,                action_ok_netplay_connect_room},
#endif
#ifdef HAVE_LAKKA_SWITCH
         {MENU_ENUM_LABEL_LAKKA_SWITCH_OPTIONS,                action_ok_lakka_switch_options},
         {MENU_ENUM_LABEL_REBOOT_PAYLOAD,                      action_ok_reboot_payload},
#endif
         {MENU_ENUM_LABEL_SCREEN_RESOLUTION,                   action_ok_video_resolution},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE,       action_ok_playlist_default_core},
#ifdef HAVE_MIST
         {MENU_ENUM_LABEL_STEAM_SETTINGS,                      action_ok_steam_settings_list},
         {MENU_ENUM_LABEL_CORE_MANAGER_STEAM_LIST,             action_ok_push_core_manager_steam_list},
         {MENU_ENUM_LABEL_CORE_STEAM_INSTALL,                  action_ok_core_steam_install},
         {MENU_ENUM_LABEL_CORE_STEAM_UNINSTALL,                action_ok_core_steam_uninstall},
#endif
         {MENU_ENUM_LABEL_EXPLORE_TAB,                         action_ok_push_default},
         {MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB,               action_ok_push_default},
      };

      if (ok_dl_find((enum msg_hash_enums)cbs->enum_idx) >= 0)
      {
         BIND_ACTION_OK(cbs, action_ok_dl_from_map);
         return 0;
      }

      if ((row = menu_enum_index_find(&ix, ok_list, ARRAY_SIZE(ok_list),
               menu_cbs_ok_label_row, (enum msg_hash_enums)cbs->enum_idx)) >= 0)
      {
         BIND_ACTION_OK(cbs, ok_list[row].cb);
         return 0;
      }
   }
   else
   {
      static uint16_t slots[128];
      static menu_label_index_t ix = MENU_LABEL_INDEX(slots);
      int row;
      static const menu_cbs_ok_label_t ok_list[] = {
         {MENU_ENUM_LABEL_OPEN_ARCHIVE_DETECT_CORE,            action_ok_open_archive_detect_core},
         {MENU_ENUM_LABEL_OPEN_ARCHIVE,                        action_ok_open_archive},
         {MENU_ENUM_LABEL_LOAD_ARCHIVE_DETECT_CORE,            action_ok_load_archive_detect_core},
         {MENU_ENUM_LABEL_LOAD_ARCHIVE,                        action_ok_load_archive},
         {MENU_ENUM_LABEL_CHEAT_FILE_LOAD,                     action_ok_cheat_file},
         {MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND,              action_ok_cheat_file_append},
         {MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN,                    action_ok_audio_dsp_plugin},
         {MENU_ENUM_LABEL_VIDEO_FILTER,                        action_ok_video_filter},
         {MENU_ENUM_LABEL_OVERLAY_PRESET,                      action_ok_overlay_preset},
         {MENU_ENUM_LABEL_OSK_OVERLAY_PRESET,                  action_ok_osk_overlay_preset},
         {MENU_ENUM_LABEL_REMAP_FILE_LOAD,                     action_ok_remap_file},
         {MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD,                  action_ok_override_file},
         {MENU_ENUM_LABEL_RECORD_CONFIG,                       action_ok_record_configfile},
         {MENU_ENUM_LABEL_STREAM_CONFIG,                       action_ok_stream_configfile},
         {MENU_ENUM_LABEL_RGUI_MENU_THEME_PRESET,              action_ok_rgui_menu_theme_preset},
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         {MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH,            action_ok_vulkan_driver},
#endif
         {MENU_ENUM_LABEL_ACCOUNTS_RETRO_ACHIEVEMENTS,         action_ok_push_accounts_cheevos_list},
         {MENU_ENUM_LABEL_FAVORITES,                           action_ok_push_content_list},
         {MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST,    action_ok_push_downloads_dir},
         {MENU_ENUM_LABEL_DETECT_CORE_LIST_OK,                 action_ok_file_load_detect_core},
#ifdef HAVE_CHEATS
         {MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES,                 action_ok_cheat_apply_changes},
         {MENU_ENUM_LABEL_CHEAT_FILE_SAVE_AS,                  action_ok_cheat_file_save_as},
#endif
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_CORE,                action_ok_remap_file_save_core},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_CONTENT_DIR,         action_ok_remap_file_save_content_dir},
         {MENU_ENUM_LABEL_REMAP_FILE_SAVE_GAME,                action_ok_remap_file_save_game},
         {MENU_ENUM_LABEL_DISK_IMAGE_APPEND,                   action_ok_disk_image_append_list},
         {MENU_ENUM_LABEL_SUBSYSTEM_ADD,                       action_ok_subsystem_add_list},
         {MENU_ENUM_LABEL_SESSION_SETUP,                       action_ok_dl_from_map},
         {MENU_ENUM_LABEL_SESSION_CORE,                        action_ok_dl_from_map},
         {MENU_ENUM_LABEL_SESSION_ADD_ROM,                     action_ok_session_add_rom_list},
         {MENU_ENUM_LABEL_SESSION_CLEAR,                       action_ok_session_clear},
         {MENU_ENUM_LABEL_SESSION_START,                       action_ok_session_start},
         {MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT,          action_ok_session_start_with_content},
         {MENU_ENUM_LABEL_SCREEN_RESOLUTION,                   action_ok_video_resolution},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE,       action_ok_playlist_default_core},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE, action_ok_playlist_label_display_mode},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE,action_ok_playlist_right_thumbnail_mode},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE,action_ok_playlist_left_thumbnail_mode},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_FOLDER, action_ok_playlist_view_folder},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_SORT, action_ok_playlist_view_sort},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_EDIT, action_ok_playlist_view_edit},
         {MENU_ENUM_LABEL_PLAYLIST_VIEW_GROUP, action_ok_playlist_view_group},
         {MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE,          action_ok_playlist_sort_mode},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME,     action_ok_manual_content_scan_system_name},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_CORE_NAME,       action_ok_manual_content_scan_core_name},
         {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE,        action_ok_manual_content_scan_dat_file},
      };

      if ((row = menu_label_index_find(&ix, ok_list, ARRAY_SIZE(ok_list),
               menu_cbs_ok_label_row, label)) >= 0)
      {
         BIND_ACTION_OK(cbs, ok_list[row].cb);
         return 0;
      }
   }

   return -1;
}

static int menu_cbs_init_bind_ok_compare_type(menu_file_list_cbs_t *cbs,
      const char *label, const char *menu_label, unsigned type)
{
   if (type == MENU_SET_CDROM_LIST)
   {
      BIND_ACTION_OK(cbs, action_ok_dump_cdrom);
   }
#ifdef HAVE_LAKKA
   else if (type == MENU_SET_EJECT_DISC)
   {
      BIND_ACTION_OK(cbs, action_ok_eject_disc);
   }
#endif
   else if (type == MENU_SET_CDROM_INFO)
   {
      BIND_ACTION_OK(cbs, action_ok_cdrom_info_list);
   }
   else if (type == MENU_SET_LOAD_CDROM_LIST)
   {
      BIND_ACTION_OK(cbs, action_ok_load_cdrom);
   }
   else if (type == MENU_SETTINGS_CUSTOM_BIND_KEYBOARD ||
         type == MENU_SETTINGS_CUSTOM_BIND)
   {
      BIND_ACTION_OK(cbs, action_ok_lookup_setting);
   }
#ifdef HAVE_AUDIOMIXER
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_action_play);
   }
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_action_play_looped);
   }
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_action_play_sequential);
   }
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_action_remove);
   }
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_action_stop);
   }
   else if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN
      && type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_END)
   {
      BIND_ACTION_OK(cbs, action_ok_mixer_stream_actions);
   }
#endif
   else if (type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
         && type <= MENU_SETTINGS_REMAPPING_PORT_END)
   {
      BIND_ACTION_OK(cbs, action_ok_remappings_port_list);
   }
   else if (type >= MENU_SETTINGS_SHADER_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PARAMETER_LAST)
   {
      BIND_ACTION_OK(cbs, action_ok_shader_parameter_dropdown_box_list);
   }
   else if (type >= MENU_SETTINGS_SHADER_PRESET_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PRESET_PARAMETER_LAST)
   {
      BIND_ACTION_OK(cbs, action_ok_shader_parameter_dropdown_box_list);
   }
   else if (type >= MENU_SETTINGS_CHEAT_BEGIN
         && type <= MENU_SETTINGS_CHEAT_END)
   {
      BIND_ACTION_OK(cbs, action_ok_cheat);
   }
   else if (   (type >= MENU_SETTINGS_CORE_OPTION_START)
            && (type < MENU_SETTINGS_CHEEVOS_START))
   {
      BIND_ACTION_OK(cbs, action_ok_core_option_dropdown_list);
   }
   else if (   (type >= MENU_SETTINGS_INPUT_DESC_BEGIN)
            && (type <= MENU_SETTINGS_INPUT_DESC_END))
   {
      BIND_ACTION_OK(cbs, action_ok_input_description_dropdown_box_list);
   }
   else if (   (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN)
            && (type <= MENU_SETTINGS_INPUT_DESC_KBD_END))
   {
      BIND_ACTION_OK(cbs, action_ok_input_description_kbd_dropdown_box_list);
   }
   else if (   (type >= MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN)
            && (type <= MENU_SETTINGS_INPUT_PLAYS_AS_END))
   {
      BIND_ACTION_OK(cbs, action_ok_input_plays_as_dropdown_box_list);
   }
   else if (   (type >= MENU_SETTINGS_SESSION_SLOT_BASE)
            && (type <= MENU_SETTINGS_SESSION_SLOT_LAST))
   {
      BIND_ACTION_OK(cbs, action_ok_session_add_rom_list);
   }
   else
   {
      switch (type)
      {
         case MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_setting_core_options_item);
            break;
         case MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM_SPECIAL:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_setting_core_options_item_special);
            break;
         case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM_SPECIAL:
            BIND_ACTION_OK(cbs, generic_action_ok_dropdown_setting);
            break;
         case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_setting_uint_item_special);
            break;
         case MENU_SETTING_DROPDOWN_ITEM:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_video_shader_param);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PRESET_PARAM:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_video_shader_preset_param);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_RESOLUTION:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_resolution);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_CRT_SUPER_RESOLUTION:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_crt_super_resolution);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_HEADSET_REFRESH_RATE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_headset_refresh_rate);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SCREEN_SHADER:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_video_screen_shader);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_NUM_PASS:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_video_shader_num_pass);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_DEFAULT_CORE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_playlist_default_core);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LABEL_DISPLAY_MODE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_playlist_label_display_mode);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_RIGHT_THUMBNAIL_MODE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_playlist_right_thumbnail_mode);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LEFT_THUMBNAIL_MODE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_playlist_left_thumbnail_mode);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_SORT:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_GROUP:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_EDIT:
            BIND_ACTION_OK(cbs, action_ok_playlist_view_choice);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_SORT_MODE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_playlist_sort_mode);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_SCAN_METHOD:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_scan_method);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_SCAN_USE_DB:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_scan_use_db);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_SCAN_DB_SELECT:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_scan_db_select);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_manual_content_scan_system_name);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_CORE_NAME:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_manual_content_scan_core_name);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_disk_index);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_RETROPAD_BIND:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_retropad_bind);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_DEVICE_TYPE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_device_type);
            break;
          case MENU_SETTING_DROPDOWN_ITEM_INPUT_SELECT_RESERVED_DEVICE:
              BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_select_reserved_device);
              break;
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_PLAYS_AS:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_plays_as);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_PLAYS_AS_ADD:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_plays_as_add);
            break;
#ifdef ANDROID
          case MENU_SETTING_DROPDOWN_ITEM_INPUT_SELECT_PHYSICAL_KEYBOARD:
              BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_select_physical_keyboard);
              break;
#endif
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_description);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION_KBD:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_input_description_kbd);
            break;
         case MENU_SETTING_DROPDOWN_ITEM_AUDIO_DEVICE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_audio_device);
            break;
#ifdef HAVE_MICROPHONE
         case MENU_SETTING_DROPDOWN_ITEM_MICROPHONE_DEVICE:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_microphone_device);
            break;
#endif
#ifdef HAVE_NETWORKING
         case MENU_SETTING_DROPDOWN_ITEM_NETPLAY_MITM_SERVER:
            BIND_ACTION_OK(cbs, action_ok_push_dropdown_item_netplay_mitm_server);
            break;
#endif
         case MENU_SETTING_ACTION_CORE_DISK_OPTIONS:
            BIND_ACTION_OK(cbs, action_ok_push_default);
            break;
         case FILE_TYPE_PLAYLIST_ENTRY:
            BIND_ACTION_OK(cbs, action_ok_playlist_entry_collection);
            break;
#if defined(HAVE_LIBNX)
         case MENU_SET_SWITCH_CPU_PROFILE:
            BIND_ACTION_OK(cbs, action_ok_set_switch_cpu_profile);
            break;
#endif
         case FILE_TYPE_RPL_ENTRY:
            BIND_ACTION_OK(cbs, action_ok_rpl_entry);
            break;
         case FILE_TYPE_PLAYLIST_COLLECTION:
            BIND_ACTION_OK(cbs, action_ok_playlist_collection);
            break;
         case FILE_TYPE_CONTENTLIST_ENTRY:
            BIND_ACTION_OK(cbs, action_ok_push_generic_list);
            break;
         case FILE_TYPE_CHEAT:
            if (string_is_equal(menu_label,
                     MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND_STR))
            {
               BIND_ACTION_OK(cbs, action_ok_cheat_file_load_append);
            }
            else
            {
               BIND_ACTION_OK(cbs, action_ok_cheat_file_load);
            }
            break;
         case FILE_TYPE_RECORD_CONFIG:
            BIND_ACTION_OK(cbs, action_ok_record_configfile_load);
            break;
         case FILE_TYPE_STREAM_CONFIG:
            BIND_ACTION_OK(cbs, action_ok_stream_configfile_load);
            break;
         case FILE_TYPE_RGUI_THEME_PRESET:
            BIND_ACTION_OK(cbs, action_ok_rgui_menu_theme_preset_load);
            break;
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         case FILE_TYPE_VULKAN_DRIVER:
         case FILE_TYPE_VULKAN_DRIVER_SYSTEM:
            BIND_ACTION_OK(cbs, action_ok_vulkan_driver_load);
            break;
#endif
         case FILE_TYPE_REMAP:
            BIND_ACTION_OK(cbs, action_ok_remap_file_load);
            break;
         case FILE_TYPE_SHADER_PRESET:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            if (string_is_equal(menu_label,
                     MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST_STR))
               BIND_ACTION_OK(cbs, action_ok_video_screen_shader_load);
            else
               /* TODO/FIXME - handle scan case */
               BIND_ACTION_OK(cbs, action_ok_shader_preset_load);
#endif
            break;
         case FILE_TYPE_SHADER:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            /* TODO/FIXME - handle scan case */
            BIND_ACTION_OK(cbs, action_ok_shader_pass_load);
#endif
            break;
         case FILE_TYPE_IMAGE:
            if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
            {
               BIND_ACTION_OK(cbs, action_ok_session_add_rom);
               break;
            }
            /* TODO/FIXME - handle scan case */
            BIND_ACTION_OK(cbs, action_ok_menu_wallpaper_load);
            break;
         case FILE_TYPE_USE_DIRECTORY:
            if (     cbs->enum_idx == MSG_UNKNOWN
                  && string_is_equal(menu_label, MENU_ENUM_LABEL_FAVORITES_STR))
               BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core);
            else if (cbs->enum_idx == MSG_UNKNOWN
                  && string_is_equal(menu_label, MENU_ENUM_LABEL_DISK_IMAGE_APPEND_STR))
               BIND_ACTION_OK(cbs, action_ok_disk_image_append);
            else
               BIND_ACTION_OK(cbs, action_ok_path_use_directory);
            break;
#ifdef HAVE_LIBRETRODB
         case FILE_TYPE_SCAN_DIRECTORY:
            BIND_ACTION_OK(cbs, action_ok_path_scan_directory);
            break;
#endif
         case FILE_TYPE_MANUAL_SCAN_DIRECTORY:
            BIND_ACTION_OK(cbs, action_ok_path_manual_scan_directory);
            break;
         case FILE_TYPE_MANUAL_SCAN_DAT:
            BIND_ACTION_OK(cbs, action_ok_set_manual_content_scan_dat_file);
            break;
         case FILE_TYPE_CONFIG:
            if (string_is_equal(menu_label, MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD_STR))
            {
               BIND_ACTION_OK(cbs, action_ok_override_file_load);
               break;
            }
            BIND_ACTION_OK(cbs, action_ok_config_load);
            break;
         case FILE_TYPE_PARENT_DIRECTORY:
            BIND_ACTION_OK(cbs, action_ok_parent_directory_push);
            break;
         case FILE_TYPE_DIRECTORY:
            if (cbs->enum_idx != MSG_UNKNOWN
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_DISK_IMAGE_APPEND_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_SUBSYSTEM_ADD_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_SESSION_ADD_ROM_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_VIDEO_FONT_PATH_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_XMB_FONT_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_OZONE_FONT_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN_STR)
                  || string_is_equal(menu_label,
                     MENU_ENUM_LABEL_VIDEO_FILTER_STR))
               BIND_ACTION_OK(cbs, action_ok_directory_push);
            else
               BIND_ACTION_OK(cbs, action_ok_push_random_dir);
            break;
         case FILE_TYPE_CARCHIVE:
            if (filebrowser_get_type() == FILEBROWSER_MANUAL_SCAN_DIR)
            {
               BIND_ACTION_OK(cbs, action_ok_path_manual_scan_directory);
            }
#ifdef HAVE_LIBRETRODB
            else if (filebrowser_get_type() == FILEBROWSER_SCAN_FILE)
            {
               BIND_ACTION_OK(cbs, action_ok_path_scan_file);
            }
#endif
#ifdef HAVE_COMPRESSION
            else if (filebrowser_get_type() == FILEBROWSER_SELECT_OVERLAY)
            {
               BIND_ACTION_OK(cbs, action_ok_compressed_archive_push_overlay);
            }
#endif
            else
            {
               if (string_is_equal(menu_label, MENU_ENUM_LABEL_FAVORITES_STR))
                  BIND_ACTION_OK(cbs, action_ok_compressed_archive_push_detect_core);
               else
                  BIND_ACTION_OK(cbs, action_ok_compressed_archive_push);
            }
            break;
         case FILE_TYPE_CORE:
            if (string_is_equal(menu_label,
                     MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST_STR))
            {
               BIND_ACTION_OK(cbs, action_ok_session_core_select);
               break;
            }
            if (cbs->enum_idx != MSG_UNKNOWN)
            {
               switch (cbs->enum_idx)
               {
                  case MENU_ENUM_LABEL_CORE_UPDATER_LIST:
                     BIND_ACTION_OK(cbs, action_ok_deferred_list_stub);
                     break;
                  case MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST:
                     BIND_ACTION_OK(cbs, action_ok_session_core_select);
                     break;
                  case MSG_UNKNOWN:
                  default:
                     break;
               }
            }
            else
            {
               if (string_is_equal(menu_label,
                        MENU_ENUM_LABEL_DEFERRED_CORE_LIST_STR))
               {
                  BIND_ACTION_OK(cbs, action_ok_load_core_deferred);
               }
               else if (string_is_equal(menu_label,
                        MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET_STR))
               {
                  BIND_ACTION_OK(cbs, action_ok_core_deferred_set);
               }
               else if (string_is_equal(menu_label,
                        MENU_ENUM_LABEL_CORE_LIST_STR))
               {
                  BIND_ACTION_OK(cbs, action_ok_load_core);
               }
            }
            break;
         case FILE_TYPE_DOWNLOAD_CORE_CONTENT:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_core_content_download);
#endif
            break;
         case FILE_TYPE_DOWNLOAD_CORE_SYSTEM_FILES:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_core_system_files_download);
#endif
            break;
         case FILE_TYPE_DOWNLOAD_PL_THUMBNAIL_CONTENT:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_pl_content_thumbnails);
#endif
            break;
         case FILE_TYPE_CORE_BACK:
            BIND_ACTION_OK(cbs, action_ok_close_submenu);
            break;
         case FILE_TYPE_CORE_CATEGORY:
         case FILE_TYPE_CORE_VIEW:
            BIND_ACTION_OK(cbs, action_ok_core_category);
            break;
         case FILE_TYPE_DOWNLOAD_CORE:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_core_updater_download);
#endif
            break;
         case FILE_TYPE_SIDELOAD_CORE:
            BIND_ACTION_OK(cbs, action_ok_sideload_core);
            break;
         case FILE_TYPE_DOWNLOAD_URL:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_core_content_category);
#endif
            break;
         case FILE_TYPE_DOWNLOAD_THUMBNAIL:
            break;
         case FILE_TYPE_DOWNLOAD_LAKKA:
#if defined(HAVE_NETWORKING) && defined(HAVE_LAKKA)
            BIND_ACTION_OK(cbs, action_ok_lakka_download);
#endif
            break;
         case FILE_TYPE_DOWNLOAD_CORE_INFO:
            break;
         case FILE_TYPE_RDB:
            if (string_is_equal(menu_label,
                  MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST_STR))
            {
               BIND_ACTION_OK(cbs, action_ok_deferred_list_stub);
            }
            else if (string_is_equal(menu_label,
                  MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR))
            {
               BIND_ACTION_OK(cbs, action_ok_database_manager_list);
            }
            else if (string_is_equal(menu_label,
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HORIZONTAL_MENU)))
            {
               BIND_ACTION_OK(cbs, action_ok_database_manager_list);
            }
            break;
         case FILE_TYPE_RDB_ENTRY:
            BIND_ACTION_OK(cbs, action_ok_rdb_entry);
            break;
         case MENU_BLUETOOTH:
#ifdef HAVE_BLUETOOTH
            BIND_ACTION_OK(cbs, action_ok_bluetooth);
#endif
            break;
         case MENU_WIFI:
#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
            BIND_ACTION_OK(cbs, action_ok_wifi);
#endif
#endif
            break;
         case MENU_NETPLAY_KICK:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_push_netplay_kick);
#endif
            break;
         case MENU_NETPLAY_BAN:
#ifdef HAVE_NETWORKING
            BIND_ACTION_OK(cbs, action_ok_push_netplay_ban);
#endif
            break;
         case FILE_TYPE_VIDEOFILTER:
            BIND_ACTION_OK(cbs, action_ok_set_path_videofilter);
            break;
         case FILE_TYPE_FONT:
            BIND_ACTION_OK(cbs, action_ok_set_path);
            break;
         case FILE_TYPE_VIDEO_FONT:
            BIND_ACTION_OK(cbs, action_ok_set_path_video_font);
            break;
#ifdef HAVE_OVERLAY
         case FILE_TYPE_OSK_BROWSE:
            BIND_ACTION_OK(cbs, action_ok_osk_overlay_preset);
            break;
         case FILE_TYPE_OSK_BUILTIN:
         case FILE_TYPE_OVERLAY_BUILTIN:
            BIND_ACTION_OK(cbs, action_ok_builtin_overlay);
            break;
         case FILE_TYPE_OVERLAY_BROWSE:
            BIND_ACTION_OK(cbs, action_ok_overlay_preset);
            break;
#endif
         case FILE_TYPE_OVERLAY:
            BIND_ACTION_OK(cbs, action_ok_set_path_overlay);
            break;
         case FILE_TYPE_OSK_OVERLAY:
            BIND_ACTION_OK(cbs, action_ok_set_path_osk_overlay);
            break;
         case FILE_TYPE_AUDIOFILTER:
            BIND_ACTION_OK(cbs, action_ok_set_path_audiofilter);
            break;
         case FILE_TYPE_IN_CARCHIVE:
#ifdef HAVE_COMPRESSION
            if (filebrowser_get_type() == FILEBROWSER_SELECT_OVERLAY)
            {
               BIND_ACTION_OK(cbs, action_ok_set_path_overlay_carchive);
               break;
            }
#endif
            /* fall through */
         case FILE_TYPE_PLAIN:
            if (filebrowser_get_type() == FILEBROWSER_MANUAL_SCAN_DIR)
            {
               BIND_ACTION_OK(cbs, action_ok_path_manual_scan_directory);
            }
#ifdef HAVE_LIBRETRODB
            else if (filebrowser_get_type() == FILEBROWSER_SCAN_FILE)
            {
               BIND_ACTION_OK(cbs, action_ok_path_scan_file);
            }
#endif
            else if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
            {
               if (type == FILE_TYPE_IN_CARCHIVE)
                  BIND_ACTION_OK(cbs, action_ok_file_load);
               else
                  BIND_ACTION_OK(cbs, action_ok_session_add_rom);
            }
            else if (cbs->enum_idx != MSG_UNKNOWN)
            {
               switch (cbs->enum_idx)
               {
                  case MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE:
                  case MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST:
                  case MENU_ENUM_LABEL_FAVORITES:
#ifdef HAVE_COMPRESSION
                     if (type == FILE_TYPE_IN_CARCHIVE)
                     {
                        BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core_carchive);
                     }
                     else
#endif
                     {
                        BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core);
                     }
                     break;
                  case MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN:
                     /* Browse Archive (non-detect) still needs detect-core
                      * when nothing is loaded — otherwise
                      * action_ok_file_load pushes content with a dummy
                      * core and core_run() jumps through a NULL
                      * retro_run (SIGSEGV). */
#ifdef HAVE_COMPRESSION
                     if (type == FILE_TYPE_IN_CARCHIVE
                           && path_is_empty(RARCH_PATH_CORE))
                     {
                        BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core_carchive);
                        break;
                     }
#endif
                     BIND_ACTION_OK(cbs, action_ok_file_load);
                     break;
                  case MENU_ENUM_LABEL_DISK_IMAGE_APPEND:
                     BIND_ACTION_OK(cbs, action_ok_disk_image_append);
                     break;
                  case MENU_ENUM_LABEL_SUBSYSTEM_ADD:
                     BIND_ACTION_OK(cbs, action_ok_subsystem_add);
                     break;
                  default:
                     BIND_ACTION_OK(cbs, action_ok_file_load);
                     break;
               }
            }
            else
            {
               if (     string_is_equal(menu_label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR)
                     || string_is_equal(menu_label, MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST_STR)
                     || string_is_equal(menu_label, MENU_ENUM_LABEL_FAVORITES_STR)
                  )
               {
#ifdef HAVE_COMPRESSION
                  if (type == FILE_TYPE_IN_CARCHIVE)
                  {
                     BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core_carchive);
                  }
                  else
#endif
                  {
                     BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core);
                  }
               }
               else if (string_is_equal(menu_label,
                        MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)
#ifdef HAVE_COMPRESSION
                     && type == FILE_TYPE_IN_CARCHIVE
                     && path_is_empty(RARCH_PATH_CORE)
#endif
                     )
               {
#ifdef HAVE_COMPRESSION
                  BIND_ACTION_OK(cbs, action_ok_file_load_with_detect_core_carchive);
#else
                  BIND_ACTION_OK(cbs, action_ok_file_load);
#endif
               }
               else if (string_is_equal(menu_label, MENU_ENUM_LABEL_DISK_IMAGE_APPEND_STR))
               {
                  BIND_ACTION_OK(cbs, action_ok_disk_image_append);
               }
               else if (string_is_equal(menu_label, MENU_ENUM_LABEL_SUBSYSTEM_ADD_STR))
               {
                  BIND_ACTION_OK(cbs, action_ok_subsystem_add);
               }
               else
               {
                  BIND_ACTION_OK(cbs, action_ok_file_load);
               }
            }
            break;
         case FILE_TYPE_MOVIE:
            if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
            {
               BIND_ACTION_OK(cbs, action_ok_session_add_rom);
               break;
            }
#if defined(HAVE_FFMPEG_CORE) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
            /* TODO/FIXME - handle scan case */
            BIND_ACTION_OK(cbs, action_ok_file_load_ffmpeg);
#endif
            break;
         case FILE_TYPE_MUSIC:
            if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
            {
               BIND_ACTION_OK(cbs, action_ok_session_add_rom);
               break;
            }
            BIND_ACTION_OK(cbs, action_ok_file_load_music);
            break;
         case FILE_TYPE_PDF:
         case FILE_TYPE_IMAGEVIEWER:
            if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
            {
               BIND_ACTION_OK(cbs, action_ok_session_add_rom);
               break;
            }
            /* TODO/FIXME - handle scan case */
            BIND_ACTION_OK(cbs, action_ok_file_load_imageviewer);
            break;
         case FILE_TYPE_DIRECT_LOAD:
            if (filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION)
               BIND_ACTION_OK(cbs, action_ok_session_add_rom);
            else
               BIND_ACTION_OK(cbs, action_ok_file_load);
            break;
         case MENU_SETTINGS:
         case MENU_SETTING_GROUP:
         case MENU_SETTING_SUBGROUP:
            BIND_ACTION_OK(cbs, action_ok_push_default);
            break;
         case MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_CYCLE_TRAY_STATUS:
            BIND_ACTION_OK(cbs, action_ok_disk_cycle_tray_status);
            break;
         case MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX:
            BIND_ACTION_OK(cbs, action_ok_disk_index_dropdown_box_list);
            break;
         case MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_CREATE:
            BIND_ACTION_OK(cbs, action_ok_game_specific_core_options_create);
            break;
         case MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_CREATE:
            BIND_ACTION_OK(cbs, action_ok_folder_specific_core_options_create);
            break;
         case MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_REMOVE:
            BIND_ACTION_OK(cbs, action_ok_game_specific_core_options_remove);
            break;
         case MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_REMOVE:
            BIND_ACTION_OK(cbs, action_ok_folder_specific_core_options_remove);
            break;
         case MENU_SETTING_ACTION_CORE_OPTIONS_RESET:
            BIND_ACTION_OK(cbs, action_ok_core_options_reset);
            break;
         case MENU_SETTING_ACTION_CORE_OPTIONS_FLUSH:
            BIND_ACTION_OK(cbs, action_ok_core_options_flush);
            break;
         case MENU_SETTING_ITEM_CORE_RESTORE_BACKUP:
            BIND_ACTION_OK(cbs, action_ok_core_restore_backup);
            break;
         case MENU_SETTING_ITEM_CORE_DELETE_BACKUP:
            BIND_ACTION_OK(cbs, action_ok_core_delete_backup);
            break;
         case MENU_SETTING_ACTION_CORE_LOCK:
            BIND_ACTION_OK(cbs, action_ok_core_lock);
            break;
#ifdef HAVE_CORE_SIGNATURES
         case MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK:
            BIND_ACTION_OK(cbs, action_ok_core_signature_check);
            break;
         case MENU_SETTING_ACTION_CORE_TRUST:
            BIND_ACTION_OK(cbs, action_ok_core_trust);
            break;
#endif
         case MENU_SETTING_ACTION_CORE_SET_STANDALONE_EXEMPT:
            BIND_ACTION_OK(cbs, action_ok_core_set_standalone_exempt);
            break;
         case MENU_SETTING_ACTION_VIDEO_FILTER_REMOVE:
            BIND_ACTION_OK(cbs, action_ok_video_filter_remove);
            break;
         case MENU_SETTING_ACTION_AUDIO_DSP_PLUGIN_REMOVE:
            BIND_ACTION_OK(cbs, action_ok_audio_dsp_plugin_remove);
            break;
         case MENU_SETTING_ACTION_CONTENTLESS_CORE_RUN:
            BIND_ACTION_OK(cbs, action_ok_contentless_core_run);
            break;
         case MENU_SETTING_ACTION_STATE_SLOT_RUN:
            BIND_ACTION_OK(cbs, action_ok_state_slot_run);
            break;
         default:
            return -1;
      }
   }

   return 0;
}

/* Content Location's places open its folder picker instead of
 * Load Content's browser. Browse SMB Share and Browse NFS Export
 * keep their own actions, which check the menu they are in. */
static int menu_cbs_init_bind_ok_manual_content_scan_dir_list(
      menu_file_list_cbs_t *cbs)
{
   switch (cbs->enum_idx)
   {
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR:
         BIND_ACTION_OK(cbs, action_ok_push_manual_content_scan_dir_select);
         break;
      case MENU_ENUM_LABEL_FAVORITES:
         BIND_ACTION_OK(cbs, action_ok_manual_content_scan_dir_start);
         break;
      case MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST:
         BIND_ACTION_OK(cbs, action_ok_manual_content_scan_dir_downloads);
         break;
      case MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR:
         BIND_ACTION_OK(cbs, action_ok_manual_content_scan_dir_drive);
         break;
      default:
         return -1;
   }

   return 0;
}

int menu_cbs_init_bind_ok(menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label,
      unsigned type, size_t idx,
      const char *menu_label, size_t menu_lbl_len)
{
   if (!cbs)
      return -1;

   BIND_ACTION_OK(cbs, action_ok_lookup_setting);
   cbs->action_ok_full_path = false;
#ifdef HAVE_RQR
   /* Receiver codes use the same icons but their own pairing callbacks. */
   if (type >= MENU_SETTING_QR_SHARE && type <= MENU_SETTING_QR_UNDO
#ifdef HAVE_REMOTE_RETROPAD
         && cbs->enum_idx != MSG_REMOTE_PAD_SCAN && cbs->enum_idx != MSG_REMOTE_PAD_SHOW
#endif
      )
   {
      BIND_ACTION_OK(cbs, action_ok_profile_qr);
      return 0;
   }
#endif

   if (     string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST_STR)
         && menu_cbs_init_bind_ok_manual_content_scan_dir_list(cbs) == 0)
      return 0;

   if (     menu_cbs_init_bind_ok_compare_label(cbs, label) == 0
         || menu_cbs_init_bind_ok_compare_type(cbs, label, menu_label, type) == 0)
   {
      cbs->action_ok_full_path =
            cbs->action_ok == action_ok_session_core_select
         || cbs->action_ok == action_ok_session_add_rom
         || (     filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
               && (     cbs->action_ok == action_ok_compressed_archive_push
                     || (     type == FILE_TYPE_IN_CARCHIVE
                           && cbs->action_ok == action_ok_file_load)));
      return 0;
   }

   return -1;
}
