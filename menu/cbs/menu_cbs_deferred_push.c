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
#include "../../msg_hash.h"

#include "../../database_info.h"

#include "../../cores/internal_cores.h"

#include "../../configuration.h"
#include "../../core.h"
#include "../../core_info.h"
#include "../../manual_content_scan.h"
#include "../../verbosity.h"
#include "../../msg_hash_lbl_str.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

enum
{
   PUSH_ARCHIVE_OPEN_DETECT_CORE = 0,
   PUSH_ARCHIVE_OPEN,
   PUSH_DEFAULT,
   PUSH_DETECT_CORE_LIST
};

#ifndef BIND_ACTION_DEFERRED_PUSH
#define BIND_ACTION_DEFERRED_PUSH(cbs, name) (cbs)->action_deferred_push = (name)
#endif

#define GENERIC_DEFERRED_PUSH(name, type) \
static int (name)(menu_displaylist_info_t *info) \
{ \
   settings_t *settings = config_get_ptr(); \
   return deferred_push_dlist(info, type, settings); \
}

#define GENERIC_DEFERRED_PUSH_GENERAL(name, a, b) \
static int (name)(menu_displaylist_info_t *info) \
{ \
   return general_push(info, a, b); \
}

static int deferred_push_dlist(
      menu_displaylist_info_t *info,
      enum menu_displaylist_ctl_state state,
      settings_t *settings)
{
   if (!menu_displaylist_ctl(state, info, settings))
      return -1;
   menu_displaylist_process(info);
   return 0;
}

