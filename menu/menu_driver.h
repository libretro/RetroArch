/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#ifndef __MENU_DRIVER_H__
#define __MENU_DRIVER_H__

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <formats/image.h>
#include <queues/task_queue.h>
#include <retro_miscellaneous.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "menu_defines.h"
#include "menu_input.h"
#include "../input/input_osk.h"
#include "menu_entries.h"
#include "menu_shader.h"
#include "../gfx/gfx_animation.h"
#include "../gfx/gfx_display.h"
#include "../gfx/gfx_thumbnail.h"
#include "../camera/camera_driver.h"
#include "../gfx/font_driver.h"
#include "../performance_counters.h"


RETRO_BEGIN_DECLS

#ifndef MAX_COUNTERS
#define MAX_COUNTERS 64
#endif

#ifndef MAX_CHEAT_COUNTERS
#define MAX_CHEAT_COUNTERS 6000
#endif

/* Measure or assign the writable buffers used by the row resolver.
 * Playlist icons need the filename even without a value callback. A
 * popup slider can replace its anchor value after capture. */
static INLINE size_t menu_entry_snapshot_text(const struct menu_row *item,
      bool show_help, bool anchor, struct menu_row_view *entry, char *text)
{
   const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)item->actiondata;
   size_t bytes = 0;
   if (item->type == FILE_TYPE_PLAYLIST_COLLECTION
         || (cbs && (cbs->setting || cbs->action_get_value
               || cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS)))
   {
      if (entry)
         entry->path_buffer = text;
      bytes += NAME_MAX_LENGTH;
   }
   if (anchor || (cbs && cbs->action_get_value))
   {
      if (entry)
         entry->value_buffer = text + bytes;
      bytes += NAME_MAX_LENGTH;
   }
   if (!cbs)
      return bytes;
   if (cbs->action_label ||
         cbs->file_extension_state != MENU_FILE_BROWSER_EXTENSION_STATE_FULL)
   {
      if (entry)
         entry->rich_label = text + bytes;
      bytes += MENU_LABEL_MAX_LENGTH;
   }
   else if (entry)
      entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
   if (show_help && (cbs->action_sublabel
         || (cbs->setting && item->alt && *item->alt)))
   {
      if (entry)
         entry->sublabel_buffer = text + bytes;
      bytes += MENU_LABEL_MAX_LENGTH;
   }
   return bytes;
}

/* Only shorten rendered file labels. The original path and the user's
 * extension visibility policy stay with the entry resolver. */
static INLINE bool menu_entry_is_filename(unsigned type)
{
   return type == FILE_TYPE_PLAIN || type == FILE_TYPE_CARCHIVE
       || type == FILE_TYPE_IN_CARCHIVE || type == FILE_TYPE_IMAGE
       || type == FILE_TYPE_IMAGEVIEWER || type == FILE_TYPE_MOVIE
       || type == FILE_TYPE_MUSIC;
}

/* Drivers that hide all browser badges can skip the value request.
 * Size and date metadata use the same callbacks and must stay enabled. */
static INLINE bool menu_entry_has_browser_badge(const menu_rows_t *list, size_t i)
{
   const struct menu_row *item;
   const menu_file_list_cbs_t *cbs;
   if (!list->browser_sortable && !list->browser_preview)
      return false;
   item = &list->list[i];
   if (item->type == FILE_TYPE_PARENT_DIRECTORY)
   {
      unsigned width;
      return menu_cbs_get_file_badge(item, &width) != NULL;
   }
   cbs  = (const menu_file_list_cbs_t*)item->actiondata;
   return cbs && !cbs->setting && !cbs->file_unit
         && (menu_entry_is_filename(item->type) || item->type == FILE_TYPE_DIRECTORY);
}

#define SCROLL_INDEX_SIZE          (2 * (26 + 2) + 1)

#ifdef __EMSCRIPTEN__
/* This task reads a variable that is set asynchronously, so the first check might fail.
 * Check more often because it is cheap and to avoid a long period of missing power info. */
#define POWERSTATE_CHECK_INTERVAL  1000000
#else
#define POWERSTATE_CHECK_INTERVAL  (30 * 1000000)
#endif

#define DATETIME_CHECK_INTERVAL    1000000
/* Single-click playlist button hold: entry drawing stays
 * suppressed for this long (us) after the click */
#define MENU_DRAW_ENTRY_DELAY      500000

#define MENU_LIST_GET(list, idx) ((list) ? ((list)->menu_stack[(idx)]) : NULL)

#define MENU_LIST_GET_SELECTION(list, idx) ((list) ? ((list)->selection_buf[(idx)]) : NULL)

#define MENU_LIST_GET_STACK_SIZE(list, idx) ((list)->menu_stack[(idx)]->size)

#define MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, idx) ((menu_st->entries.list) ? MENU_LIST_GET_SELECTION(menu_st->entries.list, (unsigned)idx) : NULL)
/* Or'd into the selection handed to update_savestate_thumbnail_path:
 * reload the thumbnail even when its path is unchanged, as after the
 * state under it was saved again or deleted. A list holds nowhere
 * near this many rows. */
#define MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD 0x80000000u

#define MENU_ENTRIES_NEEDS_REFRESH(menu_st) (!((menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH) || !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH)))

/* How long a press marks a controller's rows */
#define MENU_PAD_PRESSED_HOLD_US 1000000

/* Whether a press on the controller in @slot marks its rows now */
/* menu_state.frame_work: what a frame has to do beyond drawing */
enum menu_frame_work
{
   /* a deferred playlist read (playlist_init_cached_deferred()) */
   MENU_FRAME_WORK_PLAYLIST = (1 << 0),
   /* presses to look for: two connected controllers show one name,
    * or did at the last frame */
   MENU_FRAME_WORK_PAD_FIND = (1 << 1),
   MENU_FRAME_WORK_PYROWAVE = (1 << 2)
};

#define MENU_PAD_MARKED(menu_st, slot) ((slot) < MAX_INPUT_DEVICES \
      && (((menu_st)->pads_marked >> (slot)) & 1))

#define MENU_SETTINGS_CORE_INFO_NONE             0xffff
#define MENU_SETTINGS_CORE_OPTION_NONE           0xffff
#define MENU_SETTINGS_CHEEVOS_NONE               0xffff
#define MENU_SETTINGS_CORE_OPTION_START          0x10000
#define MENU_SETTINGS_CHEEVOS_START              0x40000
#define MENU_SETTINGS_NETPLAY_ROOMS_START        0x80000

/* "Normalize" non-alphabetical entries so they
 * are lumped together for purposes of jumping. */
#define ELEM_GET_FIRST_CHAR(ret) ((ret < 'a') ? ('a' - 1) : (ret > 'z') ? ('z' + 1) : ret)

enum menu_settings_type
{
   MENU_SETTINGS_NONE       = FILE_TYPE_LAST + 1,
   MENU_SETTINGS,
   MENU_SETTINGS_TAB,
   MENU_HISTORY_TAB,
   MENU_FAVORITES_TAB,
   MENU_MUSIC_TAB,
   MENU_VIDEO_TAB,
   MENU_IMAGES_TAB,
   MENU_NETPLAY_TAB,
   MENU_EXPLORE_TAB,
   MENU_CONTENTLESS_CORES_TAB,
   MENU_ADD_TAB,
   MENU_PLAYLISTS_TAB,
   MENU_SETTING_DROPDOWN_ITEM,
   MENU_SETTING_DROPDOWN_ITEM_RESOLUTION,
   MENU_SETTING_DROPDOWN_ITEM_CRT_SUPER_RESOLUTION,
   MENU_SETTING_DROPDOWN_ITEM_HEADSET_REFRESH_RATE,
   MENU_SETTING_DROPDOWN_ITEM_VIDEO_SCREEN_SHADER,
   MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM,
   MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PRESET_PARAM,
   MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_NUM_PASS,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_DEFAULT_CORE,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LABEL_DISPLAY_MODE,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_RIGHT_THUMBNAIL_MODE,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LEFT_THUMBNAIL_MODE,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_SORT_MODE,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_SORT,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_GROUP,
   MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_VIEW_EDIT,

   MENU_SETTING_DROPDOWN_ITEM_SCAN_METHOD,
   MENU_SETTING_DROPDOWN_ITEM_SCAN_USE_DB,
   MENU_SETTING_DROPDOWN_ITEM_SCAN_DB_SELECT,
   MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_SYSTEM_NAME,
   MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_CORE_NAME,
   MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_RETROPAD_BIND,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_DEVICE_TYPE,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_DEVICE_INDEX,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_SELECT_RESERVED_DEVICE,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_PLAYS_AS,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_PLAYS_AS_ADD,
#ifdef ANDROID
    MENU_SETTING_DROPDOWN_ITEM_INPUT_SELECT_PHYSICAL_KEYBOARD,
#endif
   MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION,
   MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION_KBD,
   MENU_SETTING_DROPDOWN_ITEM_AUDIO_DEVICE,
#ifdef HAVE_MICROPHONE
   MENU_SETTING_DROPDOWN_ITEM_MICROPHONE_DEVICE,
#endif
#ifdef HAVE_NETWORKING
   MENU_SETTING_DROPDOWN_ITEM_NETPLAY_MITM_SERVER,
#endif
   MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM,
   MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM,
   MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM,
   MENU_SETTING_DROPDOWN_SETTING_INT_ITEM,
   MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM,
   MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM_SPECIAL,
   MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM_SPECIAL,
   MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM_SPECIAL,
   MENU_SETTING_DROPDOWN_SETTING_INT_ITEM_SPECIAL,
   MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL,
   MENU_SETTING_NO_ITEM,
   MENU_SETTING_DRIVER,
   MENU_SETTING_ACTION,
   MENU_SETTING_ACTION_RUN,
   MENU_SETTING_ACTION_CLOSE,
   MENU_SETTING_ACTION_CLOSE_HORIZONTAL,
   MENU_SETTING_ACTION_CORE_OPTIONS,
   MENU_SETTING_ACTION_CORE_OPTION_OVERRIDE_LIST,
   MENU_SETTING_ACTION_CORE_INPUT_REMAPPING_OPTIONS,
   MENU_SETTING_ACTION_REMAP_FILE_MANAGER_LIST,
   MENU_SETTING_ACTION_CORE_CHEAT_OPTIONS,
   MENU_SETTING_ACTION_CORE_MANAGER_OPTIONS,
#ifdef HAVE_MIST
   MENU_SETTING_ACTION_CORE_MANAGER_STEAM_OPTIONS,
   MENU_SETTING_ACTION_CORE_STEAM_INSTALL,
   MENU_SETTING_ACTION_CORE_STEAM_UNINSTALL,
#endif
   MENU_SETTING_ACTION_CORE_DISK_OPTIONS,
   MENU_SETTING_ACTION_CORE_SHADER_OPTIONS,
   MENU_SETTING_ACTION_SAVESTATE,
   MENU_SETTING_ACTION_LOADSTATE,
   MENU_SETTING_ACTION_PLAYREPLAY,
   MENU_SETTING_ACTION_RECORDREPLAY,
   MENU_SETTING_ACTION_HALTREPLAY,
   MENU_SETTING_ACTION_SCREENSHOT,
   MENU_SETTING_ACTION_DELETE_ENTRY,
   MENU_SETTING_ACTION_RESET,
   MENU_SETTING_ACTION_CORE_LOCK,
   MENU_SETTING_ACTION_CORE_SET_STANDALONE_EXEMPT,
   MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK,
   MENU_SETTING_ACTION_CORE_TRUST,
   MENU_SETTING_ACTION_CORE_DELETE,
   MENU_SETTING_ACTION_FAVORITES_DIR, /* "Start Directory" */
   MENU_SETTING_ACTION_CHEAT_USER_DIR,
   MENU_SETTING_ACTION_CHEAT_DOWNLOADED_DIR,
   MENU_SETTING_STRING_OPTIONS,
   MENU_SETTING_GROUP,
   MENU_SETTING_SUBGROUP,
   MENU_SETTING_HORIZONTAL_MENU,
   MENU_SETTING_ACTION_PAUSE_ACHIEVEMENTS,
   MENU_SETTING_ACTION_RESUME_ACHIEVEMENTS,
   MENU_INFO_ACHIEVEMENTS_SERVER_UNREACHABLE,
   MENU_SETTING_PLAYLIST_MANAGER_DEFAULT_CORE,
   MENU_SETTING_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE,
   MENU_SETTING_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE,
   MENU_SETTING_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE,
   MENU_SETTING_PLAYLIST_MANAGER_SORT_MODE,
   MENU_BLUETOOTH,
   MENU_WIFI,
   MENU_WIFI_DISCONNECT,
   MENU_ROOM,
   MENU_ROOM_LAN,
   MENU_ROOM_RELAY,
   MENU_NETPLAY_LAN_SCAN,
   MENU_NETPLAY_KICK,
   MENU_NETPLAY_BAN,
   MENU_INFO_MESSAGE,
   MENU_SETTINGS_SHADER_PARAMETER_0,
   MENU_SETTINGS_SHADER_PARAMETER_LAST = MENU_SETTINGS_SHADER_PARAMETER_0 + (GFX_MAX_PARAMETERS - 1),
   MENU_SETTINGS_SHADER_PRESET_PARAMETER_0,
   MENU_SETTINGS_SHADER_PRESET_PARAMETER_LAST = MENU_SETTINGS_SHADER_PRESET_PARAMETER_0 + (GFX_MAX_PARAMETERS - 1),
   MENU_SETTINGS_SHADER_PASS_0,
   MENU_SETTINGS_SHADER_PASS_LAST = MENU_SETTINGS_SHADER_PASS_0 + (GFX_MAX_SHADERS - 1),
   MENU_SETTINGS_SHADER_PASS_FILTER_0,
   MENU_SETTINGS_SHADER_PASS_FILTER_LAST = MENU_SETTINGS_SHADER_PASS_FILTER_0  + (GFX_MAX_SHADERS - 1),
   MENU_SETTINGS_SHADER_PASS_SCALE_0,
   MENU_SETTINGS_SHADER_PASS_SCALE_LAST = MENU_SETTINGS_SHADER_PASS_SCALE_0  + (GFX_MAX_SHADERS - 1),
   MENU_SETTINGS_SHADER_PASS_SIMULATED_RES_0,
   MENU_SETTINGS_SHADER_PASS_SIMULATED_RES_LAST = MENU_SETTINGS_SHADER_PASS_SIMULATED_RES_0 + (GFX_MAX_SHADERS - 1),

   MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX,
   MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_IMAGE_APPEND,
   MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_CYCLE_TRAY_STATUS,

   MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,

   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN,
   MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_END = MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN + MENU_SETTINGS_AUDIO_MIXER_MAX_STREAMS,
   MENU_SETTINGS_BIND_BEGIN,
   MENU_SETTINGS_BIND_LAST = MENU_SETTINGS_BIND_BEGIN + RARCH_ANALOG_RIGHT_Y_MINUS,
   MENU_SETTINGS_BIND_ALL_LAST = MENU_SETTINGS_BIND_BEGIN + RARCH_MENU_TOGGLE,

   MENU_SETTINGS_CUSTOM_BIND,
   MENU_SETTINGS_CUSTOM_BIND_KEYBOARD,
   MENU_SETTINGS_CUSTOM_BIND_ALL,
   MENU_SETTINGS_CUSTOM_BIND_DEFAULT_ALL,
   MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN,
   MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_END = MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN + (MAX_COUNTERS - 1),
   MENU_SETTINGS_PERF_COUNTERS_BEGIN,
   MENU_SETTINGS_PERF_COUNTERS_END = MENU_SETTINGS_PERF_COUNTERS_BEGIN + (MAX_COUNTERS - 1),
   MENU_SETTINGS_CHEAT_BEGIN,
   MENU_SETTINGS_CHEAT_END = MENU_SETTINGS_CHEAT_BEGIN + (MAX_CHEAT_COUNTERS - 1),

   MENU_SETTINGS_INPUT_LIBRETRO_DEVICE,
   MENU_SETTINGS_INPUT_ANALOG_DPAD_MODE,
   MENU_SETTINGS_INPUT_INPUT_REMAP_PORT,
   MENU_SETTINGS_INPUT_BEGIN,
   /* Begin+ count needs to synced with setting_append_list_input_player_options() header items */
   MENU_SETTINGS_INPUT_BINDS_BEGIN = MENU_SETTINGS_INPUT_BEGIN + 13,
   MENU_SETTINGS_INPUT_END = MENU_SETTINGS_INPUT_BINDS_BEGIN + RARCH_CUSTOM_BIND_LIST_END,
   MENU_SETTINGS_INPUT_DESC_BEGIN,
   MENU_SETTINGS_INPUT_DESC_END = MENU_SETTINGS_INPUT_DESC_BEGIN + (RARCH_ANALOG_BIND_LIST_END * MAX_USERS),
   MENU_SETTINGS_INPUT_DESC_KBD_BEGIN,
   MENU_SETTINGS_INPUT_DESC_KBD_END = MENU_SETTINGS_INPUT_DESC_KBD_BEGIN + (RARCH_MAX_KEYS * MAX_USERS),
   MENU_SETTINGS_REMAPPING_PORT_BEGIN,
   MENU_SETTINGS_REMAPPING_PORT_END = MENU_SETTINGS_REMAPPING_PORT_BEGIN + (MAX_USERS),
   /* Settings > Input > Controllers: a connected controller by its
    * slot, then from MAX_INPUT_DEVICES the Plays As entry of one that
    * is gone */
   MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN,
   MENU_SETTINGS_INPUT_PLAYS_AS_END = MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN + (MAX_INPUT_DEVICES + MAX_USERS),

   MENU_SETTINGS_SUBSYSTEM_LOAD,
   MENU_SETTINGS_SUBSYSTEM_ADD,
   MENU_SETTINGS_SUBSYSTEM_LAST = MENU_SETTINGS_SUBSYSTEM_ADD + RARCH_MAX_SUBSYSTEMS,
   MENU_SETTINGS_SESSION_CORE,
   MENU_SETTINGS_SESSION_CLEAR,
   MENU_SETTINGS_SESSION_START,
   MENU_SETTINGS_SESSION_SLOT_BASE,
   MENU_SETTINGS_SESSION_SLOT_LAST = MENU_SETTINGS_SESSION_SLOT_BASE + (4 - 1),
   MENU_SETTINGS_CHEAT_MATCH,

   MENU_SET_SCREEN_BRIGHTNESS,

#if defined(HAVE_LIBNX)
   MENU_SET_SWITCH_CPU_PROFILE,
#endif

   MENU_SETTINGS_CPU_POLICY_SET_MINFREQ,
   MENU_SETTINGS_CPU_POLICY_SET_MAXFREQ,
   MENU_SETTINGS_CPU_POLICY_SET_GOVERNOR,
   MENU_SETTINGS_CPU_MANAGED_SET_MINFREQ,
   MENU_SETTINGS_CPU_MANAGED_SET_MAXFREQ,

   MENU_SET_CDROM_LIST,
   MENU_SET_LOAD_CDROM_LIST,
   MENU_SET_EJECT_DISC,
   MENU_SET_CDROM_INFO,
   MENU_SETTING_ACTION_DELETE_PLAYLIST,
   MENU_SETTING_ACTION_PLAYLIST_MANAGER_RESET_CORES,
   MENU_SETTING_ACTION_PLAYLIST_MANAGER_CLEAN_PLAYLIST,
   MENU_SETTING_ACTION_PLAYLIST_MANAGER_REFRESH_PLAYLIST,

   MENU_SETTING_SCAN_METHOD,
   MENU_SETTING_SCAN_USE_DB,
   MENU_SETTING_SCAN_DB_SELECT,
   MENU_SETTING_MANUAL_CONTENT_SCAN_DIR,
   MENU_SETTING_MANUAL_CONTENT_SCAN_SYSTEM_NAME,
   MENU_SETTING_MANUAL_CONTENT_SCAN_CORE_NAME,
   MENU_SETTING_ACTION_MANUAL_CONTENT_SCAN_START,

   MENU_SETTING_ACTION_CORE_CREATE_BACKUP,
   MENU_SETTING_ACTION_CORE_RESTORE_BACKUP,
   MENU_SETTING_ITEM_CORE_RESTORE_BACKUP,
   MENU_SETTING_ACTION_CORE_DELETE_BACKUP,
   MENU_SETTING_ITEM_CORE_DELETE_BACKUP,

   MENU_SETTING_ACTION_VIDEO_FILTER_REMOVE,
   MENU_SETTING_ACTION_AUDIO_DSP_PLUGIN_REMOVE,

   MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_CREATE,
   MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_REMOVE,
   MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_CREATE,
   MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_REMOVE,
   MENU_SETTING_ACTION_CORE_OPTIONS_RESET,
   MENU_SETTING_ACTION_CORE_OPTIONS_FLUSH,

   MENU_SETTING_ACTION_REMAP_FILE_LOAD,
   MENU_SETTING_ACTION_REMAP_FILE_SAVE_AS,
   MENU_SETTING_ACTION_REMAP_FILE_SAVE_CORE,
   MENU_SETTING_ACTION_REMAP_FILE_SAVE_CONTENT_DIR,
   MENU_SETTING_ACTION_REMAP_FILE_SAVE_GAME,
   MENU_SETTING_ACTION_REMAP_FILE_REMOVE_CORE,
   MENU_SETTING_ACTION_REMAP_FILE_REMOVE_CONTENT_DIR,
   MENU_SETTING_ACTION_REMAP_FILE_REMOVE_GAME,
   MENU_SETTING_ACTION_REMAP_FILE_RESET,
   MENU_SETTING_ACTION_REMAP_FILE_FLUSH,

   MENU_SETTING_ACTION_VIDEO_GAME_LAYOUTS_SAVE,
   MENU_SETTING_ACTION_VIDEO_GAME_LAYOUTS_REMOVE,

   MENU_SETTING_ACTION_CONTENTLESS_CORE_RUN,
   MENU_SETTING_ACTION_STATE_SLOT_RUN,

   MENU_SETTING_QR_SHARE,
   MENU_SETTING_QR_PASTE,
   MENU_SETTING_QR_SCAN,
   MENU_SETTING_QR_UNDO,
   MENU_SETTINGS_LAST
};

int menu_confirm_port_reset(unsigned port);

#ifdef HAVE_RQR
bool menu_profile_qr_has_undo(unsigned profile);
bool menu_profile_qr_open(unsigned type, unsigned profile);
int menu_profile_qr_confirm(const char *text);
#endif

struct menu_list
{
   menu_rows_t **menu_stack;
   size_t menu_stack_size;
   menu_rows_t **selection_buf;
   size_t selection_buf_size;
};

typedef struct menu_list menu_list_t;

typedef struct menu_ctx_load_image
{
   void *data;
   enum menu_image_type type;
} menu_ctx_load_image_t;

enum menu_thumbnail_refresh_reason
{
   MENU_THUMBNAIL_REFRESH_CONTENT,
   MENU_THUMBNAIL_REFRESH_TYPE,
   MENU_THUMBNAIL_REFRESH_ICON,
   MENU_THUMBNAIL_REFRESH_GRID,
   MENU_THUMBNAIL_REFRESH_COVER,
   MENU_THUMBNAIL_REFRESH_PREVIEW
};

typedef struct menu_ctx_driver
{
   /* Set a framebuffer texture. This is used for instance by RGUI. */
   void  (*set_texture)(void *data);
   /* Render a messagebox to the screen. */
   void  (*render_messagebox)(void *data, const char *msg);
   void  (*render)(void *data, unsigned dims, bool is_idle);
   void  (*frame)(void *data, video_frame_info_t *video_info);
   /* Initializes the menu driver. (setup) */
   void* (*init)(void**, bool);
   /* Frees the menu driver. (teardown) */
   void  (*free)(void*);
   /* This will be invoked when we are running a hardware context
    * and we have just flushed the state. For instance - we have
    * just toggled fullscreen, the GL driver did a teardown/setup -
    * we now need to rebuild all of our textures and state for the
    * menu driver. */
   void  (*context_reset)(void *data, bool video_is_threaded);
   /* This will be invoked when we are running a hardware context
    * and the context in question wants to tear itself down. All
    * textures and related state on the menu driver will also
    * be freed up then. */
   void  (*context_destroy)(void *data);
   void  (*populate_entries)(void *data,
         const char *path, const char *label,
         unsigned k);
   void  (*toggle)(void *userdata, bool);
   /* This will clear the navigation position. */
   void  (*navigation_clear)(void *, bool);
   /* This will decrement the navigation position by one. */
   void  (*navigation_decrement)(void *data);
   /* This will increment the navigation position by one. */
   void  (*navigation_increment)(void *data);
   void  (*navigation_set)(void *data, bool);
   void  (*navigation_set_last)(void *data);
   /* This will descend the navigation position by one alphabet letter. */
   void  (*navigation_descend_alphabet)(void *, size_t *);
   /* This will ascend the navigation position by one alphabet letter. */
   void  (*navigation_ascend_alphabet)(void *, size_t *);
   /* Initializes a new menu list. */
   bool  (*lists_init)(void*);
   void  (*list_insert)(void *userdata,
         menu_rows_t *list, const char *, const char *, const char *, size_t,
         unsigned);
   int   (*list_prepend)(void *userdata,
         menu_rows_t *list, const char *, const char *, size_t);
   void  (*list_free)(menu_rows_t *list, size_t, size_t);
   void  (*list_clear)(menu_rows_t *list);
   void  (*list_cache)(void *data, enum menu_list_type, unsigned);
   int   (*list_push)(void *data, void *userdata, menu_displaylist_info_t*, unsigned);
   size_t(*list_get_selection)(void *data);
   size_t(*list_get_size)(void *data, enum menu_list_type type);
   void *(*list_get_entry)(void *data, enum menu_list_type type, unsigned i);
   void  (*list_set_selection)(void *data, menu_rows_t *list);
   int   (*bind_init)(menu_file_list_cbs_t *cbs,
         const char *path, const char *label, unsigned type, size_t idx);
   /* Load an image for use by the menu driver */
   bool  (*load_image)(void *userdata, void *data, enum menu_image_type type);
   const char *ident;
   int (*environ_cb)(enum menu_environ_cb type, void *data, void *userdata);
   void (*update_thumbnail_path)(void *data, unsigned i, char pos);
   void (*update_thumbnail_image)(void *data);
   void (*refresh_thumbnail_image)(void *data, size_t i,
         enum menu_thumbnail_refresh_reason reason);
   void (*set_thumbnail_content)(void *data, const char *s);
   int  (*osk_ptr_at_pos)(void *data, int x, int y, unsigned dims);
   bool (*osk_pointer_over_textbox)(void *data, int x, int y, unsigned dims);
   void (*update_savestate_thumbnail_path)(void *data, unsigned i);
   void (*update_savestate_thumbnail_image)(void *data);
   int (*pointer_down)(void *data, unsigned x, unsigned y, unsigned ptr,
         menu_file_list_cbs_t *cbs,
         struct menu_row_view *entry, unsigned action);
   int (*pointer_up)(void *data, unsigned x, unsigned y, unsigned ptr,
         enum menu_input_pointer_gesture gesture,
         menu_file_list_cbs_t *cbs,
         struct menu_row_view *entry, unsigned action);
   /* This will be invoked whenever a menu entry action
    * (menu_entry_action()) is performed */
   int (*entry_action)(void *userdata, struct menu_row_view *entry, size_t i, enum menu_action action);
   /* Move the list itself by the given number of mouse wheel
    * notches, negative towards the top, leaving the selection
    * where it is. Drivers whose list position *is* the selection
    * leave this NULL and keep getting MENU_ACTION_UP/DOWN.
    * Returns false when the driver cannot scroll right now. */
   bool (*wheel_scroll)(void *userdata, int notches);
} menu_ctx_driver_t;

