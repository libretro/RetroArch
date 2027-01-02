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

#ifndef MENU_CBS_H__
#define MENU_CBS_H__

#include <stdlib.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include <queues/task_queue.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "menu_entries.h"

#include "../msg_hash.h"

RETRO_BEGIN_DECLS

/* Label to table-row lookup for the bind tables, whose rows name a
 * label by its msg_hash id and were matched by a linear string_is_equal
 * against msg_hash_to_str() of every row - for every entry appended,
 * though nearly all entries (files, playlist rows) match no row.  The
 * index hashes each row's string once per msg_hash generation into
 * caller-owned slots; a lookup is one hash of @label and a probe.
 * Same answers as the scan: the first row whose string equals @label. */
typedef struct menu_label_index
{
   uint16_t *buckets;     /* @cap entries: row + 1, 0 = empty    */
   size_t    cap;         /* power of two, at least twice the rows */
   unsigned  generation;  /* msg_hash generation buckets were built for */
} menu_label_index_t;

#define MENU_LABEL_INDEX(slots_array) \
   { (slots_array), sizeof(slots_array) / sizeof((slots_array)[0]), 0 }

/* @row_id returns the msg_hash id row @i of @rows names.
 * Returns the first matching row, or -1. */
int menu_label_index_find(menu_label_index_t *ix,
      const void *rows, size_t count,
      enum msg_hash_enums (*row_id)(const void *rows, size_t i),
      const char *label);

/* The same, for tables keyed by the entry's own msg_hash id rather
 * than its label: the first row naming @id, or -1.  Ids do not change
 * with the language, so the buckets are filled once. */
int menu_enum_index_find(menu_label_index_t *ix,
      const void *rows, size_t count,
      enum msg_hash_enums (*row_id)(const void *rows, size_t i),
      enum msg_hash_enums id);