GENERIC_DEFERRED_PUSH(deferred_push_database_manager_list_deferred, DISPLAYLIST_DATABASE_QUERY)
GENERIC_DEFERRED_PUSH(deferred_push_remappings_port,                DISPLAYLIST_OPTIONS_REMAPPINGS_PORT)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_preset_parameters, DISPLAYLIST_SHADER_PARAMETERS_PRESET)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_parameters,        DISPLAYLIST_SHADER_PARAMETERS)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_preset_manager,    DISPLAYLIST_SHADER_PRESET_MANAGER)
GENERIC_DEFERRED_PUSH(deferred_push_settings,                       DISPLAYLIST_SETTINGS_ALL)
GENERIC_DEFERRED_PUSH(deferred_push_shader_options,                 DISPLAYLIST_OPTIONS_SHADERS)
GENERIC_DEFERRED_PUSH(deferred_push_quick_menu_override_options,    DISPLAYLIST_OPTIONS_OVERRIDES)
GENERIC_DEFERRED_PUSH(deferred_push_options,                        DISPLAYLIST_OPTIONS)
GENERIC_DEFERRED_PUSH(deferred_push_netplay,                        DISPLAYLIST_NETPLAY_ROOM_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_netplay_sublist,                DISPLAYLIST_NETPLAY)
GENERIC_DEFERRED_PUSH(deferred_push_content_settings,               DISPLAYLIST_CONTENT_SETTINGS)
GENERIC_DEFERRED_PUSH(deferred_push_add_content_list,               DISPLAYLIST_ADD_CONTENT_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_history_list,                   DISPLAYLIST_HISTORY)
GENERIC_DEFERRED_PUSH(deferred_push_database_manager_list,          DISPLAYLIST_DATABASES)
GENERIC_DEFERRED_PUSH(deferred_push_content_collection_list,        DISPLAYLIST_DATABASE_PLAYLISTS)
GENERIC_DEFERRED_PUSH(deferred_push_configurations_list,            DISPLAYLIST_CONFIGURATIONS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_load_content_special,           DISPLAYLIST_LOAD_CONTENT_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_manage_drives, DISPLAYLIST_MANAGE_DRIVES)
GENERIC_DEFERRED_PUSH(deferred_push_load_content_list,              DISPLAYLIST_LOAD_CONTENT_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_manual_content_scan_dir_list,   DISPLAYLIST_MANUAL_CONTENT_SCAN_DIR_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_dump_disk_list,                 DISPLAYLIST_DUMP_DISC)
#ifdef HAVE_LAKKA
GENERIC_DEFERRED_PUSH(deferred_push_eject_disc,                     DISPLAYLIST_EJECT_DISC)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_cdrom_info_detail_list,         DISPLAYLIST_CDROM_DETAIL_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_load_disk_list,                 DISPLAYLIST_LOAD_DISC)
GENERIC_DEFERRED_PUSH(deferred_push_information_list,               DISPLAYLIST_INFORMATION_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_information,                    DISPLAYLIST_INFORMATION)
GENERIC_DEFERRED_PUSH(deferred_archive_action_detect_core,          DISPLAYLIST_ARCHIVE_ACTION_DETECT_CORE)
GENERIC_DEFERRED_PUSH(deferred_archive_action,                      DISPLAYLIST_ARCHIVE_ACTION)
GENERIC_DEFERRED_PUSH(deferred_push_core_counters,                  DISPLAYLIST_PERFCOUNTERS_CORE)
GENERIC_DEFERRED_PUSH(deferred_push_frontend_counters,              DISPLAYLIST_PERFCOUNTERS_FRONTEND)
GENERIC_DEFERRED_PUSH(deferred_push_core_cheat_options,             DISPLAYLIST_OPTIONS_CHEATS)
GENERIC_DEFERRED_PUSH(deferred_push_core_input_remapping_options,   DISPLAYLIST_OPTIONS_REMAPPINGS)
GENERIC_DEFERRED_PUSH(deferred_push_remap_file_manager,             DISPLAYLIST_REMAP_FILE_MANAGER)
GENERIC_DEFERRED_PUSH(deferred_push_savestate_list,                 DISPLAYLIST_SAVESTATE_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_state_slot_run,                 DISPLAYLIST_STATE_SLOT_RUN)
GENERIC_DEFERRED_PUSH(deferred_push_core_options,                   DISPLAYLIST_CORE_OPTIONS)
GENERIC_DEFERRED_PUSH(deferred_push_core_option_override_list,      DISPLAYLIST_CORE_OPTION_OVERRIDE_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_disk_options,                   DISPLAYLIST_OPTIONS_DISK)
GENERIC_DEFERRED_PUSH(deferred_push_browse_url_list,                DISPLAYLIST_BROWSE_URL_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_browse_url_start,               DISPLAYLIST_BROWSE_URL_START)
GENERIC_DEFERRED_PUSH(deferred_push_core_list,                      DISPLAYLIST_CORES)
GENERIC_DEFERRED_PUSH(deferred_push_configurations,                 DISPLAYLIST_CONFIG_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_preset,            DISPLAYLIST_SHADER_PRESET)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_preset_prepend,    DISPLAYLIST_SHADER_PRESET_PREPEND)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_preset_append,     DISPLAYLIST_SHADER_PRESET_APPEND)
GENERIC_DEFERRED_PUSH(deferred_push_video_shader_pass,              DISPLAYLIST_SHADER_PASS)
GENERIC_DEFERRED_PUSH(deferred_push_video_filter,                   DISPLAYLIST_VIDEO_FILTERS)
GENERIC_DEFERRED_PUSH(deferred_push_images,                         DISPLAYLIST_IMAGES)
GENERIC_DEFERRED_PUSH(deferred_push_audio_dsp_plugin,               DISPLAYLIST_AUDIO_FILTERS)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_file_load,                DISPLAYLIST_CHEAT_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_file_load_append,         DISPLAYLIST_CHEAT_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_file_load_list,           DISPLAYLIST_CHEAT_FILE_LOAD_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_file_load_append_list,    DISPLAYLIST_CHEAT_FILE_LOAD_APPEND_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_remap_file_load,                DISPLAYLIST_REMAP_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_override_file_load,             DISPLAYLIST_CONFIG_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_record_configfile,              DISPLAYLIST_RECORD_CONFIG_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_stream_configfile,              DISPLAYLIST_STREAM_CONFIG_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_input_overlay,                  DISPLAYLIST_OVERLAYS)
GENERIC_DEFERRED_PUSH(deferred_push_input_osk_overlay,              DISPLAYLIST_OSK_OVERLAYS)
GENERIC_DEFERRED_PUSH(deferred_push_video_font_path,                DISPLAYLIST_VIDEO_FONTS)
GENERIC_DEFERRED_PUSH(deferred_push_xmb_font_path,                  DISPLAYLIST_FONTS)
GENERIC_DEFERRED_PUSH(deferred_push_ozone_font_path,                DISPLAYLIST_FONTS)
GENERIC_DEFERRED_PUSH(deferred_push_disc_information,               DISPLAYLIST_DISC_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_system_information,             DISPLAYLIST_SYSTEM_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_display_information,            DISPLAYLIST_DISPLAY_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_input_information,              DISPLAYLIST_INPUT_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_display_edid_information,       DISPLAYLIST_DISPLAY_EDID_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_network_information,            DISPLAYLIST_NETWORK_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_achievement_submenu_list,       DISPLAYLIST_ACHIEVEMENT_SUBMENU_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_achievement_list,               DISPLAYLIST_ACHIEVEMENT_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_rdb_collection,                 DISPLAYLIST_PLAYLIST_COLLECTION)
GENERIC_DEFERRED_PUSH(deferred_main_menu_list,                      DISPLAYLIST_MAIN_MENU)
GENERIC_DEFERRED_PUSH(deferred_music_list,                          DISPLAYLIST_MUSIC_LIST)
GENERIC_DEFERRED_PUSH(deferred_user_binds_list,                     DISPLAYLIST_USER_BINDS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_port_controllers_list,      DISPLAYLIST_INPUT_PORT_CONTROLLERS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_port_analog_list,      DISPLAYLIST_INPUT_PORT_ANALOG_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_port_options_list,      DISPLAYLIST_INPUT_PORT_OPTIONS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_port_peripherals_list,      DISPLAYLIST_INPUT_PORT_PERIPHERALS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_list,                  DISPLAYLIST_ACCOUNTS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_driver_settings_list,           DISPLAYLIST_DRIVER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_core_settings_list,             DISPLAYLIST_CORE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_core_information_list,          DISPLAYLIST_CORE_INFO)
GENERIC_DEFERRED_PUSH(deferred_push_video_settings_list,            DISPLAYLIST_VIDEO_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_fullscreen_mode_settings_list,    DISPLAYLIST_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_windowed_mode_settings_list,    DISPLAYLIST_VIDEO_WINDOWED_MODE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_synchronization_settings_list,    DISPLAYLIST_VIDEO_SYNCHRONIZATION_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_output_settings_list,    DISPLAYLIST_VIDEO_OUTPUT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_threading_settings_list,  DISPLAYLIST_VIDEO_THREADING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_scaling_settings_list,    DISPLAYLIST_VIDEO_SCALING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_hdr_settings_list,        DISPLAYLIST_VIDEO_HDR_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_stereo_settings_list,     DISPLAYLIST_VIDEO_STEREO_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_game_screens_settings_list, DISPLAYLIST_VIDEO_GAME_SCREENS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_views_list, DISPLAYLIST_VIDEO_VIEWS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_layout_next_settings_list, DISPLAYLIST_VIDEO_LAYOUT_NEXT_SETTINGS_LIST)
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
GENERIC_DEFERRED_PUSH(deferred_push_video_screen_settings_list,     DISPLAYLIST_VIDEO_SCREEN_SETTINGS_LIST)
#endif
#ifdef HAVE_VIDEO_WINDOWS
GENERIC_DEFERRED_PUSH(deferred_push_video_hdr_display_settings_list, DISPLAYLIST_VIDEO_HDR_DISPLAY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_layout_display_settings_list, DISPLAYLIST_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_video_screen_shader_list,       DISPLAYLIST_VIDEO_SCREEN_SHADER_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_headset_settings_list,    DISPLAYLIST_VIDEO_HEADSET_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_video_dlss_nr_settings_list,    DISPLAYLIST_VIDEO_DLSS_NR_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_crt_switchres_settings_list,    DISPLAYLIST_CRT_SWITCHRES_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_configuration_settings_list,    DISPLAYLIST_CONFIGURATION_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_saving_settings_list,           DISPLAYLIST_SAVING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cloud_sync_settings_list,       DISPLAYLIST_CLOUD_SYNC_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_mixer_stream_settings_list,     DISPLAYLIST_MIXER_STREAM_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_logging_settings_list,          DISPLAYLIST_LOGGING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_frame_throttle_settings_list,   DISPLAYLIST_FRAME_THROTTLE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_rewind_settings_list,           DISPLAYLIST_REWIND_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_frame_time_counter_settings_list,           DISPLAYLIST_FRAME_TIME_COUNTER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_details_settings_list,    DISPLAYLIST_CHEAT_DETAILS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cheat_search_settings_list,     DISPLAYLIST_CHEAT_SEARCH_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_onscreen_display_settings_list, DISPLAYLIST_ONSCREEN_DISPLAY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_onscreen_notifications_settings_list, DISPLAYLIST_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_onscreen_notifications_views_settings_list, DISPLAYLIST_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST)
#if defined(HAVE_OVERLAY)
GENERIC_DEFERRED_PUSH(deferred_push_onscreen_overlay_settings_list, DISPLAYLIST_ONSCREEN_OVERLAY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_osk_overlay_settings_list,      DISPLAYLIST_OSK_OVERLAY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_overlay_lightgun_settings_list, DISPLAYLIST_OVERLAY_LIGHTGUN_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_overlay_editor_list,    DISPLAYLIST_OVERLAY_EDITOR_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_overlay_mouse_settings_list,    DISPLAYLIST_OVERLAY_MOUSE_SETTINGS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_menu_file_browser_settings_list,DISPLAYLIST_MENU_FILE_BROWSER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_media_player_settings_list,DISPLAYLIST_MEDIA_PLAYER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_menu_views_settings_list,       DISPLAYLIST_MENU_VIEWS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_quick_menu_views_settings_list, DISPLAYLIST_QUICK_MENU_VIEWS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_settings_views_settings_list, DISPLAYLIST_SETTINGS_VIEWS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_menu_settings_list,             DISPLAYLIST_MENU_SETTINGS_LIST)
#ifdef _3DS
GENERIC_DEFERRED_PUSH(deferred_push_menu_bottom_settings_list,      DISPLAYLIST_MENU_BOTTOM_SETTINGS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_user_interface_settings_list,   DISPLAYLIST_USER_INTERFACE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_power_management_settings_list, DISPLAYLIST_POWER_MANAGEMENT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_retro_achievements_settings_list,DISPLAYLIST_RETRO_ACHIEVEMENTS_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cheevos_appearance_settings_list,DISPLAYLIST_CHEEVOS_APPEARANCE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cheevos_visibility_settings_list,DISPLAYLIST_CHEEVOS_VISIBILITY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_updater_settings_list,          DISPLAYLIST_UPDATER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_bluetooth_settings_list,        DISPLAYLIST_BLUETOOTH_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_wifi_settings_list,             DISPLAYLIST_WIFI_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_wifi_networks_list,             DISPLAYLIST_WIFI_NETWORKS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_network_settings_list,          DISPLAYLIST_NETWORK_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_subsystem_settings_list,        DISPLAYLIST_SUBSYSTEM_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_session_setup,                  DISPLAYLIST_SESSION_SETUP)
GENERIC_DEFERRED_PUSH(deferred_push_session_core_list,              DISPLAYLIST_SESSION_CORE_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_network_hosting_settings_list,  DISPLAYLIST_NETWORK_HOSTING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_netplay_kick_list,              DISPLAYLIST_NETPLAY_KICK_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_netplay_ban_list,               DISPLAYLIST_NETPLAY_BAN_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_netplay_lobby_filters_list,     DISPLAYLIST_NETPLAY_LOBBY_FILTERS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_lakka_services_list,            DISPLAYLIST_LAKKA_SERVICES_LIST)
#ifdef HAVE_LAKKA_SWITCH
GENERIC_DEFERRED_PUSH(deferred_push_lakka_switch_options_list,      DISPLAYLIST_LAKKA_SWITCH_OPTIONS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_user_settings_list,             DISPLAYLIST_USER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_directory_settings_list,        DISPLAYLIST_DIRECTORY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_privacy_settings_list,          DISPLAYLIST_PRIVACY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_midi_settings_list,             DISPLAYLIST_MIDI_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_camera_settings_list,           DISPLAYLIST_CAMERA_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_audio_settings_list,            DISPLAYLIST_AUDIO_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_audio_output_settings_list,            DISPLAYLIST_AUDIO_OUTPUT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_audio_threading_settings_list,  DISPLAYLIST_AUDIO_THREADING_SETTINGS_LIST)
#ifdef HAVE_MICROPHONE
GENERIC_DEFERRED_PUSH(deferred_push_microphone_settings_list,       DISPLAYLIST_MICROPHONE_SETTINGS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_audio_synchronization_settings_list,            DISPLAYLIST_AUDIO_SYNCHRONIZATION_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_audio_mixer_settings_list,      DISPLAYLIST_AUDIO_MIXER_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_settings_list,            DISPLAYLIST_INPUT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_menu_settings_list,            DISPLAYLIST_INPUT_MENU_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_turbo_fire_settings_list,      DISPLAYLIST_INPUT_TURBO_FIRE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_haptic_feedback_settings_list, DISPLAYLIST_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_sensor_settings_list,         DISPLAYLIST_INPUT_SENSOR_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_port_setup_settings_list,         DISPLAYLIST_INPUT_PORT_SETUP_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_mapping_settings_list,         DISPLAYLIST_INPUT_MAPPING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_peripheral_settings_list,         DISPLAYLIST_INPUT_PERIPHERAL_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_behavior_settings_list,         DISPLAYLIST_INPUT_BEHAVIOR_SETTINGS_LIST)
#ifdef HAVE_NETWORKING
GENERIC_DEFERRED_PUSH(deferred_push_netplay_request_devices_list,       DISPLAYLIST_NETPLAY_REQUEST_DEVICES_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_link_play, DISPLAYLIST_LINK_PLAY)
GENERIC_DEFERRED_PUSH(deferred_push_remote_pad_menu, DISPLAYLIST_REMOTE_PAD_MENU)
GENERIC_DEFERRED_PUSH(deferred_push_remote_pad_layout, DISPLAYLIST_REMOTE_PAD_LAYOUT)
GENERIC_DEFERRED_PUSH(deferred_push_remote_pad_receive, DISPLAYLIST_REMOTE_PAD_RECEIVE)
GENERIC_DEFERRED_PUSH(deferred_push_network_remote_users_list,          DISPLAYLIST_NETWORK_REMOTE_USERS_LIST)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_ai_service_settings_list,            DISPLAYLIST_AI_SERVICE_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accessibility_settings_list,         DISPLAYLIST_ACCESSIBILITY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_latency_settings_list,          DISPLAYLIST_LATENCY_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_recording_settings_list,        DISPLAYLIST_RECORDING_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_settings_list,         DISPLAYLIST_PLAYLIST_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_manager_list,          DISPLAYLIST_PLAYLIST_MANAGER_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_manager_settings,      DISPLAYLIST_PLAYLIST_MANAGER_SETTINGS)
GENERIC_DEFERRED_PUSH(deferred_push_input_retropad_binds_list,        DISPLAYLIST_INPUT_RETROPAD_BINDS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_controllers_list,           DISPLAYLIST_INPUT_CONTROLLERS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_headset_controls_list,      DISPLAYLIST_INPUT_HEADSET_CONTROLS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_input_hotkey_binds_list,        DISPLAYLIST_INPUT_HOTKEY_BINDS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_cheevos_list,          DISPLAYLIST_ACCOUNTS_CHEEVOS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_twitch_list,           DISPLAYLIST_ACCOUNTS_TWITCH_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_youtube_list,          DISPLAYLIST_ACCOUNTS_YOUTUBE_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_facebook_list,         DISPLAYLIST_ACCOUNTS_FACEBOOK_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_accounts_kick_list,             DISPLAYLIST_ACCOUNTS_KICK_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_rdb_entry_detail,               DISPLAYLIST_DATABASE_ENTRY)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_view_folder, DISPLAYLIST_PLAYLIST_VIEW_FOLDER)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_view_options, DISPLAYLIST_PLAYLIST_VIEW_OPTIONS)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_view_sort, DISPLAYLIST_PLAYLIST_VIEW_SORT)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_view_group, DISPLAYLIST_PLAYLIST_VIEW_GROUP)
GENERIC_DEFERRED_PUSH(deferred_push_playlist_view_edit, DISPLAYLIST_PLAYLIST_VIEW_EDIT)
GENERIC_DEFERRED_PUSH(deferred_push_rpl_entry_actions,              DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS)
GENERIC_DEFERRED_PUSH(deferred_push_core_list_deferred,             DISPLAYLIST_CORES_SUPPORTED)
GENERIC_DEFERRED_PUSH(deferred_push_core_collection_list_deferred,  DISPLAYLIST_CORES_COLLECTION_SUPPORTED)
GENERIC_DEFERRED_PUSH(deferred_push_menu_sounds_list,               DISPLAYLIST_MENU_SOUNDS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_rgui_theme_preset,              DISPLAYLIST_RGUI_THEME_PRESETS)
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
GENERIC_DEFERRED_PUSH(deferred_push_vulkan_driver,                  DISPLAYLIST_VULKAN_DRIVERS)
#endif