typedef struct
{
   uint64_t state;

   const menu_ctx_driver_t *driver_ctx;
   void *userdata;

   char *core_buf;
   size_t core_len;
   /* The Content Downloader's directory index, kept apart from core_buf
    * so backing out of a category rebuilds it without a new fetch. */
   char *core_dirs_buf;
   size_t core_dirs_len;
   /* The newest fetch into each of the two: an older one that lands
    * after it is dropped rather than overwriting the newer list. */
   const void *core_buf_transfer;
   const void *core_dirs_buf_transfer;

   /* This is used for storing intermediary variables
    * that get used later on during menu actions -
    * for instance, selecting a shader pass for a shader
    * slot */
   struct
   {
      unsigned                unsigned_var;
   } scratchpad;
   unsigned rpl_entry_selection_ptr;
   int16_t state_slot_run;

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   /* Used to cache the type and directory
    * of the last shader preset/pass loaded
    * via the menu file browser */
   struct
   {
      enum rarch_shader_type preset_type;
      enum rarch_shader_type pass_type;

      char pass_dir[DIR_MAX_LENGTH];
      char preset_dir[DIR_MAX_LENGTH];
      char preset_file_name[NAME_MAX_LENGTH];
      char pass_file_name[NAME_MAX_LENGTH];
   } last_shader_selection;
#endif

   /* Used to cache the last start content
    * loaded via the menu file browser */
   struct
   {
      char directory[DIR_MAX_LENGTH];
      char file_name[NAME_MAX_LENGTH];
   } last_start_content;

   char menu_state_msg[MENU_LABEL_MAX_LENGTH];
   /* A string that outlives the iteration (msg_hash's) shown in place
    * of menu_state_msg without copying it there; NULL for the buffer */
   const char *menu_state_text;
   /* Scratchpad variables. These are used for instance
    * by the filebrowser when having to store intermediary
    * paths (subdirs/previous dirs/current dir/path, etc).
    */
   char deferred_path[PATH_MAX_LENGTH];
   char scratch_buf[PATH_MAX_LENGTH];
   char scratch2_buf[PATH_MAX_LENGTH];
   char db_playlist_file[PATH_MAX_LENGTH];
   char filebrowser_label[NAME_MAX_LENGTH];
   char detect_content_path[PATH_MAX_LENGTH];

   /* A playlist entry was run from its Load State list: the content
    * load starts at state_slot_run (-1 for Auto). Consumed by the
    * load it was pushed with, which may run frames later. */
   bool state_slot_run_pending;

   /* The Controllers row to put the cursor back on: a controller's
    * row type less MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN, and one, or
    * PLAYS_AS_ROW_HEADSET for Headset Controls (menu_displaylist.c);
    * 0 for none. */
   unsigned plays_as_row;
   /* Port N Controls > Controllers as last made, N and the index of
    * its first link, while no other list was made since; N is 0 for
    * none. */
   unsigned plays_as_page;
   unsigned plays_as_rows;
} menu_handle_t;

/* The text the menu's message box shows */
#define MENU_STATE_TEXT(menu) ((menu)->menu_state_text \
      ? (menu)->menu_state_text : (menu)->menu_state_msg)

struct menu_state
{
   /* Timers */
   retro_time_t current_time_us;
   retro_time_t volume_preview_until;
   uint32_t volume_preview_color;
   unsigned volume_preview_row;
   uint8_t volume_preview_position;
   uint8_t volume_preview_height;
   uint8_t volume_preview_rounding;
   /* Time of the input poll whose state menu_event() reads this
    * frame, and of the poll taken for the next frame. The menu
    * collects its input before polling, so the state it acts on is
    * one poll old; navigation auto-repeat measures a hold between
    * polls so that a stall after the last poll is not counted as
    * time the button was held. */
   retro_time_t input_time_us;
   retro_time_t input_last_time_us;
   /* The user sends input through a physical pad slot. Profile zero
    * means no poll yet, otherwise the last classified slot plus one. */
   unsigned legend_port;
   unsigned legend_pad;
   unsigned legend_profile;
   unsigned legend_family;
   unsigned legend_generation;
   uint32_t legend_held[MAX_USERS]; /* pad below, mapped keys above */
   uint16_t legend_keys;
   uint16_t legend_sticks[MAX_USERS];
#ifdef HAVE_OVERLAY
   uint16_t overlay_clip_keys;
   uint8_t overlay_clip_held;
   bool overlay_parameter_left; /* Scoped to pointer-up dispatch. */
   bool overlay_canvas_direct; /* Skip the underlying parameter list on Back. */
   size_t overlay_picker_depth;
   unsigned overlay_picker_assignment; /* Scope + 1, or zero for a template. */
   unsigned overlay_canvas_action;
   bool overlay_canvas_pending; /* Enter once, after the preset loads. */
   bool overlay_reload_pending; /* Apply the editor preset on menu exit. */
#endif
   bool legend_keyboard;
   bool legend_pointer;
   bool settings_category_preview; /* Scoped to a passive category push. */
   menu_input_t input_state;               /* retro_time_t alignment */

   /* How long a held direction has been repeating, in real time: held
    * Left/Right on a number speeds up by it. Set by menu_event(). */
   retro_time_t action_press_time;

   /* When each controller slot last had a button pressed while a list
    * of the controllers was shown and two connected ones shared a
    * name; 0 for not since */
   retro_time_t pad_pressed_us[MAX_INPUT_DEVICES];

   struct menu_bind_state input_binds;     /* uint64_t alignment */

   gfx_thumbnail_path_data_t *thumbnail_path_data;
   menu_handle_t *driver_data;
#if defined(HAVE_THREADS) && defined(HAVE_LANGEXTRA) && (defined(HAVE_RGUI) || defined(HAVE_PIX16))
   struct bitmapfont_preload *han_preload;
#endif
   void *userdata;
   const menu_ctx_driver_t *driver_ctx;
   const char **input_dialog_keyboard_buffer;

   struct
   {
      rarch_setting_t *list_settings;
      menu_list_t *list;
      size_t begin;
   } entries;
   size_t   selection_ptr;
   size_t   external_image_row; /* One-based selection for the open pasted/dropped image. */
   size_t   contentless_core_ptr;

   /* Quick jumping indices with L/R.
    * Rebuilt when parsing directory. */
   struct
   {
      size_t   index_list[SCROLL_INDEX_SIZE];
      unsigned index_size;
      unsigned acceleration;
      /* entries this frame's Up or Down moves: set by a held
       * direction's repeat (as many as its speed made due since the last
       * frame); 0 for a press, which moves as the acceleration says */
      unsigned steps;
      enum menu_scroll_mode mode;
   } scroll;

   /* unsigned alignment */
   unsigned input_dialog_kb_idx;
   unsigned video_screen_selected;
   /* What Game Screens was last built with: its layout, and the running
    * game's enum video_game_layouts */
   unsigned screen_layout_listed;
   unsigned game_layouts_listed;
   /* The slots whose rows read "Pressed", a bit each */
   uint32_t pads_marked;
   /* Each slot's buttons and hats down at the last scan, folded */
   uint32_t pad_down[MAX_INPUT_DEVICES];
   /* The slots whose axes' rest is in pad_axis_rest, a bit each */
   uint32_t pad_rest_known;
   menu_dialog_t dialog_st;
   enum menu_input_dialog_kb_text_type input_dialog_kb_text_type;
#ifdef HAVE_RUNAHEAD
   unsigned int runahead_mode;
#endif

   /* int16_t alignment */
   menu_input_pointer_hw_state_t input_pointer_hw_state;
   /* Where each slot's axes were as the scan began: a trigger rests at
    * one end, a stick in the middle */
   int16_t pad_axis_rest[MAX_INPUT_DEVICES][INPUT_PAD_VIEW_AXES];
   /* Each slot's axes half their range off that rest at the last scan,
    * a bit each */
   uint16_t pad_axis_off[MAX_INPUT_DEVICES];

   uint16_t flags;
#ifdef HAVE_OVERLAY
   uint16_t overlay_types;
#endif

   /* When generating a menu list in menu_displaylist_build_list(),
    * the entry with a label matching 'pending_selection' will
    * be selected automatically */
   char pending_selection[PATH_MAX_LENGTH];
   /* Path of a configuration file whose load has been deferred
    * (see MENU_ST_FLAG_PENDING_CONFIG_REPLACE). The actual
    * config_replace() is performed from runloop_check_state(),
    * never from within menu iteration */
   char pending_config_path[PATH_MAX_LENGTH];

#ifdef HAVE_MENU
   char input_dialog_kb_label_setting[256];

   /* The on-screen keyboard, which is the menu's widget: what its keys
    * show, where its cursor is, and which page of keys is up. What it
    * types goes to the frontend's line of text, as a hardware key's
    * does. */
   char *osk_grid[45];
   int osk_ptr;
   enum osk_type osk_idx;
#endif
   unsigned char kb_key_state[RETROK_LAST];

   /* Keep the active action and its label stable across list changes. */
   struct menu_row_view iterate_entry;
   char iterate_label[MENU_LABEL_MAX_LENGTH];
   char iterate_path[NAME_MAX_LENGTH];

   /* A list of the controllers is shown and two connected ones show one
    * name: Ozone's footer says a press finds one */
   bool pad_find_hint;
   struct
   {
      retro_time_t idle_since;
      uint8_t held;
      uint8_t output;
      uint8_t winner;
      uint8_t pending;
      bool demo;
      bool ready;
   } socd_preview;
   /* The selected port's left and right sticks, sampled before navigation. */
   struct
   {
      enum msg_hash_enums id;
      float zone;
      uint16_t triggers[2];
      int16_t raw[2][2];
      int16_t output[2][2];
      bool clicked[2];
   } stick_preview;
#if defined(HAVE_NETWORKING) && defined(HAVE_OZONE)
   /* Compatible rooms grouped by the filters that would exclude them. */
   unsigned ozone_room_counts[8];
#endif
   /* The list on screen lists the controllers: kept while two of them
    * show one name (menu_driver_pads_list_made()) */
   bool pads_listed;
   /* enum menu_frame_work: a frame with none tests this alone */
   uint8_t frame_work;
   /* enum menu_timedate_date_order of the host's zone, taken on the main
    * thread when the menu opens and when Lakka's zone changes */
   uint8_t timedate_zone_order;
#ifdef HAVE_OVERLAY
   /* Port 1, before the menu turns stick deflection into directions. */
   int16_t overlay_stick_axes[2][2];
#endif

};

typedef struct menu_content_ctx_defer_info
{
   void *data;
   const char *dir;
   const char *path;
   const char *menu_label;
   char *s;
   size_t len;
} menu_content_ctx_defer_info_t;

typedef struct menu_ctx_displaylist
{
   menu_displaylist_info_t *info;
   unsigned type;
} menu_ctx_displaylist_t;

typedef struct menu_ctx_environment
{
   void *data;
   enum menu_environ_cb type;
} menu_ctx_environment_t;

typedef struct menu_ctx_pointer
{
   menu_file_list_cbs_t *cbs;
   struct menu_row_view *entry;
   unsigned x;
   unsigned y;
   unsigned ptr;
   unsigned action;
   int retcode;
   enum menu_input_pointer_gesture gesture;
} menu_ctx_pointer_t;

typedef struct menu_ctx_bind
{
   menu_file_list_cbs_t *cbs;
   const char *path;
   const char *label;
   size_t idx;
   unsigned type;
} menu_ctx_bind_t;

#if defined(HAVE_LIBRETRODB)
typedef struct explore_state explore_state_t;
#endif

typedef struct
{
   char *runtime_str;
   char *last_played_str;
   enum contentless_core_runtime_status status;
} contentless_core_runtime_info_t;

typedef struct
{
   char *licenses_str;
   contentless_core_runtime_info_t runtime;
} contentless_core_info_entry_t;

#if defined(HAVE_LIBRETRODB)
/* Stop at the next database value separator or the terminating NUL.
 * Explore and the database detail screen use the same delimiter. */
static INLINE const char *menu_database_value_end(const char *s)
{
   while (*s && !(*s == ' ' && s[1] == '/' && s[2] == ' '))
      s++;
   return s;
}

explore_state_t *menu_explore_build_list(const char *directory_playlist,
      const char *directory_database);

/* The explore index built in resumable steps.  begin() opens the
 * playlist directory; step() advances the build, consulting @within
 * between work items when non-NULL (a playlist entry, an RDB item, a
 * category sort) - returns 1 when complete, 0 when the budget ran out
 * (call again), -1 on failure; end() returns the finished state and
 * frees the handle; abort() abandons a build at any point.
 * menu_explore_build_list() is begin + one unbudgeted step + end. */