enum
{
   ACTION_OK_DL_DEFAULT = 0,
   ACTION_OK_DL_DROPDOWN_BOX_LIST,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_SPECIAL,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_RESOLUTION,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_AUDIO_DEVICE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_MIDI_DEVICE,
#ifdef HAVE_MICROPHONE
   ACTION_OK_DL_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE,
#endif
   ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PARAMETER,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_SHADER_PRESET_PARAMETER,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE,
   ACTION_OK_DL_PLAYLIST_VIEW_FOLDER,
   ACTION_OK_DL_PLAYLIST_VIEW_OPTIONS,
   ACTION_OK_DL_PLAYLIST_VIEW_SORT,
   ACTION_OK_DL_PLAYLIST_VIEW_GROUP,
   ACTION_OK_DL_PLAYLIST_VIEW_EDIT,

   ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_METHOD,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_USE_DB,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_SCAN_DB_SELECT,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_DISK_INDEX,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS,
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD,
#ifdef ANDROID
   ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD,
#endif
#ifdef HAVE_NETWORKING
   ACTION_OK_DL_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER,
#endif
#ifdef HAVE_SMBCLIENT
   ACTION_OK_DL_CONTENT_SMB_BROWSE,
#endif
   ACTION_OK_DL_OPEN_ARCHIVE,
   ACTION_OK_DL_OPEN_ARCHIVE_DETECT_CORE,
   ACTION_OK_DL_MUSIC,
   ACTION_OK_DL_SCAN_DIR_LIST,
   ACTION_OK_DL_MANUAL_SCAN_DIR_LIST,
   ACTION_OK_DL_HELP,
   ACTION_OK_DL_RPL_ENTRY,
   ACTION_OK_DL_RDB_ENTRY,
   ACTION_OK_DL_CDROM_INFO_LIST,
   ACTION_OK_DL_AUDIO_DSP_PLUGIN,
   ACTION_OK_DL_VIDEO_FILTER,
   ACTION_OK_DL_OVERLAY_PRESET,
   ACTION_OK_DL_OSK_OVERLAY_PRESET,
   ACTION_OK_DL_VIDEO_FONT,
   ACTION_OK_DL_SHADER_PASS,
   ACTION_OK_DL_FAVORITES_LIST,
   ACTION_OK_DL_IMAGES_LIST,
   ACTION_OK_DL_VIDEO_LIST,
   ACTION_OK_DL_EXPLORE_LIST,
   ACTION_OK_DL_CONTENTLESS_CORES_LIST,
   ACTION_OK_DL_MUSIC_LIST,
   ACTION_OK_DL_SHADER_PARAMETERS,
   ACTION_OK_DL_SHADER_PRESET_MANAGER_LIST,
   ACTION_OK_DL_SHADER_PRESET,
   ACTION_OK_DL_SHADER_PRESET_PREPEND,
   ACTION_OK_DL_SHADER_PRESET_APPEND,
   ACTION_OK_DL_GENERIC,
   ACTION_OK_DL_PUSH_DEFAULT,
   ACTION_OK_DL_FILE_BROWSER_SELECT_FILE,
   ACTION_OK_DL_FILE_BROWSER_SELECT_DIR,
   ACTION_OK_DL_INPUT_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_CONTROLLERS_LIST,
   ACTION_OK_DL_INPUT_HEADSET_CONTROLS_LIST,
   ACTION_OK_DL_INPUT_TURBO_FIRE_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_SENSOR_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_PORT_SETUP_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_MAPPING_SETTINGS_LIST,
   ACTION_OK_DL_INPUT_PERIPHERAL_SETTINGS_LIST,
   ACTION_OK_DL_MANAGE_DRIVES,
   ACTION_OK_DL_INPUT_BEHAVIOR_SETTINGS_LIST,
   ACTION_OK_DL_NETPLAY_REQUEST_DEVICES_LIST,
   ACTION_OK_DL_LINK_PLAY,
   ACTION_OK_DL_REMOTE_PAD_MENU,
   ACTION_OK_DL_REMOTE_PAD_LAYOUT,
   ACTION_OK_DL_REMOTE_PAD_RECEIVE,
   ACTION_OK_DL_NETWORK_REMOTE_USERS_LIST,
   ACTION_OK_DL_REMAPPINGS_PORT_LIST,
   ACTION_OK_DL_INPUT_MENU_SETTINGS_LIST,
   ACTION_OK_DL_DRIVER_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_WINDOWED_MODE_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_SYNCHRONIZATION_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_OUTPUT_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_THREADING_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_SCALING_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_HDR_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_STEREO_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_GAME_SCREENS_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_VIEWS_LIST,
   ACTION_OK_DL_VIDEO_LAYOUT_NEXT_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_HEADSET_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_SCREEN_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_HDR_DISPLAY_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST,
   ACTION_OK_DL_VIDEO_SCREEN_SHADER_LIST,
   ACTION_OK_DL_VIDEO_DLSS_NR_SETTINGS_LIST,
   ACTION_OK_DL_CRT_SWITCHRES_SETTINGS_LIST,
   ACTION_OK_DL_AUDIO_SETTINGS_LIST,
   ACTION_OK_DL_AUDIO_OUTPUT_SETTINGS_LIST,
   ACTION_OK_DL_AUDIO_THREADING_SETTINGS_LIST,
#ifdef HAVE_MICROPHONE
   ACTION_OK_DL_MICROPHONE_SETTINGS_LIST,
#endif
   ACTION_OK_DL_AUDIO_SYNCHRONIZATION_SETTINGS_LIST,
   ACTION_OK_DL_AUDIO_MIXER_SETTINGS_LIST,
   ACTION_OK_DL_LATENCY_SETTINGS_LIST,
   ACTION_OK_DL_CONFIGURATION_SETTINGS_LIST,
   ACTION_OK_DL_SAVING_SETTINGS_LIST,
   ACTION_OK_DL_CLOUD_SYNC_SETTINGS_LIST,
   ACTION_OK_DL_LOGGING_SETTINGS_LIST,
   ACTION_OK_DL_FRAME_THROTTLE_SETTINGS_LIST,
   ACTION_OK_DL_FRAME_TIME_COUNTER_SETTINGS_LIST,
   ACTION_OK_DL_REWIND_SETTINGS_LIST,
   ACTION_OK_DL_CHEAT_DETAILS_SETTINGS_LIST,
   ACTION_OK_DL_CHEAT_SEARCH_SETTINGS_LIST,
   ACTION_OK_DL_CORE_SETTINGS_LIST,
   ACTION_OK_DL_CORE_INFORMATION_LIST,
#ifdef HAVE_MIST
   ACTION_OK_DL_CORE_INFORMATION_STEAM_LIST,
#endif
   ACTION_OK_DL_INPUT_RETROPAD_BINDS_LIST,
   ACTION_OK_DL_INPUT_HOTKEY_BINDS_LIST,
   ACTION_OK_DL_RECORDING_SETTINGS_LIST,
   ACTION_OK_DL_PLAYLIST_SETTINGS_LIST,
   ACTION_OK_DL_PLAYLIST_MANAGER_LIST,
   ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS,
   ACTION_OK_DL_ACCOUNTS_LIST,
   ACTION_OK_DL_ACCOUNTS_CHEEVOS_LIST,
   ACTION_OK_DL_ACCOUNTS_YOUTUBE_LIST,
   ACTION_OK_DL_ACCOUNTS_TWITCH_LIST,
   ACTION_OK_DL_ACCOUNTS_FACEBOOK_LIST,
   ACTION_OK_DL_ACCOUNTS_KICK_LIST,
   ACTION_OK_DL_USER_BINDS_LIST,
   ACTION_OK_DL_INPUT_PORT_CONTROLLERS_LIST,
   ACTION_OK_DL_INPUT_PORT_ANALOG_LIST,
   ACTION_OK_DL_INPUT_PORT_OPTIONS_LIST,
   ACTION_OK_DL_INPUT_PORT_PERIPHERALS_LIST,
   ACTION_OK_DL_CONTENT_LIST,
   ACTION_OK_DL_REMAP_FILE,
   ACTION_OK_DL_OVERRIDE_FILE,
   ACTION_OK_DL_RECORD_CONFIGFILE,
   ACTION_OK_DL_STREAM_CONFIGFILE,
   ACTION_OK_DL_DISK_IMAGE_APPEND_LIST,
   ACTION_OK_DL_SUBSYSTEM_ADD_LIST,
   ACTION_OK_DL_SUBSYSTEM_LOAD,
   ACTION_OK_DL_SESSION_CORE_LIST,
   ACTION_OK_DL_SESSION_ADD_ROM,
   ACTION_OK_DL_PLAYLIST_COLLECTION,
   ACTION_OK_DL_CONTENT_COLLECTION_LIST,
   ACTION_OK_DL_CHEAT_FILE,
   ACTION_OK_DL_CHEAT_FILE_APPEND,
   ACTION_OK_DL_CORE_LIST,
   ACTION_OK_DL_SIDELOAD_CORE_LIST,
   ACTION_OK_DL_LAKKA_LIST,
   ACTION_OK_DL_CONFIGURATIONS_LIST,
   ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH,
   ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH_DETECT_CORE,
   ACTION_OK_DL_PARENT_DIRECTORY_PUSH,
   ACTION_OK_DL_DIRECTORY_PUSH,
   ACTION_OK_DL_DATABASE_MANAGER_LIST,
   ACTION_OK_DL_CORE_UPDATER_LIST,
   ACTION_OK_DL_CORE_MANAGER_LIST,
#ifdef HAVE_MIST
   ACTION_OK_DL_STEAM_SETTINGS_LIST,
   ACTION_OK_DL_CORE_MANAGER_STEAM_LIST,
#endif
   ACTION_OK_DL_PL_THUMBNAILS_UPDATER_LIST,
   ACTION_OK_DL_BROWSE_URL_LIST,
   ACTION_OK_DL_CORE_CONTENT_LIST,
   ACTION_OK_DL_CORE_CONTENT_DIRS_LIST,
   ACTION_OK_DL_CORE_SYSTEM_FILES_LIST,
   ACTION_OK_DL_DEFERRED_LOAD_DISC_LIST,
   ACTION_OK_DL_DEFERRED_DUMP_DISC_LIST,
   ACTION_OK_DL_DEFERRED_CORE_LIST,
   ACTION_OK_DL_DEFERRED_CORE_LIST_SET,
   ACTION_OK_DL_MIXER_STREAM_SETTINGS_LIST,
   ACTION_OK_DL_ONSCREEN_DISPLAY_SETTINGS_LIST,
   ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST,
   ACTION_OK_DL_OSK_OVERLAY_SETTINGS_LIST,
   ACTION_OK_DL_OVERLAY_LIGHTGUN_SETTINGS_LIST,
   ACTION_OK_DL_OVERLAY_EDITOR_LIST,
   ACTION_OK_DL_OVERLAY_PARAMETERS_LIST,
   ACTION_OK_DL_OVERLAY_MOUSE_SETTINGS_LIST,
   ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST,
   ACTION_OK_DL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST,
   ACTION_OK_DL_MENU_VIEWS_SETTINGS_LIST,
   ACTION_OK_DL_SETTINGS_VIEWS_SETTINGS_LIST,
   ACTION_OK_DL_QUICK_MENU_VIEWS_SETTINGS_LIST,
   ACTION_OK_DL_QUICK_MENU_OVERRIDE_OPTIONS_LIST,
   ACTION_OK_DL_MENU_SETTINGS_LIST,
#ifdef _3DS
   ACTION_OK_DL_MENU_BOTTOM_SETTINGS_LIST,
#endif
   ACTION_OK_DL_AI_SERVICE_SETTINGS_LIST,
#ifdef HAVE_SMBCLIENT
   ACTION_OK_DL_SMB_CLIENT_SETTINGS_LIST,
#endif
#ifdef HAVE_NFSCLIENT
   ACTION_OK_DL_NFS_CLIENT_SETTINGS_LIST,
#endif
   ACTION_OK_DL_ACCESSIBILITY_SETTINGS_LIST,
   ACTION_OK_DL_USER_INTERFACE_SETTINGS_LIST,
   ACTION_OK_DL_POWER_MANAGEMENT_SETTINGS_LIST,
   ACTION_OK_DL_CPU_PERFPOWER_SETTINGS_LIST,
   ACTION_OK_DL_CPU_POLICY_SETTINGS_LIST,
   ACTION_OK_DL_MENU_SOUNDS_LIST,
   ACTION_OK_DL_MENU_FILE_BROWSER_SETTINGS_LIST,
   ACTION_OK_DL_MEDIA_PLAYER_SETTINGS_LIST,
   ACTION_OK_DL_RETRO_ACHIEVEMENTS_SETTINGS_LIST,
   ACTION_OK_DL_CHEEVOS_APPEARANCE_SETTINGS_LIST,
   ACTION_OK_DL_CHEEVOS_VISIBILITY_SETTINGS_LIST,
   ACTION_OK_DL_ACHIEVEMENTS_SUBMENU_LIST,
   ACTION_OK_DL_UPDATER_SETTINGS_LIST,
   ACTION_OK_DL_BLUETOOTH_SETTINGS_LIST,
   ACTION_OK_DL_WIFI_SETTINGS_LIST,
   ACTION_OK_DL_WIFI_NETWORKS_LIST,
   ACTION_OK_DL_NETWORK_SETTINGS_LIST,
   ACTION_OK_DL_SUBSYSTEM_SETTINGS_LIST,
   ACTION_OK_DL_SESSION_SETUP,
   ACTION_OK_DL_NETWORK_HOSTING_SETTINGS_LIST,
   ACTION_OK_DL_NETPLAY_KICK_LIST,
   ACTION_OK_DL_NETPLAY_BAN_LIST,
   ACTION_OK_DL_NETPLAY_LOBBY_FILTERS_LIST,
   ACTION_OK_DL_LAKKA_SERVICES_LIST,
   ACTION_OK_DL_LAKKA_SWITCH_OPTIONS_LIST,
   ACTION_OK_DL_USER_SETTINGS_LIST,
   ACTION_OK_DL_DIRECTORY_SETTINGS_LIST,
   ACTION_OK_DL_PRIVACY_SETTINGS_LIST,
   ACTION_OK_DL_MIDI_SETTINGS_LIST,
   ACTION_OK_DL_CAMERA_SETTINGS_LIST,
   ACTION_OK_DL_LOAD_DISC_LIST,
   ACTION_OK_DL_DUMP_DISC_LIST,
#ifdef HAVE_LAKKA
   ACTION_OK_DL_EJECT_DISC,
#endif
   ACTION_OK_DL_BROWSE_URL_START,
   ACTION_OK_DL_CONTENT_SETTINGS,
   ACTION_OK_DL_CDROM_INFO_DETAIL_LIST,
   ACTION_OK_DL_RGUI_MENU_THEME_PRESET,
   ACTION_OK_DL_VULKAN_DRIVER,
   ACTION_OK_DL_MANUAL_CONTENT_SCAN_LIST,
   ACTION_OK_DL_MANUAL_CONTENT_SCAN_DAT_FILE,
   ACTION_OK_DL_CORE_RESTORE_BACKUP_LIST,
   ACTION_OK_DL_CORE_DELETE_BACKUP_LIST,
   ACTION_OK_DL_SAVESTATE_LIST,
   ACTION_OK_DL_CORE_OPTION_OVERRIDE_LIST,
   ACTION_OK_DL_CORE_OPTIONS_LIST,
   ACTION_OK_DL_REMAP_FILE_MANAGER_LIST,
   ACTION_OK_DL_ADD_TO_PLAYLIST,
   ACTION_OK_DL_ADD_TO_PLAYLIST_QUICKMENU
};