#ifdef HAVE_NETWORKING
GENERIC_DEFERRED_PUSH(deferred_push_pl_thumbnails_updater_list,     DISPLAYLIST_PL_THUMBNAILS_UPDATER)
GENERIC_DEFERRED_PUSH(deferred_push_core_updater_list,              DISPLAYLIST_CORES_UPDATER)
GENERIC_DEFERRED_PUSH(deferred_push_core_content_list,              DISPLAYLIST_CORE_CONTENT)
GENERIC_DEFERRED_PUSH(deferred_push_core_content_dirs_list,         DISPLAYLIST_CORE_CONTENT_DIRS)
GENERIC_DEFERRED_PUSH(deferred_push_core_system_files_list,         DISPLAYLIST_CORE_SYSTEM_FILES)
GENERIC_DEFERRED_PUSH(deferred_push_lakka_list,                     DISPLAYLIST_LAKKA)
#endif

#if defined(HAVE_LIBNX)
GENERIC_DEFERRED_PUSH(deferred_push_switch_cpu_profile,             DISPLAYLIST_SWITCH_CPU_PROFILE)
#endif

#if defined(HAVE_LAKKA)
GENERIC_DEFERRED_PUSH(deferred_push_cpu_perfpower,                  DISPLAYLIST_CPU_PERFPOWER_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_cpu_policy,                     DISPLAYLIST_CPU_POLICY_LIST)
#endif

GENERIC_DEFERRED_PUSH(deferred_push_manual_content_scan_list,       DISPLAYLIST_MANUAL_CONTENT_SCAN_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_manual_content_scan_dat_file,   DISPLAYLIST_MANUAL_CONTENT_SCAN_DAT_FILES)

GENERIC_DEFERRED_PUSH(deferred_push_core_restore_backup_list,       DISPLAYLIST_CORE_RESTORE_BACKUP_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_core_delete_backup_list,        DISPLAYLIST_CORE_DELETE_BACKUP_LIST)

GENERIC_DEFERRED_PUSH(deferred_push_core_manager_list,              DISPLAYLIST_CORE_MANAGER_LIST)

#ifdef HAVE_MIST
GENERIC_DEFERRED_PUSH(deferred_push_steam_settings_list,            DISPLAYLIST_STEAM_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_core_manager_steam_list,        DISPLAYLIST_CORE_MANAGER_STEAM_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_core_information_steam_list,    DISPLAYLIST_CORE_INFORMATION_STEAM_LIST)
#endif

GENERIC_DEFERRED_PUSH(deferred_push_file_browser_select_sideload_core, DISPLAYLIST_FILE_BROWSER_SELECT_SIDELOAD_CORE)

#ifdef HAVE_GAME_AI
GENERIC_DEFERRED_PUSH(deferred_push_core_game_ai_options,             DISPLAYLIST_OPTIONS_GAME_AI)
#endif

#ifdef HAVE_SMBCLIENT
GENERIC_DEFERRED_PUSH(deferred_push_smb_client_settings_list,       DISPLAYLIST_SMB_CLIENT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_smb_client_options,             DISPLAYLIST_OPTIONS_SMB_CLIENT)
#endif
#ifdef HAVE_NFSCLIENT
GENERIC_DEFERRED_PUSH(deferred_push_nfs_client_settings_list,       DISPLAYLIST_NFS_CLIENT_SETTINGS_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_nfs_client_options,             DISPLAYLIST_OPTIONS_NFS_CLIENT)
#endif

static int general_push(menu_displaylist_info_t *info,
      unsigned id, enum menu_displaylist_ctl_state state)
{
   size_t _len                                = 0;
   char *ext_filter;
   const char *extensions                     = NULL;
   const char *manual_exts                    = NULL;
   size_t ext_size;
   settings_t *settings                       = config_get_ptr();
   menu_handle_t *menu                        = menu_state_get_ptr()->driver_data;
   bool is_session_browser;
   bool manual;
#if defined(HAVE_FFMPEG_CORE) || defined(HAVE_MPV) || defined (HAVE_AUDIOMIXER) || defined(HAVE_RDVDPLAYER) || defined(HAVE_RAVI)
   bool multimedia_builtin_mediaplayer_enable = settings->bools.multimedia_builtin_mediaplayer_enable;
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   bool multimedia_builtin_imageviewer_enable = settings->bools.multimedia_builtin_imageviewer_enable;
#endif
   if (!menu)
      return -1;

   info->type_default = FILE_TYPE_PLAIN;
   if (id != PUSH_DETECT_CORE_LIST)
      info->setting = menu_setting_find_enum(info->enum_idx);

   /* Dropdowns, histories and playlist views never parse a directory. */
   if (id == PUSH_DEFAULT && state != DISPLAYLIST_DEFAULT)
      return deferred_push_dlist(info, state, settings);

   is_session_browser = filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION;
   manual = string_is_equal(info->label, MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR_STR);
   if (manual)
   {
      if (manual_content_scan_get_scan_method_enum() == MANUAL_CONTENT_SCAN_METHOD_CUSTOM)
         manual_exts = manual_content_scan_get_file_exts();
   }
   else if (id == PUSH_DEFAULT)
   {
      if (is_session_browser)
         extensions = menu_session_setup_supported_exts();
      else
      {
         if (menu_setting_get_browser_selection_type(info->setting) != ST_DIR)
            extensions = runloop_state_get_ptr()->system.info.valid_extensions;
         if (!extensions || !*extensions)
            extensions = info->exts;
      }
   }
   else if (id == PUSH_DETECT_CORE_LIST || id == PUSH_ARCHIVE_OPEN_DETECT_CORE)
   {
      if (settings->bools.filter_by_current_core)
         extensions = runloop_state_get_ptr()->system.info.valid_extensions;
      if (!extensions || !*extensions)
      {
         core_info_list_t *list = NULL;
         core_info_get_list(&list);
         if (list)
         {
            extensions = list->all_ext;
            _len       = list->all_ext_len;
         }
      }
   }

   /* Manual scans replace the filter outright. Browse Archive needs at
    * most "cfg". Other browsers merge fixed media types with one source. */
   if (manual)
      ext_size = manual_exts ? strlen(manual_exts) + 1 : 1;
   else if (id == PUSH_ARCHIVE_OPEN)
      ext_size = sizeof("cfg");
   else
   {
      size_t len = _len ? _len : (extensions ? strlen(extensions) : 0);
      if (len > (size_t)-1 - 2048)
         return -1;
      ext_size = 2048 + len;
   }
#if TARGET_OS_IPHONE
   if ((id == PUSH_ARCHIVE_OPEN_DETECT_CORE || id == PUSH_ARCHIVE_OPEN)
         && ext_size < PATH_MAX_LENGTH)
      ext_size = PATH_MAX_LENGTH;
#endif
   if (!(ext_filter = (char*)malloc(ext_size)))
      return -1;

   if (id == PUSH_ARCHIVE_OPEN_DETECT_CORE || id == PUSH_ARCHIVE_OPEN)
   {
      char *tmp_str = (char*)malloc(PATH_MAX_LENGTH);
      if (!tmp_str)
      {
         free(ext_filter);
         return -1;
      }
      tmp_str[0] = '\0';
      /* scratch_buf may already be a full VFS URL (smb://...); do not
       * join that onto the parent directory. */
      if (path_is_absolute(menu->scratch_buf))
      {
#if TARGET_OS_IPHONE
         fill_pathname_expand_special(tmp_str, menu->scratch_buf,
               PATH_MAX_LENGTH);
#else
         strlcpy(tmp_str, menu->scratch_buf, PATH_MAX_LENGTH);
#endif
      }
      else
      {
#if TARGET_OS_IPHONE
         char *tmp_path = ext_filter; /* Unused until the path is complete. */
         fill_pathname_expand_special(tmp_path,
               menu->scratch2_buf, PATH_MAX_LENGTH);
         fill_pathname_join_special(tmp_str, tmp_path,
               menu->scratch_buf, PATH_MAX_LENGTH);
#else
         fill_pathname_join_special(tmp_str, menu->scratch2_buf,
               menu->scratch_buf, PATH_MAX_LENGTH);
#endif
      }

      if (info->path)
         free(info->path);
      info->path = tmp_str;
   }

   ext_filter[0] = '\0';

   /* Browse Archive lists every member except in the overlay picker. */
   if (id == PUSH_ARCHIVE_OPEN && filebrowser_get_type() != FILEBROWSER_SELECT_OVERLAY)
   {
      free(info->exts);
      info->exts = NULL;
   }
   if (manual)
   {
      if (manual_exts)
      {
         strlcpy(ext_filter, manual_exts, ext_size);
         string_replace_all_chars(ext_filter, ' ', '|');
      }
      goto filter_ready;
   }

   switch (id)
   {
      case PUSH_ARCHIVE_OPEN:
         /* Overlay picker still wants only .cfg inside the archive. */
         if (filebrowser_get_type() == FILEBROWSER_SELECT_OVERLAY)
            memcpy(ext_filter, "cfg", sizeof("cfg"));
         break;
      case PUSH_DEFAULT:
         if (extensions && *extensions)
         {
            string_ext_list_merge_dedup(ext_filter, &_len, ext_size, extensions);
#ifdef HAVE_RMODTRACKER
            if (!is_session_browser)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "s3m|mod|xm");
#endif
         }
         break;
      case PUSH_ARCHIVE_OPEN_DETECT_CORE:
      case PUSH_DETECT_CORE_LIST:
         {
            /* The aggregate is already unique. Only raw core filters
             * need token-by-token merging into the empty buffer. */
            if (_len)
               memcpy(ext_filter, extensions, _len + 1);
            else if (extensions && *extensions)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, extensions);
#if defined(HAVE_AUDIOMIXER)
            if (multimedia_builtin_mediaplayer_enable)
            {
#if defined(HAVE_RMP3)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "mp3");
#endif
#if defined(HAVE_RVORBIS)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "ogg");
#endif
#if defined(HAVE_RFLAC)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "flac");
#endif
#if defined(HAVE_RWAV)
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "wav");
#endif
#ifdef HAVE_RAAC
#ifdef HAVE_RMP4
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "m4a");
#endif
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "aac");
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "loas|latm");
#endif
#ifdef HAVE_RDTS_DECODER
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "dts");
#endif
#ifdef HAVE_RAC3
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "ac3");
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "eac3");
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "ec3");
#endif
#ifdef HAVE_RLPCM
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "lpcm");
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "pcm");
#endif
#ifdef HAVE_ROPUS
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "opus");
#endif
#if defined(HAVE_RWEBM) && (defined(HAVE_ROPUS) || defined(HAVE_RVORBIS))
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "weba");
#endif
#ifdef HAVE_RMODTRACKER
               string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "s3m|mod|xm");