typedef struct explore_build explore_build_t;
explore_build_t *menu_explore_build_begin(const char *directory_playlist,
      const char *directory_database);
/* As above, but the caller keeps both paths alive and unchanged
 * until menu_explore_build_end() or menu_explore_build_abort(). */
explore_build_t *menu_explore_build_begin_borrowed(const char *directory_playlist,
      const char *directory_database);
int menu_explore_build_step(explore_build_t *b,
      bool (*within)(void*), void *ud);
explore_state_t *menu_explore_build_end(explore_build_t *b);
void menu_explore_build_abort(explore_build_t *b);
/* The index's identity for verification: the same collection built in
 * one go and in steps hashes the same (NULL: the installed index); and
 * its size (NULL: the installed index too). */
uint32_t menu_explore_state_hash(const explore_state_t *state);
size_t menu_explore_state_entry_count(const explore_state_t *state);
uintptr_t menu_explore_get_entry_icon(unsigned type);
ssize_t menu_explore_get_entry_playlist_index(unsigned type,
      playlist_t **playlist, const struct playlist_entry **entry,
      menu_rows_t *list, size_t *list_pos, size_t *list_size);
ssize_t menu_explore_set_playlist_thumbnail(unsigned type,
      gfx_thumbnail_path_data_t *thumbnail_path_data); /* returns list index */
void menu_explore_push_thumbnail_match(playlist_t *playlist);
bool menu_explore_is_content_list(void);
void menu_explore_context_init(void);
void menu_explore_context_deinit(void);
void menu_explore_free_state(explore_state_t *state);
void menu_explore_free(void);
void menu_explore_set_state(explore_state_t *state);
#endif

bool menu_driver_has_playlist_actions(void);
bool menu_playlist_direct_launch(const settings_t *settings);
const char *menu_driver_ident(void);

/* Two connected controllers came to show one name, or no longer do. */
void menu_driver_pads_alike_changed(void);

/* A list was made for the screen: tested as one load while every
 * connected controller shows a name of its own */
void menu_driver_pads_list_made(void);

bool menu_driver_ctl(enum rarch_menu_ctl_state state, void *data);

void menu_driver_frame(bool menu_is_alive, video_frame_info_t *video_info);
bool menu_driver_frame_before_texture(bool menu_is_alive, video_frame_info_t *video_info);
void menu_driver_frame_after_texture(video_frame_info_t *video_info);

int menu_driver_deferred_push_content_list(menu_rows_t *list);

bool menu_driver_init(bool video_is_threaded);

/* Rebuilds the menu driver's GPU-side context (textures, fonts) against
 * the running video driver, releasing the old one first. */
void menu_driver_context_rebuild(void);

retro_time_t menu_driver_get_current_time(void);

/* The clock in @style with @separator, rebuilt once a second or when
 * either changes. Returns the string, valid until the next call; its
 * length goes in @len and in @gen a number, never zero, that moves only
 * when the text does, either one when not NULL. Drawing thread only. */
const char *menu_display_timedate(unsigned style, unsigned separator,
      size_t *len, unsigned *gen);

void menu_get_powerstate(gfx_display_ctx_powerstate_t *powerstate);

size_t menu_display_powerstate(gfx_display_ctx_powerstate_t *powerstate, char *s, size_t len);

/* The cap for a menu wallpaper, which is drawn over the whole window:
 * the display's size (gfx_thumbnail_downscale_cap), so a wallpaper
 * larger than the display is decoded straight to it - less memory to
 * decode, a smaller texture, and one good reduction rather than the
 * GPU minifying it every frame.  0 under RGUI, which crops the image
 * as it is. */
unsigned menu_display_wallpaper_cap(void);

/* gfx_surface_submit_file for a wallpaper: decoded at
 * menu_display_wallpaper_cap, straight to that size where the decoder
 * can.  Here rather than in gfx_surface.c, which builds without the
 * scaler.  Main thread. */
/* The struct by its tag: gfx_surface.h is not included here, as Qt's
 * 'slots' keyword would meet its fields in every C++ file that includes
 * this header */
struct gfx_surface;
bool menu_display_submit_wallpaper_file(struct gfx_surface *s,
      const char *path, bool supports_rgba);

void menu_display_handle_wallpaper_upload(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err);

uintptr_t menu_contentless_cores_get_entry_icon(const char *core_id);
void menu_contentless_cores_context_init(void);
void menu_contentless_cores_context_deinit(void);
void menu_contentless_cores_free(void);
void menu_contentless_cores_set_runtime(const char *core_id,
      const contentless_core_runtime_info_t *runtime_info);
void menu_contentless_cores_get_info(const char *core_id,
      const contentless_core_info_entry_t **info);
void menu_contentless_cores_flush_runtime(void);

enum menu_meter_style
{
   MENU_METER_THUMB,
   MENU_METER_LINE,
   MENU_METER_SEGMENTS,
   MENU_METER_PALETTE
};

/* Native menu colours, packed as 0xAARRGGBB. */
typedef struct menu_grid_palette
{
   uint32_t background, text, accent;
   /* GPU menus supply check. Other native controls are MaterialUI only. */
   void *data;
   uintptr_t back, search, check;
   uint32_t hint;
   void (*rounded)(void *, gfx_display_t *, void *, unsigned,
         int, int, unsigned, unsigned, unsigned, float *);
   void (*core_tabs)(void *, void *, unsigned, int, int, int, int, bool);
   unsigned font_stride; /* RGUI bitmap character width, including spacing */
} menu_grid_palette_t;

static INLINE uint32_t menu_grid_rgb(const float *rgb)
{
   return 0xff000000u | ((uint32_t)(rgb[0] * 255 + 0.5f) << 16)
         | ((uint32_t)(rgb[1] * 255 + 0.5f) << 8)
         | (uint32_t)(rgb[2] * 255 + 0.5f);
}

enum menu_grid_style
{
   MENU_GRID_MATERIAL,
   MENU_GRID_OZONE,
   MENU_GRID_XMB,
   MENU_GRID_PIX16,
   MENU_GRID_RGUI
};

typedef void (*menu_grid_rect_t)(void *, unsigned, int, int, unsigned, unsigned, uint32_t);
typedef void (*menu_grid_span_t)(void *, unsigned, int, int, unsigned, uint32_t);
typedef void (*menu_grid_label_t)(void *, unsigned, int, int, int, const char *, uint32_t);
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
bool menu_pad_column(void);
bool menu_pad_visible(void);
bool menu_pad_binding(void);
void menu_pad_prompt(gfx_display_t *disp, void *userdata, unsigned dims,
      font_data_t *font);
void menu_pad_prompt_software(void *ctx, unsigned dims, int stride, int line,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t span);
bool menu_pad_testing(void);
void menu_pad_draw(gfx_display_t *disp, void *userdata, unsigned dims,
      font_data_t *font, int left, int right, int top, int bottom);
void menu_pad_software(void *ctx, unsigned dims, int left, int right,
      int top, int bottom,
      menu_grid_rect_t rect, menu_grid_label_t label);
#else
static INLINE bool menu_pad_column(void) { return false; }
static INLINE bool menu_pad_binding(void) { return false; }
#endif
bool menu_grid_open(unsigned *draft);
unsigned menu_grid_preview(const unsigned *draft);
bool menu_grid_captures_pointer(void);

#define MENU_HOME_SHORTCUTS 11
#define MENU_HOME_DEFAULT_ORDER "0123459K678"
enum menu_home_button_shape
{
   MENU_HOME_CIRCLE, MENU_HOME_ROUNDED, MENU_HOME_SQUARE, MENU_HOME_SHAPES
};

/* Two bits per shortcut identity, independent of dock order. */
static INLINE unsigned menu_home_button_shape(unsigned shapes, unsigned slot)
{
   unsigned shape = (shapes >> (2 * slot)) & 3;
   return shape < MENU_HOME_SHAPES ? shape : MENU_HOME_CIRCLE;
}

/* The preview and the applied dock share the same spacing and wraps. */
static INLINE void menu_home_dock_layout(int w, int height, int start, int footer,
      unsigned count, unsigned *columns, int *step, int *diameter,
      int *left, int *top, int *row_step)
{
   int body = height - start - footer;
   int gap = MAX(4, MIN(w, body) / 42);
   *columns = height > w && count > 4 ? (count + 1) / 2 : count;
   *row_step = MAX(1, body / 5);
   *step = MAX(1, MIN(body / 6, (w - 2 * gap) / (int)*columns));
   *diameter = *step * 7 / 10;
   *left = (w - (int)*columns * *step) / 2;
   *top = start + body * (count > *columns ? 68 : 78) / 100 - *diameter / 2;
}

#define MENU_HOME_SCALE_MIN 60
#define MENU_HOME_SCALE_MAX 120
static INLINE int menu_home_scale(unsigned value)
{
   return value >= MENU_HOME_SCALE_MIN && value <= MENU_HOME_SCALE_MAX
         ? (int)value : 100;
}
static INLINE unsigned menu_home_slot(char key)
{
   return key >= 'a' ? key - 'a' : key >= 'A' ? key - 'A' : key - '0';
}

#if defined(HAVE_OZONE) && defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS) && !defined(HAVE_HOME_PLACEMENT)
#define HAVE_HOME_PLACEMENT 1
#endif
enum menu_grid_screen
{
   MENU_LAYOUT_GAMES, MENU_LAYOUT_LISTS, MENU_LAYOUT_DOWNLOADER, MENU_LAYOUT_LOAD
};

#ifdef HAVE_HOME_PLACEMENT
struct gfx_media_controls;
bool menu_image_placement_active(void);
void menu_image_placement_open(void);
void menu_image_placement_layout(struct gfx_media_controls *controls, int w, int h);
void menu_grid_sidebar_capture(bool enabled);
bool menu_grid_placement_active(void);
bool menu_grid_placement_resize_cursor(void);
bool menu_grid_placement_key(bool down, unsigned code);
void menu_grid_placement_tiles(int left, int top, int pitch, int size,
      unsigned columns, unsigned count, int sidebar);
void menu_grid_placement_open(unsigned screen, unsigned focus);
unsigned menu_grid_slider_layout(int w, int top, int bottom, int pad,
      int *x, int *y, int *length, unsigned *track);
float menu_grid_placement_value(unsigned screen, unsigned field);
typedef struct menu_home_card
{
   enum msg_hash_enums label;
   bool visible;
} menu_home_card_t;

struct home_placement_view
{
   menu_home_card_t cards[MENU_HOME_SHORTCUTS];
   char keys[MENU_HOME_SHORTCUTS];
   unsigned shapes;
   int shape_choice;
   int count, focus, held;
   int x, y, header, footer, scale;
   bool enabled[MENU_HOME_SHORTCUTS];
   bool detailed;
   bool dragging;
};

const struct home_placement_view *menu_home_preview(void);
int menu_home_preview_scale(void);
bool menu_home_preview_detailed(void);
void menu_home_position(const struct home_placement_view *view, int w, int h,
      int index, int *x, int *y, int *diameter);
void menu_home_placement_open(const menu_home_card_t *cards, const char *order,
      int header, int footer);
#endif
bool menu_core_grid_selection_visible(void);
bool menu_settings_take_redraw(void);
void menu_picker_tracks_clear(void);
void menu_picker_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int marker, int thumb);
bool menu_picker_set_channel(unsigned row, unsigned value);
#ifdef HAVE_OVERLAY
bool menu_overlay_canvas_visible(void);
#ifdef HAVE_OZONE
bool menu_overlay_canvas_game_frame(gfx_display_t *disp, void *userdata,
      unsigned dims, font_data_t *font);
#endif
bool menu_overlay_canvas_open(unsigned *selection);
bool menu_overlay_canvas_key(bool down, unsigned code, bool command, bool shift);
#ifdef HAVE_GFX_WIDGETS
bool menu_media_placement_delete(bool down);
bool menu_media_placement_history(bool down, unsigned code, bool command, bool shift);
void menu_media_placement_press(unsigned pos);
#endif
#endif
void menu_grid_draw(void *ctx, unsigned dims, enum menu_grid_style style, menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend, const menu_grid_palette_t *palette);
void menu_grid_gpu(gfx_display_t *disp, void *userdata, unsigned dims, enum menu_grid_style style, font_data_t *font, const menu_grid_palette_t *palette);

/* Opaque ARGB for the selected color or an adjacent palette swatch. */
uint32_t menu_picker_neighbor(int delta);
uint32_t menu_setting_color_preview(const struct menu_row_view *entry);
/* Plain choices have no preview ID but share the same saved marker. */
static INLINE bool menu_entry_is_dropdown(const struct menu_row_view *entry)
{
   return entry->type >= MENU_SETTING_DROPDOWN_ITEM
       && entry->type <= MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL;
}

static INLINE bool menu_picker_channel(const struct menu_row_view *entry)
{
   return entry->enum_idx >= MENU_ENUM_LABEL_VALUE_PICKER_RED
       && entry->enum_idx <= MENU_ENUM_LABEL_VALUE_PICKER_BLUE;
}

/* Vary just this channel while preserving the other two draft bytes. */
static INLINE uint32_t menu_picker_sample(const struct menu_row_view *entry,
      uint32_t rgb, unsigned value)
{
   unsigned shift = 8 * (MENU_ENUM_LABEL_VALUE_PICKER_BLUE - entry->enum_idx);
   return (rgb & ~(255u << shift)) | (value << shift);
}