/* Function callbacks */
int action_cb_push_dropdown_item_resolution(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx);

int action_cancel_pop_default(const char *path,
      const char *label, unsigned type, size_t idx);

int action_cancel_pop_with_new_pos(const char *path,
      const char *label, unsigned type, size_t idx, size_t new_idx);

#ifdef HAVE_OVERLAY
#define OZ_OVERLAY_HOME_PATH "builtin:overlay-home"
#define OZ_OVERLAY_TEMPLATE_PATH "builtin:overlay-template"
bool menu_overlay_is_chooser(const char *path);
const char *menu_overlay_picker_path(unsigned scope);
unsigned menu_overlay_picker_scope(const char *path);
bool menu_overlay_apply_assignment(unsigned scope, const char *path);
#endif

int generic_action_ok_displaylist_push(const char *path, const char *new_path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned action_type);

int generic_action_cheat_toggle(size_t idx, unsigned type, const char *label,
      bool wraparound);

int action_delete_savestate(const char *path, const char *label,
      unsigned type, size_t idx);

int action_ok_path_use_directory(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx);

void action_ok_manual_content_scan_set_dir(const char *content_dir);

bool action_ok_manual_content_scan_dir_browsing(void);

unsigned libretro_device_get_size(unsigned *devices, size_t devices_size, unsigned port);