#endif
            }
#endif
         }
         break;
   }

   /* Do not invent a media-only filter for Browse Archive — see
    * PUSH_ARCHIVE_OPEN above. */
#if defined(HAVE_FFMPEG_CORE) || defined(HAVE_MPV)
   if (multimedia_builtin_mediaplayer_enable
         && id != PUSH_ARCHIVE_OPEN && !is_session_browser)
   {
      struct retro_system_info sysinfo = {0};
#if defined(HAVE_FFMPEG_CORE)
      libretro_ffmpeg_retro_get_system_info(&sysinfo);
#elif defined(HAVE_MPV)
      libretro_mpv_retro_get_system_info(&sysinfo);
#endif
      if (*sysinfo.valid_extensions)
      {
         string_ext_list_merge_dedup(ext_filter, &_len, ext_size, sysinfo.valid_extensions);
      }
   }
#endif

   /* Movies the menu previews with the in-tree demuxers */
#ifdef HAVE_RDVDPLAYER
   if (multimedia_builtin_mediaplayer_enable
         && id != PUSH_ARCHIVE_OPEN && !is_session_browser)
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "ifo|vob");
#endif
#ifdef HAVE_RAVI
   if (multimedia_builtin_mediaplayer_enable
         && id != PUSH_ARCHIVE_OPEN && !is_session_browser)
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "avi");
#endif
#if defined(HAVE_RWEBM) || defined(HAVE_RMP4)
   if (id != PUSH_ARCHIVE_OPEN && !is_session_browser)
   {
#ifdef HAVE_RWEBM
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "webm|mkv");
#endif
#ifdef HAVE_RMP4
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "mp4|m4v|mov");
#ifdef HAVE_RMPEG4
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "flv");
#endif
#endif
   }
#endif

#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   if (multimedia_builtin_imageviewer_enable
         && id != PUSH_ARCHIVE_OPEN && !is_session_browser)
   {
#if !defined(HAVE_RPDF) || HAVE_RPDF
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "pdf");
#endif
#ifdef HAVE_RPNG
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "png");
#endif
#ifdef HAVE_RJPEG
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "jpg|jpeg");
#endif
#ifdef HAVE_RBMP
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "bmp");
#endif
#ifdef HAVE_RTGA
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "tga");
#endif
#ifdef HAVE_RGIF
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "gif");
#endif
#ifdef HAVE_RWEBP
      string_ext_list_merge_dedup(ext_filter, &_len, ext_size, "webp");
#endif
   }
#endif

filter_ready:
   if (*ext_filter)
   {
      free(info->exts);
      info->exts = ext_filter;
   }
   else
      free(ext_filter);
   return deferred_push_dlist(info, state, settings);
}

GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_detect_core_list, PUSH_DETECT_CORE_LIST, DISPLAYLIST_CORES_DETECTED)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_archive_open_detect_core, PUSH_ARCHIVE_OPEN_DETECT_CORE, DISPLAYLIST_DEFAULT)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_archive_open, PUSH_ARCHIVE_OPEN, DISPLAYLIST_DEFAULT)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_default, PUSH_DEFAULT, DISPLAYLIST_DEFAULT)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_favorites_list, PUSH_DEFAULT, DISPLAYLIST_FAVORITES)

GENERIC_DEFERRED_PUSH_GENERAL(deferred_playlist_list, PUSH_DEFAULT, DISPLAYLIST_PLAYLIST)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_music_history_list, PUSH_DEFAULT, DISPLAYLIST_MUSIC_HISTORY)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_image_history_list, PUSH_DEFAULT, DISPLAYLIST_IMAGES_HISTORY)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_video_history_list, PUSH_DEFAULT, DISPLAYLIST_VIDEO_HISTORY)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_explore_list, PUSH_DEFAULT, DISPLAYLIST_EXPLORE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_contentless_cores_list, PUSH_DEFAULT, DISPLAYLIST_CONTENTLESS_CORES)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_special, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_SPECIAL)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_resolution, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_RESOLUTION)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_crt_super_resolution, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_CRT_SUPER_RESOLUTION)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_headset_refresh_rate, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_HEADSET_REFRESH_RATE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_audio_device, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_AUDIO_DEVICE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_midi_device, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_MIDI_DEVICE)
#ifdef HAVE_MICROPHONE
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_microphone_device, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_MICROPHONE_DEVICE)
#endif
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_video_shader_num_passes, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_NUM_PASSES)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_shader_parameter, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PARAMETER)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_shader_preset_parameter, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PRESET_PARAMETER)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_playlist_default_core, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_PLAYLIST_DEFAULT_CORE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_playlist_label_display_mode, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_PLAYLIST_LABEL_DISPLAY_MODE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_playlist_right_thumbnail_mode, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_playlist_left_thumbnail_mode, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_playlist_sort_mode, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_PLAYLIST_SORT_MODE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_scan_method, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_SCAN_METHOD)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_scan_use_db, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_SCAN_USE_DB)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_scan_db_select, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_SCAN_DB_SELECT)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_manual_content_scan_system_name, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_manual_content_scan_core_name, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_MANUAL_CONTENT_SCAN_CORE_NAME)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_disk_index, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_DISK_INDEX)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_retropad_bind, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_RETROPAD_BIND)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_device_type, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_DEVICE_TYPE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_description, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_DESCRIPTION)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_description_kbd, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_DESCRIPTION_KBD)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_select_reserved_device, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_SELECT_RESERVED_DEVICE)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_plays_as, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_PLAYS_AS)
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_plays_as_add, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_PLAYS_AS_ADD)
#ifdef ANDROID
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_input_select_physical_keyboard, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD)
#endif
#ifdef HAVE_NETWORKING
GENERIC_DEFERRED_PUSH_GENERAL(deferred_push_dropdown_box_list_netplay_mitm_server, PUSH_DEFAULT, DISPLAYLIST_DROPDOWN_LIST_NETPLAY_MITM_SERVER)
#endif
GENERIC_DEFERRED_PUSH(deferred_push_add_to_playlist_list,          DISPLAYLIST_ADD_TO_PLAYLIST_LIST)
GENERIC_DEFERRED_PUSH(deferred_push_add_to_playlist_quickmenu,     DISPLAYLIST_ADD_TO_PLAYLIST_QUICKMENU)