static INLINE const char *menu_shader_value_format(float v)
{
   /* Keep ordinary hundredths aligned despite float rounding. */
   float cents = v * 100.0f;
   float error;
   if (!(v > -1000000.0f && v < 1000000.0f))
      return "%.7g";
   error = cents - (int)(cents + (cents < 0 ? -0.5f : 0.5f));
   return error > -0.0001f && error < 0.0001f ? "%.2f" : "%.7g";
}

static INLINE bool menu_shader_parameter_type(unsigned type)
{
   return type >= MENU_SETTINGS_SHADER_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PRESET_PARAMETER_LAST;
}

static INLINE bool menu_shader_slider(const struct menu_row_view *entry)
{
   return menu_shader_parameter_type(entry->type) && entry->shader_fraction >= 0.0f;
}

static INLINE bool menu_setting_is_stream_gain(const struct menu_row_view *entry)
{
#ifdef HAVE_AUDIOMIXER
   return entry->type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN
       && entry->type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_END;
#else
   (void)entry;
   return false;
#endif
}

static INLINE bool menu_setting_is_gain(const struct menu_row_view *entry)
{
   return entry->enum_idx == MENU_ENUM_LABEL_AUDIO_VOLUME
       || entry->enum_idx == MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME
       || menu_setting_is_stream_gain(entry);
}

/* Keep the first step on either side of unity visible on coarse meters.
 * Gain scales use a multiple of four segments. */
static INLINE unsigned menu_setting_meter_steps(const struct menu_row_view *entry,
      float fraction, unsigned count)
{
   unsigned steps = (unsigned)(fraction * count + 0.5f);
#ifdef HAVE_OVERLAY
   /* A single millisecond must remain distinguishable from zero. */
   if (entry->enum_idx == MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC
         || entry->enum_idx == MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC)
   {
      if (!steps && fraction > 0.0f)
         return 1;
      if (steps == count && fraction < 1.0f)
         return count - 1;
   }
#endif
   /* Keep the first and last percentage steps distinct from
    * the endpoints on coarse meters. Allow for float step rounding. */
   if (entry->enum_idx == MENU_ENUM_LABEL_MIDI_VOLUME
#ifdef HAVE_OVERLAY
         || entry->enum_idx == MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SPEED
         || entry->enum_idx == MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD
#endif
         || entry->enum_idx == MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY
         || entry->enum_idx == MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA
         || entry->enum_idx == MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW)
   {
      if (!steps && fraction >= 0.01f)
         return 1;
      if (steps == count && fraction <= 0.99f)
         return count - 1;
   }
   if (menu_setting_is_gain(entry) && steps == count * 3 / 4)
   {
      if (fraction < 0.75f)
         return steps - 1;
      if (fraction > 0.75f)
         return steps + 1;
   }
   return steps;
}

/* Each port setting has a MAX_USERS range and an end marker. Reuse
 * the shared setting's presentation while keeping its own identity. */
static INLINE bool menu_setting_is_player_analog(enum msg_hash_enums id)
{
   return id >= MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD
       && id < MENU_ENUM_LABEL_INPUT_PLAYER_TRIGGER_FULL_RANGE_LAST;
}

static INLINE unsigned menu_analog_port(enum msg_hash_enums id)
{
   return menu_setting_is_player_analog(id)
         ? (unsigned)(id - MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD) % (MAX_USERS + 1) : 0;
}

static INLINE enum msg_hash_enums menu_analog_label(enum msg_hash_enums id)
{
   static const enum msg_hash_enums labels[] = {
      MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD,
      MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE,
      MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY,
      MENU_ENUM_LABEL_INPUT_TRIGGER_FULL_RANGE
   };
   return menu_setting_is_player_analog(id)
         ? labels[(id - MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD) / (MAX_USERS + 1)] : id;
}

static INLINE bool menu_setting_is_socd(enum msg_hash_enums id)
{
   return id == MENU_ENUM_LABEL_INPUT_SOCD_HORIZONTAL
       || id == MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL;
}

static INLINE bool menu_setting_has_input_preview(enum msg_hash_enums id)
{
   if (menu_setting_is_socd(id))
      return true;
   if (!menu_setting_is_player_analog(id))
      return false;
   switch (menu_analog_label(id))
   {
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY:
         return menu_analog_port(id) < MAX_USERS;
      default:
         return false;
   }
}

void menu_stick_preview_draw(gfx_display_t *disp, void *ctx, unsigned dims,
      int right, int top, int bottom, int selected_y, int gutter,
      menu_grid_rect_t rect);

static INLINE bool menu_setting_is_response(const struct menu_row_view *entry)
{
   return entry->setting_type == ST_FLOAT
         && (menu_analog_label(entry->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE
          || menu_analog_label(entry->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE);
}

const char *menu_setting_meter_sample(enum msg_hash_enums id);

/* Reserve room for signed gain, 32768 frames or a rate up to 50.0x. */
static INLINE bool menu_setting_needs_five_chars(enum msg_hash_enums id)
{
   if (id == MENU_ENUM_LABEL_AUDIO_VOLUME
         || id == MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME
         || id == MENU_ENUM_LABEL_FASTFORWARD_RATIO
         || id == MENU_ENUM_LABEL_SLOWMOTION_RATIO
         || id == MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY
         || id == MENU_ENUM_LABEL_INPUT_HOTKEY_TAP_DELAY)
      return true;
#ifdef HAVE_OVERLAY
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE)
      return true;
#endif
#ifdef HAVE_REWIND
   return id == MENU_ENUM_LABEL_REWIND_GRANULARITY;
#else
   (void)id;
   return false;
#endif
}

static INLINE bool menu_setting_is_runahead_count(enum msg_hash_enums id)
{
#ifdef HAVE_RUNAHEAD
   return id == MENU_ENUM_LABEL_RUN_AHEAD_FRAMES
       || id == MENU_ENUM_LABEL_PREEMPT_FRAMES;
#else
   (void)id;
   return false;
#endif
}

static INLINE bool menu_setting_is_overlay_separation(enum msg_hash_enums id)
{
#ifdef HAVE_OVERLAY
   return id == MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_LANDSCAPE
       || id == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE
       || id == MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_PORTRAIT
       || id == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT;
#else
   (void)id;
   return false;
#endif
}

static INLINE bool menu_setting_is_overlay_position(enum msg_hash_enums id)
{
#ifdef HAVE_OVERLAY
   return id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE
       || id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT
       || menu_setting_is_overlay_separation(id)
       || id == MENU_ENUM_LABEL_OVERLAY_X_OFFSET_LANDSCAPE
       || id == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE
       || id == MENU_ENUM_LABEL_OVERLAY_X_OFFSET_PORTRAIT
       || id == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT;
#else
   (void)id;
   return false;
#endif
}

static INLINE bool menu_setting_is_interval(enum msg_hash_enums id)
{
   return id == MENU_ENUM_LABEL_FPS_UPDATE_INTERVAL
       || id == MENU_ENUM_LABEL_MEMORY_UPDATE_INTERVAL
       || id == MENU_ENUM_LABEL_AUTOSAVE_INTERVAL
       || id == MENU_ENUM_LABEL_SAVESTATE_AUTOMATIC_INTERVAL
       || id == MENU_ENUM_LABEL_REPLAY_CHECKPOINT_INTERVAL;
}

static INLINE bool menu_setting_has_fixed_diagram_for(enum msg_hash_enums id, unsigned type)
{
   if (type == ST_BOOL)
      return id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO
          || id == MENU_ENUM_LABEL_VIDEO_HARD_SYNC
          || id == MENU_ENUM_LABEL_VIDEO_ALLOW_ROTATE
          || id == MENU_ENUM_LABEL_VIDEO_WAITABLE_SWAPCHAINS
#ifdef HAVE_REWIND
          || id == MENU_ENUM_LABEL_REWIND_ENABLE
#endif
          || id == MENU_ENUM_LABEL_FASTFORWARD_FRAMESKIP
          || id == MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES
          || id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER
          || id == MENU_ENUM_LABEL_VIDEO_SMOOTH
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_SHOW_DECORATIONS
          || id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN
          || id == MENU_ENUM_LABEL_VIDEO_WINDOWED_FULLSCREEN
          || id == MENU_ENUM_LABEL_VIDEO_CROP_OVERSCAN
          || id == MENU_ENUM_LABEL_VIDEO_GPU_SCREENSHOT
#ifdef GEKKO
          || id == MENU_ENUM_LABEL_VIDEO_VFILTER
#endif
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY;
   if (type == ST_STRING_OPTIONS)
      return id == MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER
#ifdef HAVE_MICROPHONE
          || id == MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_DRIVER
#endif
          ;
   if (type == ST_INT)
      return id == MENU_ENUM_LABEL_INPUT_TURBO_BIND
          || id == MENU_ENUM_LABEL_VIDEO_MAX_FRAME_LATENCY
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X
#ifdef HAVE_OVERLAY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_PORT
#endif
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y;
   if (type == ST_FLOAT)
      return id == MENU_ENUM_LABEL_VIDEO_FONT_SIZE
#ifdef HAVE_GFX_WIDGETS
          || id == MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR
#if !defined(RARCH_CONSOLE) && !defined(RARCH_MOBILE)
          || id == MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR_WINDOWED
#endif
#endif
          || id == MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY
          || id == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_X
          || id == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y
          || id == MENU_ENUM_LABEL_FASTFORWARD_RATIO
          || id == MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA
          || id == MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW
          || id == MENU_ENUM_LABEL_SLOWMOTION_RATIO
#ifdef HAVE_OVERLAY
          || id == MENU_ENUM_LABEL_OVERLAY_SCALE_LANDSCAPE
          || id == MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT
          || menu_setting_is_overlay_position(id)
#endif
          || id == MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_X
#ifdef RARCH_MOBILE
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_X
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_Y
#endif
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_Y;
   return type == ST_UINT
         && (id == MENU_ENUM_LABEL_AUDIO_OUTPUT_LAYOUT
          || id == MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION
          || id == MENU_ENUM_LABEL_AUDIO_LATENCY
          || menu_setting_is_interval(id)
#if defined(HAVE_SCREENSHOTS) && defined(HAVE_GFX_WIDGETS)
          || id == MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_DURATION
          || id == MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_FLASH
#endif
          || id == MENU_ENUM_LABEL_MIDI_VOLUME
          || id == MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE
          || id == MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR
#ifdef HAVE_MICROPHONE
          || id == MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE
          || id == MENU_ENUM_LABEL_MICROPHONE_LATENCY
#endif
          || id == MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY
#ifdef HAVE_MICROPHONE
          || id == MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_QUALITY
#endif
          || id == MENU_ENUM_LABEL_SAVESTATE_SLOT_SIZE
          || id == MENU_ENUM_LABEL_SAVESTATE_MAX_KEEP
          || id == MENU_ENUM_LABEL_REPLAY_MAX_KEEP
          || id == MENU_ENUM_LABEL_MENU_FRAME_RATE
          || id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY
#ifdef HAVE_OVERLAY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS_PORT
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_DELAY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TWO_TOUCH_INPUT
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_THREE_TOUCH_INPUT
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_FOUR_TOUCH_INPUT
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_METHOD
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE
#endif
#ifdef HAVE_REWIND
          || id == MENU_ENUM_LABEL_REWIND_GRANULARITY
#endif
#ifdef HAVE_RUNAHEAD
          || menu_setting_is_runahead_count(id)
#endif
#ifdef HAVE_VIDEO_FILTER
          || id == MENU_ENUM_LABEL_VIDEO_FILTER_THREADS
#endif
          || id == MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES
          || id == MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL
          || id == MENU_ENUM_LABEL_VIDEO_MAX_SWAPCHAIN_IMAGES
          || id == MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES
          || id == MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION
          || id == MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES
          || id == MENU_ENUM_LABEL_VIDEO_SCALE
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN
#ifdef GEKKO
          || id == MENU_ENUM_LABEL_VIDEO_VI_WIDTH
          || id == MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_TOP
          || id == MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_BOTTOM
#endif
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH
          || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX
          || id == MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX
          || id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X
          || id == MENU_ENUM_LABEL_VIDEO_MONITOR_INDEX
          || id == MENU_ENUM_LABEL_VIDEO_FSE_NEGOTIATION
          || id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y
          || id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_AXIS
          || id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_SCALING
          || id == MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX
          || id == MENU_ENUM_LABEL_VIDEO_ROTATION
          || id == MENU_ENUM_LABEL_SCREEN_ORIENTATION
          || id == MENU_ENUM_LABEL_INPUT_ROTATION
          || id == MENU_ENUM_LABEL_INPUT_SOCD_HORIZONTAL
          || id == MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL
#ifdef HAVE_OZONE
          || id == MENU_ENUM_LABEL_OZONE_FONT_SCALE
          || id == MENU_ENUM_LABEL_OZONE_HEADER_SEPARATOR
#endif
          || id == MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT
          || id == MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION
#ifdef HAVE_MATERIALUI
          || id == MENU_ENUM_LABEL_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION
          || id == MENU_ENUM_LABEL_MATERIALUI_MENU_TRANSITION_ANIMATION
          || id == MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT
          || id == MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_LANDSCAPE
#endif
#ifdef HAVE_XMB
          || id == MENU_ENUM_LABEL_XMB_CONTROLS
          || id == MENU_ENUM_LABEL_XMB_LAYOUT
          || id == MENU_ENUM_LABEL_XMB_CURRENT_MENU_ICON
          || id == MENU_ENUM_LABEL_XMB_RIBBON_ENABLE
          || id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_HORIZONTAL_HIGHLIGHT
          || id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_OPENING_MAIN_MENU
          || id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_MOVE_UP_DOWN
#endif
          || id == MENU_ENUM_LABEL_THUMBNAILS
          || id == MENU_ENUM_LABEL_LEFT_THUMBNAILS
          || id == MENU_ENUM_LABEL_ICON_THUMBNAILS
          || id == MENU_ENUM_LABEL_MENU_TICKER_TYPE
          || id == MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_THREADS
          || id == MENU_ENUM_LABEL_MENU_SCROLL_DELAY
          || id == MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY
          || id == MENU_ENUM_LABEL_INPUT_HOTKEY_TAP_DELAY
          || id == MENU_ENUM_LABEL_INPUT_POLL_TYPE_BEHAVIOR
          || id == MENU_ENUM_LABEL_INPUT_TOUCH_SCALE
          || id == MENU_ENUM_LABEL_INPUT_BIND_HOLD
          || id == MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT
          || id == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN
          || id == MENU_ENUM_LABEL_INPUT_TURBO_BUTTON
          || id == MENU_ENUM_LABEL_INPUT_TURBO_MODE
          || id == MENU_ENUM_LABEL_INPUT_TURBO_PERIOD
          || id == MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE);
}

static INLINE bool menu_setting_has_fixed_diagram(const struct menu_row_view *entry)
{
   return menu_setting_has_fixed_diagram_for(entry->enum_idx, entry->setting_type);
}

static INLINE bool menu_setting_is_player_threshold(enum msg_hash_enums id)
{
   return (unsigned)(id - MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD) < MAX_USERS;
}

static INLINE bool menu_setting_is_deadzone(enum msg_hash_enums id)
{
   id = menu_analog_label(id);
   return id == MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE
         || id == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE
         || id == MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE;
}

/* Pass an empty slot during layout; lend it to the same row's draw only. */
bool menu_setting_has_diagram_row(const struct menu_row_view *entry, rarch_setting_t **row);
bool menu_setting_has_diagram(const struct menu_row_view *entry);

static INLINE unsigned menu_slider_thumb_width(unsigned width)
{
   return 2 * MAX(1u, width / 30);
}

#ifdef HAVE_MATERIALUI
int menu_materialui_slider_index(enum msg_hash_enums id);
#endif

bool menu_slider_pointer_active(void);
bool menu_setting_slider_id(enum msg_hash_enums id);
static INLINE bool menu_hdr_luminance(enum msg_hash_enums id)
{
   return id == MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS ||
          id == MENU_ENUM_LABEL_VIDEO_HDR_MAX_NITS;
}

void menu_hdr_ramp(gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, int width, int height, float alpha);
/* Return the registered handle offset, or -1 for a preview-only meter. */
int menu_slider_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, float fraction);
void menu_dropdown_draw(const struct menu_row_view *entry, void *ctx, unsigned dims,
      int x, int y, unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect);