/* Loads the remap file at @path, handing the core the device types it
 * sets. */
bool menu_remap_file_load(const char *path);

/* Saves the remaps as @name in the core's remap folder. */
int menu_remap_file_save_as(const char *name);

/* Loads override file @path in place of the overrides in effect,
 * keeping which pad plays as which player. */
bool menu_override_file_load(const char *path);

/* Saves the settings that differ from the config as override @name,
 * telling the outcome as the menu does: 1 saved, 0 or -1 not. */
int menu_override_file_save_as(const char *name);

/* Saves the menu shader as preset @name, telling the outcome. */
bool menu_shader_preset_save_as(const char *name);

/* End of function callbacks */

/* Parent menu distinctions shared by both directional binders. */
enum menu_cbs_parent
{
   MENU_CBS_PARENT_OTHER,
   MENU_CBS_PARENT_CORE,
   MENU_CBS_PARENT_MAIN,
   MENU_CBS_PARENT_TAB,
   MENU_CBS_PARENT_PLAYLISTS
};

enum menu_cbs_navigation
{
   MENU_CBS_NAV_DEFAULT,
   MENU_CBS_NAV_MAIN,
   MENU_CBS_NAV_GROUP,
   MENU_CBS_NAV_SCROLL
};

int menu_cbs_init_bind_left(menu_file_list_cbs_t *cbs,
      unsigned type, enum menu_cbs_parent parent, enum menu_cbs_navigation nav);