typedef struct menu_cbs_deferred_enum
{
   uint32_t label;
   int (*cb)(menu_displaylist_info_t *info);
} menu_cbs_deferred_enum_t;

static enum msg_hash_enums menu_cbs_deferred_enum_row(const void *rows,
      size_t i)
{
   return (enum msg_hash_enums)((const menu_cbs_deferred_enum_t*)rows)[i].label;
}

typedef struct menu_cbs_deferred_info
{
   enum msg_hash_enums type;
   int (*cb)(menu_displaylist_info_t *info);
} menu_cbs_deferred_info_t;

static enum msg_hash_enums menu_cbs_deferred_info_row(const void *rows, size_t i)
{
   return ((const menu_cbs_deferred_info_t*)rows)[i].type;
}

static int menu_cbs_init_bind_deferred_push_compare_label(
      menu_file_list_cbs_t *cbs,
      const char *label)
{
   static uint16_t slots[512];
   static menu_label_index_t ix = MENU_LABEL_INDEX(slots);
   int row;

   static const menu_cbs_deferred_info_t info_list[] = {
      {MENU_ENUM_LABEL_DEFERRED_DUMP_DISC_LIST, deferred_push_dump_disk_list},
#ifdef HAVE_LAKKA
      {MENU_ENUM_LABEL_DEFERRED_EJECT_DISC, deferred_push_eject_disc},
#endif
      {MENU_ENUM_LABEL_DEFERRED_LOAD_DISC_LIST, deferred_push_load_disk_list},
      {MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST, deferred_push_favorites_list},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST, deferred_push_dropdown_box_list},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL, deferred_push_dropdown_box_list_special},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_RESOLUTION, deferred_push_dropdown_box_list_resolution},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION, deferred_push_dropdown_box_list_crt_super_resolution},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE, deferred_push_dropdown_box_list_headset_refresh_rate},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_AUDIO_DEVICE, deferred_push_dropdown_box_list_audio_device},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MIDI_DEVICE, deferred_push_dropdown_box_list_midi_device},
#ifdef HAVE_MICROPHONE
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE, deferred_push_dropdown_box_list_microphone_device},
      {MENU_ENUM_LABEL_DEFERRED_MICROPHONE_SETTINGS_LIST, deferred_push_microphone_settings_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES, deferred_push_dropdown_box_list_video_shader_num_passes},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER, deferred_push_dropdown_box_list_shader_parameter},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER, deferred_push_dropdown_box_list_shader_preset_parameter},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE, deferred_push_dropdown_box_list_playlist_default_core},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE, deferred_push_dropdown_box_list_playlist_label_display_mode},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE, deferred_push_dropdown_box_list_playlist_right_thumbnail_mode},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE, deferred_push_dropdown_box_list_playlist_left_thumbnail_mode},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE, deferred_push_dropdown_box_list_playlist_sort_mode},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX, deferred_push_dropdown_box_list_disk_index},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND, deferred_push_dropdown_box_list_input_retropad_bind},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE, deferred_push_dropdown_box_list_input_device_type},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION, deferred_push_dropdown_box_list_input_description},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD, deferred_push_dropdown_box_list_input_description_kbd},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE, deferred_push_dropdown_box_list_input_select_reserved_device},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS, deferred_push_dropdown_box_list_input_plays_as},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD, deferred_push_dropdown_box_list_input_plays_as_add},
#ifdef ANDROID
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD, deferred_push_dropdown_box_list_input_select_physical_keyboard},
#endif
#ifdef HAVE_NETWORKING
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER, deferred_push_dropdown_box_list_netplay_mitm_server},
#endif
      {MENU_ENUM_LABEL_DEFERRED_BROWSE_URL_LIST, deferred_push_browse_url_list},
      {MENU_ENUM_LABEL_DEFERRED_BROWSE_URL_START, deferred_push_browse_url_start},
      {MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST, deferred_push_core_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_LIST, deferred_push_core_information_list},
      {MENU_ENUM_LABEL_DEFERRED_CONFIGURATION_SETTINGS_LIST, deferred_push_configuration_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST, deferred_push_saving_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST, deferred_push_cloud_sync_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MIXER_STREAM_SETTINGS_LIST, deferred_push_mixer_stream_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST, deferred_push_logging_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST, deferred_push_frame_throttle_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_FRAME_TIME_COUNTER_SETTINGS_LIST, deferred_push_frame_time_counter_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST, deferred_push_rewind_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CHEAT_DETAILS_SETTINGS_LIST, deferred_push_cheat_details_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CHEAT_SEARCH_SETTINGS_LIST, deferred_push_cheat_search_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_ONSCREEN_DISPLAY_SETTINGS_LIST, deferred_push_onscreen_display_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST, deferred_push_onscreen_notifications_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST, deferred_push_onscreen_notifications_views_settings_list},
#if defined(HAVE_OVERLAY)
      {MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST, deferred_push_onscreen_overlay_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST, deferred_push_osk_overlay_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_OVERLAY_LIGHTGUN_SETTINGS_LIST, deferred_push_overlay_lightgun_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_OVERLAY_EDITOR_LIST, deferred_push_overlay_editor_list},
      {MENU_ENUM_LABEL_DEFERRED_OVERLAY_MOUSE_SETTINGS_LIST, deferred_push_overlay_mouse_settings_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_MENU_FILE_BROWSER_SETTINGS_LIST, deferred_push_menu_file_browser_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MEDIA_PLAYER_SETTINGS_LIST, deferred_push_media_player_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MENU_VIEWS_SETTINGS_LIST, deferred_push_menu_views_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_SETTINGS_VIEWS_SETTINGS_LIST, deferred_push_settings_views_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST, deferred_push_quick_menu_views_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST, deferred_push_menu_settings_list},
#ifdef _3DS
      {MENU_ENUM_LABEL_DEFERRED_MENU_BOTTOM_SETTINGS_LIST, deferred_push_menu_bottom_settings_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST, deferred_push_user_interface_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_POWER_MANAGEMENT_SETTINGS_LIST, deferred_push_power_management_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MENU_SOUNDS_LIST, deferred_push_menu_sounds_list},
      {MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST, deferred_push_retro_achievements_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CHEEVOS_APPEARANCE_SETTINGS_LIST, deferred_push_cheevos_appearance_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CHEEVOS_VISIBILITY_SETTINGS_LIST, deferred_push_cheevos_visibility_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_UPDATER_SETTINGS_LIST, deferred_push_updater_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST, deferred_push_network_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_SUBSYSTEM_SETTINGS_LIST, deferred_push_subsystem_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, deferred_push_session_setup},
      {MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST, deferred_push_session_core_list},
      {MENU_ENUM_LABEL_DEFERRED_NETWORK_HOSTING_SETTINGS_LIST, deferred_push_network_hosting_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_NETPLAY_KICK_LIST, deferred_push_netplay_kick_list},
      {MENU_ENUM_LABEL_DEFERRED_NETPLAY_BAN_LIST, deferred_push_netplay_ban_list},
      {MENU_ENUM_LABEL_DEFERRED_NETPLAY_LOBBY_FILTERS_LIST, deferred_push_netplay_lobby_filters_list},
      {MENU_ENUM_LABEL_DEFERRED_BLUETOOTH_SETTINGS_LIST, deferred_push_bluetooth_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_WIFI_SETTINGS_LIST, deferred_push_wifi_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_WIFI_NETWORKS_LIST, deferred_push_wifi_networks_list},
      {MENU_ENUM_LABEL_DEFERRED_LAKKA_SERVICES_LIST, deferred_push_lakka_services_list},
#ifdef HAVE_LAKKA_SWITCH
      {MENU_ENUM_LABEL_DEFERRED_LAKKA_SWITCH_OPTIONS_LIST, deferred_push_lakka_switch_options_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_USER_SETTINGS_LIST, deferred_push_user_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST, deferred_push_directory_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_PRIVACY_SETTINGS_LIST, deferred_push_privacy_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_MIDI_SETTINGS_LIST, deferred_push_midi_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST, deferred_push_camera_settings_list},
#ifdef HAVE_NETWORKING
      {MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST, deferred_push_core_content_dirs_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST, deferred_push_core_updater_list},
      {MENU_ENUM_LABEL_DEFERRED_PL_THUMBNAILS_UPDATER_LIST, deferred_push_pl_thumbnails_updater_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_LIST, deferred_push_core_content_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST, deferred_push_core_system_files_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_MUSIC, deferred_music_list},
      {MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST, deferred_music_history_list},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST, deferred_playlist_list},
      {MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST, deferred_image_history_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST, deferred_video_history_list},
      {MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST, deferred_explore_list},
      {MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST, deferred_contentless_cores_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST, deferred_push_input_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_MENU_SETTINGS_LIST, deferred_push_input_menu_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_TURBO_FIRE_SETTINGS_LIST, deferred_push_input_turbo_fire_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST, deferred_push_input_haptic_feedback_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_SENSOR_SETTINGS_LIST, deferred_push_input_sensor_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_SETUP_SETTINGS_LIST, deferred_push_input_port_setup_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_MAPPING_SETTINGS_LIST, deferred_push_input_mapping_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PERIPHERAL_SETTINGS_LIST, deferred_push_input_peripheral_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_BEHAVIOR_SETTINGS_LIST, deferred_push_input_behavior_settings_list},