void menu_dropdown_draw_row(const struct menu_row_view *entry, void *ctx, unsigned dims,
      int x, int y, unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect,
      rarch_setting_t **row);
void menu_dropdown_swatches(gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned alpha, uint32_t bg, uint32_t panel,
      uint32_t accent, uint32_t text);
void menu_dropdown_gpu(gfx_display_t *disp, void *userdata, unsigned dims,
      const struct menu_row_view *entry, int x, int y, unsigned width, uint32_t color);
void menu_dropdown_gpu_row(gfx_display_t *disp, void *userdata, unsigned dims,
      const struct menu_row_view *entry, int x, int y, unsigned width, uint32_t color,
      rarch_setting_t **row);
void menu_fixed_diagram_draw(const struct menu_row_view *entry, void *ctx, unsigned dims, int x, int y,
      int view_x, int view_y,
      unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect);

#define MENU_RESPONSE_SAMPLES 10
/* Keep adjacent steps touching on steep curves. The first step
 * starts at zero to show the jump caused by anti-deadzone. */
static INLINE unsigned menu_response_stroke(unsigned level, unsigned previous,
      unsigned thickness)
{
   return MAX(level - previous, thickness);
}
int menu_response_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int thumb);
const float *menu_setting_response_samples(enum msg_hash_enums id);
bool menu_setting_has_scale(const struct menu_row_view *entry);

static INLINE bool menu_setting_has_zero_center(enum msg_hash_enums id)
{
   return menu_analog_label(id) == MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY
       || id == MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN
       || id == MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET;
}

bool menu_settings_groups_at_root(const menu_rows_t *stack, size_t root);
bool menu_has_settings_groups(const menu_rows_t *stack, unsigned root_type);
unsigned menu_settings_group(const menu_rows_t *list, size_t i);

/* Zero-initialize for a new viewport. Advance to end for the next group,
 * or start at the focused row to visit only its contiguous neighbours. */
typedef struct menu_settings_span
{
   size_t first, end;
   unsigned next_group;
   bool above, below;
} menu_settings_span_t;

void menu_settings_group_span(const menu_rows_t *list, size_t begin,
      size_t limit, size_t row, menu_settings_span_t *span);

bool menu_entry_is_settings_link(const struct menu_row_view *entry);
static INLINE bool menu_setting_is_choice_for(enum msg_hash_enums id, unsigned type)
{
   return type == ST_STRING_OPTIONS
      || (type == ST_UINT
         && (id == MENU_ENUM_LABEL_VIDEO_DRIVER_PACING
          || id == MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DOWNSCALER
#ifdef HAVE_OVERLAY
          || id == MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_ALT_TWO_TOUCH_INPUT
#endif
#if defined(HAVE_COMPRESSION) && defined(HAVE_RZSTD)
          || id == MENU_ENUM_LABEL_SAVE_COMPRESSION_CODEC
#endif
         ));
}

static INLINE bool menu_setting_is_choice(const struct menu_row_view *entry)
{
   return menu_setting_is_choice_for(entry->enum_idx, entry->setting_type);
}

unsigned menu_setting_choice_count(const struct menu_row_view *entry, unsigned *index);

/* Ten choices need three pixels each. Keep drag tracks at full size. */
static INLINE unsigned menu_setting_meter_min_width(const struct menu_row_view *entry)
{
   return menu_setting_is_choice(entry) || menu_setting_has_fixed_diagram(entry)
         ? 32 : 40;
}
typedef struct menu_input_travel
{
   unsigned start, end, marker;
} menu_input_travel_t;

/* Mark the fixed end of the active range with a short tick.
 * A collapsed range has only the movable handle. */
static INLINE void menu_deadzone_tick(enum msg_hash_enums id,
      const menu_input_travel_t *travel, void *ctx, unsigned dims,
      int left, int y, int unit, uint32_t color, menu_grid_rect_t rect)
{
   unsigned pos, stroke;
   if (travel->end <= travel->start)
      return;
   stroke = MIN(travel->end - travel->start, (unsigned)unit);
   pos = menu_analog_label(id) == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE
         ? travel->start : travel->end - stroke;
   rect(ctx, dims, left + (int)pos, y - 2 * unit, stroke, 5 * unit, color);
}

void menu_sensitivity_draw(const menu_input_travel_t *travel, void *ctx,
      unsigned dims, int x, int y, unsigned width, unsigned thumb, int unit,
      uint32_t color, menu_grid_rect_t rect);
void menu_axis_threshold_draw(void *ctx, unsigned dims, int x, int y,
      unsigned width, unsigned marker, unsigned thumb, int unit,
      uint32_t color, menu_grid_rect_t rect);
void menu_input_meter_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int marker, int thumb);
bool menu_setting_input_travel(const struct menu_row_view *entry, unsigned width,
      unsigned marker_width, menu_input_travel_t *travel);
float menu_setting_meter_fraction(const struct menu_row_view *entry);
float menu_setting_meter_preview(const struct menu_row_view *entry, uint32_t *preview);
void menu_setting_meter_draw(gfx_display_t *disp, void *userdata,
      unsigned dims, const struct menu_row_view *entry, int x, int y,
      unsigned width, uint32_t color, enum menu_meter_style style);
void menu_setting_meter_draw_row(gfx_display_t *disp, void *userdata,
      unsigned dims, const struct menu_row_view *entry, int x, int y,
      unsigned width, uint32_t color, enum menu_meter_style style,
      rarch_setting_t *row);

bool menu_settings_search_enabled(const char *label);
bool menu_settings_search_active(void);
unsigned menu_settings_search_build(menu_rows_t *out, settings_t *settings,
      const menu_search_terms_t *terms);
/* Returns true if search filter is enabled for the specified menu list. */
bool menu_driver_search_filter_enabled(const char *label, unsigned type);

/* Returns true if the menu may change the selected disc.
 * With 'Auto Insert Selected Disc' disabled, the tray must
 * be open first; a refusal is shown as a notification. */
bool menu_driver_disk_index_selectable(void);

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
void menu_driver_set_last_shader_preset_path(const char *path);
void menu_driver_set_last_shader_pass_path(const char *path);
enum rarch_shader_type menu_driver_get_last_shader_preset_type(void);
void menu_driver_get_last_shader_preset_path(
      const char **directory, const char **file_name);
void menu_driver_get_last_shader_pass_path(
      const char **directory, const char **file_name);
#endif

void menu_driver_set_pending_selection(const char *pending_selection);

void menu_driver_request_entries_refresh(void);
struct menu_state *menu_state_get_ptr(void);

/* The file list is first so its normal ownership/free API also owns
 * the event. Coordinates travel with the paths across the video thread. */
struct menu_drop_row
{
   int x, y;
   size_t index;
   void *node;
};

struct menu_file_drop
{
   char *data; /* First path, text, or encoded image bytes. */
   int transfer_id; /* Core registration at the start of this drop. */
   size_t count;
   int x, y;
   bool text;
   bool url;
   size_t image_size;
   size_t paths_size;
#ifdef HAVE_RQR
   bool qr;
#ifdef ANDROID
   /* A deferred content URI is opened only after acquiring the QR loan. */
   void (*consume_qr)(const struct menu_file_drop *drop);
#endif
   /* A producer lending a whole drop reclaims it on every exit path. */
   void (*release)(struct menu_file_drop *drop);
#endif
};

bool menu_drop_hits_thumbnail(const struct menu_file_drop *drop,
      gfx_thumbnail_t *thumb, float x, float y, unsigned box,
      enum gfx_thumbnail_alignment alignment);
bool menu_home_cover_replace(const struct menu_file_drop *drop, const char *dst);
bool menu_thumbnail_replace(const struct menu_file_drop *drop, const char *shown,
      const gfx_thumbnail_path_data_t *entry);
struct menu_file_drop *menu_driver_drop_files_new(int x, int y);
bool menu_driver_drop_add_path(struct menu_file_drop *drop, const char *path);
void menu_driver_drop_discard(struct menu_file_drop *drop);
/* Transfers ownership, including when the menu rejects the drop. */
bool menu_driver_drop_files(struct menu_file_drop *drop);
bool menu_driver_accepts_drop_text(void);
bool menu_picker_parse_hex(const char *text, size_t len, void *userdata);
void menu_picker_stage_rgb(unsigned rgb);
void menu_picker_drop_begin(void);
/* Read a single text path into a PATH_MAX_LENGTH buffer. */
bool menu_driver_read_clipboard_path(char *path);
bool menu_picker_active(void);
bool menu_grid_supported(void);
#ifdef HAVE_OZONE
void menu_core_sidebar_begin(void);
void menu_core_sidebar_add(const char *name, const char *label, bool system, size_t index);
#endif
bool menu_volume_preview(video_frame_info_t *frame);
#ifdef HAVE_OVERLAY
bool menu_widget_placement_preview(video_frame_info_t *frame);
bool menu_media_placement_active(void);
int menu_media_placement_start(bool playback);
int menu_media_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_tracker_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_unlock_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_shot_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_load_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_notification_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_playback_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_status_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_stats_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_core_message_placement_open(const char *, const char *, unsigned, size_t, size_t);
int menu_widget_placement_open(const char *, const char *, unsigned, size_t, size_t);
#endif
bool menu_picker_clipboard_shortcut(bool paste);
bool menu_directory_settings_active(void);
bool menu_path_clipboard_shortcut(bool paste);
bool menu_path_setting_supported(const rarch_setting_t *setting);
int menu_path_setting_apply(rarch_setting_t *setting);
bool menu_path_setting_store(rarch_setting_t *setting, const char *path);
#ifdef HAVE_AUDIOMIXER
bool menu_mixer_load_slot(unsigned slot, const char *source);
#endif
bool menu_webm_uri(const char *text);
bool menu_driver_paste_load_content(void);
unsigned menu_content_drives_append(menu_rows_t *list, bool manage);
unsigned menu_content_bookmarks_append(menu_rows_t *list);
struct retro_transfer_callback;
bool menu_core_transfer_register(const struct retro_transfer_callback *cb);
bool menu_core_transfer_shortcut(bool paste);
void menu_core_transfer_poll(void);
struct retro_transfer;
bool menu_core_drag_set(const struct retro_transfer *source);
bool menu_core_transfer_mime(const char *mime);
unsigned menu_http_directory_rows(menu_rows_t *list);
bool menu_driver_copy_viewer_image(void);
void menu_driver_release_viewer_image(void);
/* Allocate a writable image payload. Free it on failure or pass it
 * to menu_driver_drop_files() to transfer ownership. */
struct menu_file_drop *menu_driver_drop_image_new(size_t size, int x, int y,
      char **bytes);