int menu_cbs_init_bind_right(menu_file_list_cbs_t *cbs,
      unsigned type, enum menu_cbs_parent parent, enum menu_cbs_navigation nav);

int menu_cbs_init_bind_get_string_representation(menu_file_list_cbs_t *cbs,
      const char *path, const char *label,
      unsigned type, size_t idx);

struct core_option;

/* Borrow a drawn row's sublabel or core option value. NULL means the
 * caller must run the callback, which copies and truncates. */
const char *menu_cbs_borrow_sublabel(const menu_file_list_cbs_t *cbs,
      const struct core_option *option);

const char *menu_cbs_core_option_value(const menu_file_list_cbs_t *cbs,
      const struct core_option *option);

/* Borrow a plain action value. NULL requests full row resolution. */
const char *menu_cbs_plain_action_value(const menu_file_list_cbs_t *cbs);

bool menu_cbs_plain_playlist_value(const menu_file_list_cbs_t *cbs,
      unsigned *width, char *value, size_t len);

/* Borrow an unformatted browser filename with no separate description.
 * NULL means the caller must resolve the title and sublabel normally. */
const char *menu_cbs_get_file_caption(const struct menu_row *item);

int menu_cbs_init_bind_label(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

/* The sublabel a menu entry with this enum would show, for a caller
 * that has no file list: the desktop companions use it for tooltips
 * on settings widgets. Resolves table-driven sublabels (which the bound
 * callback can only read back through a list) and function-driven
 * ones that do not need the list. Returns the length written, 0 when
 * the entry has none. */
size_t menu_cbs_sublabel_for_enum(enum msg_hash_enums enum_idx,
      unsigned type, size_t size, char *s, size_t len);

int menu_cbs_init_bind_sublabel(menu_file_list_cbs_t *cbs,
      const char *path, const char *label,
      unsigned type, size_t idx);

int menu_cbs_init_bind_info(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

bool menu_cbs_start_resets_setting(const menu_file_list_cbs_t *cbs);

int menu_cbs_init_bind_start(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

int menu_cbs_init_bind_drag(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

void menu_apply_wallpaper_path(const char *path);
int menu_cbs_init_bind_drop(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

int menu_cbs_init_bind_cancel(menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label,
      unsigned type, size_t idx,
      const char *menu_label, size_t menu_lbl_len);

int menu_cbs_init_bind_ok(menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label,
      unsigned type, size_t idx,
      const char *menu_label, size_t menu_lbl_len);

int menu_cbs_init_bind_deferred_push(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

int menu_cbs_init_bind_select(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

int menu_cbs_init_bind_scan(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

const char *menu_cbs_plain_title(const char *label);

int menu_cbs_init_bind_title(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx);

#ifdef HAVE_LIBRETRODB
int action_scan_directory(const char *path,
      const char *label, unsigned type, size_t idx);

int action_scan_file(const char *path,
      const char *label, unsigned type, size_t idx);
#endif

/* Loads menu->scratch2_buf (directory) + menu->scratch_buf (file),
 * detecting the core. */
int menu_load_content_file(const char *file, const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx, bool file_reference);
int menu_load_content_path(const char *path, unsigned core_type);
int menu_load_core_path(const char *path);

int action_ok_load_archive_detect_core(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx);

int action_ok_core_option_dropdown_list(const char *path,
      const char *label, unsigned type, size_t idx, size_t entry_idx);

void cb_generic_download(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err);

#ifdef HAVE_NETWORKING
int action_ok_download_bundle(enum msg_hash_enums enum_idx);
#endif

int menu_action_ok_playlist_view_options(size_t idx);

RETRO_END_DECLS

#endif