#ifdef HAVE_NETWORKING
      {MENU_ENUM_LABEL_DEFERRED_NETPLAY_REQUEST_DEVICES_LIST, deferred_push_netplay_request_devices_list},
      {MSG_LINK_PLAY, deferred_push_link_play},
      {MSG_REMOTE_PAD_MENU, deferred_push_remote_pad_menu},
      {MSG_REMOTE_PAD_LAYOUT, deferred_push_remote_pad_layout},
      {MSG_REMOTE_PAD_RECEIVE, deferred_push_remote_pad_receive},
      {MENU_ENUM_LABEL_DEFERRED_NETWORK_REMOTE_USERS_LIST, deferred_push_network_remote_users_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_AI_SERVICE_SETTINGS_LIST, deferred_push_ai_service_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_ACCESSIBILITY_SETTINGS_LIST, deferred_push_accessibility_settings_list},
      {MENU_ENUM_LABEL_DISC_INFORMATION, deferred_push_disc_information},
      {MENU_ENUM_LABEL_SYSTEM_INFORMATION, deferred_push_system_information},
      {MENU_ENUM_LABEL_DISPLAY_INFORMATION, deferred_push_display_information},
      {MENU_ENUM_LABEL_DISPLAY_EDID_INFORMATION, deferred_push_display_edid_information},
      {MENU_ENUM_LABEL_INPUT_INFORMATION, deferred_push_input_information},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER, deferred_push_playlist_view_folder},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_OPTIONS, deferred_push_playlist_view_options},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT, deferred_push_playlist_view_sort},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_GROUP, deferred_push_playlist_view_group},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT, deferred_push_playlist_view_edit},
      {MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS, deferred_push_rpl_entry_actions},
      {MENU_ENUM_LABEL_DEFERRED_NETPLAY, deferred_push_netplay_sublist},
      {MENU_ENUM_LABEL_DEFERRED_DRIVER_SETTINGS_LIST, deferred_push_driver_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST, deferred_push_video_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST, deferred_push_video_fullscreen_mode_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_WINDOWED_MODE_SETTINGS_LIST, deferred_push_video_windowed_mode_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SYNCHRONIZATION_SETTINGS_LIST, deferred_push_video_synchronization_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST, deferred_push_video_output_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_THREADING_SETTINGS_LIST, deferred_push_video_threading_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST, deferred_push_video_scaling_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST, deferred_push_video_hdr_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_STEREO_SETTINGS_LIST, deferred_push_video_stereo_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST, deferred_push_video_game_screens_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST, deferred_push_video_views_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST, deferred_push_video_layout_next_settings_list},
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST, deferred_push_video_screen_settings_list},
#endif
#ifdef HAVE_VIDEO_WINDOWS
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST, deferred_push_video_hdr_display_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST, deferred_push_video_layout_display_settings_list},
#endif
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST, deferred_push_video_screen_shader_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_HEADSET_SETTINGS_LIST, deferred_push_video_headset_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_DLSS_NR_SETTINGS_LIST, deferred_push_video_dlss_nr_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CRT_SWITCHRES_SETTINGS_LIST, deferred_push_crt_switchres_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST, deferred_push_audio_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_AUDIO_SYNCHRONIZATION_SETTINGS_LIST, deferred_push_audio_synchronization_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_AUDIO_OUTPUT_SETTINGS_LIST, deferred_push_audio_output_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_AUDIO_THREADING_SETTINGS_LIST, deferred_push_audio_threading_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_AUDIO_MIXER_SETTINGS_LIST, deferred_push_audio_mixer_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST, deferred_push_latency_settings_list},
#if  defined(HAVE_LIBNX)
      {MENU_ENUM_LABEL_SWITCH_CPU_PROFILE, deferred_push_switch_cpu_profile},
#endif
#if defined(HAVE_LAKKA)
      {MENU_ENUM_LABEL_DEFERRED_CPU_PERFPOWER_LIST, deferred_push_cpu_perfpower},
      {MENU_ENUM_LABEL_DEFERRED_CPU_POLICY_ENTRY, deferred_push_cpu_policy},
#endif
      {MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST, deferred_push_remappings_port},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_LIST, deferred_push_accounts_list},
      {MENU_ENUM_LABEL_CORE_LIST, deferred_push_core_list},
      {MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, deferred_push_history_list},
      {MENU_ENUM_LABEL_SAVESTATE_LIST, deferred_push_savestate_list},
      {MENU_ENUM_LABEL_STATE_SLOT_RUN, deferred_push_state_slot_run},
      {MENU_ENUM_LABEL_CORE_OPTIONS, deferred_push_core_options},
      {MENU_ENUM_LABEL_DEFERRED_CORE_OPTION_OVERRIDE_LIST, deferred_push_core_option_override_list},
      {MENU_ENUM_LABEL_NETWORK_INFORMATION, deferred_push_network_information},
      {MENU_ENUM_LABEL_ONLINE_UPDATER, deferred_push_options},
      {MENU_ENUM_LABEL_INFORMATION_LIST, deferred_push_information_list},
      {MENU_ENUM_LABEL_INFORMATION, deferred_push_information},
      {MENU_ENUM_LABEL_SHADER_OPTIONS, deferred_push_shader_options},
      {MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST, deferred_user_binds_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_CONTROLLERS_LIST, deferred_push_input_port_controllers_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_ANALOG_LIST, deferred_push_input_port_analog_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_OPTIONS_LIST, deferred_push_input_port_options_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_PERIPHERALS_LIST, deferred_push_input_port_peripherals_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_RETROPAD_BINDS_LIST, deferred_push_input_retropad_binds_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_CONTROLLERS_LIST, deferred_push_input_controllers_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_HEADSET_CONTROLS_LIST, deferred_push_input_headset_controls_list},
      {MENU_ENUM_LABEL_DEFERRED_INPUT_HOTKEY_BINDS_LIST, deferred_push_input_hotkey_binds_list},
      {MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_OVERRIDE_OPTIONS, deferred_push_quick_menu_override_options},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_YOUTUBE_LIST, deferred_push_accounts_youtube_list},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_TWITCH_LIST, deferred_push_accounts_twitch_list},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_FACEBOOK_LIST, deferred_push_accounts_facebook_list},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_KICK_LIST, deferred_push_accounts_kick_list},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_SHADER_PRESET_MANAGER_LIST, deferred_push_video_shader_preset_manager},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_METHOD, deferred_push_dropdown_box_list_scan_method},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_USE_DB, deferred_push_dropdown_box_list_scan_use_db},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SCAN_DB_SELECT, deferred_push_dropdown_box_list_scan_db_select},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME, deferred_push_dropdown_box_list_manual_content_scan_system_name},
      {MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME, deferred_push_dropdown_box_list_manual_content_scan_core_name},
      {MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST, deferred_push_recording_settings_list},
      {MENU_ENUM_LABEL_COLLECTION, deferred_push_content_collection_list},
      {MENU_ENUM_LABEL_SETTINGS,   deferred_push_settings},
      {MENU_ENUM_LABEL_CONFIGURATIONS_LIST, deferred_push_configurations_list},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST, deferred_push_playlist_manager_list},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_SETTINGS, deferred_push_playlist_manager_settings},
      {MSG_MANAGE_DRIVES, deferred_push_manage_drives},
      {MENU_ENUM_LABEL_LOAD_CONTENT_LIST, deferred_push_load_content_list},
      {MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST, deferred_push_manual_content_scan_dir_list},
      {MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST, deferred_push_playlist_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST, deferred_push_database_manager_list_deferred},
      {MENU_ENUM_LABEL_CONFIGURATIONS, deferred_push_configurations},
      {MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_CHEEVOS_LIST, deferred_push_accounts_cheevos_list},
      {MENU_ENUM_LABEL_DATABASE_MANAGER_LIST, deferred_push_database_manager_list},
      {MENU_ENUM_LABEL_DEFERRED_ACHIEVEMENTS_SUBMENU_LIST, deferred_push_achievement_submenu_list},
      {MENU_ENUM_LABEL_ACHIEVEMENT_LIST, deferred_push_achievement_list},
      {MENU_ENUM_LABEL_CORE_COUNTERS, deferred_push_core_counters},
      {MENU_ENUM_LABEL_FRONTEND_COUNTERS, deferred_push_frontend_counters},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PARAMETERS, deferred_push_video_shader_preset_parameters},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS, deferred_push_video_shader_parameters},
      {MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS, deferred_push_core_cheat_options},
      {MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS, deferred_push_core_input_remapping_options},
      {MENU_ENUM_LABEL_DEFERRED_REMAP_FILE_MANAGER_LIST, deferred_push_remap_file_manager},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET, deferred_push_video_shader_preset},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND, deferred_push_video_shader_preset_prepend},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND, deferred_push_video_shader_preset_append},
      {MENU_ENUM_LABEL_VIDEO_SHADER_PASS, deferred_push_video_shader_pass},
      {MENU_ENUM_LABEL_VIDEO_FILTER, deferred_push_video_filter},
      {MENU_ENUM_LABEL_MENU_WALLPAPER, deferred_push_images},
      {MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN, deferred_push_audio_dsp_plugin},
      {MENU_ENUM_LABEL_INPUT_OVERLAY, deferred_push_input_overlay},
      {MENU_ENUM_LABEL_INPUT_OSK_OVERLAY, deferred_push_input_osk_overlay},
      {MENU_ENUM_LABEL_VIDEO_FONT_PATH, deferred_push_video_font_path},
      {MENU_ENUM_LABEL_XMB_FONT, deferred_push_xmb_font_path},
      {MENU_ENUM_LABEL_OZONE_FONT, deferred_push_ozone_font_path},
      {MENU_ENUM_LABEL_CHEAT_FILE_LOAD, deferred_push_cheat_file_load},
      {MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND, deferred_push_cheat_file_load_append},
      {MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_LIST, deferred_push_cheat_file_load_list},
      {MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_APPEND_LIST, deferred_push_cheat_file_load_append_list},
      {MENU_ENUM_LABEL_REMAP_FILE_LOAD, deferred_push_remap_file_load},
      {MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD, deferred_push_override_file_load},
      {MENU_ENUM_LABEL_RECORD_CONFIG, deferred_push_record_configfile},
      {MENU_ENUM_LABEL_STREAM_CONFIG, deferred_push_stream_configfile},
      {MENU_ENUM_LABEL_RGUI_MENU_THEME_PRESET, deferred_push_rgui_theme_preset},
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      {MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH, deferred_push_vulkan_driver},
#endif
      {MENU_ENUM_LABEL_NETPLAY, deferred_push_netplay},
      {MENU_ENUM_LABEL_CONTENT_SETTINGS, deferred_push_content_settings},
      {MENU_ENUM_LABEL_ADD_CONTENT_LIST, deferred_push_add_content_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_LIST, deferred_push_core_list_deferred},
      {MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET, deferred_push_core_collection_list_deferred},
      {MENU_ENUM_LABEL_DEFERRED_VIDEO_FILTER, deferred_push_video_filter},
      {MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST, deferred_push_detect_core_list},
      {MENU_ENUM_LABEL_FAVORITES, deferred_push_detect_core_list},
      {MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST, deferred_push_manual_content_scan_list},
      {MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE, deferred_push_manual_content_scan_dat_file},
      {MENU_ENUM_LABEL_DEFERRED_CORE_RESTORE_BACKUP_LIST, deferred_push_core_restore_backup_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_DELETE_BACKUP_LIST, deferred_push_core_delete_backup_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_LIST, deferred_push_core_manager_list},