bool menu_driver_drop_image(const void *data, size_t size, int x, int y);
#if defined(HAVE_X11) || defined(HAVE_WAYLAND)
/* Consumes the native buffer on every path. Text has a trailing NUL
 * outside size. The release function may run on the menu thread. */
bool menu_driver_drop_take(char *data, size_t size, bool text, int x, int y,
      void (*release)(void *));
#endif
bool menu_driver_drop_text(const char *text, size_t len, int x, int y);

/* As menu_driver_drop_files(), for the file:// entries of a text/uri-list.
 * Decodes @list in place. */
bool menu_driver_drop_uri_list(char *list, int x, int y);

/* Whether a picture, a movie or artwork fills the screen. */
bool menu_driver_fullscreen_viewer(void);

/* The menu toggle's answer to a fullscreen viewer: its shader options
 * and back from its pages, or back to the list it was opened from
 * where it has none. */
bool menu_driver_dismiss_fullscreen(void);
void menu_driver_open_from_game(void);
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
bool menu_remote_pad_prompt(const char *initial);
#ifdef HAVE_RQR
bool menu_remote_pad_qr(const char *target);
#endif
#endif

int menu_playlist_entry_action(void *userdata, size_t i, bool run);
int generic_menu_entry_action(void *userdata, struct menu_row_view *entry, size_t i, enum menu_action action);

void menu_entries_build_scroll_indices(
      struct menu_state *menu_st,
      menu_rows_t *list);

/* Teardown function for the menu driver. */
void menu_driver_destroy(
      struct menu_state *menu_st);

const menu_ctx_driver_t *menu_driver_find_driver(
      settings_t *settings,
      const char *prefix,
      bool verbosity_enabled);

/*
 * This function gets called in order to process all input events
 * for the current frame.
 *
 * Sends input code to menu for one frame.
 *
 * It uses as input the local variables 'input' and 'trigger_input'.
 *
 * Mouse and touch input events get processed inside this function.
 *
 * NOTE: 'input' and 'trigger_input' is sourced from the keyboard and/or
 * the gamepad. It does not contain input state derived from the mouse
 * and/or touch - this gets dealt with separately within this function.
 *
 * TODO/FIXME - maybe needs to be overhauled so we can send multiple
 * events per frame if we want to, and we shouldn't send the
 * entire button state either but do a separate event per button
 * state.
 */
unsigned menu_event(
      settings_t *settings,
      input_bits_t *p_input,
      input_bits_t *p_trigger_input,
      bool display_kb);

/* Gets called when we want to toggle the menu.
 * If the menu is already running, it will be turned off.
 * If the menu is off, then the menu will be started.
 */
void menu_driver_toggle(
      void *curr_video_data,
      void *video_driver_data,
      menu_handle_t *menu,
      menu_input_t *menu_input,
      settings_t *settings,
      bool menu_driver_alive,
      bool overlay_alive,
      retro_keyboard_event_t *key_event,
      retro_keyboard_event_t *frontend_key_event,
      bool on);

/* Queue a fullscreen file-browser launch; NULL cancels it. */
bool menu_driver_media_open(const char *path);
bool menu_driver_open_external_image(const char *path);
/* Whether menu_driver_media_open() would take path; queues nothing. */
bool menu_driver_media_can_open(const char *path);
#ifdef HAVE_NETWORKING
struct gfx_anim_preview;
struct gfx_anim_preview *menu_driver_take_http_preview(const char *url);
bool menu_driver_http_movie_row(const char *url);
bool menu_driver_http_movie_selected(const gfx_thumbnail_t *thumbnail);
#else
#define menu_driver_http_movie_row(url) false
#define menu_driver_http_movie_selected(t) false
#endif
/* Queue content no single core claims: the menu opens on it in the file
 * browser and offers the cores that support it. */
bool menu_driver_detect_core_open(const char *path);
/* Startup presentation is released only by the activated fullscreen view. */
int menu_driver_media_startup_token(void);
void menu_driver_media_startup_ready(int token);

/* Iterate the menu driver for one frame. */
bool menu_driver_iterate(
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      settings_t *settings,
      enum menu_action action,
      retro_time_t current_time);

void menu_display_common_image_upload(void *data,
      void *user_data, unsigned type);

/* Row @i's label in the current list, borrowed: valid until the list
 * changes. NULL past the list's end. */
const char *menu_entries_selection_label(size_t i);

/* No save state slot belongs to the row */
#define MENU_SAVESTATE_ROW_NONE (-2)

/* The save state slot whose thumbnail row @i of the current list
 * shows: @current_slot for the State Slot, Save State and Load State
 * rows, the row's own slot in a slot dropdown (@slot_dropdown set),
 * MENU_SAVESTATE_ROW_NONE for any other row. */
int menu_savestate_row_slot(size_t i, int current_slot,
      bool *slot_dropdown);

/* Share the state name hash across all visible slots in one update. */
uint64_t menu_savestate_thumbnail_key(uint32_t name_hash, int state_slot);

/* Builds the thumbnail path of @state_slot of the running content's
 * states into @s - the path a driver keeps - only when the slot or the
 * content's state name differs from what *@key says @s holds, or
 * @force is set; true when it did. Moving between rows of the same
 * slot then builds and copies nothing. A driver that empties @s sets
 * *@key to 0. */
bool menu_savestate_thumbnail_path_update(char *s, size_t len,
      uint64_t *key, int state_slot, bool force);

/* The path keyed by @key is known to name no file: the state folder's
 * last walk, still current, saw no thumbnail for its slot. A driver
 * treats it as a missing file without asking the disk. */
bool menu_savestate_thumbnail_known_missing(uint64_t key);
void menu_quick_preview_reset(void);

size_t menu_update_fullscreen_thumbnail_label(
      char *s, size_t len,
      bool is_quick_menu, const char *title);

bool menu_is_running_quick_menu(void);

/* "Find a Button by Pressing It": waits for a button of @port's
 * controller and puts the selection on its entry. */
void menu_input_remap_find_begin(unsigned port);
/* A combination's buttons set by holding them, on a screen of its own
 * that takes the menu's input meanwhile. False if there is no such
 * combination. */
bool menu_input_entry_capture_begin(unsigned number);

/* Settings > Input > Controllers row @row (a slot, or from
 * MAX_INPUT_DEVICES the entry of a controller that is gone) set to
 * player @player, 0 for Auto; the controllers are placed again. */
void menu_input_plays_as_change(unsigned row, unsigned player);

bool menu_input_key_bind_set_mode(
      enum menu_input_binds_ctl_state state, void *data);

#ifdef HAVE_RUNAHEAD
void menu_update_runahead_mode(void);
#endif

/* playlist_write_file(), for a change made in the menu: false when it
 * could not be saved, which is said on the screen. */
bool menu_playlist_write(playlist_t *playlist);

size_t menu_playlist_random_selection(
      size_t selection, bool is_explore_list);

/* The Playlists tab's Scan: a random playlist row other than
 * @selection. Not menu_playlist_random_selection, which picks an item
 * inside an open playlist or Explore list. */
size_t menu_playlists_tab_random_selection(size_t selection);

const char *menu_dialog_firmware_path_line(const struct menu_state *menu_st,
      const char *line, unsigned *state);
/* One quad, gathered with the caller's: it opens no blend group */
void menu_dialog_draw_path_underline(const struct menu_state *menu_st,
      unsigned *state, const char *line, font_data_t *font,
      gfx_display_t *p_disp, void *userdata, unsigned video_dims,
      float x, float baseline, uint32_t color);
/* The line, counted from 1, the heading of a box whose dialog has one
 * (menu_dialog_t.heading) ends on once text is wrapped; 0 for a first
 * line that is not a heading. Line ends in wrapped may be '\0'. */
unsigned menu_dialog_rule_line(const char *text, const char *wrapped,
      size_t wrapped_len, unsigned line_count);

void menu_dialog_confirm_set(struct menu_state *menu_st,
      unsigned msg, unsigned cmd);
void menu_dialog_confirm_clear(struct menu_state *menu_st);

/* Pointer type persists between taps. A keyboard or pad event clears
 * legend_pointer even when the last pointer was a touchscreen. */
static INLINE bool menu_button_touch_only(const struct menu_state *menu)
{
   return menu->legend_pointer
         && menu->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && (menu->legend_pad >= MAX_USERS || !menu->legend_profile);
}

static INLINE bool menu_button_uses_keyboard(const struct menu_state *menu)
{
   return menu->legend_keyboard || menu->legend_pad >= MAX_USERS
         || !menu->legend_profile;
}

/* Software menus retain only the source of the rendered legends.
 * Profile strings are borrowed during drawing and can go away later. */
typedef struct menu_button_state
{
   unsigned edits;
   uint8_t port;
   uint8_t pad;
   uint8_t family;
   bool keys;
   bool unified;
   bool swap;
} menu_button_state_t;

bool menu_button_state_update(menu_button_state_t *state,
      const struct menu_state *menu, const settings_t *settings);

/* Labels are borrowed until the next input configuration change. */
const char *menu_button_label(enum menu_action action);
/* When a standard family icon matches the label, also return its
 * RetroPad position. Otherwise leave the caller a text-only hint. */
const char *menu_button_style_label(enum menu_action action,
      unsigned style, unsigned *icon);
/* Positional artwork in RETRO_DEVICE_ID_JOYPAD order, followed by
 * the driver's no-icon value. Only texture indices are shared. */
#define MENU_BUTTON_TEXTURES(prefix, none) { \
   prefix##BTN_D, prefix##BTN_L, prefix##SELECT, prefix##START, \
   prefix##DPAD_U, prefix##DPAD_D, prefix##DPAD_L, prefix##DPAD_R, \
   prefix##BTN_R, prefix##BTN_U, prefix##LB, prefix##RB, \
   prefix##LT, prefix##RT, prefix##STCK_P, prefix##STCK_P, none }