#ifdef HAVE_MIST
      {MENU_ENUM_LABEL_DEFERRED_STEAM_SETTINGS_LIST, deferred_push_steam_settings_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_STEAM_LIST, deferred_push_core_manager_steam_list},
      {MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_STEAM_LIST, deferred_push_core_information_steam_list},
#endif
      {MENU_ENUM_LABEL_SIDELOAD_CORE_LIST, deferred_push_file_browser_select_sideload_core},
      {MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION_DETECT_CORE, deferred_archive_action_detect_core},
      {MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION, deferred_archive_action},
      {MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE, deferred_archive_open_detect_core},
      {MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN, deferred_archive_open},
#ifdef HAVE_NETWORKING
      {MENU_ENUM_LABEL_DEFERRED_LAKKA_LIST, deferred_push_lakka_list},
#endif
       {MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_LIST, deferred_push_add_to_playlist_list},
       {MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_QUICKMENU, deferred_push_add_to_playlist_quickmenu},

#ifdef HAVE_GAME_AI
      {MENU_ENUM_LABEL_CORE_GAME_AI_OPTIONS, deferred_push_core_game_ai_options},
#endif

#ifdef HAVE_SMBCLIENT
      {MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST, deferred_push_smb_client_settings_list},
      {MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS, deferred_push_smb_client_options},
#endif
#ifdef HAVE_NFSCLIENT
      {MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST, deferred_push_nfs_client_settings_list},
      {MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS, deferred_push_nfs_client_options},
#endif
   };

   /* Fast path: try O(1) enum_idx switch first before O(n) string scan */
   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      static uint16_t buckets[512];
      static menu_label_index_t ix = MENU_LABEL_INDEX(buckets);
      int row;

      /* The uniform dispatch cases as one const table, platform
       * guards carried inside; read-only, link-resolved storage.
       * Cases with extra logic stay in the switch below. */
      static const menu_cbs_deferred_enum_t deferred_push_map[] = {
         { MENU_ENUM_LABEL_MAIN_MENU, deferred_main_menu_list },
         { MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST, deferred_user_binds_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_CONTROLLERS_LIST, deferred_push_input_port_controllers_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_ANALOG_LIST, deferred_push_input_port_analog_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_OPTIONS_LIST, deferred_push_input_port_options_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_PERIPHERALS_LIST, deferred_push_input_port_peripherals_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_LIST, deferred_push_accounts_list },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST, deferred_push_playlist_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST, deferred_push_playlist_manager_list },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_SETTINGS, deferred_push_playlist_manager_settings },
         { MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST, deferred_push_recording_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_RETROPAD_BINDS_LIST, deferred_push_input_retropad_binds_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_CONTROLLERS_LIST, deferred_push_input_controllers_list },
         { MENU_ENUM_LABEL_DEFERRED_INPUT_HOTKEY_BINDS_LIST, deferred_push_input_hotkey_binds_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_CHEEVOS_LIST, deferred_push_accounts_cheevos_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_YOUTUBE_LIST, deferred_push_accounts_youtube_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_TWITCH_LIST, deferred_push_accounts_twitch_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_FACEBOOK_LIST, deferred_push_accounts_facebook_list },
         { MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_KICK_LIST, deferred_push_accounts_kick_list },
         { MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION_DETECT_CORE, deferred_archive_action_detect_core },
         { MENU_ENUM_LABEL_DEFERRED_ARCHIVE_ACTION, deferred_archive_action },
         { MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE, deferred_archive_open_detect_core },
         { MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN, deferred_archive_open },
         { MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY, deferred_push_history_list },
         { MENU_ENUM_LABEL_DATABASE_MANAGER_LIST, deferred_push_database_manager_list },
         { MENU_ENUM_LABEL_CHEAT_FILE_LOAD, deferred_push_cheat_file_load },
         { MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND, deferred_push_cheat_file_load_append },
         { MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_LIST, deferred_push_cheat_file_load_list },
         { MENU_ENUM_LABEL_DEFERRED_CHEAT_FILE_LOAD_APPEND_LIST, deferred_push_cheat_file_load_append_list },
         { MENU_ENUM_LABEL_REMAP_FILE_LOAD, deferred_push_remap_file_load },
         { MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD, deferred_push_override_file_load },
         { MENU_ENUM_LABEL_RECORD_CONFIG, deferred_push_record_configfile },
         { MENU_ENUM_LABEL_STREAM_CONFIG, deferred_push_stream_configfile },
         { MENU_ENUM_LABEL_RGUI_MENU_THEME_PRESET, deferred_push_rgui_theme_preset },
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         { MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH, deferred_push_vulkan_driver },
#endif
         { MENU_ENUM_LABEL_SHADER_OPTIONS, deferred_push_shader_options },
         { MENU_ENUM_LABEL_ONLINE_UPDATER, deferred_push_options },
         { MENU_ENUM_LABEL_NETPLAY, deferred_push_netplay },
         { MENU_ENUM_LABEL_CONTENT_SETTINGS, deferred_push_content_settings },
         { MENU_ENUM_LABEL_ADD_CONTENT_LIST, deferred_push_add_content_list },
         { MENU_ENUM_LABEL_CONFIGURATIONS_LIST, deferred_push_configurations_list },
         { MENU_ENUM_LABEL_LOAD_CONTENT_LIST, deferred_push_load_content_list },
         { MENU_ENUM_LABEL_LOAD_CONTENT_SPECIAL, deferred_push_load_content_special },
         { MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_DIR_LIST, deferred_push_manual_content_scan_dir_list },
         { MENU_ENUM_LABEL_INFORMATION_LIST, deferred_push_information_list },
         { MENU_ENUM_LABEL_INFORMATION, deferred_push_information },
         { MENU_ENUM_LABEL_DEFERRED_CORE_LIST, deferred_push_core_list_deferred },
         { MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET, deferred_push_core_collection_list_deferred },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_FILTER, deferred_push_video_filter },
         { MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST, deferred_push_database_manager_list_deferred },
         { MENU_ENUM_LABEL_NETWORK_INFORMATION, deferred_push_network_information },
         { MENU_ENUM_LABEL_ACHIEVEMENT_LIST, deferred_push_achievement_list },
         { MENU_ENUM_LABEL_CORE_COUNTERS, deferred_push_core_counters },
         { MENU_ENUM_LABEL_FRONTEND_COUNTERS, deferred_push_frontend_counters },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PARAMETERS, deferred_push_video_shader_preset_parameters },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS, deferred_push_video_shader_parameters },
         { MENU_ENUM_LABEL_SETTINGS, deferred_push_settings },
         { MENU_ENUM_LABEL_SAVESTATE_LIST, deferred_push_savestate_list },
         { MENU_ENUM_LABEL_STATE_SLOT_RUN, deferred_push_state_slot_run },
         { MENU_ENUM_LABEL_CORE_OPTIONS, deferred_push_core_options },
         { MENU_ENUM_LABEL_DEFERRED_CORE_OPTION_OVERRIDE_LIST, deferred_push_core_option_override_list },
         { MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS, deferred_push_core_cheat_options },
         { MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS, deferred_push_core_input_remapping_options },
         { MENU_ENUM_LABEL_DEFERRED_REMAP_FILE_MANAGER_LIST, deferred_push_remap_file_manager },
         { MENU_ENUM_LABEL_CORE_LIST, deferred_push_core_list },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER, deferred_push_playlist_view_folder },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_OPTIONS, deferred_push_playlist_view_options },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT, deferred_push_playlist_view_sort },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_GROUP, deferred_push_playlist_view_group },
         { MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT, deferred_push_playlist_view_edit },
         { MENU_ENUM_LABEL_PLAYLISTS_TAB, deferred_push_content_collection_list },
         { MENU_ENUM_LABEL_CONFIGURATIONS, deferred_push_configurations },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET, deferred_push_video_shader_preset },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND, deferred_push_video_shader_preset_prepend },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND, deferred_push_video_shader_preset_append },
         { MENU_ENUM_LABEL_VIDEO_SHADER_PASS, deferred_push_video_shader_pass },
         { MENU_ENUM_LABEL_VIDEO_FILTER, deferred_push_video_filter },
         { MENU_ENUM_LABEL_MENU_WALLPAPER, deferred_push_images },
         { MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN, deferred_push_audio_dsp_plugin },
         { MENU_ENUM_LABEL_INPUT_OVERLAY, deferred_push_input_overlay },
         { MENU_ENUM_LABEL_INPUT_OSK_OVERLAY, deferred_push_input_osk_overlay },
         { MENU_ENUM_LABEL_VIDEO_FONT_PATH, deferred_push_video_font_path },
         { MENU_ENUM_LABEL_XMB_FONT, deferred_push_xmb_font_path },
         { MENU_ENUM_LABEL_OZONE_FONT, deferred_push_ozone_font_path },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST, deferred_push_video_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST, deferred_push_video_fullscreen_mode_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_WINDOWED_MODE_SETTINGS_LIST, deferred_push_video_windowed_mode_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_SYNCHRONIZATION_SETTINGS_LIST, deferred_push_video_synchronization_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST, deferred_push_video_output_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_THREADING_SETTINGS_LIST, deferred_push_video_threading_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST, deferred_push_video_hdr_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_STEREO_SETTINGS_LIST, deferred_push_video_stereo_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST, deferred_push_video_game_screens_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST, deferred_push_video_views_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST, deferred_push_video_layout_next_settings_list },
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST, deferred_push_video_screen_settings_list },
#endif
#ifdef HAVE_VIDEO_WINDOWS
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST, deferred_push_video_hdr_display_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST, deferred_push_video_layout_display_settings_list },
#endif
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST, deferred_push_video_screen_shader_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_HEADSET_SETTINGS_LIST, deferred_push_video_headset_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_DLSS_NR_SETTINGS_LIST, deferred_push_video_dlss_nr_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST, deferred_push_video_scaling_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CRT_SWITCHRES_SETTINGS_LIST, deferred_push_crt_switchres_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CONFIGURATION_SETTINGS_LIST, deferred_push_configuration_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST, deferred_push_saving_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST, deferred_push_cloud_sync_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST, deferred_push_logging_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST, deferred_push_frame_throttle_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_FRAME_TIME_COUNTER_SETTINGS_LIST, deferred_push_frame_time_counter_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST, deferred_push_rewind_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CHEEVOS_APPEARANCE_SETTINGS_LIST, deferred_push_cheevos_appearance_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CHEEVOS_VISIBILITY_SETTINGS_LIST, deferred_push_cheevos_visibility_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_ACHIEVEMENTS_SUBMENU_LIST, deferred_push_achievement_submenu_list },
         { MENU_ENUM_LABEL_DEFERRED_ONSCREEN_DISPLAY_SETTINGS_LIST, deferred_push_onscreen_display_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST, deferred_push_audio_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_AUDIO_OUTPUT_SETTINGS_LIST, deferred_push_audio_output_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_AUDIO_THREADING_SETTINGS_LIST, deferred_push_audio_threading_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_AUDIO_SYNCHRONIZATION_SETTINGS_LIST, deferred_push_audio_synchronization_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST, deferred_push_latency_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST, deferred_push_core_settings_list },
         { MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_LIST, deferred_push_core_information_list },
         { MENU_ENUM_LABEL_DEFERRED_DUMP_DISC_LIST, deferred_push_dump_disk_list },
         { MENU_ENUM_LABEL_DEFERRED_CDROM_INFO_DETAIL_LIST, deferred_push_cdrom_info_detail_list },
         { MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST, deferred_push_detect_core_list },
         { MENU_ENUM_LABEL_FAVORITES, deferred_push_detect_core_list },
         { MENU_ENUM_LABEL_DEFERRED_MANUAL_CONTENT_SCAN_LIST, deferred_push_manual_content_scan_list },
         { MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE, deferred_push_manual_content_scan_dat_file },
         { MENU_ENUM_LABEL_DEFERRED_CORE_RESTORE_BACKUP_LIST, deferred_push_core_restore_backup_list },
         { MENU_ENUM_LABEL_DEFERRED_CORE_DELETE_BACKUP_LIST, deferred_push_core_delete_backup_list },
         { MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_LIST, deferred_push_core_manager_list },
         { MENU_ENUM_LABEL_SIDELOAD_CORE_LIST, deferred_push_file_browser_select_sideload_core },
         { MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_LIST, deferred_push_add_to_playlist_list },
         { MENU_ENUM_LABEL_DEFERRED_ADD_TO_PLAYLIST_QUICKMENU, deferred_push_add_to_playlist_quickmenu },
         { MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP, deferred_push_session_setup },
         { MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST, deferred_push_session_core_list },
      };

      if ((row = menu_enum_index_find(&ix, deferred_push_map,
               ARRAY_SIZE(deferred_push_map), menu_cbs_deferred_enum_row,
               (enum msg_hash_enums)cbs->enum_idx)) >= 0)
      {
         BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_map[row].cb);
         return 0;
      }

      switch (cbs->enum_idx)
      {

         case MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_LIST:
#ifdef HAVE_NETWORKING
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_core_content_list);
#endif
            break;
         case MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST:
#ifdef HAVE_NETWORKING
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_core_content_dirs_list);
#endif
            break;
         case MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST:
#ifdef HAVE_NETWORKING
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_core_system_files_list);
#endif
            break;
         case MENU_ENUM_LABEL_DEFERRED_PL_THUMBNAILS_UPDATER_LIST:
#ifdef HAVE_NETWORKING
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_pl_thumbnails_updater_list);
#endif
            break;
         case MENU_ENUM_LABEL_DEFERRED_LAKKA_LIST:
#ifdef HAVE_NETWORKING
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_lakka_list);
#endif
            break;
#if defined(HAVE_OVERLAY)
         case MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_onscreen_overlay_settings_list);
            break;
         case MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_osk_overlay_settings_list);
            break;
         case MENU_ENUM_LABEL_DEFERRED_OVERLAY_LIGHTGUN_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_overlay_lightgun_settings_list);
            break;
         case MENU_ENUM_LABEL_DEFERRED_OVERLAY_EDITOR_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_overlay_editor_list);
            break;
         case MENU_ENUM_LABEL_DEFERRED_OVERLAY_MOUSE_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_overlay_mouse_settings_list);
            break;
#endif
#ifdef HAVE_MICROPHONE
         case MENU_ENUM_LABEL_DEFERRED_MICROPHONE_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_microphone_settings_list);
            break;
#endif
#ifdef HAVE_LAKKA
         case MENU_ENUM_LABEL_DEFERRED_EJECT_DISC:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_eject_disc);
            break;
#endif
#ifdef HAVE_MIST
         case MENU_ENUM_LABEL_DEFERRED_STEAM_SETTINGS_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_steam_settings_list);
            break;
         case MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_STEAM_LIST:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_core_manager_steam_list);
            break;
#endif
#ifdef HAVE_GAME_AI
         case MENU_ENUM_LABEL_CORE_GAME_AI_OPTIONS:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_core_game_ai_options);
            break;
#endif
#ifdef HAVE_SMBCLIENT
         case MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_smb_client_options);
            break;
#endif
#ifdef HAVE_NFSCLIENT
         case MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS:
            BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_nfs_client_options);
            break;
#endif
         default:
            break; /* Fall through to string-based lookup below */
            }

      return 0;
   }

   /* Slow path: fall back to O(n) string comparison for labels
    * not matched by enum_idx (e.g. dynamically generated labels) */
   if (strcmp(label, "null") != 0)
   {
      if ((row = menu_label_index_find(&ix, info_list,
               ARRAY_SIZE(info_list), menu_cbs_deferred_info_row, label)) >= 0)
      {
         BIND_ACTION_DEFERRED_PUSH(cbs, info_list[row].cb);
         return 0;
      }

      /* MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL requires special
       * treatment, since the label has the format:
       *   <MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL>|<entry_name>
       * i.e. cannot use a normal string_is_equal() */
      if (string_starts_with(label,
         MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL_STR))
      {
         BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_rdb_entry_detail);
         return 0;
      }
   }

   return -1;
}

static int menu_cbs_init_bind_deferred_push_compare_type(
      menu_file_list_cbs_t *cbs, unsigned type)
{
   if (type == FILE_TYPE_PLAYLIST_COLLECTION)
   {
      BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_rdb_collection);
   }
   else if (type == MENU_SETTING_ACTION_CORE_DISK_OPTIONS)
   {
      BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_disk_options);
   }
   else if (type == MENU_SET_CDROM_INFO)
   {
      BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_cdrom_info_detail_list);
   }
   else
      return -1;

   return 0;
}

int menu_cbs_init_bind_deferred_push(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   BIND_ACTION_DEFERRED_PUSH(cbs, deferred_push_default);

   if (cbs->enum_idx != MENU_ENUM_LABEL_PLAYLIST_ENTRY &&
       menu_cbs_init_bind_deferred_push_compare_label(cbs, label) == 0)
      return 0;

   if (menu_cbs_init_bind_deferred_push_compare_type(
            cbs, type) == 0)
      return 0;

   return -1;
}