enum menu_button_symbol
{
   MENU_SYMBOL_NONE = 0,
   MENU_SYMBOL_CIRCLE,
   MENU_SYMBOL_CROSS,
   MENU_SYMBOL_SQUARE,
   MENU_SYMBOL_TRIANGLE,
   MENU_SYMBOL_A,
   MENU_SYMBOL_B,
   MENU_SYMBOL_X,
   MENU_SYMBOL_Y,
   MENU_SYMBOL_KEY_SLASH,
   MENU_SYMBOL_KEY_ENTER,
   MENU_SYMBOL_KEY_BACKSPACE,
   MENU_SYMBOL_KEY_LEFT,
   MENU_SYMBOL_KEY_RIGHT,
   MENU_SYMBOL_KEY_UP,
   MENU_SYMBOL_KEY_DOWN,
   MENU_SYMBOL_KEY_SPACE,
   MENU_SYMBOL_KEY_DELETE,
   MENU_SYMBOL_KEY_PGUP,
   MENU_SYMBOL_KEY_PGDN,
   MENU_SYMBOL_KEY_RSHIFT,
   MENU_SYMBOL_KEY_A,
   MENU_SYMBOL_KEY_Z = MENU_SYMBOL_KEY_A + 25,
   MENU_SYMBOL_KEY_0,
   MENU_SYMBOL_KEY_9 = MENU_SYMBOL_KEY_0 + 9,
   MENU_SYMBOL_KEY_PLUS,
   MENU_SYMBOL_KEY_MINUS,
   MENU_SYMBOL_KEY_ASTERISK,
   MENU_SYMBOL_KEY_DIVIDE,
   MENU_SYMBOL_KEY_EQUALS,
   MENU_SYMBOL_KEY_PERIOD,
   MENU_SYMBOL_KEY_COMMA,
   MENU_SYMBOL_KEY_BACKQUOTE,
   MENU_SYMBOL_KEY_BACKSLASH,
   MENU_SYMBOL_KEY_SEMICOLON,
   MENU_SYMBOL_KEY_COLON,
   MENU_SYMBOL_KEY_QUOTE,
   MENU_SYMBOL_KEY_QUOTEDBL,
   MENU_SYMBOL_KEY_LEFTBRACKET,
   MENU_SYMBOL_KEY_RIGHTBRACKET,
   MENU_SYMBOL_KEY_LEFTPAREN,
   MENU_SYMBOL_KEY_RIGHTPAREN,
   MENU_SYMBOL_KEY_CARET,
   MENU_SYMBOL_KEY_UNDERSCORE,
   MENU_SYMBOL_KEY_EXCLAIM,
   MENU_SYMBOL_KEY_HASH,
   MENU_SYMBOL_KEY_DOLLAR,
   MENU_SYMBOL_KEY_AMPERSAND,
   MENU_SYMBOL_KEY_LESS,
   MENU_SYMBOL_KEY_GREATER,
   MENU_SYMBOL_KEY_QUESTION,
   MENU_SYMBOL_KEY_AT,
   MENU_SYMBOL_KEY_EURO,
   MENU_SYMBOL_KEY_SHIFT_ARROW,
   MENU_SYMBOL_KEY_ESC,
   MENU_SYMBOL_KEY_TAB,
   MENU_SYMBOL_KEY_F1,
   MENU_SYMBOL_KEY_F15 = MENU_SYMBOL_KEY_F1 + 14,
   MENU_SYMBOL_KEY_KP0,
   MENU_SYMBOL_KEY_KP9 = MENU_SYMBOL_KEY_KP0 + 9,
   MENU_SYMBOL_KEY_KP_PERIOD,
   MENU_SYMBOL_KEY_KP_DIVIDE,
   MENU_SYMBOL_KEY_KP_MULTIPLY,
   MENU_SYMBOL_KEY_KP_MINUS,
   MENU_SYMBOL_KEY_KP_PLUS,
   MENU_SYMBOL_KEY_KP_ENTER,
   MENU_SYMBOL_KEY_KP_EQUALS,
   MENU_SYMBOL_KEY_CLEAR,
   MENU_SYMBOL_KEY_PAUSE,
   MENU_SYMBOL_KEY_INSERT,
   MENU_SYMBOL_KEY_HOME,
   MENU_SYMBOL_KEY_END,
   MENU_SYMBOL_KEY_NUMLOCK,
   MENU_SYMBOL_KEY_CAPSLOCK,
   MENU_SYMBOL_KEY_SCROLLOCK,
   MENU_SYMBOL_KEY_RIGHT_SHIFT,
   MENU_SYMBOL_KEY_LSHIFT,
   MENU_SYMBOL_KEY_RCTRL,
   MENU_SYMBOL_KEY_LCTRL,
   MENU_SYMBOL_KEY_RALT,
   MENU_SYMBOL_KEY_LALT,
   MENU_SYMBOL_KEY_RMETA,
   MENU_SYMBOL_KEY_LMETA,
   MENU_SYMBOL_KEY_LSUPER,
   MENU_SYMBOL_KEY_RSUPER,
   MENU_SYMBOL_KEY_MODE,
   MENU_SYMBOL_KEY_COMPOSE,
   MENU_SYMBOL_KEY_HELP,
   MENU_SYMBOL_KEY_PRINT,
   MENU_SYMBOL_KEY_SYSREQ,
   MENU_SYMBOL_KEY_BREAK,
   MENU_SYMBOL_KEY_MENU,
   MENU_SYMBOL_KEY_POWER,
   MENU_SYMBOL_KEY_UNDO,
   MENU_SYMBOL_KEY_OEM_102,
   MENU_SYMBOL_KEY_BROWSER_BACK,
   MENU_SYMBOL_KEY_BROWSER_FORWARD,
   MENU_SYMBOL_KEY_BROWSER_REFRESH,
   MENU_SYMBOL_KEY_BROWSER_STOP,
   MENU_SYMBOL_KEY_BROWSER_SEARCH,
   MENU_SYMBOL_KEY_BROWSER_FAVORITES,
   MENU_SYMBOL_KEY_BROWSER_HOME,
   MENU_SYMBOL_KEY_VOLUME_MUTE,
   MENU_SYMBOL_KEY_VOLUME_DOWN,
   MENU_SYMBOL_KEY_VOLUME_UP,
   MENU_SYMBOL_KEY_MEDIA_NEXT,
   MENU_SYMBOL_KEY_MEDIA_PREV,
   MENU_SYMBOL_KEY_MEDIA_STOP,
   MENU_SYMBOL_KEY_MEDIA_PLAY_PAUSE,
   MENU_SYMBOL_KEY_LAUNCH_MAIL,
   MENU_SYMBOL_KEY_LAUNCH_MEDIA,
   MENU_SYMBOL_KEY_LAUNCH_APP1,
   MENU_SYMBOL_KEY_LAUNCH_APP2,
   MENU_SYMBOL_MOUSE_1,
   MENU_SYMBOL_MOUSE_5 = MENU_SYMBOL_MOUSE_1 + 4,
   /* Same order as RARCH_ANALOG_LEFT_X_PLUS through RIGHT_Y_MINUS. */
   MENU_SYMBOL_AXIS_L_RIGHT,
   MENU_SYMBOL_AXIS_L_LEFT,
   MENU_SYMBOL_AXIS_L_DOWN,
   MENU_SYMBOL_AXIS_L_UP,
   MENU_SYMBOL_AXIS_R_RIGHT,
   MENU_SYMBOL_AXIS_R_LEFT,
   MENU_SYMBOL_AXIS_R_DOWN,
   MENU_SYMBOL_AXIS_R_UP,
   MENU_SYMBOL_AXIS_L2,
   MENU_SYMBOL_AXIS_R2,
   MENU_SYMBOL_AXIS_GENERIC,
   MENU_SYMBOL_INSTALLED
};

unsigned menu_bind_key_symbol(unsigned key);
unsigned menu_bind_key_pixels(unsigned binding, uint64_t rows[10]);
unsigned menu_bind_key_width(unsigned binding);

void menu_bind_key_draw(gfx_display_t *display, void *userdata, unsigned dims,
      unsigned id, float x, float center_y, float height, uint32_t color);
enum menu_button_symbol menu_key_symbol_id(const char *label);
enum menu_button_symbol menu_button_symbol_id(const char *label);
const uint8_t *menu_button_pixels(enum menu_button_symbol id);

/* Ten-pixel keycap for the software menus. The six-bit legend sits
 * inside a clipped outline with a thicker bottom edge. */
static INLINE unsigned menu_key_row(const uint8_t *pixels, unsigned row)
{
   if (!row || row == 9)
      return 0x1fe;
   if (row == 8)
      return 0x3ff;
   return 0x201 | (row >= 2 ? pixels[row - 2] << 2 : 0);
}

/* Shared face glyphs write directly into the display's vertex lend. */
#define MENU_BUTTON_STROKE_VERTICES 18 /* Core and two antialiased edges */

typedef struct menu_button_glyph
{
   float x, y, size, width, height;
   uint8_t rgba[4];
   uint8_t strokes, ring, id;
} menu_button_glyph_t;

static INLINE bool menu_button_quads_only(const gfx_display_t *display)
{
   return display && display->dispctx && display->dispctx->draw
         && !display->dispctx->handles_vertex_strip && !display->dispctx->mesh_draw;
}

void menu_button_textures_init(void);
void menu_button_textures_free(void);
uintptr_t menu_button_texture(enum menu_button_symbol id, float size);
void menu_button_glyph_quads(const menu_button_glyph_t *glyph,
      gfx_display_t *display, void *userdata, unsigned dims, uintptr_t texture);
void menu_button_glyph_set_id(menu_button_glyph_t *hint, enum menu_button_symbol id);
void menu_button_glyph_set(menu_button_glyph_t *glyph, const char *button);
unsigned menu_button_glyph_write(void *data, gfx_display_mesh_vertex_t *vertices);

/* The footer queues placement, tint and shape metadata.
 * Initialize count and vertices to zero. A NULL batch draws immediately. */
typedef struct menu_button_batch
{
   unsigned count, vertices;
   menu_button_glyph_t glyphs[8];
} menu_button_batch_t;

void menu_button_batch_flush(menu_button_batch_t *batch, gfx_display_t *display,
      void *userdata, unsigned dims);

/* Draw a face glyph or borrowed text and return the fallback texture
 * index otherwise. Touch without a pad keeps only directional icons. */
unsigned menu_button_draw_legend(menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata,
      font_data_t *font, enum menu_action action, float top,
      float x, float y, float size, unsigned dims, uint32_t color,
      const uint16_t *textures);
const char *menu_dialog_legend(unsigned icon);
unsigned menu_button_pad_family(unsigned pad);
const char *menu_button_default_label(unsigned pos, unsigned family);
void menu_button_draw_face(gfx_display_t *display, void *userdata,
      font_data_t *font, const char *key, float x, float y, float size,
      unsigned dims, uint32_t color);
bool menu_button_draw(menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata,
      font_data_t *font, const char *key, float top,
      float x, float y, float size, unsigned dims, uint32_t color);

enum menu_dialog_icon
{
   MENU_DIALOG_ICON_NONE = 0,
   MENU_DIALOG_ICON_CANCEL,
   MENU_DIALOG_ICON_OK,
   MENU_DIALOG_ICON_OK_DIM
};

static INLINE enum menu_action menu_dialog_button_action(unsigned icon)
{
   return icon == MENU_DIALOG_ICON_CANCEL ? MENU_ACTION_CANCEL : MENU_ACTION_OK;
}

typedef struct menu_dialog_buttons
{
   unsigned label[MENU_DIALOG_BUTTONS_MAX]; /* enum msg_hash_enums */
   unsigned count;   /* 0: no confirm is up */
   int highlight;    /* -1: none */
   int hover;        /* -1: none */
   uint8_t icon[MENU_DIALOG_BUTTONS_MAX];   /* enum menu_dialog_icon */
   bool classic;     /* Cancel and OK */
} menu_dialog_buttons_t;

/* The confirm box's buttons, left to right. Only for the code that
 * draws the box: it marks that box drawn for menu_dialog_set_hover() */
void menu_dialog_get_buttons(struct menu_state *menu_st,
      menu_dialog_buttons_t *b);
/* The button under the pointer, -1 for none: drivers set it as they
 * draw the box from menu_dialog_get_buttons() */
void menu_dialog_set_hover(struct menu_state *menu_st, int idx);
/* Places a row of buttons w wide, gap apart, in a box: the first at
 * its left edge, the last at its right, the spare width shared out
 * between them; one alone in the middle. Fills x unless it is NULL.
 * Returns the width the row needs. */
int menu_dialog_buttons_layout(const int *w, unsigned count, int gap,
      int box_x, int box_w, int *x);

/* Whether text, len long, is the input dialog's: label and the typed
 * str (" " for none) on lines of their own. Lets a driver draw text
 * it kept instead of joining them again every frame. */
bool menu_input_dialog_text_is(const char *text, size_t len,
      const char *label, const char *str);

/* A box's button labels as last measured, kept by the driver on the
 * thread that draws the box */
typedef struct menu_dialog_label_widths
{
   const char *str[MENU_DIALOG_BUTTONS_MAX];
   int w[MENU_DIALOG_BUTTONS_MAX];
   font_data_t *font;
   float size;
   uint32_t font_generation;
   unsigned language_generation;
   unsigned label[MENU_DIALOG_BUTTONS_MAX];
   unsigned count;
} menu_dialog_label_widths_t;

/* The width of each button's label in font, which the driver draws at
 * size, in c: measured again only for a label, the language or the font
 * that changed since c was filled */
const int *menu_dialog_label_widths(menu_dialog_label_widths_t *c,
      const menu_dialog_buttons_t *b, font_data_t *font, float size);
/* False when the driver shows no screens (null) */
bool menu_core_warning_can_open(void);
#ifdef HAVE_CORE_SIGNATURES
/* Raises the Security Warning's box for the request pending, or takes
 * it down when none is; true on the frame it went up */
bool menu_core_warning_iterate(struct menu_state *menu_st);
#endif

#if defined(HAVE_ONLINE_UPDATER) && defined(HAVE_NETWORKING) && defined(HAVE_COMPRESSION) && defined(HAVE_CONFIGFILE)
void menu_first_run_download_start(void);
#endif
void menu_dialog_confirm(struct menu_state *menu_st);

extern const menu_ctx_driver_t *menu_ctx_drivers[];

extern menu_ctx_driver_t menu_ctx_ozone;
#ifdef HAVE_OZONE
bool ozone_player_has_focus(const void *userdata);
#endif
#if defined(HAVE_OZONE) && defined(HAVE_GFX_WIDGETS)
bool ozone_game_media_showing(void);
bool ozone_game_media_input(void *userdata, unsigned buttons, bool toggle, retro_time_t now);
unsigned ozone_game_media_area(unsigned dims, bool *media_first);
void ozone_game_media_update(void *userdata, retro_time_t now);
typedef struct menu_music_caption
{
   const char *title;
   const char *above, *below;
   unsigned selected, count, playing;
   int64_t position_us, duration_us;
   unsigned x, y, dims;
   unsigned volume;
   bool paused, focused, has_queue;
} menu_music_caption_t;

void ozone_game_media_draw(video_frame_info_t *info, menu_music_caption_t *caption);
#endif
extern menu_ctx_driver_t menu_ctx_rgui;
extern menu_ctx_driver_t menu_ctx_pix16;
extern menu_ctx_driver_t menu_ctx_mui;
#ifdef HAVE_MATERIALUI
bool materialui_popup_slider_matches(void *data, enum msg_hash_enums id,
      const menu_rows_t *choices);
void materialui_popup_slider_changed(struct menu_state *menu_st, rarch_setting_t *setting);
#endif
extern menu_ctx_driver_t menu_ctx_xmb;

/* The camera preview. A menu driver shows it in a thumbnail of its own
 * while menu_camera_preview_selected(), calling
 * menu_camera_preview_frame() with that thumbnail every frame it is
 * shown, and resets the thumbnail when it stops showing it, which
 * closes the camera. The state says what, if anything, the thumbnail
 * is receiving. */
bool menu_camera_preview_selected(void);
bool menu_camera_preview_fullscreen(void);
enum camera_preview_state menu_camera_preview_frame(gfx_thumbnail_t *thumbnail);
void menu_camera_preview_stop(void);
/* For a driver with a sink of its own (camera_driver_preview_open):
 * polls the preview and tells the user once of a state that shows no
 * picture. */
enum camera_preview_state menu_camera_preview_poll(void);
/* The two together, for a driver drawing with gfx_display: _update
 * each frame, true while the preview is to be drawn (and the
 * thumbnail reset once it is not); _draw a black box of @dims at
 * @x, @y with the picture fitted in it. */
bool menu_camera_preview_update(gfx_thumbnail_t *thumbnail);
void menu_camera_preview_draw(gfx_thumbnail_t *thumbnail, void *userdata,
      unsigned video_dims, float x, float y, unsigned dims);

#if defined(HAVE_XMB) && defined(HAVE_GFX_WIDGETS)
struct texture_image;
/* A NULL image probes the built-in table without rasterising. */
bool xmb_monochrome_image(const char *filename, struct texture_image *img);
#endif

RETRO_END_DECLS

#endif
