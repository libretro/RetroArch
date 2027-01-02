/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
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

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include "menu_rows.h"
#include <file/file_path.h>
#include <string/stdstring.h>
#include <string/rstrtod.h>
#include <streams/file_stream.h>
#include <audio/audio_resampler.h>

#include <compat/strl.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../record/record_native_buffer.h"
#include "menu_setting.h"
#include "menu_displaylist.h"
#include "menu_cbs.h"
#include "menu_driver.h"
#include "menu_timedate.h"
#include "menu_input.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "menu_shader.h"
#endif
#ifdef HAVE_OZONE
#include "drivers/ozone_color_themes.h"
#endif

#if defined(HAVE_STEAM) && defined(HAVE_MIST)
#include <mist.h>
#endif

#ifdef HAVE_CDROM
#include <vfs/vfs_implementation_cdrom.h>
#endif

#ifdef HAVE_WASAPI
#include "../audio/common/wasapi.h"
#endif

#include "../config.def.h"

#if !defined(__PSL1GHT__) && defined(__PS3__)
#include <sysutil/sysutil_bgmplayback.h>
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#include "../cheevos/cheevos_locals.h"
#endif

#ifdef HAVE_TRANSLATE
#include "../translation_defines.h"
#endif

#include "../frontend/frontend_driver.h"

#include "../camera/camera_driver.h"
#ifdef HAVE_DSHOW_CAMERA
#include "../camera/drivers/windows_camera.h"
#endif
#include "../gfx/gfx_animation.h"
#include "../gfx/gfx_thumbnail_results.h"
#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.h"
#endif

#include "../core.h"
#include "../configuration.h"
#ifdef HAVE_SWITCH_MTP
#include "../os/libnx/switch_mtp.h"
#endif
#include "../msg_hash.h"
#include "../defaults.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#include "../driver.h"
#include "../paths.h"
#include "../file_path_special.h"
#include "../input/overlay_v2_builtin.h"
#include "../dynamic.h"
#include "../list_special.h"
#include "../msg_hash_lbl_str.h"
#include "../audio/audio_driver.h"
#ifdef HAVE_MICROPHONE
#include "../audio/microphone_driver.h"
#endif
#ifdef HAVE_BLUETOOTH
#include "../bluetooth/bluetooth_driver.h"
#endif
#include "../midi_driver.h"
#ifdef ANDROID
/* Defined in frontend/drivers/platform_unix.c; declared here rather
 * than via platform_unix.h, whose JNI includes host-side tooling
 * cannot preprocess. */
void android_app_set_window_settings(bool notch_write_over,
      bool auto_mouse_grab);
#endif
#include "../location_driver.h"
#include "../network/cloud_sync_driver.h"
#include "../record/record_driver.h"
#ifdef HAVE_PYROWAVE
#include "../record/record_pyrowave_lan.h"
#include "../record/record_pyrowave_receiver.h"
#endif
#include "../tasks/tasks_internal.h"
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
#include <file/keychain.h>
#endif
#include "../accessibility.h"
#include "../config.def.h"
#include "../ui/ui_companion_driver.h"
#include "../performance_counters.h"
#include "../setting_list.h"
#include "../settings/player_analog.h"
#include "../os/lakka/lakka.h"
#ifdef HAVE_LAKKA_SWITCH
#include "../os/lakka/lakka-switch.h"
#endif
#include "../retroarch.h"
#include "../gfx/video_display_server.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../gfx/video_upscaler.h"
#endif
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
#include "../gfx/common/vulkan_custom_driver.h"
#endif
#include "../gfx/video_views.h"
#include "../gfx/gfx_music_visualizer.h"
#include "../gfx/video_windows.h"
#ifdef HAVE_OPENXR
#include "../input/common/input_openxr.h"
#endif
#ifdef HAVE_MODELINE
#include "../gfx/video_crt_switch.h"
#endif
#ifdef HAVE_CHEATS
#include "../cheat_manager.h"
#endif
#include "../verbosity.h"
#include "../playlist.h"
#include "../manual_content_scan.h"
#include "../input/input_osk.h"
#include "../input/input_remapping.h"
#include "../input/common/overlay_contact.h"

#include "../tasks/tasks_internal.h"

#ifdef HAVE_NETWORKING
#include "../network/netplay/netplay.h"
#ifdef HAVE_SSL
#include <net/net_socket_ssl.h>
#include "../network/tls_config.h"
#endif
#ifdef HAVE_WIFI
#include "../network/wifi_driver.h"
#endif
#endif

#if defined(HAVE_OVERLAY)
#include "../input/input_overlay.h"
#endif

/* Required for 3DS display mode setting */
#if defined(_3DS)
#include <3ds.h>
#include <3ds/services/cfgu.h>
#include "../gfx/common/ctr_defines.h"
#endif

#if defined(DINGUX)
#include "../os/dingux/dingux_utils.h"
#endif

#if defined(ANDROID)
#include "../os/android/play_feature_delivery.h"
#endif

#ifdef HAVE_LANGEXTRA
#include "../intl/progress.h"
#endif

#ifdef HAVE_SMBCLIENT
#include "../libretro-common/vfs/vfs_implementation_smb.h"
#endif

/* Forward declaration for Win32 native menubar rebuild.
 * Defined in ui/drivers/ui_win32.c. Declared here rather than included
 * via ui/drivers/ui_win32.h to avoid dragging <windows.h> and friends
 * into menu_setting.c. */
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) && defined(HAVE_MENU)
void win32_menubar_rebuild(void);
#endif

#define _3_SECONDS  3000000
#define _6_SECONDS  6000000
#define _9_SECONDS  9000000
#define _12_SECONDS 12000000
#define _15_SECONDS 15000000
#define _18_SECONDS 18000000
#define _21_SECONDS 21000000

#define CONFIG_BOOL_ALT(a, b, c, d, e, f, g, h, i, j, k, l, m, n) \
   config_bool_alt(a, b, c, d, e, f, g, h, i, j, k, l, m, n)

#define CONFIG_BOOL(a, b, c, d, e, f, g, h, i, j, k, l, m, n) \
   config_bool(a, b, c, d, e, f, g, h, i, j, k, l, m, n)

#define CONFIG_INT(a, b, c, d, e, f, g, h, i, j, k) \
   config_int(a, b, c, d, e, f, g, h, i, j, k)

#define CONFIG_INT_ALT(a, b, c, d, e, f, g, h, i, j, k) \
   config_int_alt(a, b, c, d, e, f, g, h, i, j, k)

#define CONFIG_UINT_ALT(a, b, c, d, e, f, g, h, i, j, k) \
   config_uint_alt(a, b, c, d, e, f, g, h, i, j, k, NULL)

#define CONFIG_UINT(a, b, c, d, e, f, g, h, i, j, k) \
   config_uint(a, b, c, d, e, f, g, h, i, j, k)

#define CONFIG_STRING(a, b, c, d, e, f, g, h, i, j, k, l) \
   config_string(a, b, c, d, e, f, g, h, i, j, k, l)

#define CONFIG_STRING_ALT(a, b, c, d, e, f, g, h, i, j, k, l) \
   config_string_alt(a, b, c, d, e, f, g, h, i, j, k, l, true, NULL)

#define CONFIG_FLOAT(a, b, c, d, e, f, g, h, i, j, k, l) \
   config_float(a, b, c, d, e, f, g, h, i, j, k, l)

#define CONFIG_DIR(a, b, c, d, e, f, g, h, i, j, k, l) \
   config_dir(a, b, c, d, e, f, g, h, i, j, k, l)

#define CONFIG_PATH(a, b, c, d, e, f, g, h, i, j, k, l) \
   config_path(a, b, c, d, e, f, g, h, i, j, k, l)

#define CONFIG_ACTION_ALT(a, b, c, d, e, f, g) \
   config_action_alt(a, b, c, d, e, f, g, NULL)

#define CONFIG_ACTION(a, b, c, d, e, f, g) \
   config_action(a, b, c, d, e, f, g)

#define END_GROUP(a, b, c) \
   end_group(a, b, c)

/* Runtime group walks stop at ST_END_GROUP and skip subgroup markers.
 * Keep the subgroup names for builders and the full rows for dumps. */
#ifdef RETROARCH_VALIDATION_DUMPS
#define START_SUB_GROUP(a, b, c, d, e, f) \
   start_sub_group(a, b, c, e, f)

#define END_SUB_GROUP(a, b, c) \
   end_sub_group(a, b, c)
#else
#define START_SUB_GROUP(a, b, c, d, e, f) ((e)->name = (c))
#define END_SUB_GROUP(a, b, c) ((void)0)
#endif

/* Group scaffolding appears in one canonical shape across the
 * builders: open a named group, repoint parent_group to a second
 * enum, open the "State" sub-group; and at the end, close both.
 * Two macros carry the shape so the builders show intent, not
 * boilerplate.  The value enum names the group; the parent enum is
 * passed explicitly because it is not always the value enum's twin
 * (achievements, updater and the accounts groups reparent). */
#define GROUP_STATE(value_enum, parent_enum) \
   START_GROUP(list, list_info, &group_info, \
         msg_hash_to_str(value_enum), parent_group); \
   parent_group = msg_hash_to_str(parent_enum); \
   START_SUB_GROUP(list, list_info, "State", \
         &group_info, &subgroup_info, parent_group)
#define GROUP_END() \
   END_SUB_GROUP(list, list_info, parent_group); \
   END_GROUP(list, list_info, parent_group)

#define CONFIG_STRING_OPTIONS(a, b, c, d, e, f, g, h, i, j, k, l, m) \
   config_string_options(a, b, c, d, e, f, g, (b)->indexing ? NULL : (h), i, j, k, l, m, true)

#define CONFIG_STRING_OPTIONS_BORROWED(a, b, c, d, e, f, g, h, i, j, k, l, m) \
   config_string_options(a, b, c, d, e, f, g, h, i, j, k, l, m, false)

#define CONFIG_HEX(a, b, c, d, e, f, g, h, i, j, k, l) \
   if (SETTINGS_LIST_APPEND(a, b)) \
      config_hex(a, b, c, d, e, f, g, h, i, j, k, l)

#define CONFIG_BIND(a, b, c, d, e, f, g, h, i, j, k, l) \
   if (SETTINGS_LIST_APPEND(a, b)) \
      config_bind(a, b, c, d, e, f, g, h, i, j, k, l)

#define SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(a, b, c) \
   (*a)[b->index - 1].free_flags |= c

#define MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(a, b, c) \
   (*a)[b->index - 1].enum_idx = c

#define MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(a, b, c) \
   (*a)[b->index - 1].enum_value_idx = c

#define SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(a, b, c) \
{ \
   (*a)[b->index - 1].flags |= c; \
   if ((c) & SD_FLAG_ALLOW_INPUT) \
      setting_allow_input(&(*a)[b->index - 1]); \
}

/* Mark the row just appended as one half of a packed word. Reads and
 * writes of it then go through setting_uint_get / setting_uint_set
 * and the signed pair rather than value.target directly. */
#define SETTINGS_DATA_LIST_CURRENT_SET_PACKED_HALF(a, b, c) \
{ \
   if (c) \
      (*a)[b->index - 1].free_flags |= (c); \
}

#define SETTINGS_LIST_APPEND(a, b) ((a && *a && b) ? ((((b)->index == (b)->size)) ? SETTINGS_LIST_APPEND_internal(a, b) : true) : false)

#define MENU_SETTINGS_LIST_CURRENT_IDX(list_info) (list_info->index - 1)

/* Action-tuple interning: entries share pointers into this pool
 * instead of carrying five handlers each. Content-addressed, so
 * repeated builds reuse blocks. Keep spare capacity for builds
 * with additional drivers and platform settings. */
static const setting_actions_t settings_actions_none = {0};
static unsigned setting_changes;
static setting_actions_t settings_actions_pool[512];
static unsigned settings_actions_pool_n;

#ifdef HAVE_VIDEO_WINDOWS
/* The display a page is open for, and its rows' copy of that display's
 * slot: mode, Brightness and Menu Brightness, 0 for Default */
static char setting_video_hdr_display_key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
static unsigned setting_video_hdr_display_values[3];
#endif

/* The Display rows step a copy of what RetroArch uses for each screen;
 * _seen is what each last read: a value that differs is a candidate */
static char setting_video_screen_display_value[RETRO_VIDEO_VIEWS_MAX]
      [VIDEO_WINDOW_DISPLAY_NAME_SIZE];
static char setting_video_screen_display_seen[RETRO_VIDEO_VIEWS_MAX]
      [VIDEO_WINDOW_DISPLAY_NAME_SIZE];
/* The values as the main thread last left them, and the model and size
 * of the display each names, for a row drawn on any thread; a dropdown
 * writes its candidates into the values themselves */
typedef struct setting_video_screen_display_row
{
   char value[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char suffix[VIDEO_WINDOW_DISPLAY_MODEL_SIZE + 32];
} setting_video_screen_display_row_t;
typedef struct setting_video_screen_display_box
{
   retro_atomic_int_t seq;
   retro_atomic_int_t words[2 * RETRO_SEQLATCH_WORDS(
         sizeof(setting_video_screen_display_row_t))];
} setting_video_screen_display_box_t;
static setting_video_screen_display_box_t
      setting_video_screen_display_box[RETRO_VIDEO_VIEWS_MAX];

/* The Corner, Size and Opacity rows step these, read before each
 * action from what RetroArch uses for each screen */
static unsigned setting_video_screen_inset_value[3][RETRO_VIDEO_VIEWS_MAX];

/* The Shader, Filter and Integer Scale rows step these, read before
 * each action from what RetroArch uses for each screen */
static unsigned setting_video_screen_draw_value[3][RETRO_VIDEO_VIEWS_MAX];

/* The app thread steps the candidate; draw readers take only the scalar
 * published for their row. */
static video_layout_values_t setting_video_layout_value;
static retro_atomic_int_t setting_video_layout_shown[VIDEO_LAYOUT_PREF_COUNT];
#ifndef HAVE_VIDEO_WINDOWS
static retro_atomic_int_t setting_video_rotation_unseen_default;
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* The same for a display's page, which follows the display's key: another
 * display can take its number over */
static struct
{
   video_layout_values_t values;
   retro_atomic_int_t shown[VIDEO_LAYOUT_PREF_COUNT];
   retro_atomic_int_t unseen;     /* an enum video_layout_unseen */
   retro_atomic_int_t rot_unseen; /* an enum video_rotation_unseen */
   unsigned listed;  /* setting_video_layout_page_state() of its list */
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   bool own;         /* the display has a layout of its own */
} setting_video_layout_page;

/* The default Layout's description, kept together for the draw thread */
typedef struct
{
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char rot_key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   bool idle;
   bool rot_ignored;
} setting_video_layout_description_t;

/* Game Screens' display rows as listed: only shown is read during draw */
static struct
{
   /* 0 Default, else layout + 1 */
   retro_atomic_int_t shown[VIDEO_LAYOUT_DISPLAYS_MAX];
   unsigned count;
   unsigned gen;     /* the layouts_gen they were last taken at */
   unsigned seen;    /* and the video_driver_layouts_shown() */
   setting_video_layout_description_t instead;
   char key[VIDEO_LAYOUT_DISPLAYS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char suffix[VIDEO_LAYOUT_DISPLAYS_MAX][VIDEO_WINDOW_DISPLAY_MODEL_SIZE + 32];
   bool stale;       /* not what it would list now */
} setting_video_layout_rows;

/* Main-thread comparison copy, and the snapshot drawn on any thread */
static setting_video_layout_description_t setting_video_layout_instead;
static struct
{
   retro_atomic_int_t seq;
   retro_atomic_int_t words[2 * RETRO_SEQLATCH_WORDS(
         sizeof(setting_video_layout_description_t))];
} setting_video_layout_instead_box;
#endif

#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
static bool setting_video_screen_fullscreen_value[RETRO_VIDEO_VIEWS_MAX];
#endif

/* The stamp of each screen's published values its rows last took */
static int setting_video_screen_shown_stamp[RETRO_VIDEO_VIEWS_MAX];
#ifdef HAVE_VIDEO_WINDOWS
/* The display lists taken when the Display rows last named theirs */
static unsigned setting_video_screen_displays_taken;
#endif

/* The selected screen's headset rows step a copy of its values */
static video_screen_xr_t setting_video_screen_xr_value;
/* The screens they offer, as the main thread last found them */
static unsigned setting_video_screen_xr_mask;

/* Keep the translation lookup and copy shared across value callbacks.
 * Resolve at display time so a language change takes effect immediately. */
static INLINE size_t setting_copy_message(enum msg_hash_enums id,
      char *s, size_t len)
{
   return strlcpy(s, msg_hash_to_str(id), len);
}

/* Keep one copy of the lookup in speed builds. The pool only grows,
 * so a slot can hold the pool index plus one, with zero for empty. */
static VIDEO_NOINLINE const setting_actions_t *settings_actions_intern(
      const setting_actions_t *t)
{
   static uint16_t slots[ARRAY_SIZE(settings_actions_pool) * 3 / 2];
   uintptr_t hash = 2166136261u;
   uintptr_t other = 0;
   unsigned i, slot;

   /* Mix pairs of words independently. The final comparison covers
    * the whole tuple, including any bytes outside complete pairs. */
   for (i = 0; i + 2 * sizeof(uintptr_t) <= sizeof(*t); i += 2 * sizeof(uintptr_t))
   {
      uintptr_t pair[2];
      memcpy(pair, (const uint8_t*)t + i, sizeof(pair));
      hash  = (hash ^ pair[0]) * 16777619u;
      other = (other ^ pair[1]) * 16777619u;
   }
   hash += other * 33u;
#if UINTPTR_MAX > UINT32_MAX
   hash ^= hash >> 32;
#endif
   /* Scale the folded hash into the table without division. */
   slot = ((uint16_t)(hash ^ (hash >> 16)) * ARRAY_SIZE(slots)) >> 16;
   while (slots[slot])
   {
      i = slots[slot] - 1;
      if (!memcmp(&settings_actions_pool[i], t, sizeof(*t)))
         return &settings_actions_pool[i];
      if (++slot == ARRAY_SIZE(slots))
         slot = 0;
   }
   /* A configuration outgrowing the pool is a build-time defect;
    * fail loud rather than deref past the array. */
   if (settings_actions_pool_n >= ARRAY_SIZE(settings_actions_pool))
   {
      RARCH_ERR("[Settings] Action tuple pool exhausted.\n");
      return &settings_actions_pool[0];
   }
   settings_actions_pool[settings_actions_pool_n] = *t;
   slots[slot] = (uint16_t)(settings_actions_pool_n + 1);
   return &settings_actions_pool[settings_actions_pool_n++];
}

/* One out-of-line setter per field keeps each call site to a call. */
#define SETTINGS_ACTION_SETTER(field, type) \
static VIDEO_NOINLINE void settings_action_set_##field(rarch_setting_t *s, type fn) \
{ \
   setting_actions_t _t = *s->actions; \
   _t.field             = fn; \
   s->actions           = settings_actions_intern(&_t); \
}
SETTINGS_ACTION_SETTER(ok, action_ok_handler_t)
SETTINGS_ACTION_SETTER(start, action_start_handler_t)
SETTINGS_ACTION_SETTER(change, change_handler_t)
#ifdef ANDROID
SETTINGS_ACTION_SETTER(read, change_handler_t)
#endif
SETTINGS_ACTION_SETTER(repr, get_string_representation_t)

static VIDEO_NOINLINE void setting_ok_repr_actions(rarch_setting_t *setting,
      action_ok_handler_t ok, get_string_representation_t repr)
{
   setting_actions_t actions = *setting->actions;
   actions.ok   = ok;
   actions.repr = repr;
   setting->actions = settings_actions_intern(&actions);
}

static VIDEO_NOINLINE void setting_direction_actions(rarch_setting_t *setting,
      action_left_handler_t left, action_right_handler_t right,
      action_ok_handler_t ok, get_string_representation_t repr)
{
   setting_actions_t actions = *setting->actions;
   actions.left  = left;
   actions.right = right;
   /* NULL directions disable stepping. OK and repr are optional overrides. */
   if (ok)
      actions.ok = ok;
   if (repr)
      actions.repr = repr;
   setting->actions = settings_actions_intern(&actions);
}

/* Player input rows also use Right for Select. Keep the default
 * Start handler when the row has no override. */
static VIDEO_NOINLINE void setting_input_actions(rarch_setting_t *setting,
      action_left_handler_t left, action_right_handler_t right,
      action_start_handler_t start, action_ok_handler_t ok,
      get_string_representation_t repr)
{
   setting_actions_t actions = *setting->actions;
   actions.left  = left;
   actions.right = right;
   actions.sel   = right;
   actions.ok    = ok;
   actions.repr  = repr;
   if (start)
      actions.start = start;
   setting->actions = settings_actions_intern(&actions);
}

#define SETTINGS_ACTION_SET(field, s, fn) \
{ \
   settings_action_set_##field((s), (fn)); \
}


#define MENU_SETTINGS_LIST_CURRENT_ADD_VALUES(list, list_info, str) ((*(list))[MENU_SETTINGS_LIST_CURRENT_IDX((list_info))].aux.values = (str))

#define MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, str) (*(list))[MENU_SETTINGS_LIST_CURRENT_IDX(list_info)].cmd_trigger_idx = (str)

#define CONFIG_UINT_CBS(var, label, a_left, a_right, msg_enum_base, ok, string_rep, min, max, step) \
      CONFIG_UINT( \
            list, list_info, \
            &(var), \
            MENU_ENUM_LABEL_##label, \
            MENU_ENUM_LABEL_VALUE_##label, \
            var, \
            &group_info, \
            &subgroup_info, \
            parent_group, \
            general_write_handler, \
            general_read_handler); \
      setting_direction_actions(&(*list)[list_info->index - 1], \
            a_left, a_right, ok, string_rep); \
      (*list)[list_info->index - 1].index_offset = (uint16_t)msg_enum_base; \
      menu_settings_list_current_add_range(list, list_info, min, max, step, true, true);

typedef struct rarch_setting_info
{
   int index;
   int size;
   struct screen_setting_labels *screen_labels;
   unsigned instance; /* One-based player or screen, zero for shared rows. */
   struct setting_index *deferred;
   unsigned reserved; /* Trailing slots holding lookup keys during indexing. */
   bool indexing; /* Scratch rows need keys only, never option lists. */
   unsigned label_bytes; /* Nonmoving label storage after the terminator. */
} rarch_setting_info_t;

/* SETTINGS LIST */

/**
 * setting_set_with_string_representation:
 * @setting            : pointer to setting
 * @value              : value for the setting (string)
 *
 * Set a settings' value with a string. It is assumed
 * that the string has been properly formatted.
 **/
static int setting_set_with_string_representation(rarch_setting_t* setting,
      const char* value)
{
   switch (setting->type)
   {
      case ST_INT:
         {
            char *ptr;
            uint32_t flags = setting->flags;
            int      v     = (int)strtol(value, &ptr, 10);
            if (flags & SD_FLAG_HAS_RANGE)
            {
               float min   = setting->aux.range.min;
               float max   = setting->aux.range.max;
               if (flags & SD_FLAG_ENFORCE_MINRANGE && v < min)
                  v = min;
               if (flags & SD_FLAG_ENFORCE_MAXRANGE && v > max)
               {
                  settings_t *settings = config_get_ptr();
                  if (settings && settings->bools.menu_navigation_wraparound_enable)
                     v = min;
                  else
                     v = max;
               }
            }
            setting_int_set(setting, v);
         }
         break;
      case ST_UINT:
         {
            char     *ptr;
            uint32_t flags = setting->flags;
            unsigned v     = (unsigned int)strtoul(value, &ptr, 0);
            if (flags & SD_FLAG_HAS_RANGE)
            {
               float min   = setting->aux.range.min;
               float max   = setting->aux.range.max;
               if (flags & SD_FLAG_ENFORCE_MINRANGE && v < min)
                  v = min;
               if (flags & SD_FLAG_ENFORCE_MAXRANGE && v > max)
               {
                  settings_t *settings = config_get_ptr();
                  if (settings && settings->bools.menu_navigation_wraparound_enable)
                     v = min;
                  else
                     v = max;
               }
            }
            setting_uint_set(setting, v);
         }
         break;
      case ST_SIZE:
         {
            uint32_t flags = setting->flags;
            char *end;
            unsigned long long parsed = strtoull(value, &end, 0);
            if (end != value && *end == '\0')
               *setting->value.target.sizet = (size_t)parsed;
            if (flags & SD_FLAG_HAS_RANGE)
            {
               float min = setting->aux.range.min;
               float max = setting->aux.range.max;
               if (flags & SD_FLAG_ENFORCE_MINRANGE && *setting->value.target.sizet < (size_t)min)
                  *setting->value.target.sizet = (size_t)min;
               if (flags & SD_FLAG_ENFORCE_MAXRANGE && *setting->value.target.sizet > (size_t)max)
               {
                  settings_t *settings = config_get_ptr();
                  if (settings && settings->bools.menu_navigation_wraparound_enable)
                     *setting->value.target.sizet = (size_t)min;
                  else
                     *setting->value.target.sizet = (size_t)max;
               }
            }
         }
         break;
      case ST_FLOAT:
         {
            char *ptr;
            uint32_t flags = setting->flags;
            *setting->value.target.fraction = rstrtof(value, &ptr);
            if (flags & SD_FLAG_HAS_RANGE)
            {
               float min   = setting->aux.range.min;
               float max   = setting->aux.range.max;
               if (flags & SD_FLAG_ENFORCE_MINRANGE && *setting->value.target.fraction < min)
                  *setting->value.target.fraction = min;
               if (flags & SD_FLAG_ENFORCE_MAXRANGE && *setting->value.target.fraction > max)
               {
                  settings_t *settings = config_get_ptr();
                  if (settings && settings->bools.menu_navigation_wraparound_enable)
                     *setting->value.target.fraction = min;
                  else
                     *setting->value.target.fraction = max;
               }
            }
         }
         break;
      case ST_PATH:
      case ST_DIR:
      case ST_STRING:
      case ST_STRING_OPTIONS:
      case ST_ACTION:
         if (setting->value.target.string)
            strlcpy(setting->value.target.string, value, setting->size);
         break;
      case ST_BOOL:
         if (string_is_equal(value, "true"))
            *setting->value.target.boolean = true;
         else if (string_is_equal(value, "false"))
            *setting->value.target.boolean = false;
         break;
      default:
         break;
   }

   if (setting->actions->change)
      setting->actions->change(setting);

   return 0;
}

static void menu_input_st_uint_cb(void *userdata, const char *str)
{
   if (str && *str)
   {
      const char *ptr = str;
      /* Reject negative numbers */
      while (*ptr == ' ')
         ptr++;
      if (*ptr >= '0' && *ptr <= '9')
      {
         char *end            = NULL;
         unsigned long value  = strtoul(str, &end, 0);
         /* Ensure entire string was consumed and value fits in unsigned */
         if (end && *end == '\0' && value <= UINT_MAX)
         {
            struct menu_state *menu_st  = menu_state_get_ptr();
            const char *label           = menu_st->input_dialog_kb_label_setting;
            if (label && *label)
            {
               rarch_setting_t *setting = NULL;
               if ((setting = menu_setting_find(label)))
                  setting_set_with_string_representation(setting, str);
            }
         }
      }
   }
   menu_input_dialog_end();
}

static void menu_input_st_int_cb(void *userdata, const char *str)
{
   if (str && *str)
   {
      const char *ptr = str;

      if (*ptr >= '0' && *ptr <= '9')
      {
         while (*ptr >= '0' && *ptr <= '9')
            ptr++;

         /* Skip trailing whitespace */
         while (*ptr == ' ' || *ptr == '\t')
            ptr++;

         if (*ptr == '\0')
         {
            struct menu_state *menu_st  = menu_state_get_ptr();
            const char *label           = menu_st->input_dialog_kb_label_setting;
            if (label && *label)
            {
               rarch_setting_t *setting = NULL;
               if ((setting = menu_setting_find(label)))
                  setting_set_with_string_representation(setting, str);
            }
         }
      }
   }
   menu_input_dialog_end();
}

static void menu_input_st_float_cb(void *userdata, const char *str)
{
   if (str && *str)
   {
      char *end = NULL;
      (void)rstrtod(str, &end);
      if (end != str && *end == '\0')
      {
         struct menu_state *menu_st  = menu_state_get_ptr();
         const char *label           = menu_st->input_dialog_kb_label_setting;
         if (label && *label)
         {
            rarch_setting_t *setting = NULL;
            if ((setting = menu_setting_find(label)))
               setting_set_with_string_representation(setting, str);
         }
      }
   }
   menu_input_dialog_end();
}

static void menu_input_st_string_cb(void *userdata, const char *str)
{
   if (str && *str)
   {
      struct menu_state *menu_st  = menu_state_get_ptr();
      const char *label           = menu_st->input_dialog_kb_label_setting;

      if (label && *label)
      {
         rarch_setting_t *setting = NULL;
         if ((setting = menu_setting_find(label)))
         {
            if (setting->value.target.string)
               strlcpy(setting->value.target.string, str, setting->size);
            /* menu_setting_generic() runs the change handler; it was
             * run here as well, and the row's command fired twice */
            menu_setting_generic(setting, 0, false);
         }
      }

   }

   menu_input_dialog_end();
}

static int setting_generic_action_ok_linefeed(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   menu_input_ctx_line_t line = {0};
   input_keyboard_line_complete_t cb = NULL;
   enum menu_input_dialog_kb_text_type text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;

   if (!setting)
      return -1;

   (void)wraparound;

   switch (setting->type)
   {
      case ST_SIZE:
      case ST_UINT:
         cb = menu_input_st_uint_cb;
         /* menu_input_st_uint_cb() parses with strtoul(base 0), which
          * accepts a '0x' prefix; a numeric keypad cannot type one. */
         break;
      case ST_INT:
         /* menu_input_st_int_cb() takes digits only - already rejects
          * a leading sign - so a numeric keypad loses nothing. */
         cb = menu_input_st_int_cb;
         text_type = MENU_INPUT_DIALOG_KB_TYPE_NUMBER;
         break;
      case ST_FLOAT:
         cb = menu_input_st_float_cb;
         break;
      case ST_STRING:
      case ST_STRING_OPTIONS:
         cb = menu_input_st_string_cb;
         /* a stored password is not put on screen to be edited */
         if (setting->ui_type == ST_UI_TYPE_PASSWORD_LINE_EDIT)
            text_type = MENU_INPUT_DIALOG_KB_TYPE_PASSWORD;
         else
         {
            line.dialog_type  = MENU_INPUT_DIALOG_TYPE_EDIT;
            line.initial_text = setting->value.target.string;
         }
         break;
      default:
         break;
   }

   line.label         = setting->short_description;
   line.label_setting = setting->name;
   line.type          = 0;
   line.idx           = 0;
   line.text_type     = text_type;
   line.cb            = cb;

   if (!menu_input_dialog_start(&line))
      return -1;
   return 0;
}

static int setting_string_action_start_generic(rarch_setting_t *setting)
{
   if (!setting)
      return -1;

   setting->value.target.string[0] = '\0';

   return 0;
}

/* The rows for entries and macros in the hotkeys list: one a number,
 * each the text of what that number is, as the configuration writes it
 * (input_combo_N, input_macro_N). Edited as a line of text; what is
 * typed is read as an entry or a macro, and the row then shows it as
 * it is kept - or what it was, if what was typed did not read. An
 * empty line takes that number out. */
/* Keep the labels inline to avoid pointer relocations. Only the
 * associated text buffers are editable. */
#define ENTRY_LABELS(n) { "Combination " #n, "Macro " #n }
static const struct
{
   char combination[sizeof("Combination 16")];
   char macro[sizeof("Macro 16")];
} menu_entry_labels[INPUT_ENTRY_ROWS] = {
   ENTRY_LABELS(1),  ENTRY_LABELS(2),  ENTRY_LABELS(3),  ENTRY_LABELS(4),
   ENTRY_LABELS(5),  ENTRY_LABELS(6),  ENTRY_LABELS(7),  ENTRY_LABELS(8),
   ENTRY_LABELS(9),  ENTRY_LABELS(10), ENTRY_LABELS(11), ENTRY_LABELS(12),
   ENTRY_LABELS(13), ENTRY_LABELS(14), ENTRY_LABELS(15), ENTRY_LABELS(16)
};
#undef ENTRY_LABELS
static char menu_entry_text[INPUT_ENTRY_ROWS][256];
static char menu_macro_text[INPUT_ENTRY_ROWS][512];

/* After a row's number is set or taken out the list is made again,
 * not only drawn again: which rows it has follows what there is - the
 * empty row to add the next with moves on, or back. */
static void setting_entry_rows_repopulate(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->flags            &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags            |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

static void setting_entry_text_change(rarch_setting_t *setting)
{
   unsigned n = setting->index_offset;
   char    *s = setting->value.target.string;
   if (!*s)
      input_entry_remove(n);
   else if (!input_entry_add(n, s))
      RARCH_WARN("[Input] \"%s\" is not read as an entry: it wants"
            " \"buttons and a key with + between them : a hotkey or a"
            " command\".\n", s);
   if (!input_entry_spec(n, s, setting->size))
      s[0] = '\0';
   setting_entry_rows_repopulate();
}

static void setting_macro_text_change(rarch_setting_t *setting)
{
   unsigned n = setting->index_offset;
   char    *s = setting->value.target.string;
   if (!*s)
      input_macro_remove(n);
   else if (!input_macro_set(n, s))
      RARCH_WARN("[Input] \"%s\" is not read as a macro: it wants steps"
            " with commas between, each \"buttons with + between them,"
            " or -, and a number of frames\".\n", s);
   if (!input_macro_spec(n, s, setting->size))
      s[0] = '\0';
   setting_entry_rows_repopulate();
}

/* (Start, on a row: the number is taken out.) */
static int setting_entry_text_start(rarch_setting_t *setting)
{
   if (!setting)
      return -1;
   setting->value.target.string[0] = '\0';
   if ((setting->actions && setting->actions->change))
      setting->actions->change(setting);
   return 0;
}

/* What a combination is to do, picked from a list: one setting, never
 * shown as a row, whose drop-down is opened for a combination - after
 * its buttons were held on an empty row, or by Left on a row with an
 * entry. Its values are every target there is (input_entry_targets()),
 * made again each time it is opened; each is shown by its name in the
 * menu. */
static char     menu_target_text[64];
static char     menu_target_values[4096];
static unsigned menu_target_number;
static unsigned menu_target_pad;   /* the buttons held, for a new one; 0 keeps them */

/* After what it does is picked, how quickly it does it: a second list,
 * "Response Time" - Instant, Hold For or Press Depth - and after Hold
 * For a third, "Hold For", of how long: half a second to ten, by half
 * seconds; after Press Depth one of how far in its buttons must be
 * pushed, for triggers and pressure-sensitive buttons. Instant takes
 * both away; each of the others keeps what the other is. Each
 * opens at the next pass of the menu (menu_setting_entry_pending()),
 * the list that was picked from being taken down after its change
 * handler returns. */
static char     menu_hold_text[8];
static char     menu_time_text[8];
static char     menu_depth_text[8];
static unsigned menu_hold_number;
static unsigned menu_hold_pending;
static unsigned menu_time_pending;
static unsigned menu_depth_pending;
static const char menu_hold_values[] = "0|hold|depth";
static const char menu_depth_values[] =
   "10|20|30|40|50|60|70|80|90|100";
static const char menu_time_values[] =
   "5|10|15|20|25|30|35|40|45|50|55|60|65|70|75|80|85|90|95|100";

static void setting_entry_hold_change(rarch_setting_t *setting)
{
   if (!menu_hold_number)
      return;
   if (!strcmp(setting->value.target.string, "hold"))
      /* how long, next */
      menu_time_pending = menu_hold_number;
   else if (!strcmp(setting->value.target.string, "depth"))
      /* how far, next */
      menu_depth_pending = menu_hold_number;
   else
   {
      input_entry_set_hold(menu_hold_number, 0);
      input_entry_set_depth(menu_hold_number, 0);
      setting_entry_rows_repopulate();
   }
   menu_hold_number = 0;
}

static size_t setting_entry_hold_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   const char *v = setting->value.target.string;
   return strlcpy(s, msg_hash_to_str(
              !strcmp(v, "hold")  ? MSG_INPUT_COMBO_HOLD_FOR
            : !strcmp(v, "depth") ? MSG_INPUT_COMBO_PRESS_DEPTH
            : MSG_INPUT_COMBO_INSTANT), len);
}

static void setting_entry_depth_change(rarch_setting_t *setting)
{
   if (!menu_hold_number)
      return;
   input_entry_set_depth(menu_hold_number,
         (unsigned)strtoul(setting->value.target.string, NULL, 10));
   menu_hold_number = 0;
   setting_entry_rows_repopulate();
}

static size_t setting_entry_depth_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   return (size_t)snprintf(s, len,
         msg_hash_to_str(MSG_INPUT_COMBO_DEPTH_PERCENT),
         (unsigned)strtoul(setting->value.target.string, NULL, 10));
}

static void setting_entry_time_change(rarch_setting_t *setting)
{
   if (!menu_hold_number)
      return;
   input_entry_set_hold(menu_hold_number,
         (unsigned)strtoul(setting->value.target.string, NULL, 10));
   menu_hold_number = 0;
   setting_entry_rows_repopulate();
}

static size_t setting_entry_time_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   char secs[16];
   unsigned tenths = (unsigned)strtoul(setting->value.target.string, NULL, 10);
   snprintf(secs, sizeof(secs), "%u.%u", tenths / 10, tenths % 10);
   return (size_t)snprintf(s, len, msg_hash_to_str(MSG_INPUT_COMBO_HOLD_SECONDS), secs);
}

/* One of the lists waiting to be opened, opened. */
void menu_setting_entry_pending(void)
{
   char buf[16];
   unsigned number;
   enum msg_hash_enums list_enum;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (menu_hold_pending)
   {
      number            = menu_hold_pending;
      menu_hold_pending = 0;
      list_enum         = MENU_ENUM_LABEL_INPUT_COMBO_HOLD;
   }
   else if (menu_time_pending)
   {
      number            = menu_time_pending;
      menu_time_pending = 0;
      list_enum         = MENU_ENUM_LABEL_INPUT_COMBO_HOLD_TIME;
   }
   else if (menu_depth_pending)
   {
      number             = menu_depth_pending;
      menu_depth_pending = 0;
      list_enum          = MENU_ENUM_LABEL_INPUT_COMBO_DEPTH;
   }
   else
      return;
   if (!input_entry_target(number, buf, sizeof(buf)))
      return;   /* (not made after all) */
   menu_hold_number = number;
   /* checked in the list: what it has now */
   if (input_entry_hold(number))
   {
      strlcpy(menu_hold_text, "hold", sizeof(menu_hold_text));
      snprintf(menu_time_text, sizeof(menu_time_text), "%u", input_entry_hold(number));
   }
   else
   {
      strlcpy(menu_hold_text, input_entry_depth(number) ? "depth" : "0",
            sizeof(menu_hold_text));
      strlcpy(menu_time_text, "10", sizeof(menu_time_text));
   }
   if (input_entry_depth(number))
      snprintf(menu_depth_text, sizeof(menu_depth_text), "%u",
            input_entry_depth(number));
   else
      strlcpy(menu_depth_text, "50", sizeof(menu_depth_text));
   snprintf(buf, sizeof(buf), "%d", list_enum);
   generic_action_ok_displaylist_push(buf, NULL, NULL, 0,
         menu_st->selection_ptr, 0, ACTION_OK_DL_DROPDOWN_BOX_LIST);
}

static void setting_entry_target_change(rarch_setting_t *setting)
{
   const char *target = setting->value.target.string;
   bool made;
   if (!menu_target_number || !*target)
      return;
   if (menu_target_pad)
      made = input_entry_set_from_pad(menu_target_number, menu_target_pad, target);
   else
      made = input_entry_set_target(menu_target_number, target);
   /* and then how quickly */
   if (made)
      menu_hold_pending = menu_target_number;
   menu_target_number = 0;
   menu_target_pad    = 0;
   setting_entry_rows_repopulate();
}

static size_t setting_entry_target_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   return input_entry_target_desc(setting->value.target.string, s, len);
}

/* The list opened, for combination @number: with @pad the buttons held
 * on its empty row, or 0 to change what an entry there is does. */
void menu_setting_entry_target_pick(unsigned number, unsigned pad)
{
   char enum_idx[16];
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!input_entry_targets(menu_target_values, sizeof(menu_target_values)))
      return;
   menu_target_number = number;
   menu_target_pad    = pad;
   /* checked in the list: what it does now, or the first there is */
   if (!input_entry_target(number, menu_target_text, sizeof(menu_target_text)))
   {
      size_t n = 0;
      while (n < sizeof(menu_target_text) - 1
            && menu_target_values[n] && menu_target_values[n] != '|')
      {
         menu_target_text[n] = menu_target_values[n];
         n++;
      }
      menu_target_text[n] = '\0';
   }
   snprintf(enum_idx, sizeof(enum_idx), "%d", MENU_ENUM_LABEL_INPUT_COMBO_TARGET);
   generic_action_ok_displaylist_push(enum_idx, NULL, NULL, 0,
         menu_st->selection_ptr, 0, ACTION_OK_DL_DROPDOWN_BOX_LIST);
}

/* Right, on a combination row: its buttons set by holding them. On an
 * empty row, what it is to do is picked after. (OK types the whole
 * line; Left picks what it does; Start takes it out.) */
static int setting_entry_text_right(rarch_setting_t *setting, size_t idx,
      bool wraparound)
{
   (void)idx;
   (void)wraparound;
   if (setting)
      menu_input_entry_capture_begin(setting->index_offset);
   return 0;
}

/* Left, on a combination row with an entry: what it does, picked. */
static int setting_entry_text_left(rarch_setting_t *setting, size_t idx,
      bool wraparound)
{
   char text[64];
   (void)idx;
   (void)wraparound;
   if (setting && input_entry_target(setting->index_offset, text, sizeof(text)))
      menu_setting_entry_target_pick(setting->index_offset, 0);
   return 0;
}

/* What a row shows: what that number is now, as the configuration
 * writes it - kept by the input, and changed by more than this row */
static size_t setting_entry_text_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   size_t n = input_entry_spec(setting->index_offset, s, len);
   if (!n && len)
      s[0] = '\0';
   return n;
}

static size_t setting_macro_text_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   size_t n = input_macro_spec(setting->index_offset, s, len);
   if (!n && len)
      s[0] = '\0';
   return n;
}

uint32_t menu_setting_entries_refresh(void)
{
   uint32_t present = 0;
   unsigned i;
   bool entries = input_entries_count() != 0;
   bool macros  = input_macros_count() != 0;
   for (i = 0; i < INPUT_ENTRY_ROWS; i++)
   {
      if (entries && input_entry_spec(i + 1,
               menu_entry_text[i], sizeof(menu_entry_text[i])))
         present |= (uint32_t)1 << i;
      else
         menu_entry_text[i][0] = '\0';
      if (macros && input_macro_spec(i + 1,
               menu_macro_text[i], sizeof(menu_macro_text[i])))
         present |= (uint32_t)1 << (i + INPUT_ENTRY_ROWS);
      else
         menu_macro_text[i][0] = '\0';
   }
   return present;
}

static VIDEO_NOINLINE void setting_allow_input(rarch_setting_t *setting)
{
   setting_actions_t actions = *setting->actions;
   actions.ok  = setting_generic_action_ok_linefeed;
   actions.sel = setting_generic_action_ok_linefeed;
   if (setting->type == ST_STRING)
      actions.start = setting_string_action_start_generic;
   setting->actions = settings_actions_intern(&actions);
}

static VIDEO_NOINLINE bool SETTINGS_LIST_APPEND_internal(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info)
{
   unsigned reserved              = list_info->reserved;
   unsigned new_size              = (list_info->size + reserved) * 2;
   rarch_setting_t *list_settings;
   /* Row names may already point into the tail of this allocation. */
   if (list_info->label_bytes)
      return false;
   list_settings = (rarch_setting_t*)realloc(*list,
         sizeof(rarch_setting_t) * new_size);

   if (!list_settings)
      return false;
   if (reserved)
      memmove(list_settings + new_size - reserved,
            list_settings + list_info->size, reserved * sizeof(*list_settings));
   list_info->size                = new_size - reserved;
   *list                          = list_settings;

   return true;
}

static int setting_bind_action_ok(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!menu_input_key_bind_set_mode(MENU_INPUT_BINDS_CTL_BIND_SINGLE, setting))
      return -1;
   return 0;
}

static int setting_int_action_right_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   {
      int v = (int)(setting_int_get(setting) + setting->data.number.step);

      if (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
      {
         float max = setting->aux.range.max;
         if (v > max)
         {
            settings_t *settings = config_get_ptr();
            float          min   = setting->aux.range.min;

            if (settings
                  && settings->bools.menu_navigation_wraparound_enable)
               v = (int)min;
            else
               v = (int)max;
         }
      }
      setting_int_set(setting, v);
   }

   return 0;
}

/* Directional selection is idempotent under key repeat. */
static int setting_hotkey_direct(rarch_setting_t *setting, bool direct)
{
   unsigned id = setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
   settings_t *settings = config_get_ptr();
   uint8_t *mask = settings->uints.input_hotkey_direct;
   if (id < RARCH_FIRST_META_KEY || id >= RARCH_BIND_LIST_END
         || id == RARCH_ENABLE_HOTKEY || id == RARCH_GAME_FOCUS_TOGGLE
         || !!BIT_GET(mask, id) == direct)
      return 0;
   if (direct)
      BIT_SET(mask, id);
   else
      BIT_CLEAR(mask, id);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_bind_left(rarch_setting_t *setting, size_t idx, bool wrap)
{
   return setting_hotkey_direct(setting, false);
}

static int setting_bind_right(rarch_setting_t *setting, size_t idx, bool wrap)
{
   return setting_hotkey_direct(setting, true);
}

static int setting_bind_action_start(rarch_setting_t *setting)
{
   unsigned bind_type;
   struct retro_keybind *keybind         = NULL;
   const struct retro_keybind_def *def   = NULL;

   if (!setting)
      return -1;

   /* the setting says whose bind and which; where it is kept is asked */
   bind_type        = setting->detail.bind_type;
   if (!(keybind = input_config_bind_edit(setting->index_offset,
               bind_type - MENU_SETTINGS_BIND_BEGIN)))
      return -1;

   keybind->joykey  = NO_BTN;
   keybind->joyaxis = AXIS_NONE;
   /* a hotkey's: the controllers' own go with it */
   if (bind_type - MENU_SETTINGS_BIND_BEGIN >= RARCH_FIRST_META_KEY)
   {
      input_config_plays_as_clear_hotkey(
            bind_type - MENU_SETTINGS_BIND_BEGIN);
      config_get_ptr()->flags |= SETTINGS_FLG_MODIFIED;
   }

   /* Clear old mapping bit */
   input_keyboard_mapping_bits(0, RETRO_KEYBIND_KEY(keybind));

   def              = input_config_bind_def(setting->index_offset,
         bind_type - MENU_SETTINGS_BIND_BEGIN);

   RETRO_KEYBIND_SET_KEY(keybind, RETRO_KEYBIND_DEF_KEY(def));
   RETRO_KEYBIND_SET_MBUTTON(keybind, def->mbutton);

   /* Store new mapping bit */
   input_keyboard_mapping_bits(1, RETRO_KEYBIND_KEY(keybind));

   return 0;
}

/* No key, mouse button or controller input bound, a hotkey's
 * controllers' own included. */
int menu_setting_bind_clear(rarch_setting_t *setting)
{
   unsigned id;
   struct retro_keybind *keybind;

   if (!setting || setting->type != ST_BIND)
      return -1;
   id = setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
   if (!(keybind = input_config_bind_edit(setting->index_offset, id)))
      return -1;
   input_keyboard_mapping_bits(0, RETRO_KEYBIND_KEY(keybind));
   RETRO_KEYBIND_SET_KEY(keybind, RETROK_UNKNOWN);
   RETRO_KEYBIND_SET_MBUTTON(keybind, NO_BTN);
   keybind->joykey  = NO_BTN;
   keybind->joyaxis = AXIS_NONE;
   if (id >= RARCH_FIRST_META_KEY)
      input_config_plays_as_clear_hotkey(id);
   config_get_ptr()->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

/* Match snprintf's full length return even when the display buffer
 * truncates the number. Unsigned subtraction also handles INT_MIN. */
static VIDEO_NOINLINE size_t setting_format_uint(char *s, size_t len,
      unsigned magnitude)
{
   char digits[sizeof(unsigned) * 3 + 1];
   char *end = digits + sizeof(digits);
   char *p = end;
   size_t size;
   do
   {
      *--p = (char)('0' + magnitude % 10);
      magnitude /= 10;
   } while (magnitude);
   size = (size_t)(end - p);
   if (len)
   {
      size_t n = size < len ? size : len - 1;
      while (n--)
         *s++ = *p++;
      *s = '\0';
   }
   return size;
}

/* Keep the full formatted length even if the number alone fills s. */
static VIDEO_NOINLINE size_t setting_format_unit(char *s, size_t len,
      unsigned value, const char *unit, bool space)
{
   size_t n = setting_format_uint(s, len, value);
   if (space)
   {
      if (n + 1 < len)
         s[n] = ' ';
      n++;
   }
   while (*unit)
   {
      if (n + 1 < len)
         s[n] = *unit;
      n++;
      unit++;
   }
   if (n < len)
      s[n] = '\0';
   else if (len)
      s[len - 1] = '\0';
   return n;
}

/* A prefix may already have truncated the output. Count the suffix
 * without advancing the pointer beyond the buffer in that case. */
static INLINE size_t setting_append_unit(char *s, size_t len,
      size_t n, unsigned value, const char *unit)
{
   if (n >= len)
      return n + setting_format_unit(NULL, 0, value, unit, false);
   return n + setting_format_unit(s + n, len - n, value, unit, false);
}

static VIDEO_NOINLINE size_t setting_format_int(char *s, size_t len, int value)
{
   if (value >= 0)
      return setting_format_uint(s, len, (unsigned)value);
   if (len)
   {
      *s++ = len > 1 ? '-' : '\0';
      len--;
   }
   return 1 + setting_format_uint(s, len, 0u - (unsigned)value);
}

static size_t setting_get_string_representation_hex_and_uint(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned value, i;
   size_t n;
   if (!setting)
      return 0;
   value = *setting->value.target.unsigned_integer;
   n = setting_format_uint(s, len, value);
   /* Eight uppercase digits, including leading zeroes, then ')'. */
   if (len <= n + 11)
      return snprintf(s, len, "%u (%08X)", value, value);
   memcpy(s + n, " (00000000)", sizeof(" (00000000)"));
   n += 2;
   for (i = 8; value && i; i--, value >>= 4)
      s[n + i - 1] = "0123456789ABCDEF"[value & 15];
   return n + 9;
}

/* Show the request passed to the driver when it exceeds the configured
 * value. The device may negotiate a different latency. */
unsigned menu_setting_latency_request(enum msg_hash_enums id, unsigned value)
{
   unsigned request = runloop_state_get_ptr()->audio_latency;
   /* Microphones share the core request, but only output has a floor. */
   if (id == MENU_ENUM_LABEL_AUDIO_LATENCY)
   {
      unsigned minimum = config_get_ptr()->uints.audio_latency_floor;
      request = MAX(request, MAX(1u, minimum));
   }
   return MAX(value, request);
}

static size_t setting_get_string_representation_audio_latency(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned value, request;
   if (!setting)
      return 0;
   value   = setting_uint_get(setting);
   request = menu_setting_latency_request((enum msg_hash_enums)setting->enum_idx, value);
   if (request > value)
      return snprintf(s, len, "%u -> %u", value, request);
   return setting_format_uint(s, len, value);
}

static size_t setting_get_string_representation_uint(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return setting_format_uint(s, len, setting_uint_get(setting));
   return 0;
}

#if defined(HAVE_NETWORKING)
static size_t setting_get_string_representation_color_rgb(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, "#%06X",
         *setting->value.target.unsigned_integer & 0xFFFFFF);
   return 0;
}
#endif

#ifdef HAVE_MENU
static size_t setting_get_string_representation_menu_icon_resolution(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned value = *setting->value.target.unsigned_integer;
   if (!value || value > 3)
      return setting_copy_message(MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   return snprintf(s, len, "%u px", 32u << value);
}

static size_t setting_get_string_representation_menu_changed_setting_source(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   switch (*setting->value.target.integer)
   {
      case MENU_CHANGED_SETTING_SOURCE_CONFIG:
         return setting_copy_message(
               MENU_ENUM_LABEL_VALUE_MENU_CHANGED_SETTING_SOURCE_CONFIG, s, len);
      case MENU_CHANGED_SETTING_SOURCE_DEFAULT:
         return setting_copy_message(
               MENU_ENUM_LABEL_VALUE_MENU_CHANGED_SETTING_SOURCE_DEFAULT, s, len);
      default:
         return setting_format_int(s, len, *setting->value.target.integer);
   }
}

static size_t setting_get_string_representation_menu_changed_setting_color(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned color;

   if (!setting)
      return 0;

   color = *setting->value.target.unsigned_integer;
   if (color == MENU_CHANGED_SETTING_COLOR_OFF)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   if (color >= MENU_CHANGED_SETTING_COLOR_AUTO)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);

   return snprintf(s, len, "#%06X", color & 0xFFFFFFu);
}
#endif

static size_t setting_get_string_representation_size_in_mb(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, "%" PRI_SIZET,
            (*setting->value.target.sizet) / (1024 * 1024));
   return 0;
}

#ifdef HAVE_CHEATS
static size_t setting_get_string_representation_uint_as_enum(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return strlcpy(s,
            msg_hash_to_str((enum msg_hash_enums)(
               setting->index_offset+(
                  *setting->value.target.unsigned_integer))), len);
   return 0;
}
#endif

static float recalc_step_based_on_length_of_action(rarch_setting_t *setting)
{
   float                     step = setting->data.number.step;
   struct menu_state *menu_st     = menu_state_get_ptr();
   retro_time_t action_press_time = menu_st->action_press_time;
   if      (action_press_time  > _21_SECONDS)
      return step * 1000000.0f;
   else if (action_press_time  > _18_SECONDS)
      return step * 100000.0f;
   else if (action_press_time  > _15_SECONDS)
      return step * 10000.0f;
   else if (action_press_time  > _12_SECONDS)
      return step * 1000.0f;
   else if (action_press_time  > _9_SECONDS)
      return step * 100.0f;
   else if (action_press_time  > _6_SECONDS)
      return step * 10.0f;
   else if (action_press_time  > _3_SECONDS)
      return step * 5.0f;
   return step;
}

static int setting_uint_action_left_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   bool                 overflowed = false;
   float                step       = 0.0f;

   if (!setting)
      return -1;

   step = recalc_step_based_on_length_of_action(setting);

   {
      unsigned v = setting_uint_get(setting);

      if (step > v)
         overflowed = true;
      else
         v = (unsigned)(v - step);

      if (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
      {
         float min = setting->aux.range.min;
         if (overflowed || v < min)
         {
            settings_t *settings = config_get_ptr();

            if (settings &&
                settings->bools.menu_navigation_wraparound_enable)
            {
               float max = setting->aux.range.max;
               v = (unsigned)max;
            }
            else
               v = (unsigned)min;
         }
      }
      setting_uint_set(setting, v);
   }

   return 0;
}

static int setting_uint_action_right_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   float                step = 0.0f;

   if (!setting)
      return -1;

   step = recalc_step_based_on_length_of_action(setting);

   {
      unsigned v = (unsigned)(setting_uint_get(setting) + step);

      if (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
      {
         float max = setting->aux.range.max;
         if (v > max)
         {
            settings_t *settings = config_get_ptr();
            float           min  = setting->aux.range.min;

            if (settings
                  && settings->bools.menu_navigation_wraparound_enable)
               v = (unsigned)min;
            else
               v = (unsigned)max;
         }
      }
      setting_uint_set(setting, v);
   }

   return 0;
}

#ifdef HAVE_MENU
static int setting_uint_action_right_menu_changed_setting_color(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t *settings;
   unsigned value;

   (void)idx;
   (void)wraparound;

   if (!setting)
      return -1;

   value = setting_uint_get(setting);
   if (value == MENU_CHANGED_SETTING_COLOR_AUTO)
   {
      setting_uint_set(setting, MENU_CHANGED_SETTING_COLOR_OFF);
      return 0;
   }

   if (value == MENU_CHANGED_SETTING_COLOR_OFF)
   {
      settings = config_get_ptr();
      if (settings && settings->bools.menu_navigation_wraparound_enable)
         setting_uint_set(setting, (unsigned)setting->aux.range.min);
      return 0;
   }

   return setting_uint_action_right_default(setting, idx, wraparound);
}
#endif

static void setting_streaming_mode_adjust(rarch_setting_t *setting, bool forward)
{
   settings_t *settings = config_get_ptr();
   unsigned value, i;
   if (!setting || !settings || !recording_driver_can_stream(settings->arrays.record_driver))
      return;
   value = setting_uint_get(setting);
   if (value > STREAMING_MODE_CUSTOM)
      value = forward ? STREAMING_MODE_TWITCH : STREAMING_MODE_CUSTOM;
   /* A bounded walk of enum choices, never a wait for a backend. */
   for (i = 0; i <= STREAMING_MODE_CUSTOM; i++)
   {
      if (recording_driver_streaming_mode_supported(settings->arrays.record_driver, value))
      {
         if (value != setting_uint_get(setting))
            setting_uint_set(setting, value);
         return;
      }
      if (forward)
         value = value == STREAMING_MODE_CUSTOM ? STREAMING_MODE_TWITCH : value + 1;
      else
         value = value ? value - 1 : STREAMING_MODE_CUSTOM;
   }
}

static int setting_uint_action_left_streaming_mode(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int result = setting_uint_action_left_default(setting, idx, wraparound);
   setting_streaming_mode_adjust(setting, false);
   return result;
}

static int setting_uint_action_right_streaming_mode(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int result = setting_uint_action_right_default(setting, idx, wraparound);
   setting_streaming_mode_adjust(setting, true);
   return result;
}

static int setting_bool_action_right_with_refresh(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (*setting->value.target.boolean)
      *setting->value.target.boolean = false;
   else
      *setting->value.target.boolean = true;
   if (setting->actions->change)
      setting->actions->change(setting);
   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_uint_action_right_with_refresh(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int retval                 = setting_uint_action_right_default(setting, idx, wraparound);
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return retval;
}

int setting_bool_action_left_with_refresh(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (*setting->value.target.boolean)
      *setting->value.target.boolean = false;
   else
      *setting->value.target.boolean = true;
   if (setting->actions->change)
      setting->actions->change(setting);
   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

int setting_uint_action_left_with_refresh(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   int retval                 = setting_uint_action_left_default(
         setting, idx, wraparound);
   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return retval;
}

/* Intern only the completed set. Numeric rows keep their own OK action. */
static VIDEO_NOINLINE void setting_bool_refresh_actions(rarch_setting_t *setting)
{
   setting_actions_t actions = *setting->actions;
   actions.ok    = setting_bool_action_left_with_refresh;
   actions.left  = setting_bool_action_left_with_refresh;
   actions.right = setting_bool_action_right_with_refresh;
   setting->actions = settings_actions_intern(&actions);
}

#if defined(HAVE_CHEATS) || defined(HAVE_LANGEXTRA) || (defined(HAVE_CHEEVOS) && defined(HAVE_GFX_WIDGETS))
static VIDEO_NOINLINE void setting_uint_refresh_actions(rarch_setting_t *setting,
      action_ok_handler_t ok, get_string_representation_t repr)
{
   setting_direction_actions(setting, setting_uint_action_left_with_refresh,
         setting_uint_action_right_with_refresh, ok, repr);
}
#endif

static int setting_size_action_left_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   bool                 overflowed = false;
   float                step       = 0.0f;

   if (!setting)
      return -1;

   step       = recalc_step_based_on_length_of_action(setting);

   if (!(overflowed = step > *setting->value.target.sizet))
      *setting->value.target.sizet = *setting->value.target.sizet - step;

   if (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
   {
      float min = setting->aux.range.min;
      if (overflowed || *setting->value.target.sizet < min)
      {
         settings_t *settings = config_get_ptr();
         float           max  = setting->aux.range.max;

         if (settings && settings->bools.menu_navigation_wraparound_enable)
            *setting->value.target.sizet = max;
         else
            *setting->value.target.sizet = min;
      }
   }

   return 0;
}

static int setting_size_action_right_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   float                step = 0.0f;

   if (!setting)
      return -1;

   step = recalc_step_based_on_length_of_action(setting);

   *setting->value.target.sizet =
      *setting->value.target.sizet + step;

   if (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
   {
      float max = setting->aux.range.max;
      if (*setting->value.target.sizet > max)
      {
         settings_t *settings = config_get_ptr();
         float           min  = setting->aux.range.min;

         if (settings && settings->bools.menu_navigation_wraparound_enable)
            *setting->value.target.sizet = min;
         else
            *setting->value.target.sizet = max;
      }
   }

   return 0;
}

static int setting_generic_action_ok_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   if (setting->cmd_trigger_idx != CMD_EVENT_NONE)
      setting->flags |= SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED;

   return 0;
}

unsigned menu_setting_changes(void)
{
   return setting_changes;
}

void setting_generic_handle_change(rarch_setting_t *setting)
{
   settings_t *settings  = config_get_ptr();
   setting_changes++;
   settings->flags      |= SETTINGS_FLG_MODIFIED;

   if (setting->actions->change)
      setting->actions->change(setting);

   if (       setting->cmd_trigger_idx
         && !(setting->flags & SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED))
      command_event((enum event_command)setting->cmd_trigger_idx, NULL);
}

/* The peak setting, with the display's own value beside it where its
 * context learned one (a sink's EDID, a compositor's description). */
static size_t setting_get_string_representation_video_hdr_max_nits(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned display;
   size_t _len;
   if (!setting)
      return 0;
   _len = snprintf(s, len, "%.0f", *setting->value.target.fraction);
   if ((display = video_driver_get_display_peak_nits()) && _len < len)
      _len += snprintf(s + _len, len - _len, " (display: %u)", display);
   return _len;
}

static size_t setting_get_string_representation_int_gpu_index(
      rarch_setting_t *setting,
      char *s, size_t len)
{
   const char *name;
   int index;
   if (!setting)
      return 0;
   index = *setting->value.target.integer;
   name = video_driver_gpu_device_name(video_context_driver_get_api(), index);
   if (name && *name)
   {
      size_t n = setting_format_unit(s, len, (unsigned)index, " - ", false);
      return n + (n < len ? strlcpy(s + n, name, len - n) : strlen(name));
   }
   return setting_format_int(s, len, index);
}

static size_t setting_get_string_representation_int(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_format_int(s, len, setting_int_get(setting));
   return 0;
}

bool menu_setting_plain_integer(const rarch_setting_t *setting)
{
   if (setting->free_flags & (SD_FREE_FLAG_PACKED_HI | SD_FREE_FLAG_PACKED_LO))
      return false;
   return setting->actions->repr == (setting->type == ST_UINT
         ? setting_get_string_representation_uint
         : setting_get_string_representation_int);
}

static int setting_fraction_action_left_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   *setting->value.target.fraction =
      *setting->value.target.fraction - setting->data.number.step;

   if (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
   {
      float min       = setting->aux.range.min;
      float half_step = setting->data.number.step * 0.5f;
      if (*setting->value.target.fraction < min - half_step)
      {
         settings_t *settings = config_get_ptr();
         float           max  = setting->aux.range.max;

         if (settings && settings->bools.menu_navigation_wraparound_enable)
            *setting->value.target.fraction = max;
         else
            *setting->value.target.fraction = min;
      }
      /* Within half a step of the minimum is the minimum: the steps
       * that led here were each a float subtraction, and what lands
       * a few ulps under 0 prints as -0.000 and is stored as such. */
      else if (*setting->value.target.fraction < min + half_step)
         *setting->value.target.fraction = min;
   }

   return 0;
}

static int setting_fraction_action_right_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   *setting->value.target.fraction =
      *setting->value.target.fraction + setting->data.number.step;

   if (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
   {
      float max       = setting->aux.range.max;
      float half_step = setting->data.number.step * 0.5f;
      if (*setting->value.target.fraction > max + half_step)
      {
         settings_t *settings = config_get_ptr();
         float          min   = setting->aux.range.min;

         if (settings && settings->bools.menu_navigation_wraparound_enable)
            *setting->value.target.fraction = min;
         else
            *setting->value.target.fraction = max;
      }
      /* The mirror of the left action: within half a step of the
       * maximum is the maximum. */
      else if (*setting->value.target.fraction > max - half_step)
         *setting->value.target.fraction = max;
   }

   return 0;
}

/**
 * setting_reset_setting:
 * @setting            : pointer to setting
 *
 * Reset a setting's value to its defaults.
 **/
static void setting_reset_setting_internal(rarch_setting_t* setting, bool notify)
{
   if (!setting)
      return;

   switch (setting->type)
   {
      case ST_BOOL:
         *setting->value.target.boolean          = setting->data.number.initial.boolean;
         break;
      case ST_INT:
         setting_int_set(setting, setting->data.number.initial.integer);
         break;
      case ST_UINT:
         setting_uint_set(setting,
               setting->data.number.initial.unsigned_integer);
         break;
      case ST_SIZE:
         *setting->value.target.sizet            = setting->data.number.initial.sizet;
         break;
      case ST_FLOAT:
         *setting->value.target.fraction         = setting->data.number.initial.fraction;
         break;
      case ST_BIND:
         input_config_bind_from_def(
               input_config_bind_edit(setting->index_offset,
                  setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN),
               setting->data.keybind);
         break;
      case ST_STRING:
      case ST_STRING_OPTIONS:
      case ST_PATH:
      case ST_DIR:
         if (setting->data.string)
         {
            if (setting->type == ST_STRING)
            {
               if (setting->value.target.string)
                  strlcpy(setting->value.target.string,
                        setting->data.string,
                        setting->size);
               if (notify && setting->actions->change)
                  setting->actions->change(setting);
            }
            else
               fill_pathname_expand_special(setting->value.target.string,
                     setting->data.string, setting->size);
         }
         break;
      default:
         break;
   }

   if (notify && setting->actions->change)
      setting->actions->change(setting);
}

static void setting_reset_setting(rarch_setting_t *setting)
{
   setting_reset_setting_internal(setting, true);
}

static int setting_video_layout_start(rarch_setting_t *setting);

bool menu_setting_reset_to_default(rarch_setting_t *setting)
{
   if (!setting || !setting->actions)
      return false;
   if (     setting->type == ST_BIND
         || setting->actions->start == setting_video_layout_start)
   {
      if (!setting->actions->start || setting->actions->start(setting) != 0)
         return false;
      setting_generic_handle_change(setting);
      return true;
   }
   switch (setting->type)
   {
      case ST_BOOL:
      case ST_INT:
      case ST_UINT:
      case ST_SIZE:
      case ST_FLOAT:
         break;
      case ST_STRING:
      case ST_STRING_OPTIONS:
      case ST_PATH:
      case ST_DIR:
         if (!setting->value.target.string || !setting->data.string)
            return false;
         break;
      default:
         return false;
   }
   setting_reset_setting_internal(setting, false);
   setting_generic_handle_change(setting);
   return true;
}

static int setting_generic_action_start_default(rarch_setting_t *setting)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (!setting)
      return -1;
   setting_reset_setting(setting);
   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

bool menu_setting_start_resets(const rarch_setting_t *setting)
{
   return setting && setting->actions
         && (  setting->actions->start == setting_generic_action_start_default
            || setting->actions->start == setting_video_layout_start);
}

static size_t setting_get_string_representation_default(rarch_setting_t *setting,
      char *s, size_t len)
{
   s[0] = '\0';
   return 0;
}

/**
 * setting_get_string_representation_st_bool:
 * @setting            : pointer to setting
 * @s                  : string for the type to be represented on-screen as
 *                       a label.
 * @len                : size of @s
 *
 * Set a settings' label value. The setting is of type ST_BOOL.
 **/
static size_t setting_get_string_representation_st_bool(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return strlcpy(s, *setting->value.target.boolean
            ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)
            : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF),
            len);
   return 0;
}

/**
 * menu_setting_float_repr:
 * @setting            : pointer to setting
 * @s                  : string for the type to be represented on-screen as
 *                       a label.
 * @len                : size of @s
 *
 * Set a settings' label value. The setting is of type ST_FLOAT.
 **/
size_t menu_setting_float_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, setting_float_format(setting),
            *setting->value.target.fraction);
   return 0;
}

static size_t setting_get_string_representation_st_path(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
   {
      const char *path = setting->value.target.string;
      if (setting->enum_idx == MENU_ENUM_LABEL_MENU_WALLPAPER)
         return strlcpy(s, string_is_empty(path)
               ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DIRECTORY_NONE)
               : path_basename(path), len);
      if ((setting->type == ST_DIR) && (config_get_ptr()->bools.menu_show_full_paths))
         return strlcpy(s, path, len);
#if TARGET_OS_IPHONE
      return fill_pathname_abbreviate_special(s,
            path_basename(path), len);
#else
      return fill_pathname(s, path_basename(path),
            "", len);
#endif
   }
   return 0;
}

size_t menu_setting_string_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting && setting->value.target.string)
      return strlcpy(s, setting->value.target.string, len);
   return 0;
}

/* Resolve the physical control, independent of the action being edited.
 * Match the signed half-axis exactly: profiles can invert either stick. */
static unsigned menu_setting_axis_symbol(unsigned pad, uint32_t axis)
{
   unsigned id, found = 0;
   if (pad >= MAX_USERS)
      return MENU_SYMBOL_AXIS_GENERIC;
   for (id = RETRO_DEVICE_ID_JOYPAD_L2; id < RARCH_ANALOG_BIND_LIST_END; id++)
   {
      const struct retro_keybind *profile;
      if (id == RETRO_DEVICE_ID_JOYPAD_L3 || id == RETRO_DEVICE_ID_JOYPAD_R3)
         continue;
      profile = input_autoconf_bind(pad, id);
      if (profile->joykey != NO_BTN || profile->joyaxis != axis)
         continue;
      if (found)
         return MENU_SYMBOL_AXIS_GENERIC;
      if (id == RETRO_DEVICE_ID_JOYPAD_L2)
         found = MENU_SYMBOL_AXIS_L2;
      else if (id == RETRO_DEVICE_ID_JOYPAD_R2)
         found = MENU_SYMBOL_AXIS_R2;
      else
         found = MENU_SYMBOL_AXIS_L_RIGHT + id - RARCH_ANALOG_LEFT_X_PLUS;
   }
   return found ? found : MENU_SYMBOL_AXIS_GENERIC;
}

static size_t menu_setting_bind_repr(rarch_setting_t *setting,
      char *s, size_t len, uint32_t *key)
{
   size_t _len;
   struct retro_keybind rest;
   unsigned index_offset                 = 0;
   unsigned id                           = 0;
   const struct retro_keybind* keybind   = NULL;
   const struct retro_keybind* auto_bind = NULL;
   settings_t *settings                  = config_get_ptr();

   if (!setting)
      return 0;
   index_offset = setting->index_offset;
   id           = setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
   keybind      = input_config_bind(index_offset, id);
   if (key)
   {
      unsigned mouse = 0;
      unsigned symbol = menu_bind_key_symbol(RETRO_KEYBIND_KEY(keybind));
      switch (RETRO_KEYBIND_MBUTTON(keybind))
      {
         case RETRO_DEVICE_ID_MOUSE_LEFT:     mouse = MENU_SYMBOL_MOUSE_1;     break;
         case RETRO_DEVICE_ID_MOUSE_RIGHT:    mouse = MENU_SYMBOL_MOUSE_1 + 1; break;
         case RETRO_DEVICE_ID_MOUSE_MIDDLE:   mouse = MENU_SYMBOL_MOUSE_1 + 2; break;
         case RETRO_DEVICE_ID_MOUSE_BUTTON_4: mouse = MENU_SYMBOL_MOUSE_1 + 3; break;
         case RETRO_DEVICE_ID_MOUSE_BUTTON_5: mouse = MENU_SYMBOL_MOUSE_5;     break;
      }
      *key = (uint16_t)((mouse << 8) | symbol);
      if (*key)
      {
         rest = *keybind;
         if (symbol)
            RETRO_KEYBIND_SET_KEY(&rest, RETROK_UNKNOWN);
         if (mouse)
            RETRO_KEYBIND_SET_MBUTTON(&rest, RETRO_KEYBIND_MBUTTON_NONE);
         keybind = &rest;
      }
   }
   auto_bind    = (const struct retro_keybind*)
      input_config_get_bind_auto(index_offset, id);
   if (key && keybind->joykey == NO_BTN)
   {
      /* Mirror the button-before-axis precedence of the text formatter. */
      const struct retro_keybind *source = keybind->joyaxis != AXIS_NONE
            ? keybind : auto_bind;
      if (source && source->joykey == NO_BTN && source->joyaxis != AXIS_NONE)
         *key |= menu_setting_axis_symbol(settings->uints.input_joypad_index[index_offset],
               source->joyaxis) << 16;
   }
   _len         = input_config_get_bind_string(settings, s, keybind,
         auto_bind, input_config_bind_names(index_offset, id),
         input_autoconf_bind_names(index_offset, id), true, len);
   if (key && *key && string_is_equal(s, RARCH_NO_BIND))
   {
      *s = '\0';
      _len = 0;
   }
   if (id >= RARCH_FIRST_META_KEY && id < RARCH_BIND_LIST_END
         && BIT_GET(settings->uints.input_hotkey_direct, id) && _len < len)
      _len += snprintf(s + _len, len - _len, " [%s]",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ALWAYS));
   /* a hotkey's, then the controllers' own */
   if (id >= RARCH_FIRST_META_KEY && _len < len)
      _len     += input_config_plays_as_hotkey_string(id, s + _len,
            len - _len);
   return _len;
}

static size_t setting_get_string_representation_st_bind(rarch_setting_t *setting,
      char *s, size_t len)
{
   return menu_setting_bind_repr(setting, s, len, NULL);
}

/* Leave accessibility, search and nonstandard value callbacks textual. */
bool menu_setting_bind_draw(rarch_setting_t *setting, char *s, size_t len, uint32_t *key)
{
   if (setting->actions->repr != setting_get_string_representation_st_bind)
      return false;
   menu_setting_bind_repr(setting, s, len, key);
   return true;
}

static int setting_action_action_ok(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;
   if (setting->cmd_trigger_idx != CMD_EVENT_NONE)
      command_event((enum event_command)setting->cmd_trigger_idx, NULL);
   return 0;
}

static void setting_init_action(rarch_setting_t *row,
      const char *name, const char *description)
{
   static const setting_actions_t actions = {
      setting_action_action_ok, NULL, setting_action_action_ok,
      NULL, NULL, NULL, NULL,
      setting_get_string_representation_default
   };
   memset(row, 0, sizeof(*row));
   row->type              = ST_ACTION;
   row->name              = name;
   row->short_description = description;
   row->actions           = &actions;
}

static void general_write_handler(rarch_setting_t *setting);
static void general_read_handler(rarch_setting_t *setting);

/* Descriptor rows share the default handlers. Only custom rows need
 * a separate entry in the callback pool. */
static VIDEO_NOINLINE const setting_actions_t *setting_default_actions(
      const setting_actions_t *defaults,
      change_handler_t change, change_handler_t read)
{
   setting_actions_t actions;
   if (change == defaults->change && read == defaults->read)
      return defaults;
   actions        = *defaults;
   actions.change = change;
   actions.read   = read;
   return settings_actions_intern(&actions);
}

/* Keep in setting_float_format_id order. Fixed-width literals need
 * no pointer relocations or registration when a list opens. */
const char setting_float_formats[SETTING_FMT_COUNT][9] = {
   "", "%.0f", "%.1f", "%.2f", "%.3f", "%.1fx", "%.2fx",
   "%.3f Hz", "%.1f m", "%.0f deg", "%.1f%%"
};

static void setting_init_float(rarch_setting_t *row, const char *name,
      const char *short_description, float *target, float default_value,
      uint16_t format,
      change_handler_t change_handler, change_handler_t read_handler,
      bool dont_use_enum_idx)
{
   static const setting_actions_t defaults = {
      setting_generic_action_ok_default,
      setting_generic_action_start_default,
      setting_generic_action_ok_default,
      setting_fraction_action_left_default,
      setting_fraction_action_right_default,
      general_write_handler, general_read_handler,
      menu_setting_float_repr
   };

   memset(row, 0, sizeof(*row));

   row->type                            = ST_FLOAT;
   row->size                            = sizeof(float);

   row->name                            = name;
   row->short_description               = short_description;

   row->detail.format                   = format;

   row->value.target.fraction           = target;
   row->data.number.initial.fraction          = default_value;

   if (dont_use_enum_idx)
      row->flags = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;

   row->actions = setting_default_actions(&defaults, change_handler, read_handler);
}

static void setting_init_uint(rarch_setting_t *row, const char *name,
      const char *short_description, unsigned int *target,
      unsigned int default_value,
      change_handler_t change_handler, change_handler_t read_handler,
      bool dont_use_enum_idx)
{
   static const setting_actions_t defaults = {
      setting_generic_action_ok_default,
      setting_generic_action_start_default,
      setting_generic_action_ok_default,
      setting_uint_action_left_default,
      setting_uint_action_right_default,
      general_write_handler, general_read_handler,
      setting_get_string_representation_uint
   };

   memset(row, 0, sizeof(*row));

   row->type                            = ST_UINT;
   row->size                            = sizeof(unsigned int);

   row->name                            = name;
   row->short_description               = short_description;

   row->value.target.unsigned_integer   = target;
   row->data.number.initial.unsigned_integer  = default_value;

   if (dont_use_enum_idx)
      row->flags = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;

   row->actions = setting_default_actions(&defaults, change_handler, read_handler);
}

static int setting_int_action_left_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   {
      int v = (int)(setting_int_get(setting) - setting->data.number.step);

      if (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
      {
         float min = setting->aux.range.min;
         if (v < min)
         {
            settings_t *settings = config_get_ptr();
            float           max  = setting->aux.range.max;

            if (   settings
                && settings->bools.menu_navigation_wraparound_enable)
               v = (int)max;
            else
               v = (int)min;
         }
      }
      setting_int_set(setting, v);
   }

   return 0;
}

static int setting_bool_action_ok_default(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   if (*setting->value.target.boolean)
      *setting->value.target.boolean = false;
   else
      *setting->value.target.boolean = true;
   if (setting->actions->change)
      setting->actions->change(setting);

   return 0;
}

static void setting_init_string_value(rarch_setting_t *row,
      enum setting_type type, const char *name, const char *short_description,
      char *target, unsigned size, const char *default_value)
{
   memset(row, 0, sizeof(*row));
   row->type                 = type;
   row->size                 = (uint16_t)size;
   row->name                 = name;
   row->short_description    = short_description;
   row->value.target.string  = target;
   row->data.string = default_value;
}

static void setting_init_string(rarch_setting_t *row, enum setting_type type,
      const char *name, const char *short_description, char *target,
      unsigned size, const char *default_value,
      change_handler_t change_handler, change_handler_t read_handler,
      bool dont_use_enum_idx)
{
   static const setting_actions_t string_actions = {
      NULL, setting_string_action_start_generic, NULL, NULL, NULL,
      general_write_handler, general_read_handler,
      menu_setting_string_repr
   };
   static const setting_actions_t path_actions = {
      NULL, setting_string_action_start_generic, NULL, NULL, NULL,
      general_write_handler, general_read_handler,
      setting_get_string_representation_st_path
   };
   static const setting_actions_t option_actions = {
      NULL, setting_generic_action_start_default, NULL, NULL, NULL,
      general_write_handler, general_read_handler,
      menu_setting_string_repr
   };
   const setting_actions_t *defaults = &string_actions;

   setting_init_string_value(row, type, name, short_description, target,
         size, default_value);

   /* Keep raw strings intact. Path formatting would strip the last
    * component of an address such as "192.168.1.76". */
   if (type == ST_PATH || type == ST_DIR)
   {
      row->browser_selection_type = type;
      defaults = &path_actions;
   }
   else if (type == ST_STRING_OPTIONS)
      defaults = &option_actions;

   if (dont_use_enum_idx)
      row->flags = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;
   row->actions = setting_default_actions(defaults, change_handler, read_handler);
}

static void setting_init_bool(rarch_setting_t *row, const char *name,
      const char *short_description, bool *target, bool default_value,
      change_handler_t change_handler, change_handler_t read_handler,
      bool dont_use_enum_idx)
{
   static const setting_actions_t defaults = {
      setting_bool_action_ok_default,
      setting_generic_action_start_default,
      setting_generic_action_ok_default,
      setting_bool_action_ok_default,
      setting_bool_action_ok_default,
      general_write_handler, general_read_handler,
      setting_get_string_representation_st_bool
   };

   memset(row, 0, sizeof(*row));

   row->type                            = ST_BOOL;
   row->size                            = sizeof(bool);

   row->name                            = name;
   row->short_description               = short_description;

   row->value.target.boolean            = target;
   row->data.number.initial.boolean           = default_value;

   if (dont_use_enum_idx)
      row->flags = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;

   row->actions = setting_default_actions(&defaults, change_handler, read_handler);
}

static void setting_init_int(rarch_setting_t *row, const char *name,
      const char *short_description, int *target,
      int default_value,
      change_handler_t change_handler, change_handler_t read_handler,
      bool dont_use_enum_idx)
{
   static const setting_actions_t defaults = {
      setting_generic_action_ok_default,
      setting_generic_action_start_default,
      setting_generic_action_ok_default,
      setting_int_action_left_default,
      setting_int_action_right_default,
      general_write_handler, general_read_handler,
      setting_get_string_representation_int
   };

   memset(row, 0, sizeof(*row));

   row->type                            = ST_INT;
   row->size                            = sizeof(int);

   row->name                            = name;
   row->short_description               = short_description;

   row->value.target.integer            = target;
   row->data.number.initial.integer           = default_value;

   if (dont_use_enum_idx)
      row->flags = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;

   row->actions = setting_default_actions(&defaults, change_handler, read_handler);
}

struct setting_labels
{
   const char *name;
   const char *description;
   unsigned flags;
};

/* Player bindings are released together by menu_setting_free().
 * The first name in each block owns it. Later rows borrow slices
 * until the next block, even if the settings array moves. */
struct bind_label_block
{
   char *next;
   size_t remaining;
   size_t block_size;
};

/* The list owns the initial storage. A longer translation or a core
 * description can still spill into a separately owned block. */
static void setting_label_pool_init(struct bind_label_block *pool,
      rarch_setting_t *list, const rarch_setting_info_t *info)
{
   pool->next       = info->label_bytes ? (char*)(list + info->size) : NULL;
   pool->remaining  = info->label_bytes;
   pool->block_size = 512;
}

/* Reserve writable name storage and copy the description if needed.
 * Only a new block sets the name ownership flag. A zero size borrows
 * a static translation instead of storing a second string. */
static VIDEO_NOINLINE char *setting_reserve_labels(
      struct setting_labels *labels, const char *description,
      size_t name_size, size_t desc_size, struct bind_label_block *pool)
{
   char *block = NULL;
   labels->flags = SD_FREE_FLAG_NAME;
   if (name_size <= SIZE_MAX - desc_size)
   {
      size_t bytes = name_size + desc_size;
      if (pool && bytes <= pool->remaining)
      {
         block            = pool->next;
         labels->flags     = 0;
      }
      else if (pool && bytes <= pool->block_size / 2)
      {
         block = (char*)malloc(pool->block_size);
         if (block)
            pool->remaining = pool->block_size;
      }

      if (block)
      {
         pool->next       = block + bytes;
         pool->remaining -= bytes;
      }
      else
         block = (char*)malloc(bytes);
   }

   if (!block)
   {
      /* Separate copies may still fit in a fragmented heap. */
      block = (char*)malloc(name_size);
      labels->name = block;
      labels->description = desc_size ? strdup(description) : description;
      if (desc_size)
         labels->flags |= SD_FREE_FLAG_SHORT;
      return block;
   }
   labels->name        = block;
   labels->description = description;
   if (desc_size)
   {
      memcpy(block + name_size, description, desc_size);
      labels->description = block + name_size;
   }
   return block;
}

struct screen_setting_labels
{
   struct bind_label_block block;
   char scratch[128];
   char *name;
   char *label;
   size_t name_size;
   size_t label_size;
};

static VIDEO_NOINLINE struct setting_labels setting_copy_labels(const char *name,
      const char *description, struct screen_setting_labels *screen)
{
   struct setting_labels labels;
   size_t size, desc_size;
   char *dst;
   if (screen && name == screen->name && description == screen->label)
   {
      size      = screen->name_size;
      desc_size = screen->label_size;
      if (name == screen->block.next && description == name + size)
      {
         /* Already formatted in the tail of a block owned by an earlier row. */
         labels.name        = name;
         labels.description = description;
         labels.flags       = 0;
         screen->block.next      += size + desc_size;
         screen->block.remaining -= size + desc_size;
         return labels;
      }
   }
   else
   {
      size      = strlen(name) + 1;
      desc_size = strlen(description) + 1;
   }
   dst = setting_reserve_labels(&labels, description, size, desc_size,
         screen ? &screen->block : NULL);
   if (dst && dst != name)
      memcpy(dst, name, size);
   return labels;
}

#if defined(HAVE_NETWORKING) || (defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED))
static VIDEO_NOINLINE void config_bool_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      bool *target,
      const char *name, const char *SHORT,
      bool default_value,
      enum msg_hash_enums off_enum_idx,
      enum msg_hash_enums on_enum_idx,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler,
      change_handler_t read_handler,
      uint32_t flags)
{
   struct setting_labels labels;
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   labels = setting_copy_labels(name, SHORT, list_info->screen_labels);
   setting_init_bool(&(*list)[list_info->index++],
         labels.name, labels.description,
         target, default_value,
         change_handler, read_handler, true);
   if (flags != SD_FLAG_NONE)
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, flags);
   SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
}
#endif

static VIDEO_NOINLINE void config_bool(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      bool *target,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      bool default_value,
      enum msg_hash_enums off_enum_idx,
      enum msg_hash_enums on_enum_idx,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler,
      change_handler_t read_handler,
      uint32_t flags)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_bool(&(*list)[list_info->index++],
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         target, default_value,
         change_handler, read_handler, false);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_CHECKBOX;
   if (flags != SD_FLAG_NONE)
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, flags);

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_int(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      int *target,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      int default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_int(&(*list)[list_info->index++],
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         target, default_value,
         change_handler, read_handler,
         false);

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
static VIDEO_NOINLINE void config_int_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      int *target,
      const char *name, const char *SHORT,
      int default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   struct setting_labels labels;
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   labels = setting_copy_labels(name, SHORT, list_info->screen_labels);
   setting_init_int(&(*list)[list_info->index++],
         labels.name, labels.description,
         target, default_value,
         change_handler, read_handler,
         true);
   SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
}
#endif

struct player_setting_labels
{
   struct bind_label_block *block;
   char number[16];
   size_t description_size;
};

static size_t setting_number_digits(char *digits, size_t size,
      unsigned number)
{
   char *out = digits;
   if (number >= 100)
      return snprintf(out, size, "%u", number);
   if (number >= 10)
      *out++ = '0' + number / 10;
   *out++ = '0' + number % 10;
   *out = '\0';
   return out - digits;
}

/* Internal config keys with a single %u and no other conversions. */
static VIDEO_NOINLINE size_t setting_numbered_key(char *key, size_t size,
      const char *format, const char *number)
{
   char *out = key;
   char *end = key + size - 1;
   while (out < end && *format && !(format[0] == '%' && format[1] == 'u'))
      *out++ = *format++;
   if (out < end && *format)
   {
      format += 2;
      while (out < end && *number)
         *out++ = *number++;
      while (out < end && *format)
         *out++ = *format++;
   }
   *out = '\0';
   return out - key;
}

/* Borrow static translations and pack generated keys and any truncated
 * descriptions into the same blocks as the player's bindings. */
static VIDEO_NOINLINE struct setting_labels player_setting_label(
      struct player_setting_labels *player, const char *format,
      const char *description)
{
   struct bind_label_block *block = player->block;
   struct setting_labels labels;
   char key[64];
   size_t size;
   char *dst;

   /* The index template borrows the unexpanded player key. */
   if (!block)
   {
      labels.name = format;
      labels.description = description;
      labels.flags = 0;
      return labels;
   }

   /* Format directly into an existing block when the longest key fits.
    * Only the first name owns the block. */
   if (!player->description_size && block->remaining >= sizeof(key))
   {
      size = setting_numbered_key(block->next, sizeof(key), format,
            player->number) + 1;
      labels.name        = block->next;
      labels.description = description;
      labels.flags       = 0;
      block->next       += size;
      block->remaining  -= size;
      return labels;
   }

   size = setting_numbered_key(key, sizeof(key), format, player->number) + 1;
   dst = setting_reserve_labels(&labels, description, size,
         player->description_size, block);
   if (dst)
      memcpy(dst, key, size);
   return labels;
}

static VIDEO_NOINLINE void config_uint_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      unsigned int *target,
      const char *name, const char *SHORT,
      unsigned int default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler,
      struct player_setting_labels *player)
{
   struct setting_labels labels;
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   labels = player ? player_setting_label(player, name, SHORT)
            : setting_copy_labels(name, SHORT, list_info->screen_labels);
   setting_init_uint(&(*list)[list_info->index++],
         labels.name, labels.description,
         target, default_value,
         change_handler, read_handler,
         true);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_SPINBOX;
   SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
}

static VIDEO_NOINLINE void config_uint(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      unsigned int *target,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      unsigned int default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_uint(&(*list)[list_info->index++],
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         target, default_value,
         change_handler, read_handler,
         false);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_SPINBOX;

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_float(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      float *target,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      float default_value, uint16_t format,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_float(&(*list)[list_info->index++],
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         target, default_value, format,
         change_handler, read_handler, false);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_FLOAT_SPINBOX;

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_path(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      char *s, size_t len,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      const char *default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_string(&(*list)[list_info->index++], ST_PATH,
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         s, (unsigned)len,
         default_value,
         change_handler, read_handler,
         false);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_FILE_SELECTOR;
   SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_EMPTY);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_dir(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      char *s, size_t len,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      const char *default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_string(&(*list)[list_info->index++], ST_DIR,
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         s, (unsigned)len,
         default_value,
         change_handler, read_handler,
         false);
   (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_DIRECTORY_SELECTOR;
   SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(
         list,
         list_info,
         SD_FLAG_ALLOW_EMPTY | SD_FLAG_PATH_DIR | SD_FLAG_BROWSER_ACTION);

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_string(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      char *s, size_t len,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      const char *default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_string(&(*list)[list_info->index++], ST_STRING,
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         s, (unsigned)len,
         default_value,
         change_handler, read_handler, false);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

static VIDEO_NOINLINE void config_string_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      char *s, size_t len,
      const char *label,
      const char* shortname,
      const char *default_value,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler,
      bool copy_labels,
      struct player_setting_labels *player)
{
   struct setting_labels labels;
   labels.name        = label;
   labels.description = shortname;
   labels.flags       = 0;
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   if (copy_labels)
      labels = player ? player_setting_label(player, label, shortname)
            : setting_copy_labels(label, shortname, list_info->screen_labels);
   setting_init_string(&(*list)[list_info->index++], ST_STRING,
         labels.name, labels.description,
         s, (unsigned)len,
         default_value,
         change_handler, read_handler, true);
   SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
}

static VIDEO_NOINLINE void config_string_options(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      char *s, size_t len,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      const char *default_value, const char *values,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      change_handler_t change_handler, change_handler_t read_handler,
      bool own_values)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_string(&(*list)[list_info->index++], ST_STRING_OPTIONS,
         msg_hash_to_str(name_enum_idx),
         msg_hash_to_str(SHORT_enum_idx),
         s, (unsigned)len,
         default_value,
         change_handler, read_handler, false);
   (*list)[list_info->index - 1].aux.values = values;
   (*list)[list_info->index - 1].ui_type    = ST_UI_TYPE_STRING_COMBOBOX;

   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
   if (own_values)
      SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, SD_FREE_FLAG_VALUES);
}

static VIDEO_NOINLINE void config_bind_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      uint32_t player_offset,
      const char *name, const char *SHORT,
      const struct retro_keybind_def *default_value,
      const char *prefix, size_t prefix_len, struct bind_label_block *block,
      size_t base_size, size_t desc_size)
{
   static const setting_actions_t actions = {
      setting_bind_action_ok,
      setting_bind_action_start,
      setting_bind_action_ok,
      setting_bind_left, setting_bind_right, NULL, NULL,
      setting_get_string_representation_st_bind
   };
   rarch_setting_t *row;
   struct setting_labels labels;
   labels.name        = name;
   labels.description = SHORT;
   labels.flags       = 0;
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   if (block)
   {
      size_t size = prefix_len + base_size;
      char *dst;
      if (size > NAME_MAX_LENGTH)
         size = NAME_MAX_LENGTH;
      dst = setting_reserve_labels(&labels, SHORT, size, desc_size, block);
      if (dst)
      {
         memcpy(dst, prefix, prefix_len);
         memcpy(dst + prefix_len, name, size - prefix_len);
         dst[size - 1] = '\0';
      }
   }
   /* The caller sets bind_type. The row identifies the player but
    * does not hold a pointer to the live binding. */
   row = &(*list)[list_info->index++];
   memset(row, 0, sizeof(*row));
   row->type                  = ST_BIND;
   row->name                  = labels.name;
   row->short_description     = labels.description;
   row->index_offset          = (uint16_t)player_offset;
   row->data.keybind = default_value;
   row->flags                 = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;
   row->free_flags            = labels.flags;
   row->actions               = &actions;
}

static VIDEO_NOINLINE void config_action_alt(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      const char *name, const char *SHORT,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group,
      struct player_setting_labels *player)
{
   rarch_setting_t *row;
   struct setting_labels labels;
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   labels = player ? player_setting_label(player, name, SHORT)
            : setting_copy_labels(name, SHORT, list_info->screen_labels);
   row = &(*list)[list_info->index++];
   setting_init_action(row, labels.name, labels.description);
   row->flags      = SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;
   row->free_flags = labels.flags;
}

static VIDEO_NOINLINE void config_action(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      enum msg_hash_enums name_enum_idx,
      enum msg_hash_enums SHORT_enum_idx,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   /* Capacity check lives here now instead of inlined at every
    * call site - the wrappers below are plain calls. */
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return;

   setting_init_action(&(*list)[list_info->index++],
         msg_hash_to_str(name_enum_idx), msg_hash_to_str(SHORT_enum_idx));
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, name_enum_idx);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, SHORT_enum_idx);
}

/* Group markers share the same callbacks and have no value target. */
static VIDEO_NOINLINE bool append_group_marker(rarch_setting_t **list,
      rarch_setting_info_t *list_info, enum setting_type type,
      const char *name, const char *parent_group)
{
   static const setting_actions_t actions = {
      NULL, NULL, NULL,
      NULL, NULL, NULL, NULL,
      setting_get_string_representation_default
   };
   rarch_setting_t *row;
   if (!SETTINGS_LIST_APPEND(list, list_info))
      return false;

   row = &(*list)[list_info->index++];
   memset(row, 0, sizeof(*row));
   row->type              = type;
   row->name              = name;
   row->short_description = name;
   row->actions           = &actions;
   if (     type == ST_GROUP
         && string_is_equal(parent_group, MENU_ENUM_LABEL_MAIN_MENU_STR))
      row->free_flags = SD_FREE_FLAG_MAIN_MENU_GROUP;
   return true;
}

static void START_GROUP(rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      const char *name, const char *parent_group)
{
   group_info->name = name;
   append_group_marker(list, list_info, ST_GROUP, name, parent_group);
}

static void end_group(rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      const char *parent_group)
{
   append_group_marker(list, list_info, ST_END_GROUP, NULL, parent_group);
}

#ifdef RETROARCH_VALIDATION_DUMPS
static bool start_sub_group(rarch_setting_t **list,
      rarch_setting_info_t *list_info, const char *name,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   if (!append_group_marker(list, list_info, ST_SUB_GROUP, name, parent_group))
      return false;
   subgroup_info->name = name;
   return true;
}

static void end_sub_group(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      const char *parent_group)
{
   append_group_marker(list, list_info, ST_END_SUB_GROUP, NULL, parent_group);
}
#endif

/* MENU SETTINGS */

static VIDEO_NOINLINE void setting_notify(const char *msg,
      unsigned duration, enum message_queue_category category)
{
   runloop_msg_queue_push(msg, strlen(msg), 1, duration, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, category);
}

static int setting_action_ok_bind_all(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   if (!menu_input_key_bind_set_mode(MENU_INPUT_BINDS_CTL_BIND_ALL, setting))
      return -1;
   return 0;
}

#ifdef HAVE_CONFIGFILE
static int setting_action_ok_bind_all_save_autoconfig(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   unsigned index_offset = 0;
   unsigned map          = 0;
   const char *name      = NULL;
   settings_t *settings  = config_get_ptr();

   if (!setting || !settings)
      return -1;

   index_offset = setting->index_offset;
   map          = settings->uints.input_joypad_index[index_offset];
   name         = input_config_get_device_name(map);

   if (      name
         && *name
         && config_save_autoconf_profile(name, index_offset))
   {
      size_t _len;
      char buf[128];
      char msg[NAME_MAX_LENGTH];

      config_get_autoconf_profile_filename(name, map, buf, sizeof(buf));
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_AUTOCONFIG_FILE_SAVED_SUCCESSFULLY_NAMED), buf);
      /* only the file: the pad and its binds are left as they are */
      runloop_msg_queue_push(msg, _len, 1, 180, true,
            NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
   }
   else
   {
      const char *_msg = msg_hash_to_str(MSG_AUTOCONFIG_FILE_ERROR_SAVING);
      setting_notify(_msg, 100, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   return 0;
}
#endif

void menu_setting_reset_port(unsigned port)
{
   unsigned i;
   struct menu_state    *menu_st         = menu_state_get_ptr();
   struct menu_bind_state *binds         = &menu_st->input_binds;
   struct retro_keybind *target          = NULL;

   if (port >= MAX_USERS)
      return;

   binds->begin       = MENU_SETTINGS_BIND_BEGIN;
   binds->last        = MENU_SETTINGS_BIND_LAST;

   for ( i  = MENU_SETTINGS_BIND_BEGIN;
         i <= MENU_SETTINGS_BIND_LAST; i++)
   {
      target = input_config_bind_edit(port,
            i - MENU_SETTINGS_BIND_BEGIN);
      RETRO_KEYBIND_SET_KEY(target, RETRO_KEYBIND_DEF_KEY(
               input_config_bind_def(port,
                  i - MENU_SETTINGS_BIND_BEGIN)));
      target->joykey  = NO_BTN;
      target->joyaxis = AXIS_NONE;
      RETRO_KEYBIND_SET_MBUTTON(target, NO_BTN);
   }
}

static int setting_action_ok_bind_defaults(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting ? menu_confirm_port_reset(setting->index_offset) : -1;
}

static int setting_action_ok_video_refresh_rate_auto(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   double video_refresh_rate = 0.0;
   double deviation          = 0.0;
   unsigned sample_points    = 0;

   if (video_monitor_fps_statistics(&video_refresh_rate,
            &deviation, &sample_points))
   {
      float video_refresh_rate_float = (float)video_refresh_rate;
      driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &video_refresh_rate_float);
      /* Incase refresh rate update forced non-block video. */
      command_event(CMD_EVENT_VIDEO_SET_BLOCKING_STATE, NULL);
   }

   /* Send NULL instead of setting to prevent duplicate notifications */
   if (setting_generic_action_ok_default(NULL, idx, wraparound) != 0)
      return -1;

   return 0;
}

static int setting_action_ok_video_refresh_rate_polled(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   float refresh_rate = 0.0;

   if ((refresh_rate = video_driver_get_refresh_rate()) == 0.0)
      return -1;

   driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, &refresh_rate);
   /* Incase refresh rate update forced non-block video. */
   command_event(CMD_EVENT_VIDEO_SET_BLOCKING_STATE, NULL);

   /* Send NULL instead of setting to prevent duplicate notifications */
   if (setting_generic_action_ok_default(NULL, idx, wraparound) != 0)
      return -1;

   return 0;
}

static int setting_action_ok_uint_special(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_SPECIAL);
   return 0;
}

static int setting_action_ok_crt_switch_resolution_super(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;
   generic_action_ok_displaylist_push(
         NULL, NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION);
   return 0;
}

static int setting_action_ok_uint(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST);
   return 1;
}

bool menu_setting_opens_choice_list(const rarch_setting_t *setting)
{
   return setting && setting->actions && (setting->actions->ok == setting_action_ok_uint
         || setting->actions->ok == setting_action_ok_uint_special);
}

static int setting_action_ok_retropad_bind(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND);
   return 1;
}

static int setting_action_left_retropad_bind(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int value       = 0;
   int max         = 0;
   int i           = 0;
   bool overflowed = false;

   if (!setting)
      return -1;

   value = *setting->value.target.integer;
   max   = (int)setting->aux.range.max;

   /* input_config_bind_order holds every ID from 0 to max, so a
    * value outside that range (e.g. from a hand-edited config) is
    * not in it and is treated like the empty bind. */
   if (value < 0 || value > max)
      overflowed = true;
   else
   {
      for (i = 0; i < max; i++)
         if ((int)input_config_bind_order[i] == value)
            break;

      /* Left of the first entry is the empty bind, on the settings
       * whose range has one; the others stop or wrap below. */
      if (i > 0)
         *setting->value.target.integer = input_config_bind_order[i - 1];
      else if (setting->aux.range.min < 0)
         *setting->value.target.integer = -1;
   }

   i--;

   if (setting->flags & SD_FLAG_ENFORCE_MINRANGE)
   {
      if (overflowed || i < setting->aux.range.min)
      {
         settings_t *settings = config_get_ptr();

         if (settings &&
             settings->bools.menu_navigation_wraparound_enable)
            *setting->value.target.integer = input_config_bind_order[max];
      }
   }

   return 0;
}

static int setting_action_right_retropad_bind(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int value = 0;
   int max   = 0;
   int i     = 0;

   if (!setting)
      return -1;

   value = *setting->value.target.integer;
   max   = (int)setting->aux.range.max;

   /* The empty bind and any value outside the range move to the
    * first entry. */
   if (value < 0 || value > max)
      *setting->value.target.integer = input_config_bind_order[0];
   else
   {
      for (i = 0; i < max; i++)
         if ((int)input_config_bind_order[i] == value)
            break;

      /* Right of the last entry stops there or wraps below. */
      if (i < max)
         *setting->value.target.integer = input_config_bind_order[i + 1];
   }

   i++;

   if (setting->flags & SD_FLAG_ENFORCE_MAXRANGE)
   {
      if (i > max)
      {
         settings_t *settings = config_get_ptr();
         int min              = (int)setting->aux.range.min;
         if (settings && settings->bools.menu_navigation_wraparound_enable)
         {
            if (min < 0)
               *setting->value.target.integer = min;
            else
               *setting->value.target.integer = input_config_bind_order[min];
         }
      }
   }

   return 0;
}

#ifdef HAVE_MENU
static void setting_action_ok_menu_changed_setting_color_cb(
      void *userdata, const char *line)
{
   if (line && *line)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      rarch_setting_t *setting = menu_setting_find_enum(
            (enum msg_hash_enums)menu_st->input_dialog_kb_idx);

      if (setting)
      {
         if (setting->enum_idx == MENU_ENUM_LABEL_MENU_CHANGED_SETTING_COLOR
               && string_is_equal_case_insensitive(line, "off"))
            *setting->value.target.unsigned_integer =
                  MENU_CHANGED_SETTING_COLOR_OFF;
         else if (string_is_equal_case_insensitive(line, "auto"))
            *setting->value.target.unsigned_integer =
                  MENU_CHANGED_SETTING_COLOR_AUTO;
         else
         {
            unsigned long rgb;
            char *rgb_end = NULL;

            if (*line == '#')
               line++;

            rgb = strtoul(line, &rgb_end, 16);
            if (     !(*rgb_end)
                  && (rgb_end - line) == STRLEN_CONST("RRGGBB")
                  && rgb <= 0xFFFFFFu)
               *setting->value.target.unsigned_integer = (unsigned)rgb;
         }
      }
   }

   menu_input_dialog_end();
}

static int setting_action_ok_menu_changed_setting_color(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   menu_input_ctx_line_t line = {0};

   if (!setting)
      return -1;

   line.label         = setting->short_description;
   line.label_setting = setting->name;
   line.type          = 0;
   line.idx           = setting->enum_idx;
   line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb            = setting_action_ok_menu_changed_setting_color_cb;

   if (!menu_input_dialog_start(&line))
      return -1;

   return 0;
}
#endif

#if defined(HAVE_NETWORKING)
static void setting_action_ok_color_rgb_cb(void *userdata, const char *line)
{
   if (line && *line)
   {
      struct menu_state *menu_st  = menu_state_get_ptr();
      rarch_setting_t *setting = menu_setting_find_enum(
            (enum msg_hash_enums)menu_st->input_dialog_kb_idx);

      if (setting)
      {
         unsigned rgb;
         char    *rgb_end = NULL;

         if (*line == '#')
            line++;

         rgb = (unsigned)strtoul(line, &rgb_end, 16);

         if (!(*rgb_end) && (rgb_end - line) == STRLEN_CONST("RRGGBB"))
            *setting->value.target.unsigned_integer = rgb;
      }
   }

   menu_input_dialog_end();
}

static int setting_action_ok_color_rgb(rarch_setting_t *setting, size_t idx,
      bool wraparound)
{
   menu_input_ctx_line_t line = {0};

   if (!setting)
      return -1;

   line.label         = setting->short_description;
   line.label_setting = setting->name;
   line.type          = 0;
   line.idx           = setting->enum_idx;
   line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.cb            = setting_action_ok_color_rgb_cb;

   if (!menu_input_dialog_start(&line))
      return -1;

   return 0;
}
#endif

static int setting_action_ok_libretro_device_type(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE);
   return 0;
}

#ifdef ANDROID
static int setting_action_ok_select_physical_keyboard(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_PHYSICAL_KEYBOARD);
   return 0;
}
#endif

static int setting_action_ok_select_reserved_device(
        rarch_setting_t *setting, size_t idx, bool wraparound)
{
    char enum_idx[16];
    if (!setting)
        return -1;

    snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

    generic_action_ok_displaylist_push(
            enum_idx, /* we will pass the enumeration index of the string as a path */
            NULL, NULL, 0, idx, 0,
            ACTION_OK_DL_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE);
    return 0;
}

#if !defined(RARCH_CONSOLE)
static int setting_string_action_ok_audio_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_AUDIO_DEVICE);
   return 0;
}

static int setting_string_action_start_audio_device(rarch_setting_t *setting)
{
   if (!setting)
      return -1;

   strlcpy_lit(setting->value.target.string, "", setting->size);

   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   return 0;
}

static int setting_string_action_ok_midi_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_MIDI_DEVICE);
   return 0;
}

static int setting_string_action_start_midi_device(rarch_setting_t *setting)
{
   if (!setting)
      return -1;

   setting_reset_setting(setting);

   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   return 0;
}

#ifdef HAVE_MICROPHONE
static int setting_string_action_start_microphone_device(rarch_setting_t *setting)
{
   if (!setting)
      return -1;

   strlcpy_lit(setting->value.target.string, "", setting->size);

   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   return 0;
}

static int setting_string_action_ok_microphone_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
         enum_idx, /* we will pass the enumeration index of the string as a path */
         NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_MICROPHONE_DEVICE);
   return 0;
}
#endif
#endif

static size_t setting_get_string_representation_streaming_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case STREAMING_MODE_TWITCH:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_TWITCH;
            break;
         case STREAMING_MODE_YOUTUBE:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_YOUTUBE;
            break;
         case STREAMING_MODE_FACEBOOK:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_FACEBOOK;
            break;
         case STREAMING_MODE_KICK:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_KICK;
            break;
         case STREAMING_MODE_LOCAL:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_LOCAL;
            break;
         case STREAMING_MODE_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STREAMING_MODE_CUSTOM;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_stream_quality(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RECORD_CONFIG_TYPE_STREAMING_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_STREAMING_CUSTOM;
            break;
         case RECORD_CONFIG_TYPE_STREAMING_LOW_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_STREAMING_LOW_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_STREAMING_MED_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_STREAMING_MED_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_STREAMING_HIGH_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_STREAMING_HIGH_QUALITY;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_record_quality(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RECORD_CONFIG_TYPE_RECORDING_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_CUSTOM;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_LOW_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_LOW_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_HIGH_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_HIGH_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_WEBM_FAST:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_WEBM_FAST;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_WEBM_HIGH_QUALITY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_WEBM_HIGH_QUALITY;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_GIF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_GIF;
            break;
         case RECORD_CONFIG_TYPE_RECORDING_APNG:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_RECORD_CONFIG_TYPE_RECORDING_APNG;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_filter(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return fill_pathname(s, path_basename(setting->value.target.string),
            "", len);
   return 0;
}

static size_t setting_get_string_representation_video_font_path(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (!setting->value.target.string || !*setting->value.target.string)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_DONT_CARE, s, len);
   return strlcpy(s, path_basename(setting->value.target.string), len);
}

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
static size_t setting_get_string_representation_vulkan_driver(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (vulkan_custom_driver_safe_mode())
      return setting_copy_message(
            MENU_ENUM_LABEL_VALUE_VIDEO_VULKAN_DRIVER_PATH_SAFE_MODE, s, len);
   if (!setting->value.target.string || !*setting->value.target.string)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_VULKAN_DRIVER_PATH_SYSTEM, s, len);
   return fill_pathname(s, path_basename(setting->value.target.string),
         "", len);
}
#endif

static size_t setting_get_string_representation_video_hdr_expand_gamut(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_EXPAND_GAMUT_ACCURATE;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_EXPAND_GAMUT_EXPANDED;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_EXPAND_GAMUT_WIDE;
            break;
         case 3:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_EXPAND_GAMUT_SUPER;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_hdr_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_OFF;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_HDR10;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_SCRGB;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static const char *setting_video_hdr_output_name(unsigned mode)
{
   switch (mode)
   {
      case 1:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_HDR10);
      case 2:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_SCRGB);
   }
   return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_SDR);
}

/* What outcome @word shows for the resolved @ask: a video_hdr_reason, or
 * VIDEO_HDR_OUTCOME_SHOWN_KEPT where content holds the mode; @ask
 * becomes the ask the reason is for. @word is not 0. */
#define VIDEO_HDR_OUTCOME_SHOWN_KEPT 4u
static unsigned setting_video_hdr_outcome_reason(unsigned word,
      unsigned *ask, bool held)
{
   unsigned made  = VIDEO_HDR_OUTCOME_MADE(word);
   unsigned built = VIDEO_HDR_OUTCOME_ASKED(word);
   if (held && *ask != built && *ask != made)
      return VIDEO_HDR_OUTCOME_SHOWN_KEPT;
   /* An ask not served waits for a restart: until then the reason
    * shown is the one the output was built with. The word has no
    * fields for a hand-edited ask past 2. */
   if (*ask > 2 || VIDEO_HDR_OUTCOME_MODE(word, *ask) != made)
      *ask = built;
   return VIDEO_HDR_OUTCOME_REASON(word, *ask);
}

int menu_setting_video_hdr_outcome_plain(unsigned word, unsigned ask,
      bool held)
{
   if (     !word
         || setting_video_hdr_outcome_reason(word, &ask, held)
            != VIDEO_HDR_REASON_NONE)
      return -1;
   return (int)VIDEO_HDR_OUTCOME_MADE(word);
}

size_t menu_setting_video_hdr_outcome(unsigned word, unsigned ask,
      bool held, char *s, size_t len)
{
   /* Only "%s not available" is formatted; every other reason is the
    * message itself, borrowed */
   char unavailable[128];
   const char *why;
   const char *made_name;
   if (!word)
   {
      if (len)
         *s = '\0';
      return 0;
   }
   made_name = setting_video_hdr_output_name(VIDEO_HDR_OUTCOME_MADE(word));
   switch (setting_video_hdr_outcome_reason(word, &ask, held))
   {
      case VIDEO_HDR_REASON_NONE:
         return strlcpy(s, made_name, len);
      case VIDEO_HDR_OUTCOME_SHOWN_KEPT:
         why = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_KEPT);
         break;
      case VIDEO_HDR_REASON_NOT_AVAILABLE:
         snprintf(unavailable, sizeof(unavailable), msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_NOT_AVAILABLE),
               setting_video_hdr_output_name(ask));
         why = unavailable;
         break;
      case VIDEO_HDR_REASON_DISPLAY_SDR:
         why = msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_DISPLAY_SDR);
         break;
      default:
         why = msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_NOT_SUPPORTED);
         break;
   }
   return snprintf(s, len, msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_REASON), made_name, why);
}

static size_t setting_get_string_representation_video_swapchain_bit_depth(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SWAPCHAIN_BIT_DEPTH_AUTO;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SWAPCHAIN_BIT_DEPTH_8;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SWAPCHAIN_BIT_DEPTH_10;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_hdr_subpixel_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_SUBPIXEL_LAYOUT_RGB;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_SUBPIXEL_LAYOUT_RBG;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_HDR_SUBPIXEL_LAYOUT_BGR;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_stereo_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_STEREO_MODE_2D:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_2D;
            break;
         case VIDEO_STEREO_MODE_SBS_HALF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_SBS_HALF;
            break;
         case VIDEO_STEREO_MODE_SBS_FULL:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_SBS_FULL;
            break;
         case VIDEO_STEREO_MODE_TOP_BOTTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_TOP_BOTTOM;
            break;
         case VIDEO_STEREO_MODE_ANAGLYPH:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_ANAGLYPH;
            break;
         case VIDEO_STEREO_MODE_INTERLACED:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_MODE_INTERLACED;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_split_screens(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_SPLIT_SCREENS_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case VIDEO_SPLIT_SCREENS_STACKED:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SPLIT_SCREENS_STACKED;
            break;
         case VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_video_layout_name(unsigned layout, char *s, size_t len)
{
   enum msg_hash_enums msg;
   switch (layout)
   {
      case VIDEO_SCREEN_LAYOUT_VERTICAL:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_VERTICAL;
         break;
      case VIDEO_SCREEN_LAYOUT_HORIZONTAL:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_HORIZONTAL;
         break;
      case VIDEO_SCREEN_LAYOUT_AUTO:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_AUTO;
         break;
      case VIDEO_SCREEN_LAYOUT_LARGE_SMALL:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
         break;
      case VIDEO_SCREEN_LAYOUT_HYBRID:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_HYBRID;
         break;
      case VIDEO_SCREEN_LAYOUT_SINGLE:
         msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_LAYOUT_SINGLE;
         break;
      default:
         return 0;
   }
   return setting_copy_message(msg, s, len);
}

static size_t setting_get_string_representation_video_screen_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_video_layout_name(
            *setting->value.target.unsigned_integer, s, len);
   return 0;
}

static size_t setting_get_string_representation_video_screen_small_position(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_SMALL_POSITION_RIGHT_TOP:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_RIGHT_TOP;
            break;
         case VIDEO_SMALL_POSITION_RIGHT:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_RIGHT;
            break;
         case VIDEO_SMALL_POSITION_RIGHT_BOTTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_RIGHT_BOTTOM;
            break;
         case VIDEO_SMALL_POSITION_LEFT_TOP:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_LEFT_TOP;
            break;
         case VIDEO_SMALL_POSITION_LEFT:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_LEFT;
            break;
         case VIDEO_SMALL_POSITION_LEFT_BOTTOM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_LEFT_BOTTOM;
            break;
         case VIDEO_SMALL_POSITION_ABOVE:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_ABOVE;
            break;
         case VIDEO_SMALL_POSITION_BELOW:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SMALL_POSITION_BELOW;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

unsigned menu_setting_video_screens(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned screens               = 2;
   if (     video_st->views_presented
         && video_st->views_core.num_screens > screens)
      screens = video_st->views_core.num_screens;
   if (screens > RETRO_VIDEO_VIEWS_MAX)
      screens = RETRO_VIDEO_VIEWS_MAX;
   return screens;
}

#ifdef HAVE_VIDEO_WINDOWS
bool menu_setting_video_menu_follows_offered(unsigned follows)
{
   return follows < menu_setting_video_screens()
       || follows >= VIDEO_MENU_FOLLOWS_SEPARATE;
}

/* Left and right pass over the screens Menu Follows does not offer */
static int setting_video_menu_follows_step(rarch_setting_t *setting,
      size_t idx, bool wraparound, bool right)
{
   unsigned tries;
   if (!setting)
      return -1;
   for (tries = 0; tries < VIDEO_MENU_FOLLOWS_SEPARATE; tries++)
   {
      if (right)
         setting_uint_action_right_with_refresh(setting, idx, wraparound);
      else
         setting_uint_action_left_with_refresh(setting, idx, wraparound);
      if (menu_setting_video_menu_follows_offered(
               *setting->value.target.unsigned_integer))
         break;
   }
   return 0;
}

static int setting_uint_action_left_video_menu_follows(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_menu_follows_step(setting, idx, wraparound, false);
}

static int setting_uint_action_right_video_menu_follows(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_menu_follows_step(setting, idx, wraparound, true);
}

static size_t setting_get_string_representation_video_menu_follows(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned follows;
   if (!setting)
      return 0;
   follows = *setting->value.target.unsigned_integer;
   if (follows >= VIDEO_MENU_FOLLOWS_SEPARATE)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_WINDOW_SEPARATE, s, len);
   return video_driver_screen_label(follows, msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_MENU_FOLLOWS_SCREEN), s, len);
}

static size_t setting_get_string_representation_video_notifications_window(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_NOTIFICATIONS_WITH_GAME:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_NOTIFICATIONS_WITH_GAME, s, len);
         case VIDEO_NOTIFICATIONS_WITH_MENU:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_NOTIFICATIONS_WITH_MENU, s, len);
      }
   }
   return 0;
}

#ifdef ANDROID
static size_t setting_get_string_representation_video_blank_unused_screens(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_BLANK_UNUSED_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case VIDEO_BLANK_UNUSED_GAMES:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_BLANK_UNUSED_GAMES;
            break;
         case VIDEO_BLANK_UNUSED_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_ALWAYS;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif
#endif

/* The display rows' values: "" for Auto, "|main" on the desktop,
 * "|key" a display, then "|both", "|over:N" each base on offer and
 * "|off"; the menu's row has the displays alone. Auto, the Over values and Off
 * without the screens' windows. */
#define SETTING_VIDEO_SCREEN_OVERS_SIZE ((RETRO_VIDEO_VIEWS_MAX - 1) \
      * (sizeof("|" VIDEO_WINDOW_DISPLAY_OVER) + 1))
#ifdef HAVE_VIDEO_WINDOWS
/* A row's list, from the published displays, kept off the stack; app
 * thread */
static char setting_video_screen_display_list[RETRO_VIDEO_VIEWS_MAX][
      VIDEO_WINDOW_DISPLAYS_MAX * VIDEO_WINDOW_DISPLAY_NAME_SIZE
      + sizeof("|" VIDEO_WINDOW_DISPLAY_MAIN)
      + sizeof("|" VIDEO_WINDOW_DISPLAY_BOTH)
      + SETTING_VIDEO_SCREEN_OVERS_SIZE
      + sizeof("|" VIDEO_WINDOW_DISPLAY_OFF)];
static char setting_video_menu_display_list[
      VIDEO_WINDOW_DISPLAYS_MAX * VIDEO_WINDOW_DISPLAY_NAME_SIZE + 1];
#else
static char setting_video_screen_display_list[RETRO_VIDEO_VIEWS_MAX][
      SETTING_VIDEO_SCREEN_OVERS_SIZE + sizeof("|" VIDEO_WINDOW_DISPLAY_OFF)];
#endif

/* Main thread: screen @s's row drawn on any thread holds @value */
static void setting_video_screen_display_put(unsigned s, const char *value)
{
   setting_video_screen_display_row_t shown;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
#endif
   memset(&shown, 0, sizeof(shown));
   strlcpy(shown.value, value, sizeof(shown.value));
#ifdef HAVE_VIDEO_WINDOWS
   menu_setting_video_display_suffix(displays, count, value, shown.suffix,
         sizeof(shown.suffix));
#endif
   retro_seqlatch_publish(&setting_video_screen_display_box[s].seq,
         setting_video_screen_display_box[s].words, &shown, sizeof(shown));
}

/* Main thread, after each change to screen @s's value */
static void setting_video_screen_display_publish(unsigned s)
{
   setting_video_screen_display_put(s,
         setting_video_screen_display_value[s]);
}

/* The running core sends screen @s as a LAYER */
static bool setting_video_screen_is_layer(unsigned s)
{
   const video_views_screens_t *screens =
      &video_state_get_ptr()->views_screens;
   return s < screens->count
      && screens->screens[s].show == RETRO_VIDEO_SCREEN_SHOW_LAYER;
}

#ifdef HAVE_VIDEO_WINDOWS
/* The screens have windows or displays of their own to go to */
static bool setting_video_screen_display_full(void)
{
   return video_driver_test_all_flags(GFX_CTX_FLAGS_VIDEO_WINDOWS)
       && config_get_ptr()->bools.video_windows_enable;
}
#endif

static void setting_video_screen_display_read(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned s = setting->index_offset;
   video_driver_screen_get(s, &values);
   strlcpy(setting_video_screen_display_value[s], values.display,
         sizeof(setting_video_screen_display_value[s]));
   strlcpy(setting_video_screen_display_seen[s], values.display,
         sizeof(setting_video_screen_display_seen[s]));
   setting_video_screen_display_publish(s);
}

/* Only a new choice is written: the menu's change follows a step and
 * a Start too */
static void setting_video_screen_display_write(unsigned s)
{
   video_screen_values_t values;
   char display[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   strlcpy(display, setting_video_screen_display_value[s], sizeof(display));
   video_driver_screen_get(s, &values);
   if (!string_is_equal(values.display, display))
   {
      strlcpy(values.display, display, sizeof(values.display));
      video_driver_screen_set(s,
            VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), &values);
   }
   /* After the write: a row drawn on the video thread re-reads one that
    * equals _seen and is not in force yet */
   strlcpy(setting_video_screen_display_seen[s], display,
         sizeof(setting_video_screen_display_seen[s]));
   setting_video_screen_display_publish(s);
}

static void setting_video_screen_display_change(rarch_setting_t *setting)
{
   setting_video_screen_display_write(setting->index_offset);
#ifdef HAVE_VIDEO_WINDOWS
   /* Its window follows, after a close too */
   video_driver_edit_window(setting->index_offset);
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
/* A key the values can hold: named, no '|' in it, and not Off's,
 * Main Window's, Both's or an Over value */
static bool setting_video_screen_display_offered(const char *key)
{
   return key[0] && !strchr(key, '|')
      && !string_is_equal(key, VIDEO_WINDOW_DISPLAY_OFF)
      && !string_is_equal(key, VIDEO_WINDOW_DISPLAY_MAIN)
      && !string_is_equal(key, VIDEO_WINDOW_DISPLAY_BOTH)
      && video_screen_prefs_over_base(key) < 0;
}

/* Appends "|key" to @list for each display a row can hold */
static size_t setting_video_screen_display_keys(
      const video_window_display_t *displays, unsigned count,
      char *list, size_t len, size_t size)
{
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   unsigned i;
   for (i = 0; i < count; i++)
   {
      video_windows_display_key(displays, i, key, sizeof(key));
      if (!setting_video_screen_display_offered(key))
         continue;
      len += strlcpy(list + len, "|", size - len);
      len += strlcpy(list + len, key, size - len);
   }
   return len;
}

/* The menu's row */
static void setting_video_screen_display_menu_build(void)
{
   unsigned count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   /* "" alone lists nothing in the dropdown, not even Auto */
   if (!setting_video_screen_display_keys(displays, count,
            setting_video_menu_display_list, 0,
            sizeof(setting_video_menu_display_list)))
      strlcpy(setting_video_menu_display_list, "|",
            sizeof(setting_video_menu_display_list));
}

#ifndef VIDEO_WINDOWS_PLACED
bool menu_setting_video_screen_window_own(unsigned screen)
{
   video_screen_values_t values;
   unsigned count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   if (     (video_state_get_ptr()->screens_insets & (1u << screen))
         || setting_video_screen_is_layer(screen))
      return false;
   video_driver_screen_get(screen, &values);
   return video_windows_display_own(displays, count, values.display,
         screen);
}

unsigned menu_setting_video_screen_page(const char *label)
{
   char name[64];
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      snprintf(name, sizeof(name),
            MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_STR, s + 1);
      if (string_is_equal(label, name))
         break;
   }
   return s;
}

/* In @rows how many window rows each screen has in @list, from its
 * Fullscreen row on; returns the screens listed, a bit each */
static unsigned setting_video_screen_rows_find(const menu_rows_t *list,
      unsigned char *rows)
{
   static const char *const names[] = {
      MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN_STR,
      MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH_STR,
      MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT_STR,
      MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X_STR,
      MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y_STR
   };
   char name[64];
   unsigned s;
   size_t i;
   unsigned listed = 0;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      snprintf(name, sizeof(name), names[0], s + 1);
      for (i = 0; i < list->size; i++)
         if (string_is_equal(list->list[i].label, name))
            break;
      if (i == list->size)
         continue;
      listed |= 1u << s;
      rows[s] = 1;
      while (rows[s] < ARRAY_SIZE(names) && i + 1 < list->size)
      {
         snprintf(name, sizeof(name), names[rows[s]], s + 1);
         if (!string_is_equal(list->list[i + 1].label, name))
            break;
         rows[s]++;
         i++;
      }
   }
   return listed;
}

void menu_setting_video_screen_windows_moved(void)
{
   unsigned char rows[RETRO_VIDEO_VIEWS_MAX];
   unsigned sized, listed, s;
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_rows_t *list              = NULL;
   if (!video_driver_window_rows_changed(&sized))
      return;
   disp_get_ptr()->flags         |= GFX_DISP_FLAG_FB_DIRTY;
   if (sized && menu_st->entries.list)
      list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!list)
      return;
   listed = setting_video_screen_rows_find(list, rows) & sized;
   /* Fullscreen, Width and Height without X and Y */
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if ((listed & (1u << s)) && rows[s] == 3)
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                         | MENU_ST_FLAG_PREVENT_POPULATE;
}
#endif
#endif

/* Screen @s's row. A base on offer is another screen with a view that
 * is neither an inset nor a LAYER; with no map to check, every other
 * screen listed.
 * A LAYER's row has Auto and Off alone. */
static void setting_video_screen_display_build(unsigned s)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   char *list                     = setting_video_screen_display_list[s];
   size_t size                    =
      sizeof(setting_video_screen_display_list[s]);
   size_t len                     = 0;
   unsigned screens               = menu_setting_video_screens();
   unsigned bases                 = ~0u;
   unsigned b;
   list[0] = '\0';
   if (setting_video_screen_is_layer(s))
   {
      strlcpy(list, "|" VIDEO_WINDOW_DISPLAY_OFF, size);
      return;
   }
#ifdef HAVE_VIDEO_WINDOWS
   if (setting_video_screen_display_full())
   {
      unsigned count;
      const video_window_display_t *displays =
         video_driver_borrow_window_displays(&count);
      if (video_windows_offer_main(displays, count))
         len = strlcpy(list, "|" VIDEO_WINDOW_DISPLAY_MAIN, size);
      len = setting_video_screen_display_keys(displays, count, list, len,
            size);
      len += strlcpy(list + len, "|" VIDEO_WINDOW_DISPLAY_BOTH, size - len);
   }
#endif
   if (video_st->views_presented)
   {
      screens = video_st->views_core.num_screens;
      bases   = ~(video_st->views_core.viewless
            | video_st->views_core.over | video_st->views_core.layer);
      if (screens > RETRO_VIDEO_VIEWS_MAX)
         screens = RETRO_VIDEO_VIEWS_MAX;
   }
   for (b = 0; b < screens; b++)
   {
      if (b == s || !(bases & (1u << b)))
         continue;
      len += strlcpy(list + len, "|", size - len);
      len += video_screen_prefs_over_value(b, list + len, size - len);
   }
   strlcpy(list + len, "|" VIDEO_WINDOW_DISPLAY_OFF, size - len);
}

void menu_setting_video_screen_display_values(void)
{
   unsigned s;
#ifdef HAVE_VIDEO_WINDOWS
   setting_video_screen_display_menu_build();
#endif
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      setting_video_screen_display_build(s);
}

#ifdef HAVE_VIDEO_WINDOWS
size_t menu_setting_video_display_suffix(
      const video_window_display_t *displays, unsigned count,
      const char *key, char *s, size_t len)
{
   char other[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   unsigned i;
   for (i = 0; i < count; i++)
   {
      unsigned w = VIDEO_SCALE_W(displays[i].dims);
      unsigned h = VIDEO_SCALE_H(displays[i].dims);
      video_windows_display_key(displays, i, other, sizeof(other));
      if (!string_is_equal(other, key))
         continue;
      if (displays[i].model[0] && displays[i].dims)
         return snprintf(s, len, " (%s %ux%u)", displays[i].model, w, h);
      if (displays[i].model[0])
         return snprintf(s, len, " (%s)", displays[i].model);
      if (displays[i].dims)
         return snprintf(s, len, " (%ux%u)", w, h);
      break;
   }
   return 0;
}
#endif

/* @value as a screen's row, or the menu's, shows it; a display's model
 * and size are @suffix where one was published, else looked up on the
 * main thread */
static size_t setting_video_screen_display_text(const char *value,
      bool screen_row, const char *suffix, char *s, size_t len)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned count;
   const video_window_display_t *displays;
#endif
   size_t _len;
   int base;
   if (string_is_equal(value, VIDEO_WINDOW_DISPLAY_OFF))
      return strlcpy(s, msg_hash_to_str(screen_row
               ? MENU_ENUM_LABEL_VALUE_OFF : MENU_ENUM_LABEL_VALUE_AUTO),
            len);
   if (string_is_equal(value, VIDEO_WINDOW_DISPLAY_MAIN))
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_WINDOW_MAIN, s, len);
   if (string_is_equal(value, VIDEO_WINDOW_DISPLAY_BOTH))
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_WINDOW_BOTH, s, len);
   if (!value[0])
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   base = video_screen_prefs_over_base(value);
   if (     screen_row && base >= 0
         && (unsigned)base < RETRO_VIDEO_SCREENS_MAX)
   {
      char label[64];
      video_driver_screen_label((unsigned)base, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SETTINGS), label,
            sizeof(label));
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_OVER), label);
   }
   _len = snprintf(s, len, msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_WINDOW_DISPLAY), value);
   if (_len >= len)
      return _len;
   if (suffix)
      return _len + strlcpy(s + _len, suffix, len - _len);
#ifdef HAVE_VIDEO_WINDOWS
   displays = video_driver_borrow_window_displays(&count);
   return _len + menu_setting_video_display_suffix(displays, count, value,
         s + _len, len - _len);
#else
   return _len;
#endif
}

/* Screen @screen's Display row holding @row, which may be a candidate
 * a dropdown put there; the core's default is marked. Any thread with a
 * published @suffix: @row is read once. */
static size_t setting_video_screen_display_shown(unsigned screen,
      const char *row, const char *suffix, char *s, size_t len)
{
   char text[128];
   char value[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_screen_shown_t shown;
   strlcpy(value, row, sizeof(value));
   video_driver_screen_shown_read(screen, &shown);
   if (     !(shown.defaults & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY))
         || !string_is_equal(shown.values.display, value))
      return setting_video_screen_display_text(value, true, suffix, s, len);
   setting_video_screen_display_text(value, true, suffix, text,
         sizeof(text));
   return snprintf(s, len, msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORE_DEFAULT), text);
}

/* A row follows a change made under the list as the menu iterates
 * (menu_setting_video_screens_shown()) */
static size_t setting_get_string_representation_video_screen_display(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY)
      return setting_video_screen_display_text(setting->value.target.string,
            false, NULL, s, len);
   return setting_video_screen_display_shown(setting->index_offset,
         setting->value.target.string, NULL, s, len);
}

size_t menu_setting_video_screen_display_repr(unsigned screen, char *s,
      size_t len)
{
   setting_video_screen_display_row_t row;
   if (screen >= RETRO_VIDEO_VIEWS_MAX)
   {
      *s = '\0';
      return 0;
   }
   retro_seqlatch_read(&setting_video_screen_display_box[screen].seq,
         setting_video_screen_display_box[screen].words, &row, sizeof(row));
   return setting_video_screen_display_shown(screen, row.value, row.suffix,
         s, len);
}

/* Left and right step through the row's values, listed afresh; one no
 * longer listed goes to Auto on the right and the last on the left */
static int setting_video_screen_display_step(rarch_setting_t *setting,
      bool right)
{
   const char *first;
   const char *tok;
   const char *prev = NULL;
   size_t _len;
   bool off;
   char *value;
   if (!setting)
      return -1;
   off   = setting->enum_idx != MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY;
   if (off)
   {
      setting_video_screen_display_read(setting);
      setting_video_screen_display_build(setting->index_offset);
   }
#ifdef HAVE_VIDEO_WINDOWS
   else
      setting_video_screen_display_menu_build();
#endif
   value = setting->value.target.string;
   first = setting->aux.values;
   /* The value stays valid until the choice is written below. */
   for (tok = first; ; tok += _len + 1)
   {
      _len = strcspn(tok, "|");
      if (_len < VIDEO_WINDOW_DISPLAY_NAME_SIZE &&
          !strncmp(tok, value, _len) &&
          (_len == VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1 || !value[_len]))
      {
         if (right)
            tok = tok[_len] ? tok + _len + 1 : first;
         else if (prev)
            tok = prev;
         else
         {
            const char *last = strrchr(first, '|');
            tok = last ? last + 1 : first;
         }
         break;
      }
      if (!tok[_len])
      {
         if (right)
            tok = first;
         break;
      }
      prev = tok;
   }
   _len = strcspn(tok, "|");
   if (_len >= setting->size)
      _len = setting->size - 1;
   memcpy(value, tok, _len);
   value[_len] = '\0';
   if (off)
      setting_video_screen_display_write(setting->index_offset);
   else
      config_get_ptr()->flags |= SETTINGS_FLG_MODIFIED;
   /* A screen's window and inset rows follow its choice */
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                               |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_string_action_left_video_screen_display(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_display_step(setting, false);
}

static int setting_string_action_right_video_screen_display(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_display_step(setting, true);
}

/* The values again: the list may have changed since the screens' list
 * was built */
static int setting_string_action_ok_video_screen_display(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   menu_setting_video_screen_display_values();
   return setting_action_ok_uint(setting, idx, wraparound);
}

/* Start: this core's choice goes, or the global one is reset */
static int setting_string_action_start_video_screen_display(
      rarch_setting_t *setting)
{
   if (!setting)
      return -1;
   video_driver_screen_set(setting->index_offset,
         VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY), NULL);
   setting_video_screen_display_read(setting);
   /* A screen's window and inset rows follow its choice */
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                               |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static unsigned setting_video_screen_inset_pref(
      const rarch_setting_t *setting)
{
   if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY)
      return VIDEO_SCREEN_PREF_OPACITY;
   if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE)
      return VIDEO_SCREEN_PREF_SIZE;
   return VIDEO_SCREEN_PREF_CORNER;
}

static unsigned *setting_video_screen_inset_member(
      video_screen_values_t *values, unsigned pref)
{
   switch (pref)
   {
      case VIDEO_SCREEN_PREF_SIZE:
         return &values->size;
      case VIDEO_SCREEN_PREF_OPACITY:
         return &values->opacity;
   }
   return &values->corner;
}

static void setting_video_screen_inset_read(rarch_setting_t *setting)
{
   video_screen_values_t values;
   video_driver_screen_get(setting->index_offset, &values);
   *setting->value.target.unsigned_integer =
      *setting_video_screen_inset_member(&values,
            setting_video_screen_inset_pref(setting));
}

/* Screen @s's Corner, Size and Opacity rows, in the order appended */
static void setting_video_screen_inset_take(unsigned s,
      const video_screen_values_t *values)
{
   setting_video_screen_inset_value[0][s] = values->corner;
   setting_video_screen_inset_value[1][s] = values->size;
   setting_video_screen_inset_value[2][s] = values->opacity;
}

/* Only a new value the files keep is written. Default clears this
 * core's entry, so the row reads again what shows through. */
static void setting_video_screen_inset_change(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned *member;
   unsigned s     = setting->index_offset;
   unsigned pref  = setting_video_screen_inset_pref(setting);
   unsigned value = *setting->value.target.unsigned_integer;
   bool valid     = !value || (pref == VIDEO_SCREEN_PREF_CORNER
         ? value <= RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT
         : value >= 10 && value <= 100);
   video_driver_screen_get(s, &values);
   member = setting_video_screen_inset_member(&values, pref);
   if (valid && *member != value)
   {
      *member = value;
      video_driver_screen_set(s, VIDEO_SCREEN_PREF_BIT(pref), &values);
   }
   setting_video_screen_inset_read(setting);
}

/* Default, then the eight anchors or 10 % to 100 % in 5 % steps, round
 * again; a value between steps, as a core's can be, goes to the step
 * beside it. Default is passed over while nothing is set: it would show
 * the value shown now, the core's or the global one. */
static int setting_video_screen_inset_step(rarch_setting_t *setting,
      bool right)
{
   const video_screen_prefs_t *prefs;
   unsigned *v;
   unsigned was;
   unsigned pref;
   unsigned first = 10;
   unsigned last  = 100;
   unsigned step  = 5;
   if (!setting)
      return -1;
   prefs = &video_state_get_ptr()->screen_prefs;
   pref  = setting_video_screen_inset_pref(setting);
   v     = setting->value.target.unsigned_integer;
   was   = *v;
   if (pref == VIDEO_SCREEN_PREF_CORNER)
   {
      first = step = 1;
      last  = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   }
   if (right)
      *v = *v >= last ? 0 : *v < first ? first : *v - *v % step + step;
   else if (!*v || *v > last)
      *v = last;
   else
      *v = *v <= first ? 0 : (*v - 1) - (*v - 1) % step;
   if (     !*v && was && prefs->in_use
         && !(prefs->set[setting->index_offset] & VIDEO_SCREEN_PREF_BIT(pref)))
      *v = right ? first : last;
   return 0;
}

static int setting_uint_action_left_video_screen_inset(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_inset_step(setting, false);
}

static int setting_uint_action_right_video_screen_inset(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_inset_step(setting, true);
}

/* Start: this core's entry goes, or the global value is reset */
static int setting_video_screen_inset_start(rarch_setting_t *setting)
{
   if (!setting)
      return -1;
   video_driver_screen_set(setting->index_offset, VIDEO_SCREEN_PREF_BIT(
            setting_video_screen_inset_pref(setting)), NULL);
   setting_video_screen_inset_read(setting);
   return 0;
}

/* Row @setting's @value: Default names what it gives, @given or else
 * the built-in value, and the core's value is marked as its where it is
 * the one @shown */
static size_t setting_video_screen_inset_text(const rarch_setting_t *setting,
      video_screen_shown_t *shown, unsigned value, unsigned given, char *s,
      size_t len)
{
   char text[64];
   unsigned pref = setting_video_screen_inset_pref(setting);
   if (value)
      given = value;
   if (pref == VIDEO_SCREEN_PREF_CORNER)
   {
      unsigned corner = given;
      if (!corner || corner > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT)
         corner = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
      strlcpy(text, msg_hash_to_str((enum msg_hash_enums)
               (MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_LEFT
                + corner - RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT)),
            sizeof(text));
   }
   else
      setting_format_unit(text, sizeof(text), given ? given
            : pref == VIDEO_SCREEN_PREF_SIZE ? VIDEO_SCREEN_SIZE_DEFAULT
            : VIDEO_SCREEN_OPACITY_DEFAULT, "%", false);
   if (!value)
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_INSET_DEFAULT), text);
   if (     (shown->defaults & VIDEO_SCREEN_PREF_BIT(pref))
         && value == *setting_video_screen_inset_member(&shown->values, pref))
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORE_DEFAULT), text);
   return strlcpy(s, text, len);
}

/* What Default gives row @setting, 0 for the built-in value: a views
 * core's entry cleared shows the core's value or the global one; with
 * none, the global value is reset */
static unsigned setting_video_screen_inset_default(
      const rarch_setting_t *setting)
{
   video_screen_values_t global, out;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   unsigned s                     = setting->index_offset;
   memset(&global, 0, sizeof(global));
   if (video_st->screen_prefs.in_use)
   {
      global.corner  = settings->uints.video_screen_corner[s];
      global.size    = settings->uints.video_screen_size[s];
      global.opacity = settings->uints.video_screen_opacity[s];
   }
   video_screen_prefs_resolve(NULL, &video_st->views_screens, &global, s,
         &out);
   return *setting_video_screen_inset_member(&out,
         setting_video_screen_inset_pref(setting));
}

/* The value the row holds, which may be a candidate a dropdown or the
 * Qt companion put there */
static size_t setting_get_string_representation_video_screen_inset(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_screen_shown_t shown;
   unsigned value;
   if (!setting)
      return 0;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   value = *setting->value.target.unsigned_integer;
   return setting_video_screen_inset_text(setting, &shown, value,
         value ? 0 : setting_video_screen_inset_default(setting), s, len);
}

static unsigned setting_video_screen_draw_pref(
      const rarch_setting_t *setting)
{
   if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER)
      return VIDEO_SCREEN_PREF_INTEGER;
   if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER)
      return VIDEO_SCREEN_PREF_FILTER;
   return VIDEO_SCREEN_PREF_SHADER;
}

static unsigned char *setting_video_screen_draw_member(
      video_screen_values_t *values, unsigned pref)
{
   if (pref == VIDEO_SCREEN_PREF_INTEGER)
      return &values->integer;
   if (pref == VIDEO_SCREEN_PREF_FILTER)
      return &values->filter;
   return &values->shader;
}

static unsigned setting_video_screen_draw_last(unsigned pref)
{
   if (pref == VIDEO_SCREEN_PREF_INTEGER)
      return VIDEO_SCREEN_INTEGER_OFF;
   if (pref == VIDEO_SCREEN_PREF_FILTER)
      return VIDEO_SCREEN_FILTER_SHARP;
   return VIDEO_SCREEN_SHADER_FILE;
}

/* Screen @s's own file, kept while its Shader is not File */
static bool setting_video_screen_has_file(unsigned s)
{
   return s < RETRO_VIDEO_SCREENS_MAX
      && *video_state_get_ptr()->screen_shaders.path[s];
}

static void setting_video_screen_draw_read(rarch_setting_t *setting)
{
   video_screen_values_t values;
   video_driver_screen_get(setting->index_offset, &values);
   *setting->value.target.unsigned_integer =
      *setting_video_screen_draw_member(&values,
            setting_video_screen_draw_pref(setting));
}

/* Screen @s's Shader, Filter and Integer Scale rows, in the order
 * appended */
static void setting_video_screen_draw_take(unsigned s,
      const video_screen_values_t *values)
{
   setting_video_screen_draw_value[0][s] = values->shader;
   setting_video_screen_draw_value[1][s] = values->filter;
   setting_video_screen_draw_value[2][s] = values->integer;
}

/* Auto clears this core's entry, so the row reads again what shows
 * through */
static void setting_video_screen_draw_change(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned char *member;
   unsigned s     = setting->index_offset;
   unsigned pref  = setting_video_screen_draw_pref(setting);
   unsigned value = *setting->value.target.unsigned_integer;
   video_driver_screen_get(s, &values);
   member = setting_video_screen_draw_member(&values, pref);
   if (     value <= setting_video_screen_draw_last(pref)
         && *member != value
         && (     pref  != VIDEO_SCREEN_PREF_SHADER
               || value != VIDEO_SCREEN_SHADER_FILE
               || setting_video_screen_has_file(s)))
   {
      *member = (unsigned char)value;
      video_driver_screen_set(s, VIDEO_SCREEN_PREF_BIT(pref), &values);
   }
   setting_video_screen_draw_read(setting);
}

/* Auto, then the two values, round again; Auto is passed over while
 * nothing is set: it would show the value shown now, the core's or the
 * global one. Shader has no Auto: Same as Game, None and the last file
 * picked, round again. */
static int setting_video_screen_draw_step(rarch_setting_t *setting,
      bool right)
{
   unsigned *v;
   unsigned pref;
   unsigned last;
   unsigned first = 1;
   if (!setting)
      return -1;
   pref = setting_video_screen_draw_pref(setting);
   last = setting_video_screen_draw_last(pref);
   v    = setting->value.target.unsigned_integer;
   if (pref == VIDEO_SCREEN_PREF_SHADER)
   {
      unsigned count = setting_video_screen_has_file(setting->index_offset)
         ? VIDEO_SCREEN_SHADER_FILE + 1 : VIDEO_SCREEN_SHADER_FILE;
      *v = right ? (*v + 1) % count : (*v + count - 1) % count;
      return 0;
   }
   if (right)
      *v = *v >= last ? 0 : *v + 1;
   else
      *v = !*v || *v > last ? last : *v - 1;
   if (     !*v
         && !(video_state_get_ptr()->screen_prefs.set[setting->index_offset]
            & VIDEO_SCREEN_PREF_BIT(pref)))
      *v = right ? first : last;
   return 0;
}

static int setting_uint_action_left_video_screen_draw(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_draw_step(setting, false);
}

static int setting_uint_action_right_video_screen_draw(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_video_screen_draw_step(setting, true);
}

/* Start: this core's entry goes */
static int setting_video_screen_draw_start(rarch_setting_t *setting)
{
   if (!setting)
      return -1;
   video_driver_screen_set(setting->index_offset, VIDEO_SCREEN_PREF_BIT(
            setting_video_screen_draw_pref(setting)), NULL);
   setting_video_screen_draw_read(setting);
   return 0;
}

/* The row's enum is the list's path */
static int setting_action_ok_video_screen_shader(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];
   if (!setting)
      return -1;
   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);
   generic_action_ok_displaylist_push(enum_idx, NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_VIDEO_SCREEN_SHADER_LIST);
   return 0;
}

/* Row @setting's @value; the core's value is marked as its where it is
 * the one @shown */
static size_t setting_video_screen_draw_text(const rarch_setting_t *setting,
      video_screen_shown_t *shown, unsigned value, char *s, size_t len)
{
   const char *text;
   unsigned pref = setting_video_screen_draw_pref(setting);
   if (pref == VIDEO_SCREEN_PREF_SHADER && value == VIDEO_SCREEN_SHADER_FILE)
   {
      if (shown->failed)
         return snprintf(s, len, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SHADER_FAILED),
               shown->name);
      return strlcpy(s, shown->name, len);
   }
   if (pref == VIDEO_SCREEN_PREF_SHADER)
      text = msg_hash_to_str(value == VIDEO_SCREEN_SHADER_NONE
            ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SHADER_NONE
            : MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SHADER_GAME);
   else if (!value)
      text = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO);
   else if (pref == VIDEO_SCREEN_PREF_INTEGER)
      text = msg_hash_to_str(value == VIDEO_SCREEN_INTEGER_ON
            ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF);
   else
      text = msg_hash_to_str(value == VIDEO_SCREEN_FILTER_SHARP
            ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_FILTER_SHARP
            : MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_FILTER_SMOOTH);
   if (     (shown->defaults & VIDEO_SCREEN_PREF_BIT(pref))
         && value == *setting_video_screen_draw_member(&shown->values, pref))
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORE_DEFAULT), text);
   return strlcpy(s, text, len);
}

/* The value the row holds, which may be a candidate a dropdown or the
 * Qt companion put there */
static size_t setting_get_string_representation_video_screen_draw(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_screen_shown_t shown;
   if (!setting)
      return 0;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   return setting_video_screen_draw_text(setting, &shown,
         *setting->value.target.unsigned_integer, s, len);
}

size_t menu_setting_video_screen_row_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   video_screen_shown_t shown;
   unsigned pref, value;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   if (setting->actions->repr
         == setting_get_string_representation_video_screen_inset)
      return setting_video_screen_inset_text(setting, &shown,
            *setting_video_screen_inset_member(&shown.values,
               setting_video_screen_inset_pref(setting)), 0, s, len);
   pref  = setting_video_screen_draw_pref(setting);
   value = *setting_video_screen_draw_member(&shown.values, pref);
   /* Drawn as Smooth or Off, never Auto */
   if (!value && pref == VIDEO_SCREEN_PREF_INTEGER)
      value = VIDEO_SCREEN_INTEGER_OFF;
   else if (!value && pref == VIDEO_SCREEN_PREF_FILTER)
      value = VIDEO_SCREEN_FILTER_SMOOTH;
   return setting_video_screen_draw_text(setting, &shown, value, s, len);
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
/* The window rows step these; a screen's values keep both axes in a
 * word. Read again on each use: a moved window changes only those. */
static int setting_video_screen_window_xy[RETRO_VIDEO_VIEWS_MAX][2];
static unsigned setting_video_screen_window_wh[RETRO_VIDEO_VIEWS_MAX][2];

static void setting_video_screen_window_take(unsigned s,
      const video_screen_values_t *values)
{
   setting_video_screen_window_xy[s][0]     = VIDEO_POS_X(values->window_pos);
   setting_video_screen_window_xy[s][1]     = VIDEO_POS_Y(values->window_pos);
   setting_video_screen_window_wh[s][0]     = VIDEO_SCALE_W(values->window_dims);
   setting_video_screen_window_wh[s][1]     = VIDEO_SCALE_H(values->window_dims);
   setting_video_screen_fullscreen_value[s] = values->window_fullscreen;
}

static void setting_video_screen_window_read(rarch_setting_t *setting)
{
   video_screen_values_t values;
   video_driver_screen_get(setting->index_offset, &values);
   setting_video_screen_window_take(setting->index_offset, &values);
}

/* The change handlers write only a new value: the menu calls them
 * again after every action, a Start included */
static void setting_video_screen_window_fullscreen_change(
      rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned s      = setting->index_offset;
   bool fullscreen = setting_video_screen_fullscreen_value[s];
   video_driver_screen_get(s, &values);
   if (values.window_fullscreen != fullscreen)
   {
      values.window_fullscreen = fullscreen;
      video_driver_screen_set(s, VIDEO_SCREEN_PREF_BIT(
               VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN), &values);
   }
   video_driver_edit_window(s);
}

static void setting_video_screen_window_xy_change(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned s   = setting->index_offset;
   unsigned pos = VIDEO_POS_PACK(
         setting_video_screen_window_xy[s][0],
         setting_video_screen_window_xy[s][1]);
   video_driver_screen_get(s, &values);
   /* A new position places the window */
   if (pos != values.window_pos)
   {
      unsigned axis         =
         setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y
         ? VIDEO_SCREEN_PREF_WINDOW_Y : VIDEO_SCREEN_PREF_WINDOW_X;
      values.window_pos     = pos;
      values.window_pos_set = true;
      video_driver_screen_set(s, VIDEO_SCREEN_PREF_BIT(axis)
            | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET),
            &values);
   }
   setting_video_screen_window_read(setting);
   video_driver_edit_window(s);
}

static void setting_video_screen_window_wh_change(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned was, now;
   unsigned s    = setting->index_offset;
   unsigned w    = setting_video_screen_window_wh[s][0];
   unsigned h    = setting_video_screen_window_wh[s][1];
   /* Both axes at once: one alone is no size */
   unsigned bits = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
                 | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
   video_driver_screen_get(s, &values);
   was = values.window_dims;
   if (!was && (w || h))
   {
      /* From Auto: a size to start from */
      w = 640;
      h = 480;
   }
   else if (!w || !h)
      w = h = 0;
   now = (w && h && VIDEO_SCALE_FITS(w, h)) ? VIDEO_SCALE_PACK(w, h)
      : (w || h) ? was : 0;
   if (now != was)
   {
      values.window_dims = now;
      /* A position means nothing with an automatic size */
      if (!now)
      {
         values.window_pos_set = false;
         bits |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
      }
      video_driver_screen_set(s, bits, &values);
   }
   /* Both rows step from what is stored, 640x480 after a jump */
   setting_video_screen_window_read(setting);
   video_driver_edit_window(s);
   /* X and Y are listed only with a size */
   if (!was != !now)
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                  |  MENU_ST_FLAG_PREVENT_POPULATE;
}

static size_t setting_get_string_representation_video_screen_window_fullscreen(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_screen_shown_t shown;
   if (!setting)
      return 0;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   return strlcpy(s, msg_hash_to_str(shown.values.window_fullscreen
            ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF), len);
}

static size_t setting_get_string_representation_video_screen_window_size(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_screen_shown_t shown;
   unsigned size;
   if (!setting)
      return 0;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   size = setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT
      ? VIDEO_SCALE_H(shown.values.window_dims)
      : VIDEO_SCALE_W(shown.values.window_dims);
   if (!size)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   return setting_format_uint(s, len, size);
}

/* Start: this core's choice goes, or the global value is reset. A
 * position is placed automatically again. */
static int setting_video_screen_window_start(rarch_setting_t *setting)
{
   unsigned bits;
   const unsigned xy = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X)
                     | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y);
   if (!setting)
      return -1;
   if (setting->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN_LAST)
      bits = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN);
   else
   {
      bits = VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_POS_SET);
      if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH)
         bits |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_WIDTH)
               | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_HEIGHT);
      else if (setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y)
         bits |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_Y);
      else
         bits |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_WINDOW_X);
      /* A core's position goes whole; the global one keeps the axes
       * the row is not */
      if (video_state_get_ptr()->screen_prefs.in_use)
         bits |= xy;
   }
   video_driver_screen_set(setting->index_offset, bits, NULL);
   setting_video_screen_window_read(setting);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                               |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static size_t setting_get_string_representation_video_screen_window_pos(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_screen_shown_t shown;
   if (!setting)
      return 0;
   video_driver_screen_shown_read(setting->index_offset, &shown);
   if (!shown.values.window_pos_set)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   return setting_format_int(s, len,
         setting->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y
         ? VIDEO_POS_Y(shown.values.window_pos)
         : VIDEO_POS_X(shown.values.window_pos));
}
#endif

/* Row @id's member of @values and its VIDEO_LAYOUT_PREF_; NULL for any
 * other row */
static void *setting_video_layout_member(enum msg_hash_enums id,
      video_layout_values_t *values, unsigned *pref)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_VIDEO_SCREEN_LAYOUT:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT:
         *pref = VIDEO_LAYOUT_PREF_LAYOUT;
         return &values->layout;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SWAP:
         *pref = VIDEO_LAYOUT_PREF_SWAP;
         return &values->swap;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_RATIO:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_RATIO:
         *pref = VIDEO_LAYOUT_PREF_RATIO;
         return &values->ratio;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_POSITION:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_POSITION:
         *pref = VIDEO_LAYOUT_PREF_SMALL_POSITION;
         return &values->small_position;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_SIZE:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_SIZE:
         *pref = VIDEO_LAYOUT_PREF_SMALL_SIZE;
         return &values->small_size;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_GAP:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_GAP:
         *pref = VIDEO_LAYOUT_PREF_GAP;
         return &values->gap;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_ROTATION:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_ROTATION:
         *pref = VIDEO_LAYOUT_PREF_ROTATION;
         return &values->rotation;
      default:
         break;
   }
   return NULL;
}

/* The values row @id steps, and the display they are @display's: NULL the
 * default, "" none, on a page without a display */
static video_layout_values_t *setting_video_layout_copy(
      enum msg_hash_enums id, const char **display)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (     id >= MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT
         && id <= MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_ROTATION)
   {
      *display = setting_video_layout_page.key;
      return &setting_video_layout_page.values;
   }
#endif
   *display = NULL;
   return &setting_video_layout_value;
}

static retro_atomic_int_t *setting_video_layout_shown_at(
      const video_layout_values_t *copy, unsigned pref)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (copy == &setting_video_layout_page.values)
      return &setting_video_layout_page.shown[pref];
#else
   (void)copy;
#endif
   return &setting_video_layout_shown[pref];
}

typedef char setting_video_layout_ratio_word_size[
      sizeof(float) == sizeof(int) ? 1 : -1];

static bool setting_video_layout_take_pref(video_layout_values_t *copy,
      const video_layout_values_t *values, unsigned pref)
{
   int word;
   retro_atomic_int_t *shown = setting_video_layout_shown_at(copy, pref);
   switch (pref)
   {
      case VIDEO_LAYOUT_PREF_LAYOUT:
         word = (int)values->layout;
         break;
      case VIDEO_LAYOUT_PREF_SWAP:
         word = values->swap;
         break;
      case VIDEO_LAYOUT_PREF_RATIO:
         memcpy(&word, &values->ratio, sizeof(word));
         break;
      case VIDEO_LAYOUT_PREF_GAP:
         word = (int)values->gap;
         break;
      case VIDEO_LAYOUT_PREF_ROTATION:
         word = (int)values->rotation;
         break;
      case VIDEO_LAYOUT_PREF_SMALL_POSITION:
         word = (int)values->small_position;
         break;
      default:
         word = (int)values->small_size;
         break;
   }
   /* A candidate may already equal the committed value, but draws
    * have only seen the previous publication. */
   if (word != retro_atomic_load_relaxed_int(shown))
      retro_atomic_store_relaxed_int(shown, word);
   return video_layout_prefs_take(copy, values, pref);
}

/* @copy takes what RetroArch uses on @display; true when one moved. @own:
 * whether that is the display's own. */
static bool setting_video_layout_take(const char *display,
      video_layout_values_t *copy, bool *own)
{
   video_layout_values_t values;
   unsigned p;
   bool moved = false;
   *own       = video_driver_screen_layout_get(display, &values);
   for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
      if (setting_video_layout_take_pref(copy, &values, p))
         moved = true;
   return moved;
}

#ifdef HAVE_VIDEO_WINDOWS
/* What a display's page lists its rows by, 0 with nothing to list */
static unsigned setting_video_layout_page_state(void)
{
   if (     !setting_video_layout_page.key[0]
         || !video_screen_prefs_layouts_used(
               &video_state_get_ptr()->screen_prefs))
      return 0;
   return (setting_video_layout_page.values.layout + 1)
      | (setting_video_layout_page.own ? 0x100 : 0)
      | ((unsigned)retro_atomic_load_relaxed_int(
               &setting_video_layout_page.unseen) << 9)
      | ((unsigned)retro_atomic_load_relaxed_int(
               &setting_video_layout_page.rot_unseen) << 12)
      | (video_driver_views_has_rotation() ? 0x10000u : 0);
}

static bool setting_video_layout_page_take(void)
{
   bool was       = setting_video_layout_page.own;
   int before     = retro_atomic_load_relaxed_int(
         &setting_video_layout_page.unseen);
   int unseen     = (int)video_driver_screen_layout_unseen(
         setting_video_layout_page.key);
   int rot_before = retro_atomic_load_relaxed_int(
         &setting_video_layout_page.rot_unseen);
   int rot_unseen = (int)video_driver_screen_rotation_unseen(
         setting_video_layout_page.key);
   if (before != unseen)
      retro_atomic_store_relaxed_int(&setting_video_layout_page.unseen, unseen);
   if (rot_before != rot_unseen)
      retro_atomic_store_relaxed_int(
            &setting_video_layout_page.rot_unseen, rot_unseen);
   return setting_video_layout_take(setting_video_layout_page.key,
         &setting_video_layout_page.values, &setting_video_layout_page.own)
      || was != setting_video_layout_page.own
      || before != unseen
      || rot_before != rot_unseen;
}
#endif

static void setting_video_layout_relist(void);

static void setting_video_layout_read(rarch_setting_t *setting)
{
   video_layout_values_t values;
   const char *display;
   unsigned pref;
   video_layout_values_t *copy = setting_video_layout_copy(
         (enum msg_hash_enums)setting->enum_idx, &display);
   if (!setting_video_layout_member((enum msg_hash_enums)setting->enum_idx, &values, &pref))
      return;
   video_driver_screen_layout_get(display, &values);
   setting_video_layout_take_pref(copy, &values, pref);
}

bool menu_setting_video_layout_draw_value(const rarch_setting_t *setting,
      rarch_setting_t *draw, video_layout_values_t *values)
{
   const char *display;
   unsigned pref;
   void *member;
   int word;
   if (!setting->actions || setting->actions->read != setting_video_layout_read)
      return false;
   if (!(member = setting_video_layout_member(
               (enum msg_hash_enums)setting->enum_idx, values, &pref)))
      return false;
   word = retro_atomic_load_relaxed_int(setting_video_layout_shown_at(
            setting_video_layout_copy(
               (enum msg_hash_enums)setting->enum_idx, &display), pref));
   *draw = *setting;
   if (setting->type == ST_FLOAT)
   {
      memcpy(member, &word, sizeof(word));
      draw->value.target.fraction = (float*)member;
   }
   else if (setting->type == ST_BOOL)
   {
      *(bool*)member             = word != 0;
      draw->value.target.boolean = (bool*)member;
   }
   else
   {
      *(unsigned*)member                 = (unsigned)word;
      draw->value.target.unsigned_integer = (unsigned*)member;
   }
   return true;
}

/* After an edit of @display's: another layout, or the first of its own,
 * has other rows on its page */
static void setting_video_layout_edited(const char *display)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (!display)
      return;
   setting_video_layout_page_take();
   setting_video_layout_relist();
#else
   (void)display;
#endif
}

/* Writes only a new value: the menu calls this again after every action,
 * a Start included */
static void setting_video_layout_change(rarch_setting_t *setting)
{
   video_layout_values_t values;
   const char *display;
   unsigned pref;
   video_layout_values_t *copy = setting_video_layout_copy(
         (enum msg_hash_enums)setting->enum_idx, &display);
   if (!setting_video_layout_member((enum msg_hash_enums)setting->enum_idx, &values, &pref))
      return;
   video_driver_screen_layout_get(display, &values);
   if (     (!display || *display)
         && video_layout_prefs_take(&values, copy, pref)
         && video_layout_pref_valid(&values, pref))
      video_driver_screen_layout_set(display, VIDEO_LAYOUT_PREF_BIT(pref),
            &values);
   setting_video_layout_read(setting);
   setting_video_layout_edited(display);
}

/* Start: this core's entry goes, a game's takes the global value, or the
 * global one is reset; a display's own takes the default's value */
static int setting_video_layout_start(rarch_setting_t *setting)
{
   const char *display;
   unsigned pref;
   if (     !setting
         || !setting_video_layout_member(
            (enum msg_hash_enums)setting->enum_idx,
            setting_video_layout_copy(
               (enum msg_hash_enums)setting->enum_idx, &display), &pref))
      return -1;
   if (!display || *display)
      video_driver_screen_layout_set(display, VIDEO_LAYOUT_PREF_BIT(pref),
            NULL);
   setting_video_layout_read(setting);
   setting_video_layout_edited(display);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                               |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

/* A layout row steps the copy: with a views core running, its value is
 * not the global setting's */
static void setting_video_layout_bind(rarch_setting_t *setting)
{
   setting_actions_t actions;
   const char *display;
   unsigned pref;
   void *member = setting_video_layout_member(
         (enum msg_hash_enums)setting->enum_idx,
         setting_video_layout_copy(
            (enum msg_hash_enums)setting->enum_idx, &display), &pref);
   if (!member)
      return;
   if (setting->type == ST_BOOL)
      setting->value.target.boolean          = (bool*)member;
   else if (setting->type == ST_FLOAT)
      setting->value.target.fraction         = (float*)member;
   else
      setting->value.target.unsigned_integer = (unsigned*)member;
   actions          = *setting->actions;
   actions.change   = setting_video_layout_change;
   actions.read     = setting_video_layout_read;
   actions.start    = setting_video_layout_start;
   setting->actions = settings_actions_intern(&actions);
}

#ifdef HAVE_VIDEO_WINDOWS
unsigned menu_setting_video_layout_displays(
      const video_window_display_t *displays, unsigned count,
      char (*keys)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])
{
   video_layout_values_t values;
   unsigned i;
   if (!video_screen_prefs_layouts_used(&video_state_get_ptr()->screen_prefs))
      return 0;
   for (i = 0; i < count && i < VIDEO_LAYOUT_DISPLAYS_MAX; i++)
      video_windows_display_key(displays, i, keys[i], sizeof(keys[i]));
   if (!i)
      strlcpy(keys[i++], video_driver_main_display_key(), sizeof(keys[0]));
   if (i < 2 && !video_driver_screen_layout_get(keys[0], &values))
      return 0;
   return i;
}

/* Whether what Screen Layout says moved */
static bool setting_video_layout_instead_take(void)
{
   setting_video_layout_description_t description;
   memset(&description, 0, sizeof(description));
   strlcpy(description.key, video_driver_screen_layout_instead(),
         sizeof(description.key));
   strlcpy(description.rot_key, video_driver_screen_rotation_instead(),
         sizeof(description.rot_key));
   description.idle = !*description.key && video_driver_screen_layouts_idle();
   description.rot_ignored =
      video_driver_screen_rotation_unseen(NULL) == VIDEO_ROTATION_UNSEEN_IGNORED;
   if (     description.idle == setting_video_layout_instead.idle
         && description.rot_ignored == setting_video_layout_instead.rot_ignored
         && string_is_equal(description.key, setting_video_layout_instead.key)
         && string_is_equal(description.rot_key,
            setting_video_layout_instead.rot_key))
      return false;
   setting_video_layout_instead = description;
   retro_seqlatch_publish(&setting_video_layout_instead_box.seq,
         setting_video_layout_instead_box.words, &description,
         sizeof(description));
   return true;
}

/* The listed rows take the layouts their displays have; true when one
 * moved */
static bool setting_video_layout_rows_take(void)
{
   unsigned i;
   bool moved = false;
   for (i = 0; i < setting_video_layout_rows.count; i++)
   {
      video_layout_values_t values;
      int shown = video_driver_screen_layout_get(
            setting_video_layout_rows.key[i], &values)
            ? (int)values.layout + 1 : 0;
      if (shown == retro_atomic_load_relaxed_int(
               &setting_video_layout_rows.shown[i]))
         continue;
      retro_atomic_store_relaxed_int(&setting_video_layout_rows.shown[i], shown);
      moved = true;
   }
   return moved;
}

/* The same for the page, and whether other displays have a row now */
static bool setting_video_layout_displays_take(void)
{
   char keys[VIDEO_LAYOUT_DISPLAYS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   unsigned i, count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   bool moved = setting_video_layout_rows_take();
   if (setting_video_layout_page_take())
      moved = true;
   if (setting_video_layout_instead_take())
      moved = true;
   i = menu_setting_video_layout_displays(displays, count, keys);
   setting_video_layout_rows.stale = i != setting_video_layout_rows.count
      || setting_video_layout_instead.idle != setting_video_layout_rows.instead.idle
      || !string_is_equal(setting_video_layout_instead.key,
            setting_video_layout_rows.instead.key);
   while (!setting_video_layout_rows.stale && i--)
   {
      char suffix[sizeof(setting_video_layout_rows.suffix[0])];
      suffix[0] = '\0';
      menu_setting_video_display_suffix(displays, count, keys[i],
            suffix, sizeof(suffix));
      setting_video_layout_rows.stale =
            !string_is_equal(keys[i], setting_video_layout_rows.key[i])
         || !string_is_equal(suffix, setting_video_layout_rows.suffix[i]);
   }
   return moved;
}

unsigned menu_setting_video_layout_displays_list(void)
{
   unsigned i, count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   setting_video_layout_rows.count = menu_setting_video_layout_displays(displays, count,
         setting_video_layout_rows.key);
   for (i = 0; i < setting_video_layout_rows.count; i++)
   {
      char *suffix = setting_video_layout_rows.suffix[i];
      *suffix      = '\0';
      menu_setting_video_display_suffix(displays, count,
            setting_video_layout_rows.key[i], suffix,
            sizeof(setting_video_layout_rows.suffix[i]));
   }
   /* Else the next pass finds an old one moved, and lists again */
   setting_video_layout_instead_take();
   setting_video_layout_rows.instead = setting_video_layout_instead;
   setting_video_layout_rows.stale = false;
   setting_video_layout_rows_take();
   return setting_video_layout_rows.count;
}

const char *menu_setting_video_layout_display_listed(unsigned row,
      char *name, size_t len)
{
   const char *key = setting_video_layout_rows.key[row];
   size_t key_len  = strlcpy(name, key, len);
   if (key_len < len)
      strlcpy(name + key_len, setting_video_layout_rows.suffix[row],
            len - key_len);
   return key;
}

size_t menu_setting_video_layout_display_repr(size_t row, char *s, size_t len)
{
   int shown = row < VIDEO_LAYOUT_DISPLAYS_MAX
      ? retro_atomic_load_relaxed_int(&setting_video_layout_rows.shown[row]) : 0;
   if (!shown)
      return setting_copy_message(
            MENU_ENUM_LABEL_VALUE_VIDEO_LAYOUT_DISPLAY_DEFAULT, s, len);
   return setting_video_layout_name((unsigned)(shown - 1), s, len);
}

size_t menu_setting_video_layout_unseen(bool page, char *s, size_t len)
{
   setting_video_layout_description_t description;
   if (page)
   {
      switch (retro_atomic_load_relaxed_int(&setting_video_layout_page.unseen))
      {
         case VIDEO_LAYOUT_UNSEEN_SCREENS:
            return setting_copy_message(
                  MENU_ENUM_SUBLABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT_SCREENS,
                  s, len);
         case VIDEO_LAYOUT_UNSEEN_DEFAULT:
            return setting_copy_message(
                  MENU_ENUM_SUBLABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT_DEFAULT,
                  s, len);
         default:
            break;
      }
      return 0;
   }
   retro_seqlatch_read(&setting_video_layout_instead_box.seq,
         setting_video_layout_instead_box.words, &description,
         sizeof(description));
   if (!*description.key)
      return description.idle ? setting_copy_message(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_LAYOUT_SCREENS, s, len) : 0;
   return snprintf(s, len, msg_hash_to_str(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_LAYOUT_OWN), description.key);
}

bool menu_setting_video_layout_display_open(const char *key)
{
   char keys[VIDEO_LAYOUT_DISPLAYS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   unsigned i, count;
   const video_window_display_t *displays = key
      ? video_driver_borrow_window_displays(&count) : NULL;
   unsigned listed = key
      ? menu_setting_video_layout_displays(displays, count, keys) : 0;
   for (i = 0; i < listed; i++)
      if (string_is_equal(keys[i], key))
         break;
   strlcpy(setting_video_layout_page.key, i < listed ? keys[i] : "",
         sizeof(setting_video_layout_page.key));
   return i < listed;
}

const char *menu_setting_video_layout_display_key(void)
{
   return setting_video_layout_page.key;
}

bool menu_setting_video_layout_display_list(void)
{
   setting_video_layout_page_take();
   setting_video_layout_page.listed = setting_video_layout_page_state();
   return setting_video_layout_page.listed != 0;
}

static int setting_action_video_layout_display_clear(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   video_driver_screen_layout_clear(setting_video_layout_page.key);
   setting_video_layout_edited(setting_video_layout_page.key);
   return 0;
}
#endif

size_t menu_setting_video_rotation_unseen(bool page, char *s, size_t len)
{
#ifdef HAVE_VIDEO_WINDOWS
   setting_video_layout_description_t description;
   if (page)
   {
      switch (retro_atomic_load_relaxed_int(
               &setting_video_layout_page.rot_unseen))
      {
         case VIDEO_ROTATION_UNSEEN_IDLE:
            return setting_copy_message(
                  MENU_ENUM_SUBLABEL_VIDEO_LAYOUT_DISPLAY_ROTATION_IDLE,
                  s, len);
         case VIDEO_ROTATION_UNSEEN_IGNORED:
            return setting_copy_message(
                  MENU_ENUM_SUBLABEL_VIDEO_SCREEN_ROTATION_IGNORED,
                  s, len);
         default:
            break;
      }
      return 0;
   }
   retro_seqlatch_read(&setting_video_layout_instead_box.seq,
         setting_video_layout_instead_box.words, &description,
         sizeof(description));
   if (description.rot_ignored)
      return setting_copy_message(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_ROTATION_IGNORED, s, len);
   if (*description.rot_key)
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_SUBLABEL_VIDEO_SCREEN_LAYOUT_OWN),
            description.rot_key);
   return 0;
#else
   (void)page;
   if (retro_atomic_load_relaxed_int(&setting_video_rotation_unseen_default)
         == VIDEO_ROTATION_UNSEEN_IGNORED)
      return setting_copy_message(
            MENU_ENUM_SUBLABEL_VIDEO_SCREEN_ROTATION_IGNORED, s, len);
   return 0;
#endif
}

/* Game Screens lists its layout's rows: a layout written elsewhere has it
 * built again, in place, while the menu shows it. So has a display's page,
 * a display that comes or goes, and a game's own layouts. A list already to
 * be built is left alone: after a dropdown pick it is not the one shown. */
static void setting_video_layout_relist(void)
{
   const char *label          = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool game                  =
         (setting_video_layout_value.layout
            | (video_driver_views_has_rotation() ? 0x100u : 0))
            != menu_st->screen_layout_listed
      || video_driver_game_layouts() != menu_st->game_layouts_listed;
   bool page                  = false;
#ifdef HAVE_VIDEO_WINDOWS
   if (setting_video_layout_rows.stale)
      game = true;
   page = setting_video_layout_page_state()
      != setting_video_layout_page.listed;
#endif
   if (     (!game && !page)
         || !(menu_st->flags & MENU_ST_FLAG_ALIVE)
         || (menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH))
      return;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
#ifdef HAVE_VIDEO_WINDOWS
   /* Under another page it is built again on the way back */
   setting_video_layout_rows.stale = false;
#endif
   if (     (game && string_is_equal(label,
            MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST_STR))
         || (page && string_is_equal(label,
            MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST_STR)))
      menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                      | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

bool menu_setting_video_game_layouts(bool save)
{
   bool done        = save
      ? video_driver_game_layouts_save() : video_driver_game_layouts_remove();
   const char *_msg = msg_hash_to_str(save
      ? (done ? MSG_GAME_LAYOUTS_SAVED   : MSG_GAME_LAYOUTS_SAVE_FAILED)
      : (done ? MSG_GAME_LAYOUTS_REMOVED : MSG_GAME_LAYOUTS_REMOVE_FAILED));
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, done
         ? MESSAGE_QUEUE_CATEGORY_SUCCESS : MESSAGE_QUEUE_CATEGORY_ERROR);
   /* Refresh the published row values before the next frame */
   menu_setting_video_screens_shown();
   return done;
}

static bool setting_video_screen_xr_take(unsigned moved);

void menu_setting_video_screens_shown(void)
{
   unsigned s;
   unsigned moved = 0;
   bool own, layouts;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned count;
   unsigned gen   = video_state_get_ptr()->screen_prefs.layouts_gen;
   unsigned seen  = video_driver_layouts_shown();
   bool relisted  = false;
   video_driver_borrow_window_displays(&count);
   /* A new list can give a display another model or size */
   if (     video_driver_window_displays_taken()
         != setting_video_screen_displays_taken)
   {
      setting_video_screen_displays_taken =
         video_driver_window_displays_taken();
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      {
         setting_video_screen_display_row_t row;
         retro_seqlatch_read(&setting_video_screen_display_box[s].seq,
               setting_video_screen_display_box[s].words, &row,
               sizeof(row));
         setting_video_screen_display_put(s, row.value);
      }
      disp_get_ptr()->flags |= GFX_DISP_FLAG_FB_DIRTY;
      relisted               = true;
   }
#endif
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      video_screen_shown_t shown;
      if (     video_driver_screen_shown_stamp(s)
            == setting_video_screen_shown_stamp[s])
         continue;
      setting_video_screen_shown_stamp[s] =
         video_driver_screen_shown_read(s, &shown);
      if (string_is_equal(setting_video_screen_display_value[s],
               setting_video_screen_display_seen[s]))
      {
         strlcpy(setting_video_screen_display_value[s], shown.values.display,
               sizeof(setting_video_screen_display_value[s]));
         strlcpy(setting_video_screen_display_seen[s], shown.values.display,
               sizeof(setting_video_screen_display_seen[s]));
         setting_video_screen_display_publish(s);
      }
      setting_video_screen_inset_take(s, &shown.values);
      setting_video_screen_draw_take(s, &shown.values);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
      setting_video_screen_window_take(s, &shown.values);
#endif
      moved |= 1u << s;
   }
   if (setting_video_screen_xr_take(moved) || moved)
      disp_get_ptr()->flags |= GFX_DISP_FLAG_FB_DIRTY;
   layouts = setting_video_layout_take(NULL, &setting_video_layout_value,
         &own);
#ifdef HAVE_VIDEO_WINDOWS
   /* A display's is found by its name: only when one can have moved */
   if (     layouts || relisted
         || gen  != setting_video_layout_rows.gen
         || seen != setting_video_layout_rows.seen)
   {
      setting_video_layout_rows.gen  = gen;
      setting_video_layout_rows.seen = seen;
      if (setting_video_layout_displays_take())
         layouts = true;
   }
#else
   {
      int rot_unseen = (int)video_driver_screen_rotation_unseen(NULL);
      if (rot_unseen != retro_atomic_load_relaxed_int(
               &setting_video_rotation_unseen_default))
      {
         retro_atomic_store_relaxed_int(
               &setting_video_rotation_unseen_default, rot_unseen);
         layouts = true;
      }
   }
#endif
   if (layouts)
      disp_get_ptr()->flags |= GFX_DISP_FLAG_FB_DIRTY;
   setting_video_layout_relist();
}

#ifdef HAVE_VIDEO_WINDOWS
bool menu_setting_video_hdr_display_open(const char *key)
{
   unsigned i, count;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   for (i = 0; key && i < count; i++)
   {
      /* Not scanned in place: the page's value callbacks read the key,
       * on the video thread under threaded video */
      char listed[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      video_windows_display_key(displays, i, listed, sizeof(listed));
      if (string_is_equal(listed, key))
      {
         strlcpy(setting_video_hdr_display_key, listed,
               sizeof(setting_video_hdr_display_key));
         return true;
      }
   }
   setting_video_hdr_display_key[0] = '\0';
   return false;
}

const char *menu_setting_video_hdr_display_key(void)
{
   return setting_video_hdr_display_key;
}

unsigned menu_setting_video_hdr_displays(
      const video_window_display_t *displays, unsigned count,
      char (*keys)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])
{
   unsigned i;
   if (!video_driver_hdr_menu_offered())
      return 0;
   for (i = 0; i < count && i < VIDEO_HDR_DISPLAYS_MAX; i++)
      video_windows_display_key(displays, i, keys[i], sizeof(keys[i]));
   if (     i == 1
         && video_driver_hdr_display_slot(config_get_ptr(), keys[0],
            NULL, 0, false) < 0)
      return 0;
   return i;
}

static void setting_video_hdr_display_read(rarch_setting_t *setting)
{
   settings_t *settings = config_get_ptr();
   unsigned *values     = setting_video_hdr_display_values;
   int slot             = video_driver_hdr_display_slot(settings,
         setting_video_hdr_display_key, NULL, 0, false);
   values[0] = values[1] = values[2] = 0;
   if (slot < 0)
      return;
   values[0] = settings->uints.video_hdr_display_mode[slot];
   values[1] = (unsigned)roundf(
         settings->floats.video_hdr_display_paper_white_nits[slot]);
   values[2] = (unsigned)roundf(
         settings->floats.video_hdr_display_menu_nits[slot]);
}

static void setting_video_hdr_display_change(rarch_setting_t *setting)
{
   settings_t *settings = config_get_ptr();
   unsigned row         = setting->index_offset;
   unsigned value       = setting_video_hdr_display_values[row];
   float was            = 0.0f;
   unsigned count;
   int slot;
   const video_window_display_t *displays =
      video_driver_borrow_window_displays(&count);
   slot = video_driver_hdr_display_slot(settings,
         setting_video_hdr_display_key, NULL, 0, false);
   if (slot >= 0 && row)
      was = (row == 1)
         ? settings->floats.video_hdr_display_paper_white_nits[slot]
         : settings->floats.video_hdr_display_menu_nits[slot];
   /* A step from Default: the value it followed, to tens. The companion
    * can also enter one. */
   if (     row && was == 0.0f
         && (  value == (unsigned)setting->data.number.step
            || value == (unsigned)setting->aux.range.max))
   {
      video_hdr_values_t followed;
      unsigned tens;
      video_driver_hdr_resolve(settings, NULL, &followed);
      tens = 10 * (unsigned)roundf((row == 1
               ? followed.paper_white_nits : followed.menu_nits)
            / 10.0f);
      if (tens)
         value = tens;
   }
   if (row == 2 && value < 40)
      value = 0;
   /* Default never takes a slot: a new one may be an unplugged
    * display's */
   if (slot < 0 && value)
      slot = video_driver_hdr_display_slot(settings,
            setting_video_hdr_display_key, displays, count, true);
   if (slot >= 0)
   {
      if (!row)
         settings->uints.video_hdr_display_mode[slot] = value;
      else if (row == 1)
         settings->floats.video_hdr_display_paper_white_nits[slot] =
            (float)value;
      else
         settings->floats.video_hdr_display_menu_nits[slot] = (float)value;
      if (     settings->uints.video_hdr_display_mode[slot]
               == VIDEO_HDR_DISPLAY_MODE_DEFAULT
            && settings->floats.video_hdr_display_paper_white_nits[slot] == 0.0f
            && settings->floats.video_hdr_display_menu_nits[slot] == 0.0f)
         settings->arrays.video_hdr_display_name[slot][0] = '\0';
      settings->flags |= SETTINGS_FLG_MODIFIED;
   }
   setting_video_hdr_display_read(setting);
   if (video_driver_hdr_main_update())
   {
      int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
      command_event(CMD_EVENT_REINIT, &reinit_flags);
   }
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                               |  MENU_ST_FLAG_PREVENT_POPULATE;
}

static size_t setting_get_string_representation_video_hdr_display_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums modes[] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_DEFAULT,
      MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_HDR10,
      MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_SCRGB,
      MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_OFF
   };
   unsigned mode;
   if (!setting)
      return 0;
   setting_video_hdr_display_read(setting);
   mode = *setting->value.target.unsigned_integer;
   if (mode >= ARRAY_SIZE(modes))
      return 0;
   return strlcpy(s, msg_hash_to_str(modes[mode]), len);
}

static size_t setting_get_string_representation_video_hdr_display_nits(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   setting_video_hdr_display_read(setting);
   if (*setting->value.target.unsigned_integer == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_DEFAULT, s, len);
   return setting_format_uint(s, len, *setting->value.target.unsigned_integer);
}

static int setting_action_video_screen_windows_restore(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   video_driver_restore_windows();
   return 0;
}
#endif

static size_t setting_get_string_representation_video_openxr_controllers(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_CONTROLLERS_COMBINED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_CONTROLLERS_COMBINED, s, len);
         case VIDEO_OPENXR_CONTROLLERS_SEPARATE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_CONTROLLERS_SEPARATE, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_laser(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_LASER_AUTO:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_AUTO;
            break;
         case VIDEO_OPENXR_LASER_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_ALWAYS;
            break;
         case VIDEO_OPENXR_LASER_OFF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_OFF;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_laser_beam(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_LASER_BEAM_OFF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_BEAM_OFF;
            break;
         case VIDEO_OPENXR_LASER_BEAM_EDIT:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_BEAM_EDIT;
            break;
         case VIDEO_OPENXR_LASER_BEAM_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_LASER_BEAM_ALWAYS;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_edit_snap_angles(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_EDIT_SNAP_ANGLES_OFF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SNAP_ANGLES_OFF;
            break;
         case VIDEO_OPENXR_EDIT_SNAP_ANGLES_15:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SNAP_ANGLES_15;
            break;
         case VIDEO_OPENXR_EDIT_SNAP_ANGLES_30:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SNAP_ANGLES_30;
            break;
         case VIDEO_OPENXR_EDIT_SNAP_ANGLES_45:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SNAP_ANGLES_45;
            break;
         case VIDEO_OPENXR_EDIT_SNAP_ANGLES_90:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SNAP_ANGLES_90;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_edit_hinge_gap(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_EDIT_HINGE_GAP_0:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_0;
            break;
         case VIDEO_OPENXR_EDIT_HINGE_GAP_1:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_1;
            break;
         case VIDEO_OPENXR_EDIT_HINGE_GAP_2:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_2;
            break;
         case VIDEO_OPENXR_EDIT_HINGE_GAP_3:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_3;
            break;
         case VIDEO_OPENXR_EDIT_HINGE_GAP_5:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_5;
            break;
         case VIDEO_OPENXR_EDIT_HINGE_GAP_10:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_HINGE_GAP_10;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_edit_smoothing(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_EDIT_SMOOTHING_OFF:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SMOOTHING_OFF;
            break;
         case VIDEO_OPENXR_EDIT_SMOOTHING_LOW:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SMOOTHING_LOW;
            break;
         case VIDEO_OPENXR_EDIT_SMOOTHING_MEDIUM:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SMOOTHING_MEDIUM;
            break;
         case VIDEO_OPENXR_EDIT_SMOOTHING_HIGH:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_SMOOTHING_HIGH;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_edit_pause(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, msg_hash_to_str(*setting->value.target.boolean
            ? MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_PAUSE_ON
            : MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_EDIT_PAUSE_OFF), len);
}

static size_t setting_get_string_representation_video_openxr_touch_hands(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_TOUCH_HANDS_BOTH:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_HANDS_BOTH;
            break;
         case VIDEO_OPENXR_TOUCH_HANDS_LEFT:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_HANDS_LEFT;
            break;
         case VIDEO_OPENXR_TOUCH_HANDS_RIGHT:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_HANDS_RIGHT;
            break;
         case VIDEO_OPENXR_TOUCH_HANDS_NONE:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_HANDS_NONE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_video_openxr_touch_button(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums name;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case VIDEO_OPENXR_TOUCH_BUTTON_TRIGGER:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_TRIGGER;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_GRIP:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_GRIP;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_STICK:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_STICK;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_BUMPER:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_BUMPER;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_A:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_A;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_B:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_B;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_X:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_X;
         break;
      case VIDEO_OPENXR_TOUCH_BUTTON_Y:
         name = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_Y;
         break;
      default:
         return 0;
   }
#ifdef HAVE_OPENXR
   if (!input_openxr_touch_offered(*setting->value.target.unsigned_integer))
      return snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_TOUCH_BUTTON_MISSING),
            msg_hash_to_str(name));
#endif
   return setting_copy_message( name, s, len);
}

/* The next or previous Touch Button the controllers have, round. The
 * row is listed only with HAVE_OPENXR. */
static int setting_uint_step_video_openxr_touch_button(
      rarch_setting_t *setting, bool forward)
{
   if (!setting)
      return -1;
#ifdef HAVE_OPENXR
   *setting->value.target.unsigned_integer = input_openxr_touch_step(
         *setting->value.target.unsigned_integer, forward);
#endif
   return 0;
}

static int setting_uint_action_left_video_openxr_touch_button(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_uint_step_video_openxr_touch_button(setting, false);
}

static int setting_uint_action_right_video_openxr_touch_button(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_uint_step_video_openxr_touch_button(setting, true);
}

static size_t setting_get_string_representation_video_openxr_placement(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_OPENXR_PLACEMENT_FIXED:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_PLACEMENT_FIXED;
            break;
         case VIDEO_OPENXR_PLACEMENT_FOLLOW:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_PLACEMENT_FOLLOW;
            break;
         case VIDEO_OPENXR_PLACEMENT_LAZY:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_PLACEMENT_LAZY;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

VIDEO_NOINLINE size_t menu_setting_format_headset_rate(unsigned rate, char *s, size_t len)
{
   switch (rate)
   {
      case VIDEO_OPENXR_REFRESH_AUTO:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_REFRESH_AUTO, s, len);
      case VIDEO_OPENXR_REFRESH_HEADSET:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_OPENXR_REFRESH_HEADSET, s, len);
   }
   return setting_format_unit(s, len, rate, "Hz", true);
}

static size_t setting_get_string_representation_video_openxr_refresh_rate(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return menu_setting_format_headset_rate(*setting->value.target.unsigned_integer,
         s, len);
}

static int setting_action_ok_video_openxr_refresh_rate(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;
   generic_action_ok_displaylist_push(
         NULL, NULL, NULL, 0, idx, 0,
         ACTION_OK_DL_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE);
   return 0;
}

/* The next or previous choice, round; a rate the headset doesn't list
 * steps to the first or the last. */
static int setting_uint_step_video_openxr_refresh_rate(
      rarch_setting_t *setting, bool forward)
{
   unsigned values[2 + VIDEO_HEADSET_MAX_RATES];
   unsigned i, n, cur;
   if (!setting)
      return -1;
   n   = video_driver_headset_rate_choices(values,
         sizeof(values) / sizeof(values[0]));
   cur = *setting->value.target.unsigned_integer;
   if (!n)
      return -1;
   for (i = 0; i < n && values[i] != cur; i++) { }
   if (i == n)
      i = forward ? n - 1 : 0;
   i = forward ? (i + 1) % n : (i + n - 1) % n;
   *setting->value.target.unsigned_integer = values[i];
   return 0;
}

static int setting_uint_action_left_video_openxr_refresh_rate(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_uint_step_video_openxr_refresh_rate(setting, false);
}

static int setting_uint_action_right_video_openxr_refresh_rate(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_uint_step_video_openxr_refresh_rate(setting, true);
}

static size_t setting_get_string_representation_state_slot(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;

   /* Drawn every frame: the first row's label is read in place */
   if (!string_is_equal(menu_entries_selection_label(0),
            MENU_ENUM_LABEL_STATE_SLOT_STR))
   {
      size_t _len = 0;
      if (*setting->value.target.integer == -1)
         _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO), len);
      else
         _len = snprintf(s, len, "#%d", *setting->value.target.integer);

      _len += runloop_state_slot_append_date(s + _len, len - _len,
            runloop_state_get_ptr()->name.savestate,
            *setting->value.target.integer, config_get_ptr());
      return _len;
   }
   if (*setting->value.target.integer == -1)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   return snprintf(s, len, "#%d", *setting->value.target.integer);
}

static size_t setting_get_string_representation_input_time(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return snprintf(s, len, setting->enum_idx == MENU_ENUM_LABEL_MENU_SCROLL_DELAY
         ? "%u ms" : "%u s", setting_uint_get(setting));
}

static size_t setting_get_string_representation_audio_tolerance(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return snprintf(s, len, "%.1f%%", 100.0 * *setting->value.target.fraction);
}

static size_t setting_get_string_representation_percentage(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return setting_format_unit(s, len, setting_uint_get(setting), "%", false);
   return 0;
}

static size_t setting_get_string_representation_float_video_msg_color(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
      return setting_format_int(s, len, (int)(*setting->value.target.fraction * 255.0f));
   return 0;
}

static size_t setting_get_string_representation_max_users(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_format_int(s, len, (int)*setting->value.target.unsigned_integer);
   return 0;
}

#if defined(HAVE_CHEEVOS) || defined(HAVE_CLOUDSYNC)
static size_t setting_get_string_representation_password(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      if (   setting->value.target.string
          && setting->value.target.string[0] != '\0')
         return strlcpy_lit(s, "********", len);
      if (config_get_ptr()->arrays.cheevos_token[0])
         return strlcpy_lit(s, "********", len);
      *setting->value.target.string = '\0';
   }
   return 0;
}
#endif

#if TARGET_OS_IPHONE
static size_t setting_get_string_representation_uint_keyboard_gamepad_mapping_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_NONE, s, len);
         case 1:
            return strlcpy_lit(s, "iPega PG-9017", len);
         case 2:
            return strlcpy_lit(s, "8-bitty", len);
         case 3:
            return strlcpy_lit(s, "SNES30 8bitdo", len);
      }
   }
   return 0;
}
#endif

#ifdef HAVE_TRANSLATE
static size_t setting_get_string_representation_uint_ai_service_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case 0:
         enum_idx = MENU_ENUM_LABEL_VALUE_AI_SERVICE_IMAGE_MODE;
         break;
      case 1:
         enum_idx = MENU_ENUM_LABEL_VALUE_AI_SERVICE_SPEECH_MODE;
         break;
      case 2:
         enum_idx = MENU_ENUM_LABEL_VALUE_AI_SERVICE_NARRATOR_MODE;
         break;
      default:
         break;
   }
   if (enum_idx != 0)
      return setting_copy_message( enum_idx, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_ai_service_lang(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case TRANSLATION_LANG_EN:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ENGLISH;
         break;
      case TRANSLATION_LANG_ES:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SPANISH;
         break;
      case TRANSLATION_LANG_FR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_FRENCH;
         break;
      case TRANSLATION_LANG_IT:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ITALIAN;
         break;
      case TRANSLATION_LANG_DE:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_GERMAN;
         break;
      case TRANSLATION_LANG_JP:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_JAPANESE;
         break;
      case TRANSLATION_LANG_NL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_DUTCH;
         break;
      case TRANSLATION_LANG_CS:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_CZECH;
         break;
      case TRANSLATION_LANG_DA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_DANISH;
         break;
         /* TODO/FIXME */
      case TRANSLATION_LANG_SV:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SWEDISH;
         break;
      case TRANSLATION_LANG_HR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_CROATIAN;
         break;
      case TRANSLATION_LANG_CA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_CATALAN;
         break;
      case TRANSLATION_LANG_AST:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ASTURIAN;
         break;
      case TRANSLATION_LANG_BG:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_BULGARIAN;
         break;
      case TRANSLATION_LANG_BN:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_BENGALI;
         break;
      case TRANSLATION_LANG_EU:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_BASQUE;
         break;
      case TRANSLATION_LANG_AZ:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_AZERBAIJANI;
         break;
      case TRANSLATION_LANG_SQ:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ALBANIAN;
         break;
      case TRANSLATION_LANG_AF:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_AFRIKAANS;
         break;
      case TRANSLATION_LANG_ET:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ESTONIAN;
         break;
      case TRANSLATION_LANG_TL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_FILIPINO;
         break;
      case TRANSLATION_LANG_FI:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_FINNISH;
         break;
      case TRANSLATION_LANG_GL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_GALICIAN;
         break;
      case TRANSLATION_LANG_KA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_GEORGIAN;
         break;
      case TRANSLATION_LANG_GU:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_GUJARATI;
         break;
      case TRANSLATION_LANG_HT:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_HAITIAN_CREOLE;
         break;
      case TRANSLATION_LANG_HE:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_HEBREW;
         break;
      case TRANSLATION_LANG_HI:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_HINDI;
         break;
      case TRANSLATION_LANG_HU:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_HUNGARIAN;
         break;
      case TRANSLATION_LANG_IS:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ICELANDIC;
         break;
      case TRANSLATION_LANG_ID:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_INDONESIAN;
         break;
      case TRANSLATION_LANG_GA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_IRISH;
         break;
      case TRANSLATION_LANG_KN:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_KANNADA;
         break;
      case TRANSLATION_LANG_LA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_LATIN;
         break;
      case TRANSLATION_LANG_LV:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_LATVIAN;
         break;
      case TRANSLATION_LANG_LT:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_LITHUANIAN;
         break;
      case TRANSLATION_LANG_MK:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_MACEDONIAN;
         break;
      case TRANSLATION_LANG_MS:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_MALAY;
         break;
      case TRANSLATION_LANG_MT:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_MALTESE;
         break;
      case TRANSLATION_LANG_NO:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_NORWEGIAN;
         break;
      case TRANSLATION_LANG_FA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_PERSIAN;
         break;
      case TRANSLATION_LANG_RO:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ROMANIAN;
         break;
      case TRANSLATION_LANG_SR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SERBIAN;
         break;
      case TRANSLATION_LANG_SK:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SLOVAK;
         break;
      case TRANSLATION_LANG_SL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SLOVENIAN;
         break;
      case TRANSLATION_LANG_SW:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_SWAHILI;
         break;
      case TRANSLATION_LANG_TA:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_TAMIL;
         break;
      case TRANSLATION_LANG_TE:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_TELUGU;
         break;
      case TRANSLATION_LANG_TH:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_THAI;
         break;
      case TRANSLATION_LANG_UK:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_UKRAINIAN;
         break;
      case TRANSLATION_LANG_BE:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_BELARUSIAN;
         break;
      case TRANSLATION_LANG_UR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_URDU;
         break;
      case TRANSLATION_LANG_CY:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_WELSH;
         break;
      case TRANSLATION_LANG_YI:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_YIDDISH;
         break;
      case TRANSLATION_LANG_RU:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_RUSSIAN;
         break;
      case TRANSLATION_LANG_PT:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_PORTUGUESE_PORTUGAL;
         break;
      case TRANSLATION_LANG_TR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_TURKISH;
         break;
      case TRANSLATION_LANG_PL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_POLISH;
         break;
      case TRANSLATION_LANG_VI:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_VIETNAMESE;
         break;
      case TRANSLATION_LANG_EL:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_GREEK;
         break;
      case TRANSLATION_LANG_KO:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_KOREAN;
         break;
      case TRANSLATION_LANG_EO:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ESPERANTO;
         break;
      case TRANSLATION_LANG_AR:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_ARABIC;
         break;
      case TRANSLATION_LANG_ZH_CN:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_CHINESE_SIMPLIFIED;
         break;
      case TRANSLATION_LANG_ZH_TW:
         enum_idx = MENU_ENUM_LABEL_VALUE_LANG_CHINESE_TRADITIONAL;
         break;
      case TRANSLATION_LANG_DONT_CARE:
         enum_idx = MENU_ENUM_LABEL_VALUE_DONT_CARE;
         break;
      default:
         break;
   }
   if (enum_idx != 0)
      return setting_copy_message( enum_idx, s, len);
   return setting_format_int(s, len, (int)*setting->value.target.unsigned_integer);
}
#endif

#if defined(__linux__) && !defined(ANDROID)
static size_t setting_get_string_representation_uint_accessibility_narrator_engine(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case ACCESSIBILITY_NARRATOR_ENGINE_ESPEAK:
         enum_idx = MENU_ENUM_LABEL_VALUE_ACCESSIBILITY_NARRATOR_ENGINE_ESPEAK;
         break;
      case ACCESSIBILITY_NARRATOR_ENGINE_SPEECH_DISPATCHER:
         enum_idx = MENU_ENUM_LABEL_VALUE_ACCESSIBILITY_NARRATOR_ENGINE_SPEECH_DISPATCHER;
         break;
      default:
         break;
   }
   if (enum_idx != 0)
      return setting_copy_message( enum_idx, s, len);
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_menu_thumbnails(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;

   switch (*setting->value.target.unsigned_integer)
   {
      default:
      case 0:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
      case 1:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_SCREENSHOTS, s, len);
      case 2:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_TITLE_SCREENS, s, len);
      case 3:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_BOXARTS, s, len);
      case 4:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_LOGOS, s, len);
   }
}

static void setting_set_string_representation_timedate_date_separator(char *s)
{
   settings_t *settings                  = config_get_ptr();
   unsigned menu_timedate_date_separator = settings
         ? settings->uints.menu_timedate_date_separator
         : MENU_TIMEDATE_DATE_SEPARATOR_HYPHEN;

   switch (menu_timedate_date_separator)
   {
      case MENU_TIMEDATE_DATE_SEPARATOR_SLASH:
         string_replace_all_chars(s, '-', '/');
         break;
      case MENU_TIMEDATE_DATE_SEPARATOR_PERIOD:
         string_replace_all_chars(s, '-', '.');
         break;
      case MENU_TIMEDATE_DATE_SEPARATOR_HYPHEN:
      default:
         break;
   }
}

static size_t setting_get_string_representation_uint_menu_timedate_mode(
   rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, msg_hash_to_str(
         (*setting->value.target.unsigned_integer == MENU_TIMEDATE_MODE_MANUAL)
         ? MENU_ENUM_LABEL_VALUE_TIMEDATE_MODE_MANUAL
         : MENU_ENUM_LABEL_VALUE_TIMEDATE_MODE_AUTOMATIC), len);
}

static size_t setting_get_string_representation_uint_menu_timedate_style(
   rarch_setting_t *setting, char *s, size_t len)
{
   size_t _len = 0;
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_TIMEDATE_STYLE_YMD_HMS:
            _len = strlcpy(s, msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HMS), len);
            break;
         case MENU_TIMEDATE_STYLE_YMD_HM:
            _len = strlcpy(s, msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_YMD:
            _len = strlcpy(s, msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD), len);
            break;
         case MENU_TIMEDATE_STYLE_YM:
            _len = strlcpy(s, msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YM), len);
            break;
         case MENU_TIMEDATE_STYLE_MDYYYY_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HMS), len);
            break;
         case MENU_TIMEDATE_STYLE_MDYYYY_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_MD_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_MDYYYY:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY), len);
            break;
         case MENU_TIMEDATE_STYLE_MD:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMMYYYY_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HMS), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMMYYYY_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMM_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMMYYYY:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM), len);
            break;
         case MENU_TIMEDATE_STYLE_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_HMS), len);
            break;
         case MENU_TIMEDATE_STYLE_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_HM), len);
            break;
         case MENU_TIMEDATE_STYLE_YMD_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HMS_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_YMD_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HM_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_MDYYYY_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HMS_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_MDYYYY_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HM_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_MD_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD_HM_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMMYYYY_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HMS_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMMYYYY_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HM_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_DDMM_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM_HM_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_HMS_AMPM), len);
            break;
         case MENU_TIMEDATE_STYLE_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_HM_AMPM), len);
            break;
      }
   }

   /* Change date separator, if required */
   setting_set_string_representation_timedate_date_separator(s);
   return _len;
}

static size_t setting_get_string_representation_uint_menu_timedate_date_separator(
   rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_TIMEDATE_DATE_SEPARATOR_HYPHEN:
            return strlcpy_lit(s, "'-'", len);
         case MENU_TIMEDATE_DATE_SEPARATOR_SLASH:
            return strlcpy_lit(s, "'/'", len);
         case MENU_TIMEDATE_DATE_SEPARATOR_PERIOD:
            return strlcpy_lit(s, "'.'", len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_time_show(
   rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case TIME_SHOW_HM:
            msg = MENU_ENUM_LABEL_VALUE_TIMEDATE_HM;
            break;
         case TIME_SHOW_HMS:
            msg = MENU_ENUM_LABEL_VALUE_TIMEDATE_HMS;
            break;
         case TIME_SHOW_HM_AMPM:
            msg = MENU_ENUM_LABEL_VALUE_TIMEDATE_HM_AMPM;
            break;
         case TIME_SHOW_HMS_AMPM:
            msg = MENU_ENUM_LABEL_VALUE_TIMEDATE_HMS_AMPM;
            break;
         case TIME_SHOW_OFF:
         default:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
      }
      return setting_copy_message( msg, s, len);
   }

   return 0;
}

static size_t setting_get_string_representation_uint_menu_add_content_entry_display_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_ADD_CONTENT_ENTRY_DISPLAY_HIDDEN:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case MENU_ADD_CONTENT_ENTRY_DISPLAY_MAIN_TAB:
            msg = MENU_ENUM_LABEL_VALUE_MENU_ADD_CONTENT_ENTRY_DISPLAY_MAIN_TAB;
            break;
         case MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB:
            msg = MENU_ENUM_LABEL_VALUE_MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_contentless_cores_display_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_CONTENTLESS_CORES_DISPLAY_NONE:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case MENU_CONTENTLESS_CORES_DISPLAY_ALL:
            msg = MENU_ENUM_LABEL_VALUE_SHOW_CONTENTLESS_CORES_ALL;
            break;
         case MENU_CONTENTLESS_CORES_DISPLAY_SINGLE_PURPOSE:
            msg = MENU_ENUM_LABEL_VALUE_SHOW_CONTENTLESS_CORES_SINGLE_PURPOSE;
            break;
         case MENU_CONTENTLESS_CORES_DISPLAY_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_SHOW_CONTENTLESS_CORES_CUSTOM;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_rgui_menu_color_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_THEME_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CUSTOM;
            break;
         case RGUI_THEME_CLASSIC_RED:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_RED;
            break;
         case RGUI_THEME_CLASSIC_ORANGE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_ORANGE;
            break;
         case RGUI_THEME_CLASSIC_YELLOW:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_YELLOW;
            break;
         case RGUI_THEME_CLASSIC_GREEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_GREEN;
            break;
         case RGUI_THEME_CLASSIC_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_BLUE;
            break;
         case RGUI_THEME_CLASSIC_VIOLET:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_VIOLET;
            break;
         case RGUI_THEME_CLASSIC_GREY:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_CLASSIC_GREY;
            break;
         case RGUI_THEME_LEGACY_RED:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_LEGACY_RED;
            break;
         case RGUI_THEME_DARK_PURPLE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_DARK_PURPLE;
            break;
         case RGUI_THEME_MIDNIGHT_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_MIDNIGHT_BLUE;
            break;
         case RGUI_THEME_GOLDEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_GOLDEN;
            break;
         case RGUI_THEME_ELECTRIC_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_ELECTRIC_BLUE;
            break;
         case RGUI_THEME_APPLE_GREEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_APPLE_GREEN;
            break;
         case RGUI_THEME_VOLCANIC_RED:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_VOLCANIC_RED;
            break;
         case RGUI_THEME_LAGOON:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_LAGOON;
            break;
         case RGUI_THEME_BROGRAMMER:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_BROGRAMMER;
            break;
         case RGUI_THEME_DRACULA:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_DRACULA;
            break;
         case RGUI_THEME_FAIRYFLOSS:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_FAIRYFLOSS;
            break;
         case RGUI_THEME_FLATUI:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_FLATUI;
            break;
         case RGUI_THEME_GRUVBOX_DARK:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_GRUVBOX_DARK;
            break;
         case RGUI_THEME_GRUVBOX_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_GRUVBOX_LIGHT;
            break;
         case RGUI_THEME_HACKING_THE_KERNEL:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_HACKING_THE_KERNEL;
            break;
         case RGUI_THEME_NORD:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_NORD;
            break;
         case RGUI_THEME_NOVA:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_NOVA;
            break;
         case RGUI_THEME_ONE_DARK:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_ONE_DARK;
            break;
         case RGUI_THEME_PALENIGHT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_PALENIGHT;
            break;
         case RGUI_THEME_SOLARIZED_DARK:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_SOLARIZED_DARK;
            break;
         case RGUI_THEME_SOLARIZED_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_SOLARIZED_LIGHT;
            break;
         case RGUI_THEME_TANGO_DARK:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_TANGO_DARK;
            break;
         case RGUI_THEME_TANGO_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_TANGO_LIGHT;
            break;
         case RGUI_THEME_ZENBURN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_ZENBURN;
            break;
         case RGUI_THEME_ANTI_ZENBURN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_ANTI_ZENBURN;
            break;
         case RGUI_THEME_FLUX:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_FLUX;
            break;
         case RGUI_THEME_DYNAMIC:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_DYNAMIC;
            break;
         case RGUI_THEME_GRAY_DARK:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_GRAY_DARK;
            break;
         case RGUI_THEME_GRAY_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_GRAY_LIGHT;
            break;
         case RGUI_THEME_EVERGARDEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_MENU_COLOR_THEME_EVERGARDEN;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_rgui_thumbnail_scaler(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_THUMB_SCALE_POINT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_THUMB_SCALE_POINT;
            break;
         case RGUI_THUMB_SCALE_BILINEAR:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_THUMB_SCALE_BILINEAR;
            break;
         case RGUI_THUMB_SCALE_SINC:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_THUMB_SCALE_SINC;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_rgui_internal_upscale_level(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_UPSCALE_NONE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_NONE;
            break;
         case RGUI_UPSCALE_AUTO:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_AUTO;
            break;
         case RGUI_UPSCALE_X2:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X2;
            break;
         case RGUI_UPSCALE_X3:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X3;
            break;
         case RGUI_UPSCALE_X4:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X4;
            break;
         case RGUI_UPSCALE_X5:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X5;
            break;
         case RGUI_UPSCALE_X6:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X6;
            break;
         case RGUI_UPSCALE_X7:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X7;
            break;
         case RGUI_UPSCALE_X8:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X8;
            break;
         case RGUI_UPSCALE_X9:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_UPSCALE_X9;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#if !defined(DINGUX)
static size_t setting_get_string_representation_uint_rgui_aspect_ratio(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_ASPECT_RATIO_4_3:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_4_3;
            break;
         case RGUI_ASPECT_RATIO_16_9:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_16_9;
            break;
         case RGUI_ASPECT_RATIO_16_9_CENTRE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_16_9_CENTRE;
            break;
         case RGUI_ASPECT_RATIO_16_10:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_16_10;
            break;
         case RGUI_ASPECT_RATIO_16_10_CENTRE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_16_10_CENTRE;
            break;
         case RGUI_ASPECT_RATIO_21_9:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_21_9;
            break;
         case RGUI_ASPECT_RATIO_21_9_CENTRE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_21_9_CENTRE;
            break;
         case RGUI_ASPECT_RATIO_3_2:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_3_2;
            break;
         case RGUI_ASPECT_RATIO_3_2_CENTRE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_3_2_CENTRE;
            break;
         case RGUI_ASPECT_RATIO_5_3:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_5_3;
            break;
         case RGUI_ASPECT_RATIO_5_3_CENTRE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_5_3_CENTRE;
            break;
         case RGUI_ASPECT_RATIO_AUTO:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_AUTO;
            break;
         case RGUI_ASPECT_RATIO_1_1:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_1_1;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_rgui_aspect_ratio_lock(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_ASPECT_RATIO_LOCK_NONE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_LOCK_NONE;
            break;
         case RGUI_ASPECT_RATIO_LOCK_FIT_SCREEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_LOCK_FIT_SCREEN;
            break;
         case RGUI_ASPECT_RATIO_LOCK_INTEGER:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_LOCK_INTEGER;
            break;
         case RGUI_ASPECT_RATIO_LOCK_FILL_SCREEN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_ASPECT_RATIO_LOCK_FILL_SCREEN;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

#ifdef HAVE_PIX16
static size_t setting_get_string_representation_uint_pix16_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned layout = setting ? *setting->value.target.unsigned_integer : 0;
   enum msg_hash_enums msg = layout == PIX16_LAYOUT_STANDARD
         ? MSG_PIX16_SCREEN_43 : layout == PIX16_LAYOUT_WIDE
         ? MSG_PIX16_SCREEN_WIDE : MENU_ENUM_LABEL_VALUE_AUTO;
   return strlcpy(s, msg_hash_to_str(msg), len);
}

static size_t setting_get_string_representation_uint_pix16_button_style(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_BUTTONS_AUTO:
            msg = MENU_ENUM_LABEL_VALUE_AUTO;
            break;
         case MENU_BUTTONS_PLAYSTATION:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_PLAYSTATION;
            break;
         case MENU_BUTTONS_NINTENDO:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_NINTENDO;
            break;
         case MENU_BUTTONS_XBOX:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BUTTONS_XBOX;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_pix16_transition(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PIX16_TRANSITION_SWIRL:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_SWIRL;
            break;
         case PIX16_TRANSITION_MOSAIC:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_MOSAIC;
            break;
         case PIX16_TRANSITION_CRT:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_CRT;
            break;
         case PIX16_TRANSITION_ZOOM:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_ZOOM;
            break;
         case PIX16_TRANSITION_IRIS:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_IRIS;
            break;
         case PIX16_TRANSITION_WIPE:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_WIPE;
            break;
         case PIX16_TRANSITION_DISSOLVE:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_DISSOLVE;
            break;
         case PIX16_TRANSITION_SPLIT:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_SPLIT;
            break;
         case PIX16_TRANSITION_BLAST:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_BLAST;
            break;
         case PIX16_TRANSITION_ROLL:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_ROLL;
            break;
         case PIX16_TRANSITION_STATIC:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_STATIC;
            break;
         case PIX16_TRANSITION_RANDOM:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_TRANSITION_RANDOM;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_pix16_background(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PIX16_BACKGROUND_DIAMONDS:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_DIAMONDS;
            break;
         case PIX16_BACKGROUND_MODE7:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_MODE7;
            break;
         case PIX16_BACKGROUND_STARS:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_STARS;
            break;
         case PIX16_BACKGROUND_WAVY:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_WAVY;
            break;
         case PIX16_BACKGROUND_WATER:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_WATER;
            break;
         case PIX16_BACKGROUND_CLOUDS:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_CLOUDS;
            break;
         case PIX16_BACKGROUND_PLASMA:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_PLASMA;
            break;
         case PIX16_BACKGROUND_RAIN:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_RAIN;
            break;
         case PIX16_BACKGROUND_SNOW:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_SNOW;
            break;
         case PIX16_BACKGROUND_COPPER:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_BACKGROUND_COPPER;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_pix16_palette(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PIX16_PALETTE_SIXTEEN:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_SIXTEEN;
            break;
         case PIX16_PALETTE_AMBER:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_AMBER;
            break;
         case PIX16_PALETTE_GAMEBOY:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_GAMEBOY;
            break;
         case PIX16_PALETTE_ICE:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_ICE;
            break;
         case PIX16_PALETTE_VAPORWAVE:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_VAPORWAVE;
            break;
         case PIX16_PALETTE_SUNSET:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_SUNSET;
            break;
         case PIX16_PALETTE_MONO:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_MONO;
            break;
         case PIX16_PALETTE_CRIMSON:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_CRIMSON;
            break;
         case PIX16_PALETTE_COBALT:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_COBALT;
            break;
         case PIX16_PALETTE_FOREST:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_FOREST;
            break;
         case PIX16_PALETTE_PLUM:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_PLUM;
            break;
         case PIX16_PALETTE_SAKURA:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_SAKURA;
            break;
         case PIX16_PALETTE_OCEAN:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_OCEAN;
            break;
         case PIX16_PALETTE_COPPER:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_COPPER;
            break;
         case PIX16_PALETTE_MIDNIGHT:
            msg = MENU_ENUM_LABEL_VALUE_PIX16_PALETTE_MIDNIGHT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_rgui_particle_effect(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RGUI_PARTICLE_EFFECT_NONE:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_NONE;
            break;
         case RGUI_PARTICLE_EFFECT_SNOW:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_SNOW;
            break;
         case RGUI_PARTICLE_EFFECT_SNOW_ALT:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_SNOW_ALT;
            break;
         case RGUI_PARTICLE_EFFECT_RAIN:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_RAIN;
            break;
         case RGUI_PARTICLE_EFFECT_VORTEX:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_VORTEX;
            break;
         case RGUI_PARTICLE_EFFECT_STARFIELD:
            msg = MENU_ENUM_LABEL_VALUE_RGUI_PARTICLE_EFFECT_STARFIELD;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_ticker_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case TICKER_TYPE_BOUNCE:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_MENU_TICKER_TYPE_BOUNCE, s, len);
         case TICKER_TYPE_LOOP:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_MENU_TICKER_TYPE_LOOP, s, len);
      }
   }
   return 0;
}

/* The XMB animation settings are shared with the Ozone driver; their
 * handlers must build whenever either driver does. */
#if defined(HAVE_XMB) || defined(HAVE_OZONE)
static size_t setting_get_string_representation_uint_menu_xmb_animation_move_up_down(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            return strlcpy_lit(s, "Easing Out Quad", len);
         case 1:
            return strlcpy_lit(s, "Easing Out Expo", len);
         case 2:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_NONE, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_xmb_animation_opening_main_menu(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            return strlcpy_lit(s, "Easing Out Quad", len);
         case 1:
            return strlcpy_lit(s, "Easing Out Circ", len);
         case 2:
            return strlcpy_lit(s, "Easing Out Expo", len);
         case 3:
            return strlcpy_lit(s, "Easing Out Bounce", len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_xmb_animation_horizontal_highlight(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            return strlcpy_lit(s, "Easing Out Quad", len);
         case 1:
            return strlcpy_lit(s, "Easing In Sine", len);
         case 2:
            return strlcpy_lit(s, "Easing Out Bounce", len);
      }
   }
   return 0;
}

#endif
#ifdef HAVE_XMB
static size_t setting_get_string_representation_uint_xmb_icon_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case XMB_ICON_THEME_MONOCHROME:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_MONOCHROME;
            break;
         case XMB_ICON_THEME_FLATUI:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_FLATUI;
            break;
         case XMB_ICON_THEME_FLATUX:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_FLATUX;
            break;
         case XMB_ICON_THEME_RETROSYSTEM:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_RETROSYSTEM;
            break;
         case XMB_ICON_THEME_PIXEL:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_PIXEL;
            break;
         case XMB_ICON_THEME_SYSTEMATIC:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_SYSTEMATIC;
            break;
         case XMB_ICON_THEME_DOTART:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_DOTART;
            break;
         case XMB_ICON_THEME_MONOCHROME_INVERTED:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_MONOCHROME_INVERTED;
            break;
         case XMB_ICON_THEME_CUSTOM:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_CUSTOM;
            break;
         case XMB_ICON_THEME_AUTOMATIC:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_AUTOMATIC;
            break;
         case XMB_ICON_THEME_AUTOMATIC_INVERTED:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_AUTOMATIC_INVERTED;
            break;
         case XMB_ICON_THEME_DAITE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_ICON_THEME_DAITE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_xmb_controls(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return strlcpy(s, msg_hash_to_str(
            *setting->value.target.unsigned_integer == 1
            ? MENU_ENUM_LABEL_VALUE_XMB_CONTROLS_BAR
            : MENU_ENUM_LABEL_VALUE_XMB_CONTROLS_CONTEXTUAL), len);
   return 0;
}

static size_t setting_get_string_representation_uint_xmb_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_AUTO;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_XMB_LAYOUT_CONSOLE;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_XMB_LAYOUT_HANDHELD;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_xmb_menu_color_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case XMB_THEME_WALLPAPER:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_PLAIN;
            break;
         case XMB_THEME_LEGACY_RED:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_LEGACY_RED;
            break;
         case XMB_THEME_DARK_PURPLE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_DARK_PURPLE;
            break;
         case XMB_THEME_MIDNIGHT_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_MIDNIGHT_BLUE;
            break;
         case XMB_THEME_GOLDEN:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_GOLDEN;
            break;
         case XMB_THEME_ELECTRIC_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_ELECTRIC_BLUE;
            break;
         case XMB_THEME_APPLE_GREEN:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_APPLE_GREEN;
            break;
         case XMB_THEME_UNDERSEA:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_UNDERSEA;
            break;
         case XMB_THEME_VOLCANIC_RED:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_VOLCANIC_RED;
            break;
         case XMB_THEME_DARK:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_DARK;
            break;
         case XMB_THEME_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_LIGHT;
            break;
         case XMB_THEME_MORNING_BLUE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_MORNING_BLUE;
            break;
         case XMB_THEME_SUNBEAM:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_SUNBEAM;
            break;
         case XMB_THEME_LIME:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_LIME;
            break;
         case XMB_THEME_MIDGAR:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_MIDGAR;
            break;
         case XMB_THEME_PIKACHU_YELLOW:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_PIKACHU_YELLOW;
            break;
         case XMB_THEME_GAMECUBE_PURPLE:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_GAMECUBE_PURPLE;
            break;
         case XMB_THEME_FAMICOM_RED:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_FAMICOM_RED;
            break;
         case XMB_THEME_FLAMING_HOT:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_FLAMING_HOT;
            break;
         case XMB_THEME_ICE_COLD:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_ICE_COLD;
            break;
         case XMB_THEME_GRAY_DARK:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_GRAY_DARK;
            break;
         case XMB_THEME_GRAY_LIGHT:
            msg = MENU_ENUM_LABEL_VALUE_XMB_MENU_COLOR_THEME_GRAY_LIGHT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_xmb_current_menu_icon(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_XMB_CURRENT_MENU_ICON_NONE;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_XMB_CURRENT_MENU_ICON_TITLE;
            break;
         case 1:
         default:
            msg = MENU_ENUM_LABEL_VALUE_XMB_CURRENT_MENU_ICON_NORMAL;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#if defined(HAVE_XMB) && defined(HAVE_SHADERPIPELINE)
static size_t setting_get_string_representation_uint_xmb_shader_pipeline(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case XMB_SHADER_PIPELINE_WALLPAPER:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case XMB_SHADER_PIPELINE_SIMPLE_RIBBON:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_RIBBON_SIMPLIFIED;
            break;
         case XMB_SHADER_PIPELINE_RIBBON:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_RIBBON;
            break;
         case XMB_SHADER_PIPELINE_SIMPLE_SNOW:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_SIMPLE_SNOW;
            break;
         case XMB_SHADER_PIPELINE_SNOW:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_SNOW;
            break;
         case XMB_SHADER_PIPELINE_BOKEH:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_BOKEH;
            break;
         case XMB_SHADER_PIPELINE_SNOWFLAKE:
            msg = MENU_ENUM_LABEL_VALUE_SHADER_PIPELINE_SNOWFLAKE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif
#endif

#ifdef HAVE_MATERIALUI
static size_t setting_get_string_representation_uint_materialui_menu_color_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MATERIALUI_THEME_BLUE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_BLUE, s, len);
         case MATERIALUI_THEME_BLUE_GREY:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_BLUE_GREY, s, len);
         case MATERIALUI_THEME_GREEN:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_GREEN, s, len);
         case MATERIALUI_THEME_RED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_RED, s, len);
         case MATERIALUI_THEME_YELLOW:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_YELLOW, s, len);
         case MATERIALUI_THEME_DARK_BLUE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_DARK_BLUE, s, len);
         case MATERIALUI_THEME_NVIDIA_SHIELD:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_NVIDIA_SHIELD, s, len);
         case MATERIALUI_THEME_MATERIALUI:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_MATERIALUI, s, len);
         case MATERIALUI_THEME_MATERIALUI_DARK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_MATERIALUI_DARK, s, len);
         case MATERIALUI_THEME_OZONE_DARK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_OZONE_DARK, s, len);
         case MATERIALUI_THEME_NORD:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_NORD, s, len);
         case MATERIALUI_THEME_GRUVBOX_DARK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_GRUVBOX_DARK, s, len);
         case MATERIALUI_THEME_SOLARIZED_DARK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_SOLARIZED_DARK, s, len);
         case MATERIALUI_THEME_CUTIE_BLUE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_BLUE, s, len);
         case MATERIALUI_THEME_CUTIE_CYAN:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_CYAN, s, len);
         case MATERIALUI_THEME_CUTIE_GREEN:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_GREEN, s, len);
         case MATERIALUI_THEME_CUTIE_ORANGE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_ORANGE, s, len);
         case MATERIALUI_THEME_CUTIE_PINK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_PINK, s, len);
         case MATERIALUI_THEME_CUTIE_PURPLE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_PURPLE, s, len);
         case MATERIALUI_THEME_CUTIE_RED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_CUTIE_RED, s, len);
         case MATERIALUI_THEME_VIRTUAL_BOY:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_VIRTUAL_BOY, s, len);
         case MATERIALUI_THEME_HACKING_THE_KERNEL:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_HACKING_THE_KERNEL, s, len);
         case MATERIALUI_THEME_GRAY_DARK:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_GRAY_DARK, s, len);
         case MATERIALUI_THEME_GRAY_LIGHT:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_GRAY_LIGHT, s, len);
         case MATERIALUI_THEME_DRACULA:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_COLOR_THEME_DRACULA, s, len);
         default:
            break;
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_materialui_menu_transition_animation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MATERIALUI_TRANSITION_ANIM_AUTO:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_TRANSITION_ANIM_AUTO, s, len);
         case MATERIALUI_TRANSITION_ANIM_FADE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_TRANSITION_ANIM_FADE, s, len);
         case MATERIALUI_TRANSITION_ANIM_SLIDE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_TRANSITION_ANIM_SLIDE, s, len);
         case MATERIALUI_TRANSITION_ANIM_NONE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_MENU_TRANSITION_ANIM_NONE, s, len);
         default:
            break;
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_materialui_menu_thumbnail_view_portrait(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DISABLED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DISABLED, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_SMALL:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_SMALL, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_MEDIUM:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_MEDIUM, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DUAL_ICON:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DUAL_ICON, s, len);
         default:
            break;
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_materialui_menu_thumbnail_view_landscape(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DISABLED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DISABLED, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_SMALL:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_SMALL, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_MEDIUM:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_MEDIUM, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_LARGE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_LARGE, s, len);
         case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DESKTOP:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DESKTOP, s, len);
         default:
            break;
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_materialui_landscape_layout_optimization(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED, s, len);
         case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_ALWAYS:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_ALWAYS, s, len);
         case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_EXCLUDE_THUMBNAIL_VIEWS:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_EXCLUDE_THUMBNAIL_VIEWS, s, len);
         default:
            break;
      }
   }
   return 0;
}
#endif

#ifdef HAVE_OZONE
#define OZONE_COLOR_THEME_ROW(ident, theme, label) { ident, label },
static const struct ozone_color_theme_option
{
   const char *value;
   enum msg_hash_enums label;
} ozone_color_theme_options[] = {
   OZONE_COLOR_THEME_LIST(OZONE_COLOR_THEME_ROW)
};
#undef OZONE_COLOR_THEME_ROW

/* Position of a theme identifier in the list; ARRAY_SIZE() when it
 * is not one of them (an old out-of-range number, a hand edit). */
static size_t ozone_color_theme_index(const char *value)
{
   size_t i;
   for (i = 0; i < ARRAY_SIZE(ozone_color_theme_options); i++)
      if (string_is_equal(value, ozone_color_theme_options[i].value))
         return i;
   return ARRAY_SIZE(ozone_color_theme_options);
}

/* Prefix every identifier with a separator and skip the first one
 * when lending the list to ST_STRING_OPTIONS. */
#define OZONE_COLOR_THEME_VALUE(ident, theme, label) "|" ident
static const char ozone_color_theme_values[] =
   OZONE_COLOR_THEME_LIST(OZONE_COLOR_THEME_VALUE);
#undef OZONE_COLOR_THEME_VALUE

static int setting_string_action_ozone_menu_color_theme(
      rarch_setting_t *setting, bool right)
{
   size_t size = ARRAY_SIZE(ozone_color_theme_options);
   size_t i;
   /* The setting dispatcher always passes wraparound as false, so
    * read the user's preference here, as the uint handlers do. */
   bool wraparound = config_get_ptr()->bools.menu_navigation_wraparound_enable;

   if (!setting)
      return -1;

   i = ozone_color_theme_index(setting->value.target.string);

   /* A value that is not in the list renders as the default theme;
    * step from there rather than leaving left/right dead. */
   if (i >= size)
      i = ozone_color_theme_index(DEFAULT_OZONE_COLOR_THEME);
   if (i >= size)
      i = 0;

   if (wraparound || (right ? i < size - 1 : i > 0))
      i = right ? (i + 1) % size : (i + size - 1) % size;

   strlcpy(setting->value.target.string,
         ozone_color_theme_options[i].value, setting->size);
   return 0;
}

static int setting_string_action_left_ozone_menu_color_theme(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_string_action_ozone_menu_color_theme(setting, false);
}

static int setting_string_action_right_ozone_menu_color_theme(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_string_action_ozone_menu_color_theme(setting, true);
}

static size_t setting_get_string_representation_ozone_menu_color_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      size_t i = ozone_color_theme_index(setting->value.target.string);
      /* Unknown values render as the default theme: show that */
      if (i >= ARRAY_SIZE(ozone_color_theme_options))
         i = ozone_color_theme_index(DEFAULT_OZONE_COLOR_THEME);
      if (i < ARRAY_SIZE(ozone_color_theme_options))
         return strlcpy(s,
               msg_hash_to_str(ozone_color_theme_options[i].label), len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_ozone_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting ? setting_copy_message(*setting->value.target.unsigned_integer
         ? MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_CLASSIC
         : MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_HOME, s, len) : 0;
}

static size_t setting_get_string_representation_uint_ozone_header_icon(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_ICON_NONE;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_ICON_FIXED;
            break;
         case 1:
         default:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_ICON_DYNAMIC;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_ozone_header_separator(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_SEPARATOR_NONE;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_SEPARATOR_MAXIMUM;
            break;
         case 1:
         default:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_HEADER_SEPARATOR_NORMAL;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_ozone_font_scale(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case OZONE_FONT_SCALE_SEPARATE:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_FONT_SCALE_SEPARATE;
            break;
         case OZONE_FONT_SCALE_GLOBAL:
            msg = MENU_ENUM_LABEL_VALUE_OZONE_FONT_SCALE_GLOBAL;
            break;
         case OZONE_FONT_SCALE_NONE:
         default:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif


static size_t setting_get_string_representation_uint_widget_load_position(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned pos = *setting->value.target.unsigned_integer;
   return setting_copy_message(pos == 1 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP
         : pos == 3 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM
         : MSG_WIDGET_CENTER, s, len);
}

static size_t setting_get_string_representation_uint_widget_volume_position(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned pos = *setting->value.target.unsigned_integer;
   if (!pos || pos > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT)
      pos = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   return setting_copy_message((enum msg_hash_enums)
         (MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_LEFT
          + pos - RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT), s, len);
}

#ifdef HAVE_SCREENSHOTS
#ifdef HAVE_GFX_WIDGETS
static size_t setting_get_string_representation_uint_notification_show_screenshot_duration(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_DURATION_INSTANT:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_DURATION_INSTANT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_notification_show_screenshot_flash(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_FLASH_NORMAL;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST:
            msg = MENU_ENUM_LABEL_VALUE_NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST;
            break;
         case NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif
#endif

static size_t setting_get_string_representation_uint_video_autoswitch_refresh_rate(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case AUTOSWITCH_REFRESH_RATE_EXCLUSIVE_FULLSCREEN:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_AUTOSWITCH_REFRESH_RATE_EXCLUSIVE_FULLSCREEN;
            break;
         case AUTOSWITCH_REFRESH_RATE_WINDOWED_FULLSCREEN:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_AUTOSWITCH_REFRESH_RATE_WINDOWED_FULLSCREEN;
            break;
         case AUTOSWITCH_REFRESH_RATE_ALL_FULLSCREEN:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_AUTOSWITCH_REFRESH_RATE_ALL_FULLSCREEN;
            break;
         case AUTOSWITCH_REFRESH_RATE_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_monitor_index(
      rarch_setting_t *setting, char *s, size_t len)
{
   video_output_info_t outputs[8];
   int n;
   if (setting && *setting->value.target.unsigned_integer)
   {
      unsigned idx = *setting->value.target.unsigned_integer;
      /* The display server names the head this index lands on */
      n = video_display_server_list_outputs(outputs, 8);
      if (n > 0 && idx >= 1 && (int)idx <= n && outputs[idx - 1].name[0])
         return snprintf(s, len, "%u (%s %ux%u)", idx, outputs[idx - 1].name,
               VIDEO_SCALE_W(outputs[idx - 1].dims), VIDEO_SCALE_H(outputs[idx - 1].dims));
      return setting_format_uint(s, len, idx);
   }
   return strlcpy_lit(s, "0 (Auto)", len);
}

static VIDEO_NOINLINE size_t setting_format_viewport_dimension(
      rarch_setting_t *setting, char *s, size_t len, bool height)
{
   const struct retro_game_geometry *geom;
   unsigned value, base;
   size_t n;
   if (!setting)
      return 0;
   geom  = &video_state_get_ptr()->av_info.geometry;
   value = setting_uint_get(setting);
   if (retroarch_get_rotation() & 1)
      height = !height;
   base = height ? geom->base_height : geom->base_width;
   if (!geom->base_width || !geom->base_height || value % base)
      return setting_format_uint(s, len, value);

   n = setting_format_unit(s, len, value, " (", false);
   return setting_append_unit(s, len, n, value / base, "x)");
}

static size_t setting_get_string_representation_uint_custom_vp_width(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting_format_viewport_dimension(setting, s, len, false);
}

static size_t setting_get_string_representation_uint_custom_vp_height(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting_format_viewport_dimension(setting, s, len, true);
}

#ifdef HAVE_ASIO
static int setting_action_asio_control_panel(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!audio_asio_open_control_panel())
   {
      const char *_msg = msg_hash_to_str(MSG_AUDIO_ASIO_NOT_RUNNING);
      setting_notify(_msg, 180, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
   return 0;
}
#endif

#ifdef HAVE_ASIO
/* The pair as the device numbers it for people - 1-2, 3-4 - with the
 * device's own names for the two when the driver is up to be asked. */
static size_t setting_get_string_representation_uint_audio_asio_output_channel(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned left;
   char lname[32], rname[32];
   if (!setting)
      return 0;
   left = *setting->value.target.unsigned_integer;
   if (     audio_asio_output_channel_name(left, lname, sizeof(lname))
         && audio_asio_output_channel_name(left + 1, rname, sizeof(rname)))
      return snprintf(s, len, "%u-%u (%s / %s)", left + 1, left + 2, lname, rname);
   return snprintf(s, len, "%u-%u", left + 1, left + 2);
}
#endif

#ifdef HAVE_WASAPI

static size_t setting_get_string_representation_uint_audio_wasapi_sh_buffer_length(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums label;
   unsigned value;
   settings_t *settings = config_get_ptr();
   if (!setting || !settings)
      return 0;
   value = (unsigned)*setting->value.target.integer;
   switch (*setting->value.target.integer)
   {
      case WASAPI_SH_BUFFER_AUDIO_LATENCY:
         label = MENU_ENUM_LABEL_VALUE_WASAPI_SH_BUFFER_AUDIO_LATENCY;
         break;
      case WASAPI_SH_BUFFER_DEVICE_PERIOD:
         label = MENU_ENUM_LABEL_VALUE_WASAPI_SH_BUFFER_DEVICE_PERIOD;
         break;
      case WASAPI_SH_BUFFER_CLIENT_BUFFER:
         label = MENU_ENUM_LABEL_VALUE_WASAPI_SH_BUFFER_CLIENT_BUFFER;
         break;
      default:
         return snprintf(s, len, "%u (%.1f ms)", value,
               (float)*setting->value.target.integer * 1000 / settings->uints.audio_output_sample_rate);
   }
   return snprintf(s, len, "%u (%s)", value, msg_hash_to_str(label));
}

#ifdef HAVE_MICROPHONE
static size_t setting_get_string_representation_uint_microphone_wasapi_sh_buffer_length(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   if (!setting || !settings)
      return 0;
   if (*setting->value.target.integer > 0)
      return snprintf(s, len, "%u (%.1f ms)",
            *setting->value.target.integer,
            (float)*setting->value.target.integer * 1000 / settings->uints.audio_output_sample_rate);
   return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
}
#endif
#endif

#if !defined(RARCH_CONSOLE)
static size_t setting_get_string_representation_string_audio_device(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (!setting)
      return 0;
   if (!setting->value.target.string || !*setting->value.target.string)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_DONT_CARE, s, len);
   return strlcpy(s, setting->value.target.string, len);
}
#endif

static size_t setting_get_string_representation_crt_switch_resolution_super(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer == 0)
      return strlcpy_lit(s, "NATIVE", len);
   else if (*setting->value.target.unsigned_integer == 1)
      return strlcpy_lit(s, "DYNAMIC", len);
   return setting_format_int(s, len, (int)*setting->value.target.unsigned_integer);
}

static size_t setting_get_string_representation_uint_playlist_sublabel_runtime_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case PLAYLIST_RUNTIME_PER_CORE:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_PLAYLIST_RUNTIME_PER_CORE, s, len);
         case PLAYLIST_RUNTIME_AGGREGATE:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_PLAYLIST_RUNTIME_AGGREGATE, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_playlist_sublabel_last_played_style(
      rarch_setting_t *setting, char *s, size_t len)
{
   size_t _len = 0;
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HMS),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HMS),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MD_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD_HM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MD:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HMS:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HMS),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM_HM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM_HM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HMS_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_YMD_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_YMD_HM_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HMS_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MDYYYY_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MDYYYY_HM_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_MD_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_MD_HM_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HMS_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HMS_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMMYYYY_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMMYYYY_HM_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_DDMM_HM_AMPM:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_DDMM_HM_AMPM),
                  len);
            break;
         case PLAYLIST_LAST_PLAYED_STYLE_AGO:
            _len = strlcpy(s,
                  msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_TIMEDATE_AGO),
                  len);
            break;
      }
   }

   /* Change date separator, if required */
   setting_set_string_representation_timedate_date_separator(s);
   return _len;
}

static size_t setting_get_string_representation_uint_playlist_entry_action(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting ? setting_copy_message(*setting->value.target.unsigned_integer
         ? MENU_ENUM_LABEL_VALUE_PLAYLIST_SHOW_OPTIONS
         : MENU_ENUM_LABEL_VALUE_PLAYLIST_RUN_CONTENT, s, len) : 0;
}

static size_t setting_get_string_representation_uint_playlist_inline_core_display_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PLAYLIST_INLINE_CORE_DISPLAY_HIST_FAV:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_INLINE_CORE_DISPLAY_HIST_FAV;
            break;
         case PLAYLIST_INLINE_CORE_DISPLAY_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_INLINE_CORE_DISPLAY_ALWAYS;
            break;
         case PLAYLIST_INLINE_CORE_DISPLAY_NEVER:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_INLINE_CORE_DISPLAY_NEVER;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_file_browser_sort(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums labels[] = {
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_NAME,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_DATE,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_SIZE,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_TYPE
   };
   unsigned value = setting ? *setting->value.target.unsigned_integer : 0;
   return strlcpy(s, msg_hash_to_str(labels[value < MENU_BROWSER_SORT_LAST ? value : 0]), len);
}

static size_t setting_get_string_representation_uint_menu_file_browser_tile_density(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums label = MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_STANDARD;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case MENU_TILE_DENSITY_AUTO:
         label = MENU_ENUM_LABEL_VALUE_AUTO;
         break;
      case MENU_TILE_DENSITY_COMPACT:
         label = MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_COMPACT;
         break;
      case MENU_TILE_DENSITY_LARGE:
         label = MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_LARGE;
         break;
   }
   return setting_copy_message( label, s, len);
}

static size_t setting_get_string_representation_uint_remote_video(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, msg_hash_to_str(*setting->value.target.unsigned_integer
            ? MENU_ENUM_LABEL_VALUE_REMOTE_VIDEO_STREAM
            : MENU_ENUM_LABEL_VALUE_REMOTE_VIDEO_DOWNLOAD), len);
}

static size_t setting_get_string_representation_uint_menu_file_browser_view(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, msg_hash_to_str(
            *setting->value.target.unsigned_integer == MENU_FILE_BROWSER_VIEW_TILES
            ? MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_VIEW_TILES
            : MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_VIEW_LIST), len);
}

static size_t setting_get_string_representation_uint_menu_file_browser_extension_display(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_EXTENSION_DISPLAY_ALWAYS;
            break;
         case MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY:
            msg = MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_EXTENSION_DISPLAY_DUPLICATES_ONLY;
            break;
         case MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER:
            msg = MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_EXTENSION_DISPLAY_NEVER;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_playlist_entry_remove_enable(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PLAYLIST_ENTRY_REMOVE_ENABLE_HIST_FAV:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_ENTRY_REMOVE_ENABLE_HIST_FAV;
            break;
         case PLAYLIST_ENTRY_REMOVE_ENABLE_ALL:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_ENTRY_REMOVE_ENABLE_ALL;
            break;
         case PLAYLIST_ENTRY_REMOVE_ENABLE_NONE:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLIST_ENTRY_REMOVE_ENABLE_NONE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#ifdef _3DS
static size_t setting_get_string_representation_uint_video_3ds_display_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case CTR_VIDEO_MODE_3D:
            msg = MENU_ENUM_LABEL_VALUE_CTR_VIDEO_MODE_3D;
            break;
         case CTR_VIDEO_MODE_2D:
            msg = MENU_ENUM_LABEL_VALUE_CTR_VIDEO_MODE_2D;
            break;
         case CTR_VIDEO_MODE_2D_400X240:
            msg = MENU_ENUM_LABEL_VALUE_CTR_VIDEO_MODE_2D_400X240;
            break;
         case CTR_VIDEO_MODE_2D_800X240:
            msg = MENU_ENUM_LABEL_VALUE_CTR_VIDEO_MODE_2D_800X240;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

#if defined(DINGUX)
static size_t setting_get_string_representation_uint_video_dingux_ipu_filter_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case DINGUX_IPU_FILTER_BICUBIC:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_IPU_FILTER_BICUBIC;
            break;
         case DINGUX_IPU_FILTER_BILINEAR:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_IPU_FILTER_BILINEAR;
            break;
         case DINGUX_IPU_FILTER_NEAREST:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_IPU_FILTER_NEAREST;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#if defined(DINGUX_BETA)
static size_t setting_get_string_representation_uint_video_dingux_refresh_rate(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case DINGUX_REFRESH_RATE_60HZ:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_REFRESH_RATE_60HZ, s, len);
         case DINGUX_REFRESH_RATE_50HZ:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_REFRESH_RATE_50HZ, s, len);
      }
   }
   return 0;
}
#endif

#if defined(RS90) || defined(MIYOO)
static size_t setting_get_string_representation_uint_video_dingux_rs90_softfilter_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case DINGUX_RS90_SOFTFILTER_POINT:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_RS90_SOFTFILTER_POINT, s, len);
         case DINGUX_RS90_SOFTFILTER_BRESENHAM_HORZ:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_DINGUX_RS90_SOFTFILTER_BRESENHAM_HORZ, s, len);
      }
   }
   return 0;
}
#endif
#endif

static size_t setting_get_string_representation_uint_input_auto_game_focus(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case AUTO_GAME_FOCUS_OFF:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_AUTO_GAME_FOCUS_OFF;
            break;
         case AUTO_GAME_FOCUS_ON:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_AUTO_GAME_FOCUS_ON;
            break;
         case AUTO_GAME_FOCUS_DETECT:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_AUTO_GAME_FOCUS_DETECT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#ifdef HAVE_CLOUDSYNC
static size_t setting_get_string_representation_uint_cloud_sync_sync_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case CLOUD_SYNC_MODE_AUTOMATIC:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_CLOUD_SYNC_SYNC_MODE_AUTOMATIC, s, len);
         case CLOUD_SYNC_MODE_MANUAL:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_CLOUD_SYNC_SYNC_MODE_MANUAL, s, len);
      }
   }
   return 0;
}
#endif

#if defined(HAVE_OVERLAY)
static size_t setting_get_string_representation_uint_osk_theme(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums themes[] = {
      MENU_ENUM_LABEL_VALUE_OSK_THEME_CLASSIC,
      MENU_ENUM_LABEL_VALUE_OSK_THEME_DARK,
      MENU_ENUM_LABEL_VALUE_OSK_THEME_LIGHT,
      MENU_ENUM_LABEL_VALUE_OSK_THEME_TRANSLUCENT
   };
   unsigned value = setting ? *setting->value.target.unsigned_integer : 0;
   return setting_copy_message(themes[value < ARRAY_SIZE(themes) ? value : 0], s, len);
}

static size_t setting_get_string_representation_uint_input_overlay_show_inputs(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case OVERLAY_SHOW_INPUT_NONE:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case OVERLAY_SHOW_INPUT_TOUCHED:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_SHOW_INPUTS_TOUCHED;
            break;
         case OVERLAY_SHOW_INPUT_PHYSICAL:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_SHOW_INPUTS_PHYSICAL;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_input_overlay_show_inputs_port(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_format_uint(s, len,
            *setting->value.target.unsigned_integer + 1);
   return 0;
}

static size_t setting_get_string_representation_overlay_lightgun_port(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      if (*setting->value.target.integer < 0)
         return setting_copy_message(
               MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_LIGHTGUN_PORT_ANY, s, len);
      return setting_format_int(s, len, *setting->value.target.integer + 1);
   }
   return 0;
}

static size_t setting_get_string_representation_overlay_lightgun_action(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case OVERLAY_LIGHTGUN_ACTION_NONE:
            msg = MENU_ENUM_LABEL_VALUE_NONE;
            break;
         case OVERLAY_LIGHTGUN_ACTION_TRIGGER:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_TRIGGER;
            break;
         case OVERLAY_LIGHTGUN_ACTION_RELOAD:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_RELOAD;
            break;
         case OVERLAY_LIGHTGUN_ACTION_AUX_A:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_A;
            break;
         case OVERLAY_LIGHTGUN_ACTION_AUX_B:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_B;
            break;
         case OVERLAY_LIGHTGUN_ACTION_AUX_C:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_AUX_C;
            break;
         case OVERLAY_LIGHTGUN_ACTION_SELECT:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_SELECT;
            break;
         case OVERLAY_LIGHTGUN_ACTION_START:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_START;
            break;
         case OVERLAY_LIGHTGUN_ACTION_DPAD_UP:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_UP;
            break;
         case OVERLAY_LIGHTGUN_ACTION_DPAD_DOWN:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_DOWN;
            break;
         case OVERLAY_LIGHTGUN_ACTION_DPAD_LEFT:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_LEFT;
            break;
         case OVERLAY_LIGHTGUN_ACTION_DPAD_RIGHT:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_LIGHTGUN_DPAD_RIGHT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_overlay_mouse_btn(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case OVERLAY_MOUSE_BTN_NONE:
            msg = MENU_ENUM_LABEL_VALUE_NONE;
            break;
         case OVERLAY_MOUSE_BTN_LMB:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_LEFT;
            break;
         case OVERLAY_MOUSE_BTN_RMB:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_RIGHT;
            break;
         case OVERLAY_MOUSE_BTN_MMB:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_MIDDLE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }

   return 0;
}
#endif

/* A protected driver is such that the user cannot set to "null" using the UI.
 * Can prevent the user from locking him/herself out of the program. */
static bool setting_is_protected_driver(rarch_setting_t *setting)
{
   if (setting)
   {
      switch (setting->enum_idx)
      {
         case MENU_ENUM_LABEL_INPUT_DRIVER:
         case MENU_ENUM_LABEL_JOYPAD_DRIVER:
         case MENU_ENUM_LABEL_VIDEO_DRIVER:
         case MENU_ENUM_LABEL_MENU_DRIVER:
            return true;
         default:
            break;
      }
   }

   return false;
}

static int setting_action_left_analog_dpad_mode(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t *settings = config_get_ptr();
   unsigned port        = 0;

   if (!setting)
      return -1;

   port = setting->index_offset;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   settings->uints.input_analog_dpad_mode[port] =
      (settings->uints.input_analog_dpad_mode[port] + ANALOG_DPAD_LAST - 1)
      % ANALOG_DPAD_LAST;

   return 0;
}

unsigned libretro_device_get_size(unsigned *devices, size_t devices_size, unsigned port)
{
   unsigned types                           = 0;
   const struct retro_controller_info *desc = NULL;
   rarch_system_info_t            *sys_info = &runloop_state_get_ptr()->system;

   devices[types++]                         = RETRO_DEVICE_NONE;
   devices[types++]                         = RETRO_DEVICE_JOYPAD;

   if (sys_info)
   {
      if (port < sys_info->ports.size)
         desc = &sys_info->ports.data[port];
   }

   if (desc)
   {
      unsigned i;
      for (i = 0; i < desc->num_types; i++)
      {
         unsigned id = desc->types[i].id;
         if (types < devices_size &&
               id != RETRO_DEVICE_NONE &&
               id != RETRO_DEVICE_JOYPAD)
            devices[types++] = id;
      }
   }

   return types;
}

void menu_setting_libretro_device_set(unsigned port, unsigned device)
{
   retro_ctx_controller_info_t pad;
   input_config_set_device(port, device);
   pad.port   = port;
   pad.device = device;
   core_set_controller_port_device(&pad);
}

const char *menu_setting_libretro_device_name(unsigned port,
      unsigned device)
{
   const struct retro_controller_description *desc = NULL;
   const char *name              = NULL;
   rarch_system_info_t *sys_info = &runloop_state_get_ptr()->system;
   if (port < sys_info->ports.size)
      desc = libretro_find_controller_description(
            &sys_info->ports.data[port], device);
   if (desc)
      name = desc->desc;
   if (!name)
   {
      /* Find generic name. */
      switch (device)
      {
         case RETRO_DEVICE_NONE:
            name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE);
            break;
         case RETRO_DEVICE_JOYPAD:
            name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RETROPAD);
            break;
         case RETRO_DEVICE_ANALOG:
            name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RETROPAD_WITH_ANALOG);
            break;
         default:
            name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN);
            break;
      }
   }
   return name ? name : "";
}

static int setting_action_left_libretro_device_type(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   unsigned current_device, current_idx, i, devices[128],
            types = 0, port = 0;
   struct menu_state *menu_st     = menu_state_get_ptr();

   if (!setting)
      return -1;

   port           = setting->index_offset;
   types          = libretro_device_get_size(devices, ARRAY_SIZE(devices), port);
   current_device = input_config_get_device(port);
   current_idx    = 0;
   for (i = 0; i < types; i++)
   {
      if (current_device != devices[i])
         continue;

      current_idx = i;
      break;
   }

   current_device = devices
      [(current_idx + types - 1) % types];

   menu_setting_libretro_device_set(port, current_device);

   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

/* Port Controls has no Device Type entry while the port is mapped to
 * 'None', so Mapped Port is one entry higher: the cursor follows it. */
static void setting_input_remap_port_follow(struct menu_state *menu_st,
      unsigned was, unsigned now)
{
   if (now >= MAX_USERS && was < MAX_USERS)
   {
      if (menu_st->selection_ptr)
         menu_st->selection_ptr--;
   }
   else if (was >= MAX_USERS && now < MAX_USERS)
      menu_st->selection_ptr++;
}

static int setting_action_left_input_remap_port(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned port              = 0;
   unsigned was;
   settings_t *settings       = config_get_ptr();

   if (!setting)
      return -1;

   port = setting->index_offset;
   was  = input_remapping_user_port(port);

   /* MAX_USERS is 'None', between the last port and the first */
   if (settings->uints.input_remap_ports[port] > 0)
      settings->uints.input_remap_ports[port]--;
   else
      settings->uints.input_remap_ports[port] = MAX_USERS;
   setting_input_remap_port_follow(menu_st, was,
         input_remapping_user_port(port));
   input_first_press_set_by_hand(port);

   /* Must be called whenever settings->uints.input_remap_ports
    * is modified */
   input_remapping_update_port_map();

   /* Changing mapped port may leave a core port unused;
    * reinitialise controllers to ensure that any such
    * ports are set to 'RETRO_DEVICE_NONE' */
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);

   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_uint_action_left_crt_switch_resolution_super(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   switch (*setting->value.target.unsigned_integer)
   {
      case 0:
         *setting->value.target.unsigned_integer = 3840;
         break;
      case 1: /* for dynamic super resolution switching - best fit */
         *setting->value.target.unsigned_integer = 0;
         break;
      case 1920:
         *setting->value.target.unsigned_integer = 1;
         break;
      case 2560:
         *setting->value.target.unsigned_integer = 1920;
         break;
      case 3840:
         *setting->value.target.unsigned_integer = 2560;
         break;
   }

   return 0;
}

static bool setting_action_input_device_index_prevent(
      rarch_setting_t *setting, settings_t *settings, unsigned p, unsigned p_new)
{
   /* Prevent accidental port 1 device index removal */
   if (setting->index_offset == 0)
   {
      const char *name_cur = input_config_get_device_name(setting->index_offset);
      const char *name_new = input_config_get_device_name(p_new);
      if (     p == setting->index_offset
            && name_cur && *name_cur
            && (!name_new || !*name_new))
         return true;
   }
   return false;
}

static int setting_action_left_input_device_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;
   unsigned p_new            = 0;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_joypad_index[setting->index_offset];

   if (*p)
      p_new = *p - 1;
   else
      p_new = MAX_INPUT_DEVICES - 1;

   if (setting_action_input_device_index_prevent(setting, settings, *p, p_new))
      return 0;

   *p = p_new;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_action_left_input_device_reservation_type(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_device_reservation_type[setting->index_offset];

   if (*p)
      (*p)--;
   else
      *p = INPUT_DEVICE_RESERVATION_LAST - 1;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}


static int setting_action_left_input_mouse_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_mouse_index[setting->index_offset];

   /* to the mouse before: an index Mouse Index does not offer - one
    * with no mouse, or with something that is not one - is passed
    * over */
   {
      unsigned tries;
      for (tries = 0; tries < MAX_INPUT_DEVICES; tries++)
      {
         if (*p)
            (*p)--;
         else
            *p = MAX_INPUT_DEVICES - 1;
         if (input_config_mouse_offered(*p))
            break;
      }
   }

   /* the port is pinned to the mouse chosen, not to its number */
   input_mouse_pin_from_index(setting->index_offset, true);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

/* Keyboard Index: 0 is every keyboard as one, N the Nth keyboard the
 * input driver lists. Left and right go through the ones there are. */
static unsigned setting_input_keyboard_count(void)
{
   unsigned n = 0;
   while (n < MAX_INPUT_DEVICES && input_config_get_keyboard_display_name(n))
      n++;
   return n;
}

static int setting_action_left_input_keyboard_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;
   unsigned n                = setting_input_keyboard_count();

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_keyboard_index[setting->index_offset];

   if (*p > n)
      *p = n;
   else if (*p)
      (*p)--;
   else
      *p = n;

   /* the port is pinned to the keyboard chosen, not to its number */
   input_keyboard_pin_from_index(setting->index_offset);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_uint_action_left_custom_vp_width(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   settings_t                 *settings = config_get_ptr();
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned width                 = VIDEO_SCALE_W(custom->dims);

   if (!settings || !av_info)
      return -1;

   if (width <= setting->aux.range.min)
      width = setting->aux.range.min;
   else if (settings->bools.video_scale_integer)
   {
      struct retro_game_geometry *geom = (struct retro_game_geometry*)
         &av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
      {
         if (width > geom->base_height)
            width -= geom->base_height;

         if (width < geom->base_height)
            width  = geom->base_height;
      }
      else
      {
         if (width > geom->base_width)
            width -= geom->base_width;

         if (width < geom->base_width)
            width  = geom->base_width;
      }
   }
   else
      width -= 1;

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_W(custom->dims, width);

   return 0;
}

static int setting_uint_action_left_custom_vp_height(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   settings_t                 *settings = config_get_ptr();
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned height                = VIDEO_SCALE_H(custom->dims);

   if (!settings || !av_info)
      return -1;

   if (height <= setting->aux.range.min)
      height = setting->aux.range.min;
   else if (settings->bools.video_scale_integer)
   {
      struct retro_game_geometry *geom =
         (struct retro_game_geometry*)&av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
      {
         if (height > geom->base_width)
            height -= geom->base_width;

         if (height < geom->base_width)
            height  = geom->base_width;
      }
      else
      {
         if (height > geom->base_height)
            height -= geom->base_height;

         if (height < geom->base_height)
            height  = geom->base_height;
      }
   }
   else
      height -= 1;

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_H(custom->dims, height);

   return 0;
}

static int setting_camera_device_step(rarch_setting_t *setting, bool next)
{
#ifdef HAVE_DSHOW_CAMERA
   const char *driver = config_get_ptr()->arrays.camera_driver;
   char *device = setting->value.target.string;
#ifdef HAVE_MF_CAMERA
   if (string_is_equal(driver, "mf"))
      camera_mf_step(device, setting->size, next);
   else
#endif
#ifdef HAVE_THREADS
   if (string_is_equal(driver, "ps3eye"))
      camera_ps3eye_step(device, setting->size, next);
   else
#endif
   if (string_is_equal(driver, "dshow") || string_is_equal(driver, "ffmpeg"))
      camera_dshow_step(device, setting->size, next, string_is_equal(driver, "ffmpeg"));
#else
   (void)setting;
   (void)next;
#endif
   return 0;
}

static int setting_camera_device_left(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   return setting_camera_device_step(setting, false);
}

static int setting_camera_device_right(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   return setting_camera_device_step(setting, true);
}

#if !defined(RARCH_CONSOLE)
static int setting_string_action_left_audio_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   const char *name = audio_driver_step_device(setting->value.target.string, false);
   if (!name)
      return -1;
   strlcpy(setting->value.target.string, name, setting->size);
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   return 0;
}

#ifdef HAVE_MICROPHONE
static int setting_string_action_left_microphone_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   const char *name = microphone_driver_step_device(setting->value.target.string, false);
   if (!name)
      return -1;
   strlcpy(setting->value.target.string, name, setting->size);
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   return 0;
}
#endif
#endif

static int setting_string_action_left_driver(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   driver_ctx_info_t drv;
   bool success = false;

   if (!setting)
      return -1;

   drv.label = setting->name;
   drv.s     = setting->value.target.string;
   drv.len   = setting->size;

   /* Find the previous driver in the array of drivers.
    * If the driver is protected, keep finding more previous drivers while the
    * driver is null or until there are no more previous drivers. */
   success = driver_ctl(RARCH_DRIVER_CTL_FIND_PREV, &drv);
   if (setting_is_protected_driver(setting))
   {
      while (    success
             &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
             && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_PREV, &drv)));
   }

   if (!success)
   {
      settings_t                   *settings = config_get_ptr();
      bool menu_navigation_wraparound_enable = settings ? settings->bools.menu_navigation_wraparound_enable: false;

      if (menu_navigation_wraparound_enable)
      {
         /* If wraparound is enabled, find the LAST driver in the array of drivers.
          * If the driver is protected, find the previous driver and keep finding more
          * previous drivers while the driver is null or until there are no more previous drivers. */
         drv.label = setting->name;
         drv.s     = setting->value.target.string;
         drv.len   = setting->size;
         success = driver_ctl(RARCH_DRIVER_CTL_FIND_LAST, &drv);
         if (setting_is_protected_driver(setting))
         {
            while (    success
                   &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
                   && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_PREV, &drv)));
         }
      }
      else if (setting_is_protected_driver(setting))
      {
         /* If wraparound is disabled and if the driver is protected,
          * find the next driver in the array of drivers and keep finding more
          * next drivers while the driver is null or until there are no more next drivers. */
         success = driver_ctl(RARCH_DRIVER_CTL_FIND_NEXT, &drv);
         while (    success
                &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
                && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_NEXT, &drv)));
      }
   }

   if (setting->actions->change)
      setting->actions->change(setting);

   return 0;
}

#ifdef HAVE_NETWORKING
static int setting_string_action_ok_netplay_mitm_server(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char enum_idx[16];

   if (!setting)
      return -1;

   snprintf(enum_idx, sizeof(enum_idx), "%d", setting->enum_idx);

   generic_action_ok_displaylist_push(
      enum_idx,
      NULL, NULL, 0, idx, 0,
      ACTION_OK_DL_DROPDOWN_BOX_LIST_NETPLAY_MITM_SERVER);

   return 0;
}

static int setting_string_action_left_netplay_mitm_server(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   size_t i;
   char *netplay_mitm_server;
   ssize_t offset = -1;

   if (!setting)
      return -1;

   netplay_mitm_server = setting->value.target.string;

   for (i = 0; i < ARRAY_SIZE(netplay_mitm_server_list); i++)
   {
      const mitm_server_t *server = &netplay_mitm_server_list[i];

      if (string_is_equal(server->name, netplay_mitm_server))
      {
         if (i > 0)
            offset = i - 1;
         else if (wraparound)
            offset = ARRAY_SIZE(netplay_mitm_server_list) - 1;
         else
            offset = i;

         break;
      }
   }

   if (offset < 0)
      offset = 0;

   strlcpy(netplay_mitm_server, netplay_mitm_server_list[offset].name,
      setting->size);

   return 0;
}

static int setting_string_action_right_netplay_mitm_server(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   size_t i;
   char *netplay_mitm_server;
   ssize_t offset = -1;

   if (!setting)
      return -1;

   netplay_mitm_server = setting->value.target.string;

   for (i = 0; i < ARRAY_SIZE(netplay_mitm_server_list); i++)
   {
      const mitm_server_t *server = &netplay_mitm_server_list[i];

      if (string_is_equal(server->name, netplay_mitm_server))
      {
         if (i < (ARRAY_SIZE(netplay_mitm_server_list) - 1))
            offset = i + 1;
         else if (wraparound)
            offset = 0;
         else
            offset = i;

         break;
      }
   }

   if (offset < 0)
      offset = ARRAY_SIZE(netplay_mitm_server_list) - 1;

   strlcpy(netplay_mitm_server, netplay_mitm_server_list[offset].name,
      setting->size);

   return 0;
}
#endif

static int setting_uint_action_right_crt_switch_resolution_super(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   if (!setting)
      return -1;

   switch (*setting->value.target.unsigned_integer)
   {
      case 0:
         *setting->value.target.unsigned_integer = 1;
         break;
      case 1: /* for dynamic super resolution switching - best fit */
         *setting->value.target.unsigned_integer = 1920;
         break;
      case 1920:
         *setting->value.target.unsigned_integer = 2560;
         break;
      case 2560:
         *setting->value.target.unsigned_integer = 3840;
         break;
      case 3840:
         *setting->value.target.unsigned_integer = 0;
         break;
   }

   return 0;
}

static int setting_uint_action_right_custom_vp_width(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t                 *settings = config_get_ptr();
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned width                 = VIDEO_SCALE_W(custom->dims);

   if (!settings || !av_info)
      return -1;

   if (width >= setting->aux.range.max)
      width = setting->aux.range.max;
   else if (settings->bools.video_scale_integer)
   {
      struct retro_game_geometry *geom = (struct retro_game_geometry*)
         &av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
         width += geom->base_height;
      else
         width += geom->base_width;
   }
   else
      width += 1;

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_W(custom->dims, width);

   return 0;
}

static int setting_uint_action_right_custom_vp_height(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   settings_t                 *settings = config_get_ptr();
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned height                = VIDEO_SCALE_H(custom->dims);

   if (!av_info)
      return -1;

   if (height >= setting->aux.range.max)
      height = setting->aux.range.max;
   else if (settings->bools.video_scale_integer)
   {
      struct retro_game_geometry *geom = (struct retro_game_geometry*)
         &av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
         height += geom->base_width;
      else
         height += geom->base_height;
   }
   else
      height += 1;

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_H(custom->dims, height);

   return 0;
}

#if !defined(RARCH_CONSOLE)
static int setting_string_action_right_audio_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   const char *name = audio_driver_step_device(setting->value.target.string, true);
   if (!name)
      return -1;
   strlcpy(setting->value.target.string, name, setting->size);
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   return 0;
}

#ifdef HAVE_MICROPHONE
static int setting_string_action_right_microphone_device(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   const char *name = microphone_driver_step_device(setting->value.target.string, true);
   if (!name)
      return -1;
   strlcpy(setting->value.target.string, name, setting->size);
   command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
   return 0;
}
#endif
#endif

static int setting_string_action_right_driver(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   driver_ctx_info_t drv;
   bool success = false;

   if (!setting)
      return -1;

   drv.label = setting->name;
   drv.s     = setting->value.target.string;
   drv.len   = setting->size;

   /* Find the next driver in the array of drivers.
    * If the driver is protected, keep finding next drivers while the
    * driver is null or until there are no more next drivers. */
   success = driver_ctl(RARCH_DRIVER_CTL_FIND_NEXT, &drv);
   if (setting_is_protected_driver(setting))
   {
      while (    success
             &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
             && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_NEXT, &drv)));
   }

   if (!success)
   {
      settings_t                   *settings = config_get_ptr();
      bool menu_navigation_wraparound_enable = settings->bools.menu_navigation_wraparound_enable;

      if (menu_navigation_wraparound_enable)
      {
         /* If wraparound is enabled, find the first driver in the array of drivers.
          * If the driver is protected, find the next driver and keep finding more
          * next drivers while the driver is null or until there are no more next drivers. */
         drv.label = setting->name;
         drv.s     = setting->value.target.string;
         drv.len   = setting->size;
         success = driver_ctl(RARCH_DRIVER_CTL_FIND_FIRST, &drv);
         if (setting_is_protected_driver(setting))
         {
            while (    success
                   &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
                   && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_NEXT, &drv)));
         }
      }
      else if (setting_is_protected_driver(setting))
      {
         /* If wraparound is disabled and if the driver is protected,
          * find the previous driver in the array of drivers and keep finding more
          * previous drivers while the driver is null or until there are no more previous drivers. */
         success = driver_ctl(RARCH_DRIVER_CTL_FIND_PREV, &drv);
         while (    success
                &&  memcmp(drv.s, "null", 4) == 0 && drv.s[4] == '\0'
                && (success = driver_ctl(RARCH_DRIVER_CTL_FIND_PREV, &drv)));
      }
   }

   if (setting->actions->change)
      setting->actions->change(setting);

   return 0;
}

#if !defined(RARCH_CONSOLE)
static int setting_step_midi_device(rarch_setting_t *setting,
      const struct midi_device_names *names, bool next)
{
   if (names && names->count > 1)
   {
      int i = midi_device_names_find(names, setting->value.target.string) + (next ? 1 : -1);
      const char *name;
      if (i == -1)
         i = (int)names->count - 1;
      else if (i == (int)names->count)
         i = 0;
      if (i >= 0 && (name = midi_device_name_at(names, i)))
      {
         strlcpy(setting->value.target.string, name, setting->size);
         return 0;
      }
   }
   command_event(CMD_EVENT_AUDIO_REINIT, NULL);
   return -1;
}

static int setting_string_action_left_midi_input(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_step_midi_device(setting, midi_driver_get_avail_inputs(), false);
}

static int setting_string_action_right_midi_input(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_step_midi_device(setting, midi_driver_get_avail_inputs(), true);
}

static int setting_string_action_left_midi_output(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_step_midi_device(setting, midi_driver_get_avail_outputs(), false);
}

static int setting_string_action_right_midi_output(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_step_midi_device(setting, midi_driver_get_avail_outputs(), true);
}

#endif

#ifdef HAVE_CHEATS
static size_t setting_get_string_representation_uint_cheat_exact(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, msg_hash_to_str(MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT_VAL),
            *setting->value.target.unsigned_integer, *setting->value.target.unsigned_integer);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_lt(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_LT_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_gt(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_GT_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_lte(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_LTE_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_gte(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_GTE_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_eq(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_EQ_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_neq(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return setting_copy_message( MENU_ENUM_LABEL_CHEAT_SEARCH_NEQ_VAL, s, len);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_eqplus(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, msg_hash_to_str(MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS_VAL),
            *setting->value.target.unsigned_integer, *setting->value.target.unsigned_integer);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_eqminus(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, msg_hash_to_str(MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS_VAL),
            *setting->value.target.unsigned_integer, *setting->value.target.unsigned_integer);
   return 0;
}

static size_t setting_get_string_representation_uint_cheat_browse_address(
      rarch_setting_t *setting, char *s, size_t len)
{
   size_t _len = 0;
   unsigned int address      = cheat_manager_state.browse_address;
   unsigned int address_mask = 0;
   unsigned int prev_val     = 0;
   unsigned int curr_val     = 0;

   if (setting)
      _len = snprintf(s, len, msg_hash_to_str(
               MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS_VAL),
            *setting->value.target.unsigned_integer,
            *setting->value.target.unsigned_integer);
   cheat_manager_match_action(CHEAT_MATCH_ACTION_TYPE_BROWSE,
         cheat_manager_state.match_idx, &address, &address_mask,
         &prev_val, &curr_val);
   _len = snprintf(s, len, "Prev: %u Curr: %u", prev_val, curr_val);
   return _len;
}
#endif

#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
static size_t setting_get_string_representation_video_shader_compiler(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, *setting->value.target.unsigned_integer
         ? "glslang + SPIRV-Cross" : "rslc", len);
}
#endif

static size_t setting_get_string_representation_video_swap_interval(rarch_setting_t *setting,
      char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_SWAP_INTERVAL_AUTO, s, len);
   return setting_format_uint(s, len, *setting->value.target.unsigned_integer);
}

#ifdef HAVE_VIDEO_FILTER
static size_t setting_get_string_representation_uint_video_filter_threads(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
   return setting_format_uint(s, len, *setting->value.target.unsigned_integer);
}
#endif

/* Black frame insertion counts extra frames, shader subframes count
 * the original frame too. Both show the same three refresh rates. */
static VIDEO_NOINLINE size_t setting_format_refresh_rates(
      rarch_setting_t *setting, char *s, size_t len, unsigned extra)
{
   unsigned value, frames;
   size_t n;
   if (!setting)
      return 0;
   value = *setting->value.target.unsigned_integer;
   frames = value + extra;
   if (frames == 1)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);

   n = setting_format_unit(s, len, value, " (", false);
   n = setting_append_unit(s, len, n, frames * 50, "/50, ");
   n = setting_append_unit(s, len, n, frames * 60, "/60, ");
   return setting_append_unit(s, len, n, frames * 70, "/70 Hz)");
}

static size_t setting_get_string_representation_black_frame_insertion(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting_format_refresh_rates(setting, s, len, 1);
}

static size_t setting_get_string_representation_shader_subframes(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting_format_refresh_rates(setting, s, len, 0);
}

static size_t setting_get_string_representation_video_frame_delay(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   unsigned value, delay;
   bool automatic;

   if (!setting || !settings)
      return 0;

   value = *setting->value.target.unsigned_integer;
   automatic = settings->bools.video_frame_delay_auto;
   delay = value < 20 ? value
         : (unsigned)(1 / settings->floats.video_refresh_rate * 1000 * (value / 100.0f));

   /* Only the automatic setting outside the dropdown shows effective delay. */
   if (automatic)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      if (!stack || !stack->size || !string_is_equal(
               stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR))
      {
         unsigned effective = video_state_get_ptr()->frame_delay_effective;
         const char *label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_FRAME_DELAY_EFFECTIVE);
         if (!value)
            return snprintf(s, len, "%s (%ums %s)",
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_FRAME_DELAY_AUTOMATIC),
                  effective, label);
         if (value >= 20)
            return snprintf(s, len, "%u%% (%ums, %ums %s)",
                  value, delay, effective, label);
         return snprintf(s, len, "%ums (%ums %s)", value, effective, label);
      }
   }

   if (!value)
      return setting_copy_message(automatic
            ? MENU_ENUM_LABEL_VALUE_VIDEO_FRAME_DELAY_AUTOMATIC
            : MENU_ENUM_LABEL_VALUE_OFF, s, len);
   if (value < 20)
      return setting_format_unit(s, len, value, "ms", false);
   {
      size_t n = setting_format_unit(s, len, value, "% (", false);
      return setting_append_unit(s, len, n, delay, "ms)");
   }
}

static size_t setting_get_string_representation_uint_video_fse_negotiation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_FSE_RELAXED:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_FSE_RELAXED, s, len);
         case VIDEO_FSE_FORCED:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_VIDEO_FSE_FORCED, s, len);
      }
   }
   return 0;
}

static int setting_video_hw_decode_step(rarch_setting_t *setting, bool forward)
{
   unsigned value, attempts;
   if (!setting) return -1;
   value = setting_uint_get(setting);
   for (attempts = 0; attempts < VIDEO_HW_DECODE_LAST; attempts++)
   {
      value = forward ? (value + 1) % VIDEO_HW_DECODE_LAST
         : (value + VIDEO_HW_DECODE_LAST - 1) % VIDEO_HW_DECODE_LAST;
      if (video_driver_hw_decode_offered(value))
      {
         setting_uint_set(setting, value);
         return 0;
      }
   }
   return -1;
}

static int setting_video_hw_decode_left(rarch_setting_t *setting, size_t idx, bool wraparound)
{
   (void)idx; (void)wraparound;
   return setting_video_hw_decode_step(setting, false);
}

static int setting_video_hw_decode_right(rarch_setting_t *setting, size_t idx, bool wraparound)
{
   (void)idx; (void)wraparound;
   return setting_video_hw_decode_step(setting, true);
}

static size_t setting_get_string_representation_uint_video_hw_decode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_HW_DECODE_OFF:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
         case VIDEO_HW_DECODE_VULKAN:
            return strlcpy(s, "Vulkan Video", len);
         case VIDEO_HW_DECODE_D3D11VA:
            return strlcpy(s, "D3D11VA", len);
         case VIDEO_HW_DECODE_NVDEC:
            return strlcpy(s, "NVDEC", len);
         case VIDEO_HW_DECODE_VIDEOTOOLBOX:
            return strlcpy(s, "VideoToolbox", len);
         case VIDEO_HW_DECODE_VAAPI:
            return strlcpy(s, "VA-API", len);
         case VIDEO_HW_DECODE_MEDIACODEC:
            return strlcpy(s, "MediaCodec", len);
         case VIDEO_HW_DECODE_AUTO:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_AUTO, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_rotation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_ROTATION_NORMAL:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_NORMAL;
            break;
         case VIDEO_ROTATION_90_DEG:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_90_DEG;
            break;
         case VIDEO_ROTATION_180_DEG:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_180_DEG;
            break;
         case VIDEO_ROTATION_270_DEG:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_270_DEG;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_screen_orientation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case ORIENTATION_NORMAL:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ORIENTATION_NORMAL;
            break;
         case ORIENTATION_VERTICAL:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ORIENTATION_VERTICAL;
            break;
         case ORIENTATION_FLIPPED:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ORIENTATION_FLIPPED;
            break;
         case ORIENTATION_FLIPPED_ROTATED:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_ORIENTATION_FLIPPED_ROTATED;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_aspect_ratio_index(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return strlcpy(s,
            aspectratio_lut[*setting->value.target.unsigned_integer].name,
            len);
   return 0;
}

static size_t setting_get_string_representation_uint_crt_switch_resolutions(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case CRT_SWITCH_NONE:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
         case CRT_SWITCH_15KHZ:
            return strlcpy_lit(s, "15 KHz", len);
         case CRT_SWITCH_31KHZ:
            return strlcpy_lit(s, "31 KHz, Standard", len);
         case CRT_SWITCH_32_120:
            return strlcpy_lit(s, "31 KHz, 120Hz", len);
         case CRT_SWITCH_INI:
            return strlcpy_lit(s, "Custom (switchres.ini)", len);
         case CRT_SWITCH_EDID:
            return strlcpy_lit(s, "Match Display (EDID)", len);
         case CRT_SWITCH_LCD:
            return strlcpy_lit(s, "Match Refresh Only", len);
      }
   }
   return 0;
}

#ifdef HAVE_MODELINE
static int setting_action_crt_switch_write_edid(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   char path[PATH_MAX_LENGTH];
   char msg[PATH_MAX_LENGTH + 64];
   size_t _len;
   if (crt_switch_write_edid(path, sizeof(path)))
      _len = snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_CRT_SWITCH_EDID_WRITTEN), path);
   else
      _len = strlcpy(msg, msg_hash_to_str(MSG_CRT_SWITCH_EDID_FAILED), sizeof(msg));
   runloop_msg_queue_push(msg, _len, 1, 240, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_menu_frame_rate(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_FRAME_RATE_DISPLAY:
            return setting_copy_message( MSG_MENU_FRAME_RATE_DISPLAY, s, len);
         case MENU_FRAME_RATE_CONTENT:
            return setting_copy_message( MSG_MENU_FRAME_RATE_CONTENT, s, len);
      }
   }
   return 0;
}

#ifdef HAVE_TEMPORAL_UPSCALER
static size_t setting_get_string_representation_uint_video_temporal_upscaler_quality(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums names[VIDEO_TEMPORAL_UPSCALER_QUALITY_LAST] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_AUTO,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_NATIVE,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_QUALITY,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_BALANCED,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_PERFORMANCE,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_QUALITY_ULTRA_PERFORMANCE
   };
   if (setting)
   {
      unsigned q = *setting->value.target.unsigned_integer;
      if (q >= VIDEO_TEMPORAL_UPSCALER_QUALITY_LAST)
         q = VIDEO_TEMPORAL_UPSCALER_QUALITY_AUTO;
      return strlcpy(s, msg_hash_to_str(names[q]), len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_temporal_upscaler_preset(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums names[VIDEO_TEMPORAL_UPSCALER_PRESET_LAST] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_DEFAULT,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_A,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_B,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_C,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_D,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_E,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_F,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_G,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_H,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_I,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_J,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_K,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_L,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_M,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_N,
      MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_O
   };
   if (setting)
   {
      unsigned q = *setting->value.target.unsigned_integer;
      uint32_t version;
      size_t _len;
      if (q >= VIDEO_TEMPORAL_UPSCALER_PRESET_LAST)
         q = VIDEO_TEMPORAL_UPSCALER_PRESET_DEFAULT;
      _len = strlcpy(s, msg_hash_to_str(names[q]), len);
      /* (a letter the DLSS runtime found is too old for: said so) */
      version = video_upscaler_dlss_version();
      if (version && version < video_upscaler_preset_min_version(
               (enum video_temporal_upscaler_preset)q))
         _len += strlcpy(s + _len, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_PRESET_NOT_IN_RUNTIME),
               len - _len);
      return _len;
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_temporal_upscaler(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_TEMPORAL_UPSCALER_DLSS:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_DLSS, s, len);
         case VIDEO_TEMPORAL_UPSCALER_FSR:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_FSR, s, len);
         case VIDEO_TEMPORAL_UPSCALER_XESS:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_XESS, s, len);
         case VIDEO_TEMPORAL_UPSCALER_METALFX:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_VIDEO_TEMPORAL_UPSCALER_METALFX, s, len);
         default:
            break;
      }
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_dlss_nr_preset(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums names[4] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_PRESET_DEFAULT,
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_PRESET_1,
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_PRESET_2,
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_PRESET_3
   };
   if (setting)
   {
      unsigned q = *setting->value.target.unsigned_integer;
      return strlcpy(s, msg_hash_to_str(names[q < 4 ? q : 0]), len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_dlss_nr_style(
      rarch_setting_t *setting, char *s, size_t len)
{
   static const enum msg_hash_enums names[3] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_STYLE_DEFAULT,
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_STYLE_NATURAL,
      MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_STYLE_CINEMATIC
   };
   if (setting)
   {
      unsigned q = *setting->value.target.unsigned_integer;
      return strlcpy(s, msg_hash_to_str(names[q < 3 ? q : 0]), len);
   }
   return 0;
}

static size_t setting_get_string_representation_int_video_dlss_nr_skin_structure(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      int v = *setting->value.target.integer;
      if (v < 0)
         return setting_copy_message(
               MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_NR_SKIN_STRUCTURE_FOLLOW, s, len);
      return setting_format_unit(s, len, (unsigned)v, "%", false);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_video_driver_pacing(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_DRIVER_PACING_ON:
            msg = MSG_VIDEO_DRIVER_PACING_ON;
            break;
         case VIDEO_DRIVER_PACING_BOOST:
            msg = MSG_VIDEO_DRIVER_PACING_BOOST;
            break;
         default:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_sdl_display_server(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_SDL_DISPLAY_SERVER_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case VIDEO_SDL_DISPLAY_SERVER_AUTO:
            msg = MENU_ENUM_LABEL_VALUE_AUTO;
            break;
         case VIDEO_SDL_DISPLAY_SERVER_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_ALWAYS;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_save_compression_codec(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 1:
            return setting_copy_message( MSG_COMPRESSION_CODEC_ZSTD, s, len);
         default:
            return setting_copy_message( MSG_COMPRESSION_CODEC_DEFLATE, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_sort_precedence(
      rarch_setting_t *setting, char *s, size_t len)
{
   return setting_copy_message(
         string_is_equal(setting->value.target.string, "corename-contentdir")
         ? MSG_SORT_PRECEDENCE_CORE_CONTENT
         : MSG_SORT_PRECEDENCE_CONTENT_CORE, s, len);
}

static int setting_string_action_sort_precedence(
      rarch_setting_t *setting, bool right)
{
   bool wraparound = config_get_ptr()->bools.menu_navigation_wraparound_enable;
   bool core_first = string_is_equal(setting->value.target.string,
         "corename-contentdir");
   if (wraparound || right != core_first)
      strlcpy(setting->value.target.string,
            core_first ? "contentdir-corename" : "corename-contentdir",
            setting->size);
   return 0;
}

static int setting_string_action_left_sort_precedence(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_string_action_sort_precedence(setting, false);
}

static int setting_string_action_right_sort_precedence(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   return setting_string_action_sort_precedence(setting, true);
}

static size_t setting_get_string_representation_uint_audio_resampler_quality(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RESAMPLER_QUALITY_DONTCARE:
            msg = MENU_ENUM_LABEL_VALUE_DONT_CARE;
            break;
         case RESAMPLER_QUALITY_LOWEST:
            msg = MSG_RESAMPLER_QUALITY_LOWEST;
            break;
         case RESAMPLER_QUALITY_LOWER:
            msg = MSG_RESAMPLER_QUALITY_LOWER;
            break;
         case RESAMPLER_QUALITY_HIGHER:
            msg = MSG_RESAMPLER_QUALITY_HIGHER;
            break;
         case RESAMPLER_QUALITY_HIGHEST:
            msg = MSG_RESAMPLER_QUALITY_HIGHEST;
            break;
         case RESAMPLER_QUALITY_NORMAL:
            msg = MSG_RESAMPLER_QUALITY_NORMAL;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_audio_output_layout(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 1:  return strlcpy(s, "4.0", len);
         case 2:  return strlcpy(s, "5.1", len);
         case 3:  return strlcpy(s, "5.1 Surround", len);
         case 4:  return strlcpy(s, "7.1", len);
         default: return setting_copy_message(
                        MENU_ENUM_LABEL_VALUE_AUDIO_OUTPUT_LAYOUT_STEREO, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_media_player_statusbars(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned value;
   if (!setting) return 0;
   value = *setting->value.target.unsigned_integer;
   return strlcpy(s, msg_hash_to_str(value == 1 ? MENU_ENUM_LABEL_VALUE_ON
         : value == 2 ? MENU_ENUM_LABEL_VALUE_OFF
         : MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_STATUSBARS_AUTO_HIDE), len);
}

static size_t setting_get_string_representation_uint_media_player_visualizer_resolution(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer == GFX_MUSIC_VISUALIZER_RESOLUTION_640X360)
      return (size_t)snprintf(s, len, "%ux%u",
            GFX_MUSIC_VISUALIZER_WIDTH, GFX_MUSIC_VISUALIZER_HEIGHT);
   return setting_copy_message(
         MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_VISUALIZER_RESOLUTION_AUTO, s, len);
}

static size_t setting_get_string_representation_uint_audio_format_negotiation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case AUDIO_FORMAT_NEGOTIATION_INT16:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_AUDIO_FORMAT_NEGOTIATION_INT16, s, len);
         case AUDIO_FORMAT_NEGOTIATION_FLOAT:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_AUDIO_FORMAT_NEGOTIATION_FLOAT, s, len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_libretro_device(
      rarch_setting_t *setting,
      char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, menu_setting_libretro_device_name(setting->index_offset,
         input_config_get_device(setting->index_offset)), len);
}

static size_t setting_get_string_representation_uint_analog_dpad_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   const char *name = NULL;

   if (!setting)
      return 0;

   switch (*setting->value.target.unsigned_integer)
   {
      default:
      case ANALOG_DPAD_NONE:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
         break;
      case ANALOG_DPAD_LSTICK:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LEFT_ANALOG);
         break;
      case ANALOG_DPAD_LSTICK_FORCED:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LEFT_ANALOG_FORCED);
         break;
      case ANALOG_DPAD_RSTICK:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RIGHT_ANALOG);
         break;
      case ANALOG_DPAD_RSTICK_FORCED:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RIGHT_ANALOG_FORCED);
         break;
      case ANALOG_DPAD_LRSTICK:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LEFTRIGHT_ANALOG);
         break;
      case ANALOG_DPAD_LRSTICK_FORCED:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LEFTRIGHT_ANALOG_FORCED);
         break;
      case ANALOG_DPAD_TWINSTICK:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TWINSTICK_ANALOG);
         break;
      case ANALOG_DPAD_TWINSTICK_FORCED:
         name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TWINSTICK_ANALOG_FORCED);
         break;
   }

   if (name && *name)
      return strlcpy(s, name, len);
   return 0;
}

static size_t setting_get_string_representation_uint_input_remap_port(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer >= MAX_USERS)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_NONE, s, len);
   return setting_format_uint(s, len,
         *setting->value.target.unsigned_integer + 1);
}

#if defined(HAVE_THREADS) || defined(HAVE_BSV_MOVIE)
static size_t setting_get_string_representation_uint_autosave_interval(
      rarch_setting_t *setting, char *s, size_t len)
{
   unsigned seconds;
   if (!setting || !setting->value.target.unsigned_integer)
      return 0;

   seconds = *setting->value.target.unsigned_integer;
   if (!seconds)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   if (seconds < 60)
      return setting_format_unit(s, len, seconds, msg_hash_to_str(seconds == 1
            ? MENU_ENUM_LABEL_VALUE_TIME_UNIT_SECONDS_SINGLE
            : MENU_ENUM_LABEL_VALUE_SECONDS), true);

   /* Hours can exceed two digits. Only minutes and seconds are fixed. */
   {
      unsigned hours = seconds / 3600;
      size_t n = setting_format_uint(s, len, hours);
      unsigned minutes = seconds / 60 % 60;
      seconds %= 60;
      if (n + 6 >= len)
         return snprintf(s, len, "%u:%02u:%02u",
               hours, minutes, seconds);
      s[n]     = ':';
      s[n + 1] = '0' + minutes / 10;
      s[n + 2] = '0' + minutes % 10;
      s[n + 3] = ':';
      s[n + 4] = '0' + seconds / 10;
      s[n + 5] = '0' + seconds % 10;
      s[n + 6] = '\0';
      return n + 6;
   }
}
#endif

#if defined(HAVE_NETWORKING)
#if defined(HAVE_SSL)
static size_t setting_get_string_representation_tls_verify_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case TLS_VERIFY_OPTIONAL:
            msg = MENU_ENUM_LABEL_VALUE_TLS_VERIFY_MODE_OPTIONAL;
            break;
         case TLS_VERIFY_DISABLED:
            msg = MENU_ENUM_LABEL_VALUE_TLS_VERIFY_MODE_DISABLED;
            break;
         case TLS_VERIFY_REQUIRED:
         default:
            msg = MENU_ENUM_LABEL_VALUE_TLS_VERIFY_MODE_REQUIRED;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_netplay_mitm_server(
      rarch_setting_t *setting, char *s, size_t len)
{
   return 0;
}

static size_t setting_get_string_representation_netplay_share_digital(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RARCH_NETPLAY_SHARE_DIGITAL_NO_PREFERENCE:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_NO_PREFERENCE;
            break;
         case RARCH_NETPLAY_SHARE_DIGITAL_OR:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_DIGITAL_OR;
            break;
         case RARCH_NETPLAY_SHARE_DIGITAL_XOR:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_DIGITAL_XOR;
            break;
         case RARCH_NETPLAY_SHARE_DIGITAL_VOTE:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_DIGITAL_VOTE;
            break;
         default:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_NONE;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_netplay_share_analog(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RARCH_NETPLAY_SHARE_ANALOG_NO_PREFERENCE:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_NO_PREFERENCE;
            break;
         case RARCH_NETPLAY_SHARE_ANALOG_MAX:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_ANALOG_MAX;
            break;
         case RARCH_NETPLAY_SHARE_ANALOG_AVERAGE:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_ANALOG_AVERAGE;
            break;
         default:
            msg = MENU_ENUM_LABEL_VALUE_NETPLAY_SHARE_NONE;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_gamepad_combo(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case INPUT_COMBO_NONE:
            msg = MENU_ENUM_LABEL_VALUE_NONE;
            break;
         case INPUT_COMBO_DOWN_Y_L_R:
            msg = MENU_ENUM_LABEL_VALUE_DOWN_Y_L_R;
            break;
         case INPUT_COMBO_L3_R3:
            msg = MENU_ENUM_LABEL_VALUE_L3_R3;
            break;
         case INPUT_COMBO_L1_R1_START_SELECT:
            msg = MENU_ENUM_LABEL_VALUE_L1_R1_START_SELECT;
            break;
         case INPUT_COMBO_START_SELECT:
            msg = MENU_ENUM_LABEL_VALUE_START_SELECT;
            break;
         case INPUT_COMBO_L3_R:
            msg = MENU_ENUM_LABEL_VALUE_L3_R;
            break;
         case INPUT_COMBO_L_R:
            msg = MENU_ENUM_LABEL_VALUE_L_R;
            break;
         case INPUT_COMBO_HOLD_START:
            msg = MENU_ENUM_LABEL_VALUE_HOLD_START;
            break;
         case INPUT_COMBO_HOLD_SELECT:
            msg = MENU_ENUM_LABEL_VALUE_HOLD_SELECT;
            break;
         case INPUT_COMBO_DOWN_SELECT:
            msg = MENU_ENUM_LABEL_VALUE_DOWN_SELECT;
            break;
         case INPUT_COMBO_L2_R2:
            msg = MENU_ENUM_LABEL_VALUE_L2_R2;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_turbo_mode(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case INPUT_TURBO_MODE_CLASSIC:
            msg = MENU_ENUM_LABEL_VALUE_TURBO_MODE_CLASSIC;
            break;
         case INPUT_TURBO_MODE_CLASSIC_TOGGLE:
            msg = MENU_ENUM_LABEL_VALUE_TURBO_MODE_CLASSIC_TOGGLE;
            break;
         case INPUT_TURBO_MODE_SINGLEBUTTON:
            msg = MENU_ENUM_LABEL_VALUE_TURBO_MODE_SINGLEBUTTON;
            break;
         case INPUT_TURBO_MODE_SINGLEBUTTON_HOLD:
            msg = MENU_ENUM_LABEL_VALUE_TURBO_MODE_SINGLEBUTTON_HOLD;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_turbo_duty_cycle(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_TURBO_DUTY_CYCLE_HALF, s, len);
         default:
            return setting_format_int(s, len, (int)*setting->value.target.unsigned_integer);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_retropad_bind(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      int retro_id         = *setting->value.target.integer;

      if (retro_id < 0)
         return strlcpy(s, RARCH_NO_BIND, len);
      else
      {
         return strlcpy(s, msg_hash_to_str(input_config_bind_label(retro_id)), len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_input_aim_stick(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums e = MENU_ENUM_LABEL_VALUE_OFF;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case INPUT_AIM_STICK_LEFT:
         e = MENU_ENUM_LABEL_VALUE_LEFT_ANALOG;
         break;
      case INPUT_AIM_STICK_RIGHT:
         e = MENU_ENUM_LABEL_VALUE_RIGHT_ANALOG;
         break;
   }
   return setting_copy_message( e, s, len);
}

static size_t setting_get_string_representation_input_touchpad(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums e = MENU_ENUM_LABEL_VALUE_OFF;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case INPUT_TOUCHPAD_POINTER:
         e = MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD_POINTER;
         break;
      case INPUT_TOUCHPAD_MOUSE:
         e = MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD_MOUSE;
         break;
      case INPUT_TOUCHPAD_HALVES:
         e = MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD_HALVES;
         break;
   }
   return setting_copy_message( e, s, len);
}

/* A touchpad half's RetroPad button, by its name */
static size_t setting_get_string_representation_input_touchpad_half(
      rarch_setting_t *setting, char *s, size_t len)
{
   const char *desc;
   if (!setting)
      return 0;
   desc = input_config_bind_map_get_desc(*setting->value.target.unsigned_integer);
   return strlcpy(s, desc ? desc : "", len);
}

static size_t setting_get_string_representation_input_rotation(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums e = MENU_ENUM_LABEL_VALUE_OFF;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case 1:
         e = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_90_DEG;
         break;
      case 2:
         e = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_180_DEG;
         break;
      case 3:
         e = MENU_ENUM_LABEL_VALUE_VIDEO_ROTATION_270_DEG;
         break;
      case INPUT_ROTATION_AUTO:
         e = MENU_ENUM_LABEL_VALUE_INPUT_ROTATION_AUTO;
         break;
   }
   return setting_copy_message( e, s, len);
}

#ifdef HAVE_OVERLAY
static size_t setting_get_string_representation_overlay_contact_method(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums e = MENU_ENUM_LABEL_VALUE_OVERLAY_CONTACT_METHOD_VECTOR;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case OVERLAY_CONTACT_METHOD_AREA:
         e = MENU_ENUM_LABEL_VALUE_OVERLAY_CONTACT_METHOD_AREA;
         break;
      case OVERLAY_CONTACT_METHOD_BOTH:
         e = MENU_ENUM_LABEL_VALUE_OVERLAY_CONTACT_METHOD_BOTH;
         break;
   }
   return setting_copy_message( e, s, len);
}
#endif

static size_t setting_get_string_representation_socd(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums e = MENU_ENUM_LABEL_VALUE_OFF;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case INPUT_SOCD_NEUTRAL:
         e = MENU_ENUM_LABEL_VALUE_INPUT_SOCD_NEUTRAL;
         break;
      case INPUT_SOCD_LAST:
         e = MENU_ENUM_LABEL_VALUE_INPUT_SOCD_LAST;
         break;
      case INPUT_SOCD_FIRST:
         e = MENU_ENUM_LABEL_VALUE_INPUT_SOCD_FIRST;
         break;
      case INPUT_SOCD_UP:
         e = MENU_ENUM_LABEL_VALUE_INPUT_SOCD_UP;
         break;
   }
   return setting_copy_message( e, s, len);
}

static size_t setting_get_string_representation_assign_ports_keyboard(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   return strlcpy(s, msg_hash_to_str(
            *setting->value.target.unsigned_integer
            ? MENU_ENUM_LABEL_VALUE_INPUT_ASSIGN_PORTS_KEYBOARD_WAITS
            : MENU_ENUM_LABEL_VALUE_INPUT_ASSIGN_PORTS_KEYBOARD_ASSIGNS), len);
}

static size_t setting_get_string_representation_poll_type_behavior(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_POLL_TYPE_BEHAVIOR_EARLY;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_POLL_TYPE_BEHAVIOR_NORMAL;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_INPUT_POLL_TYPE_BEHAVIOR_LATE;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#ifdef HAVE_RUNAHEAD
static size_t setting_get_string_representation_runahead_mode(
      rarch_setting_t *setting,
      char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_RUNAHEAD_MODE_SINGLE_INSTANCE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_RUNAHEAD_MODE_SINGLE_INSTANCE, s, len);
#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
         case MENU_RUNAHEAD_MODE_SECOND_INSTANCE:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_RUNAHEAD_MODE_SECOND_INSTANCE, s, len);
#endif
         case MENU_RUNAHEAD_MODE_PREEMPTIVE_FRAMES:
            return setting_copy_message(
                  MENU_ENUM_LABEL_VALUE_RUNAHEAD_MODE_PREEMPTIVE_FRAMES, s, len);
         default:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
      }
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_input_touch_scale(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
      return snprintf(s, len, "x%d", *setting->value.target.unsigned_integer);
   return 0;
}

#ifdef ANDROID
static size_t setting_get_string_representation_android_physical_keyboard(
        rarch_setting_t *setting, char *s, size_t len)
{
    if (setting)
    {
       const char *str = setting->value.target.string;
       if (   str[4] == ':'
           && str[9] == ' ')
          return strlcpy(s, &str[10], len);
       return strlcpy(s, str, len);
    }
    return 0;
}
#endif

#ifdef HAVE_LANGEXTRA
static size_t setting_get_string_representation_uint_user_language(
      rarch_setting_t *setting,
      char *s, size_t len)
{
   size_t _len = 0;
   const char *modes[RETRO_LANGUAGE_LAST];
   uint32_t translated[RETRO_LANGUAGE_LAST];
#define LANG_DATA(STR) \
   modes[RETRO_LANGUAGE_##STR]      = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_##STR); \
   translated[RETRO_LANGUAGE_##STR] = LANGUAGE_PROGRESS_##STR##_TRANSLATED; \

   modes[RETRO_LANGUAGE_ENGLISH]                = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_ENGLISH);

   LANG_DATA(JAPANESE)
   LANG_DATA(FRENCH)
   LANG_DATA(SPANISH)
   LANG_DATA(GERMAN)
   LANG_DATA(ITALIAN)
   LANG_DATA(DUTCH)

   modes[RETRO_LANGUAGE_PORTUGUESE_BRAZIL]      = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_PORTUGUESE_BRAZIL);
   translated[RETRO_LANGUAGE_PORTUGUESE_BRAZIL] = LANGUAGE_PROGRESS_PORTUGUESE_BRAZILIAN_TRANSLATED;
   modes[RETRO_LANGUAGE_PORTUGUESE_PORTUGAL]    = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_PORTUGUESE_PORTUGAL);
   translated[RETRO_LANGUAGE_PORTUGUESE_PORTUGAL] = LANGUAGE_PROGRESS_PORTUGUESE_TRANSLATED;

   LANG_DATA(RUSSIAN)
   LANG_DATA(KOREAN)
   LANG_DATA(CHINESE_TRADITIONAL)
   LANG_DATA(CHINESE_SIMPLIFIED)
   LANG_DATA(ESPERANTO)
   LANG_DATA(POLISH)
   LANG_DATA(VIETNAMESE)
   LANG_DATA(ARABIC)
   LANG_DATA(GREEK)
   LANG_DATA(TURKISH)
   LANG_DATA(SLOVAK)
   LANG_DATA(PERSIAN)
   LANG_DATA(HEBREW)
   LANG_DATA(ASTURIAN)
   LANG_DATA(FINNISH)
   LANG_DATA(INDONESIAN)
   LANG_DATA(SWEDISH)
   LANG_DATA(UKRAINIAN)
   LANG_DATA(CZECH)

   modes[RETRO_LANGUAGE_CATALAN_VALENCIA]      = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_CATALAN_VALENCIA);
   translated[RETRO_LANGUAGE_CATALAN_VALENCIA] = LANGUAGE_PROGRESS_VALENCIAN_TRANSLATED;

   LANG_DATA(CATALAN)

   modes[RETRO_LANGUAGE_BRITISH_ENGLISH]       = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LANG_BRITISH_ENGLISH);
   translated[RETRO_LANGUAGE_BRITISH_ENGLISH]  = LANGUAGE_PROGRESS_ENGLISH_UNITED_KINGDOM_TRANSLATED;

   LANG_DATA(HUNGARIAN)
   LANG_DATA(BELARUSIAN)
   LANG_DATA(GALICIAN)
   LANG_DATA(NORWEGIAN)
   LANG_DATA(IRISH)
   LANG_DATA(THAI)

   if (*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE) == RETRO_LANGUAGE_ENGLISH)
      return strlcpy(s, modes[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)], len);
   {
      const char *rating = msg_hash_to_str(
            translated[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)] > 95 ? MENU_ENUM_LABEL_VALUE_LNG_COMPLETION_95_PLUS :
            translated[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)] > 74 ? MENU_ENUM_LABEL_VALUE_LNG_COMPLETION_75_PLUS :
            translated[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)] > 49 ? MENU_ENUM_LABEL_VALUE_LNG_COMPLETION_50_PLUS :
            translated[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)] > 24 ? MENU_ENUM_LABEL_VALUE_LNG_COMPLETION_25_PLUS :
            MENU_ENUM_LABEL_VALUE_LNG_COMPLETION_25_MINUS);
      _len = snprintf(s, len, "%s [%s]",
            modes[*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)], rating);
   }
   return _len;
}
#endif

static size_t setting_get_string_representation_uint_libretro_log_level(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_LOG_VERBOSITY_DEBUG;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_LOG_VERBOSITY_INFO;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_LOG_VERBOSITY_WARNING;
            break;
         case 3:
            msg = MENU_ENUM_LABEL_VALUE_LOG_VERBOSITY_ERROR;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_sensor_orientation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case 0:
            msg = MENU_ENUM_LABEL_VALUE_SENSOR_ORIENTATION_AUTO;
            break;
         case 1:
            msg = MENU_ENUM_LABEL_VALUE_SENSOR_ORIENTATION_0;
            break;
         case 2:
            msg = MENU_ENUM_LABEL_VALUE_SENSOR_ORIENTATION_90;
            break;
         case 3:
            msg = MENU_ENUM_LABEL_VALUE_SENSOR_ORIENTATION_180;
            break;
         case 4:
            msg = MENU_ENUM_LABEL_VALUE_SENSOR_ORIENTATION_270;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_quit_on_close_content(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case QUIT_ON_CLOSE_CONTENT_DISABLED:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
         case QUIT_ON_CLOSE_CONTENT_ENABLED:
            return setting_copy_message( MENU_ENUM_LABEL_VALUE_ON, s, len);
         case QUIT_ON_CLOSE_CONTENT_CLI:
            return strlcpy_lit(s, "CLI", len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_scale_integer_axis(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_SCALE_INTEGER_AXIS_Y_X:
            return strlcpy_lit(s, "Y + X", len);
         case VIDEO_SCALE_INTEGER_AXIS_Y_XHALF:
            return strlcpy_lit(s, "Y + X.5", len);
         case VIDEO_SCALE_INTEGER_AXIS_YHALF_XHALF:
            return strlcpy_lit(s, "Y.5 + X.5", len);
         case VIDEO_SCALE_INTEGER_AXIS_X:
            return strlcpy_lit(s, "X", len);
         case VIDEO_SCALE_INTEGER_AXIS_XHALF:
            return strlcpy_lit(s, "X.5", len);
         case VIDEO_SCALE_INTEGER_AXIS_Y:
         default:
            return strlcpy_lit(s, "Y", len);
      }
   }
   return 0;
}

static size_t setting_get_string_representation_uint_video_scale_integer_scaling(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case VIDEO_SCALE_INTEGER_SCALING_OVERSCALE:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCALE_INTEGER_SCALING_OVERSCALE;
            break;
         case VIDEO_SCALE_INTEGER_SCALING_SMART:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCALE_INTEGER_SCALING_SMART;
            break;
         case VIDEO_SCALE_INTEGER_SCALING_UNDERSCALE:
         default:
            msg = MENU_ENUM_LABEL_VALUE_VIDEO_SCALE_INTEGER_SCALING_UNDERSCALE;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

/* The History settings (pl_desc_2) are built where they are shown */
#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(RETROARCH_VALIDATION_DUMPS)
static size_t setting_get_string_representation_uint_playlist_show_history_icons(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case PLAYLIST_SHOW_HISTORY_ICONS_DEFAULT:
            msg = MENU_ENUM_LABEL_VALUE_DONT_CARE;
            break;
         case PLAYLIST_SHOW_HISTORY_ICONS_MAIN:
            msg = MENU_ENUM_LABEL_VALUE_MAIN;
            break;
         case PLAYLIST_SHOW_HISTORY_ICONS_CONTENT:
            msg = MENU_ENUM_LABEL_VALUE_CONTENT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_menu_screensaver_timeout(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (!setting)
      return 0;
   if (*setting->value.target.unsigned_integer == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   return setting_format_unit(s, len, *setting->value.target.unsigned_integer,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SECONDS), true);
}

#if defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)
static size_t setting_get_string_representation_uint_menu_screensaver_animation(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_SCREENSAVER_BLANK:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         case MENU_SCREENSAVER_SNOW:
            msg = MENU_ENUM_LABEL_VALUE_MENU_SCREENSAVER_ANIMATION_SNOW;
            break;
         case MENU_SCREENSAVER_STARFIELD:
            msg = MENU_ENUM_LABEL_VALUE_MENU_SCREENSAVER_ANIMATION_STARFIELD;
            break;
         case MENU_SCREENSAVER_VORTEX:
            msg = MENU_ENUM_LABEL_VALUE_MENU_SCREENSAVER_ANIMATION_VORTEX;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

static size_t setting_get_string_representation_uint_menu_remember_selection(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_REMEMBER_SELECTION_ALWAYS:
            msg = MENU_ENUM_LABEL_VALUE_MENU_REMEMBER_SELECTION_ALWAYS;
            break;
         case MENU_REMEMBER_SELECTION_PLAYLISTS:
            msg = MENU_ENUM_LABEL_VALUE_MENU_REMEMBER_SELECTION_PLAYLISTS;
            break;
         case MENU_REMEMBER_SELECTION_MAIN:
            msg = MENU_ENUM_LABEL_VALUE_MENU_REMEMBER_SELECTION_MAIN;
            break;
         case MENU_REMEMBER_SELECTION_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static size_t setting_get_string_representation_uint_menu_startup_page(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case MENU_STARTUP_PAGE_MAIN_MENU:
            msg = MENU_ENUM_LABEL_VALUE_MAIN_MENU;
            break;
         case MENU_STARTUP_PAGE_HISTORY:
            msg = MENU_ENUM_LABEL_VALUE_HISTORY_TAB;
            break;
         case MENU_STARTUP_PAGE_FAVORITES:
            msg = MENU_ENUM_LABEL_VALUE_FAVORITES_TAB;
            break;
         case MENU_STARTUP_PAGE_CONTENTLESS_CORES:
            msg = MENU_ENUM_LABEL_VALUE_CONTENTLESS_CORES_TAB;
            break;
         case MENU_STARTUP_PAGE_EXPLORE:
            msg = MENU_ENUM_LABEL_VALUE_EXPLORE_TAB;
            break;
         case MENU_STARTUP_PAGE_PLAYLISTS:
            msg = MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB;
            break;
         case MENU_STARTUP_PAGE_LOAD_CONTENT:
            msg = MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST;
            break;
         case MENU_STARTUP_PAGE_START_DIRECTORY:
            msg = MENU_ENUM_LABEL_VALUE_FAVORITES;
            break;
         case MENU_STARTUP_PAGE_DOWNLOADS:
            msg = MENU_ENUM_LABEL_VALUE_DOWNLOADED_FILE_DETECT_CORE_LIST;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#ifdef HAVE_MIST
static size_t setting_get_string_representation_steam_rich_presence_format(
      rarch_setting_t *setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case STEAM_RICH_PRESENCE_FORMAT_CONTENT:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_CONTENT;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_CORE:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_CORE;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_SYSTEM:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_SYSTEM;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_CONTENT_SYSTEM:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_CONTENT_SYSTEM;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_CONTENT_CORE:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_CONTENT_CORE;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_CONTENT_SYSTEM_CORE:
            msg = MENU_ENUM_LABEL_VALUE_STEAM_RICH_PRESENCE_FORMAT_CONTENT_SYSTEM_CORE;
            break;
         case STEAM_RICH_PRESENCE_FORMAT_NONE:
         default:
            msg = MENU_ENUM_LABEL_VALUE_NONE;
            break;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}
#endif

enum setting_type menu_setting_get_browser_selection_type(rarch_setting_t *setting)
{
   if (!setting)
      return ST_NONE;
   return (enum setting_type)setting->browser_selection_type;
}

static VIDEO_NOINLINE void menu_settings_list_current_add_range(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      float min, float max, float step,
      bool enforce_minrange_enable, bool enforce_maxrange_enable)
{
   unsigned idx                   = list_info->index - 1;

   if ((*list)[idx].type == ST_FLOAT)
      (*list)[idx].ui_type        = ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX;

   (*list)[idx].aux.range.min               = min;
   (*list)[idx].data.number.step              = step;
   (*list)[idx].aux.range.max               = max;
   if (enforce_minrange_enable)
      (*list)[idx].flags         |= SD_FLAG_ENFORCE_MINRANGE;
   if (enforce_maxrange_enable)
      (*list)[idx].flags         |= SD_FLAG_ENFORCE_MAXRANGE;
   (*list)[idx].flags            |= SD_FLAG_HAS_RANGE;
}

/* The row whose handler menu_action_handle_setting() is running. A
 * handler may run the change handler itself, and menu_setting_generic()
 * runs it again after: the command a change handler fires is held for
 * that row until then, so one press fires it once. Hiding the row's
 * command flags (#19730) does that for a command the flags ask for; a
 * command the change handler picks itself - the audio rows, the video
 * scale, HDR - is fired whatever the flags say, and goes by this. */
static const rarch_setting_t *setting_cmd_held_for;

int menu_setting_generic(rarch_setting_t *setting, size_t idx, bool wraparound)
{
   uint32_t flags = setting->flags;
   if (setting_generic_action_ok_default(setting, idx, wraparound) != 0)
      return -1;

   if (setting->actions->change)
      setting->actions->change(setting);

   if ((flags & SD_FLAG_EXIT) && (flags & SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED))
   {
      setting->flags &= ~SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED;
      return -1;
   }

   return 0;
}

int menu_action_handle_setting(rarch_setting_t *setting,
      unsigned type, unsigned action, bool wraparound)
{
   if (!setting)
      return -1;

#ifdef HAVE_VIDEO_WINDOWS
#ifndef VIDEO_WINDOWS_PLACED
   if (setting->actions->read == setting_video_screen_window_read)
      setting_video_screen_window_read(setting);
#endif
   if (setting->actions->read == setting_video_hdr_display_read)
      setting_video_hdr_display_read(setting);
#endif
   if (setting->actions->read == setting_video_screen_inset_read)
      setting_video_screen_inset_read(setting);
   if (setting->actions->read == setting_video_screen_draw_read)
      setting_video_screen_draw_read(setting);
   if (setting->actions->read == setting_video_layout_read)
      setting_video_layout_read(setting);
   if (setting->actions->read == setting_video_screen_display_read)
      setting_video_screen_display_read(setting);

   switch (setting->type)
   {
      case ST_PATH:
         if (action == MENU_ACTION_OK)
         {
            menu_displaylist_info_t  info;
            settings_t *settings          = config_get_ptr();
            struct menu_state *menu_st    = menu_state_get_ptr();
            menu_list_t *menu_list        = menu_st->entries.list;
            menu_rows_t *menu_stack       = MENU_LIST_GET(menu_list, 0);
            const char *name              = setting->name;
            size_t selection              = menu_st->selection_ptr;

            menu_displaylist_info_init(&info);

            /* Select the source before taking the mutable browser copy. */
            info.path = strdup(settings->paths.path_menu_wallpaper[0] &&
                  string_is_equal(name, MENU_ENUM_LABEL_MENU_WALLPAPER_STR)
                  ? settings->paths.path_menu_wallpaper : setting->data.string);
            info.label         = strdup(name);
            info.type          = type;
            info.directory_ptr = selection;
            info.list          = menu_stack;

            /* Browse basedir instead and set selection to file if available */
            if (info.path && info.path[0] != '\0' && !path_is_directory(info.path))
            {
               const char *selection_path = path_basename(info.path);
               if (selection_path && selection_path[0] != '\0')
                  menu_driver_set_pending_selection(selection_path);
               path_basedir(info.path);
            }

            if (menu_displaylist_ctl(DISPLAYLIST_GENERIC, &info, settings))
               menu_displaylist_process(&info);

            menu_displaylist_info_free(&info);
         }
         /* fall-through. */
      case ST_BOOL:
      case ST_INT:
      case ST_UINT:
      case ST_SIZE:
      case ST_FLOAT:
      case ST_STRING:
      case ST_STRING_OPTIONS:
      case ST_DIR:
      case ST_BIND:
      case ST_ACTION:
         {
            int ret                       = -1;
            struct menu_state *menu_st    = menu_state_get_ptr();
            size_t selection              = menu_st->selection_ptr;
            /* A handler may run the change handler itself;
             * menu_setting_generic() fires the command. */
            uint32_t cmd_flags            = setting->flags
               & (SD_FLAG_CMD_APPLY_AUTO
               |  SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED);

            /* A command-free row can share its descriptor with a draw. */
            if (cmd_flags)
               setting->flags &= ~cmd_flags;
            setting_cmd_held_for          = setting;
            switch (action)
            {
               case MENU_ACTION_UP:
               case MENU_ACTION_DOWN:
                  /* No setting has ever populated an up or down
                   * handler; the fields are gone and the actions
                   * fall through unhandled as they always did. */
                  break;
               case MENU_ACTION_LEFT:
                  if (setting->actions->left)
                     ret = setting->actions->left(setting, selection, false);
                  break;
               case MENU_ACTION_RIGHT:
                  if (setting->actions->right)
                     ret = setting->actions->right(setting, selection, false);
                  break;
               case MENU_ACTION_SELECT:
                  if (setting->actions->sel)
                     ret = setting->actions->sel(setting, selection, true);
                  break;
               case MENU_ACTION_OK:
                  if (setting->actions->ok)
                     ret = setting->actions->ok(setting, selection, false);
                  break;
               case MENU_ACTION_CANCEL:
                  /* Never populated; falls through unhandled as it
                   * always did. */
                  break;
               case MENU_ACTION_START:
                  if (setting->actions->start)
                     ret = setting->actions->start(setting);
                  break;
            }
            if (cmd_flags)
               setting->flags |= cmd_flags;
            setting_cmd_held_for          = NULL;

            if (ret == 0)
               return menu_setting_generic(setting, selection, wraparound);
         }
         break;
      default:
         break;
   }

   return -1;
}

static bool setting_append_list_video_screen_settings(
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group);

/* Players and screens each get independent lookup lists. Reserve
 * room for three scan blocks per list in the one-byte enum index. */
#define SETTINGS_LIST_CAPACITY 85
static uint16_t         settings_lazy_bounds[SETTINGS_LIST_CAPACITY];
static uint8_t          settings_lazy_shift[SETTINGS_LIST_CAPACITY];
#ifndef RETROARCH_VALIDATION_DUMPS
static unsigned         settings_lazy_player_base;
static unsigned         settings_lazy_player_rows;
/* All players share the same bind suffixes. A row byte is zero for a
 * hidden bind, one until built, then the stable row offset plus two. */
static uint8_t settings_bind_rows[MAX_USERS][RARCH_FIRST_META_KEY];
#define SETTINGS_BIND_SLOTS 128
typedef char settings_bind_limit[(RARCH_FIRST_META_KEY < SETTINGS_BIND_SLOTS) ? 1 : -1];
static uint8_t settings_bind_ids[SETTINGS_BIND_SLOTS];
static unsigned         settings_lazy_screen_base;
#ifdef HAVE_NETWORKING
static unsigned         settings_lazy_netplay_variable_rows;
#endif
#endif
static unsigned         settings_lazy_nbuilders;
static unsigned         settings_lazy_peak;
static rarch_setting_t *settings_lazy_lists[SETTINGS_LIST_CAPACITY];
static uint16_t        *settings_lazy_pages;
static uint8_t         *settings_lazy_enum2b;    /* 1 + list + capacity * block, zero if absent */
static uint16_t         settings_lazy_enum_base;
static uint16_t         settings_lazy_enum_count;
/* Each name uses one tag byte and one aligned 16-bit slot. The
 * bucket, tag and uncached slot each supply eight hash bits. The
 * slot stores code * capacity + list. Codes above 255 cache a row
 * offset after an exact name match. */
static uint8_t *settings_lazy_tags;
static uint16_t *settings_lazy_names;
static uint16_t *settings_lazy_offsets;
static rarch_setting_t *settings_lazy_token;
static rarch_setting_t *settings_lazy_last;
static rarch_setting_t *settings_lazy_recent[256];
/* The lists menu_setting_hold() keeps after their token */
static rarch_setting_t **settings_held;
static size_t settings_held_count;
static bool settings_hold;

static uint32_t settings_lazy_hash_tail(uint32_t h, const char *s)
{
   while (*s)
   {
      uint32_t pair = (uint8_t)*s++;
      if (!*s)
      {
         h = h * 2654435761u + pair;
         break;
      }
      pair = (pair << 8) | (uint8_t)*s++;
      h = h * 2654435761u + pair;
   }
   /* Fold both bytes of each pair into the low bucket bits. */
   return h ^ (h >> 16);
}

static uint32_t settings_lazy_hash(const char *s)
{
   return settings_lazy_hash_tail(5381, s);
}

/* Fold the middle bytes into the tag and slot before dropping eight
 * bits. The low byte still selects the bucket. */
static INLINE uint32_t settings_lazy_fingerprint(uint32_t h)
{
   return (h ^ (h << 8)) & 0xffff00ffu;
}

/* Keep the rare collision check out of the hot lookup path. */
static VIDEO_NOINLINE uint32_t settings_lazy_collision_hash(const char *s)
{
   return settings_lazy_fingerprint(settings_lazy_hash(s));
}

static bool settings_lazy_keep(rarch_setting_t *list)
{
   if (!(settings_held_count & 31))
   {
      rarch_setting_t **held = (rarch_setting_t**)realloc(settings_held,
            (settings_held_count + 32) * sizeof(*held));
      if (!held)
         return false;
      settings_held = held;
   }
   settings_held[settings_held_count++] = list;
   return true;
}

void menu_setting_hold(bool hold)
{
   size_t i;
   for (i = 0; i < settings_held_count; i++)
   {
      menu_setting_free(settings_held[i]);
      free(settings_held[i]);
   }
   free(settings_held);
   settings_held       = NULL;
   settings_held_count = 0;
   settings_hold       = hold;
}

bool menu_setting_held_replaced(void)
{
   return settings_held_count && settings_lazy_token;
}

static void settings_lazy_free(void)
{
   unsigned k;
   settings_lazy_last = NULL;
   memset(settings_lazy_recent, 0, sizeof(settings_lazy_recent));
   for (k = 0; k < ARRAY_SIZE(settings_lazy_lists); k++)
   {
      if (settings_lazy_lists[k])
      {
         if (!settings_hold || !settings_lazy_keep(settings_lazy_lists[k]))
         {
            menu_setting_free(settings_lazy_lists[k]);
            free(settings_lazy_lists[k]);
         }
         settings_lazy_lists[k] = NULL;
      }
   }
   /* The caller frees the token and its trailing lookup tables. */
   settings_lazy_enum_count = 0;
   settings_lazy_pages      = NULL;
   settings_lazy_enum2b     = NULL;
   settings_lazy_tags       = NULL;
   settings_lazy_names      = NULL;
   settings_lazy_offsets    = NULL;
   settings_lazy_token      = NULL;
}

/* Only these lookup keys need to survive the builder that owns the
 * strings. Preserve builder order so duplicate names and IDs resolve
 * to the same first row as the full list. */
typedef struct settings_lazy_key
{
   /* Byte fields keep the key five bytes without unaligned loads. */
   uint8_t id[2];
   uint8_t bucket;
   uint8_t code;
   uint8_t tag;
} settings_lazy_key_t;

/* msg_hash.h guarantees every real ID fits in 15 bits. */
#define SETTINGS_KEY_UNNAMED 0x8000u

static INLINE void settings_lazy_key_id(settings_lazy_key_t *key, uint16_t id)
{
   memcpy(key->id, &id, sizeof(id));
}

static INLINE void settings_lazy_key_hash(settings_lazy_key_t *key,
      unsigned id, uint32_t hash)
{
   uint32_t h = settings_lazy_fingerprint(hash);
   settings_lazy_key_id(key, (uint16_t)id);
   key->bucket = (uint8_t)h;
   key->code   = (uint8_t)(h >> 16);
   key->tag    = (uint8_t)(h >> 24);
}

/* Empty 32-ID ranges share the first, all-zero page. */
static INLINE unsigned settings_lazy_slot(unsigned slot)
{
   return settings_lazy_pages[slot >> 5] + (slot & 31);
}

static rarch_setting_t *settings_lazy_learn(settings_lazy_key_t *keys,
      unsigned count, const unsigned *bounds)
{
   rarch_setting_t *token;
   uint16_t counts[256] = {0};
   unsigned i, k;
   const settings_lazy_key_t *cursor;
   size_t names = 0;
   /* One byte per page in the 15-bit key space. Store its byte
    * cost directly so repeated IDs in a page need no special case. */
   uint8_t used[SETTINGS_KEY_UNNAMED / 32] = {0};
   unsigned pages, bytes = 32;
   unsigned first = MSG_LAST;
   unsigned end   = 0;

   settings_lazy_free();
   for (i = count; i-- > 0; )
   {
      uint16_t raw;
      unsigned id;
      memcpy(&raw, keys[i].id, sizeof(raw));
      id = raw & ~SETTINGS_KEY_UNNAMED;
      if (id)
      {
         used[id >> 5] = 32;
         if (id < first)
            first = id;
         if (id > end)
            end = id;
      }
      if (!(raw & SETTINGS_KEY_UNNAMED))
      {
         if (names == UINT16_MAX)
         {
            settings_lazy_key_id(&keys[i], (uint16_t)(raw | SETTINGS_KEY_UNNAMED));
            continue;
         }
         counts[keys[i].bucket]++;
         names++;
      }
   }
   if (!end)
      first = 0;
   else
   {
      first &= ~31u;
      end++;
   }
   pages = (end - first + 31) >> 5;
   for (i = 0; i < pages; i++)
      bytes += used[(first >> 5) + i];

   /* Count first so each bucket can be filled in list order without
    * moving earlier entries. Only the enum map needs zeroing. */
   token = (rarch_setting_t*)malloc(sizeof(*token) +
         names * (sizeof(uint16_t) + 1) + (257 + pages) * sizeof(uint16_t) + bytes);
   if (!token)
      return NULL;
   memset(token, 0, sizeof(*token));
   token->type         = ST_NONE;
   token->actions      = &settings_actions_none;
   settings_lazy_names = (uint16_t*)(token + 1);
   settings_lazy_offsets = (uint16_t*)(settings_lazy_names + names);
   settings_lazy_pages   = settings_lazy_offsets + 257;
   settings_lazy_enum2b  = (uint8_t*)(settings_lazy_pages + pages);
   settings_lazy_tags = settings_lazy_enum2b + bytes;
   settings_lazy_enum_base  = (uint16_t)first;
   settings_lazy_enum_count = (uint16_t)(end - first);
   memset(settings_lazy_enum2b, 0, bytes);
   bytes = 32;
   for (i = 0; i < pages; i++)
   {
      unsigned page = (first >> 5) + i;
      settings_lazy_pages[i] = 0;
      if (used[page])
      {
         settings_lazy_pages[i] = (uint16_t)bytes;
         bytes += 32;
      }
   }
   settings_lazy_offsets[0] = 0;
   for (i = 0; i < 256; i++)
   {
      settings_lazy_offsets[i + 1] = settings_lazy_offsets[i] + counts[i];
      counts[i] = settings_lazy_offsets[i];
   }

   /* Keys grow backwards. Group boundaries supply the list number
    * without storing it in every key. First registration still wins. */
   cursor = keys + count;
   for (k = 0; k < settings_lazy_nbuilders; k++)
   {
      const settings_lazy_key_t *stop = keys + (count - bounds[k]);
      while (cursor > stop)
      {
         const settings_lazy_key_t *key = --cursor;
         uint16_t raw;
         unsigned id, slot;
         memcpy(&raw, key->id, sizeof(raw));
         id = raw & ~SETTINGS_KEY_UNNAMED;
         slot = id - first;
         if (id)
         {
            slot = settings_lazy_slot(slot);
            if (!settings_lazy_enum2b[slot])
               settings_lazy_enum2b[slot] = (uint8_t)(k + 1);
         }
         if (!(raw & SETTINGS_KEY_UNNAMED))
         {
            unsigned pos = counts[key->bucket]++;
            settings_lazy_tags[pos] = key->tag;
            settings_lazy_names[pos] = (uint16_t)(key->code * SETTINGS_LIST_CAPACITY + k);
         }
      }
   }
   return token;
}

static rarch_setting_t *settings_lazy_get(unsigned k);

static VIDEO_NOINLINE rarch_setting_t *settings_lazy_find_name(
      const char *label, uint32_t h, uint16_t *slot)
{
   unsigned code = *slot / SETTINGS_LIST_CAPACITY;
   unsigned builder = *slot % SETTINGS_LIST_CAPACITY;
   rarch_setting_t *sl;
   rarch_setting_t *setting;

   if (code >= 256)
   {
      sl = settings_lazy_lists[builder];
      setting = sl + (code - 256);
      if (string_is_equal(label, setting->name))
         return setting;
      /* Only a matching fingerprint warrants another list scan. */
      if (settings_lazy_collision_hash(setting->name) != h)
         return NULL;
   }
   else
   {
      if (code != ((h >> 16) & 255))
         return NULL;
      if (!(sl = settings_lazy_get(builder)))
         return NULL;
   }

   for (setting = sl; setting->type != ST_NONE; setting++)
   {
      if (  setting->type <= ST_GROUP
         && setting->name
         && string_is_equal(label, setting->name))
      {
         if (setting - sl < UINT16_MAX / SETTINGS_LIST_CAPACITY - 256)
            *slot = (uint16_t)((setting - sl + 256) * SETTINGS_LIST_CAPACITY + builder);
         return setting;
      }
   }
   return NULL;
}

#ifndef RETROARCH_VALIDATION_DUMPS
static VIDEO_NOINLINE rarch_setting_t *settings_find_bind(const char *label)
{
   const char *suffix = label + 1;
   unsigned player = 0, slot;
   if (*suffix < '1' || *suffix > '9')
      return NULL;
   do
   {
      player = player * 10 + (*suffix++ - '0');
      if (player > MAX_USERS)
         return NULL;
   } while (*suffix >= '0' && *suffix <= '9');
   if (*suffix++ != '_')
      return NULL;
   slot = settings_lazy_hash(suffix) & (SETTINGS_BIND_SLOTS - 1);
   while (settings_bind_ids[slot])
   {
      unsigned id = settings_bind_ids[slot] - 1;
      uint8_t *row = &settings_bind_rows[player - 1][id];
      if (*row > 1)
      {
         rarch_setting_t *it = settings_lazy_lists[settings_lazy_player_base + player - 1]
               + (*row - 2);
         if (string_is_equal(label, it->name))
            return it;
      }
      else if (*row && string_is_equal(suffix, INPUT_CONFIG_BIND_MAP_GET(id)->base))
      {
         rarch_setting_t *sl = settings_lazy_get(settings_lazy_player_base + player - 1);
         if (!sl)
            return NULL;
         if (*row > 1)
         {
            sl += *row - 2;
            return string_is_equal(label, sl->name) ? sl : NULL;
         }
         for (; sl->type != ST_NONE; sl++)
            if (sl->type == ST_BIND && sl->name && string_is_equal(label, sl->name))
               return sl;
         return NULL;
      }
      slot = (slot + 1) & (SETTINGS_BIND_SLOTS - 1);
   }
   return NULL;
}
#endif

/**
 * menu_setting_find:
 * @label              : name of setting to search for
 *
 * Search for a setting with a specified name (@label).
 *
 * Returns: pointer to setting if found, NULL otherwise.
 **/
rarch_setting_t *menu_setting_find(const char *label)
{
   rarch_setting_t *setting;
   uint32_t h;
   const uint16_t *bucket;
   unsigned pos, end;

   if (!label || !settings_lazy_names)
      return NULL;

#ifndef RETROARCH_VALIDATION_DUMPS
   if (*label == 'p' && (setting = settings_find_bind(label)))
      goto found;
#endif
   h      = settings_lazy_fingerprint(settings_lazy_hash(label));
   bucket = settings_lazy_offsets + (h & 255);
   end    = bucket[1];
   for (pos = bucket[0]; pos < end; pos++)
   {
      if (settings_lazy_tags[pos] != (h >> 24))
         continue;
      if ((setting = settings_lazy_find_name(label, h, settings_lazy_names + pos)))
         goto found;
   }
   return NULL;

found:
   if (!setting->short_description || !*setting->short_description)
      return NULL;
   if (setting->actions->read)
      setting->actions->read(setting);
   return setting;
}

static VIDEO_NOINLINE rarch_setting_t *settings_lazy_scan_enum(
      enum msg_hash_enums enum_idx, unsigned slot, uint8_t b)
{
   rarch_setting_t *setting;
   unsigned k = (b - 1) % SETTINGS_LIST_CAPACITY;
   if (!(setting = settings_lazy_get(k)))
      return NULL;

   /* The builder may just have populated the starting block. */
   b = (uint8_t)(settings_lazy_enum2b[slot] - 1);
   setting += (b / SETTINGS_LIST_CAPACITY) << settings_lazy_shift[k];
   for (; setting->type != ST_NONE; setting++)
      if (setting->enum_idx == enum_idx && setting->type <= ST_GROUP)
      {
         settings_lazy_recent[(unsigned)enum_idx % ARRAY_SIZE(settings_lazy_recent)] = setting;
         return setting;
      }
   return NULL;
}

static VIDEO_NOINLINE rarch_setting_t *settings_lazy_find_enum(
      enum msg_hash_enums enum_idx)
{
   unsigned bucket = (unsigned)enum_idx % ARRAY_SIZE(settings_lazy_recent);
   rarch_setting_t *setting = settings_lazy_recent[bucket];
   unsigned slot = (unsigned)enum_idx - settings_lazy_enum_base;
   uint8_t b;

   if (setting && setting->enum_idx == enum_idx)
      return setting;
   if (slot >= settings_lazy_enum_count)
      return NULL;
   slot = settings_lazy_slot(slot);
   if (!(b = settings_lazy_enum2b[slot]))
      return NULL;
   return settings_lazy_scan_enum(enum_idx, slot, b);
}

rarch_setting_t *menu_setting_cached_enum(enum msg_hash_enums id)
{
   return settings_lazy_last && settings_lazy_last->enum_idx == id
         ? settings_lazy_last : NULL;
}

VIDEO_NOINLINE rarch_setting_t *menu_setting_find_enum(enum msg_hash_enums enum_idx)
{
   rarch_setting_t *setting = settings_lazy_last;

   /* Display list construction and callback binding revisit the same
    * rows. Their addresses are stable until settings_lazy_free().
    * Keep consecutive hits cheap and run read callbacks on every hit. */
   if (!setting || setting->enum_idx != enum_idx)
   {
      if (!(setting = settings_lazy_find_enum(enum_idx)))
         return NULL;
      settings_lazy_last = setting;
   }

   if (!setting->short_description || !*setting->short_description)
      return NULL;

   if (setting->actions->read)
      setting->actions->read(setting);

   return setting;
}

int menu_setting_set(unsigned type, unsigned action, bool wraparound)
{
   int ret                    = 0;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t selection           = menu_st->selection_ptr;
   menu_file_list_cbs_t *cbs  = selection_buf ?
      (menu_file_list_cbs_t*)menu_rows_get_actiondata_at_offset(selection_buf, selection) : NULL;

   if (!cbs)
      return 0;

   ret = menu_action_handle_setting(cbs->setting,
         type, action, wraparound);

   if (ret == -1)
      return 0;
   return ret;
}

/**
 * setting_action_start_savestates:
 * @data               : pointer to setting
 *
 * Function callback for 'Savestate' action's 'Action Start'
 * function pointer.
 *
 * Returns: 0 on success, -1 on error.
 **/
static int setting_action_start_input_device_index(rarch_setting_t *setting)
{
   settings_t      *settings = config_get_ptr();

   if (!setting || !settings)
      return -1;

   configuration_set_uint(settings,
         settings->uints.input_joypad_index[setting->index_offset],
         setting->index_offset);
   input_driver_deadzones_refresh();
   return 0;
}

static int setting_action_start_input_device_reservation_type(rarch_setting_t *setting)
{
   settings_t      *settings = config_get_ptr();

   if (!setting || !settings)
      return -1;

   configuration_set_uint(settings,
         settings->uints.input_device_reservation_type[setting->index_offset],
         INPUT_DEVICE_RESERVATION_NONE);
   return 0;
}

static int setting_action_start_input_device_reserved_device_name(
   rarch_setting_t *setting)
{
   int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
   settings_t      *settings = config_get_ptr();

   if (!setting || !settings)
      return -1;

   configuration_set_string(settings,
         settings->arrays.input_reserved_devices[setting->index_offset],
         "");

   command_event(CMD_EVENT_REINIT, &reinit_flags);
   return 0;
}

static int setting_action_start_custom_vp_width(rarch_setting_t *setting)
{
   video_viewport_t vp;
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   settings_t                 *settings = config_get_ptr();
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned width                 = VIDEO_SCALE_W(custom->dims);

   if (!settings || !av_info)
      return -1;

   video_driver_get_viewport_info(&vp);

   if (settings->bools.video_scale_integer)
   {
      struct retro_game_geometry *geom = (struct retro_game_geometry*)
         &av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
         width = ((width + geom->base_height - 1) /
               geom->base_height) * geom->base_height;
      else
         width = ((width + geom->base_width - 1) /
               geom->base_width) * geom->base_width;
   }
   else
      width = VIDEO_SCALE_W(vp.full_dims) - VIDEO_POS_X(custom->pos);

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_W(custom->dims, width);

   return 0;
}

static int setting_action_start_custom_vp_height(rarch_setting_t *setting)
{
   video_viewport_t vp;
   video_driver_state_t *video_st       = video_state_get_ptr();
   struct retro_system_av_info *av_info = &video_st->av_info;
   settings_t                 *settings = config_get_ptr();
   video_viewport_settings_t   *custom  = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
   unsigned height                = VIDEO_SCALE_H(custom->dims);
   bool video_scale_integer             = settings->bools.video_scale_integer;

   if (!av_info)
      return -1;

   video_driver_get_viewport_info(&vp);

   if (video_scale_integer)
   {
      struct retro_game_geometry *geom = (struct retro_game_geometry*)
         &av_info->geometry;
      unsigned int rotation = retroarch_get_rotation();
      if (rotation % 2)
         height = ((height + geom->base_width - 1) /
               geom->base_width) * geom->base_width;
      else
         height = ((height + geom->base_height - 1) /
               geom->base_height) * geom->base_height;
   }
   else
      height = VIDEO_SCALE_H(vp.full_dims) - VIDEO_POS_Y(custom->pos);

   /* aspectratio_lut[ASPECT_RATIO_CUSTOM].value
    * is updated in general_write_handler() */

   VIDEO_SCALE_PUT_H(custom->dims, height);

   return 0;
}

static int setting_action_start_libretro_device_type(rarch_setting_t *setting)
{
   if (!setting || setting_generic_action_start_default(setting) != 0)
      return -1;

   menu_setting_libretro_device_set(setting->index_offset,
         RETRO_DEVICE_JOYPAD);

   return 0;
}

static int setting_action_start_input_remap_port(rarch_setting_t *setting)
{
   unsigned port, was;
   settings_t *settings                    = config_get_ptr();
   struct menu_state *menu_st              = menu_state_get_ptr();

   if (!setting)
      return -1;

   port                                    = setting->index_offset;
   was                                     = input_remapping_user_port(port);
   settings->uints.input_remap_ports[port] = port;
   setting_input_remap_port_follow(menu_st, was,
         input_remapping_user_port(port));
   input_first_press_set_by_hand(port);

   /* Must be called whenever settings->uints.input_remap_ports
    * is modified */
   input_remapping_update_port_map();

   /* Changing mapped port may leave a core port unused;
    * reinitialise controllers to ensure that any such
    * ports are set to 'RETRO_DEVICE_NONE' */
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);

   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_action_start_video_refresh_rate_auto(
      rarch_setting_t *setting)
{
   video_driver_monitor_reset();
   return 0;
}

static int setting_action_start_video_refresh_rate_polled(
      rarch_setting_t *setting)
{
   /* Relay action to ok to prevent duplicate notifications */
   return setting_action_ok_video_refresh_rate_polled(setting, 0, false);
}

static int setting_action_start_input_keyboard_index(rarch_setting_t *setting)
{
   settings_t      *settings = config_get_ptr();

   if (!setting || !settings)
      return -1;

   configuration_set_uint(settings,
         settings->uints.input_keyboard_index[setting->index_offset], 0);
   input_keyboard_pin_from_index(setting->index_offset);
   return 0;
}

static int setting_action_start_input_mouse_index(rarch_setting_t *setting)
{
   settings_t      *settings = config_get_ptr();

   if (!setting || !settings)
      return -1;

   configuration_set_uint(settings,
         settings->uints.input_mouse_index[setting->index_offset],
         setting->index_offset);
   /* back to the port's own number, and to no mouse in particular */
   input_mouse_pin_from_index(setting->index_offset, false);
   return 0;
}

/**
 ******* ACTION TOGGLE CALLBACK FUNCTIONS *******
**/

static int setting_action_right_analog_dpad_mode(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t *settings = config_get_ptr();
   unsigned port        = 0;

   if (!setting)
      return -1;

   port = setting->index_offset;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   settings->uints.input_analog_dpad_mode[port] =
      (settings->uints.input_analog_dpad_mode[port] + 1)
      % ANALOG_DPAD_LAST;

   return 0;
}

static int setting_action_right_libretro_device_type(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   unsigned current_device, current_idx, i, devices[128],
            types = 0, port = 0;
   struct menu_state *menu_st     = menu_state_get_ptr();

   if (!setting)
      return -1;

   port           = setting->index_offset;
   types          = libretro_device_get_size(devices, ARRAY_SIZE(devices), port);
   current_device = input_config_get_device(port);
   current_idx    = 0;
   for (i = 0; i < types; i++)
   {
      if (current_device != devices[i])
         continue;

      current_idx = i;
      break;
   }

   current_device = devices
      [(current_idx + 1) % types];

   menu_setting_libretro_device_set(port, current_device);

   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_action_right_input_remap_port(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   unsigned port              = 0;
   unsigned was;
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();

   if (!setting)
      return -1;

   port = setting->index_offset;
   was  = input_remapping_user_port(port);

   if (settings->uints.input_remap_ports[port] < MAX_USERS)
      settings->uints.input_remap_ports[port]++;
   else
      settings->uints.input_remap_ports[port] = 0;
   setting_input_remap_port_follow(menu_st, was,
         input_remapping_user_port(port));
   input_first_press_set_by_hand(port);

   /* Must be called whenever settings->uints.input_remap_ports
    * is modified */
   input_remapping_update_port_map();

   /* Changing mapped port may leave a core port unused;
    * reinitialise controllers to ensure that any such
    * ports are set to 'RETRO_DEVICE_NONE' */
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);

   menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                              |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_action_right_input_device_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;
   unsigned p_new            = 0;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_joypad_index[setting->index_offset];

   if (*p < MAX_INPUT_DEVICES - 1)
      p_new = *p + 1;
   else
      p_new = 0;

   if (setting_action_input_device_index_prevent(setting, settings, *p, p_new))
      return 0;

   *p = p_new;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_action_right_input_device_reservation_type(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_device_reservation_type[setting->index_offset];

   if (*p < INPUT_DEVICE_RESERVATION_LAST - 1)
      (*p)++;
   else
      *p = 0;

   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_action_right_input_keyboard_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;
   unsigned n                = setting_input_keyboard_count();

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_keyboard_index[setting->index_offset];

   if (*p < n)
      (*p)++;
   else
      *p = 0;

   input_keyboard_pin_from_index(setting->index_offset);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

static int setting_action_right_input_mouse_index(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   settings_t      *settings = config_get_ptr();
   unsigned *p               = NULL;

   if (!setting || !settings)
      return -1;

   p = &settings->uints.input_mouse_index[setting->index_offset];

   /* to the next mouse; see setting_action_left_input_mouse_index() */
   {
      unsigned tries;
      for (tries = 0; tries < MAX_INPUT_DEVICES; tries++)
      {
         if (*p < MAX_INPUT_DEVICES - 1)
            (*p)++;
         else
            *p = 0;
         if (input_config_mouse_offered(*p))
            break;
      }
   }

   input_mouse_pin_from_index(setting->index_offset, true);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return 0;
}

#ifdef HAVE_SMBCLIENT
static size_t setting_get_string_representation_smb_auth(
   rarch_setting_t *setting, char *s, size_t len)
{
   unsigned val;

   if (!setting || !setting->value.target.integer)
      return 0;

   val = *setting->value.target.integer;

   switch (val)
   {
      case RETRO_SMB2_SEC_NTLMSSP: /* SMB2_SEC_NTLMSSP */
         return strlcpy_lit(s, "NTLMSSP", len);
      case RETRO_SMB2_SEC_KRB5: /* SMB2_SEC_KRB5 */
         return strlcpy_lit(s, "Kerberos", len);
      default:
         return setting_copy_message( MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SEC_KRB_OR_NTLM, s, len);
   }
}

static size_t setting_get_string_representation_smb_password(
      rarch_setting_t *setting,
      char *s, size_t len)
{
   const char *password;

   if (!setting || !len)
      return 0;

   password = setting->value.target.string;
   if (!password || !*password)
      strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
   else
   {
      size_t i;

      for (i = 0; i < len - 1 && password[i]; i++)
         s[i] = '*';
      s[i] = '\0';
   }

   return 0;
}
#endif

/**
 ******* ACTION OK CALLBACK FUNCTIONS *******
**/

static size_t
setting_get_string_representation_st_float_video_refresh_rate_polled(
      rarch_setting_t *setting, char *s, size_t len)
{
    return snprintf(s, len, "%.3f Hz", video_driver_get_refresh_rate());
}

static size_t
setting_get_string_representation_st_float_video_refresh_rate_auto(
      rarch_setting_t *setting, char *s, size_t len)
{
   double video_refresh_rate = 0.0;
   double deviation          = 0.0;
   unsigned sample_points    = 0;
   if (!setting)
      return 0;
   if (video_monitor_fps_statistics(&video_refresh_rate,
            &deviation, &sample_points))
   {
      gfx_animation_t *p_anim   = anim_get_ptr();
      size_t _len = snprintf(s, len, "%.3f Hz (%.1f%% dev, %u samples)",
            video_refresh_rate, 100.0 * deviation, sample_points);
      GFX_ANIMATION_SET_ACTIVE(p_anim);
      return _len;
   }
   return setting_copy_message( MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE, s, len);
}

#ifdef HAVE_LIBNX
static size_t get_string_representation_split_joycon(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings  = config_get_ptr();
   unsigned index_offset = setting->index_offset;
   unsigned map          = settings->uints.input_split_joycon[index_offset];
   if (map == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   return setting_copy_message( MENU_ENUM_LABEL_VALUE_ON, s, len);
}
#endif

static size_t get_string_representation_input_device_index(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   size_t _len          = 0;
   unsigned map         = 0;

   if (!setting || !settings)
      return 0;

   map = settings->uints.input_joypad_index[setting->index_offset];

   if (map < MAX_INPUT_DEVICES)
   {
      const char *device_name = input_config_get_device_display_name(map)
            ? input_config_get_device_display_name(map)
            : input_config_get_device_name(map);

      _len = snprintf(s, len,
            "#%u: %s",
            map + 1,
            (device_name && *device_name)
                  ? device_name
                  : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE));

      /* with a name of its own, no call: one load and a bit */
      if (     (input_devices_tagged & (1u << map))
            && device_name && *device_name && _len < len)
         _len += input_config_get_device_tag(map, true, s + _len,
               len - _len);

      /* several ports on one pad is allowed; say so, in case it is
       * not what was meant */
      if (_len < len)
      {
         unsigned i;
         unsigned users = settings->uints.input_max_users;
         for (i = 0; i < users && i < MAX_USERS; i++)
         {
            if (     i != setting->index_offset
                  && settings->uints.input_joypad_index[i] == map)
            {
               _len += strlcpy(s + _len, " (", len - _len);
               if (_len < len)
                  _len += snprintf(s + _len, len - _len,
                        msg_hash_to_str(MSG_INPUT_DEVICE_INDEX_SHARED), i + 1);
               if (_len < len)
                  _len += strlcpy(s + _len, ")", len - _len);
               break;
            }
         }
      }
   }

   if (!s || !*s)
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED), len);
   if (len && _len >= len)
      _len = len - 1;
   return _len;
}

static size_t get_string_representation_input_device_reservation_type(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t      *settings = config_get_ptr();
   unsigned map              = 0;
   if (!setting || !settings)
      return 0;
   map = settings->uints.input_device_reservation_type[setting->index_offset];
   if (map == INPUT_DEVICE_RESERVATION_NONE)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   else if (map == INPUT_DEVICE_RESERVATION_PREFERRED)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_DEVICE_RESERVATION_PREFERRED, s, len);
   else if (map == INPUT_DEVICE_RESERVATION_RESERVED)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_DEVICE_RESERVATION_RESERVED, s, len);
   return setting_copy_message( MENU_ENUM_LABEL_VALUE_DISABLED, s, len);
}

static size_t setting_get_string_representation_input_device_reserved_device_name(rarch_setting_t *setting, char *s, size_t len)
{
   const char *str;
   if (!setting)
      return 0;
   if (!setting->value.target.string || !*setting->value.target.string)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_OFF, s, len);
   str = setting->value.target.string;
   if (   ((str[0] >= '0' && str[0] <= '9') || (str[0] >= 'a' && str[0] <= 'f') || (str[0] >= 'A' && str[0] <= 'F'))
       && ((str[1] >= '0' && str[1] <= '9') || (str[1] >= 'a' && str[1] <= 'f') || (str[1] >= 'A' && str[1] <= 'F'))
       && ((str[2] >= '0' && str[2] <= '9') || (str[2] >= 'a' && str[2] <= 'f') || (str[2] >= 'A' && str[2] <= 'F'))
       && ((str[3] >= '0' && str[3] <= '9') || (str[3] >= 'a' && str[3] <= 'f') || (str[3] >= 'A' && str[3] <= 'F'))
       && str[4] == ':'
       && ((str[5] >= '0' && str[5] <= '9') || (str[5] >= 'a' && str[5] <= 'f') || (str[5] >= 'A' && str[5] <= 'F'))
       && ((str[6] >= '0' && str[6] <= '9') || (str[6] >= 'a' && str[6] <= 'f') || (str[6] >= 'A' && str[6] <= 'F'))
       && ((str[7] >= '0' && str[7] <= '9') || (str[7] >= 'a' && str[7] <= 'f') || (str[7] >= 'A' && str[7] <= 'F'))
       && ((str[8] >= '0' && str[8] <= '9') || (str[8] >= 'a' && str[8] <= 'f') || (str[8] >= 'A' && str[8] <= 'F'))
       && str[9] == ' ')
      return strlcpy(s, &str[10], len);
   return strlcpy(s, str, len);
}

size_t menu_setting_keyboard_index_name(unsigned idx, char *s, size_t len)
{
   const char *name;
   if (idx == 0)
      return setting_copy_message( MENU_ENUM_LABEL_VALUE_INPUT_KEYBOARD_INDEX_ALL, s, len);
   /* a keyboard that is not there is read as "All" until it is */
   name = input_config_get_keyboard_display_name(idx - 1);
   return snprintf(s, len, "#%u: %s", idx,
         name ? name : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE));
}

static size_t get_string_representation_input_keyboard_index(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   unsigned map         = 0;

   if (!setting || !settings)
      return 0;

   map = settings->uints.input_keyboard_index[setting->index_offset];

   /* pinned to a keyboard that is not plugged in: it is named, not a
    * number that is some other keyboard's now */
   if (input_keyboard_pin_absent(setting->index_offset))
      return snprintf(s, len,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_KEYBOARD_INDEX_ABSENT),
            settings->arrays.input_keyboard_device[setting->index_offset]);

   return menu_setting_keyboard_index_name(map, s, len);
}

static size_t get_string_representation_input_mouse_index(
      rarch_setting_t *setting, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   size_t _len          = 0;
   unsigned map         = 0;

   if (!setting || !settings)
      return 0;

   map = settings->uints.input_mouse_index[setting->index_offset];

   /* pinned to a mouse that is not plugged in: it is named, not a
    * number that is some other mouse's now */
   if (input_mouse_pin_absent(setting->index_offset))
      return snprintf(s, len,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_KEYBOARD_INDEX_ABSENT),
            settings->arrays.input_mouse_device[setting->index_offset]);

   if (map < MAX_INPUT_DEVICES)
   {
      const char *device_name = input_config_get_mouse_display_name(map);

      _len = snprintf(s, len,
            "#%u: %s",
            map + 1,
            (device_name && *device_name)
                  ? device_name
                  : (map > 0)
                        ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE)
                        : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE));
   }

   if (!s || !*s)
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED), len);
   return _len;
}

static unsigned setting_video_screen_mask(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_views_map_t *map = &video_st->views_core;
   unsigned i, mask = 0;
   /* A frame without a map is screen 1. */
   if (!video_st->views_presented)
      return 1u;
   for (i = 0; i < map->num_views && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (map->views[i].screen < RETRO_VIDEO_VIEWS_MAX)
         mask |= 1u << map->views[i].screen;
   /* An image screen has no view, but a quad of its own */
   for (i = 0; i < map->num_screens && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (map->image & (1u << i))
         mask |= 1u << i;
#ifdef HAVE_OPENXR
   if (     video_driver_vr_content_active()
         && (video_driver_xr_headset() & VIDEO_XR_HEADSET_TRACKING))
   {
      int eyes[2];
      if (video_views_eye_pair(map, eyes))
         mask &= ~(1u << map->views[eyes[0]].screen);
   }
#endif
   return mask;
}

/* @xr's member for a headset row, and its setting in @pref */
static void *setting_video_screen_xr_member(enum msg_hash_enums row,
      video_screen_xr_t *xr, unsigned *pref)
{
   switch (row)
   {
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_X:
         *pref = VIDEO_SCREEN_PREF_XR_X;
         return &xr->x;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_Y:
         *pref = VIDEO_SCREEN_PREF_XR_Y;
         return &xr->y;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_Z:
         *pref = VIDEO_SCREEN_PREF_XR_Z;
         return &xr->z;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_YAW:
         *pref = VIDEO_SCREEN_PREF_XR_YAW;
         return &xr->yaw;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_PITCH:
         *pref = VIDEO_SCREEN_PREF_XR_PITCH;
         return &xr->pitch;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_ROLL:
         *pref = VIDEO_SCREEN_PREF_XR_ROLL;
         return &xr->roll;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_SCALE:
         *pref = VIDEO_SCREEN_PREF_XR_SCALE;
         return &xr->scale;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_XR_VISIBLE:
         *pref = VIDEO_SCREEN_PREF_XR_VISIBLE;
         return &xr->visible;
      default:
         break;
   }
   return NULL;
}

/* Main thread: the selection moved into the screens offered now */
static unsigned setting_video_screen_select(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned screen = menu_st->video_screen_selected;
   unsigned mask = setting_video_screen_mask();
   if (screen >= RETRO_VIDEO_VIEWS_MAX || !(mask & (1u << screen)))
   {
      for (screen = 0; screen < RETRO_VIDEO_VIEWS_MAX; screen++)
         if (mask & (1u << screen))
            break;
      menu_st->video_screen_selected = screen < RETRO_VIDEO_VIEWS_MAX
         ? screen : 0;
   }
   setting_video_screen_xr_mask = mask;
   return mask;
}

/* Main thread, as the menu iterates: the selection moves into the
 * screens offered now, and the rows take its screen's values when it
 * moved or that screen's bit is in @moved. Returns whether the rows'
 * text can have changed. */
static bool setting_video_screen_xr_take(unsigned moved)
{
   video_screen_shown_t shown;
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned was               = menu_st->video_screen_selected;
   unsigned mask              = setting_video_screen_xr_mask;
   bool offered               = setting_video_screen_select() != mask;
   if (     menu_st->video_screen_selected == was
         && !(moved & (1u << was)))
      return offered;
   video_driver_screen_shown_read(menu_st->video_screen_selected, &shown);
   setting_video_screen_xr_value = shown.values.xr;
   return true;
}

static unsigned setting_video_screen_bind(rarch_setting_t *setting)
{
   video_screen_values_t values;
   void *member;
   unsigned pref;
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned screen;
   unsigned mask = setting_video_screen_select();
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_SELECTED)
   {
      setting->value.target.unsigned_integer = mask
         ? &menu_st->video_screen_selected : NULL;
      return mask;
   }
   if (!mask)
      return 0;
   screen = menu_st->video_screen_selected;
   setting->index_offset = screen;
   video_driver_screen_get(screen, &values);
   setting_video_screen_xr_value = values.xr;
   member = setting_video_screen_xr_member((enum msg_hash_enums)setting->enum_idx,
         &setting_video_screen_xr_value, &pref);
   if (member && setting->type == ST_BOOL)
      setting->value.target.boolean  = (bool*)member;
   else if (member)
      setting->value.target.fraction = (float*)member;
   return mask;
}

static void setting_video_screen_read(rarch_setting_t *setting)
{
   setting_video_screen_bind(setting);
}

/* Writes only a new value: the menu calls this after a Start too */
static void setting_video_screen_change(rarch_setting_t *setting)
{
   video_screen_values_t values;
   unsigned pref;
   void *member = setting_video_screen_xr_member((enum msg_hash_enums)setting->enum_idx,
         &values.xr, &pref);
   if (!member)
      return;
   video_driver_screen_get(setting->index_offset, &values);
   if (setting->type == ST_BOOL)
   {
      if (*(bool*)member == *setting->value.target.boolean)
         return;
      *(bool*)member = *setting->value.target.boolean;
   }
   else
   {
      if (*(float*)member == *setting->value.target.fraction)
         return;
      *(float*)member = *setting->value.target.fraction;
   }
   video_driver_screen_set(setting->index_offset,
         VIDEO_SCREEN_PREF_BIT(pref), &values);
}

/* Formats what the main thread published and selected; moves neither */
static size_t setting_video_screen_repr(rarch_setting_t *setting,
      char *s, size_t len)
{
   video_screen_shown_t shown;
   void *member;
   unsigned pref;
   unsigned screen = menu_state_get_ptr()->video_screen_selected;
   if (!setting_video_screen_xr_mask)
      return strlcpy(s, "", len);
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_SELECTED)
      return video_driver_screen_label(screen, "%u", s, len);
   video_driver_screen_shown_read(screen, &shown);
   member = setting_video_screen_xr_member((enum msg_hash_enums)setting->enum_idx,
         &shown.values.xr, &pref);
   if (member && setting->type == ST_FLOAT)
      return snprintf(s, len, setting_float_format(setting),
            *(float*)member);
   if (member && setting->type == ST_BOOL)
      return strlcpy(s, msg_hash_to_str(*(bool*)member
               ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF), len);
   return strlcpy(s, "", len);
}

static int setting_video_screen_step(rarch_setting_t *setting,
      size_t idx, bool right)
{
   unsigned mask = setting_video_screen_bind(setting);
   if (!mask)
      return -1;
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_SELECTED)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      unsigned screen = menu_st->video_screen_selected;
      unsigned i;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         screen = (screen + (right ? 1 : RETRO_VIDEO_VIEWS_MAX - 1))
            % RETRO_VIDEO_VIEWS_MAX;
         if (mask & (1u << screen))
            break;
      }
      if (i == RETRO_VIDEO_VIEWS_MAX)
         return -1;
      menu_st->video_screen_selected = screen;
      menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
         | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return 0;
   }
   if (setting->type == ST_BOOL)
      return setting_bool_action_ok_default(setting, idx, false);
   if (right)
      return setting_fraction_action_right_default(setting, idx, false);
   return setting_fraction_action_left_default(setting, idx, false);
}

static int setting_video_screen_left(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   return setting_video_screen_step(setting, idx, false);
}

static int setting_video_screen_right(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   return setting_video_screen_step(setting, idx, true);
}

static int setting_video_screen_start(rarch_setting_t *setting)
{
   unsigned pref;
   struct menu_state *menu_st = menu_state_get_ptr();
   if (!setting_video_screen_bind(setting))
      return -1;
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_SELECTED)
   {
      menu_st->video_screen_selected = RETRO_VIDEO_VIEWS_MAX;
      setting_video_screen_bind(setting);
      return 0;
   }
   if (!setting_video_screen_xr_member((enum msg_hash_enums)setting->enum_idx,
            &setting_video_screen_xr_value, &pref))
      return -1;
   /* This core's choice goes, or the global value is reset */
   video_driver_screen_set(setting->index_offset,
         VIDEO_SCREEN_PREF_BIT(pref), NULL);
   setting_video_screen_bind(setting);
   menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
      | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_video_screen_reset(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   settings_t *settings = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_XR_RESET_ALL)
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      unsigned screen, count         = RETRO_VIDEO_VIEWS_MAX;
      /* A views core's file holds only the screens it has */
      if (video_st->screen_prefs.in_use)
         count = video_st->views_presented
            ? video_st->views_core.num_screens : 1;
      for (screen = 0; screen < count && screen < RETRO_VIDEO_VIEWS_MAX;
            screen++)
         config_set_video_screen_xr(screen, NULL);
      config_reset_video_menu_xr(settings);
      settings->flags |= SETTINGS_FLG_MODIFIED;
   }
   else
   {
      if (!setting_video_screen_bind(setting))
         return -1;
      config_set_video_screen_xr(menu_st->video_screen_selected, NULL);
   }
   menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
      | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}

static int setting_video_screen_edit(rarch_setting_t *setting,
      size_t idx, bool wraparound)
{
   command_event(CMD_EVENT_HEADSET_EDIT_SCREENS, NULL);
   return 0;
}

static void general_read_handler(rarch_setting_t *setting)
{
   if (!setting || setting->enum_idx == MSG_UNKNOWN)
      return;

   switch (setting->enum_idx)
   {
      case MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW:
         *setting->value.target.fraction = config_get_ptr()->floats.audio_max_timing_skew;
         break;
      case MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA:
      {
         settings_t *settings = config_get_ptr();
         if (*setting->value.target.fraction < 0.0005)
         {
            configuration_set_bool(settings, settings->bools.audio_rate_control, false);
            audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, 0.0f);
         }
         else
         {
            configuration_set_bool(settings, settings->bools.audio_rate_control, true);
            audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, *setting->value.target.fraction);
         }
         break;
      }
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_AUTO:
         *setting->value.target.fraction = config_get_ptr()->floats.video_refresh_rate;
         break;
#ifdef ANDROID
      case MENU_ENUM_LABEL_INPUT_SELECT_PHYSICAL_KEYBOARD:
         setting->value.target.string = config_get_ptr()->arrays.input_android_physical_keyboard;
         break;
#endif
      default:
         break;
   }
}

static enum event_command write_handler_get_cmd(rarch_setting_t *setting)
{
   if (setting && setting->cmd_trigger_idx != CMD_EVENT_NONE)
   {
      uint32_t flags = setting->flags;
      if (flags & SD_FLAG_EXIT)
         if (*setting->value.target.boolean)
            *setting->value.target.boolean = false;

      if (     (flags & SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED)
            || (flags & SD_FLAG_CMD_APPLY_AUTO))
         return (enum event_command)setting->cmd_trigger_idx;
   }
   return CMD_EVENT_NONE;
}

static void write_handler_logging_verbosity(rarch_setting_t *setting)
{
   enum event_command rarch_cmd = CMD_EVENT_NONE;

   if (!setting)
      return;

   rarch_cmd                    = write_handler_get_cmd(setting);

   /* The framework has already written the bound copy when this
    * runs, so the freshly written value names the transition the
    * person asked for; verbosity_is_enabled() still holds the old
    * one. verbosity_enable() and verbosity_disable() carry it to the
    * flag the logging threads read and attach or detach the console,
    * which the direct write skips. */
   if (*setting->value.target.boolean)
   {
      settings_t *settings = config_get_ptr();
      rarch_log_file_init(
            settings->bools.log_to_file,
            settings->bools.log_to_file_timestamp,
            retroarch_log_dir());
      verbosity_enable();
   }
   else
   {
      verbosity_disable();
      rarch_log_file_deinit();
   }
   retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_VERBOSITY, NULL);

   if (     setting != setting_cmd_held_for
         && (rarch_cmd || (setting->flags & SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED)))
      command_event(rarch_cmd, NULL);
}

static void general_write_handler(rarch_setting_t *setting)
{
   int reinit_flags = DRIVERS_CMD_ALL;
   enum event_command rarch_cmd = CMD_EVENT_NONE;
   settings_t *settings         = config_get_ptr();
   unsigned vp_w, vp_h;

   if (!setting)
      return;

   rarch_cmd                    = write_handler_get_cmd(setting);

   /* each port's deadzones worked out again: a deadzone setting, or a
    * port's controller, may be what was written (sixteen ports, and
    * only on a write) */
   input_driver_deadzones_refresh();

   /* a mouse picked for a port from the list of them: the port is
    * pinned to that mouse */
   if (     setting->enum_idx >= MENU_ENUM_LABEL_INPUT_MOUSE_INDEX
         && setting->enum_idx <= MENU_ENUM_LABEL_INPUT_MOUSE_INDEX_LAST)
      input_mouse_pin_from_index(setting->index_offset, true);
   /* and a keyboard, the same */
   if (     setting->enum_idx >= MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX
         && setting->enum_idx <= MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX_LAST)
      input_keyboard_pin_from_index(setting->index_offset);
   /* and a controller, over Plays As moves or the headset's */
   if (     setting->enum_idx >= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX
         && setting->enum_idx <= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX_LAST)
      input_driver_ports_user_set(setting->index_offset);
#ifdef HAVE_VIDEO_WINDOWS
   if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE)
      video_driver_restore_windows();
   /* a screen sent back to the main window gets another try at the
    * window or display it is now given */
   else if (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS
         || setting->enum_idx == MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY
         || setting->enum_idx == MENU_ENUM_LABEL_VIDEO_NOTIFICATIONS_WINDOW)
      video_driver_retry_windows();
#endif

   switch (setting->enum_idx)
   {
#ifdef HAVE_SWITCH_MTP
      case MENU_ENUM_LABEL_SWITCH_MTP_ENABLE:
         switch_mtp_enable(settings->bools.switch_mtp_enable);
         break;
#endif
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE:
         if (!settings->bools.pyrowave_discovery_enable)
         {
            if (record_pyrowave_lan_sending()) command_event(CMD_EVENT_RECORD_DEINIT, NULL);
            record_pyrowave_lan_stop();
            if (record_pyrowave_receiver_port()) record_pyrowave_receiver_stop();
         }
         break;
      case MENU_ENUM_LABEL_PYROWAVE_DEVICE_NAME:
      case MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY:
         if (record_pyrowave_lan_sending()) command_event(CMD_EVENT_RECORD_DEINIT, NULL);
         record_pyrowave_lan_stop();
         record_pyrowave_receiver_stop();
         break;
#endif
      case MENU_ENUM_LABEL_VIDEO_GPU_INDEX:
         video_driver_gpu_index_select(video_context_driver_get_api(),
               *setting->value.target.integer);
         break;
      case MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         video_shader_toggle(settings, true);
#endif
         break;
      case MENU_ENUM_LABEL_VIDEO_SCANLINE_SYNC:
         /* Lock from fresh output lines rather than whatever the last
          * time it was on left behind */
         if (*setting->value.target.boolean)
            video_driver_scanline_init();
         break;
      case MENU_ENUM_LABEL_VIDEO_THREADED:
         if (*setting->value.target.boolean)
            task_queue_set_threaded();
         else
            task_queue_unset_threaded();
         break;
#if defined(HAVE_NETWORKING) && defined(HAVE_SSL)
      case MENU_ENUM_LABEL_TLS_VERIFY_MODE:
         /* Push the new policy to the active SSL backend so it takes
          * effect on the next HTTPS connection without a restart. */
         ssl_socket_set_verify_mode(*setting->value.target.unsigned_integer);
         break;
#endif
#ifdef HAVE_SMBCLIENT
      case MENU_ENUM_LABEL_SMB_CLIENT_SERVER:
      case MENU_ENUM_LABEL_SMB_CLIENT_SHARE:
      case MENU_ENUM_LABEL_SMB_CLIENT_SUBDIR:
      case MENU_ENUM_LABEL_SMB_CLIENT_USERNAME:
      case MENU_ENUM_LABEL_SMB_CLIENT_PASSWORD:
      case MENU_ENUM_LABEL_SMB_CLIENT_WORKGROUP:
      case MENU_ENUM_LABEL_SMB_CLIENT_REALM:
      case MENU_ENUM_LABEL_SMB_CLIENT_KDC:
      case MENU_ENUM_LABEL_SMB_CLIENT_AUTH_MODE:
      case MENU_ENUM_LABEL_SMB_CLIENT_NUM_CONTEXTS:
      case MENU_ENUM_LABEL_SMB_CLIENT_TIMEOUT:
      case MENU_ENUM_LABEL_SMB_CLIENT_READAHEAD:
         /* the client keeps copies of the numbers */
         retroarch_smb_init();
         break;
#endif
#ifdef HAVE_NFSCLIENT
      case MENU_ENUM_LABEL_NFS_CLIENT_SERVER:
      case MENU_ENUM_LABEL_NFS_CLIENT_EXPORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_TIMEOUT:
      case MENU_ENUM_LABEL_NFS_CLIENT_NUM_CONTEXTS:
      case MENU_ENUM_LABEL_NFS_CLIENT_PORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_MOUNT_PORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_VERSION:
      case MENU_ENUM_LABEL_NFS_CLIENT_READAHEAD:
         /* the client keeps copies of the numbers, and connections
          * made with the old settings */
         retroarch_nfs_init();
         break;
#endif
#ifndef HAVE_LAKKA
      case MENU_ENUM_LABEL_GAMEMODE_ENABLE:
         if (frontend_driver_has_gamemode())
         {
            bool on = *setting->value.target.boolean;

            if (!frontend_driver_set_gamemode(on) && on)
            {
#ifdef __linux__
               const char *_msg = msg_hash_to_str(MSG_FAILED_TO_ENTER_GAMEMODE_LINUX);
#else
               const char *_msg = msg_hash_to_str(MSG_FAILED_TO_ENTER_GAMEMODE);
#endif
               /* If we failed to enable game mode, display
                * a notification and force disable the feature */
               setting_notify(_msg, 180, MESSAGE_QUEUE_CATEGORY_INFO);
               configuration_set_bool(settings,
                     settings->bools.gamemode_enable, false);
            }
         }
         break;
#endif /*HAVE_LAKKA*/
     case MENU_ENUM_LABEL_INPUT_POLL_TYPE_BEHAVIOR:
         core_set_poll_type(*setting->value.target.integer);
         break;
      case MENU_ENUM_LABEL_VIDEO_FONT_PATH:
      case MENU_ENUM_LABEL_VIDEO_FONT_SIZE:
      {
         int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
         /* The OSD font is rebuilt where it stands: the font_data_t
          * keeps its address, so nothing holding one has to be told,
          * and the generation bump recomputes the derived metrics on
          * the next frame.
          *
          * Widget fonts are left to gfx_widgets_iterate(), which
          * watches the same path and re-runs its layout with the
          * driver up. Size does not reach them at all - it applies to
          * the statistics display once widgets are in use.
          *
          * The fallback covers the drivers that keep a private font
          * and need a reinit for the change to land. */
         if (!font_driver_reinit_osd(settings->paths.path_font,
                  settings->floats.video_font_size))
            command_event(CMD_EVENT_REINIT, &reinit_flags);
         break;
      }
      case MENU_ENUM_LABEL_USER_LANGUAGE:
         /* Written already, but not set: it is the user's choice now, also
          * where it is the English that stood in for another */
         msg_hash_set_uint(MSG_HASH_USER_LANGUAGE, *setting->value.target.unsigned_integer);
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) && defined(HAVE_MENU)
         /* The native Win32 menubar bakes translated strings at
          * menu-creation time (popup headers in particular have no
          * resource ID and so are not walked by win32_localize_menu
          * afterwards). Rebuild the whole menubar so every string -
          * including popup headers - reflects the new language. */
         win32_menubar_rebuild();
#endif
         /* Arabic and Persian, Chinese and Korean each want a
          * different face. Rebuild the fonts that follow the language
          * where they stand: each font_data_t keeps its address, so
          * nothing holding one has to be told, and the generation bump
          * makes the derived metrics recompute on the next frame.
          * A context reset would do it too, at the cost of tearing
          * down video, audio and input to change a typeface. */
         font_driver_reload_fonts();
         break;
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER:
         {
            video_driver_state_t *video_st       = video_state_get_ptr();
            struct retro_system_av_info *av_info = &video_st->av_info;
            video_viewport_settings_t *custom_vp     = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);

            if (*setting->value.target.boolean)
            {
               unsigned rotation                = retroarch_get_rotation();
               unsigned base_width              = 0;
               unsigned base_height             = 0;
               struct retro_game_geometry *geom = (struct retro_game_geometry*)&av_info->geometry;

               custom_vp->pos       = 0;

               {
                  unsigned cache_dims = 0;
                  video_driver_cached_frame_info(&cache_dims, NULL, NULL);
                  base_width        = (geom->base_width)
                     ? geom->base_width  : VIDEO_SCALE_W(cache_dims);
                  base_height       = (geom->base_height)
                     ? geom->base_height : VIDEO_SCALE_H(cache_dims);
               }

               if (base_width <= 4 || base_height <= 4)
               {
                  base_width        = (rotation % 2) ? 240 : 320;
                  base_height       = (rotation % 2) ? 320 : 240;
               }

               vp_w = VIDEO_SCALE_W(custom_vp->dims);
               vp_h = VIDEO_SCALE_H(custom_vp->dims);

               if (rotation % 2)
               {
                  custom_vp->dims   = VIDEO_SCALE_PACK(
                        ((vp_w + base_height - 1) / base_height)
                              * base_height,
                        ((vp_h + base_width - 1) / base_width)
                              * base_width);
               }
               else
               {
                  custom_vp->dims   = VIDEO_SCALE_PACK(
                        ((vp_w + base_width - 1) / base_width)
                              * base_width,
                        ((vp_h + base_height - 1) / base_height)
                              * base_height);
               }

               aspectratio_lut[ASPECT_RATIO_CUSTOM].value =
                     (float)VIDEO_SCALE_W(custom_vp->dims)
                           / VIDEO_SCALE_H(custom_vp->dims);
            }
         }
         break;
      case MENU_ENUM_LABEL_HELP:
         if (*setting->value.target.boolean)
         {
            menu_displaylist_info_t info;
            struct menu_state *menu_st   = menu_state_get_ptr();
            menu_list_t *menu_list       = menu_st->entries.list;
            menu_rows_t *menu_stack      = MENU_LIST_GET(menu_list, 0);

            menu_displaylist_info_init(&info);

            info.enum_idx                = MENU_ENUM_LABEL_HELP;
            info.label                   = strdup(MENU_ENUM_LABEL_HELP_STR);
            info.list                    = menu_stack;

            if (menu_displaylist_ctl(DISPLAYLIST_GENERIC, &info, settings))
               menu_displaylist_process(&info);
            menu_displaylist_info_free(&info);
            *setting->value.target.boolean = false;
            if (setting->actions->change)
               setting->actions->change(setting);
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION:
         /* If enabling BFI, auto disable other sync settings
            that do not work together with BFI */
         if (*setting->value.target.unsigned_integer > 0)
         {
            configuration_set_uint(settings,
               settings->uints.video_swap_interval,
               0);
            configuration_set_uint(settings,
               settings->uints.video_frame_delay,
               0);
            configuration_set_bool(settings,
               settings->bools.video_frame_delay_auto,
               0);
            configuration_set_bool(settings,
               settings->bools.vrr_runloop_enable,
               0);
            configuration_set_uint(settings,
               settings->uints.video_shader_subframes,
               1);

             /* Set reasonable default for dark frames for current BFI value.
                Even results OR odd 60Hz multiples should be mostly immune
                to LCD voltage retention.
                Nothing to be done for 120hz except phase retention usage
                if needed. */
            if (*setting->value.target.unsigned_integer == 1)
            {
               configuration_set_uint(settings,
                  settings->uints.video_bfi_dark_frames,
                  1);
            }
            /* Odd 60hz multiples, safe to nudge result over 50% for more clarity by default */
            else if ((*setting->value.target.unsigned_integer + 1) % 2 != 0)
            {
               configuration_set_uint(settings,
                  settings->uints.video_bfi_dark_frames,
                  ((*setting->value.target.unsigned_integer + 1) / 2) + 1);
            }
            /* Odd result on even multiple, bump result up one */
            else if (((*setting->value.target.unsigned_integer + 1) / 2) % 2 != 0)
            {
               configuration_set_uint(settings,
                  settings->uints.video_bfi_dark_frames,
                  ((*setting->value.target.unsigned_integer + 1) / 2) + 1);
            }
            /* Even result on even multiple, leave alone */
            else
            {
               configuration_set_uint(settings,
                  settings->uints.video_bfi_dark_frames,
                  ((*setting->value.target.unsigned_integer + 1) / 2));
            }
         }
#ifdef HAVE_CHEEVOS
         rcheevos_validate_config_settings();
#endif
         break;
      case MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES:
         /* If enabling BFI, auto disable other sync settings
            that do not work together with subframes */
         if (*setting->value.target.unsigned_integer > 1)
         {
            configuration_set_uint(settings,
               settings->uints.video_swap_interval,
               0);
            configuration_set_uint(settings,
               settings->uints.video_frame_delay,
               0);
            configuration_set_bool(settings,
               settings->bools.video_frame_delay_auto,
               0);
            configuration_set_uint(settings,
               settings->uints.video_black_frame_insertion,
               0);
         }
#ifdef HAVE_CHEEVOS
         rcheevos_validate_config_settings();
#endif
         break;
      case MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES:
         /* Limit choice to max possible for current BFI Hz Setting */
         if (*setting->value.target.unsigned_integer > settings->uints.video_black_frame_insertion)
            configuration_set_uint(settings,
               settings->uints.video_bfi_dark_frames,
               settings->uints.video_black_frame_insertion);
         break;
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY:
         /* Recalibrate frame delay */
         video_state_get_ptr()->frame_delay_target = 0;
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO:
      case MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL:
      case MENU_ENUM_LABEL_VRR_RUNLOOP_ENABLE:
         /* BFI or shader subframes doesn't play nice with any of these */
         configuration_set_bool(settings,
            settings->uints.video_black_frame_insertion,
            0);
#ifdef HAVE_CHEEVOS
         rcheevos_validate_config_settings();
#endif
         /* Sync to Exact Content Framerate only changes the audio/video
          * system rates (audio locks to the exact content rate instead of the
          * display refresh) plus the per-frame swap interval, so re-adjust the
          * rates in place rather than reinitialising the drivers -- the runloop
          * reads vrr_runloop_enable every frame. */
         if (setting->enum_idx == MENU_ENUM_LABEL_VRR_RUNLOOP_ENABLE)
            driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE,
                  &settings->floats.video_refresh_rate);
         break;
      case MENU_ENUM_LABEL_VIDEO_VSYNC:
      case MENU_ENUM_LABEL_VIDEO_THREADED_DISPLAY_PACING:
         /* Either decides whether the core keeps the content's rate or
          * the display's, and so whether audio is skewed: the rates
          * are adjusted in place */
         driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE,
               &settings->floats.video_refresh_rate);
         break;

      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_AUTO:
         driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, setting->value.target.fraction);

         /* In case refresh rate update forced non-block video. */
         rarch_cmd = CMD_EVENT_VIDEO_SET_BLOCKING_STATE;
         break;
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED:
         driver_ctl(RARCH_DRIVER_CTL_SET_REFRESH_RATE, setting->value.target.fraction);

         /* In case refresh rate update forced non-block video. */
         rarch_cmd = CMD_EVENT_VIDEO_SET_BLOCKING_STATE;
         break;
#if defined(DINGUX) && defined(DINGUX_BETA)
      case MENU_ENUM_LABEL_VIDEO_DINGUX_REFRESH_RATE:
         {
            enum dingux_refresh_rate
               current_refresh_rate      = DINGUX_REFRESH_RATE_60HZ;
            enum dingux_refresh_rate
               target_refresh_rate       =
                  (enum dingux_refresh_rate)settings->uints.video_dingux_refresh_rate;
            bool refresh_rate_valid      = false;

            /* Get current refresh rate */
            refresh_rate_valid = dingux_get_video_refresh_rate(&current_refresh_rate);

            /* Check if refresh rate has changed */
            if (!refresh_rate_valid ||
                (current_refresh_rate != target_refresh_rate))
            {
               /* Get floating point representation of
                * new refresh rate */
               float hw_refresh_rate = 60.0f;

               switch (target_refresh_rate)
               {
                  case DINGUX_REFRESH_RATE_50HZ:
                     hw_refresh_rate = 50.0f;
                  default:
                     break;
               }

               /* Manually update 'settings->floats.video_refresh_rate'
                * (required for correct timing adjustments when
                * reinitialising drivers) */
               configuration_set_float(settings,
                     settings->floats.video_refresh_rate,
                     hw_refresh_rate);

               /* Trigger driver reinitialisation */
               rarch_cmd = CMD_EVENT_REINIT;
            }
         }
         break;
#endif
      case MENU_ENUM_LABEL_VIDEO_SCALE:
         settings->flags                  |= SETTINGS_FLG_MODIFIED;
         settings->uints.video_scale       = *setting->value.target.unsigned_integer;

         rarch_cmd = CMD_EVENT_APPLY_WINDOWED_SCALE;
         break;
      case MENU_ENUM_LABEL_SORT_SAVEFILES_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_REWIND_ENABLE:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            /* Toggling rewind support shows or hides the dependent
             * rewind items (granularity, buffer size, ...), so force
             * the page to rebuild immediately. The setting value is
             * already written by the framework before this handler
             * runs, and the CMD_EVENT_REWIND_TOGGLE attached to the
             * setting still fires via rarch_cmd below. */
            menu_st->flags            |= MENU_ST_FLAG_PREVENT_POPULATE
                                       | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_ENABLE:
         {
            struct menu_state *menu_st     = menu_state_get_ptr();
            settings->flags               |= SETTINGS_FLG_MODIFIED;
            settings->uints.video_hdr_mode = *setting->value.target.unsigned_integer;

            if (video_driver_hdr_main_update())
            {
               reinit_flags                = DRIVER_VIDEO_AND_INPUT_MASK;
               rarch_cmd                   = CMD_EVENT_REINIT;
            }

            /* Switching HDR on/off shows or hides the dependent HDR
             * items (paper white, expand gamut, scanlines, ...), so
             * force the page to rebuild immediately. This fires for
             * both left/right scroll and dropdown OK selection
             * because they both invoke setting->actions->change. */
            menu_st->flags                |= MENU_ST_FLAG_PREVENT_POPULATE
                                           | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
      case MENU_ENUM_LABEL_MENU_HDR_BRIGHTNESS_NITS:
         {
            settings->flags                     |= SETTINGS_FLG_MODIFIED;
            settings->floats.video_hdr_menu_nits = roundf(*setting->value.target.fraction);
            video_driver_hdr_main_update();
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS:
         {
            settings->flags                              |= SETTINGS_FLG_MODIFIED;
            settings->floats.video_hdr_paper_white_nits   = roundf(*setting->value.target.fraction);
            video_driver_hdr_main_update();
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_MAX_NITS:
         {
            settings->flags                      |= SETTINGS_FLG_MODIFIED;
            settings->floats.video_hdr_max_nits   = roundf(*setting->value.target.fraction);
            /* No driver poke: nothing in the frontend's own HDR composition
             * uses a peak value yet - its inverse tonemap is called with paper
             * white for both arguments, which makes it an identity. This is
             * read by cores through GET_HDR_METADATA. */
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_EXPAND_GAMUT:
         {
            video_driver_state_t *video_st                = video_state_get_ptr();
            settings->flags                              |= SETTINGS_FLG_MODIFIED;
            settings->uints.video_hdr_expand_gamut        = *setting->value.target.unsigned_integer;

            if (video_st && video_st->poke && video_st->poke->set_hdr_expand_gamut)
               video_st->poke->set_hdr_expand_gamut(video_st->data,
                     settings->uints.video_hdr_expand_gamut);
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_SCANLINES:
         {
            video_driver_state_t *video_st               = video_state_get_ptr();
            struct menu_state *menu_st                   = menu_state_get_ptr();
            settings->flags                              |= SETTINGS_FLG_MODIFIED;
            settings->bools.video_hdr_scanlines          = *setting->value.target.boolean;

            if (video_st && video_st->poke && video_st->poke->set_hdr_scanlines)
               video_st->poke->set_hdr_scanlines(video_st->data,
                     settings->bools.video_hdr_scanlines);

            /* Scanlines on/off shows or hides the subpixel layout
             * item, so force the page to rebuild immediately. */
            menu_st->flags                               |= MENU_ST_FLAG_PREVENT_POPULATE
                                                          | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_HDR_SUBPIXEL_LAYOUT:
         {
            video_driver_state_t *video_st                  = video_state_get_ptr();
            settings->flags                                 |= SETTINGS_FLG_MODIFIED;
            settings->uints.video_hdr_subpixel_layout   = *setting->value.target.unsigned_integer;

            if (video_st && video_st->poke && video_st->poke->set_hdr_subpixel_layout)
               video_st->poke->set_hdr_subpixel_layout(video_st->data,
                     settings->uints.video_hdr_subpixel_layout);
         }
         break;
      case MENU_ENUM_LABEL_INPUT_MAX_USERS:
         command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
         /* a player past Max Users plays Auto: placed again */
         if (input_config_plays_as_active())
            input_autoconfigure_reallocate_ports(MAX_USERS);
         break;
#ifdef ANDROID
      case MENU_ENUM_LABEL_INPUT_SELECT_PHYSICAL_KEYBOARD:
         settings->flags |= SETTINGS_FLG_MODIFIED;
         strlcpy(settings->arrays.input_android_physical_keyboard,
               setting->value.target.string,
               sizeof(settings->arrays.input_android_physical_keyboard));
         break;
#endif
      case MENU_ENUM_LABEL_LOG_TO_FILE:
         if (verbosity_is_enabled())
         {
            bool log_to_file           = settings->bools.log_to_file;
            bool log_to_file_timestamp = settings->bools.log_to_file_timestamp;
            const char *log_dir        = retroarch_log_dir();
            bool logging_to_file       = is_logging_to_file();

            if (log_to_file && !logging_to_file)
               rarch_log_file_init(
                     log_to_file,
                     log_to_file_timestamp,
                     log_dir);
            else if (!log_to_file && logging_to_file)
               rarch_log_file_deinit();
         }
         retroarch_override_setting_unset(RARCH_OVERRIDE_SETTING_LOG_TO_FILE, NULL);
         break;
      case MENU_ENUM_LABEL_LOG_DIR:
      case MENU_ENUM_LABEL_LOG_TO_FILE_TIMESTAMP:
         if (verbosity_is_enabled() && is_logging_to_file())
         {
            bool log_to_file           = settings->bools.log_to_file;
            bool log_to_file_timestamp = settings->bools.log_to_file_timestamp;
            const char *log_dir        = retroarch_log_dir();

            rarch_log_file_deinit();
            rarch_log_file_init(
                  log_to_file,
                  log_to_file_timestamp,
                  log_dir);
         }
         break;
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_ENABLE:
         /* As the toggle hotkey. A second run of this handler for the
          * same press finds the driver told already. */
         video_driver_filter_apply();
         break;
      case MENU_ENUM_LABEL_VIDEO_FILTER_THREADS:
         /* Rebuild a running filter on the new worker count; with no
          * filter loaded the value is picked up at the next load. */
         if (video_state_get_ptr()->state_filter)
            command_event(CMD_EVENT_VIDEO_FILTER_INIT, NULL);
         break;
#endif
      case MENU_ENUM_LABEL_VIDEO_SMOOTH:
      case MENU_ENUM_LABEL_VIDEO_CTX_SCALING:
#if defined(DINGUX)
      case MENU_ENUM_LABEL_VIDEO_DINGUX_IPU_FILTER_TYPE:
#if defined(RS90) || defined(MIYOO)
      case MENU_ENUM_LABEL_VIDEO_DINGUX_RS90_SOFTFILTER_TYPE:
#endif
#endif
         video_driver_set_filtering(1, settings->bools.video_smooth,
               settings->bools.video_ctx_scaling);
         break;
      case MENU_ENUM_LABEL_VIDEO_ROTATION:
         {
            rarch_system_info_t *sys_info        = &runloop_state_get_ptr()->system;
            video_driver_state_t *video_st       = video_state_get_ptr();
            struct retro_system_av_info *av_info = &video_st->av_info;
            video_viewport_settings_t *custom_vp          = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);

            if (sys_info)
            {
               unsigned rotation                = retroarch_get_rotation();
               unsigned base_width              = 0;
               unsigned base_height             = 0;
               struct retro_game_geometry *geom = (struct retro_game_geometry*)&av_info->geometry;

               video_driver_set_rotation(
                     (*setting->value.target.unsigned_integer +
                      sys_info->rotation) % 4);

               /* Update Custom Aspect Ratio values */
               custom_vp->pos       = 0;

               {
                  unsigned cache_dims = 0;
                  video_driver_cached_frame_info(&cache_dims, NULL, NULL);
                  base_width        = (geom->base_width)
                     ? geom->base_width  : VIDEO_SCALE_W(cache_dims);
                  base_height       = (geom->base_height)
                     ? geom->base_height : VIDEO_SCALE_H(cache_dims);
               }

               if (base_width <= 4 || base_height <= 4)
               {
                  base_width        = (rotation % 2) ? 240 : 320;
                  base_height       = (rotation % 2) ? 320 : 240;
               }

               /* Round down when rotation is "horizontal", round up when rotation is "vertical"
                  to avoid expanding viewport each time user rotates */
               vp_w = VIDEO_SCALE_W(custom_vp->dims);
               vp_h = VIDEO_SCALE_H(custom_vp->dims);

               if (rotation % 2)
               {
                  custom_vp->dims   = VIDEO_SCALE_PACK(
                        MAX(1, (vp_w / base_height)) * base_height,
                        MAX(1, (vp_h / base_width)) * base_width);
               }
               else
               {
                  custom_vp->dims   = VIDEO_SCALE_PACK(
                        ((vp_w + base_width - 1) / base_width)
                              * base_width,
                        ((vp_h + base_height - 1) / base_height)
                              * base_height);
               }

               aspectratio_lut[ASPECT_RATIO_CUSTOM].value =
                     (float)VIDEO_SCALE_W(custom_vp->dims)
                           / VIDEO_SCALE_H(custom_vp->dims);

               /* Update Aspect Ratio (only useful for 1:1 PAR) */
               command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);
            }
         }
         break;
#ifdef HAVE_COCOATOUCH
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_LEFT:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_RIGHT:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_TOP:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_BOTTOM:
         {
            /* ui_cocoatouch.m */
            void cocoa_request_layout(void);
            cocoa_request_layout();
         }
         break;
#endif
      case MENU_ENUM_LABEL_SCREEN_ORIENTATION:
#ifndef ANDROID
         /* FIXME: Changing at runtime on Android causes setting to somehow be incremented again, many times */
         video_display_server_set_screen_orientation(
               (enum rotation)(*setting->value.target.unsigned_integer));
#endif
         break;
      case MENU_ENUM_LABEL_AUDIO_VOLUME:
         audio_set_float(AUDIO_ACTION_VOLUME_GAIN, *setting->value.target.fraction);
         break;
      case MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME:
#ifdef HAVE_AUDIOMIXER
         audio_set_float(AUDIO_ACTION_MIXER_VOLUME_GAIN, *setting->value.target.fraction);
#endif
         break;
      case MENU_ENUM_LABEL_AUDIO_ENABLE:
      case MENU_ENUM_LABEL_AUDIO_SYNC:
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE:
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY:
      case MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION:
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_AUDIO_WASAPI_EXCLUSIVE_MODE:
      case MENU_ENUM_LABEL_AUDIO_WASAPI_SH_BUFFER_LENGTH:
#endif
#ifdef HAVE_ASIO
      case MENU_ENUM_LABEL_AUDIO_ASIO_OUTPUT_CHANNEL:
#endif
         rarch_cmd = CMD_EVENT_AUDIO_REINIT;
         break;
      case MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW:
         configuration_set_float(settings,
               settings->floats.audio_max_timing_skew,
               *setting->value.target.fraction);
         rarch_cmd = CMD_EVENT_AUDIO_REINIT;
         break;
      case MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA:
         if (*setting->value.target.fraction < 0.0005)
         {
            configuration_set_bool(settings, settings->bools.audio_rate_control, false);
            audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, 0.0f);
         }
         else
         {
            configuration_set_bool(settings, settings->bools.audio_rate_control, true);
            audio_set_float(AUDIO_ACTION_RATE_CONTROL_DELTA, *setting->value.target.fraction);
         }
         rarch_cmd = CMD_EVENT_AUDIO_REINIT;
         break;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
      case MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE:
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_QUALITY:
         rarch_cmd = CMD_EVENT_MICROPHONE_REINIT;
         break;
#endif
      case MENU_ENUM_LABEL_PAL60_ENABLE:
         {
            /* Only 720x576 output converts */
            unsigned dims = 0;
            char desc[64];
            if (     *setting->value.target.boolean
                  && video_driver_get_video_output_size(&dims, desc,
                     sizeof(desc))
                  && dims == VIDEO_SCALE_PACK(720, 576))
               rarch_cmd = CMD_EVENT_REINIT;
            else
            {
               *setting->value.target.boolean = false;
               if (setting->actions->change)
                  setting->actions->change(setting);
            }
         }
         break;
      case MENU_ENUM_LABEL_SYSTEM_BGM_ENABLE:
         if (*setting->value.target.boolean)
         {
#if !defined(__PSL1GHT__) && defined(__PS3__)
            cellSysutilEnableBgmPlayback();
#endif
         }
         else
         {
#if !defined(__PSL1GHT__) && defined(__PS3__)
            cellSysutilDisableBgmPlayback();
#endif
         }
         break;
      case MENU_ENUM_LABEL_AUDIO_ENABLE_MENU:
#ifdef HAVE_AUDIOMIXER
         if (settings->bools.audio_enable_menu)
         {
            command_event(CMD_EVENT_AUDIO_START, NULL);
            audio_driver_load_system_sounds();
         }
         else
         {
            audio_driver_mixer_stop_stream(AUDIO_MIXER_SYSTEM_SLOT_BGM);
            command_event(CMD_EVENT_AUDIO_STOP, NULL);
         }
#endif
         break;
      case MENU_ENUM_LABEL_MENU_SOUND_BGM:
#ifdef HAVE_AUDIOMIXER
         if (settings->bools.audio_enable_menu)
         {
            audio_driver_load_system_sounds();
            if (settings->bools.audio_enable_menu_bgm)
               audio_driver_mixer_play_menu_sound_looped(AUDIO_MIXER_SYSTEM_SLOT_BGM);
            else
               audio_driver_mixer_stop_stream(AUDIO_MIXER_SYSTEM_SLOT_BGM);
         }
#endif
         break;
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_VRR_WORKAROUND:
         video_display_server_set_window_opacity(settings->uints.video_window_opacity);
         break;
      case MENU_ENUM_LABEL_VIDEO_WINDOW_SHOW_DECORATIONS:
         video_display_server_set_window_decorations(settings->bools.video_window_show_decorations);
         break;
      case MENU_ENUM_LABEL_MIDI_INPUT:
         midi_driver_set_input(settings->arrays.midi_input);
         break;
      case MENU_ENUM_LABEL_MIDI_OUTPUT:
         midi_driver_set_output(settings, settings->arrays.midi_output);
         break;
      case MENU_ENUM_LABEL_MIDI_VOLUME:
         midi_driver_set_volume(settings->uints.midi_volume);
         break;
      case MENU_ENUM_LABEL_SUSTAINED_PERFORMANCE_MODE:
         frontend_driver_set_sustained_performance_mode(settings->bools.sustained_performance_mode);
         break;
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_MAIN_THREAD_PRIORITY:
         retroarch_main_thread_priority(settings->bools.main_thread_priority);
         break;
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN:
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN_IDLE_DISABLE:
         {
            bool plan = settings->bools.win32_power_plan;
            bool idle = settings->bools.win32_power_plan_idle_disable;
            const char *_msg;

            if (frontend_driver_set_power_plan(plan, idle) || !plan)
               break;
            /* Without idle states held off, the plan may still apply */
            if (idle && frontend_driver_set_power_plan(plan, false))
            {
               _msg = msg_hash_to_str(MSG_FAILED_TO_DISABLE_IDLE_STATES);
               configuration_set_bool(settings,
                     settings->bools.win32_power_plan_idle_disable, false);
            }
            else
            {
               _msg = msg_hash_to_str(MSG_FAILED_TO_APPLY_POWER_PLAN);
               configuration_set_bool(settings,
                     settings->bools.win32_power_plan, false);
            }
            setting_notify(_msg, 180, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         break;
#endif
#ifdef ANDROID
      case MENU_ENUM_LABEL_VIDEO_NOTCH_WRITE_OVER:
      case MENU_ENUM_LABEL_INPUT_AUTO_MOUSE_GRAB:
         android_app_set_window_settings(
               settings->bools.video_notch_write_over_enable,
               settings->bools.input_auto_mouse_grab);
         break;
#endif
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE_STEP:
         {
            rarch_setting_t *buffer_size_setting = menu_setting_find_enum(MENU_ENUM_LABEL_REWIND_BUFFER_SIZE);
            if (buffer_size_setting)
               buffer_size_setting->data.number.step = (*setting->value.target.unsigned_integer)*1024*1024;
         }
         break;
      case MENU_ENUM_LABEL_CHEAT_MEMORY_SEARCH_SIZE:
#ifdef HAVE_CHEATS
         {
            rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_VALUE);
            if (setting)
            {
               *(setting->value.target.unsigned_integer) = 0;
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size);
            }
            if ((setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_RUMBLE_VALUE)))
            {
               *setting->value.target.unsigned_integer = 0;
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size);
            }
            if ((setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_ADDRESS_BIT_POSITION)))
            {
               int max_bit_position;
               *setting->value.target.unsigned_integer = 0;
               max_bit_position = cheat_manager_state.working_cheat.memory_search_size<3 ? 255 : 0;
               setting->aux.range.max     = max_bit_position;
            }
         }
#endif
         break;
      case MENU_ENUM_LABEL_CHEAT_START_OR_RESTART:
#ifdef HAVE_CHEATS
         {
            rarch_setting_t *setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT);
            if (setting)
            {
               *setting->value.target.unsigned_integer = 0;
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            }
            if ((setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS)))
            {
               *setting->value.target.unsigned_integer = 0;
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            }
            if ((setting = menu_setting_find_enum(MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS)))
            {
               *setting->value.target.unsigned_integer = 0;
               setting->aux.range.max = cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size);
            }
         }
#endif
         break;
      case MENU_ENUM_LABEL_CONTENT_FAVORITES_SIZE:
         {
            unsigned new_capacity      = COLLECTION_SIZE;
            int content_favorites_size = settings->ints.content_favorites_size;

            /* Get new size */
            if (content_favorites_size >= 0)
               new_capacity            = (unsigned)content_favorites_size;

            /* Check whether capacity has changed */
            if (new_capacity != playlist_capacity(g_defaults.content_favorites))
            {
               /* Remove excess entries, if required */
               while (playlist_size(g_defaults.content_favorites) > new_capacity)
                  playlist_delete_index(
                        g_defaults.content_favorites,
                        playlist_size(g_defaults.content_favorites) - 1);

               /* In all cases, need to close and reopen
                * playlist file (to update maximum capacity) */
               retroarch_favorites_deinit();
               retroarch_favorites_init();
#if TARGET_OS_TV
               update_topshelf();
#endif
            }
         }
         break;
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME_CUSTOM:
         /* Ensure that custom system name includes no
          * invalid characters */
         manual_content_scan_scrub_system_name_custom();
         break;
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_FILE_EXTS:
         /* Ensure that custom file extension list includes
          * no period (full stop) characters, and converts
          * string to lower case */
         manual_content_scan_scrub_file_exts_custom();
         break;
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE:
         /* Ensure that DAT file path is valid
          * (cannot check file contents here - DAT
          * files are too large to load in the UI
          * thread - have to wait until the scan task
          * is pushed) */
         switch (manual_content_scan_validate_dat_file_path())
         {
            case MANUAL_CONTENT_SCAN_DAT_FILE_INVALID:
               {
                  const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_DAT_FILE_INVALID);
                  setting_notify(_msg, 100, MESSAGE_QUEUE_CATEGORY_INFO);
               }
               break;
            case MANUAL_CONTENT_SCAN_DAT_FILE_TOO_LARGE:
               {
                  const char *_msg = msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_DAT_FILE_TOO_LARGE);
                  setting_notify(_msg, 100, MESSAGE_QUEUE_CATEGORY_INFO);
               }
               break;
            default:
               /* No action required */
               break;
         }
         break;
      case MENU_ENUM_LABEL_CHEEVOS_USERNAME:
         /* When changing the username, clear out the password and token */
         settings->arrays.cheevos_password[0] = '\0';
         settings->arrays.cheevos_token[0]    = '\0';
         break;
      case MENU_ENUM_LABEL_CHEEVOS_PASSWORD:
         /* When changing the password, clear out the token */
         settings->arrays.cheevos_token[0] = '\0';
         break;
      case MENU_ENUM_LABEL_CHEEVOS_UNLOCK_SOUND_ENABLE:
#ifdef HAVE_AUDIOMIXER
         if (settings->bools.cheevos_unlock_sound_enable)
            audio_driver_load_system_sounds();
#endif
         break;
      case MENU_ENUM_LABEL_INPUT_SENSORS_ENABLE:
         if (!*setting->value.target.boolean)
         {
            /* Toggled OFF: disable all sensors at hardware level */
            unsigned i;

            for (i = 0; i < DEFAULT_MAX_PADS; i++)
            {
               input_set_sensor_state(i,
                     RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
               input_set_sensor_state(i,
                     RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
               input_set_sensor_state(i,
                     RETRO_SENSOR_ILLUMINANCE_DISABLE, 0);
            }
         }
         else
         {
            /* Toggled ON: re-enable sensors at hardware level */
            unsigned i;
            unsigned event_rate = 60; /* Default rate */

            for (i = 0; i < DEFAULT_MAX_PADS; i++)
            {
               input_set_sensor_state(i,
                     RETRO_SENSOR_ACCELEROMETER_ENABLE, event_rate);
               input_set_sensor_state(i,
                     RETRO_SENSOR_GYROSCOPE_ENABLE, event_rate);
               input_set_sensor_state(i,
                     RETRO_SENSOR_ILLUMINANCE_ENABLE, event_rate);
            }
         }
         break;
      case MENU_ENUM_LABEL_BRIGHTNESS_CONTROL:
         {
            frontend_driver_set_screen_brightness(
               *setting->value.target.unsigned_integer);
         }
         break;
      case MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN:
         {
            input_set_rumble_gain(
               *setting->value.target.unsigned_integer);
         }
         break;
      case MENU_ENUM_LABEL_WIFI_ENABLED:
#ifdef HAVE_NETWORKING
#ifdef HAVE_WIFI
         if (*setting->value.target.boolean)
            task_push_wifi_enable(NULL);
         else
            task_push_wifi_disable(NULL);
#endif
#endif
         break;
      case MENU_ENUM_LABEL_CORE_INFO_CACHE_ENABLE:
         {
            const char *dir_libretro       = settings->paths.directory_libretro;
            const char *path_libretro_info = settings->paths.path_libretro_info;

            /* When enabling the core info cache,
             * force a cache refresh on the next
             * core info initialisation */
            if (*setting->value.target.boolean)
               if (!core_info_cache_force_refresh(
                    (path_libretro_info && *path_libretro_info)
                   ? path_libretro_info : dir_libretro))
               {
                  const char *_msg = msg_hash_to_str(MSG_CORE_INFO_CACHE_UNSUPPORTED);
                  /* core_info_cache_force_refresh() will fail
                   * if we cannot write to the the core_info
                   * directory. This will typically only happen
                   * on platforms where the core_info directory
                   * is explicitly (and intentionally) placed on
                   * read-only storage. In this case, core info
                   * caching cannot function correctly anyway,
                   * so we simply force-disable the feature */
                  configuration_set_bool(settings,
                        settings->bools.core_info_cache_enable, false);
                  setting_notify(_msg, 100, MESSAGE_QUEUE_CATEGORY_INFO);
               }
         }
         break;
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT:
         {
            /* Whenever custom viewport dimensions are
             * changed, ASPECT_RATIO_CUSTOM must be
             * recalculated */
            video_viewport_settings_t *custom_vp = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings);
            float default_aspect        = aspectratio_lut[ASPECT_RATIO_CORE].value;

            aspectratio_lut[ASPECT_RATIO_CUSTOM].value =
                  (   custom_vp
                   && VIDEO_SCALE_W(custom_vp->dims)
                   && VIDEO_SCALE_H(custom_vp->dims))
                     ? ((float)VIDEO_SCALE_W(custom_vp->dims)
                           / (float)VIDEO_SCALE_H(custom_vp->dims)) :
                           default_aspect;
         }
         break;
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPER:
      case MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS:
#ifdef HAVE_XMB
      case MENU_ENUM_LABEL_XMB_ENTRY_ICONS:
#endif
         /* Reset wallpaper by menu context rebuild */
         menu_driver_context_rebuild();
         break;
#ifdef HAVE_XMB
      case MENU_ENUM_LABEL_XMB_RIBBON_ENABLE:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
#endif
#if HAVE_CLOUDSYNC
      case MENU_ENUM_LABEL_CLOUD_SYNC_DRIVER:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
            task_push_cloud_sync_update_driver();
         }
         break;
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES_FIRST:
      case MENU_ENUM_LABEL_CONTENT_SHOW_HISTORY:
      case MENU_ENUM_LABEL_CONTENT_SHOW_IMAGES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_MUSIC:
      case MENU_ENUM_LABEL_CONTENT_SHOW_VIDEO:
      case MENU_ENUM_LABEL_CONTENT_SHOW_NETPLAY:
      case MENU_ENUM_LABEL_CONTENT_SHOW_ADD_ENTRY:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLIST_TABS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE:
      case MENU_ENUM_LABEL_CONTENT_SHOW_CONTENTLESS_CORES:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            if (menu_st->driver_ctx->environ_cb)
               menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
                     NULL, menu_st->userdata);
         }
         break;
      case MENU_ENUM_LABEL_HISTORY_LIST_ENABLE:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            /* Sync history playlist init state to the new setting value
             * (HISTORY_INIT internally calls HISTORY_DEINIT first, then
             * early-returns if history_list_enable is now OFF). */
            command_event(CMD_EVENT_HISTORY_INIT, NULL);
            if (menu_st->driver_ctx->environ_cb)
               menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
                     NULL, menu_st->userdata);
            menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                                       |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
      case MENU_ENUM_LABEL_SUSPEND_SCREENSAVER_ENABLE:
         {
            video_driver_state_t *video_st       = video_state_get_ptr();
            video_st->current_video->suppress_screensaver(video_st->data,
                  settings->bools.ui_suspend_screensaver_enable);
         }
         break;
      case MENU_ENUM_LABEL_PLAYLIST_THUMBNAIL_OTHER_REGIONS:
         gfx_thumbnail_results_set_other_regions(
               settings->bools.playlist_thumbnail_other_regions);
         break;
      default:
         /* Special cases */

         /* > Mapped Port (virtual -> 'physical' port mapping)
          *   Occupies a range of enum indices, so cannot
          *   simply switch on the value */
         if (   (setting->enum_idx >= MENU_ENUM_LABEL_INPUT_REMAP_PORT)
             && (setting->enum_idx <= MENU_ENUM_LABEL_INPUT_REMAP_PORT_LAST))
         {
            input_first_press_set_by_hand(setting->index_offset);
            /* Must be called whenever settings->uints.input_remap_ports
             * is modified */
            input_remapping_update_port_map();

            /* Changing mapped port may leave a core port unused;
             * reinitialise controllers to ensure that any such
             * ports are set to 'RETRO_DEVICE_NONE' */
            command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
         }

         break;
   }

   if (     setting != setting_cmd_held_for
         && (rarch_cmd || (setting->flags & SD_FLAG_CMD_TRIGGER_EVENT_TRIGGERED)))
      command_event(rarch_cmd, rarch_cmd == CMD_EVENT_REINIT
            ? &reinit_flags : NULL);
}

/* State Slot's range ends at the last slot Slot Size allows; a
 * selected slot past it moves to that last slot. An auto-indexed slot
 * counts on past the limit by design and is left alone. */
static void savestate_slot_size_change_handler(rarch_setting_t *setting)
{
   settings_t *settings = config_get_ptr();
   rarch_setting_t *slot_setting;
   int slot_last;

   if (!setting)
      return;

   general_write_handler(setting);

   slot_last = SETTINGS_SAVESTATE_SLOT_SIZE(settings) - 1;
   if ((slot_setting = menu_setting_find_enum(MENU_ENUM_LABEL_STATE_SLOT)))
      slot_setting->aux.range.max = (float)slot_last;

   if (     !settings->bools.savestate_auto_index
         && settings->ints.state_slot > slot_last)
      configuration_set_int(settings, settings->ints.state_slot, slot_last);
}

static void frontend_log_level_change_handler(rarch_setting_t *setting)
{
   if (!setting)
      return;

   verbosity_set_log_level(*setting->value.target.unsigned_integer);
}

#ifdef HAVE_RUNAHEAD
static void runahead_change_handler(rarch_setting_t *setting)
{
#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   bool secondary_instance;
   bool run_ahead_enabled;
#endif
   bool preempt_enable;
   settings_t *settings        = config_get_ptr();
   struct menu_state *menu_st  = menu_state_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   preempt_t *preempt          = runloop_st->preempt_data;
   unsigned run_ahead_frames   = settings->uints.run_ahead_frames;

   if (!setting)
      return;

   if (setting->enum_idx == MENU_ENUM_LABEL_RUNAHEAD_MODE)
   {
      switch (menu_st->runahead_mode)
      {
         case MENU_RUNAHEAD_MODE_SINGLE_INSTANCE:
            settings->bools.run_ahead_enabled            = true;
            settings->bools.run_ahead_secondary_instance = false;
            settings->bools.preemptive_frames_enable     = false;
            break;
#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
         case MENU_RUNAHEAD_MODE_SECOND_INSTANCE:
            settings->bools.run_ahead_enabled            = true;
            settings->bools.run_ahead_secondary_instance = true;
            settings->bools.preemptive_frames_enable     = false;
            break;
#endif
         case MENU_RUNAHEAD_MODE_PREEMPTIVE_FRAMES:
            settings->bools.run_ahead_enabled            = false;
            settings->bools.preemptive_frames_enable     = true;
            break;
         default:
            settings->bools.run_ahead_enabled            = false;
            settings->bools.preemptive_frames_enable     = false;
            break;
      }

      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }

   preempt_enable     = settings->bools.preemptive_frames_enable;
#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   secondary_instance = settings->bools.run_ahead_secondary_instance;
   run_ahead_enabled  = settings->bools.run_ahead_enabled;
#endif

   /* Toggle or update preemptive frames if needed */
   if (     preempt_enable != !!preempt
         || (preempt && preempt->frames != run_ahead_frames))
      command_event(CMD_EVENT_PREEMPT_UPDATE, NULL);

#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   /* If any changes here will cause second
    * instance runahead to be enabled, must
    * re-apply cheats to ensure that they
    * propagate to the newly-created secondary
    * core */
   if (     run_ahead_enabled
         && run_ahead_frames > 0
         && secondary_instance
         && !retroarch_ctl(RARCH_CTL_IS_SECOND_CORE_LOADED, NULL)
         && retroarch_ctl(RARCH_CTL_IS_SECOND_CORE_AVAILABLE, NULL)
         && command_event(CMD_EVENT_LOAD_SECOND_CORE, NULL))
      command_event(CMD_EVENT_CHEATS_APPLY, NULL);
#endif
}
#endif

#ifdef HAVE_OVERLAY
static void overlay_enable_toggle_change_handler(rarch_setting_t *setting)
{
   (void)setting;

   /* Force a re-init to apply updates */
   command_event(CMD_EVENT_OVERLAY_UNLOAD, NULL);
   command_event(CMD_EVENT_OVERLAY_INIT, NULL);
}

static void overlay_show_mouse_cursor_change_handler(rarch_setting_t *setting)
{
   (void)setting;

   input_overlay_check_mouse_cursor();
}
#endif

#ifdef HAVE_CHEEVOS
static void achievement_hardcore_mode_write_handler(rarch_setting_t *setting)
{
   rcheevos_hardcore_enabled_changed();
}

static void achievement_leaderboard_trackers_enabled_write_handler(rarch_setting_t* setting)
{
   rcheevos_leaderboard_trackers_visibility_changed();
}

static size_t setting_get_string_representation_uint_cheevos_visibility_summary(
   rarch_setting_t* setting,
   char* s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case RCHEEVOS_SUMMARY_ALLGAMES:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_VISIBILITY_SUMMARY_ALLGAMES;
            break;
         case RCHEEVOS_SUMMARY_HASCHEEVOS:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_VISIBILITY_SUMMARY_HASCHEEVOS;
            break;
         case RCHEEVOS_SUMMARY_OFF:
            msg = MENU_ENUM_LABEL_VALUE_OFF;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

#ifdef HAVE_GFX_WIDGETS
static size_t setting_get_string_representation_uint_cheevos_appearance_anchor(
   rarch_setting_t* setting, char *s, size_t len)
{
   if (setting)
   {
      enum msg_hash_enums msg;
      switch (*setting->value.target.unsigned_integer)
      {
         case CHEEVOS_APPEARANCE_ANCHOR_TOPLEFT:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_TOPLEFT;
            break;
         case CHEEVOS_APPEARANCE_ANCHOR_TOPCENTER:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_TOPCENTER;
            break;
         case CHEEVOS_APPEARANCE_ANCHOR_TOPRIGHT:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_TOPRIGHT;
            break;
         case CHEEVOS_APPEARANCE_ANCHOR_BOTTOMLEFT:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_BOTTOMLEFT;
            break;
         case CHEEVOS_APPEARANCE_ANCHOR_BOTTOMCENTER:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_BOTTOMCENTER;
            break;
         case CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT:
            msg = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT;
            break;
         default:
            return 0;
      }
      return setting_copy_message( msg, s, len);
   }
   return 0;
}

static void cheevos_appearance_write_handler(rarch_setting_t* setting)
{
   gfx_widgets_update_cheevos_appearance();
}
#endif
#endif

static void update_streaming_url_write_handler(rarch_setting_t *setting)
{
   recording_driver_update_streaming_url();
}

static void setting_record_buffer_range(rarch_setting_t *setting)
{
   settings_t *settings = config_get_ptr();
   const record_driver_t *driver;
   if (!setting || !settings)
      return;
   driver = recording_driver_find(settings->arrays.record_driver);
   if (recording_is_native_gpu(driver))
   {
      setting->aux.range.min = recording_native_buffer_min(driver->ident);
      setting->aux.range.max = RECORD_GPU_QUEUE_SLOTS;
      setting->data.number.step = 1;
      setting->detail.offset_by = (unsigned)setting->aux.range.min;
      setting->data.number.initial.unsigned_integer = 4;
      setting_uint_set(setting, recording_native_buffer_count(driver->ident,
               setting_uint_get(setting)));
   }
   else
   {
      setting->aux.range.min = MIN_VIDEO_RECORD_FIFO_FRAMES;
      setting->aux.range.max = MAX_VIDEO_RECORD_FIFO_FRAMES;
      setting->data.number.step = 4;
      setting->detail.offset_by = MIN_VIDEO_RECORD_FIFO_FRAMES;
      setting->data.number.initial.unsigned_integer = DEFAULT_VIDEO_RECORD_FIFO_FRAMES;
      if (setting_uint_get(setting) < MIN_VIDEO_RECORD_FIFO_FRAMES)
         setting_uint_set(setting, MIN_VIDEO_RECORD_FIFO_FRAMES);
   }
}

static void record_driver_write_handler(rarch_setting_t *setting)
{
   /* Force the recording settings page to rebuild so that
    * driver-specific items are shown/hidden immediately. */
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   setting_record_buffer_range(menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_RECORD_FIFO_FRAMES));
   if (settings && recording_driver_can_stream(settings->arrays.record_driver)
         && !recording_driver_streaming_mode_supported(
            settings->arrays.record_driver, settings->uints.streaming_mode))
      settings->uints.streaming_mode = STREAMING_MODE_CUSTOM;
   menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                    | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

static void audio_driver_write_handler(rarch_setting_t *setting)
{
   /* Delegate to the generic write handler, then force the audio
    * output settings page to rebuild so that driver-specific items
    * (e.g. WASAPI options) are shown/hidden immediately when the
    * audio driver changes. This fires for every write path
    * (left/right scroll and dropdown OK selection) because they
    * both invoke setting->actions->change. */
   struct menu_state *menu_st = menu_state_get_ptr();
   general_write_handler(setting);
   menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                    | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

static void input_touchpad_write_handler(rarch_setting_t *setting)
{
   general_write_handler(setting);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                               | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

static int setting_record_driver_action_left(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int ret = setting_string_action_left_driver(setting, idx, wraparound);
   record_driver_write_handler(setting);
   return ret;
}

static int setting_record_driver_action_right(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   int ret = setting_string_action_right_driver(setting, idx, wraparound);
   record_driver_write_handler(setting);
   return ret;
}

#ifdef HAVE_LAKKA
static void systemd_service_toggle(const char *path, char *unit, bool enable)
{
   pid_t pid    = fork();
   char* args[] = {(char*)"systemctl",
                   enable ? (char*)"start" : (char*)"stop",
                   unit,
                   NULL};

   if (pid == 0)
   {
      if (enable)
         filestream_close(filestream_open(path,
                  RETRO_VFS_FILE_ACCESS_WRITE,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE));
      else
         filestream_delete(path);

      execvp(args[0], args);
   }
}

static void systemd_samba_service_toggle(const char *path, char *unit, bool enable)
{
   /* There is difference between samba and ssh/bluetooth.
    * - samba.service is disabled if "/storage/.cache/services/samba.disabled" file is exist.
    * - ssh.service is enabled if "/storage/.cache/services/sshd.conf" file is exist.
    * - bluetooth.service is enabled if "/storage/.cache/services/bluez.conf" file is exist.
    * So it separates the systemd_service_toggle for samba.service. */

   pid_t pid    = fork();
   char* args[] = {(char*)"systemctl",
                   enable ? (char*)"start" : (char*)"stop",
                   unit,
                   NULL};

   if (pid == 0)
   {
      if (enable)
         filestream_delete(path);
      else
         filestream_close(filestream_open(path,
                  RETRO_VFS_FILE_ACCESS_WRITE,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE));

      execvp(args[0], args);
   }
}

#ifdef HAVE_LAKKA_SWITCH
static void switch_oc_enable_toggle_change_handler(rarch_setting_t *setting)
{
   FILE* f = fopen(SWITCH_OC_TOGGLE_PATH, "w");
   if (*setting->value.target.boolean)
      fprintf(f, "1\n");
   else
      fprintf(f, "0\n");
   fclose(f);
}

static void switch_cec_enable_toggle_change_handler(rarch_setting_t *setting)
{
   if (*setting->value.target.boolean)
   {
      FILE* f = fopen(SWITCH_CEC_TOGGLE_PATH, "w");
      fprintf(f, "\n");
      fclose(f);
   }
   else
      filestream_delete(SWITCH_CEC_TOGGLE_PATH);
}

static void bluetooth_ertm_disable_toggle_change_handler(rarch_setting_t *setting)
{
   if (*setting->value.target.boolean)
   {
      FILE* f = fopen(BLUETOOTH_ERTM_TOGGLE_PATH, "w");
      fprintf(f, "1\n");
      fclose(f);
   }
   else
   {
      FILE* f = fopen(BLUETOOTH_ERTM_TOGGLE_PATH, "w");
      fprintf(f, "0\n");
      fclose(f);
   }
}
#endif

static void ssh_enable_toggle_change_handler(rarch_setting_t *setting)
{
   systemd_service_toggle(LAKKA_SSH_PATH, (char*)"sshd.service",
         *setting->value.target.boolean);
}

static void samba_enable_toggle_change_handler(rarch_setting_t *setting)
{
   systemd_samba_service_toggle(LAKKA_SAMBA_DISABLED_FILE_PATH, (char*)"smbd.service",
         *setting->value.target.boolean);
}

#ifdef HAVE_RETROFLAG
static void safeshutdown_enable_toggle_change_handler(rarch_setting_t *setting)
{
   systemd_service_toggle(LAKKA_SAFESHUTDOWN_PATH,
#ifdef HAVE_RETROFLAG_RPI5
         (char*)"retroflag_picase_safeshutdown_pi5.service",
#else
         (char*)"retroflag_picase_safeshutdown.service",
#endif
         *setting->value.target.boolean);
#ifndef HAVE_RETROFLAG_RPI5
   if(*setting->value.target.boolean)
   {
      system("/usr/bin/retroflag_picase_install_gpio-poweroff_overlay.sh enable");
   }
   else
   {
      system("/usr/bin/retroflag_picase_install_gpio-poweroff_overlay.sh disable");
   }
#endif
}
#endif

#ifdef HAVE_BLUETOOTH
static void bluetooth_enable_toggle_change_handler(
      rarch_setting_t *setting)
{
   systemd_service_toggle(LAKKA_BLUETOOTH_PATH,
         (char*)"bluetooth.service",
         *setting->value.target.boolean);
}
#endif

#ifdef HAVE_WIFI
static void localap_enable_toggle_change_handler(rarch_setting_t *setting)
{
   driver_wifi_tether_start_stop(*setting->value.target.boolean,
         LAKKA_LOCALAP_PATH);
}
#endif

static void timezone_change_handler(rarch_setting_t *setting)
{
   RFILE *tzfp;
   if (!setting)
      return;

   config_set_timezone(setting->value.target.string);
   menu_state_get_ptr()->timedate_zone_order =
         (uint8_t)menu_timedate_host_order();

   if ((tzfp = filestream_open(LAKKA_TIMEZONE_PATH,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      filestream_printf(tzfp, "TIMEZONE=%s", setting->value.target.string);
      filestream_close(tzfp);
   }
}
#endif

static void appicon_change_handler(rarch_setting_t *setting)
{
   uico_driver_state_t *uico_st    = uico_state_get_ptr();
   if (!setting)
      return;
   if (!uico_st->drv || !uico_st->drv->set_app_icon)
      return;
   uico_st->drv->set_app_icon(setting->value.target.string);
}

#ifdef _3DS
static void new3ds_speedup_change_handler(rarch_setting_t *setting)
{
   if (setting)
      osSetSpeedupEnable(*setting->value.target.boolean);
}
#endif

/* Descriptor-driven setting registration.
 *
 * setting_append_list() registers most settings through long runs of
 * near-identical CONFIG_* macro invocations followed by direct pokes
 * into the entry just appended.  Every such block compiles to real
 * instructions (roughly 150-200 bytes per setting), which is why the
 * function body alone is ~145KB of machine code.
 *
 * A setting_desc_t row captures the same information as constant
 * data instead: one shared instantiation loop walks a rodata table
 * and calls the existing config_* helpers, so downstream behaviour
 * (allocation, flags, free semantics, special callbacks) is
 * unchanged.  Value targets are stored as byte offsets into
 * settings_t rather than pointers, keeping rows constant and
 * relocation-free.
 *
 * Rows are applied strictly in table order and tables may only
 * replace *contiguous* registration runs: list order is user-visible
 * through the PARSE_GROUP display path, so a table must never be
 * merged across an intervening registration of a different kind or a
 * runtime conditional.
 *
 * Settings that need anything not expressible here (runtime default
 * values, runtime target pointers, custom change handlers, values
 * non OFF/ON boolean labels) simply stay imperative.
 *
 * Holdout taxonomy (each site annotated in place): value targets
 * outside settings_t; non-general read/write handlers; runtime
 * default values; loop-parametric registrations; dynamic runtime
 * labels through the ALT macros; the BIND/HEX/SIZE classes; poke
 * tails outside the descriptor grammar, chiefly change_handler,
 * whose slot is deferred until rows are generated from a single
 * source and raw initializers make per-slot macro growth free. */

enum setting_desc_class
{
   SDESC_BOOL = 0,
   SDESC_INT,
   SDESC_UINT,
   SDESC_FLOAT,
   SDESC_STRING,
   SDESC_PATH,
   SDESC_DIR,
   SDESC_ACTION
};

/* The top two bits of setting_desc_t.value_offset: the row edits one
 * half of the packed word at that offset rather than a whole value.
 * HI is a width or an x, LO a height or a y -- the halves of
 * VIDEO_SCALE_PACK and VIDEO_POS_PACK. */
#define SDESC_OFF_HALF_HI      0x00400000u
#define SDESC_OFF_HALF_LO      0x00800000u
#define SDESC_OFF_MASK         0x003fffffu

#define SDESC_FLG_HAS_RANGE    (1 << 0)
#define SDESC_FLG_ENFORCE_MIN  (1 << 1)
#define SDESC_FLG_ENFORCE_MAX  (1 << 2)
/* Boolean ok/left/right become the *_with_refresh handlers.  Note
 * that the imperative blocks assign the *left* handler to action_ok
 * as well; that quirk is reproduced faithfully. */
#define SDESC_FLG_REFRESH      (1 << 3)
#define SDESC_FLG_DEF_FUNC     (1 << 5) /* def_i indexes a default resolver */
#define SDESC_FLG_DEF_SETTINGS (1 << 4) /* default string is a settings_t
                                           field at def_i, resolved at
                                           list-build time */

typedef struct setting_desc
{
   /* Byte offset plus the two packed-half tags. These fields are
    * private to this translation unit and never serialized. */
   unsigned                    value_offset : 24;
   unsigned                    type         : 3;
   unsigned                    ui_type      : 5;
   float                       min;
   float                       max;
   float                       step;
   /* Integer default, float format ID, resolver index, string/directory capacity or path
    * offset (into settings_t or the default/filter string pair). */
   int32_t                     def_i;
   float                       def_f;
   const char                 *text;          /* string/dir default,
                                                 or path strings (see below) */
   get_string_representation_t repr;           /* NULL = class default    */
   msg_hash_id_t               name_enum;
   msg_hash_id_t               short_enum;
   uint16_t                    flags;          /* SD_FLAG_* */
   /* SDX_* indices; 0 = class default, or none for change */
   uint8_t                     action_ok;
   uint8_t                     action_start;
   uint8_t                     action_select;
   uint8_t                     action_left;
   uint8_t                     action_right;
   uint8_t                     action_change;
   /* Keep the adjustment signed for negative viewport coordinates. */
   unsigned                    cmd_trigger : 10;
   unsigned                    desc_flags  : 6;
   signed int                  offset_by   : 16;
} setting_desc_t;

typedef char setting_desc_settings_fit[(sizeof(settings_t) <= SDESC_OFF_MASK + 1u) ? 1 : -1];
typedef char setting_desc_command_fits[(CMD_EVENT_ADD_TO_PLAYLIST < 1024) ? 1 : -1];
typedef char setting_desc_ui_fits[(ST_UI_TYPE_LAST <= 32) ? 1 : -1];
typedef char setting_desc_class_fits[(SDESC_ACTION < 8) ? 1 : -1];

/* Path rows always target a full path buffer. */
#define SDESC_PATH_OFFSET(field) ((uint32_t)offsetof(settings_t, paths.field) \
      + 0 * sizeof(char[sizeof(((settings_t*)0)->paths.field) == PATH_MAX_LENGTH ? 1 : -1]))

/* Row builders.  Field order must match setting_desc_t. */
#define SDESC_BOOL_ROW(field, label, def, sd_flags, dflags, cmd) \
   { (uint32_t)offsetof(settings_t, bools.field), SDESC_BOOL, 0, \
     0.0f, 0.0f, 0.0f, (int32_t)(def), 0.0f, \
     NULL, NULL, \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     0, 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), 0 }
#define SDESC_BOOL_ROW_EX(field, label, def, sd_flags, dflags, cmd, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, bools.field), SDESC_BOOL, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), (dflags), 0 }

/* _CH variant: like _EX but supplies the trailing change-handler
 * slot, for toggles that repaint or reinit on change. */
#define SDESC_BOOL_ROW_CH(field, label, def, sd_flags, dflags, cmd, ok, _repr, _start, _select, _left, _right, _uitype, chg) \
   { (uint32_t)offsetof(settings_t, bools.field), SDESC_BOOL, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), (chg), \
     (uint16_t)(cmd), (dflags), 0 }

/* _DF variant: bool default resolved by a function at build time. */
#define SDESC_BOOL_ROW_DF(field, label, resolver, sd_flags, dflags, cmd, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, bools.field), SDESC_BOOL, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (resolver), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), ((dflags) | SDESC_FLG_DEF_FUNC), 0 }

/* _LV variants take the label and value enums as separate tokens for
 * the few registrations whose pair is mismatched. */
#define SDESC_BOOL_ROW_LV(field, label, value, def, sd_flags, dflags, cmd) \
   { (uint32_t)offsetof(settings_t, bools.field), SDESC_BOOL, 0, \
     0.0f, 0.0f, 0.0f, (int32_t)(def), 0.0f, \
     NULL, NULL, \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##value, (uint16_t)(sd_flags), \
     0, 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), 0 }
#define SDESC_FLOAT_ROW_LV(field, label, value, def, _rounding, sd_flags, dflags, cmd) \
   { (uint32_t)offsetof(settings_t, floats.field), SDESC_FLOAT, 0, \
     0.0f, 0.0f, 0.0f, (_rounding), (float)(def), \
     NULL, NULL, \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##value, (uint16_t)(sd_flags), \
     0, 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), 0 }
#define SDESC_STRING_ROW_LV(field, label, value, def, sd_flags, cmd, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, arrays.field), SDESC_STRING, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)sizeof(((settings_t*)0)->arrays.field), 0.0f, \
     (def), (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##value, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), 0, 0 }
#define SDESC_ACTION_ROW_LV(label, value, sd_flags, ok, _repr, cmd) \
   { 0, SDESC_ACTION, 0, \
     0.0f, 0.0f, 0.0f, 0, 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##value, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), 0, 0 }

/* String rows whose value target lives in settings_t.paths rather
 * than settings_t.arrays (streaming title/url and friends). */
#define SDESC_STRING_ROW_P(field, label, def, sd_flags, cmd, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, paths.field), SDESC_STRING, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)sizeof(((settings_t*)0)->paths.field), 0.0f, \
     (def), (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), 0, 0 }

#define SDESC_UINT_ROW(field, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr) \
   { (uint32_t)offsetof(settings_t, uints.field), SDESC_UINT, 0, \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

#define SDESC_INT_ROW(field, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr) \
   { (uint32_t)offsetof(settings_t, ints.field), SDESC_INT, 0, \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

#define SDESC_FLOAT_ROW(field, label, def, _rounding, sd_flags, dflags, cmd, _min, _max, _step, ok, _repr) \
   { (uint32_t)offsetof(settings_t, floats.field), SDESC_FLOAT, 0, \
     (float)(_min), (float)(_max), (float)(_step), (_rounding), (float)(def), \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), 0 }

#define SDESC_ACTION_ROW(label) \
   { 0, SDESC_ACTION, 0, \
     0.0f, 0.0f, 0.0f, 0, 0.0f, \
     NULL, NULL, \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, 0, \
     0, 0, 0, 0, 0, 0, \
     0, 0, 0 }
#define SDESC_ACTION_ROW_EX(label, sd_flags, ok, _repr, cmd) \
   { 0, SDESC_ACTION, 0, \
     0.0f, 0.0f, 0.0f, 0, 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), 0, 0 }

/* _EX variants add action_start / action_select / ui_type overrides
 * (0 / NULL keeps the class default). */
#define SDESC_UINT_ROW_EX(field, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _start, _select, _left, _right, _uitype) \
   SDESC_UINT_ROW_AT_EX(offsetof(settings_t, uints.field), label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _start, _select, _left, _right, _uitype)
#define SDESC_INT_ROW_EX(field, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, ints.field), SDESC_INT, (uint8_t)(_uitype), \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

/* _AT variants take the settings_t offset expression directly, for
 * value targets that are inside settings_t but not under the plain
 * bools/ints/uints/floats structs (e.g. video_vp_custom members). */
#define SDESC_UINT_ROW_AT_EX(offs, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)(offs), SDESC_UINT, (uint8_t)(_uitype), \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

/* _CH variant: UINT with a change handler in the trailing slot. */
#define SDESC_UINT_ROW_CH(field, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _uitype, chg) \
   { (uint32_t)offsetof(settings_t, uints.field), SDESC_UINT, (uint8_t)(_uitype), \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, (chg), \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

/* _DF variant: default is resolved by a function at build time
 * (SDESC_FLG_DEF_FUNC), for the settings whose default depends on
 * frontend-provided values. */
#define SDESC_UINT_ROW_DF(field, label, resolver, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr, _uitype) \
   { (uint32_t)offsetof(settings_t, uints.field), SDESC_UINT, (uint8_t)(_uitype), \
     (float)(_min), (float)(_max), (float)(_step), (resolver), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), ((dflags) | SDESC_FLG_DEF_FUNC), (int16_t)(offby) }

#define SDESC_INT_ROW_AT(offs, label, def, sd_flags, dflags, cmd, _min, _max, _step, offby, ok, _repr) \
   { (uint32_t)(offs), SDESC_INT, 0, \
     (float)(_min), (float)(_max), (float)(_step), (int32_t)(def), 0.0f, \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), (dflags), (int16_t)(offby) }

#define SDESC_FLOAT_ROW_EX(field, label, def, _rounding, sd_flags, dflags, cmd, _min, _max, _step, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, floats.field), SDESC_FLOAT, (uint8_t)(_uitype), \
     (float)(_min), (float)(_max), (float)(_step), (_rounding), (float)(def), \
     NULL, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), (dflags), 0 }

/* String rows: value target is a char array inside settings_t;
 * def_i carries the buffer size and the text slot carries the
 * default string (see the field comment). */
#define SDESC_STRING_ROW(field, label, def, sd_flags, cmd, ok, _repr, _start, _select, _left, _right, _uitype) \
   { (uint32_t)offsetof(settings_t, arrays.field), SDESC_STRING, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)sizeof(((settings_t*)0)->arrays.field), 0.0f, \
     (def), (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     (ok), (_start), (_select), (_left), (_right), 0, \
     (uint16_t)(cmd), 0, 0 }

/* Literal path defaults and extension filters share a pair of adjacent
 * strings. sizeof(def) includes the terminator and gives the filter offset.
 * For _DS rows the default comes from settings_t, so text holds only
 * the filter and def_i holds the offset into settings_t. */
#define SDESC_PATH_ROW(field, label, def, sd_flags, cmd, vals, _repr, _uitype) \
   { SDESC_PATH_OFFSET(field), SDESC_PATH, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)sizeof(def), 0.0f, \
     def "\0" vals, (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     0, 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), 0, 0 }
#define SDESC_PATH_ROW_DS(field, label, def_field, sd_flags, cmd, vals, _repr, _uitype) \
   { SDESC_PATH_OFFSET(field), SDESC_PATH, (uint8_t)(_uitype), \
     0.0f, 0.0f, 0.0f, (int32_t)offsetof(settings_t, paths.def_field), 0.0f, \
     (vals), (_repr), \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     0, 0, 0, 0, 0, 0, \
     (uint16_t)(cmd), SDESC_FLG_DEF_SETTINGS, 0 }

/* Directory rows: like path rows.  Defaults are address constants
 * such as g_defaults.dirs[x], legal in static initializers, carried
 * in the text slot.  The def files' empty label is not stored. */
#define SDESC_DIR_ROW(field, label, def, empty_label, sd_flags, cmd, _start) \
   { (uint32_t)offsetof(settings_t, paths.field), SDESC_DIR, 0, \
     0.0f, 0.0f, 0.0f, (int32_t)sizeof(((settings_t*)0)->paths.field), 0.0f, \
     (def), NULL, \
     (msg_hash_id_t)MENU_ENUM_LABEL_##label, (msg_hash_id_t)MENU_ENUM_LABEL_VALUE_##label, (uint16_t)(sd_flags), \
     0, (_start), 0, 0, 0, 0, \
     (uint16_t)(cmd), 0, 0 }

#define SDESC_RANGE_MINMAX \
   (SDESC_FLG_HAS_RANGE | SDESC_FLG_ENFORCE_MIN | SDESC_FLG_ENFORCE_MAX)

/* Every builder adds its tables with the same seven arguments; one
 * macro keeps each addition to a line and the surface honest. */
#define ADD_DESC(tbl) \
   settings_list_add_desc(list, list_info, settings, \
         tbl, ARRAY_SIZE(tbl), &group_info, &subgroup_info, parent_group)

/* Build-time default resolvers for the latency settings, whose
 * default comes from a frontend-provided value with a compile-time
 * fallback. These let the rows carry the default as data. */
static int32_t settings_def_audio_latency(void)
{
   return g_defaults.settings_out_latency
      ? g_defaults.settings_out_latency : DEFAULT_OUT_LATENCY;
}

#ifdef HAVE_MICROPHONE
static int32_t settings_def_microphone_latency(void)
{
   return g_defaults.settings_in_latency
      ? g_defaults.settings_in_latency : DEFAULT_IN_LATENCY;
}
#endif

#if defined(__APPLE__) && defined(HAVE_VULKAN)
static int32_t settings_def_metal_arg_buffers(void)
{
   return config_metal_arg_buffers_default() ? 1 : 0;
}
#endif

/* Handlers a row may name. A row stores each as an index into
 * setting_desc_handlers[]; the index is SDX_<slot>_<function>, or
 * SDX_<slot>_NULL for none. */
typedef void (*setting_desc_fn_t)(void);

static int directory_action_start_generic(rarch_setting_t *setting);
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
static int setting_action_keychain_passphrase(rarch_setting_t *setting,
      size_t idx, bool wraparound);
#endif

enum setting_desc_handler
{
   SDX_NONE = 0,
#define SDX(slot, fn) SDX_##slot##_##fn,
#include "menu_setting_handlers.h"
#undef SDX
   SDX_LAST,
   SDX_OK_NULL       = 0,
   SDX_START_NULL    = 0,
   SDX_SELECT_NULL   = 0,
   SDX_LEFT_NULL     = 0,
   SDX_RIGHT_NULL    = 0,
   SDX_CHANGE_NULL   = 0,
   SDX_RESOLVER_NULL = 0
};

typedef char setting_desc_handler_fits[(SDX_LAST <= 256) ? 1 : -1];
typedef char setting_desc_flags_fit[(SD_FLAG_DEFAULT_VALUE <= 0x8000) ? 1 : -1];

/* Each listed handler has its slot's type. */
#define SDX_T_OK       ((action_ok_handler_t)0)
#define SDX_T_START    ((action_start_handler_t)0)
#define SDX_T_SELECT   ((action_select_handler_t)0)
#define SDX_T_LEFT     ((action_left_handler_t)0)
#define SDX_T_RIGHT    ((action_right_handler_t)0)
#define SDX_T_CHANGE   ((change_handler_t)0)
#define SDX_T_RESOLVER ((int32_t (*)(void))0)
#define SDX(slot, fn) typedef char sdx_##slot##_##fn[sizeof(SDX_T_##slot == fn)];
#include "menu_setting_handlers.h"
#undef SDX

static const setting_desc_fn_t setting_desc_handlers[] = {
   NULL,
#define SDX(slot, fn) (setting_desc_fn_t)fn,
#include "menu_setting_handlers.h"
#undef SDX
};

/* During indexing builders can borrow static descriptor tables
 * and defer numbered screens and hotkeys in registration order. */
enum setting_run_type
{
   SETTING_RUN_DESC,
   SETTING_RUN_HOTKEYS,
   SETTING_RUN_NUMBERED
};

struct setting_index_run
{
   union
   {
      const setting_desc_t *desc;
      const char *format;
   } source;
   enum msg_hash_enums base;
   unsigned count;
   int at;
   enum setting_run_type type;
};

struct screen_index_run
{
   const struct screen_setting_desc *rows;
   unsigned count;
   unsigned screens;
};

struct setting_index
{
   struct setting_index_run runs[16];
   /* HDR and layout displays, screen controls and desktop windows. */
   struct screen_index_run numbered[4];
   unsigned count;
   unsigned total;
   unsigned numbered_count;
   unsigned numbered_total;
};

/* Only the lookup index needs the numbered keys at startup. Defer
 * the run at its insertion point and build no rows or labels for it. */
static unsigned settings_numbered_count(rarch_setting_info_t *info,
      const char *format, enum msg_hash_enums base, unsigned count)
{
   struct setting_index *index = info->deferred;
   struct setting_index_run *run;
   if (!index || index->count == ARRAY_SIZE(index->runs))
      return count;
   run = &index->runs[index->count++];
   run->type = SETTING_RUN_NUMBERED;
   run->source.format = format;
   run->base = base;
   run->at = info->index;
   run->count = count;
   index->total += count;
   return 0;
}

static void settings_list_add_desc(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      settings_t *settings,
      const setting_desc_t *desc,
      unsigned count,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   unsigned i;

   /* Small tables and overflow use the normal row builder. */
   if (list_info->deferred && count >= 3)
   {
      struct setting_index *index = list_info->deferred;
      if (index->count < ARRAY_SIZE(index->runs))
      {
         struct setting_index_run *run = &index->runs[index->count++];
         run->source.desc = desc;
         run->count     = count;
         run->type      = SETTING_RUN_DESC;
         run->at        = list_info->index;
         index->total  += count;
         return;
      }
   }

   for (i = 0; i < count; i++)
   {
      const setting_desc_t *d = &desc[i];
      uint32_t offs           = d->value_offset & SDESC_OFF_MASK;
      uint8_t  packed_half    =
              (d->value_offset & SDESC_OFF_HALF_HI) ? SD_FREE_FLAG_PACKED_HI
            : (d->value_offset & SDESC_OFF_HALF_LO) ? SD_FREE_FLAG_PACKED_LO
            : 0;
      void *target            = (void*)((uint8_t*)settings + offs);
      int32_t eff_def_i       = (d->desc_flags & SDESC_FLG_DEF_FUNC)
                                 && d->def_i
                              ? ((int32_t (*)(void))
                                 setting_desc_handlers[d->def_i])()
                              : d->def_i;

      switch (d->type)
      {
         case SDESC_BOOL:
            /* Descriptor holdout: value target outside settings_t. */
            CONFIG_BOOL(
                  list, list_info,
                  (bool*)target,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  (eff_def_i != 0),
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  d->flags);
            if (d->desc_flags & SDESC_FLG_REFRESH)
               setting_bool_refresh_actions(&(*list)[list_info->index - 1]);
            break;
         case SDESC_INT:
            CONFIG_INT(
                  list, list_info,
                  (int*)target,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  d->def_i,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            SETTINGS_DATA_LIST_CURRENT_SET_PACKED_HALF(list, list_info,
                  packed_half);
            break;
         case SDESC_UINT:
            CONFIG_UINT(
                  list, list_info,
                  (unsigned int*)target,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  (unsigned int)eff_def_i,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            SETTINGS_DATA_LIST_CURRENT_SET_PACKED_HALF(list, list_info,
                  packed_half);
            break;
         case SDESC_FLOAT:
            CONFIG_FLOAT(
                  list, list_info,
                  (float*)target,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  d->def_f,
                  (uint16_t)d->def_i,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            break;
         case SDESC_STRING:
            CONFIG_STRING(
                  list, list_info,
                  (char*)settings + (d->value_offset & SDESC_OFF_MASK),
                  (size_t)d->def_i,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  d->text,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            break;
         case SDESC_PATH:
            CONFIG_PATH(
                  list, list_info,
                  (char*)settings + (d->value_offset & SDESC_OFF_MASK),
                  PATH_MAX_LENGTH,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  (d->desc_flags & SDESC_FLG_DEF_SETTINGS)
                        ? (const char*)settings + d->def_i
                        : d->text,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            break;
         case SDESC_DIR:
            CONFIG_DIR(
                  list, list_info,
                  (char*)settings + (d->value_offset & SDESC_OFF_MASK),
                  (size_t)d->def_i,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  d->text,
                  group_info,
                  subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            break;
         case SDESC_ACTION:
            CONFIG_ACTION(
                  list, list_info,
                  (enum msg_hash_enums)d->name_enum,
                  (enum msg_hash_enums)d->short_enum,
                  group_info,
                  subgroup_info,
                  parent_group);
            if (d->flags != SD_FLAG_NONE)
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, d->flags);
            break;
         default:
            break;
      }

      /* One tuple per row, interned once. */
      if (     d->action_ok   || d->action_start || d->action_select
            || d->action_left || d->action_right || d->action_change
            || d->repr)
      {
         rarch_setting_t *s  = &(*list)[list_info->index - 1];
         setting_actions_t t = *s->actions;
         if (d->action_ok)
            t.ok     = (action_ok_handler_t)
               setting_desc_handlers[d->action_ok];
         if (d->action_start)
            t.start  = (action_start_handler_t)
               setting_desc_handlers[d->action_start];
         if (d->action_select)
            t.sel    = (action_select_handler_t)
               setting_desc_handlers[d->action_select];
         if (d->action_left)
            t.left   = (action_left_handler_t)
               setting_desc_handlers[d->action_left];
         if (d->action_right)
            t.right  = (action_right_handler_t)
               setting_desc_handlers[d->action_right];
         if (d->action_change)
            t.change = (change_handler_t)
               setting_desc_handlers[d->action_change];
         if (d->repr)
            t.repr   = d->repr;
         s->actions  = settings_actions_intern(&t);
      }
      if (d->offset_by != 0)
         (*list)[list_info->index - 1].detail.offset_by = d->offset_by;
      if (d->desc_flags & SDESC_FLG_HAS_RANGE)
         menu_settings_list_current_add_range(list, list_info,
               d->min, d->max, d->step,
               (d->desc_flags & SDESC_FLG_ENFORCE_MIN) ? true : false,
               (d->desc_flags & SDESC_FLG_ENFORCE_MAX) ? true : false);
      if (d->cmd_trigger != CMD_EVENT_NONE)
         MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info,
               (enum event_command)d->cmd_trigger);
      if (d->ui_type)
         (*list)[list_info->index - 1].ui_type =
               (enum ui_setting_type)d->ui_type;
      if (d->type == SDESC_PATH && d->text)
      {
         const char *filter = (d->desc_flags & SDESC_FLG_DEF_SETTINGS)
               ? d->text : d->text + d->def_i;
         MENU_SETTINGS_LIST_CURRENT_ADD_VALUES(list, list_info, filter);
      }
      if (d->name_enum == MENU_ENUM_LABEL_VIDEO_RECORD_FIFO_FRAMES)
         setting_record_buffer_range(&(*list)[list_info->index - 1]);
   }
}

struct player_bind_labels
{
   /* One-based offsets from the start of the player groups survive
    * settings list growth. Zero means uncached. */
   unsigned start;
   uint16_t fallback[RARCH_FIRST_META_KEY];
   uint16_t first_player[RARCH_LIGHTGUN_BIND_LIST_END];
};

static bool setting_append_list_input_player_options(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      const char *parent_group,
      unsigned user, struct bind_label_block *block,
      struct player_bind_labels *labels)
{
   unsigned i, j;
   size_t number_len;
   struct player_setting_labels player;
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   settings_t *settings                       = config_get_ptr();
   rarch_system_info_t *sys_info              = &runloop_state_get_ptr()->system;
   const char *binds_group_label              = msg_hash_to_str
         ((enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_USER_1_BINDS + user));

   memset(&player, 0, sizeof(player));
   player.block                               = block;
   group_info.name                            = NULL;
   subgroup_info.name                         = NULL;

   START_GROUP(list, list_info, &group_info, binds_group_label, parent_group);

   parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

   START_SUB_GROUP(
         list,
         list_info,
         "",
         &group_info,
         &subgroup_info,
         parent_group);

   {
#ifdef HAVE_LIBNX
      enum { joycon_len = sizeof(MENU_ENUM_LABEL_INPUT_SPLIT_JOYCON_STR) - 1 };
      char split_joycon[joycon_len + 1 + sizeof(player.number)];
      char label_split_joycon[64];
#endif
      number_len = setting_number_digits(player.number, sizeof(player.number), user + 1);

      config_uint_alt(
            list, list_info,
            &settings->uints.input_joypad_index[user],
            MENU_ENUM_LABEL_INPUT_JOYPAD_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_INDEX),
            user,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_input_actions(&(*list)[list_info->index - 1],
            setting_action_left_input_device_index,
            setting_action_right_input_device_index,
            setting_action_start_input_device_index,
            setting_action_ok_uint,
            get_string_representation_input_device_index);
      menu_settings_list_current_add_range(list, list_info, 0, MAX_INPUT_DEVICES - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_DEVICE_INDEX + user));

#ifdef HAVE_LIBNX
      memcpy(split_joycon, MENU_ENUM_LABEL_INPUT_SPLIT_JOYCON_STR, joycon_len);
      split_joycon[joycon_len] = '_';
      if (!block)
         memcpy(split_joycon + joycon_len + 1, "%u", 3);
      else
         memcpy(split_joycon + joycon_len + 1, player.number, number_len + 1);
      snprintf(label_split_joycon, sizeof(label_split_joycon),
            "%s %u", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_SPLIT_JOYCON), user + 1);

      CONFIG_UINT_ALT(
            list, list_info,
            &settings->uints.input_split_joycon[user],
            split_joycon,
            label_split_joycon,
            user,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      (*list)[list_info->index - 1].index_offset  = user;
      SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &get_string_representation_split_joycon)
      menu_settings_list_current_add_range(list, list_info, 0, 1, 1.0, true, true);
#endif

      config_uint_alt(
            list, list_info,
            &settings->uints.input_mouse_index[user],
            MENU_ENUM_LABEL_INPUT_MOUSE_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_MOUSE_INDEX),
            user,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_input_actions(&(*list)[list_info->index - 1],
            setting_action_left_input_mouse_index,
            setting_action_right_input_mouse_index,
            setting_action_start_input_mouse_index,
            setting_action_ok_uint,
            get_string_representation_input_mouse_index);
      menu_settings_list_current_add_range(list, list_info, 0, MAX_INPUT_DEVICES - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_MOUSE_INDEX + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_keyboard_index[user],
            MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_KEYBOARD_INDEX),
            0,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_input_actions(&(*list)[list_info->index - 1],
            setting_action_left_input_keyboard_index,
            setting_action_right_input_keyboard_index,
            setting_action_start_input_keyboard_index,
            setting_action_ok_uint,
            get_string_representation_input_keyboard_index);
      menu_settings_list_current_add_range(list, list_info, 0, MAX_INPUT_DEVICES, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_analog_dpad_mode[user],
            MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_ADC_TYPE),
            ANALOG_DPAD_LSTICK,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_input_actions(&(*list)[list_info->index - 1],
            setting_action_left_analog_dpad_mode,
            setting_action_right_analog_dpad_mode,
            NULL,
            setting_action_ok_uint,
            setting_get_string_representation_uint_analog_dpad_mode);
      menu_settings_list_current_add_range(list, list_info, 0, ANALOG_DPAD_LAST-1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE + user));

      {
         static const struct
         {
            const char *key;
            enum msg_hash_enums base, description;
            size_t offset;
            float initial, low, high, step;
            uint16_t format;
         } analog[] = {
#define PLAYER_ROW(field, tag, label, def, fmt, low, high, step) \
            { "input_player%u_" #field, MENU_ENUM_LABEL_INPUT_PLAYER_##tag, \
              MENU_ENUM_LABEL_VALUE_INPUT_##label, offsetof(settings_t, floats.input_player_##field), \
              def, low, high, step, fmt },
            PLAYER_ANALOG_FLOATS(PLAYER_ROW)
#undef PLAYER_ROW
         };
         unsigned n;
         for (n = 0; n < ARRAY_SIZE(analog); n++)
         {
            struct setting_labels labels;
            rarch_setting_t *row;
            float *target = (float*)((char*)settings + analog[n].offset);
            if (!SETTINGS_LIST_APPEND(list, list_info))
               break;
            labels = player_setting_label(&player, analog[n].key,
                  msg_hash_to_str(analog[n].description));
            row = &(*list)[list_info->index++];
            setting_init_float(row, labels.name, labels.description,
                  &target[user], analog[n].initial, analog[n].format,
                  general_write_handler, general_read_handler, true);
            row->index_offset = user;
            row->ui_type = ST_UI_TYPE_FLOAT_SPINBOX;
            SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
            setting_ok_repr_actions(row, setting_action_ok_uint, menu_setting_float_repr);
            menu_settings_list_current_add_range(list, list_info,
                  analog[n].low, analog[n].high, analog[n].step, true, true);
            MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
                  (enum msg_hash_enums)(analog[n].base + user));
            MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info, analog[n].description);
         }
      }

      if (SETTINGS_LIST_APPEND(list, list_info))
      {
         struct setting_labels labels = player_setting_label(&player,
               "input_player%u_trigger_full_range",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TRIGGER_FULL_RANGE));
         rarch_setting_t *row = &(*list)[list_info->index++];
         setting_init_bool(row, labels.name, labels.description,
               &settings->bools.input_player_trigger_full_range[user], true,
               general_write_handler, general_read_handler, true);
         row->index_offset = user;
         SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, labels.flags);
         MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
               (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_PLAYER_TRIGGER_FULL_RANGE + user));
         MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info,
               MENU_ENUM_LABEL_VALUE_INPUT_TRIGGER_FULL_RANGE);
      }

      config_uint_alt(
            list, list_info,
            &settings->uints.input_aim_stick[user],
            MENU_ENUM_LABEL_INPUT_AIM_STICK_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_AIM_STICK),
            INPUT_AIM_STICK_NONE,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_input_aim_stick);
      menu_settings_list_current_add_range(list, list_info, 0, INPUT_AIM_STICK_LAST - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_AIM_STICK + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_touchpad[user],
            MENU_ENUM_LABEL_INPUT_TOUCHPAD_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD),
            INPUT_TOUCHPAD_POINTER,
            &group_info,
            &subgroup_info,
            parent_group,
            input_touchpad_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_input_touchpad);
      menu_settings_list_current_add_range(list, list_info, 0, INPUT_TOUCHPAD_LAST - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_TOUCHPAD + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_touchpad_left[user],
            MENU_ENUM_LABEL_INPUT_TOUCHPAD_LEFT_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD_LEFT),
            RETRO_DEVICE_ID_JOYPAD_SELECT,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_input_touchpad_half);
      menu_settings_list_current_add_range(list, list_info, 0, RARCH_FIRST_CUSTOM_BIND - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_TOUCHPAD_LEFT + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_touchpad_right[user],
            MENU_ENUM_LABEL_INPUT_TOUCHPAD_RIGHT_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_TOUCHPAD_RIGHT),
            RETRO_DEVICE_ID_JOYPAD_START,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_input_touchpad_half);
      menu_settings_list_current_add_range(list, list_info, 0, RARCH_FIRST_CUSTOM_BIND - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_TOUCHPAD_RIGHT + user));

      config_uint_alt(
            list, list_info,
            &settings->uints.input_device_reservation_type[user],
            MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_RESERVATION_TYPE),
            INPUT_DEVICE_RESERVATION_NONE,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_input_actions(&(*list)[list_info->index - 1],
            setting_action_left_input_device_reservation_type,
            setting_action_right_input_device_reservation_type,
            setting_action_start_input_device_reservation_type,
            setting_action_ok_uint,
            get_string_representation_input_device_reservation_type);
      menu_settings_list_current_add_range(list, list_info, 0, INPUT_DEVICE_RESERVATION_LAST - 1, 1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE + user));

      config_string_alt(
            list, list_info,
            settings->arrays.input_reserved_devices[user],
            sizeof(settings->arrays.input_reserved_devices[user]),
            MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_RESERVED_DEVICE_NAME),
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF),
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler, true, &player);
      (*list)[list_info->index - 1].index_offset  = user;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_select_reserved_device, setting_get_string_representation_input_device_reserved_device_name);
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], &setting_action_start_input_device_reserved_device_name)
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME + user));
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_VALUE_IDX(list, list_info,
            (enum msg_hash_enums)(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_RESERVED_DEVICE_NAME));

      config_action_alt(
            list, list_info,
            MENU_ENUM_LABEL_INPUT_BIND_ALL_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_BIND_ALL),
            &group_info,
            &subgroup_info,
            parent_group, &player);
      (*list)[list_info->index - 1].index_offset   = user;
      SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_bind_all)

      config_action_alt(
            list, list_info,
            MENU_ENUM_LABEL_INPUT_BIND_DEFAULTS_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_BIND_DEFAULT_ALL),
            &group_info,
            &subgroup_info,
            parent_group, &player);
      (*list)[list_info->index - 1].index_offset   = user;
      SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_bind_defaults)

#ifdef HAVE_CONFIGFILE
      config_action_alt(
            list, list_info,
            MENU_ENUM_LABEL_INPUT_SAVE_AUTOCONFIG_INDEX_STR,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_SAVE_AUTOCONFIG),
            &group_info,
            &subgroup_info,
            parent_group, &player);
      (*list)[list_info->index - 1].index_offset   = user;
      SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_bind_all_save_autoconfig)
#endif
   }

   /* The lookup index shares binding suffixes across players. */
   if (block)
   {
      bool input_descriptor_label_show   = settings->bools.input_descriptor_label_show
            && core_has_set_input_descriptor();
      bool input_descriptor_hide_unbound = settings->bools.input_descriptor_hide_unbound;
      char prefix[sizeof(player.number) + 2];
      size_t prefix_len = number_len + 2;

      prefix[0] = 'p';
      memcpy(prefix + 1, player.number, number_len);
      prefix[prefix_len - 1] = '_';

      for (j = 0; j < RARCH_FIRST_META_KEY; j++)
      {
         char label[NAME_MAX_LENGTH];
         const char *description = label;
         size_t label_size = 0;
         const char *desc = NULL;
         unsigned cached;
         const struct input_bind_map *map;
         i = (j < RARCH_ANALOG_BIND_LIST_END)
               ? input_config_bind_order[j]
               : j;

         map = INPUT_CONFIG_BIND_MAP_GET(i);

         if (input_descriptor_label_show && i < RARCH_LIGHTGUN_BIND_LIST_END)
            desc = sys_info->input_desc_btn[user][i];

         if (desc && !*desc)
            desc = NULL;

         /* Compare core pointers only during this build. Borrow the
          * list-owned copy for the same bind, including its axis sign. */
         if (!labels)
            cached = 0;
         else if (!desc)
            cached = labels->fallback[i];
         else
            cached = desc == sys_info->input_desc_btn[0][i]
                  ? labels->first_player[i] : 0;
         if (cached)
            description = (*list)[labels->start + cached - 1].short_description;
         else if (desc)
         {
            size_t label_len = strlcpy(label, desc, sizeof(label));
            if (i >= RARCH_FIRST_CUSTOM_BIND)
            {
               /* Reserve space for the axis sign even on truncation. */
               if (label_len > sizeof(label) - 2)
                  label_len = sizeof(label) - 2;
               label[label_len++] = (i % 2) ? '-' : '+';
               label[label_len]   = '\0';
            }
            label_size = label_len < sizeof(label) ? label_len + 1 : sizeof(label);
         }
         else if (input_descriptor_label_show && i < RARCH_LIGHTGUN_BIND_LIST_END)
         {
            size_t label_len;
            if (input_descriptor_hide_unbound)
               continue;
            label_len = snprintf(label, sizeof(label), "%s (%s)",
                  msg_hash_to_str(map->desc),
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE));
            label_size = label_len < sizeof(label) ? label_len + 1 : sizeof(label);
         }
         else
         {
            /* Match the old buffer limit for long translations. */
            description = msg_hash_to_str(map->desc);
            if (strlen(description) >= sizeof(label))
            {
               memcpy(label, description, sizeof(label) - 1);
               label[sizeof(label) - 1] = '\0';
               description = label;
               label_size  = sizeof(label);
            }
         }

         config_bind_alt(list, list_info, user, map->base, description,
               input_config_bind_def(user, i), prefix, prefix_len,
               block, map->base_size, label_size);
         if (labels && !cached && (*list)[list_info->index - 1].short_description)
         {
            unsigned offset = list_info->index - labels->start;
            if (offset <= UINT16_MAX)
            {
               if (!desc)
                  labels->fallback[i] = (uint16_t)offset;
               else if (!user)
                  labels->first_player[i] = (uint16_t)offset;
            }
         }
         (*list)[list_info->index - 1].detail.bind_type = i + MENU_SETTINGS_BIND_BEGIN;
      }
   }

   GROUP_END();

   return true;
}

/* All ports in a group use the same callbacks. */
static VIDEO_NOINLINE void setting_port_actions(rarch_setting_t *setting,
      bool remap, const setting_actions_t **cache)
{
   if (!*cache)
   {
      if (remap)
         setting_input_actions(setting,
               setting_action_left_input_remap_port,
               setting_action_right_input_remap_port,
               setting_action_start_input_remap_port,
               setting_action_ok_uint,
               setting_get_string_representation_uint_input_remap_port);
      else
         setting_input_actions(setting,
               setting_action_left_libretro_device_type,
               setting_action_right_libretro_device_type,
               setting_action_start_libretro_device_type,
               setting_action_ok_libretro_device_type,
               setting_get_string_representation_uint_libretro_device);
      *cache = setting->actions;
   }
   else
      setting->actions = *cache;
}

static void setting_append_list_input_port_options(
      rarch_setting_t **list,
      rarch_setting_info_t *list_info,
      const char *parent_group, bool remap, struct bind_label_block *block)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   struct player_setting_labels player;
   settings_t *settings = remap ? config_get_ptr() : NULL;
   const char *format = remap ? MENU_ENUM_LABEL_INPUT_REMAP_PORT_STR
         : MENU_ENUM_LABEL_INPUT_LIBRETRO_DEVICE_STR;
   const char *description;
   enum msg_hash_enums base = remap ? MENU_ENUM_LABEL_INPUT_REMAP_PORT
         : MENU_ENUM_LABEL_INPUT_LIBRETRO_DEVICE;
   const setting_actions_t *actions = NULL;
   char truncated[64];
   unsigned user, count;

   group_info.name    = NULL;
   subgroup_info.name = NULL;
   START_GROUP(list, list_info, &group_info,
         remap ? "Mapped Ports" : "Libretro Device Type", parent_group);
   parent_group = MENU_ENUM_LABEL_SETTINGS_STR;
   START_SUB_GROUP(list, list_info, "State", &group_info,
         &subgroup_info, parent_group);

   count = settings_numbered_count(list_info, format, base, MAX_USERS);
   if (!count)
   {
      GROUP_END();
      return;
   }
   memset(&player, 0, sizeof(player));
   player.block = block;
   description = msg_hash_to_str(remap
         ? MENU_ENUM_LABEL_VALUE_INPUT_REMAP_PORT
         : MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_TYPE);
   /* Preserve the previous label limit. Only truncated translations
    * need an owned copy since the original lives in a static table. */
   if (strlen(description) >= sizeof(truncated))
   {
      memcpy(truncated, description, sizeof(truncated) - 1);
      truncated[sizeof(truncated) - 1] = '\0';
      description = truncated;
      player.description_size = sizeof(truncated);
   }

   for (user = 0; user < count; user++)
   {
      rarch_setting_t *setting;
      setting_number_digits(player.number, sizeof(player.number), user + 1);
      config_uint_alt(list, list_info,
            remap ? &settings->uints.input_remap_ports[user]
                  : input_config_get_device_ptr(user),
            format, description, user, &group_info, &subgroup_info,
            parent_group, general_write_handler, general_read_handler, &player);
      setting = &(*list)[list_info->index - 1];
      setting->index_offset = user;
      setting_port_actions(setting, remap, &actions);
      if (remap)
         menu_settings_list_current_add_range(list, list_info, 0, MAX_USERS,
               1.0, true, true);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(base + user));
   }
   GROUP_END();
}

static int directory_action_start_generic(rarch_setting_t *setting)
{
   if (!setting)
      return -1;

   if (setting->value.target.string)
      strlcpy(setting->value.target.string,
            setting->data.string,
            setting->size);
   if (setting->actions->change)
      setting->actions->change(setting);

   return 0;
}




/* --- Generated settings descriptor tables -------------------------
 * One table per def file; rows are menu display order; each table
 * carries the platform guards of its original block. The emitter
 * set defines before the first table and undefines after the last.
 * setting_append_list consumes these by reference. */

static const setting_desc_t mm_desc_0[] = {
/* GENERATED: rows come from settings_def_menu_main_state.h in order. */
#include "../settings/settings_def_menu_rows_begin.h"
#include "../settings/settings_def_menu_main_state.h"
};

static const setting_desc_t mm_desc_1[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_1.h in order. */
#include "../settings/settings_def_menu_main_actions_1.h"
};

static const setting_desc_t mm_desc_2[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_2.h in order. */
#include "../settings/settings_def_menu_main_actions_2.h"
};

static const setting_desc_t mm_desc_3[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_4.h in order. */
#include "../settings/settings_def_menu_main_actions_4.h"
};

#ifdef HAVE_CDROM
static const setting_desc_t mm_desc_4[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_3.h in order. */
#include "../settings/settings_def_menu_main_actions_3.h"
};
#endif

static const setting_desc_t mm_desc_5[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_5.h in order. */
#include "../settings/settings_def_menu_main_actions_5.h"
};

static const setting_desc_t mm_desc_6[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_6.h in order. */
#include "../settings/settings_def_menu_main_actions_6.h"
};

#if !TARGET_OS_IPHONE && !defined(HAVE_LAKKA)
static const setting_desc_t mm_desc_7[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_10.h in order. */
#include "../settings/settings_def_menu_main_actions_10.h"
};
#endif

static const setting_desc_t mm_desc_8[] = {
/* GENERATED: rows come from settings_def_menu_main_lists_2.h in order. */
#include "../settings/settings_def_menu_main_lists_2.h"
};

#if !TARGET_OS_IPHONE
#ifdef HAVE_LAKKA
static const setting_desc_t quit_lakka_desc[] = {
/* GENERATED: rows come from settings_def_quit_restart.h in order. */
#include "../settings/settings_def_quit_restart.h"
};
#endif
#endif

#if !TARGET_OS_IPHONE
#if !defined(HAVE_LAKKA)
static const setting_desc_t mm_desc_9[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_7.h in order. */
#include "../settings/settings_def_menu_main_actions_7.h"
};
#endif
#endif

static const setting_desc_t mm_desc_10[] = {
/* GENERATED: rows come from settings_def_menu_main_lists_3.h in order. */
#include "../settings/settings_def_menu_main_lists_3.h"
};

static const setting_desc_t mm_desc_11[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_11.h in order. */
#include "../settings/settings_def_menu_main_actions_11.h"
};

static const setting_desc_t mm_desc_12[] = {
/* GENERATED: rows come from settings_def_menu_main_lists_4.h in order. */
#include "../settings/settings_def_menu_main_lists_4.h"
};

#ifdef HAVE_BLUETOOTH
static const setting_desc_t mm_desc_13[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_8.h in order. */
#include "../settings/settings_def_menu_main_actions_8.h"
};
#endif

#if defined(HAVE_LAKKA) || defined(HAVE_WIFI)
static const setting_desc_t mm_desc_14[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_9.h in order. */
#include "../settings/settings_def_menu_main_actions_9.h"
};
#endif

static const setting_desc_t mm_desc_15[] = {
/* GENERATED: rows come from settings_def_services_actions.h in order. */
#include "../settings/settings_def_services_actions.h"
};

static const setting_desc_t mm_desc_16[] = {
/* GENERATED: rows come from settings_def_menu_main_actions_12.h in order. */
#include "../settings/settings_def_menu_main_actions_12.h"
};

static const setting_desc_t configuration_desc_0[] = {
/* GENERATED: rows come from settings_def_shader_preset.h in order. */
#include "../settings/settings_def_shader_preset.h"
};

static const setting_desc_t frontend_log_desc[] = {
/* GENERATED: rows come from settings/settings_def_frontend_log_level.h in order. */
#include "../settings/settings_def_frontend_log_level.h"
};

static const setting_desc_t logging_desc_0[] = {
/* GENERATED: rows come from settings_def_logging.h in order. */
#include "../settings/settings_def_logging.h"
};

static const setting_desc_t sav_desc_0[] = {
/* GENERATED: rows come from settings_def_saving.h in order. */
#include "../settings/settings_def_saving.h"
};

static const setting_desc_t saving2_desc_0[] = {
/* GENERATED: rows come from settings_def_saving_actions.h in order. */
#include "../settings/settings_def_saving_actions.h"
};

#ifdef HAVE_CLOUDSYNC
static const setting_desc_t cs_desc_0[] = {
/* GENERATED: rows come from settings_def_cloud_sync_general.h in order. */
#include "../settings/settings_def_cloud_sync_general.h"
};
#endif

#ifdef HAVE_CLOUDSYNC
static const setting_desc_t cs_desc_1[] = {
/* GENERATED: rows come from settings_def_cloud_sync_webdav.h in order. */
#include "../settings/settings_def_cloud_sync_webdav.h"
};
#endif

#ifdef HAVE_CLOUDSYNC
#ifdef HAVE_S3
static const setting_desc_t cs_desc_2[] = {
/* GENERATED: rows come from settings_def_cloud_sync_s3.h in order. */
#include "../settings/settings_def_cloud_sync_s3.h"
};
#endif
#endif

static const setting_desc_t frame_time_cou_desc_0[] = {
/* GENERATED: two adjacent row files, concatenated so the whole
 * screen is one table and the builder becomes pure data. */
#include "../settings/settings_def_video_frame_time_sample.h"
#include "../settings/settings_def_frame_time_counter.h"
};

static const setting_desc_t rewind_desc_0[] = {
/* GENERATED: rows come from settings_def_rewind.h in order. */
#include "../settings/settings_def_rewind.h"
};

static const setting_desc_t rewind_desc_1[] = {
/* GENERATED: rows come from settings_def_rewind_step.h in order. */
#include "../settings/settings_def_rewind_step.h"
};

static const setting_desc_t cheats_desc_0[] = {
/* GENERATED: rows come from settings_def_cheats_apply.h in order. */
#include "../settings/settings_def_cheats_apply.h"
};

#if defined(__APPLE__) && defined(HAVE_VULKAN)
static const setting_desc_t metal_argbuf_desc[] = {
/* GENERATED: rows come from settings_def_metal_arg_buffers.h in order. */
#include "../settings/settings_def_metal_arg_buffers.h"
};
#endif

#if (!defined(RARCH_CONSOLE) && !defined(RARCH_MOBILE)) || (TARGET_OS_IPHONE && TARGET_OS_TV)
static const setting_desc_t vid_desc_0[] = {
/* GENERATED: rows come from settings_def_video_suspend_screensaver.h in order. */
#include "../settings/settings_def_video_suspend_screensaver.h"
};
#endif

static const setting_desc_t vid_desc_1[] = {
/* GENERATED: rows come from settings_def_video_monitor_index.h in order. */
#include "../settings/settings_def_video_monitor_index.h"
};

#if defined(GEKKO) || defined(_XBOX1) || defined(_XBOX360) || defined(HAVE_PSGL)
static const setting_desc_t vid_console_desc[] = {
/* GENERATED: rows come from settings_def_video_console_screen.h in order. */
#include "../settings/settings_def_video_console_screen.h"
};
#endif

#if defined(ANDROID) || TARGET_OS_IOS
static const setting_desc_t vid_desc_2[] = {
/* GENERATED: rows come from settings_def_video_notch.h in order. */
#include "../settings/settings_def_video_notch.h"
};
#endif

#ifdef HAVE_VULKAN
static const setting_desc_t vid_desc_3[] = {
/* GENERATED: rows come from settings_def_vulkan_gpu_index.h in order. */
#include "../settings/settings_def_vulkan_gpu_index.h"
};
#endif

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
static const setting_desc_t vulkan_driver_desc[] = {
/* GENERATED: rows come from settings_def_vulkan_driver_path.h in order. */
#include "../settings/settings_def_vulkan_driver_path.h"
};
#endif

#ifdef HAVE_D3D10
static const setting_desc_t vid_desc_4[] = {
/* GENERATED: rows come from settings_def_gpu_index_d3d10.h in order. */
#include "../settings/settings_def_gpu_index_d3d10.h"
};
#endif

#ifdef HAVE_D3D11
static const setting_desc_t vid_desc_5[] = {
/* GENERATED: rows come from settings_def_gpu_index_d3d11.h in order. */
#include "../settings/settings_def_gpu_index_d3d11.h"
};
#endif

#ifdef HAVE_D3D12
static const setting_desc_t vid_desc_6[] = {
/* GENERATED: rows come from settings_def_gpu_index_d3d12.h in order. */
#include "../settings/settings_def_gpu_index_d3d12.h"
};
#endif

#ifdef HAVE_METAL
static const setting_desc_t vid_desc_7[] = {
/* GENERATED: rows come from settings_def_gpu_index_metal.h in order. */
#include "../settings/settings_def_gpu_index_metal.h"
};
#endif

#ifdef HAVE_EGL
static const setting_desc_t vid_desc_gl_gpu[] = {
/* GENERATED: rows come from settings_def_gpu_index_egl_gl.h in order. */
#include "../settings/settings_def_gpu_index_egl_gl.h"
};
#endif

#ifdef WIIU
static const setting_desc_t vid_desc_8[] = {
/* GENERATED: rows come from settings_def_video_wiiu_drc.h in order. */
#include "../settings/settings_def_video_wiiu_drc.h"
};
#endif

static const setting_desc_t vid_desc_9[] = {
/* GENERATED: rows come from settings_def_video_actions_1.h in order. */
#include "../settings/settings_def_video_actions_1.h"
};

static const setting_desc_t fs_desc[] = {
/* GENERATED: rows come from settings_def_video_fullscreen.h in order. */
#include "../settings/settings_def_video_fullscreen.h"
};

#if defined(DINGUX) && defined(DINGUX_BETA)
static const setting_desc_t dingux_rr_desc[] = {
/* GENERATED: rows come from settings_def_dingux_refresh_rate.h in order. */
#include "../settings/settings_def_dingux_refresh_rate.h"
};
#endif

static const setting_desc_t refresh_desc[] = {
/* GENERATED: rows come from settings_def_video_refresh_rate.h in order. */
#include "../settings/settings_def_video_refresh_rate.h"
};

static const setting_desc_t autoswitch_desc[] = {
/* GENERATED: rows come from settings_def_refresh_autoswitch.h in order. */
#include "../settings/settings_def_refresh_autoswitch.h"
};

static const setting_desc_t vid_desc_10[] = {
/* GENERATED: rows come from settings_def_video_srgb.h in order. */
#include "../settings/settings_def_video_srgb.h"
};

static const setting_desc_t bias_desc[] = {
/* GENERATED: rows come from settings_def_video_bias.h in order. */
#include "../settings/settings_def_video_bias.h"
};

static const setting_desc_t aspect_desc[] = {
/* GENERATED: rows come from settings_def_aspect_ratio.h in order. */
#include "../settings/settings_def_aspect_ratio.h"
};

static const setting_desc_t vid_desc_11[] = {
/* GENERATED: rows come from settings_def_video_actions_2.h in order. */
#include "../settings/settings_def_video_actions_2.h"
};

#if defined(HAVE_WINDOW_OFFSET)
static const setting_desc_t vid_desc_12[] = {
/* GENERATED: rows come from settings_def_video_window_offset.h in order. */
#include "../settings/settings_def_video_window_offset.h"
};
#endif

static const setting_desc_t vp_size_desc[] = {
/* GENERATED: rows come from settings_def_viewport_size.h in order. */
#include "../settings/settings_def_viewport_size.h"
};

#if defined(DINGUX)
static const setting_desc_t dingux_ka_desc[] = {
/* GENERATED: rows come from settings_def_video_dingux_ipu.h in order. */
#include "../settings/settings_def_video_dingux_ipu.h"
};
#endif

static const setting_desc_t vid_desc_13[] = {
/* GENERATED: rows come from settings_def_video_actions_3.h in order. */
#include "../settings/settings_def_video_actions_3.h"
};

static const setting_desc_t winscale_desc[] = {
/* GENERATED: rows come from settings_def_video_window.h in order. */
#include "../settings/settings_def_video_window.h"
};

static const setting_desc_t vid_desc_14[] = {
/* GENERATED: rows come from settings_def_video_window_decorations.h in order. */
#include "../settings/settings_def_video_window_decorations.h"
};

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
static const setting_desc_t vid_desc_15[] = {
/* GENERATED: rows come from settings_def_ui_menubar.h in order. */
#include "../settings/settings_def_ui_menubar.h"
};
#endif

#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) || (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) || defined(HAVE_SDL3) && !defined(WEBOS)
static const setting_desc_t vid_desc_16[] = {
/* GENERATED: rows come from settings_def_video_window_save_position.h in order. */
#include "../settings/settings_def_video_window_save_position.h"
};
#endif

#if !((defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) || (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) || defined(HAVE_SDL3) && !defined(WEBOS))
static const setting_desc_t vid_desc_17[] = {
/* GENERATED: rows come from settings_def_video_window_custom_size.h in order. */
#include "../settings/settings_def_video_window_custom_size.h"
};
#endif

static const setting_desc_t video2_desc_0[] = {
/* GENERATED: rows come from settings_def_video_output_misc.h in order. */
#include "../settings/settings_def_video_output_misc.h"
};

#ifdef GEKKO
static const setting_desc_t gx_desc[] = {
/* GENERATED: rows come from settings_def_video_gamecube.h in order. */
#include "../settings/settings_def_video_gamecube.h"
};
#endif

#if defined(DINGUX)
static const setting_desc_t dingux_ipu_desc[] = {
/* GENERATED: rows come from settings_def_dingux_ipu.h in order. */
#include "../settings/settings_def_dingux_ipu.h"
};
#endif

#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
static const setting_desc_t dingux_rs90_desc[] = {
/* GENERATED: rows come from settings_def_dingux_rs90.h in order. */
#include "../settings/settings_def_dingux_rs90.h"
};
#endif
#endif

static const setting_desc_t smooth_desc[] = {
/* GENERATED: rows come from settings_def_video_smooth.h in order. */
#include "../settings/settings_def_video_smooth.h"
};

#ifdef HAVE_ODROIDGO2
static const setting_desc_t vid_ctx_desc[] = {
/* GENERATED: rows come from settings_def_video_ctx_scaling.h in order. */
#include "../settings/settings_def_video_ctx_scaling.h"
};
#endif

static const setting_desc_t rot_desc[] = {
/* GENERATED: rows come from settings_def_video_rotation.h in order. */
#include "../settings/settings_def_video_rotation.h"
};

static const setting_desc_t vid_desc_18[] = {
/* GENERATED: rows come from settings_def_video_driver_actions.h in order. */
#include "../settings/settings_def_video_driver_actions.h"
};

static const setting_desc_t hdr_desc[] = {
/* GENERATED: rows come from settings_def_video_hdr.h in order. */
#include "../settings/settings_def_video_hdr.h"
};

static const setting_desc_t vid_desc_19[] = {
/* GENERATED: rows come from settings_def_video_actions_5.h in order. */
#include "../settings/settings_def_video_actions_5.h"
};

static const setting_desc_t hdr_desc2[] = {
/* GENERATED: rows come from settings_def_video_hdr_toggles.h in order. */
#include "../settings/settings_def_video_hdr_toggles.h"
};

static const setting_desc_t stereo_desc[] = {
/* GENERATED: rows come from settings_def_video_stereo.h in order. */
#include "../settings/settings_def_video_stereo.h"
};

#ifdef HAVE_TEMPORAL_UPSCALER
static const setting_desc_t upscaler_desc[] = {
/* GENERATED: rows come from settings_def_video_upscaler.h in order. */
#include "../settings/settings_def_video_upscaler.h"
};
#endif

static const setting_desc_t video_screens_desc[] = {
#include "../settings/settings_def_video_screens.h"
};

static const setting_desc_t headset_desc[] = {
/* GENERATED: rows come from settings_def_video_headset.h in order. */
#include "../settings/settings_def_video_headset.h"
};

static const setting_desc_t vid_desc_20[] = {
/* GENERATED: rows come from settings_def_screen_brightness.h in order. */
#include "../settings/settings_def_screen_brightness.h"
};

static const setting_desc_t sync_desc[] = {
/* GENERATED: rows come from settings_def_video_sync.h in order. */
#include "../settings/settings_def_video_sync.h"
};

static const setting_desc_t avsync_desc[] = {
/* GENERATED: rows come from settings_def_video_adaptive_vsync.h in order. */
#include "../settings/settings_def_video_adaptive_vsync.h"
};

#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
static const setting_desc_t shader_compiler_desc[] = {
/* GENERATED: rows come from settings_def_shader_compiler.h in order. */
#include "../settings/settings_def_shader_compiler.h"
};
#endif

#if defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG)
static const setting_desc_t glspirv_desc[] = {
/* GENERATED: rows come from settings_def_video_gl_direct_spirv.h in order. */
#include "../settings/settings_def_video_gl_direct_spirv.h"
};
#endif

static const setting_desc_t fdelay_desc[] = {
/* GENERATED: rows come from settings_def_frame_delay.h in order. */
#include "../settings/settings_def_frame_delay.h"
};

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static const setting_desc_t sdelay_desc[] = {
/* GENERATED: rows come from settings_def_shader_delay.h in order. */
#include "../settings/settings_def_shader_delay.h"
};
#endif

#ifdef HAVE_SLANG
static const setting_desc_t simres_desc[] = {
/* GENERATED: rows come from settings_def_shader_simulated_resolution.h in order. */
#include "../settings/settings_def_shader_simulated_resolution.h"
};
#endif

static const setting_desc_t shader_desc[] = {
/* GENERATED: rows come from settings_def_shader_watch.h in order. */
#include "../settings/settings_def_shader_watch.h"
};

static const setting_desc_t vid_desc_21[] = {
/* GENERATED: rows come from settings_def_black_frame_insertion.h in order. */
#include "../settings/settings_def_black_frame_insertion.h"
};

static const setting_desc_t misc_desc[] = {
/* GENERATED: rows come from settings_def_video_filter_rotation.h in order. */
#include "../settings/settings_def_video_filter_rotation.h"
};

static const setting_desc_t video_filter_desc[] = {
/* GENERATED: rows come from settings_def_video_filter_path.h in order. */
#include "../settings/settings_def_video_filter_path.h"
};

static const setting_desc_t crt_switchres_desc_0[] = {
/* GENERATED: rows come from settings_def_crt_switchres.h in order. */
#include "../settings/settings_def_crt_switchres.h"
};

static const setting_desc_t video_sdl_display_server_desc[] = {
/* GENERATED: rows come from settings_def_video_sdl_display_server.h in order. */
#include "../settings/settings_def_video_sdl_display_server.h"
};

static const setting_desc_t menu_sounds_desc_0[] = {
/* GENERATED: rows come from settings_def_menu_sounds.h in order. */
#include "../settings/settings_def_menu_sounds.h"
};

static const setting_desc_t audio_ratectl_desc[] = {
/* GENERATED: rows come from settings/settings_def_audio_rate_control.h in order. */
#include "../settings/settings_def_audio_rate_control.h"
};

static const setting_desc_t audio_en_desc[] = {
/* GENERATED: rows come from settings_def_audio_enable.h in order. */
#include "../settings/settings_def_audio_enable.h"
};

static const setting_desc_t audio_state_desc[] = {
/* GENERATED: rows come from settings_def_audio_state.h in order. */
#include "../settings/settings_def_audio_state.h"
};

static const setting_desc_t audio_sync_desc[] = {
/* GENERATED: rows come from settings_def_audio_sync.h in order. */
#include "../settings/settings_def_audio_sync.h"
};

static const setting_desc_t audio_latency_desc[] = {
/* GENERATED: rows come from settings_def_audio_latency.h in order. */
#include "../settings/settings_def_audio_latency.h"
};

static const setting_desc_t audio_rq_desc[] = {
/* GENERATED: rows come from settings_def_audio_resampler_quality.h in order. */
#include "../settings/settings_def_audio_resampler_quality.h"
};

static const setting_desc_t audio_fmt_desc[] = {
/* GENERATED: rows come from settings_def_audio_format.h in order. */
#include "../settings/settings_def_audio_format.h"
};

static const setting_desc_t audio_skew_desc[] = {
/* GENERATED: rows come from settings_def_audio_skew.h in order. */
#include "../settings/settings_def_audio_skew.h"
      #ifdef RARCH_MOBILE
      #ifdef HAVE_MICROPHONE
      SDESC_UINT_ROW(microphone_block_frames, MICROPHONE_BLOCK_FRAMES,
         0, SD_FLAG_ADVANCED, 0, 0,
         0, 0, 0, 0, SDX_OK_NULL, NULL),
#endif
#endif
};

static const setting_desc_t audio_dev_desc[] = {
/* GENERATED: rows come from settings_def_audio_device.h in order. */
#include "../settings/settings_def_audio_device.h"
};

static const setting_desc_t audio_dsp_desc[] = {
/* GENERATED: rows come from settings_def_audio_dsp_path.h in order. */
#include "../settings/settings_def_audio_dsp_path.h"
};

static const setting_desc_t nfc_tag_desc[] = {
/* GENERATED: rows come from settings_def_nfc_tag_path.h in order. */
#include "../settings/settings_def_nfc_tag_path.h"
};

#ifdef HAVE_WASAPI
static const setting_desc_t audio_wasapi_desc[] = {
/* GENERATED: rows come from settings_def_audio_wasapi.h in order. */
#include "../settings/settings_def_audio_wasapi.h"
};
#endif

#ifdef HAVE_ASIO
static const setting_desc_t audio_asio_desc[] = {
/* GENERATED: rows come from settings_def_audio_asio_action.h in order. */
#include "../settings/settings_def_audio_asio_action.h"
};
#endif

#ifdef HAVE_MICROPHONE
#ifdef HAVE_MICROPHONE
static const setting_desc_t microphone_lat_desc[] = {
/* GENERATED: rows come from settings/settings_def_microphone_latency.h in order. */
#include "../settings/settings_def_microphone_latency.h"
};
#endif

static const setting_desc_t mic_enable_desc[] = {
/* GENERATED: rows come from settings_def_microphone.h in order. */
#include "../settings/settings_def_microphone.h"
};
#endif

#ifdef HAVE_MICROPHONE
#ifdef RARCH_MOBILE
static const setting_desc_t mic_block_desc[] = {
/* GENERATED: rows come from settings_def_microphone_block.h in order. */
#include "../settings/settings_def_microphone_block.h"
};
#endif
#endif

#ifdef HAVE_MICROPHONE
static const setting_desc_t mic_misc_desc[] = {
/* GENERATED: rows come from settings_def_microphone_general.h in order. */
#include "../settings/settings_def_microphone_general.h"
};
#endif

#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
static const setting_desc_t mic_wasapi_desc[] = {
/* GENERATED: rows come from settings_def_mic_wasapi.h in order. */
#include "../settings/settings_def_mic_wasapi.h"
};
#endif
#endif

static const setting_desc_t inp_desc_0[] = {
/* GENERATED: rows come from settings_def_input_general.h in order. */
#include "../settings/settings_def_input_general.h"
};

#ifdef GEKKO
static const setting_desc_t inp_desc_1[] = {
/* GENERATED: rows come from settings_def_input_mouse_scale.h in order. */
#include "../settings/settings_def_input_mouse_scale.h"
};
#endif

static const setting_desc_t inp_desc_2[] = {
/* GENERATED: rows come from settings_def_input_touch_scale.h in order. */
#include "../settings/settings_def_input_touch_scale.h"
};

#ifdef UDEV_TOUCH_SUPPORT
static const setting_desc_t inp_desc_3[] = {
/* GENERATED: rows come from settings_def_input_vmouse.h in order. */
#include "../settings/settings_def_input_vmouse.h"
};
#endif

#ifdef VITA
static const setting_desc_t inp_desc_4[] = {
/* GENERATED: rows come from settings_def_input_backtouch.h in order. */
#include "../settings/settings_def_input_backtouch.h"
};
#endif

#if TARGET_OS_IPHONE
static const setting_desc_t inp_desc_5[] = {
/* GENERATED: rows come from settings_def_input_bind_timeouts.h in order. */
#include "../settings/settings_def_input_bind_timeouts.h"
};
#endif

static const setting_desc_t inp_desc_6[] = {
/* GENERATED: rows come from settings_def_input_haptics.h in order. */
#include "../settings/settings_def_input_haptics.h"
};

#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
static const setting_desc_t inp_desc_7[] = {
/* GENERATED: rows come from settings_def_input_nowinkey.h in order. */
#include "../settings/settings_def_input_nowinkey.h"
};
#endif

static const setting_desc_t inp_desc_8[] = {
/* GENERATED: rows come from settings_def_input_auto_mouse_grab.h in order. */
#include "../settings/settings_def_input_auto_mouse_grab.h"
};

#ifdef ANDROID
static const setting_desc_t inp_desc_9[] = {
/* GENERATED: rows come from settings_def_input_android_workaround.h in order. */
#include "../settings/settings_def_input_android_workaround.h"
};
#endif

static const setting_desc_t inp_desc_10[] = {
/* GENERATED: rows come from settings_def_input_turbo.h in order. */
#include "../settings/settings_def_input_turbo.h"
};

static const setting_desc_t inp_desc_11[] = {
/* GENERATED: rows come from settings_def_analog_deadzone.h in order. */
#include "../settings/settings_def_analog_deadzone.h"
};

static const setting_desc_t inp_desc_12[] = {
/* GENERATED: rows come from settings_def_input_sensors_extra.h in order. */
#include "../settings/settings_def_input_sensors_extra.h"
};

static const setting_desc_t inp_desc_13[] = {
/* GENERATED: rows come from settings_def_input_actions.h in order. */
#include "../settings/settings_def_input_actions.h"
};

static const setting_desc_t input_turbo_fi_desc_0[] = {
/* GENERATED: rows come from settings_def_input_turbo_fire.h in order. */
#include "../settings/settings_def_input_turbo_fire.h"
};

static const setting_desc_t recording_desc_0[] = {
/* GENERATED: rows come from settings_def_record_quality.h in order. */
#include "../settings/settings_def_record_quality.h"
};

static const setting_desc_t recording2_desc_0[] = {
/* GENERATED: rows come from settings_def_recording_paths.h in order. */
#include "../settings/settings_def_recording_paths.h"
};

static const setting_desc_t recording_desc_1[] = {
/* GENERATED: rows come from settings_def_stream_quality.h in order. */
#include "../settings/settings_def_stream_quality.h"
};

static const setting_desc_t recording2_desc_1[] = {
/* GENERATED: rows come from settings_def_streaming_paths.h in order. */
#include "../settings/settings_def_streaming_paths.h"
};

static const setting_desc_t recording_desc_2[] = {
/* GENERATED: rows come from settings_def_record_threads.h in order. */
#include "../settings/settings_def_record_threads.h"
};

static const setting_desc_t recording_desc_3[] = {
/* GENERATED: rows come from settings_def_recording_video.h in order. */
#include "../settings/settings_def_recording_video.h"
};

#ifdef HAVE_RUNAHEAD
static const setting_desc_t runahead_frames_desc[] = {
/* GENERATED: rows come from settings/settings_def_run_ahead_frames.h in order. */
#include "../settings/settings_def_run_ahead_frames.h"
};
#endif

static const setting_desc_t frame_throttli_desc_0[] = {
/* GENERATED: rows come from settings_def_frame_throttle_general.h in order. */
#include "../settings/settings_def_frame_throttle_general.h"
};

static const setting_desc_t menu_frame_rate_desc[] = {
/* GENERATED: rows come from settings_def_menu_frame_rate.h in order. */
#include "../settings/settings_def_menu_frame_rate.h"
};

static const setting_desc_t frame_throttli_desc_1[] = {
/* GENERATED: rows come from settings_def_frame_throttle_fastforward.h in order. */
#include "../settings/settings_def_frame_throttle_fastforward.h"
};

#ifdef HAVE_RUNAHEAD
static const setting_desc_t frame_throttli_desc_2[] = {
/* GENERATED: rows come from settings_def_runahead_warnings.h in order. */
#include "../settings/settings_def_runahead_warnings.h"
};
#endif

#ifdef ANDROID
static const setting_desc_t frame_throttli_desc_3[] = {
/* GENERATED: rows come from settings_def_frame_throttle_slowmotion.h in order. */
#include "../settings/settings_def_frame_throttle_slowmotion.h"
};
#endif

#ifdef HAVE_GFX_WIDGETS
static const setting_desc_t osn_desc_0[] = {
/* GENERATED: rows come from settings_def_notification_enable.h in order. */
#include "../settings/settings_def_notification_enable.h"
};
#endif

#ifdef HAVE_GFX_WIDGETS
#if (defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
static const setting_desc_t osn_desc_1[] = {
/* GENERATED: rows come from settings_def_widget_scale.h in order. */
#include "../settings/settings_def_widget_scale.h"
};
#endif
#endif

#ifdef HAVE_GFX_WIDGETS
#if !((defined(RARCH_CONSOLE) || defined(RARCH_MOBILE)))
static const setting_desc_t widget_fs_desc[] = {
/* GENERATED: rows come from settings_def_widget_scale_fullscreen.h in order. */
#include "../settings/settings_def_widget_scale_fullscreen.h"
};
#endif
#endif

#ifdef HAVE_GFX_WIDGETS
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
static const setting_desc_t osn_desc_2[] = {
/* GENERATED: rows come from settings_def_widget_scale_windowed.h in order. */
#include "../settings/settings_def_widget_scale_windowed.h"
};
#endif
#endif

static const setting_desc_t osn_desc_3[] = {
/* GENERATED: rows come from settings_def_notification_widgets.h in order. */
#include "../settings/settings_def_notification_widgets.h"
};

static const setting_desc_t onscreen_not2_desc_0[] = {
/* GENERATED: rows come from settings_def_notification_font_path.h in order. */
#include "../settings/settings_def_notification_font_path.h"
};

static const setting_desc_t osn_desc_4[] = {
/* GENERATED: rows come from settings_def_notification_positions.h in order. */
#include "../settings/settings_def_notification_positions.h"
};

static const setting_desc_t osn_desc_5[] = {
/* GENERATED: rows come from settings_def_notification_views.h in order. */
#include "../settings/settings_def_notification_views.h"
};

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_enable.h in order. */
#include "../settings/settings_def_overlay_enable.h"
};

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_autoload_desc[] = {
/* GENERATED: rows come from settings/settings_def_overlay_autoload.h in order. */
#include "../settings/settings_def_overlay_autoload.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_display_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_display.h in order. */
#include "../settings/settings_def_overlay_display.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_eightway_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_eightway.h in order. */
#include "../settings/settings_def_overlay_eightway.h"
};
#endif
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_desc_1[] = {
/* GENERATED: rows come from settings_def_overlay_auto_scale.h in order. */
#include "../settings/settings_def_overlay_auto_scale.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t overlay2_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_preset_path.h in order. */
#include "../settings/settings_def_overlay_preset_path.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_desc_2[] = {
/* GENERATED: rows come from settings_def_overlay_opacity.h in order. */
#include "../settings/settings_def_overlay_opacity.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t ovl_desc_3[] = {
/* GENERATED: rows come from settings_def_overlay_appearance.h in order. */
#include "../settings/settings_def_overlay_appearance.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t overlay_lightg_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_lightgun.h in order. */
#include "../settings/settings_def_overlay_lightgun.h"
};
#endif

#ifdef HAVE_OVERLAY
static const setting_desc_t overlay_mouse_desc_0[] = {
/* GENERATED: rows come from settings_def_overlay_mouse.h in order. */
#include "../settings/settings_def_overlay_mouse.h"
};
#endif

static const setting_desc_t menu2_desc_0[] = {
/* GENERATED: rows come from settings_def_menu_wallpaper_path.h in order. */
#include "../settings/settings_def_menu_wallpaper_path.h"
};

static const setting_desc_t menu_desc_0[] = {
/* GENERATED: rows come from settings_def_wallpaper_opacity.h in order. */
#include "../settings/settings_def_wallpaper_opacity.h"
};

static const setting_desc_t menu_desc_1[] = {
/* GENERATED: rows come from settings_def_menu_framebuffer_opacity.h in order. */
#include "../settings/settings_def_menu_framebuffer_opacity.h"
};

static const setting_desc_t menu_desc_2[] = {
/* GENERATED: rows come from settings_def_menu_wallpaper.h in order. */
#include "../settings/settings_def_menu_wallpaper.h"
};

static const setting_desc_t menu_desc_3[] = {
/* GENERATED: rows come from settings_def_menu_appearance.h in order. */
#include "../settings/settings_def_menu_appearance.h"
};

#if (defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)) && !defined(_3DS)
static const setting_desc_t menu_desc_4[] = {
/* GENERATED: rows come from settings_def_menu_header_footer.h in order. */
#include "../settings/settings_def_menu_header_footer.h"
};
#endif

static const setting_desc_t menu_desc_5[] = {
/* GENERATED: rows come from settings_def_menu_visibility.h in order. */
#include "../settings/settings_def_menu_visibility.h"
};

static const setting_desc_t menu_desc_6[] = {
/* GENERATED: rows come from settings_def_menu_rgui_layout.h in order. */
#include "../settings/settings_def_menu_rgui_layout.h"
};

static const setting_desc_t menu_desc_7[] = {
/* GENERATED: rows come from settings_def_menu_scroll.h in order. */
#include "../settings/settings_def_menu_scroll.h"
};

#ifdef HAVE_PIX16
static const setting_desc_t menu_pix16_desc[] = {
/* GENERATED: rows come from settings_def_pix16.h in order. */
#include "../settings/settings_def_pix16.h"
};
#endif

#if !defined(DINGUX)
static const setting_desc_t menu_desc_8[] = {
/* GENERATED: rows come from settings_def_rgui_aspect.h in order. */
#include "../settings/settings_def_rgui_aspect.h"
};
#endif

static const setting_desc_t menu_desc_9[] = {
/* GENERATED: rows come from settings_def_rgui_color_theme.h in order. */
#include "../settings/settings_def_rgui_color_theme.h"
};

static const setting_desc_t menu2_desc_1[] = {
/* GENERATED: rows come from settings_def_rgui_theme_path.h in order. */
#include "../settings/settings_def_rgui_theme_path.h"
};

static const setting_desc_t menu_desc_10[] = {
/* GENERATED: rows come from settings_def_menu_rgui_transparency.h in order. */
#include "../settings/settings_def_menu_rgui_transparency.h"
};

static const setting_desc_t menu_desc_11[] = {
/* GENERATED: rows come from settings_def_menu_landscape.h in order. */
#include "../settings/settings_def_menu_landscape.h"
};

#if defined(HAVE_XMB) || defined (HAVE_OZONE)
static const setting_desc_t menu_desc_12[] = {
/* GENERATED: rows come from settings_def_menu_horizontal_animation.h in order. */
#include "../settings/settings_def_menu_horizontal_animation.h"
};
#endif

#if defined(HAVE_XMB) || defined (HAVE_OZONE)
static const setting_desc_t menu_desc_13[] = {
/* GENERATED: rows come from settings_def_xmb_animations.h in order. */
#include "../settings/settings_def_xmb_animations.h"
};
#endif

static const setting_desc_t menu_desc_14[] = {
/* GENERATED: rows come from settings_def_menu_startup.h in order. */
#include "../settings/settings_def_menu_startup.h"
};

static const setting_desc_t menu_desc_15[] = {
/* GENERATED: rows come from settings_def_menu_wraparound.h in order. */
#include "../settings/settings_def_menu_wraparound.h"
};

static const setting_desc_t menu_desc_16[] = {
/* GENERATED: rows come from settings_def_menu_savestate_resume.h in order. */
#include "../settings/settings_def_menu_savestate_resume.h"
};

static const setting_desc_t menu2_desc_2[] = {
/* GENERATED: rows come from settings_def_kiosk_password.h in order. */
#include "../settings/settings_def_kiosk_password.h"
};

#ifdef HAVE_THREADS
static const setting_desc_t menu_desc_17[] = {
/* GENERATED: rows come from settings_def_menu_threaded_data.h in order. */
#include "../settings/settings_def_menu_threaded_data.h"
};
#endif

static const setting_desc_t menu_desc_18[] = {
/* GENERATED: rows come from settings_def_rgui_particle_effect.h in order. */
#include "../settings/settings_def_rgui_particle_effect.h"
};

#ifdef HAVE_XMB
static const setting_desc_t menu_desc_19[] = {
/* GENERATED: rows come from settings_def_menu_entry_display.h in order. */
#include "../settings/settings_def_menu_entry_display.h"
};
#endif

#ifdef HAVE_XMB
static const setting_desc_t menu2_desc_3[] = {
/* GENERATED: rows come from settings_def_xmb_font_path.h in order. */
#include "../settings/settings_def_xmb_font_path.h"
};
#endif

#ifdef HAVE_XMB
static const setting_desc_t menu_desc_20[] = {
/* GENERATED: rows come from settings_def_rgui_appearance.h in order. */
#include "../settings/settings_def_rgui_appearance.h"
};
#endif

#ifdef HAVE_XMB
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#ifdef HAVE_SHADERPIPELINE
static const setting_desc_t menu_desc_21[] = {
/* GENERATED: rows come from settings_def_xmb_shader_pipeline.h in order. */
#include "../settings/settings_def_xmb_shader_pipeline.h"
};
#endif
#endif
#endif

#ifdef HAVE_XMB
static const setting_desc_t menu_desc_22[] = {
/* GENERATED: rows come from settings_def_xmb_color_theme.h in order. */
#include "../settings/settings_def_xmb_color_theme.h"
};
#endif

static const setting_desc_t menu_desc_23[] = {
/* GENERATED: rows come from settings_def_menu_ex_pilot.h in order. */
#include "../settings/settings_def_menu_ex_pilot.h"
};

static const setting_desc_t menu_desc_24[] = {
/* GENERATED: rows come from settings_def_menu_main_views.h in order. */
#include "../settings/settings_def_menu_main_views.h"
};

#ifdef HAVE_LAKKA
static const setting_desc_t menu_quit_lakka_desc[] = {
/* GENERATED: rows come from settings_def_menu_show_restart.h in order. */
#include "../settings/settings_def_menu_show_restart.h"
};
#endif

#if !defined(HAVE_LAKKA) && !TARGET_OS_IPHONE
static const setting_desc_t menu_desc_25[] = {
/* GENERATED: rows come from settings_def_quit_visibility.h in order. */
#include "../settings/settings_def_quit_visibility.h"
};
#endif

#if defined(HAVE_LAKKA) || defined(HAVE_ODROIDGO2)
static const setting_desc_t menu_desc_26[] = {
/* GENERATED: rows come from settings_def_menu_power_views.h in order. */
#include "../settings/settings_def_menu_power_views.h"
};
#endif

#if !(defined(HAVE_LAKKA) || defined(HAVE_ODROIDGO2))
#if !TARGET_OS_IPHONE
static const setting_desc_t menu_desc_27[] = {
/* GENERATED: rows come from settings_def_menu_restart_view.h in order. */
#include "../settings/settings_def_menu_restart_view.h"
};
#endif
#endif

static const setting_desc_t menu_desc_28[] = {
/* GENERATED: rows come from settings_def_menu_content_settings_view.h in order. */
#include "../settings/settings_def_menu_content_settings_view.h"
};

static const setting_desc_t menu2_desc_4[] = {
/* GENERATED: rows come from settings_def_settings_password.h in order. */
#include "../settings/settings_def_settings_password.h"
};

static const setting_desc_t menu_desc_29[] = {
/* GENERATED: rows come from settings_def_ozone_appearance.h in order. */
#include "../settings/settings_def_ozone_appearance.h"
};

#ifdef HAVE_MATERIALUI
static const setting_desc_t menu_desc_30[] = {
/* GENERATED: rows come from settings_def_ozone_extras.h in order. */
#include "../settings/settings_def_ozone_extras.h"
};
#endif

#ifdef HAVE_OZONE
static const setting_desc_t menu_desc_31[] = {
/* GENERATED: rows come from settings_def_ozone_sidebar.h in order. */
#include "../settings/settings_def_ozone_sidebar.h"
};
#endif

#ifdef HAVE_OZONE
static const setting_desc_t menu2_desc_5[] = {
/* GENERATED: rows come from settings_def_ozone_font_path.h in order. */
#include "../settings/settings_def_ozone_font_path.h"
};
#endif

#ifdef HAVE_OZONE
static const setting_desc_t menu_desc_32[] = {
/* GENERATED: rows come from settings_def_ozone_typography.h in order. */
#include "../settings/settings_def_ozone_typography.h"
};
#endif

static const setting_desc_t menu_desc_33[] = {
/* GENERATED: rows come from settings_def_menu_start_screen.h in order. */
#include "../settings/settings_def_menu_start_screen.h"
};

static const setting_desc_t menu_desc_34[] = {
/* GENERATED: rows come from settings_def_menu_rgui_thumbnails.h in order. */
#include "../settings/settings_def_menu_rgui_thumbnails.h"
};

static const setting_desc_t menu_desc_35[] = {
/* GENERATED: rows come from settings_def_menu_thumbnail_background.h in order. */
#include "../settings/settings_def_menu_thumbnail_background.h"
};

static const setting_desc_t menu_desc_36[] = {
/* GENERATED: rows come from settings_def_menu_thumbnails.h in order. */
#include "../settings/settings_def_menu_thumbnails.h"
};

static const setting_desc_t menu_desc_37[] = {
/* GENERATED: rows come from settings_def_thumbnail_upscale.h in order. */
#include "../settings/settings_def_thumbnail_upscale.h"
};

static const setting_desc_t menu_desc_38[] = {
/* GENERATED: rows come from settings_def_rgui_thumbnail_downscale.h in order. */
#include "../settings/settings_def_rgui_thumbnail_downscale.h"
};

static const setting_desc_t menu_desc_39[] = {
/* GENERATED: rows come from settings_def_menu_privacy.h in order. */
#include "../settings/settings_def_menu_privacy.h"
};

static const setting_desc_t menu_desc_40[] = {
/* GENERATED: rows come from settings_def_menu_show_full_paths.h in order. */
#include "../settings/settings_def_menu_show_full_paths.h"
};

static const setting_desc_t menu_file_brow_desc_0[] = {
/* GENERATED: rows come from settings_def_menu_filebrowser.h in order. */
#include "../settings/settings_def_menu_filebrowser.h"
};

static const setting_desc_t multimedia_desc_0[] = {
/* GENERATED: rows come from settings_def_multimedia.h in order. */
#include "../settings/settings_def_multimedia.h"
};

#ifdef ANDROID
static const setting_desc_t power_manageme_desc_0_s0[] = {
/* GENERATED: rows come from settings_def_sustained_performance.h in order. */
#include "../settings/settings_def_sustained_performance.h"
};
#endif

#ifdef HAVE_LAKKA
static const setting_desc_t power_manageme_desc_0_s1[] = {
/* GENERATED: rows come from settings_def_power_action.h in order. */
#include "../settings/settings_def_power_action.h"
};
#endif

#ifndef HAVE_LAKKA
static const setting_desc_t power_manageme_desc_1[] = {
/* GENERATED: rows come from settings_def_gamemode.h in order. */
#include "../settings/settings_def_gamemode.h"
};
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
static const setting_desc_t power_manageme_desc_2[] = {
/* GENERATED: rows come from settings_def_power_plan.h in order. */
#include "../settings/settings_def_power_plan.h"
};
#endif

static const setting_desc_t wifi_managemen_desc_0[] = {
/* GENERATED: rows come from settings_def_wifi.h in order. */
#include "../settings/settings_def_wifi.h"
};

static const setting_desc_t accessibility_desc_0[] = {
/* GENERATED: rows come from settings_def_accessibility.h in order. */
#include "../settings/settings_def_accessibility.h"
};

#ifdef HAVE_TRANSLATE
static const setting_desc_t ai_service_desc_0[] = {
/* GENERATED: rows come from settings_def_ai_service.h in order. */
#include "../settings/settings_def_ai_service.h"
};
#endif

#ifdef HAVE_TRANSLATE
static const setting_desc_t ai_service_desc_1[] = {
/* GENERATED: rows come from settings_def_ai_service_options.h in order. */
#include "../settings/settings_def_ai_service_options.h"
};
#endif

static const setting_desc_t menu_scroll_fast_desc[] = {
/* GENERATED: rows come from settings/settings_def_menu_scroll_fast.h in order. */
#include "../settings/settings_def_menu_scroll_fast.h"
};

static const setting_desc_t ui_desc_0[] = {
/* GENERATED: rows come from settings_def_ui_focus.h in order. */
#include "../settings/settings_def_ui_focus.h"
};

#ifdef _3DS
static const setting_desc_t ui_desc_2[] = {
/* GENERATED: rows come from settings_def_3ds_bottom_lcd.h in order. */
#include "../settings/settings_def_3ds_bottom_lcd.h"
};
#endif

#ifdef _3DS
static const setting_desc_t ui_desc_3[] = {
/* GENERATED: rows come from settings_def_ui_appearance.h in order. */
#include "../settings/settings_def_ui_appearance.h"
};
#endif

#ifdef HAVE_NETWORKING
static const setting_desc_t ui_desc_4[] = {
/* GENERATED: rows come from settings_def_menu_online_updater_view.h in order. */
#include "../settings/settings_def_menu_online_updater_view.h"
};
#endif

#ifdef HAVE_NETWORKING
#if !defined(HAVE_LAKKA)
static const setting_desc_t ui_desc_5[] = {
/* GENERATED: rows come from settings_def_menu_core_updater_view.h in order. */
#include "../settings/settings_def_menu_core_updater_view.h"
};
#endif
#endif

#ifdef HAVE_MIST
static const setting_desc_t ui_desc_6[] = {
/* GENERATED: rows come from settings_def_menu_steam.h in order. */
#include "../settings/settings_def_menu_steam.h"
};
#endif

static const setting_desc_t ui_desc_7[] = {
/* GENERATED: rows come from settings_def_menu_settings_views.h in order. */
#include "../settings/settings_def_menu_settings_views.h"
};

#ifdef HAVE_MIST
static const setting_desc_t ui_desc_8[] = {
/* GENERATED: rows come from settings_def_settings_show_steam.h in order. */
#include "../settings/settings_def_settings_show_steam.h"
};
#endif

#ifdef HAVE_SMBCLIENT
static const setting_desc_t ui_desc_9[] = {
/* GENERATED: rows come from settings_def_settings_show_smb.h in order. */
#include "../settings/settings_def_settings_show_smb.h"
};
#endif

static const setting_desc_t ui_desc_10[] = {
/* GENERATED: rows come from settings_def_menu_quick_views.h in order. */
#include "../settings/settings_def_menu_quick_views.h"
};

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static const setting_desc_t ui_desc_11[] = {
/* GENERATED: rows come from settings_def_quick_menu_shaders_view.h in order. */
#include "../settings/settings_def_quick_menu_shaders_view.h"
};
#endif

static const setting_desc_t ui_desc_12[] = {
/* GENERATED: rows come from settings_def_menu_desktop.h in order. */
#include "../settings/settings_def_menu_desktop.h"
};

static const setting_desc_t ui_desc_13[] = {
/* GENERATED: rows come from settings_def_desktop_menu.h in order. */
#include "../settings/settings_def_desktop_menu.h"
};

static const setting_desc_t pl_desc_0[] = {
/* GENERATED: rows come from settings_def_playlist_sorting.h in order. */
#include "../settings/settings_def_playlist_sorting.h"
};

static const setting_desc_t pl_desc_1[] = {
/* GENERATED: rows come from settings_def_playlist_management.h in order. */
#include "../settings/settings_def_playlist_management.h"
};

#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(RETROARCH_VALIDATION_DUMPS)
static const setting_desc_t pl_desc_2[] = {
/* GENERATED: rows come from settings_def_playlist_history.h in order. */
#include "../settings/settings_def_playlist_history.h"
};
#endif

static const setting_desc_t pl_desc_3[] = {
/* GENERATED: rows come from settings_def_playlist_display.h in order. */
#include "../settings/settings_def_playlist_display.h"
};

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
static const setting_desc_t pl_desc_4[] = {
/* GENERATED: rows come from settings_def_playlist_flags.h in order. */
#include "../settings/settings_def_playlist_flags.h"
};
#endif

#ifdef HAVE_CHEEVOS
static const setting_desc_t cheevos_desc_0[] = {
/* GENERATED: rows come from settings_def_cheevos.h in order. */
#include "../settings/settings_def_cheevos.h"
};
#endif

#ifdef HAVE_CHEEVOS
static const setting_desc_t chv_desc_0[] = {
/* GENERATED: rows come from settings_def_cheevos_general.h in order. */
#include "../settings/settings_def_cheevos_general.h"
};
#endif

#ifdef HAVE_CHEEVOS
static const setting_desc_t chv_desc_1[] = {
/* GENERATED: rows come from settings_def_cheevos_visibility.h in order. */
#include "../settings/settings_def_cheevos_visibility.h"
};
#endif

#ifdef HAVE_NETWORKING
static const setting_desc_t core_updater_desc_0[] = {
/* GENERATED: rows come from settings_def_updater_extract.h in order. */
#include "../settings/settings_def_updater_extract.h"
};
#endif

#ifdef HAVE_NETWORKING
#ifdef HAVE_UPDATE_CORES
static const setting_desc_t core_updater_desc_1[] = {
/* GENERATED: rows come from settings_def_updater_experimental.h in order. */
#include "../settings/settings_def_updater_experimental.h"
};
#endif
#endif

#ifdef HAVE_NETWORKING
#ifdef HAVE_UPDATE_CORES
static const setting_desc_t core_updater_desc_2[] = {
/* GENERATED: rows come from settings_def_updater_backup.h in order. */
#include "../settings/settings_def_updater_backup.h"
};
#endif
#endif

#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
static const setting_desc_t np_desc_0[] = {
/* GENERATED: rows come from settings_def_netplay_action.h in order. */
#include "../settings/settings_def_netplay_action.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t np_desc_1[] = {
/* GENERATED: rows come from settings_def_netplay_visibility.h in order. */
#include "../settings/settings_def_netplay_visibility.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t netplay2_desc_0[] = {
/* GENERATED: rows come from settings_def_netplay_server.h in order. */
#include "../settings/settings_def_netplay_server.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t np_desc_2[] = {
/* GENERATED: rows come from settings_def_netplay_ports.h in order. */
#include "../settings/settings_def_netplay_ports.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t netplay2_desc_1[] = {
/* GENERATED: rows come from settings_def_netplay_passwords.h in order. */
#include "../settings/settings_def_netplay_passwords.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t np_desc_3[] = {
/* GENERATED: rows come from settings_def_netplay_advanced.h in order. */
#include "../settings/settings_def_netplay_advanced.h"
};
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t np_desc_4[] = {
/* GENERATED: rows come from settings_def_netplay_sync.h in order. */
#include "../settings/settings_def_netplay_sync.h"
};
#endif

#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
static const setting_desc_t np_desc_5[] = {
/* GENERATED: rows come from settings_def_netplay_nat.h in order. */
#include "../settings/settings_def_netplay_nat.h"
};
#endif
#endif

#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
static const setting_desc_t np_desc_6[] = {
/* GENERATED: rows come from settings_def_netplay_stateless.h in order. */
#include "../settings/settings_def_netplay_stateless.h"
};
#endif
#endif

#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
static const setting_desc_t np_desc_7[] = {
/* GENERATED: rows come from settings_def_network_stdin_cmd.h in order. */
#include "../settings/settings_def_network_stdin_cmd.h"
};
#endif
#endif

#if defined(HAVE_NETWORKING)
static const setting_desc_t np_desc_8[] = {
/* GENERATED: rows come from settings_def_network_ondemand_thumbnails.h in order. */
#include "../settings/settings_def_network_ondemand_thumbnails.h"
};
#endif

#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
static void menu_input_st_string_cb_keychain_passphrase(void *userdata,
      const char *str)
{
   /* Enter only: a cancelled dialog does not call back. An empty
    * entry removes the passphrase (or does nothing while locked). */
   task_push_keychain_passphrase(str ? str : "");
   menu_input_dialog_end();
}

static int setting_action_keychain_passphrase(
      rarch_setting_t *setting, size_t idx, bool wraparound)
{
   menu_input_ctx_line_t line = {0};
   line.label         = msg_hash_to_str(keychain_is_locked()
         ? MSG_INPUT_KEYCHAIN_PASSPHRASE : MSG_INPUT_KEYCHAIN_PASSPHRASE_NEW);
   line.label_setting = setting ? setting->name : NULL;
   line.type          = 0;
   line.idx           = 0;
   line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_PASSWORD;
   line.cb            = menu_input_st_string_cb_keychain_passphrase;
   if (!menu_input_dialog_start(&line))
      return -1;
   return 0;
}
#endif

static const setting_desc_t user_desc_0[] = {
/* GENERATED: rows come from settings_def_user_language_action.h in order. */
#include "../settings/settings_def_user_language_action.h"
};

static const setting_desc_t user2_desc_0[] = {
/* GENERATED: rows come from settings_def_user_identity.h in order. */
#include "../settings/settings_def_user_identity.h"
};

#ifdef HAVE_GAME_AI
static const setting_desc_t user_desc_1[] = {
/* GENERATED: rows come from settings_def_game_ai.h in order. */
#include "../settings/settings_def_game_ai.h"
};
#endif

#ifdef HAVE_CHEEVOS
static const setting_desc_t user_accounts_desc_0_s0[] = {
/* GENERATED: rows come from settings_def_accounts_cheevos.h in order. */
#include "../settings/settings_def_accounts_cheevos.h"
};
#endif

#ifdef HAVE_NETWORKING
#if !TARGET_OS_IPHONE
static const setting_desc_t user_accounts_desc_0_s1[] = {
/* GENERATED: rows come from settings_def_accounts_streaming.h in order. */
#include "../settings/settings_def_accounts_streaming.h"
};
#endif
#endif

#ifdef HAVE_CHEEVOS
static const setting_desc_t cheevos_acct_desc[] = {
/* GENERATED: rows come from settings_def_cheevos_account.h in order. */
#include "../settings/settings_def_cheevos_account.h"
};
#endif

static const setting_desc_t dir_desc_0[] = {
/* GENERATED: rows come from settings_def_dir_core.h in order. */
#include "../settings/settings_def_dir_core.h"
};

static const setting_desc_t dir_desc_1[] = {
/* GENERATED: rows come from settings_def_dir_user.h in order. */
#include "../settings/settings_def_dir_user.h"
};

static const setting_desc_t dir_desc_2[] = {
/* GENERATED: rows come from settings_def_dir_cache_log.h in order. */
#include "../settings/settings_def_dir_cache_log.h"
};

static size_t setting_get_string_representation_camera_pip_corner(
      rarch_setting_t *setting, char *s, size_t len)
{
   enum msg_hash_enums label = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_BOTTOMRIGHT;
   if (!setting)
      return 0;
   switch (*setting->value.target.unsigned_integer)
   {
      case CAMERA_PIP_TOP_LEFT:
         label = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_TOPLEFT;
         break;
      case CAMERA_PIP_TOP_RIGHT:
         label = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_TOPRIGHT;
         break;
      case CAMERA_PIP_BOTTOM_LEFT:
         label = MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR_BOTTOMLEFT;
         break;
      default:
         break;
   }
   return setting_copy_message( label, s, len);
}

static const setting_desc_t privacy_desc_0[] = {
/* GENERATED: rows come from settings_def_privacy_camera.h in order. */
#include "../settings/settings_def_privacy_camera.h"
};

#ifdef HAVE_DISCORD
static const setting_desc_t privacy_desc_1[] = {
/* GENERATED: rows come from settings_def_privacy_discord.h in order. */
#include "../settings/settings_def_privacy_discord.h"
};
#endif

static const setting_desc_t privacy_desc_2[] = {
/* GENERATED: rows come from settings_def_privacy_location.h in order. */
#include "../settings/settings_def_privacy_location.h"
};

#ifdef HAVE_OVERLAY
static const setting_desc_t osk_overlay_desc_0[] = {
/* GENERATED: rows come from settings_def_osk_overlay.h in order. */
#include "../settings/settings_def_osk_overlay.h"
};
#endif

#if !defined(RARCH_CONSOLE)
static const setting_desc_t midi_devices_desc_0[] = {
/* GENERATED: rows come from settings_def_midi_devices.h in order. */
#include "../settings/settings_def_midi_devices.h"
};

static const setting_desc_t midi_desc_0[] = {
/* GENERATED: rows come from settings_def_midi_volume.h in order. */
#include "../settings/settings_def_midi_volume.h"
};
#endif

#ifdef HAVE_MIST
static const setting_desc_t steam_desc_0[] = {
/* GENERATED: rows come from settings_def_steam_presence.h in order. */
#include "../settings/settings_def_steam_presence.h"
};
#endif

#ifdef HAVE_SMBCLIENT
static const setting_desc_t smbclient_desc_0[] = {
/* GENERATED: rows come from settings_def_smb_client.h in order. */
#include "../settings/settings_def_smb_client.h"
};
#endif

#ifdef HAVE_SMBCLIENT
static const setting_desc_t smbclient_desc_1[] = {
/* GENERATED: rows come from settings_def_smb_client_auth.h in order. */
#include "../settings/settings_def_smb_client_auth.h"
#include "../settings/settings_def_rows_end.h"
};
#endif

/* --- Per-list build functions; the registry below replaces the old
 * monolithic switch. Adding a settings list means a build function
 * (or, for pure descriptor groups, only def-file rows) and one
 * registry entry. */

static void settings_append_ports(rarch_setting_t **list,
      rarch_setting_info_t *list_info, const char *parent_group,
      struct bind_label_block *block)
{
   setting_append_list_input_port_options(list, list_info,
         parent_group, false, block);
   setting_append_list_input_port_options(list, list_info,
         parent_group, true, block);
}

#ifndef RETROARCH_VALIDATION_DUMPS
static void settings_build_ports(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   struct bind_label_block block;
   (void)settings;
   setting_label_pool_init(&block, *list, list_info);
   settings_append_ports(list, list_info, parent_group, &block);
}
#endif

/* Keep the player label pool local to the list that owns its rows.
 * Main menu and port lookups need not allocate every player's binds. */
static void settings_build_players(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
#ifdef RETROARCH_VALIDATION_DUMPS
   struct bind_label_block block = { NULL, 0, 512 };
   struct player_bind_labels labels = { 0 };
   unsigned user;
   (void)settings;
   labels.start = list_info->index;
   for (user = 0; user < MAX_USERS; user++)
      setting_append_list_input_player_options(list, list_info,
            parent_group, user, &block, &labels);
   settings_append_ports(list, list_info, parent_group, &block);
#else
   struct bind_label_block block;
   unsigned player = list_info->instance;
   (void)settings;
   setting_label_pool_init(&block, *list, list_info);
   /* Index one layout with static key formats. Each materialized
    * player owns its names independently of list creation order. */
   setting_append_list_input_player_options(list, list_info, parent_group,
         player ? player - 1 : 0, player ? &block : NULL, NULL);
#endif
}

static void settings_build_main_menu(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info, MENU_ENUM_LABEL_MAIN_MENU_STR, parent_group);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_MAIN_MENU);
      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            {
               /* State Slot's range ends at the last slot Slot Size
                * allows, as its change handler keeps it */
               unsigned mm_row = list_info->index;
               unsigned mm_end;
               ADD_DESC(mm_desc_0);
               for (mm_end = list_info->index; mm_row < mm_end; mm_row++)
               {
                  if ((*list)[mm_row].enum_idx == MENU_ENUM_LABEL_STATE_SLOT)
                  {
                     (*list)[mm_row].aux.range.max = (float)
                        (SETTINGS_SAVESTATE_SLOT_SIZE(settings) - 1);
                     break;
                  }
               }
            }

#ifndef HAVE_DYNAMIC
      if (frontend_driver_has_fork())
#endif
      {
         /* Static: the list stores this pointer and reads it after this
             * frame is gone - a latent use-after-scope in the old switch. */
            static char ext_name[16];
         if (frontend_driver_get_core_extension(ext_name, sizeof(ext_name)))
         {
            /* Descriptor holdout: value target outside settings_t. */
            CONFIG_ACTION(
                  list, list_info,
                  MENU_ENUM_LABEL_CORE_LIST,
                  MENU_ENUM_LABEL_VALUE_CORE_LIST,
                  &group_info,
                  &subgroup_info,
                  parent_group);
            (*list)[list_info->index - 1].size                = (uint16_t)path_get_realsize(RARCH_PATH_CORE);
            (*list)[list_info->index - 1].value.target.string = path_get_ptr(RARCH_PATH_CORE);
            (*list)[list_info->index - 1].aux.values          = ext_name;
            MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, CMD_EVENT_LOAD_CORE);
            SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_BROWSER_ACTION);

            ADD_DESC(mm_desc_1);
         }
      }

            ADD_DESC(mm_desc_2);

      if (settings->bools.history_list_enable)
      {
            ADD_DESC(mm_desc_3);
      }

#ifdef HAVE_CDROM
      /* TODO/FIXME - add check seeing if CDROM is inserted into tray
       */
      if (cdrom_visit_available_drives(NULL, NULL))
      {
            ADD_DESC(mm_desc_4);
      }
#endif

#if defined(HAVE_XMB) || defined(HAVE_OZONE)
      if (     string_is_not_equal(settings->arrays.menu_driver, "xmb")
            && string_is_not_equal(settings->arrays.menu_driver, "ozone"))
#endif
      {
            ADD_DESC(mm_desc_5);
      }

            ADD_DESC(mm_desc_6);

#if !TARGET_OS_IPHONE && !defined(HAVE_LAKKA)
      if (frontend_driver_has_fork())
      {
            ADD_DESC(mm_desc_7);
      }
#endif

            ADD_DESC(mm_desc_8);
#if !TARGET_OS_IPHONE
      /* Apple rejects iOS apps that let you forcibly quit them. */
#ifdef HAVE_LAKKA
            ADD_DESC(quit_lakka_desc);
#else
            ADD_DESC(mm_desc_9);
#endif
#endif

            ADD_DESC(mm_desc_10);

#ifdef HAVE_PYROWAVE
      /* PyroWave's LAN settings live here and need no recorder */
            ADD_DESC(mm_desc_11);
#else
      if (string_is_not_equal(settings->arrays.record_driver, "null"))
      {
            ADD_DESC(mm_desc_11);
      }
#endif

            ADD_DESC(mm_desc_12);
#ifdef HAVE_LAKKA
      if (!list_info->deferred)
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ADVANCED);
#endif

#ifdef HAVE_BLUETOOTH
      if (string_is_not_equal(
               settings->arrays.bluetooth_driver, "null"))
      {
            ADD_DESC(mm_desc_13);
      }
#endif

#if defined(HAVE_LAKKA) || defined(HAVE_WIFI)
      if (string_is_not_equal(settings->arrays.wifi_driver, "null"))
      {
            ADD_DESC(mm_desc_14);
      }
#endif

            ADD_DESC(mm_desc_15);
      /* MIDI, its first row, with a MIDI driver; Camera and its
       * Preview, the rows after it, always */
      if (string_is_not_equal(settings->arrays.midi_driver, "null"))
         settings_list_add_desc(list, list_info, settings,
               mm_desc_16, 1, &group_info, &subgroup_info, parent_group);
      settings_list_add_desc(list, list_info, settings,
            mm_desc_16 + 1, (unsigned)ARRAY_SIZE(mm_desc_16) - 1,
            &group_info, &subgroup_info, parent_group);

#ifdef RETROARCH_VALIDATION_DUMPS
      /* Preserve the original hierarchy in the full validation list. */
      settings_build_players(settings, list, list_info, parent_group);
#endif
      GROUP_END();
   }
}

static void settings_build_drivers(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   static const struct driver_row
   {
      const char *(*get_default)(void);
      uint32_t offset;
      uint32_t len;
      msg_hash_id_t name;
      msg_hash_id_t value;
      enum driver_option_type options;
   } rows[] = {
#define DRIVER_ROW(field, label, driver, kind) \
      { config_get_default_##driver, \
        offsetof(settings_t, arrays.field), sizeof(((settings_t*)0)->arrays.field), \
        MENU_ENUM_LABEL_##label, MENU_ENUM_LABEL_VALUE_##label, kind }
      DRIVER_ROW(input_driver, INPUT_DRIVER, input, STRING_LIST_INPUT_DRIVERS),
      DRIVER_ROW(input_joypad_driver, JOYPAD_DRIVER, joypad, STRING_LIST_INPUT_JOYPAD_DRIVERS),
      DRIVER_ROW(video_driver, VIDEO_DRIVER, video, STRING_LIST_VIDEO_DRIVERS),
      DRIVER_ROW(audio_driver, AUDIO_DRIVER, audio, STRING_LIST_AUDIO_DRIVERS),
#ifdef HAVE_MICROPHONE
      DRIVER_ROW(microphone_driver, MICROPHONE_DRIVER, microphone, STRING_LIST_MICROPHONE_DRIVERS),
#endif
      DRIVER_ROW(audio_resampler, AUDIO_RESAMPLER_DRIVER, audio_resampler, STRING_LIST_AUDIO_RESAMPLER_DRIVERS),
#ifdef HAVE_MICROPHONE
      DRIVER_ROW(microphone_resampler, MICROPHONE_RESAMPLER_DRIVER, audio_resampler, STRING_LIST_AUDIO_RESAMPLER_DRIVERS),
#endif
      DRIVER_ROW(camera_driver, CAMERA_DRIVER, camera, STRING_LIST_CAMERA_DRIVERS),
#ifdef HAVE_BLUETOOTH
      DRIVER_ROW(bluetooth_driver, BLUETOOTH_DRIVER, bluetooth, STRING_LIST_BLUETOOTH_DRIVERS),
#endif
#ifdef HAVE_WIFI
      DRIVER_ROW(wifi_driver, WIFI_DRIVER, wifi, STRING_LIST_WIFI_DRIVERS),
#endif
      DRIVER_ROW(location_driver, LOCATION_DRIVER, location, STRING_LIST_LOCATION_DRIVERS),
      DRIVER_ROW(menu_driver, MENU_DRIVER, menu, STRING_LIST_MENU_DRIVERS),
      DRIVER_ROW(record_driver, RECORD_DRIVER, record, STRING_LIST_RECORD_DRIVERS),
      DRIVER_ROW(midi_driver, MIDI_DRIVER, midi, STRING_LIST_MIDI_DRIVERS),
#ifdef HAVE_COMPANION_WIMP
      DRIVER_ROW(ui_companion_driver, UI_COMPANION_DRIVER, ui_companion, STRING_LIST_UI_COMPANION_DRIVERS),
#endif
#undef DRIVER_ROW
   };
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   unsigned i;
   size_t options_used = 0;
   char *options_storage = list_info->label_bytes
         ? (char*)(*list + list_info->size) : NULL;
   group_info.name    = NULL;
   subgroup_info.name = NULL;

   START_GROUP(list, list_info, &group_info, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DRIVER_SETTINGS), parent_group);
   MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_DRIVER_SETTINGS);

   parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

   START_SUB_GROUP(list, list_info, "State", &group_info,
         &subgroup_info, parent_group);

   for (i = 0; i < ARRAY_SIZE(rows); i++)
   {
      const struct driver_row *row = &rows[i];
      const char *default_value    = row->get_default();
      const char *values = NULL;
      bool owned = false;
      size_t written = 0;
      if (!list_info->indexing)
      {
         if (options_storage && options_used < list_info->label_bytes)
            values = char_list_special_into(row->options,
                  options_storage + options_used,
                  list_info->label_bytes - options_used, &written);
         if (values)
            options_used += written;
         else
         {
            values = char_list_new_special(row->options, NULL);
            owned = true;
         }
      }

      CONFIG_STRING_OPTIONS_BORROWED(
            list, list_info,
            (char*)settings + row->offset,
            row->len,
            (enum msg_hash_enums)row->name,
            (enum msg_hash_enums)row->value,
            default_value,
            values,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      if (owned)
         SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, SD_FREE_FLAG_VALUES);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_IS_DRIVER);
      {
         rarch_setting_t *entry = &(*list)[list_info->index - 1];
         setting_actions_t actions = *entry->actions;
         actions.ok    = setting_action_ok_uint;
         actions.left  = setting_string_action_left_driver;
         actions.right = setting_string_action_right_driver;

         /* Refresh recording options on scroll and audio options on
          * any change, including selection from the dropdown. */
         if (row->name == MENU_ENUM_LABEL_RECORD_DRIVER)
         {
            actions.left  = setting_record_driver_action_left;
            actions.right = setting_record_driver_action_right;
         }
         if (row->name == MENU_ENUM_LABEL_AUDIO_DRIVER)
            actions.change = audio_driver_write_handler;
         entry->actions = settings_actions_intern(&actions);
      }
   }

#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
   ADD_DESC(shader_compiler_desc);
#endif

   GROUP_END();
}

/* These toggles all use the standard on/off labels and handlers.
 * Store offsets so the same rows work with each settings instance. */
struct bool_entry
{
   uint32_t offset;
   msg_hash_id_t name;
   msg_hash_id_t value;
   uint16_t flags;
};

#define BOOL_ENTRY(field, label, def, flags) \
   { offsetof(settings_t, bools.field), MENU_ENUM_LABEL_##label, \
     MENU_ENUM_LABEL_VALUE_##label, (flags) | ((def) ? SD_FLAG_DEFAULT_VALUE : 0) }

static void settings_add_bools(rarch_setting_t **list,
      rarch_setting_info_t *list_info, settings_t *settings,
      const struct bool_entry *rows, size_t count,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info, const char *parent_group)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      const struct bool_entry *row = &rows[i];
      CONFIG_BOOL(list, list_info,
            (bool*)((uint8_t*)settings + row->offset),
            (enum msg_hash_enums)row->name,
            (enum msg_hash_enums)row->value,
            (row->flags & SD_FLAG_DEFAULT_VALUE) != 0,
            MENU_ENUM_LABEL_VALUE_OFF, MENU_ENUM_LABEL_VALUE_ON,
            group_info, subgroup_info, parent_group,
            general_write_handler, general_read_handler, row->flags);
   }
}

static void settings_build_core(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         static const struct bool_entry bool_entries[] = {
            BOOL_ENTRY(video_shared_context, VIDEO_SHARED_CONTEXT,
                  DEFAULT_VIDEO_SHARED_CONTEXT, SD_FLAG_ADVANCED),
            BOOL_ENTRY(driver_switch_enable, DRIVER_SWITCH_ENABLE,
                  DEFAULT_DRIVER_SWITCH_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(load_dummy_on_core_shutdown, DUMMY_ON_CORE_SHUTDOWN,
                  DEFAULT_LOAD_DUMMY_ON_CORE_SHUTDOWN, SD_FLAG_ADVANCED),
            BOOL_ENTRY(set_supports_no_game_enable, CORE_SET_SUPPORTS_NO_CONTENT_ENABLE,
                  true, SD_FLAG_ADVANCED),
            BOOL_ENTRY(systemfiles_in_content_dir, SYSTEMFILES_IN_CONTENT_DIR_ENABLE,
                  DEFAULT_SYSTEMFILES_IN_CONTENT_DIR, SD_FLAG_ADVANCED),
            BOOL_ENTRY(video_allow_rotate, VIDEO_ALLOW_ROTATE,
                  DEFAULT_ALLOW_ROTATE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(core_option_category_enable, CORE_OPTION_CATEGORY_ENABLE,
                  DEFAULT_CORE_OPTION_CATEGORY_ENABLE, SD_FLAG_NONE),
#ifdef HAVE_CORE_INFO_CACHE
            BOOL_ENTRY(core_info_cache_enable, CORE_INFO_CACHE_ENABLE,
                  DEFAULT_CORE_INFO_CACHE_ENABLE, SD_FLAG_ADVANCED),
#endif
            BOOL_ENTRY(core_info_savestate_bypass, CORE_INFO_SAVESTATE_BYPASS,
                  DEFAULT_CORE_INFO_SAVESTATE_BYPASS, SD_FLAG_ADVANCED),
#ifndef HAVE_DYNAMIC
            BOOL_ENTRY(always_reload_core_on_run_content, ALWAYS_RELOAD_CORE_ON_RUN_CONTENT,
                  DEFAULT_ALWAYS_RELOAD_CORE_ON_RUN_CONTENT, SD_FLAG_ADVANCED),
#endif
            BOOL_ENTRY(core_firmware_notification_enable, CORE_FIRMWARE_NOTIFICATION_ENABLE,
                  true, SD_FLAG_NONE),
         };
         START_GROUP(list, list_info, &group_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_SETTINGS), parent_group);
         MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_CORE_SETTINGS);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info,
               parent_group);

         settings_add_bools(list, list_info, settings, bool_entries,
               ARRAY_SIZE(bool_entries), &group_info, &subgroup_info, parent_group);

         GROUP_END();

   }
}

static void settings_build_configuration(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         static const struct bool_entry bool_entries[] = {
            BOOL_ENTRY(config_save_on_exit, CONFIG_SAVE_ON_EXIT,
                  DEFAULT_CONFIG_SAVE_ON_EXIT, SD_FLAG_NONE),
            BOOL_ENTRY(config_save_minimal, CONFIG_SAVE_MINIMAL,
                  DEFAULT_CONFIG_SAVE_MINIMAL, SD_FLAG_NONE),
            BOOL_ENTRY(show_hidden_files, SHOW_HIDDEN_FILES,
                  DEFAULT_SHOW_HIDDEN_FILES, SD_FLAG_NONE),
            BOOL_ENTRY(game_specific_options, GAME_SPECIFIC_OPTIONS,
                  DEFAULT_GAME_SPECIFIC_OPTIONS, SD_FLAG_ADVANCED),
            BOOL_ENTRY(auto_overrides_enable, AUTO_OVERRIDES_ENABLE,
                  DEFAULT_AUTO_OVERRIDES_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(auto_remaps_enable, AUTO_REMAPS_ENABLE,
                  DEFAULT_AUTO_REMAPS_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(initial_disk_change_enable, INITIAL_DISK_CHANGE_ENABLE,
                  DEFAULT_INITIAL_DISK_CHANGE_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(auto_shaders_enable, AUTO_SHADERS_ENABLE,
                  DEFAULT_AUTO_SHADERS_ENABLE, SD_FLAG_NONE),
            BOOL_ENTRY(global_core_options, GLOBAL_CORE_OPTIONS,
                  DEFAULT_GLOBAL_CORE_OPTIONS, SD_FLAG_NONE),
            BOOL_ENTRY(remap_save_on_exit, REMAP_SAVE_ON_EXIT,
                  DEFAULT_REMAP_SAVE_ON_EXIT, SD_FLAG_NONE),
         };
         START_GROUP(list, list_info, &group_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONFIGURATION_SETTINGS), parent_group);

         parent_group = MENU_ENUM_LABEL_CONFIGURATION_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info,
               parent_group);

         settings_add_bools(list, list_info, settings, bool_entries,
               ARRAY_SIZE(bool_entries), &group_info, &subgroup_info, parent_group);

            ADD_DESC(configuration_desc_0);

         GROUP_END();

   }
}

static void settings_build_logging(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         bool *tmp_b = NULL;
         START_GROUP(list, list_info, &group_info, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LOGGING_SETTINGS), parent_group);
         parent_group = MENU_ENUM_LABEL_LOGGING_SETTINGS_STR;

         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ADVANCED);

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info,
               parent_group);

         CONFIG_BOOL(
               list, list_info,
               verbosity_get_ptr(),
               MENU_ENUM_LABEL_LOG_VERBOSITY,
               MENU_ENUM_LABEL_VALUE_LOG_VERBOSITY,
               false,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               write_handler_logging_verbosity,
               general_read_handler,
               SD_FLAG_NONE);
         setting_bool_refresh_actions(&(*list)[list_info->index - 1]);

         /* Descriptor holdout: change_handler poke; descriptor slot deferred to the single-source phase. */
         ADD_DESC(frontend_log_desc);

ADD_DESC(logging_desc_0);

         END_SUB_GROUP(list, list_info, parent_group);

         START_SUB_GROUP(list, list_info, "Performance Counters", &group_info, &subgroup_info,
               parent_group);

         retroarch_ctl(RARCH_CTL_GET_PERFCNT, &tmp_b);

         /* Descriptor holdout: value target outside settings_t. */
         CONFIG_BOOL(
               list, list_info,
               tmp_b,
               MENU_ENUM_LABEL_PERFCNT_ENABLE,
               MENU_ENUM_LABEL_VALUE_PERFCNT_ENABLE,
               false,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_ADVANCED);

      GROUP_END();
   }
}

static void settings_build_saving(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         static const struct bool_entry bool_entries[] = {
            BOOL_ENTRY(sort_savefiles_enable, SORT_SAVEFILES_ENABLE,
                  DEFAULT_SORT_SAVEFILES_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savestates_enable, SORT_SAVESTATES_ENABLE,
                  DEFAULT_SORT_SAVESTATES_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savefiles_by_content_enable, SORT_SAVEFILES_BY_CONTENT_ENABLE,
                  DEFAULT_SORT_SAVEFILES_BY_CONTENT_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savefiles_by_content_subfolders_enable, SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE,
                  DEFAULT_SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savefiles_by_content_parent_lookup_enable, SORT_SAVEFILES_BY_CONTENT_PARENT_LOOKUP_ENABLE,
                  DEFAULT_SORT_SAVEFILES_BY_CONTENT_PARENT_LOOKUP_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savestates_by_content_enable, SORT_SAVESTATES_BY_CONTENT_ENABLE,
                  DEFAULT_SORT_SAVESTATES_BY_CONTENT_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_savestates_by_content_subfolders_enable, SORT_SAVESTATES_BY_CONTENT_SUBFOLDERS_ENABLE,
                  DEFAULT_SORT_SAVESTATES_BY_CONTENT_SUBFOLDERS_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(sort_screenshots_by_content_enable, SORT_SCREENSHOTS_BY_CONTENT_ENABLE,
                  DEFAULT_SORT_SCREENSHOTS_BY_CONTENT_ENABLE, SD_FLAG_ADVANCED),
            BOOL_ENTRY(block_sram_overwrite, BLOCK_SRAM_OVERWRITE,
                  DEFAULT_BLOCK_SRAM_OVERWRITE, SD_FLAG_NONE),
            BOOL_ENTRY(savestate_auto_save, SAVESTATE_AUTO_SAVE,
                  DEFAULT_SAVESTATE_AUTO_SAVE, SD_FLAG_NONE),
            BOOL_ENTRY(savestate_auto_load, SAVESTATE_AUTO_LOAD,
                  DEFAULT_SAVESTATE_AUTO_LOAD, SD_FLAG_NONE),
            BOOL_ENTRY(savestate_thumbnail_enable, SAVESTATE_THUMBNAIL_ENABLE,
                  DEFAULT_SAVESTATE_THUMBNAIL_ENABLE, SD_FLAG_NONE),
            BOOL_ENTRY(savefiles_in_content_dir, SAVEFILES_IN_CONTENT_DIR_ENABLE,
                  DEFAULT_SAVEFILES_IN_CONTENT_DIR, SD_FLAG_ADVANCED),
            BOOL_ENTRY(savestates_in_content_dir, SAVESTATES_IN_CONTENT_DIR_ENABLE,
                  DEFAULT_SAVESTATES_IN_CONTENT_DIR, SD_FLAG_ADVANCED),
            BOOL_ENTRY(screenshots_in_content_dir, SCREENSHOTS_IN_CONTENT_DIR_ENABLE,
                  DEFAULT_SCREENSHOTS_IN_CONTENT_DIR, SD_FLAG_ADVANCED),
         };
         GROUP_STATE(MENU_ENUM_LABEL_VALUE_SAVING_SETTINGS, MENU_ENUM_LABEL_SAVING_SETTINGS);

         settings_add_bools(list, list_info, settings, bool_entries,
               ARRAY_SIZE(bool_entries), &group_info, &subgroup_info, parent_group);

            {
               /* The descriptor row carries no change handler */
               unsigned sav_row = list_info->index;
               unsigned sav_end;
               ADD_DESC(sav_desc_0);
               for (sav_end = list_info->index; sav_row < sav_end; sav_row++)
               {
                  if ((*list)[sav_row].enum_idx == MENU_ENUM_LABEL_SAVESTATE_SLOT_SIZE)
                     SETTINGS_ACTION_SET(change, &(*list)[sav_row],
                           savestate_slot_size_change_handler)
                  if (     (*list)[sav_row].enum_idx == MENU_ENUM_LABEL_SORT_SAVEFILES_PRECEDENCE
                        || (*list)[sav_row].enum_idx == MENU_ENUM_LABEL_SORT_SAVESTATES_PRECEDENCE)
                  {
                     (*list)[sav_row].type       = ST_STRING_OPTIONS;
                     (*list)[sav_row].aux.values = "contentdir-corename|corename-contentdir";
                  }
               }
            }
            ADD_DESC(saving2_desc_0);

         GROUP_END();


   }
}

#undef BOOL_ENTRY

static void settings_build_cloud_sync(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CLOUDSYNC
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_CLOUD_SYNC_SETTINGS, MENU_ENUM_LABEL_CLOUD_SYNC_SETTINGS);

            ADD_DESC(cs_desc_0);

      {
         const char *values = NULL;
         bool owned = false;
         if (!list_info->indexing)
         {
            if (list_info->label_bytes)
               values = char_list_special_into(STRING_LIST_CLOUD_SYNC_DRIVERS,
                     (char*)(*list + list_info->size), list_info->label_bytes, NULL);
            if (!values)
            {
               values = config_get_cloud_sync_driver_options();
               owned = true;
            }
         }

         CONFIG_STRING_OPTIONS_BORROWED(
               list, list_info,
               settings->arrays.cloud_sync_driver,
               sizeof(settings->arrays.cloud_sync_driver),
               MENU_ENUM_LABEL_CLOUD_SYNC_DRIVER,
               MENU_ENUM_LABEL_VALUE_CLOUD_SYNC_DRIVER,
               "null",
               values,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         if (owned)
            SETTINGS_DATA_LIST_CURRENT_ADD_FREE_FLAGS(list, list_info, SD_FREE_FLAG_VALUES);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_IS_DRIVER);
         setting_direction_actions(&(*list)[list_info->index - 1],
               setting_string_action_left_driver, setting_string_action_right_driver,
               setting_action_ok_uint, NULL);
      }

            ADD_DESC(cs_desc_1);

#ifdef HAVE_S3
      /* AWS */
            ADD_DESC(cs_desc_2);
#endif
      GROUP_END();
#endif
   }
}


static void settings_build_rewind(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_REWIND_SETTINGS), parent_group);

      parent_group = MENU_ENUM_LABEL_REWIND_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            ADD_DESC(rewind_desc_0);

         /* Rewind is the only size_t setting. Its value is stored in
          * bytes and displayed in megabytes. */
         if (SETTINGS_LIST_APPEND(list, list_info))
         {
            static const setting_actions_t actions = {
               setting_generic_action_ok_default,
               setting_generic_action_start_default,
               setting_generic_action_ok_default,
               setting_size_action_left_default,
               setting_size_action_right_default,
               general_write_handler, general_read_handler,
               setting_get_string_representation_size_in_mb
            };
            rarch_setting_t *row = &(*list)[list_info->index++];
            memset(row, 0, sizeof(*row));
            row->type                = ST_SIZE;
            row->size                = sizeof(size_t);
            row->ui_type             = ST_UI_TYPE_SIZE_SPINBOX;
            row->enum_idx            = MENU_ENUM_LABEL_REWIND_BUFFER_SIZE;
            row->enum_value_idx      = MENU_ENUM_LABEL_VALUE_REWIND_BUFFER_SIZE;
            row->name                = msg_hash_to_str((enum msg_hash_enums)row->enum_idx);
            row->short_description   = msg_hash_to_str((enum msg_hash_enums)row->enum_value_idx);
            row->value.target.sizet  = &settings->sizes.rewind_buffer_size;
            row->data.number.initial.sizet = DEFAULT_REWIND_BUFFER_SIZE;
            row->actions             = &actions;
            menu_settings_list_current_add_range(list, list_info,
                  1024 * 1024, 1024 * 1024 * 1024,
                  settings->uints.rewind_buffer_size_step * 1024 * 1024,
                  true, true);
         }

            ADD_DESC(rewind_desc_1);

      GROUP_END();
   }
}


static void settings_build_cheat_details(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CHEATS
      {
         int max_bit_position;
         if (!cheat_manager_state.cheats)
            return;

         START_GROUP(list, list_info, &group_info, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_DETAILS_SETTINGS), parent_group);

         parent_group = MENU_ENUM_LABEL_CHEAT_DETAILS_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.idx,
               CHEAT_IDX,
               NULL, NULL,
               0, NULL,
               setting_get_string_representation_uint, 0, cheat_manager_get_size()-1, 1);

         /* Descriptor holdout: value target outside settings_t. */
         CONFIG_BOOL(
               list, list_info,
               &cheat_manager_state.working_cheat.state,
               MENU_ENUM_LABEL_CHEAT_STATE,
               MENU_ENUM_LABEL_VALUE_CHEAT_STATE,
               cheat_manager_state.working_cheat.state,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);

         CONFIG_STRING(
               list, list_info,
               cheat_manager_state.working_desc,
               sizeof(cheat_manager_state.working_desc),
               MENU_ENUM_LABEL_CHEAT_DESC,
               MENU_ENUM_LABEL_VALUE_CHEAT_DESC,
               "",
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

         /* The editor scratch is heap-allocated on demand; the rows
          * below bind its address, so it must exist before they build. */
         cheat_manager_working_code_ensure();
         CONFIG_STRING(
               list, list_info,
               cheat_manager_state.working_code,
               CHEAT_CODE_SCRATCH_SIZE,
               MENU_ENUM_LABEL_CHEAT_CODE,
               MENU_ENUM_LABEL_VALUE_CHEAT_CODE,
               "",
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.handler,
               CHEAT_HANDLER,
               setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh,
               MENU_ENUM_LABEL_CHEAT_HANDLER_TYPE_EMU, setting_action_ok_uint,
               setting_get_string_representation_uint_as_enum, CHEAT_HANDLER_TYPE_EMU, CHEAT_HANDLER_TYPE_RETRO, 1);

         CONFIG_STRING(
               list, list_info,
               cheat_manager_state.working_code,
               CHEAT_CODE_SCRATCH_SIZE,
               MENU_ENUM_LABEL_CHEAT_CODE,
               MENU_ENUM_LABEL_VALUE_CHEAT_CODE,
               "",
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.memory_search_size,
               CHEAT_MEMORY_SEARCH_SIZE,
               setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh,
               MENU_ENUM_LABEL_CHEAT_MEMORY_SIZE_1, setting_action_ok_uint,
               setting_get_string_representation_uint_as_enum, 0, 5, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.cheat_type,
               CHEAT_TYPE,
               setting_uint_action_left_default, setting_uint_action_right_default,
               MENU_ENUM_LABEL_CHEAT_TYPE_DISABLED, setting_action_ok_uint,
               setting_get_string_representation_uint_as_enum, CHEAT_TYPE_DISABLED, CHEAT_TYPE_RUN_NEXT_IF_GT, 1);


         CONFIG_UINT(
               list, list_info,
               &cheat_manager_state.working_cheat.value,
               MENU_ENUM_LABEL_CHEAT_VALUE,
               MENU_ENUM_LABEL_VALUE_CHEAT_VALUE,
               0,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         menu_settings_list_current_add_range(list, list_info,
               0, cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size), 1, true, true);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_hex_and_uint)
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);


         CONFIG_UINT(
               list, list_info,
               &cheat_manager_state.working_cheat.address,
               MENU_ENUM_LABEL_CHEAT_ADDRESS,
               MENU_ENUM_LABEL_VALUE_CHEAT_ADDRESS,
               0,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         menu_settings_list_current_add_range(list, list_info,
               0,  (cheat_manager_state.total_memory_size == 0) ? 0 : (cheat_manager_state.total_memory_size - 1), 1, true, true);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_hex_and_uint)
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);


         max_bit_position = (cheat_manager_state.working_cheat.memory_search_size < 3) ? 255 : 0;
         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.address_mask,
               CHEAT_ADDRESS_BIT_POSITION,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, NULL,
               setting_get_string_representation_hex_and_uint, 0, max_bit_position, 1);

         CONFIG_BOOL(
               list, list_info,
               &cheat_manager_state.working_cheat.big_endian,
               MENU_ENUM_LABEL_CHEAT_BIG_ENDIAN,
               MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN,
               cheat_manager_state.working_cheat.big_endian,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.repeat_count,
               CHEAT_REPEAT_COUNT,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, setting_action_ok_uint,
               setting_get_string_representation_hex_and_uint, 1, 2048, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.repeat_add_to_address,
               CHEAT_REPEAT_ADD_TO_ADDRESS,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, setting_action_ok_uint,
               setting_get_string_representation_hex_and_uint, 1, 2048, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.repeat_add_to_value,
               CHEAT_REPEAT_ADD_TO_VALUE,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, setting_action_ok_uint,
               setting_get_string_representation_hex_and_uint, 0, 0xFFFF, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_type,
               CHEAT_RUMBLE_TYPE,
               setting_uint_action_left_default, setting_uint_action_right_default,
               MENU_ENUM_LABEL_RUMBLE_TYPE_DISABLED, setting_action_ok_uint,
               setting_get_string_representation_uint_as_enum, RUMBLE_TYPE_DISABLED, RUMBLE_TYPE_END_LIST-1, 1);

         CONFIG_UINT(
               list, list_info,
               &cheat_manager_state.working_cheat.rumble_value,
               MENU_ENUM_LABEL_CHEAT_RUMBLE_VALUE,
               MENU_ENUM_LABEL_VALUE_CHEAT_RUMBLE_VALUE,
               0,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         menu_settings_list_current_add_range(list, list_info,
               0, cheat_manager_get_state_search_size(cheat_manager_state.working_cheat.memory_search_size), 1, true, true);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_hex_and_uint)
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_port,
               CHEAT_RUMBLE_PORT,
               setting_uint_action_left_default, setting_uint_action_right_default,
               MENU_ENUM_LABEL_RUMBLE_PORT_0, setting_action_ok_uint,
               setting_get_string_representation_uint_as_enum, 0, 16, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_primary_strength,
               CHEAT_RUMBLE_PRIMARY_STRENGTH,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, NULL,
               setting_get_string_representation_hex_and_uint, 0, 65535, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_primary_duration,
               CHEAT_RUMBLE_PRIMARY_DURATION,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, setting_action_ok_uint,
               setting_get_string_representation_uint, 0, 5000, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_secondary_strength,
               CHEAT_RUMBLE_SECONDARY_STRENGTH,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, NULL,
               setting_get_string_representation_hex_and_uint, 0, 65535, 1);

         CONFIG_UINT_CBS(cheat_manager_state.working_cheat.rumble_secondary_duration,
               CHEAT_RUMBLE_SECONDARY_DURATION,
               setting_uint_action_left_default, setting_uint_action_right_default,
               0, setting_action_ok_uint,
               setting_get_string_representation_uint, 0, 5000, 1);

         GROUP_END();
      }
#endif
   }
}

static void settings_build_cheat_search(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CHEATS
      if (!cheat_manager_state.cheats)
         return;

      START_GROUP(list, list_info, &group_info, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_SETTINGS), parent_group);

      parent_group = MENU_ENUM_LABEL_CHEAT_SEARCH_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

      CONFIG_UINT_CBS(cheat_manager_state.search_bit_size,
            CHEAT_START_OR_RESTART,
            setting_uint_action_left_with_refresh, setting_uint_action_right_with_refresh,
            MENU_ENUM_LABEL_CHEAT_MEMORY_SIZE_1, cheat_manager_initialize_memory,
            setting_get_string_representation_uint_as_enum, 0, 5, 1);

      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_BOOL(
            list, list_info,
            &cheat_manager_state.big_endian,
            MENU_ENUM_LABEL_CHEAT_BIG_ENDIAN,
            MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN,
            cheat_manager_state.big_endian,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.search_exact_value,
            MENU_ENUM_LABEL_CHEAT_SEARCH_EXACT,
            MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_EXACT,
            cheat_manager_state.search_exact_value,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info,
            0, cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size), 1, true, true);
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            cheat_manager_search_exact_input, setting_get_string_representation_uint_cheat_exact);

      {
#define CHEAT_SEARCH_ROW(label, value, op) \
         { label, value, \
           cheat_manager_search_##op, setting_get_string_representation_uint_cheat_##op }
         static const struct
         {
            enum msg_hash_enums name;
            enum msg_hash_enums value;
            action_ok_handler_t ok;
            get_string_representation_t repr;
         } comparisons[] = {
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_LT,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_LT, lt),
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_LTE,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_LTE, lte),
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_GT,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_GT, gt),
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_GTE,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_GTE, gte),
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_EQ,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_EQ, eq),
            CHEAT_SEARCH_ROW(MENU_ENUM_LABEL_CHEAT_SEARCH_NEQ,
                  MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_NEQ, neq)
         };
#undef CHEAT_SEARCH_ROW
         unsigned i;
         for (i = 0; i < ARRAY_SIZE(comparisons); i++)
         {
            CONFIG_UINT(list, list_info, &cheat_manager_state.dummy,
                  comparisons[i].name, comparisons[i].value,
                  cheat_manager_state.dummy, &group_info, &subgroup_info,
                  parent_group, general_write_handler, general_read_handler);
            setting_ok_repr_actions(&(*list)[list_info->index - 1],
                  comparisons[i].ok, comparisons[i].repr);
         }
      }

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.search_eqplus_value,
            MENU_ENUM_LABEL_CHEAT_SEARCH_EQPLUS,
            MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_EQPLUS,
            cheat_manager_state.search_eqplus_value,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info,
            0, cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size), 1, true, true);
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            cheat_manager_search_eqplus_input, setting_get_string_representation_uint_cheat_eqplus);

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.search_eqminus_value,
            MENU_ENUM_LABEL_CHEAT_SEARCH_EQMINUS,
            MENU_ENUM_LABEL_VALUE_CHEAT_SEARCH_EQMINUS,
            cheat_manager_state.search_eqminus_value,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info,
            0, cheat_manager_get_state_search_size(cheat_manager_state.search_bit_size), 1, true, true);
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            cheat_manager_search_eqminus_input, setting_get_string_representation_uint_cheat_eqminus);

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.match_idx,
            MENU_ENUM_LABEL_CHEAT_DELETE_MATCH,
            MENU_ENUM_LABEL_VALUE_CHEAT_DELETE_MATCH,
            cheat_manager_state.match_idx,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info, 0, cheat_manager_state.num_matches-1, 1, true, true);
      setting_uint_refresh_actions(&(*list)[list_info->index - 1],
            cheat_manager_delete_match, NULL);

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.match_idx,
            MENU_ENUM_LABEL_CHEAT_COPY_MATCH,
            MENU_ENUM_LABEL_VALUE_CHEAT_COPY_MATCH,
            cheat_manager_state.match_idx,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info, 0, cheat_manager_state.num_matches-1, 1, true, true);
      setting_uint_refresh_actions(&(*list)[list_info->index - 1],
            cheat_manager_copy_match, NULL);

      CONFIG_UINT(
            list, list_info,
            &cheat_manager_state.browse_address,
            MENU_ENUM_LABEL_CHEAT_BROWSE_MEMORY,
            MENU_ENUM_LABEL_VALUE_CHEAT_BROWSE_MEMORY,
            cheat_manager_state.browse_address,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(list, list_info, 0,
            (cheat_manager_state.total_memory_size > 0)
            ? (cheat_manager_state.total_memory_size - 1)
            : 0,
            1,
            true,
            true);
      setting_uint_refresh_actions(&(*list)[list_info->index - 1],
            NULL, setting_get_string_representation_uint_cheat_browse_address);

      GROUP_END();
#endif
   }
}

static VIDEO_NOINLINE const setting_actions_t *setting_screen_actions(
      const rarch_setting_t *setting,
      action_left_handler_t left, action_right_handler_t right,
      action_ok_handler_t ok, action_start_handler_t start,
      get_string_representation_t repr)
{
   setting_actions_t actions = *setting->actions;
   actions.left  = left;
   actions.right = right;
   actions.ok    = ok;
   actions.start = start;
   actions.repr  = repr;
   return settings_actions_intern(&actions);
}

static VIDEO_NOINLINE void setting_format_numbered_label(
      struct screen_setting_labels *pair, const char *format, unsigned number)
{
   size_t limit = sizeof(pair->scratch) / 2;
   int len = snprintf(pair->label, limit, format, number);
   if (len < 0)
   {
      pair->label[limit - 1] = '\0';
      pair->label_size = strlen(pair->label) + 1;
   }
   else
      pair->label_size = (size_t)len < limit ? (size_t)len + 1 : limit;
}

/* Keep the existing 64-byte limits for both strings. A partially filled
 * block may still fit the actual pair even when it cannot fit the maximum. */
static VIDEO_NOINLINE void setting_format_screen_labels(
      struct screen_setting_labels *pair, const char *format,
      enum msg_hash_enums title, const char *number, unsigned screen)
{
   size_t limit = sizeof(pair->scratch) / 2;
   pair->name = pair->block.remaining >= limit
         ? pair->block.next : pair->scratch;
   pair->name_size = setting_numbered_key(pair->name, limit, format, number) + 1;
   /* The key may fit in the block even when the label needs scratch space. */
   pair->label = pair->block.remaining >= pair->name_size + limit
         ? pair->name + pair->name_size : pair->scratch + limit;
   setting_format_numbered_label(pair, msg_hash_to_str(title), screen + 1);
}

struct screen_setting_desc
{
   const char *name;
   enum msg_hash_enums row;
   enum msg_hash_enums label;
};

/* Return the exclusive screen limit. The full dump walks every
 * screen, the index borrows descriptors and a lazy list builds one. */
static unsigned settings_screen_count(rarch_setting_info_t *info,
      const struct screen_setting_desc *rows, unsigned count, unsigned screens)
{
#ifdef RETROARCH_VALIDATION_DUMPS
   (void)info;
   (void)rows;
   (void)count;
   return screens;
#else
   struct setting_index *index = info->deferred;
   struct screen_index_run *run;
   if (!index)
      return info->instance <= screens ? info->instance : 0;
   run = &index->numbered[index->numbered_count++];
   run->rows = rows;
   run->count = count;
   run->screens = screens;
   index->numbered_total += count * screens;
   return 0;
#endif
}

/* Stereo 3D's and Game Screens' rows, the layout ones bound */
static void setting_append_list_video_stereo(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   int i = list_info->index;
   settings_list_add_desc(list, list_info, settings, stereo_desc,
         ARRAY_SIZE(stereo_desc), group_info, subgroup_info, parent_group);
   for (; i < list_info->index; i++)
      setting_video_layout_bind(&(*list)[i]);
}

#ifdef HAVE_VIDEO_WINDOWS
/* The rows of a display's screen layout page, Game Screens' own but for
 * whose layout they edit, then Game Screens' row for each display */
static void setting_append_list_video_layout_displays(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   static const msg_hash_id_t rows[][2] = {
      { MENU_ENUM_LABEL_VIDEO_SCREEN_LAYOUT,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_RATIO,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_RATIO },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_POSITION,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_POSITION },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_SIZE,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_SIZE },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_GAP,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_GAP },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_ROTATION,
        MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_ROTATION }
   };
   static const struct screen_setting_desc display = {
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS_STR,
      MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS,
      MENU_ENUM_LABEL_VALUE_VIDEO_LAYOUT_DISPLAY_SETTINGS
   };
   unsigned i, r, count;
   for (i = 0; !list_info->instance && i < ARRAY_SIZE(stereo_desc); i++)
      for (r = 0; r < ARRAY_SIZE(rows); r++)
      {
         setting_desc_t row;
         if (stereo_desc[i].name_enum != rows[r][0])
            continue;
         row           = stereo_desc[i];
         row.name_enum = rows[r][1];
         settings_list_add_desc(list, list_info, settings, &row, 1,
               group_info, subgroup_info, parent_group);
         setting_video_layout_bind(&(*list)[list_info->index - 1]);
      }
   count = settings_screen_count(list_info, &display, 1,
         VIDEO_LAYOUT_DISPLAYS_MAX);
   for (i = list_info->instance ? list_info->instance - 1 : 0; i < count; i++)
   {
      struct screen_setting_labels *pair = list_info->screen_labels;
      char number[16];
      setting_number_digits(number, sizeof(number), i + 1);
      setting_format_screen_labels(pair, display.name, display.label,
            number, i);
      CONFIG_ACTION_ALT(list, list_info, pair->name, pair->label,
            group_info, subgroup_info, parent_group);
      (*list)[list_info->index - 1].index_offset = i;
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(display.row + i));
   }
}
#endif

/* Each screen's Display, then its Corner, Size and Opacity, then its
 * Shader, Filter and Integer Scale */
static void setting_append_list_video_screen_display(
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   static const struct screen_setting_desc rows[] = {
      { MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_DISPLAY },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SIZE },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_OPACITY },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SHADER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_FILTER },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_INTEGER }
   };
   /* The screens share callbacks. Only Shader overrides the OK
    * handler used by the other drawing rows. */
   const setting_actions_t *display = NULL;
   const setting_actions_t *inset   = NULL;
   const setting_actions_t *draw    = NULL;
   const setting_actions_t *shader  = NULL;
   unsigned screen;
   unsigned count = settings_screen_count(list_info, rows,
         ARRAY_SIZE(rows), RETRO_VIDEO_VIEWS_MAX);
   for (screen = list_info->instance ? list_info->instance - 1 : 0;
         screen < count; screen++)
   {
      char number[16];
      struct screen_setting_labels *pair = list_info->screen_labels;
      unsigned r;

      setting_number_digits(number, sizeof(number), screen + 1);
      for (r = 0; r < ARRAY_SIZE(rows); r++)
      {
         enum msg_hash_enums row = rows[r].row;
         rarch_setting_t *setting;
         const unsigned first_draw = 1 + ARRAY_SIZE(setting_video_screen_inset_value);
         bool is_inset = r < first_draw;

         setting_format_screen_labels(pair, rows[r].name, rows[r].label,
               number, screen);
         /* Display comes first, followed by the inset and drawing
          * values in the same order as their backing arrays. */
         if (!r)
         {
            CONFIG_STRING_ALT(list, list_info,
                  setting_video_screen_display_value[screen],
                  sizeof(setting_video_screen_display_value[screen]),
                  pair->name, pair->label, "", group_info, subgroup_info, parent_group,
                  setting_video_screen_display_change,
                  setting_video_screen_display_read);
         }
         else
         {
            unsigned *values = is_inset
                  ? setting_video_screen_inset_value[r - 1]
                  : setting_video_screen_draw_value[r - first_draw];
            CONFIG_UINT_ALT(list, list_info, &values[screen],
                  pair->name, pair->label, 0, group_info, subgroup_info, parent_group,
                  is_inset ? setting_video_screen_inset_change
                           : setting_video_screen_draw_change,
                  is_inset ? setting_video_screen_inset_read
                           : setting_video_screen_draw_read);
         }

         setting = &(*list)[list_info->index - 1];
         setting->index_offset = screen;
         setting->enum_idx = (enum msg_hash_enums)(row + screen);
         if (!r)
         {
            setting->type       = ST_STRING_OPTIONS;
            setting->ui_type    = ST_UI_TYPE_STRING_COMBOBOX;
            setting->aux.values = setting_video_screen_display_list[screen];
            if (!display)
               display = setting_screen_actions(setting,
                     setting_string_action_left_video_screen_display,
                     setting_string_action_right_video_screen_display,
                     setting_string_action_ok_video_screen_display,
                     setting_string_action_start_video_screen_display,
                     setting_get_string_representation_video_screen_display);
            setting->actions = display;
         }
         else if (is_inset)
         {
            bool corner = row == MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER;
            menu_settings_list_current_add_range(list, list_info, 0,
                  corner ? RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT : 100,
                  corner ? 1 : 5, true, true);
            if (!inset)
               inset = setting_screen_actions(setting,
                     setting_uint_action_left_video_screen_inset,
                     setting_uint_action_right_video_screen_inset,
                     setting_action_ok_uint,
                     setting_video_screen_inset_start,
                     setting_get_string_representation_video_screen_inset);
            setting->actions = inset;
         }
         else
         {
            bool is_shader = row == MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER;
            const setting_actions_t **cache = is_shader ? &shader : &draw;
            if (!*cache)
               *cache = setting_screen_actions(setting,
                     setting_uint_action_left_video_screen_draw,
                     setting_uint_action_right_video_screen_draw,
                     is_shader ? setting_action_ok_video_screen_shader : setting_action_ok_uint,
                     setting_video_screen_draw_start,
                     setting_get_string_representation_video_screen_draw);
            setting->actions = *cache;
            menu_settings_list_current_add_range(list, list_info, 0,
                  setting_video_screen_draw_last(setting_video_screen_draw_pref(setting)),
                  1, true, true);
         }
      }
   }
}

#ifdef HAVE_VIDEO_WINDOWS
#ifndef VIDEO_WINDOWS_PLACED
/* All screens share the same actions for each window setting type. */
static VIDEO_NOINLINE void setting_window_actions(rarch_setting_t *setting,
      const setting_actions_t **cache, get_string_representation_t repr)
{
   if (!*cache)
   {
      setting_actions_t actions = *setting->actions;
      actions.start = setting_video_screen_window_start;
      actions.repr  = repr;
      *cache        = settings_actions_intern(&actions);
   }
   setting->actions = *cache;
}
#endif

/* Each screen's window rows on the desktop, then the menu's display */
static void setting_append_list_video_screen_windows(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
#ifndef VIDEO_WINDOWS_PLACED
   static const struct screen_setting_desc rows[] = {
      { MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SETTINGS },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_WINDOW_FULLSCREEN },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_WINDOW_WIDTH },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_WINDOW_HEIGHT },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_WINDOW_X },
      { MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y_STR,
        MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y,
        MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_WINDOW_Y }
   };
   const setting_actions_t *fullscreen = NULL;
   const setting_actions_t *size       = NULL;
   const setting_actions_t *position   = NULL;
   unsigned screen;
   unsigned count = settings_screen_count(list_info, rows,
         ARRAY_SIZE(rows), RETRO_VIDEO_VIEWS_MAX);
   for (screen = list_info->instance ? list_info->instance - 1 : 0;
         screen < count; screen++)
   {
      unsigned r;
      char number[16];
      struct screen_setting_labels *pair = list_info->screen_labels;

      setting_number_digits(number, sizeof(number), screen + 1);
      for (r = 0; r < ARRAY_SIZE(rows); r++)
      {
         enum msg_hash_enums row = rows[r].row;
         rarch_setting_t *setting;
         setting_format_screen_labels(pair, rows[r].name, rows[r].label,
               number, screen);

         if (row == MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS)
         {
            CONFIG_ACTION_ALT(list, list_info, pair->name, pair->label,
                  group_info, subgroup_info, parent_group);
            setting = &(*list)[list_info->index - 1];
         }
         else if (row == MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN)
         {
            CONFIG_BOOL_ALT(list, list_info,
                  &setting_video_screen_fullscreen_value[screen],
                  pair->name, pair->label, false, MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON, group_info, subgroup_info,
                  parent_group, setting_video_screen_window_fullscreen_change,
                  setting_video_screen_window_read, SD_FLAG_NONE);
            setting = &(*list)[list_info->index - 1];
            setting_window_actions(setting, &fullscreen,
                  setting_get_string_representation_video_screen_window_fullscreen);
         }
         else if (row == MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH
               || row == MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT)
         {
            unsigned axis = row == MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT;
            CONFIG_UINT_ALT(list, list_info,
                  &setting_video_screen_window_wh[screen][axis],
                  pair->name, pair->label, 0,
                  group_info, subgroup_info, parent_group,
                  setting_video_screen_window_wh_change,
                  setting_video_screen_window_read);
            menu_settings_list_current_add_range(list, list_info,
                  0, VIDEO_SCALE_DIM_MAX, 10, true, true);
            setting = &(*list)[list_info->index - 1];
            setting_window_actions(setting, &size,
                  setting_get_string_representation_video_screen_window_size);
         }
         else
         {
            unsigned axis = row == MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y;
            CONFIG_INT_ALT(list, list_info,
                  &setting_video_screen_window_xy[screen][axis],
                  pair->name, pair->label, 0,
                  group_info, subgroup_info, parent_group,
                  setting_video_screen_window_xy_change,
                  setting_video_screen_window_read);
            menu_settings_list_current_add_range(list, list_info,
                  VIDEO_POS_MIN, VIDEO_POS_MAX, 10, true, true);
            setting = &(*list)[list_info->index - 1];
            setting_window_actions(setting, &position,
                  setting_get_string_representation_video_screen_window_pos);
         }
         setting->index_offset = screen;
         MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
               (enum msg_hash_enums)(row + screen));
      }
   }
#endif

   if (list_info->instance)
      return;
   CONFIG_STRING(
         list, list_info,
         settings->arrays.video_menu_display,
         sizeof(settings->arrays.video_menu_display),
         MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY,
         MENU_ENUM_LABEL_VALUE_VIDEO_MENU_DISPLAY,
         "",
         group_info,
         subgroup_info,
         parent_group,
         general_write_handler,
         general_read_handler);
   (*list)[list_info->index - 1].type       = ST_STRING_OPTIONS;
   (*list)[list_info->index - 1].ui_type    = ST_UI_TYPE_STRING_COMBOBOX;
   (*list)[list_info->index - 1].aux.values = setting_video_menu_display_list;
   setting_direction_actions(&(*list)[list_info->index - 1],
         setting_string_action_left_video_screen_display, setting_string_action_right_video_screen_display,
         setting_string_action_ok_video_screen_display, setting_get_string_representation_video_screen_display);
}

static void setting_append_video_hdr_controls(
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   CONFIG_UINT(
         list, list_info,
         &setting_video_hdr_display_values[0],
         MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE,
         MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_MODE,
         0,
         group_info,
         subgroup_info,
         parent_group,
         setting_video_hdr_display_change,
         setting_video_hdr_display_read);
   (*list)[list_info->index - 1].index_offset = 0;
   menu_settings_list_current_add_range(list, list_info,
         0, VIDEO_HDR_DISPLAY_MODE_OFF, 1, true, true);
   SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_video_hdr_display_mode)
   (*list)[list_info->index - 1].ui_type = ST_UI_TYPE_UINT_COMBOBOX;

   CONFIG_UINT(
         list, list_info,
         &setting_video_hdr_display_values[1],
         MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS,
         MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS,
         0,
         group_info,
         subgroup_info,
         parent_group,
         setting_video_hdr_display_change,
         setting_video_hdr_display_read);
   (*list)[list_info->index - 1].index_offset = 1;
   menu_settings_list_current_add_range(list, list_info,
         0, 10000, 10, true, true);
   SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_video_hdr_display_nits)

   CONFIG_UINT(
         list, list_info,
         &setting_video_hdr_display_values[2],
         MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MENU_NITS,
         MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_MENU_NITS,
         0,
         group_info,
         subgroup_info,
         parent_group,
         setting_video_hdr_display_change,
         setting_video_hdr_display_read);
   (*list)[list_info->index - 1].index_offset = 2;
   menu_settings_list_current_add_range(list, list_info,
         0, 1000, 10, true, true);
   SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_video_hdr_display_nits)
}

/* A display's page rows, on the display its page was opened for, then
 * Video > HDR's row for each display */
static void setting_append_list_video_hdr_displays(
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      rarch_setting_group_info_t *group_info,
      rarch_setting_group_info_t *subgroup_info,
      const char *parent_group)
{
   static const struct screen_setting_desc hdr = {
      MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_STR,
      MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS,
      MENU_ENUM_LABEL_VALUE_VIDEO_HDR_DISPLAY_SETTINGS
   };
   unsigned count;
   unsigned i;
   if (!list_info->instance)
      setting_append_video_hdr_controls(list, list_info,
            group_info, subgroup_info, parent_group);
   count = settings_screen_count(list_info, &hdr, 1, VIDEO_HDR_DISPLAYS_MAX);
   for (i = list_info->instance ? list_info->instance - 1 : 0; i < count; i++)
   {
      struct screen_setting_labels *pair = list_info->screen_labels;
      char number[16];
      setting_number_digits(number, sizeof(number), i + 1);
      setting_format_screen_labels(pair, hdr.name, hdr.label, number, i);
      CONFIG_ACTION_ALT(list, list_info, pair->name, pair->label,
            group_info, subgroup_info, parent_group);
      (*list)[list_info->index - 1].index_offset = i;
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
            (enum msg_hash_enums)(hdr.row + i));
   }
}
#endif

#ifndef RETROARCH_VALIDATION_DUMPS
static void settings_build_screen(rarch_setting_t **list,
      rarch_setting_info_t *info)
{
   struct screen_setting_labels labels = {0};
   rarch_setting_group_info_t group = { NULL };
   rarch_setting_group_info_t subgroup = { NULL };
   const char *parent = MENU_ENUM_LABEL_SETTINGS_STR;
   setting_label_pool_init(&labels.block, *list, info);
   info->screen_labels = &labels;
#ifdef HAVE_VIDEO_WINDOWS
   setting_append_list_video_hdr_displays(list, info, &group, &subgroup, parent);
   setting_append_list_video_layout_displays(config_get_ptr(), list, info,
         &group, &subgroup, parent);
#endif
   setting_append_list_video_screen_display(list, info, &group, &subgroup, parent);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
   setting_append_list_video_screen_windows(config_get_ptr(), list, info,
         &group, &subgroup, parent);
#endif
   info->screen_labels = NULL;
}
#endif

static void settings_build_video(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
#ifdef RETROARCH_VALIDATION_DUMPS
   struct screen_setting_labels screen_labels;
#endif
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         START_GROUP(list, list_info, &group_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SETTINGS),
               parent_group);
         MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_VIDEO_SETTINGS);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

#if (!defined(RARCH_CONSOLE) && !defined(RARCH_MOBILE)) || (TARGET_OS_IPHONE && TARGET_OS_TV)
            ADD_DESC(vid_desc_0);
#endif
         END_SUB_GROUP(list, list_info, parent_group);
         START_SUB_GROUP(list, list_info, "Platform-specific", &group_info,
               &subgroup_info, parent_group);

#if defined(GEKKO) || defined(_XBOX1) || defined(_XBOX360) || defined(HAVE_PSGL)
            ADD_DESC(vid_console_desc);
#endif

         END_SUB_GROUP(list, list_info, parent_group);
         START_SUB_GROUP(list, list_info, "Monitor", &group_info, &subgroup_info, parent_group);

            ADD_DESC(vid_desc_1);

         /* prevent unused function warning on unsupported builds */
         (void)setting_get_string_representation_int_gpu_index;

#if defined(ANDROID) || TARGET_OS_IOS
            ADD_DESC(vid_desc_2);
#endif
#ifdef HAVE_VULKAN
         if (string_is_equal(video_driver_get_ident(), "vulkan"))
         {
#if defined(__APPLE__) && defined(HAVE_VULKAN)
            /* Descriptor holdout: runtime default value. */
                  ADD_DESC(metal_argbuf_desc);
#endif

            ADD_DESC(vid_desc_3);
         }
#endif
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
         /* Any video driver: HW cores force Vulkan under gl too. The
          * desktop asks the loader at Vulkan init instead. */
#ifdef ANDROID
         if (vulkan_custom_driver_supported())
            ADD_DESC(vulkan_driver_desc);
#else
         ADD_DESC(vulkan_driver_desc);
#endif
#endif

#ifdef HAVE_D3D10
         if (string_is_equal(video_driver_get_ident(), "d3d10"))
         {
            ADD_DESC(vid_desc_4);
         }
#endif

#ifdef HAVE_D3D11
         if (string_is_equal(video_driver_get_ident(), "d3d11"))
         {
            ADD_DESC(vid_desc_5);
         }
#endif

#ifdef HAVE_D3D12
         if (string_is_equal(video_driver_get_ident(), "d3d12"))
         {
            ADD_DESC(vid_desc_6);
         }
#endif

#ifdef HAVE_METAL
         if (string_is_equal(video_driver_get_ident(), "metal"))
         {
            ADD_DESC(vid_desc_7);
         }
#endif

#ifdef HAVE_EGL
         /* Only where the context publishes EGL's devices: GLX and
          * contexts without device enumeration have none to choose */
         if (     (   string_is_equal(video_driver_get_ident(), "gl")
                   || string_is_equal(video_driver_get_ident(), "glcore")
                   || string_is_equal(video_driver_get_ident(), "gl1"))
               && video_driver_get_gpu_api_devices(
                     video_context_driver_get_api()))
         {
            ADD_DESC(vid_desc_gl_gpu);
         }
#endif

#ifdef WIIU
            ADD_DESC(vid_desc_8);
#endif
         if (video_driver_has_windowed())
         {
            ADD_DESC(vid_desc_9);
         }


                  ADD_DESC(fs_desc);

#if defined(DINGUX) && defined(DINGUX_BETA)
         if (   string_is_equal(settings->arrays.video_driver, "sdl_dingux")
             || string_is_equal(settings->arrays.video_driver, "sdl_rs90"))
                  ADD_DESC(dingux_rr_desc);
         else
#endif
         {
            float actual_refresh_rate = video_driver_get_refresh_rate();

            {
               /* video_refresh_rate is intentionally the value
                * target of the next two rows as well; the polled
                * variant below stays imperative because its
                * default is read from the video driver at
                * registration time. */
               ADD_DESC(refresh_desc);
            }

            {
               /* Descriptor holdout: runtime default value. */
               CONFIG_FLOAT(
                  list, list_info,
                  &settings->floats.video_refresh_rate,
                  MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED,
                  MENU_ENUM_LABEL_VALUE_VIDEO_REFRESH_RATE_POLLED,
                  actual_refresh_rate,
                  SETTING_FMT_HZ,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
               {
                  rarch_setting_t *row = &(*list)[list_info->index - 1];
                  setting_actions_t actions = *row->actions;
                  actions.start = setting_action_start_video_refresh_rate_polled;
                  actions.ok    = setting_action_ok_video_refresh_rate_polled;
                  actions.sel   = setting_action_ok_video_refresh_rate_polled;
                  actions.repr  = setting_get_string_representation_st_float_video_refresh_rate_polled;
                  row->actions  = settings_actions_intern(&actions);
               }
               SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_LAKKA_ADVANCED);
            }
         }

                  ADD_DESC(autoswitch_desc);

         if (string_is_equal(settings->arrays.video_driver, "gl"))
         {
            ADD_DESC(vid_desc_10);
         }

         /* Descriptor holdout: poke tail outside the descriptor grammar.
          * Deliberately not in the HDR sub-group: this is the SDR path,
          * and an SDR-only display never reaches the HDR block at all. */
         CONFIG_UINT(
               list, list_info,
               &settings->uints.video_swapchain_bit_depth,
               MENU_ENUM_LABEL_VIDEO_SWAPCHAIN_BIT_DEPTH,
               MENU_ENUM_LABEL_VALUE_VIDEO_SWAPCHAIN_BIT_DEPTH,
               DEFAULT_VIDEO_SWAPCHAIN_BIT_DEPTH,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         setting_ok_repr_actions(&(*list)[list_info->index - 1],
               setting_action_ok_uint, setting_get_string_representation_video_swapchain_bit_depth);
         menu_settings_list_current_add_range(list, list_info, 0, 2, 1, true, true);
         MENU_SETTINGS_LIST_CURRENT_ADD_CMD(
               list,
               list_info,
               CMD_EVENT_VIDEO_APPLY_STATE_CHANGES);

         END_SUB_GROUP(list, list_info, parent_group);
         START_SUB_GROUP(list, list_info, "Aspect", &group_info, &subgroup_info, parent_group);

                  ADD_DESC(bias_desc);

                  ADD_DESC(aspect_desc);


#if defined(GEKKO) || defined(PS2) || defined(__PS3__)
         if (true)
#else
         if (!string_is_equal(video_display_server_get_ident(), "null"))
#endif
         {
            ADD_DESC(vid_desc_11);
         }

#if defined(HAVE_WINDOW_OFFSET)
            ADD_DESC(vid_desc_12);
#endif
                  ADD_DESC(vp_size_desc);

#if defined(DINGUX)
         if (   string_is_equal(settings->arrays.video_driver, "sdl_dingux")
             || string_is_equal(settings->arrays.video_driver, "sdl_rs90"))
                  ADD_DESC(dingux_ka_desc);
#endif

         END_SUB_GROUP(list, list_info, parent_group);
         START_SUB_GROUP(list, list_info, "Scaling", &group_info, &subgroup_info, parent_group);

            ADD_DESC(vid_desc_13);

         if (video_driver_has_windowed())
                  ADD_DESC(winscale_desc);

            ADD_DESC(vid_desc_14);

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
            ADD_DESC(vid_desc_15);
#endif
#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) ||  \
    (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) ||     \
    defined(HAVE_SDL3) && !defined(WEBOS)
            ADD_DESC(vid_desc_16);
#else
            ADD_DESC(vid_desc_17);
#endif
            ADD_DESC(video2_desc_0);

#ifdef GEKKO
                  ADD_DESC(gx_desc);
#endif

#if defined(DINGUX)
         if (string_is_equal(settings->arrays.video_driver, "sdl_dingux"))
                  ADD_DESC(dingux_ipu_desc);
#if defined(RS90) || defined(MIYOO)
         else if (string_is_equal(settings->arrays.video_driver, "sdl_rs90"))
                  ADD_DESC(dingux_rs90_desc);
#endif
         else
#endif
                  ADD_DESC(smooth_desc);

#ifdef HAVE_ODROIDGO2
                              ADD_DESC(vid_ctx_desc);
#endif

                  ADD_DESC(rot_desc);

                  ADD_DESC(video_sdl_display_server_desc);

         END_SUB_GROUP(list, list_info, parent_group);

#ifdef RETROARCH_VALIDATION_DUMPS
         /* Full validation lists share one label pool across displays. */
         screen_labels.block.next = NULL;
         screen_labels.block.remaining = 0;
         screen_labels.block.block_size = 512;
         screen_labels.name = NULL;
         screen_labels.label = NULL;
         list_info->screen_labels = &screen_labels;
#endif
         if ((video_driver_get_disp_flags() & VIDEO_FLAG_HDR_SUPPORT))
         {
            START_SUB_GROUP(list, list_info, "HDR", &group_info, &subgroup_info, parent_group);

            ADD_DESC(vid_desc_18);

            /* Descriptor holdout: poke tail outside the descriptor grammar. */
            CONFIG_UINT(
                  list, list_info,
                  &settings->uints.video_hdr_mode,
                  MENU_ENUM_LABEL_VIDEO_HDR_ENABLE,
                  MENU_ENUM_LABEL_VALUE_VIDEO_HDR_ENABLE,
                  DEFAULT_VIDEO_HDR_MODE,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            setting_ok_repr_actions(&(*list)[list_info->index - 1],
                  setting_action_ok_uint, setting_get_string_representation_video_hdr_mode);
            menu_settings_list_current_add_range(list, list_info, 0, video_driver_hdr_max_mode(), 1, true, true);
            MENU_SETTINGS_LIST_CURRENT_ADD_CMD(
                  list,
                  list_info,
                  CMD_EVENT_VIDEO_APPLY_STATE_CHANGES);

            /* if (settings->uints.video_hdr_mode > 0) */
            {
                              ADD_DESC(hdr_desc);

               START_SUB_GROUP(list, list_info, "HDR", &group_info, &subgroup_info, parent_group);

            ADD_DESC(vid_desc_19);

                              ADD_DESC(hdr_desc2);

               END_SUB_GROUP(list, list_info, parent_group);
            }

            END_SUB_GROUP(list, list_info, parent_group);
         }
#ifdef HAVE_VIDEO_WINDOWS
         else
         {
            /* Another display may do HDR: Video's list decides */
            START_SUB_GROUP(list, list_info, "HDR", &group_info, &subgroup_info, parent_group);

            ADD_DESC(vid_desc_18);

            END_SUB_GROUP(list, list_info, parent_group);
         }

         START_SUB_GROUP(list, list_info, "HDR Displays", &group_info, &subgroup_info, parent_group);
         setting_append_list_video_hdr_displays(list, list_info,
               &group_info, &subgroup_info, parent_group);
         END_SUB_GROUP(list, list_info, parent_group);
#endif

         START_SUB_GROUP(list, list_info, "Stereo 3D & Screens", &group_info, &subgroup_info, parent_group);

         setting_append_list_video_stereo(settings, list, list_info,
               &group_info, &subgroup_info, parent_group);
#ifdef HAVE_VIDEO_WINDOWS
         setting_append_list_video_layout_displays(settings, list, list_info,
               &group_info, &subgroup_info, parent_group);
#endif
         setting_append_list_video_screen_display(list, list_info,
               &group_info, &subgroup_info, parent_group);
#ifdef HAVE_VIDEO_WINDOWS
         setting_append_list_video_screen_windows(settings, list, list_info,
               &group_info, &subgroup_info, parent_group);
#endif
         list_info->screen_labels = NULL;
         setting_append_list_video_screen_settings(list, list_info, parent_group);

         END_SUB_GROUP(list, list_info, parent_group);

         START_SUB_GROUP(list, list_info, "Headset", &group_info, &subgroup_info, parent_group);

         ADD_DESC(headset_desc);

         END_SUB_GROUP(list, list_info, parent_group);

#ifdef HAVE_TEMPORAL_UPSCALER
         START_SUB_GROUP(list, list_info, "Temporal Upscaler", &group_info, &subgroup_info, parent_group);

         ADD_DESC(upscaler_desc);

         END_SUB_GROUP(list, list_info, parent_group);
#endif

         START_SUB_GROUP(
               list,
               list_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_SYNC),
               &group_info,
               &subgroup_info,
               parent_group);

         if (frontend_driver_can_set_screen_brightness())
         {
            ADD_DESC(vid_desc_20);
         }

#if defined(HAVE_THREADS) && !defined(__PSL1GHT__) && !defined(__PS3__)
         /* Descriptor holdout: value target outside settings_t. */
         CONFIG_BOOL(
               list, list_info,
               video_driver_get_threaded(),
               MENU_ENUM_LABEL_VIDEO_THREADED,
               MENU_ENUM_LABEL_VALUE_VIDEO_THREADED,
               DEFAULT_VIDEO_THREADED,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_CMD_APPLY_AUTO
               );
         setting_bool_refresh_actions(&(*list)[list_info->index - 1]);
         MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, CMD_EVENT_REINIT);
#endif

         {
            /* Synchronization block: contiguous descriptor run.
             * Row order is list order and must be preserved. */
            ADD_DESC(sync_desc);
         }

         if (video_driver_test_all_flags(GFX_CTX_FLAGS_ADAPTIVE_VSYNC))
            ADD_DESC(avsync_desc);

#if defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG)
         /* GL_ARB_gl_spirv is an OpenGL (Core) driver feature; the entry
          * would be inert under any other video driver. */
         if (string_is_equal(settings->arrays.video_driver, "glcore"))
         {
            ADD_DESC(glspirv_desc);
         }
#endif

         ADD_DESC(fdelay_desc);

         /* Unlike all other shader-related menu entries
          * (which appear in the shaders quick menu, and
          * are thus hidden automatically on platforms
          * without shader support), VIDEO_SHADER_DELAY
          * is shown in 'Settings > Video'. It therefore
          * requires an explicit guard to prevent display
          * on unsupported platforms */
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         {
            gfx_ctx_flags_t flags;
            flags.flags     = 0;
            video_context_driver_get_flags(&flags);

            if (
                     BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_CG)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_HLSL))
                        ADD_DESC(sdelay_desc);
         }
#endif

                  ADD_DESC(shader_desc);
#ifdef HAVE_SLANG
         ADD_DESC(simres_desc);
#endif

         {
#if defined(HAVE_STEAM) && defined(HAVE_MIST)
            bool on_deck = false;
            mist_steam_utils_is_steam_running_on_steam_deck(&on_deck);
            /* We want to not expose Black Frame Insertion on Steam Deck
             * for safety reasons */
            if (!on_deck && video_driver_test_all_flags(GFX_CTX_FLAGS_BLACK_FRAME_INSERTION))
#else
            if (video_driver_test_all_flags(GFX_CTX_FLAGS_BLACK_FRAME_INSERTION))
#endif
            {

            ADD_DESC(vid_desc_21);
            }
         }

         END_SUB_GROUP(list, list_info, parent_group);
         START_SUB_GROUP(
               list,
               list_info,
               "Miscellaneous",
               &group_info,
               &subgroup_info,
               parent_group);

                  ADD_DESC(misc_desc);
                  ADD_DESC(video_filter_desc);

         GROUP_END();

   }
}

static void settings_build_audio(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_SETTINGS), parent_group);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_AUDIO_SETTINGS);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            ADD_DESC(audio_en_desc);

      /* The two mute settings stay imperative: their value
       * targets come from audio_get_bool_ptr() at registration
       * time and live outside settings_t, which offset-based
       * descriptor rows cannot express. */
      CONFIG_BOOL(
            list, list_info,
            audio_get_bool_ptr(AUDIO_ACTION_MUTE_ENABLE),
            MENU_ENUM_LABEL_AUDIO_MUTE,
            MENU_ENUM_LABEL_VALUE_AUDIO_MUTE,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE
            );

#ifdef HAVE_AUDIOMIXER
      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_BOOL(
            list, list_info,
            audio_get_bool_ptr(AUDIO_ACTION_MIXER_MUTE_ENABLE),
            MENU_ENUM_LABEL_AUDIO_MIXER_MUTE,
            MENU_ENUM_LABEL_VALUE_AUDIO_MIXER_MUTE,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_LAKKA_ADVANCED
            );
#endif

            ADD_DESC(audio_state_desc);

      END_SUB_GROUP(list, list_info, parent_group);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(
            list,
            list_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_SYNC),
            &group_info,
            &subgroup_info,
            parent_group);

            ADD_DESC(audio_sync_desc);

      /* The latency pair stays imperative: defaults come from
       * g_defaults at registration time. */
      /* Descriptor holdout: runtime default value. */
      ADD_DESC(audio_latency_desc);

            ADD_DESC(audio_rq_desc);

            ADD_DESC(audio_fmt_desc);

      ADD_DESC(audio_ratectl_desc);

ADD_DESC(audio_skew_desc);

      END_SUB_GROUP(list, list_info, parent_group);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(
            list,
            list_info,
            "Miscellaneous",
            &group_info,
            &subgroup_info,
            parent_group);

            ADD_DESC(audio_dev_desc);

            ADD_DESC(audio_dsp_desc);

            /* Built whatever driver is running or configured. The
             * settings list is built once per session, and the audio
             * output page gates each driver's items on the configured
             * driver when it lists them; building only the running
             * driver's rows here left the other driver's items out of
             * the table for the whole session, so switching driver in
             * the menu could never show them. */
#ifdef HAVE_WASAPI
            ADD_DESC(audio_wasapi_desc);
#endif

#ifdef HAVE_ASIO
            ADD_DESC(audio_asio_desc);
#endif

      GROUP_END();
   }
}

#ifdef HAVE_MICROPHONE
static void settings_build_microphone(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MICROPHONE_SETTINGS), parent_group);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_MICROPHONE_SETTINGS);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            ADD_DESC(mic_enable_desc);

      END_SUB_GROUP(list, list_info, parent_group);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      /* Descriptor holdout: runtime default value. */
      ADD_DESC(microphone_lat_desc);

#ifdef RARCH_MOBILE
            ADD_DESC(mic_block_desc);
#endif

      END_SUB_GROUP(list, list_info, parent_group);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(
            list,
            list_info,
            "Miscellaneous",
            &group_info,
            &subgroup_info,
            parent_group);

            ADD_DESC(mic_misc_desc);

            /* As above: built whatever driver is configured, and gated
             * by the microphone page when it lists them. */
#ifdef HAVE_WASAPI
            ADD_DESC(mic_wasapi_desc);
#endif

      GROUP_END();
   }
}
#endif

static void settings_build_input(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {


         START_GROUP(list, list_info, &group_info,
               MENU_ENUM_LABEL_INPUT_SETTINGS_BEGIN_STR,
               parent_group);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            ADD_DESC(inp_desc_0);

#ifdef GEKKO
            ADD_DESC(inp_desc_1);
#endif

            ADD_DESC(inp_desc_2);

#ifdef UDEV_TOUCH_SUPPORT
            ADD_DESC(inp_desc_3);
#endif

#ifdef VITA
            ADD_DESC(inp_desc_4);
#endif

#if TARGET_OS_IPHONE
            ADD_DESC(inp_desc_5);
#endif

            ADD_DESC(inp_desc_6);

#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
            ADD_DESC(inp_desc_7);
#endif

            ADD_DESC(inp_desc_8);

#ifdef ANDROID
            ADD_DESC(inp_desc_9);

      {
         if (string_is_equal(input_driver_get_ident(), "android"))
         {
            /* Descriptor holdout: value target outside settings_t. */
            CONFIG_ACTION(
                  list, list_info,
                  MENU_ENUM_LABEL_INPUT_SELECT_PHYSICAL_KEYBOARD,
                  MENU_ENUM_LABEL_VALUE_INPUT_SELECT_PHYSICAL_KEYBOARD,
                  &group_info,
                  &subgroup_info,
                  parent_group);
            SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_select_physical_keyboard)
            SETTINGS_ACTION_SET(read, &(*list)[list_info->index - 1], &general_read_handler)
            SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], &general_write_handler)
            SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_android_physical_keyboard)
            (*list)[list_info->index - 1].data.string      = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE);
         }
      }

            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_android_system_keyboard,
                  MENU_ENUM_LABEL_INPUT_ANDROID_SYSTEM_KEYBOARD,
                  MENU_ENUM_LABEL_VALUE_INPUT_ANDROID_SYSTEM_KEYBOARD,
                  DEFAULT_INPUT_ANDROID_SYSTEM_KEYBOARD,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);

            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_stylus_enable,
                  MENU_ENUM_LABEL_INPUT_STYLUS_ENABLE,
                  MENU_ENUM_LABEL_VALUE_INPUT_STYLUS_ENABLE,
                  true,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);

            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_stylus_require_contact_for_click,
                  MENU_ENUM_LABEL_INPUT_STYLUS_REQUIRE_CONTACT_FOR_CLICK,
                  MENU_ENUM_LABEL_VALUE_INPUT_STYLUS_REQUIRE_CONTACT_FOR_CLICK,
                  true,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);

            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_stylus_hover_moves_pointer,
                  MENU_ENUM_LABEL_INPUT_STYLUS_HOVER_MOVES_POINTER,
                  MENU_ENUM_LABEL_VALUE_INPUT_STYLUS_HOVER_MOVES_POINTER,
                  false,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);

            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_stylus_hide_overlay,
                  MENU_ENUM_LABEL_INPUT_STYLUS_HIDE_OVERLAY,
                  MENU_ENUM_LABEL_VALUE_INPUT_STYLUS_HIDE_OVERLAY,
                  true,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);

            CONFIG_UINT(
                  list, list_info,
                  &settings->uints.input_stylus_pressure_sensitivity,
                  MENU_ENUM_LABEL_INPUT_STYLUS_PRESSURE_SENSITIVITY,
                  MENU_ENUM_LABEL_VALUE_INPUT_STYLUS_PRESSURE_SENSITIVITY,
                  DEFAULT_INPUT_STYLUS_PRESSURE_SENSITIVITY,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            setting_ok_repr_actions(&(*list)[list_info->index - 1],
                  setting_action_ok_uint, setting_get_string_representation_max_users);
            (*list)[list_info->index - 1].detail.offset_by = 1;
            menu_settings_list_current_add_range(list, list_info, 1, 100, 1, true, true);
#endif
#ifdef HAVE_SDL3
      {
         /* Only meaningful when SDL3 is driving input and the device
          * actually has a screen keyboard to offer, the same way the
          * Android entries above are gated on the active input driver.
          * A gl+udev desktop build compiled with SDL3 support should
          * not show a toggle that does nothing. */
         if (     string_is_equal(input_driver_get_ident(), "sdl3")
               && input_osk_native_available())
            CONFIG_BOOL(
                  list, list_info,
                  &settings->bools.input_sdl3_system_keyboard,
                  MENU_ENUM_LABEL_INPUT_SDL3_SYSTEM_KEYBOARD,
                  MENU_ENUM_LABEL_VALUE_INPUT_SDL3_SYSTEM_KEYBOARD,
                  DEFAULT_INPUT_SDL3_SYSTEM_KEYBOARD,
                  MENU_ENUM_LABEL_VALUE_OFF,
                  MENU_ENUM_LABEL_VALUE_ON,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_NONE);
      }
#endif

            ADD_DESC(inp_desc_10);

         END_SUB_GROUP(list, list_info, parent_group);


            ADD_DESC(inp_desc_11);

         {
            /* Auto (0) uses gravity detection, only available on Android.
             * Non-Android defaults to 1 (0° neutral). */
#ifdef ANDROID
            unsigned orientation_default = 0;
#else
            unsigned orientation_default = 1;
#endif
            /* Descriptor holdout: runtime default value. */
            CONFIG_UINT(
                  list, list_info,
                  &settings->uints.input_sensor_orientation,
                  MENU_ENUM_LABEL_INPUT_SENSOR_ORIENTATION,
                  MENU_ENUM_LABEL_VALUE_INPUT_SENSOR_ORIENTATION,
                  orientation_default,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
         }
         (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_RADIO_BUTTONS;
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
#ifdef ANDROID
         menu_settings_list_current_add_range(list, list_info, 0, 4, 1.0, true, true);
#else
         menu_settings_list_current_add_range(list, list_info, 1, 4, 1.0, true, true);
#endif
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], &setting_get_string_representation_uint_sensor_orientation)

            ADD_DESC(inp_desc_12);


         START_SUB_GROUP(list, list_info, "Binds", &group_info, &subgroup_info, parent_group);

            ADD_DESC(inp_desc_13);

         if (settings_numbered_count(list_info, NULL,
                  MENU_ENUM_LABEL_INPUT_USER_1_BINDS, MAX_USERS))
         {
            unsigned user;
            struct screen_setting_labels pair;
            char binds_label[NAME_MAX_LENGTH];
            const char *val_input_user_binds =
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_USER_BINDS);

            pair.name = NULL;
            pair.label = NULL;
            setting_label_pool_init(&pair.block, *list, list_info);
            list_info->screen_labels = &pair;
            for (user = 0; user < MAX_USERS; user++)
            {
               snprintf(binds_label, sizeof(binds_label),
                     val_input_user_binds, user + 1);

               /* Descriptor holdout: dynamic runtime label through the ALT macro. */
               CONFIG_ACTION_ALT(
                     list, list_info,
                     msg_hash_to_str((enum msg_hash_enums)
                           (MENU_ENUM_LABEL_INPUT_USER_1_BINDS + user)),
                     binds_label,
                     &group_info,
                     &subgroup_info,
                     parent_group);
               (*list)[list_info->index - 1].ui_type        = ST_UI_TYPE_BIND_BUTTON;
               (*list)[list_info->index - 1].index_offset   = user;

               MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
                     (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_USER_1_BINDS + user));
            }
            list_info->screen_labels = NULL;
         }

         GROUP_END();

   }
}


static void settings_build_recording(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   recording_state_t *recording_st = recording_state_get_ptr();
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
         GROUP_STATE(MENU_ENUM_LABEL_VALUE_RECORDING_SETTINGS, MENU_ENUM_LABEL_RECORDING_SETTINGS);

            ADD_DESC(recording_desc_0);

            ADD_DESC(recording2_desc_0);

         /* Descriptor holdout: non-general read/write handler. */
         CONFIG_UINT(
            list, list_info,
            &settings->uints.streaming_mode,
            MENU_ENUM_LABEL_STREAMING_MODE,
            MENU_ENUM_LABEL_VALUE_STREAMING_MODE,
            STREAMING_MODE_TWITCH,
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
            setting_direction_actions(&(*list)[list_info->index - 1],
                  setting_uint_action_left_streaming_mode, setting_uint_action_right_streaming_mode,
                  setting_action_ok_uint, setting_get_string_representation_streaming_mode);
         menu_settings_list_current_add_range(list, list_info, 0, STREAMING_MODE_CUSTOM, 1, true, true);

         CONFIG_UINT(
            list, list_info,
            &settings->uints.video_stream_port,
            MENU_ENUM_LABEL_UDP_STREAM_PORT,
            MENU_ENUM_LABEL_VALUE_UDP_STREAM_PORT,
            RARCH_STREAM_DEFAULT_PORT,
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         (*list)[list_info->index - 1].detail.offset_by = 1;
         menu_settings_list_current_add_range(list, list_info, 1, 65536, 1, true, true);


            ADD_DESC(recording_desc_1);

            ADD_DESC(recording2_desc_1);

            ADD_DESC(recording_desc_2);

         /* Descriptor holdout: value target lives in recording_state,
          * outside settings_t. */
         CONFIG_DIR(
            list, list_info,
            recording_st->output_dir,
            sizeof(recording_st->output_dir),
            MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY,
            MENU_ENUM_LABEL_VALUE_RECORDING_OUTPUT_DIRECTORY,
            g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
            SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)

         END_SUB_GROUP(list, list_info, parent_group);

         START_SUB_GROUP(list, list_info, "Miscellaneous", &group_info, &subgroup_info, parent_group);

            ADD_DESC(recording_desc_3);

         GROUP_END();
   }
}

static void settings_build_input_hotkey(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         unsigned i;
         START_GROUP(list, list_info, &group_info,
               MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS_BEGIN_STR,
               parent_group);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info,
               parent_group);

         /* The bind map already owns the names needed by the index. */
         if (list_info->deferred)
         {
            struct setting_index *index = list_info->deferred;
            struct setting_index_run *run = &index->runs[index->count++];
            run->type = SETTING_RUN_HOTKEYS;
            run->at   = list_info->index;
            index->total += RARCH_BIND_LIST_END - RARCH_FIRST_META_KEY;
#ifndef HAVE_COMPANION_WIMP
            index->total--;
#endif
         }
         else
         for (i = RARCH_FIRST_META_KEY; i < RARCH_BIND_LIST_END; i++)
         {
            const struct input_bind_map *map = INPUT_CONFIG_BIND_MAP_GET(i);
#ifndef HAVE_COMPANION_WIMP
            if (i == RARCH_UI_COMPANION_TOGGLE)
               continue;
#endif
            /* Hotkey names and translations live in static tables.
             * Player bindings above always generate their names. */
            config_bind_alt(
                  list, list_info,
                  0,
                  map->base,
                  msg_hash_to_str(map->desc),
                  input_config_bind_def(0, i),
                  NULL, 0, NULL, 0, 0);
            (*list)[list_info->index - 1].ui_type        = ST_UI_TYPE_BIND_BUTTON;
            (*list)[list_info->index - 1].detail.bind_type      = i + MENU_SETTINGS_BIND_BEGIN;
            MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info,
                  (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_BEGIN + i));
         }

         /* entries and macros, a row a number: see menu_entry_text */
         for (i = 0; i < INPUT_ENTRY_ROWS; i++)
         {
            unsigned k;
            for (k = 0; k < 2; k++)
            {
               static const setting_actions_t callbacks[2] = {
                  { setting_generic_action_ok_linefeed, setting_entry_text_start,
                    setting_generic_action_ok_linefeed,
                    setting_entry_text_left, setting_entry_text_right,
                    setting_entry_text_change, NULL, setting_entry_text_repr },
                  { setting_generic_action_ok_linefeed, setting_entry_text_start,
                    setting_generic_action_ok_linefeed, NULL, NULL,
                    setting_macro_text_change, NULL, setting_macro_text_repr }
               };
               rarch_setting_t *row;
               if (!SETTINGS_LIST_APPEND(list, list_info))
                  break;
               row = &(*list)[list_info->index++];
               setting_init_string_value(row, ST_STRING, input_entry_keys[k][i],
                     k ? menu_entry_labels[i].macro : menu_entry_labels[i].combination,
                     k ? menu_macro_text[i] : menu_entry_text[i],
                     k ? sizeof(menu_macro_text[i]) : sizeof(menu_entry_text[i]), "");
               row->index_offset         = i + 1;
               row->ui_type              = ST_UI_TYPE_STRING_LINE_EDIT;
               row->flags                = SD_FLAG_ALLOW_INPUT
                     | SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION;
               row->actions              = &callbacks[k];
            }
         }

         /* what a combination does, picked from a list: not a row */
         input_entry_targets(menu_target_values, sizeof(menu_target_values));
         CONFIG_STRING_OPTIONS_BORROWED(
               list, list_info,
               menu_target_text, sizeof(menu_target_text),
               MENU_ENUM_LABEL_INPUT_COMBO_TARGET,
               MENU_ENUM_LABEL_VALUE_INPUT_COMBO_TARGET,
               "", menu_target_values,
               &group_info, &subgroup_info, parent_group,
               setting_entry_target_change, NULL);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], setting_entry_target_repr)

         /* how quickly it does it, picked from a list: not a row */
         CONFIG_STRING_OPTIONS_BORROWED(
               list, list_info,
               menu_hold_text, sizeof(menu_hold_text),
               MENU_ENUM_LABEL_INPUT_COMBO_HOLD,
               MENU_ENUM_LABEL_VALUE_INPUT_COMBO_HOLD,
               "0", menu_hold_values,
               &group_info, &subgroup_info, parent_group,
               setting_entry_hold_change, NULL);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], setting_entry_hold_repr)

         /* how long, after Hold For: not a row */
         CONFIG_STRING_OPTIONS_BORROWED(
               list, list_info,
               menu_time_text, sizeof(menu_time_text),
               MENU_ENUM_LABEL_INPUT_COMBO_HOLD_TIME,
               MENU_ENUM_LABEL_VALUE_INPUT_COMBO_HOLD_TIME,
               "10", menu_time_values,
               &group_info, &subgroup_info, parent_group,
               setting_entry_time_change, NULL);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], setting_entry_time_repr)

         /* how far in, after Press Depth: not a row */
         CONFIG_STRING_OPTIONS_BORROWED(
               list, list_info,
               menu_depth_text, sizeof(menu_depth_text),
               MENU_ENUM_LABEL_INPUT_COMBO_DEPTH,
               MENU_ENUM_LABEL_VALUE_INPUT_COMBO_DEPTH,
               "50", menu_depth_values,
               &group_info, &subgroup_info, parent_group,
               setting_entry_depth_change, NULL);
         SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], setting_entry_depth_repr)

         GROUP_END();

   }
}

static void settings_build_frame_throttling(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_FRAME_THROTTLE_SETTINGS, MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS);

            ADD_DESC(frame_throttli_desc_0);

            ADD_DESC(menu_frame_rate_desc);
            ADD_DESC(frame_throttli_desc_1);

#ifdef HAVE_RUNAHEAD
      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_UINT(
            list, list_info,
            &menu_state_get_ptr()->runahead_mode,
            MENU_ENUM_LABEL_RUNAHEAD_MODE,
            MENU_ENUM_LABEL_VALUE_RUNAHEAD_MODE,
            MENU_RUNAHEAD_MODE_OFF,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_COMBOBOX;
      setting_ok_repr_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_runahead_mode);
      SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], runahead_change_handler)
      menu_settings_list_current_add_range(list, list_info,
            MENU_RUNAHEAD_MODE_OFF, MENU_RUNAHEAD_MODE_LAST - 1, 1, true, true);

#ifdef HAVE_RUNAHEAD
      ADD_DESC(runahead_frames_desc);
#endif

ADD_DESC(frame_throttli_desc_2);

      CONFIG_UINT(
            list, list_info,
            &settings->uints.run_ahead_frames,
            MENU_ENUM_LABEL_PREEMPT_FRAMES,
            MENU_ENUM_LABEL_VALUE_PREEMPT_FRAMES,
            1,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_COMBOBOX;
      SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
      (*list)[list_info->index - 1].detail.offset_by = 1;
      SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], runahead_change_handler)
      menu_settings_list_current_add_range(list, list_info, 1, MAX_RUNAHEAD_FRAMES, 1, true, true);
#endif

#ifdef ANDROID
            ADD_DESC(frame_throttli_desc_3);
#endif
      GROUP_END();
   }
}

static void settings_build_onscreen_notifications(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ONSCREEN_DISPLAY_SETTINGS),
            parent_group);

      parent_group = MENU_ENUM_LABEL_ONSCREEN_DISPLAY_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "Notifications",
            &group_info,
            &subgroup_info,
            parent_group);

#ifdef HAVE_GFX_WIDGETS
                     ADD_DESC(osn_desc_0);

#if (defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
                     ADD_DESC(osn_desc_1);
#else
            ADD_DESC(widget_fs_desc);
      /* The fullscreen variant is an LV row and the LV float grammar
       * has no range or handler slots yet; until it grows them, the
       * customization stays here. The console/mobile row and the
       * windowed row carry their own. */
      SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
      menu_settings_list_current_add_range(list, list_info, 0.2, 5.0, 0.01, true, true);
#endif

#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
                     ADD_DESC(osn_desc_2);
#endif
#endif
                     ADD_DESC(osn_desc_3);

            ADD_DESC(onscreen_not2_desc_0);

                     ADD_DESC(osn_desc_4);

      END_SUB_GROUP(list, list_info, parent_group);
      START_SUB_GROUP(list, list_info, "Notification Views", &group_info, &subgroup_info, parent_group);

                     ADD_DESC(osn_desc_5);

      GROUP_END();
   }
}

#ifdef HAVE_OVERLAY
static int setting_overlay_preset_action_start(rarch_setting_t *setting)
{
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!setting || !setting->value.target.string)
      return -1;
   setting->value.target.string[0] = '\0';
   if (setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_PRESET)
      strlcpy(setting->value.target.string, OVERLAY_V2_BUILTIN_PATH, setting->size);
#ifdef RARCH_MOBILE
   else
      strlcpy(setting->value.target.string, OVERLAY_V2_OSK_PATH, setting->size);
#endif
   menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE
                  |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return 0;
}
#endif

static void settings_build_overlay(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_OVERLAY
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OVERLAY_SETTINGS),
            parent_group);

      parent_group = MENU_ENUM_LABEL_OVERLAY_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

      /* Descriptor holdout: change_handler poke; descriptor slot deferred to the single-source phase. */
      CONFIG_BOOL(
            list, list_info,
            &settings->bools.input_overlay_enable,
            MENU_ENUM_LABEL_INPUT_OVERLAY_ENABLE,
            MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_ENABLE,
            config_overlay_enable_default(),
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE
            );
      setting_bool_refresh_actions(&(*list)[list_info->index - 1]);
      SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], overlay_enable_toggle_change_handler)

      ADD_DESC(ovl_autoload_desc);

      if (video_driver_test_all_flags(GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED))
      {
            ADD_DESC(ovl_desc_0);
      }
      ADD_DESC(ovl_display_desc_0);

            ADD_DESC(ovl_desc_1);

            ADD_DESC(overlay2_desc_0);
            SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_overlay_preset_action_start)

            ADD_DESC(ovl_desc_2);

      ADD_DESC(ovl_eightway_desc_0);

            ADD_DESC(ovl_desc_3);

      GROUP_END();
#endif
   }
}

static void settings_build_osk_overlay(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_OVERLAY
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OSK_OVERLAY_SETTINGS),
            parent_group);

      parent_group = MENU_ENUM_LABEL_OVERLAY_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

            {
               /* The preset is the first of the rows */
               unsigned preset = list_info->index;
               ADD_DESC(osk_overlay_desc_0);
               SETTINGS_ACTION_SET(start, &(*list)[preset], setting_overlay_preset_action_start)
            }

      GROUP_END();
#endif
   }
}

static void settings_build_menu(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MENU_SETTINGS),
            parent_group);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_MENU_SETTINGS);

      parent_group = MENU_ENUM_LABEL_MENU_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

      if (   string_is_not_equal(settings->arrays.menu_driver, "rgui")
          && string_is_not_equal(settings->arrays.menu_driver, "ozone"))
      {
            ADD_DESC(menu2_desc_0);

            ADD_DESC(menu_desc_0);
      }

      if (   string_is_not_equal(settings->arrays.menu_driver, "rgui")
          && string_is_not_equal(settings->arrays.menu_driver, "xmb"))
      {
            ADD_DESC(menu_desc_1);
      }

      if (string_is_equal(settings->arrays.menu_driver, "xmb"))
      {
            ADD_DESC(menu_desc_2);
      }

            ADD_DESC(menu_desc_3);

#if (defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)) && !defined(_3DS)
      if (     memcmp(settings->arrays.menu_driver, "glui", 5) == 0
            || memcmp(settings->arrays.menu_driver, "xmb", 4) == 0
            || memcmp(settings->arrays.menu_driver, "ozone", 6) == 0)
      {
            ADD_DESC(menu_desc_4);
      }
#endif

            ADD_DESC(menu_desc_5);

      if (string_is_equal(settings->arrays.menu_driver, "rgui"))
      {
            ADD_DESC(menu_desc_6);

         if (video_driver_test_all_flags(GFX_CTX_FLAGS_MENU_FRAME_FILTERING))
         {
            ADD_DESC(menu_desc_7);
         }

#if !defined(DINGUX)
            ADD_DESC(menu_desc_8);
#endif

            ADD_DESC(menu_desc_9);

            ADD_DESC(menu2_desc_1);

         /* ps2 and sdl_dingux/sdl_rs90 gfx drivers do
          * not support menu framebuffer transparency */
         if (   !string_is_equal(settings->arrays.video_driver, "ps2")
             && !string_is_equal(settings->arrays.video_driver, "sdl_dingux")
             && !string_is_equal(settings->arrays.video_driver, "sdl_rs90"))
         {
            ADD_DESC(menu_desc_10);
         }

            ADD_DESC(menu_desc_11);
      }

#ifdef HAVE_PIX16
      if (string_is_equal(settings->arrays.menu_driver, "pix16"))
      {
            ADD_DESC(menu_pix16_desc);
      }
#endif

#if defined(HAVE_XMB) || defined (HAVE_OZONE)
      if (     string_is_equal(settings->arrays.menu_driver, "xmb")
            || string_is_equal(settings->arrays.menu_driver, "ozone"))
      {
            ADD_DESC(menu_desc_12);
         /* Only materialized lists need action overrides. */
         if (!list_info->deferred)
         {
#ifdef RARCH_MOBILE
            /* We don't want mobile users being able to switch this off. */
            setting_direction_actions(&(*list)[list_info->index - 1],
                  NULL, NULL,
                  NULL, NULL);
            SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], NULL)
#else
            setting_bool_refresh_actions(&(*list)[list_info->index - 1]);
#endif
         }
      }

      if (string_is_equal(settings->arrays.menu_driver, "xmb"))
      {
            ADD_DESC(menu_desc_13);
      }
#endif

            ADD_DESC(menu_desc_14);

            ADD_DESC(menu_desc_40);

      END_SUB_GROUP(list, list_info, parent_group);

      START_SUB_GROUP(list, list_info, "Navigation", &group_info, &subgroup_info, parent_group);

            ADD_DESC(menu_desc_15);

      END_SUB_GROUP(list, list_info, parent_group);
      START_SUB_GROUP(list, list_info, "Settings View", &group_info, &subgroup_info, parent_group);

            ADD_DESC(menu_desc_16);

            ADD_DESC(menu2_desc_2);

#ifdef HAVE_THREADS
            ADD_DESC(menu_desc_17);
#endif
      END_SUB_GROUP(list, list_info, parent_group);

      START_SUB_GROUP(list, list_info, "Display", &group_info, &subgroup_info, parent_group);

      /* > MaterialUI, XMB and Ozone all support menu scaling */
      if (     memcmp(settings->arrays.menu_driver, "glui", 5) == 0
            || memcmp(settings->arrays.menu_driver, "xmb", 4) == 0
            || memcmp(settings->arrays.menu_driver, "ozone", 6) == 0)
      {
            ADD_DESC(menu_desc_18);
      }

#ifdef HAVE_XMB
      if (string_is_equal(settings->arrays.menu_driver, "xmb"))
      {
         /* only XMB uses these values, don't show
          * them on other drivers. */
            ADD_DESC(menu_desc_19);

            ADD_DESC(menu2_desc_3);

            ADD_DESC(menu_desc_20);

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#ifdef HAVE_SHADERPIPELINE
         {
            gfx_ctx_flags_t flags;
            flags.flags     = 0;
            video_context_driver_get_flags(&flags);

            if (
                     BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_CG)
                  || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_HLSL))
            {
            ADD_DESC(menu_desc_21);
            }
         }
#endif
#endif

            ADD_DESC(menu_desc_22);
    }
#endif
      if (string_is_equal(settings->arrays.menu_driver, "ozone"))
      {
            ADD_DESC(menu_desc_23);
      }

            ADD_DESC(menu_desc_24);

#ifdef HAVE_LAKKA
            ADD_DESC(menu_quit_lakka_desc);
#elif !TARGET_OS_IPHONE
            ADD_DESC(menu_desc_25);
#endif

#if defined(HAVE_LAKKA) || defined(HAVE_ODROIDGO2)
            ADD_DESC(menu_desc_26);
#else
#if !TARGET_OS_IPHONE
         if (frontend_driver_has_fork())
            ADD_DESC(menu_desc_27);
#endif
#endif

            ADD_DESC(menu_desc_28);

            ADD_DESC(menu2_desc_4);

            ADD_DESC(menu_desc_29);

#ifdef HAVE_MATERIALUI
      if (string_is_equal(settings->arrays.menu_driver, "glui"))
      {
         /* only MaterialUI uses these values, don't show
          * them on other drivers. */
            ADD_DESC(menu_desc_30);
      }
#endif

#ifdef HAVE_OZONE
      if (string_is_equal(settings->arrays.menu_driver, "ozone"))
      {
            ADD_DESC(menu_desc_31);
            {
               /* The descriptor rows have no string-options kind:
                * find the color theme row by its enum, not by its
                * position in settings_def_ozone_sidebar.h. */
               int k = list_info->index - (int)ARRAY_SIZE(menu_desc_31);
               for (k = (k < 0) ? 0 : k; k < list_info->index; k++)
               {
                  if ((*list)[k].enum_idx == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME)
                  {
                     (*list)[k].type   = ST_STRING_OPTIONS;
                     (*list)[k].aux.values = ozone_color_theme_values + 1;
                     break;
                  }
               }
            }

            ADD_DESC(menu2_desc_5);

            ADD_DESC(menu_desc_32);
      }
#endif

            ADD_DESC(menu_desc_33);

      if (string_is_equal(settings->arrays.menu_driver, "rgui"))
      {
            ADD_DESC(menu_desc_34);
      }

      if (     memcmp(settings->arrays.menu_driver, "rgui", 5) == 0
            || memcmp(settings->arrays.menu_driver, "xmb", 4) == 0
            || memcmp(settings->arrays.menu_driver, "ozone", 6) == 0)
      {
            ADD_DESC(menu_desc_35);
      }

      if (   string_is_equal(settings->arrays.menu_driver, "xmb")
          || string_is_equal(settings->arrays.menu_driver, "ozone")
          || string_is_equal(settings->arrays.menu_driver, "rgui")
          || string_is_equal(settings->arrays.menu_driver, "glui"))
      {
         enum msg_hash_enums thumbnails_label_value;
         enum msg_hash_enums left_thumbnails_label_value;

         if (string_is_equal(settings->arrays.menu_driver, "rgui"))
         {
            thumbnails_label_value      = MENU_ENUM_LABEL_VALUE_THUMBNAILS_RGUI;
            left_thumbnails_label_value = MENU_ENUM_LABEL_VALUE_LEFT_THUMBNAILS_RGUI;
         }
         else if (string_is_equal(settings->arrays.menu_driver, "ozone"))
         {
            thumbnails_label_value      = MENU_ENUM_LABEL_VALUE_THUMBNAILS;
            left_thumbnails_label_value = MENU_ENUM_LABEL_VALUE_LEFT_THUMBNAILS_OZONE;
         }
         else if (string_is_equal(settings->arrays.menu_driver, "glui"))
         {
            thumbnails_label_value      = MENU_ENUM_LABEL_VALUE_THUMBNAILS_MATERIALUI;
            left_thumbnails_label_value = MENU_ENUM_LABEL_VALUE_LEFT_THUMBNAILS_MATERIALUI;
         }
         else
         {
            thumbnails_label_value      = MENU_ENUM_LABEL_VALUE_THUMBNAILS;
            left_thumbnails_label_value = MENU_ENUM_LABEL_VALUE_LEFT_THUMBNAILS;
         }

         /* Descriptor holdout: poke tail outside the descriptor grammar. */
         CONFIG_UINT(
               list, list_info,
               &settings->uints.gfx_thumbnails,
               MENU_ENUM_LABEL_THUMBNAILS,
               thumbnails_label_value,
               DEFAULT_GFX_THUMBNAILS_DEFAULT,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         setting_ok_repr_actions(&(*list)[list_info->index - 1],
               setting_action_ok_uint, setting_get_string_representation_uint_menu_thumbnails);
         menu_settings_list_current_add_range(list, list_info, 0, PLAYLIST_THUMBNAIL_MODE_LAST - PLAYLIST_THUMBNAIL_MODE_OFF - 1, 1, true, true);
         (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_RADIO_BUTTONS;

         CONFIG_UINT(
               list, list_info,
               &settings->uints.menu_left_thumbnails,
               MENU_ENUM_LABEL_LEFT_THUMBNAILS,
               left_thumbnails_label_value,
               DEFAULT_MENU_LEFT_THUMBNAILS_DEFAULT,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         setting_ok_repr_actions(&(*list)[list_info->index - 1],
               setting_action_ok_uint, setting_get_string_representation_uint_menu_thumbnails);
         menu_settings_list_current_add_range(list, list_info, 0, PLAYLIST_THUMBNAIL_MODE_LAST - PLAYLIST_THUMBNAIL_MODE_OFF - 1, 1, true, true);
         (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_RADIO_BUTTONS;
      }

      if (string_is_equal(settings->arrays.menu_driver, "xmb"))
      {
            ADD_DESC(menu_desc_36);

         CONFIG_UINT(
               list, list_info,
               &settings->uints.menu_xmb_thumbnail_scale_factor,
               MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR,
               MENU_ENUM_LABEL_VALUE_MENU_XMB_THUMBNAIL_SCALE_FACTOR,
               DEFAULT_XMB_THUMBNAIL_SCALE_FACTOR,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         (*list)[list_info->index - 1].detail.offset_by = 30;
         menu_settings_list_current_add_range(list, list_info, (*list)[list_info->index - 1].detail.offset_by, 100, 1, true, true);
      }

      if (     memcmp(settings->arrays.menu_driver, "glui", 5) == 0
            || memcmp(settings->arrays.menu_driver, "xmb", 4) == 0
            || memcmp(settings->arrays.menu_driver, "ozone", 6) == 0)
      {
            ADD_DESC(menu_desc_37);
      }

      if (string_is_equal(settings->arrays.menu_driver, "rgui"))
      {
            ADD_DESC(menu_desc_38);
      }

            ADD_DESC(menu_desc_39);


      GROUP_END();
   }
}

static void settings_build_power_management(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_POWER_MANAGEMENT_SETTINGS, MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS);

#ifdef ANDROID
            ADD_DESC(power_manageme_desc_0_s0);
#endif
#ifdef HAVE_LAKKA
            ADD_DESC(power_manageme_desc_0_s1);
#endif
#ifndef HAVE_LAKKA
      if (frontend_driver_has_gamemode())
            ADD_DESC(power_manageme_desc_1);
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
            ADD_DESC(power_manageme_desc_2);
#endif

      GROUP_END();
#endif

   }
}



#ifdef HAVE_TRANSLATE
static void settings_build_ai_service(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_AI_SERVICE_SETTINGS, MENU_ENUM_LABEL_AI_SERVICE_SETTINGS);

            ADD_DESC(ai_service_desc_0);

      CONFIG_STRING_OPTIONS_BORROWED(
            list, list_info,
            settings->arrays.ai_service_backend,
            sizeof(settings->arrays.ai_service_backend),
            MENU_ENUM_LABEL_AI_SERVICE_BACKEND,
            MENU_ENUM_LABEL_VALUE_AI_SERVICE_BACKEND,
            config_get_default_ai_service_backend(),
            config_get_ai_service_backend_options(),
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      setting_direction_actions(&(*list)[list_info->index - 1],
            setting_string_action_left_driver, setting_string_action_right_driver,
            setting_action_ok_uint, NULL);

      /* Descriptor holdout: poke tail outside the descriptor grammar. */
      CONFIG_STRING(
            list, list_info,
            settings->arrays.ai_service_url,
            sizeof(settings->arrays.ai_service_url),
            MENU_ENUM_LABEL_AI_SERVICE_URL,
            MENU_ENUM_LABEL_VALUE_AI_SERVICE_URL,
            DEFAULT_AI_SERVICE_URL,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

            ADD_DESC(ai_service_desc_1);


      GROUP_END();
   }
}
#endif

static void settings_build_user_interface(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_USER_INTERFACE_SETTINGS, MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS);

      {
         CONFIG_STRING_OPTIONS_BORROWED(
            list, list_info,
            settings->paths.app_icon,
            sizeof(settings->paths.app_icon),
            MENU_ENUM_LABEL_APPICON_SETTINGS,
            MENU_ENUM_LABEL_VALUE_APPICON_SETTINGS,
            "",
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_IS_DRIVER);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], setting_action_ok_uint)
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], appicon_change_handler)
      }

                     ADD_DESC(ui_desc_0);
#ifdef _3DS
      {
         u8 device_model = 0xFF;

         /* Only O3DS and O3DSXL support running in 'dual-framebuffer'
          * mode with the parallax barrier disabled
          * (i.e. these are the only platforms that can use
          * CTR_VIDEO_MODE_2D_400X240 and CTR_VIDEO_MODE_2D_800X240) */
         CFGU_GetSystemModel(&device_model); /* (0 = O3DS, 1 = O3DSXL, 2 = N3DS, 3 = 2DS, 4 = N3DSXL, 5 = N2DSXL) */

                  {
         /* NB: max depends on the runtime system model, so this table
          * cannot be 'static const' (the initializer is non-constant). */
         const setting_desc_t ui_desc_1[] = {
            SDESC_UINT_ROW_EX(video_3ds_display_mode, VIDEO_3DS_DISPLAY_MODE,
                  DEFAULT_VIDEO_3DS_DISPLAY_MODE,
                  SD_FLAG_NONE, SDESC_RANGE_MINMAX, 0,
                  0, CTR_VIDEO_MODE_LAST - ((device_model != 3) ? 1 : 3), 1, 0,
                  SDX_OK_setting_action_ok_uint, setting_get_string_representation_uint_video_3ds_display_mode,
                  SDX_START_NULL, SDX_SELECT_NULL, SDX_LEFT_NULL, SDX_RIGHT_NULL, 0),
         };
         ADD_DESC(ui_desc_1);
      }
      }

      /* Descriptor holdout: change_handler poke; descriptor slot deferred to the single-source phase. */
      CONFIG_BOOL(
            list, list_info,
            &settings->bools.new3ds_speedup_enable,
            MENU_ENUM_LABEL_NEW3DS_SPEEDUP_ENABLE,
            MENU_ENUM_LABEL_VALUE_NEW3DS_SPEEDUP_ENABLE,
            DEFAULT_NEW_3DS_SPEEDUP_ENABLE,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_CMD_APPLY_AUTO);
      SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], new3ds_speedup_change_handler)

                     ADD_DESC(ui_desc_2);
#ifdef CONSOLE_LOG
      MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, CMD_EVENT_REINIT_FROM_TOGGLE);
#endif

      /* Descriptor holdout: runtime default value. */
      CONFIG_DIR(
            list, list_info,
            settings->paths.directory_bottom_assets,
            sizeof(settings->paths.directory_bottom_assets),
            MENU_ENUM_LABEL_BOTTOM_ASSETS_DIRECTORY,
            MENU_ENUM_LABEL_VALUE_BOTTOM_ASSETS_DIRECTORY,
            g_defaults.dirs[DEFAULT_DIR_BOTTOM_ASSETS],
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)
      MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, CMD_EVENT_REINIT);

                     ADD_DESC(ui_desc_3);
#endif

#ifdef HAVE_NETWORKING
                     ADD_DESC(ui_desc_4);

#if !defined(HAVE_LAKKA)
                     ADD_DESC(ui_desc_5);
#endif
#endif

#ifdef HAVE_MIST
                     ADD_DESC(ui_desc_6);
#endif

                     ADD_DESC(ui_desc_7);

#ifdef HAVE_MIST
                     ADD_DESC(ui_desc_8);
#endif

#ifdef HAVE_SMBCLIENT
                     ADD_DESC(ui_desc_9);
#endif

                     ADD_DESC(ui_desc_10);

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
      {
         gfx_ctx_flags_t flags;
         flags.flags     = 0;
         video_context_driver_get_flags(&flags);

         if (
                  BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG)
               || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL)
               || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_CG)
               || BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_HLSL))
         {
                           ADD_DESC(ui_desc_11);
         }
      }
#endif

                     ADD_DESC(ui_desc_12);
      /* Descriptor holdout: poke tail outside the descriptor grammar. */
      ADD_DESC(menu_scroll_fast_desc);

ADD_DESC(ui_desc_13);
      GROUP_END();
   }
}

static void settings_build_playlist(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            MENU_ENUM_LABEL_PLAYLIST_SETTINGS_BEGIN_STR,
            parent_group);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ADVANCED);

      parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "History", &group_info, &subgroup_info, parent_group);

                     ADD_DESC(pl_desc_0);

      END_SUB_GROUP(list, list_info, parent_group);

      START_SUB_GROUP(list, list_info, "Playlist", &group_info, &subgroup_info, parent_group);

      /* Favourites size is traditionally associated with
       * history size, but they are in fact unrelated. We
       * therefore place this entry outside the "History"
       * sub group. */
                     ADD_DESC(pl_desc_1);

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
      if (   string_is_equal(settings->arrays.menu_driver, "xmb")
          || string_is_equal(settings->arrays.menu_driver, "ozone"))
      {
                        ADD_DESC(pl_desc_2);
      }
#endif
                     ADD_DESC(pl_desc_3);

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
      if (   string_is_equal(settings->arrays.menu_driver, "ozone")
          || string_is_equal(settings->arrays.menu_driver, "xmb"))
      {
                        ADD_DESC(pl_desc_4);
      }
#endif

      GROUP_END();
   }
}

static void settings_build_cheevos(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CHEEVOS
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_CHEEVOS_SETTINGS, MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS);

      /* Descriptor holdout: non-general read/write handler. */
      CONFIG_BOOL(
            list, list_info,
            &settings->bools.cheevos_enable,
            MENU_ENUM_LABEL_CHEEVOS_ENABLE,
            MENU_ENUM_LABEL_VALUE_CHEEVOS_ENABLE,
            DEFAULT_CHEEVOS_ENABLE,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            achievement_hardcore_mode_write_handler, /* re-evaluate whether hardcore is enabled */
            general_read_handler,
            SD_FLAG_NONE
            );
      setting_bool_refresh_actions(&(*list)[list_info->index - 1]);

            ADD_DESC(cheevos_desc_0);

      CONFIG_BOOL(
            list, list_info,
            &settings->bools.cheevos_hardcore_mode_enable,
            MENU_ENUM_LABEL_CHEEVOS_HARDCORE_MODE_ENABLE,
            MENU_ENUM_LABEL_VALUE_CHEEVOS_HARDCORE_MODE_ENABLE,
            true,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            achievement_hardcore_mode_write_handler,
            general_read_handler,
            SD_FLAG_NONE
            );
      MENU_SETTINGS_LIST_CURRENT_ADD_CMD(list, list_info, CMD_EVENT_CHEEVOS_HARDCORE_MODE_TOGGLE);

      GROUP_END();
#endif
   }
}

static void settings_build_cheevos_appearance(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CHEEVOS
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_SETTINGS, MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS);

#ifdef HAVE_GFX_WIDGETS
      CONFIG_UINT(
         list, list_info,
         &settings->uints.cheevos_appearance_anchor,
         MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_ANCHOR,
         MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_ANCHOR,
         DEFAULT_CHEEVOS_APPEARANCE_ANCHOR,
         &group_info,
         &subgroup_info,
         parent_group,
         cheevos_appearance_write_handler,
         general_read_handler);
      setting_uint_refresh_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_uint_cheevos_appearance_anchor);
      menu_settings_list_current_add_range(list, list_info, 0, CHEEVOS_APPEARANCE_ANCHOR_LAST - 1, 1, true, true);
      (*list)[list_info->index - 1].ui_type = ST_UI_TYPE_UINT_COMBOBOX;

      CONFIG_BOOL(
         list, list_info,
         &settings->bools.cheevos_appearance_padding_auto,
         MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_AUTO,
         MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_PADDING_AUTO,
         true,
         MENU_ENUM_LABEL_VALUE_OFF,
         MENU_ENUM_LABEL_VALUE_ON,
         &group_info,
         &subgroup_info,
         parent_group,
         cheevos_appearance_write_handler,
         general_read_handler,
         SD_FLAG_NONE
      );
      setting_bool_refresh_actions(&(*list)[list_info->index - 1]);

      CONFIG_FLOAT(
         list, list_info,
         &settings->floats.cheevos_appearance_padding_h,
         MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_H,
         MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_PADDING_H,
         DEFAULT_CHEEVOS_APPEARANCE_PADDING_H,
         SETTING_FMT_2,
         &group_info,
         &subgroup_info,
         parent_group,
         cheevos_appearance_write_handler,
         general_read_handler
      );
      menu_settings_list_current_add_range(list, list_info, 0.0, 0.5, 0.01, true, true);

      CONFIG_FLOAT(
         list, list_info,
         &settings->floats.cheevos_appearance_padding_v,
         MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_V,
         MENU_ENUM_LABEL_VALUE_CHEEVOS_APPEARANCE_PADDING_V,
         DEFAULT_CHEEVOS_APPEARANCE_PADDING_V,
         SETTING_FMT_2,
         &group_info,
         &subgroup_info,
         parent_group,
         cheevos_appearance_write_handler,
         general_read_handler
      );
      menu_settings_list_current_add_range(list, list_info, 0.0, 0.5, 0.01, true, true);
#endif

      GROUP_END();
#endif
   }
}

static void settings_build_cheevos_visibility(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
#ifdef HAVE_CHEEVOS
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_CHEEVOS_VISIBILITY_SETTINGS, MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SETTINGS);

                     ADD_DESC(chv_desc_0);

      CONFIG_BOOL(
         list, list_info,
         &settings->bools.cheevos_visibility_lboard_trackers,
         MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_TRACKERS,
         MENU_ENUM_LABEL_VALUE_CHEEVOS_VISIBILITY_LBOARD_TRACKERS,
         DEFAULT_CHEEVOS_VISIBILITY_LBOARD_TRACKERS,
         MENU_ENUM_LABEL_VALUE_OFF,
         MENU_ENUM_LABEL_VALUE_ON,
         &group_info,
         &subgroup_info,
         parent_group,
         achievement_leaderboard_trackers_enabled_write_handler,
         general_read_handler,
         SD_FLAG_NONE
      );

                     ADD_DESC(chv_desc_1);


      GROUP_END();
#endif
   }
}

static void settings_build_core_updater(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_CORE_UPDATER_SETTINGS, MENU_ENUM_LABEL_UPDATER_SETTINGS);
#ifdef HAVE_NETWORKING

#ifdef HAVE_UPDATE_CORES
#if defined(ANDROID)
      /* Play Store builds do not fetch cores
       * from the buildbot */
      if (!play_feature_delivery_enabled())
#endif
      {

         /* Descriptor holdout: poke tail outside the descriptor grammar. */
         CONFIG_STRING(
               list, list_info,
               settings->paths.network_buildbot_url,
               sizeof(settings->paths.network_buildbot_url),
               MENU_ENUM_LABEL_CORE_UPDATER_BUILDBOT_URL,
               MENU_ENUM_LABEL_VALUE_CORE_UPDATER_BUILDBOT_URL,
               DEFAULT_BUILDBOT_SERVER_URL,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);

         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
         (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)
      }
#endif

      CONFIG_STRING(
            list, list_info,
            settings->paths.network_buildbot_assets_url,
            sizeof(settings->paths.network_buildbot_assets_url),
            MENU_ENUM_LABEL_BUILDBOT_ASSETS_URL,
            MENU_ENUM_LABEL_VALUE_BUILDBOT_ASSETS_URL,
            DEFAULT_BUILDBOT_ASSETS_SERVER_URL,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

            ADD_DESC(core_updater_desc_0);

#ifdef HAVE_UPDATE_CORES
            ADD_DESC(core_updater_desc_1);

#if defined(ANDROID)
      /* Play Store builds do not support automatic
       * core backups */
      if (!play_feature_delivery_enabled())
#endif
      {
            ADD_DESC(core_updater_desc_2);

            CONFIG_UINT(
                  list, list_info,
                  &settings->uints.core_updater_auto_backup_history_size,
                  MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE,
                  MENU_ENUM_LABEL_VALUE_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE,
                  DEFAULT_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler);
            (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_COMBOBOX;
            SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
            (*list)[list_info->index - 1].detail.offset_by = 1;
            menu_settings_list_current_add_range(list, list_info, (*list)[list_info->index - 1].detail.offset_by, 500, 1, true, true);
      }
#endif
#endif
      GROUP_END();
   }
}

#ifdef HAVE_NETWORKING
/* The key prefix stays in scratch across users. Both groups share the
 * same row-owned blocks, including the tail of the last device block. */
static void setting_network_labels(struct screen_setting_labels *pair,
      size_t prefix, const char *format, unsigned number)
{
   size_t limit = sizeof(pair->scratch) / 2;
   pair->name = pair->scratch;
   pair->label = pair->scratch + limit;
   pair->name_size = prefix + setting_number_digits(pair->name + prefix,
         limit - prefix, number) + 1;
   setting_format_numbered_label(pair, format, number);
}
#endif

static void settings_build_netplay(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETWORK_SETTINGS),
            parent_group);

      parent_group = MENU_ENUM_LABEL_NETWORK_SETTINGS_STR;

#ifdef HAVE_SMBCLIENT
      if (settings->bools.settings_show_smb_client)
      {
            ADD_DESC(np_desc_0);
      }
#endif

      START_SUB_GROUP(list, list_info, "Netplay", &group_info, &subgroup_info, parent_group);

      {
#if defined(HAVE_NETWORKING)
         unsigned user, devices;
         const char *dev_req_format = msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_NETPLAY_REQUEST_DEVICE_I);
         /* The internal key ends in %u. Only the display text is translated. */
         enum { dev_prefix_len = sizeof(MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_I_STR)
               - sizeof("%u") };
         struct screen_setting_labels pair;

            ADD_DESC(np_desc_1);

         /* Descriptor holdout: poke tail outside the descriptor grammar. */
         CONFIG_STRING(
               list, list_info,
               settings->arrays.netplay_mitm_server,
               sizeof(settings->arrays.netplay_mitm_server),
               MENU_ENUM_LABEL_NETPLAY_MITM_SERVER,
               MENU_ENUM_LABEL_VALUE_NETPLAY_MITM_SERVER,
               DEFAULT_NETPLAY_MITM_SERVER,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)
      setting_direction_actions(&(*list)[list_info->index - 1],
            setting_string_action_left_netplay_mitm_server, setting_string_action_right_netplay_mitm_server,
            setting_string_action_ok_netplay_mitm_server, setting_get_string_representation_netplay_mitm_server);

            ADD_DESC(netplay2_desc_0);

            ADD_DESC(np_desc_2);

            ADD_DESC(netplay2_desc_1);

            ADD_DESC(np_desc_3);

         /* Descriptor holdout: value target outside settings_t. */
         CONFIG_INT(
               list, list_info,
               (int *) &settings->uints.netplay_input_latency_frames_min,
               MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_MIN,
               MENU_ENUM_LABEL_VALUE_NETPLAY_INPUT_LATENCY_FRAMES_MIN,
               0,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_SPINBOX;
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         menu_settings_list_current_add_range(list, list_info, 0, 15, 1, true, true);

         CONFIG_INT(
               list, list_info,
               (int *) &settings->uints.netplay_input_latency_frames_range,
               MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_RANGE,
               MENU_ENUM_LABEL_VALUE_NETPLAY_INPUT_LATENCY_FRAMES_RANGE,
               0,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         (*list)[list_info->index - 1].ui_type   = ST_UI_TYPE_UINT_SPINBOX;
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         menu_settings_list_current_add_range(list, list_info, 0, 15, 1, true, true);

            ADD_DESC(np_desc_4);

         /* Keep the common case in the same allocation as the rows.
          * Long translations can still use separate owned blocks. */
         setting_label_pool_init(&pair.block, *list, list_info);
         pair.block.block_size = 384;
         list_info->screen_labels = &pair;
         memcpy(pair.scratch, MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_I_STR,
               dev_prefix_len);
         devices = settings_numbered_count(list_info,
               MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_I_STR,
               MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_1, MAX_USERS);
         for (user = 0; user < devices; user++)
         {
            setting_network_labels(&pair, dev_prefix_len, dev_req_format, user + 1);
            /* Descriptor holdout: dynamic runtime label through the ALT macro. */
            CONFIG_BOOL_ALT(
                  list, list_info,
                  &settings->bools.netplay_request_devices[user],
                  pair.name,
                  pair.label,
                  false,
                  MENU_ENUM_LABEL_VALUE_NO,
                  MENU_ENUM_LABEL_VALUE_YES,
                  &group_info,
                  &subgroup_info,
                  parent_group,
                  general_write_handler,
                  general_read_handler,
                  SD_FLAG_ADVANCED);
            MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, (enum msg_hash_enums)(MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICE_1 + user));
         }
         list_info->screen_labels = NULL;

         END_SUB_GROUP(list, list_info, parent_group);

         START_SUB_GROUP(
               list,
               list_info,
               "Miscellaneous",
               &group_info,
               &subgroup_info,
               parent_group);

#if defined(HAVE_NETWORK_CMD)
            ADD_DESC(np_desc_5);

         /* Descriptor holdout: non-general read/write handler. */
         CONFIG_UINT(
               list, list_info,
               &settings->uints.network_cmd_port,
               MENU_ENUM_LABEL_NETWORK_CMD_PORT,
               MENU_ENUM_LABEL_VALUE_NETWORK_CMD_PORT,
               DEFAULT_NETWORK_CMD_PORT,
               &group_info,
               &subgroup_info,
               parent_group,
               NULL,
               NULL);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         (*list)[list_info->index - 1].detail.offset_by = 1;
         menu_settings_list_current_add_range(list, list_info, 0, 65535, 1, true, true);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ADVANCED);

            ADD_DESC(np_desc_6);

         CONFIG_UINT(
               list, list_info,
               &settings->uints.network_remote_base_port,
               MENU_ENUM_LABEL_NETWORK_REMOTE_PORT,
               MENU_ENUM_LABEL_VALUE_NETWORK_REMOTE_PORT,
               DEFAULT_NETWORK_REMOTE_BASE_PORT,
               &group_info,
               &subgroup_info,
               parent_group,
               NULL,
               NULL);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint)
         (*list)[list_info->index - 1].detail.offset_by = 1;
         menu_settings_list_current_add_range(list, list_info, 0, 65535, 1, true, true);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ADVANCED);

         /* TODO/FIXME - add enum_idx */
         {
            unsigned max_users                    = settings->uints.input_max_users;
            enum { base_len = sizeof(MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE_STR) - 1,
                   prefix_len = base_len + sizeof("_user_p") - 1 };
            const char *val_network_remote_enable =
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NETWORK_USER_REMOTE_ENABLE);
            if (max_users > MAX_USERS)
               max_users = MAX_USERS;
            list_info->screen_labels = &pair;
            memcpy(pair.scratch, MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE_STR, base_len);
            memcpy(pair.scratch + base_len, "_user_p", sizeof("_user_p") - 1);
            max_users = settings_numbered_count(list_info,
                  MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE_STR,
                  MENU_ENUM_LABEL_NETWORK_REMOTE_USER_1_ENABLE, max_users);
            for (user = 0; user < max_users; user++)
            {
               setting_network_labels(&pair, prefix_len, val_network_remote_enable,
                     user + 1);

               /* Descriptor holdout: dynamic runtime label through the ALT macro. */
               CONFIG_BOOL_ALT(
                     list, list_info,
                     &settings->bools.network_remote_enable_user[user],
                     /* todo: figure out this value, it's working fine but I don't think this is correct */
                     pair.name,
                     pair.label,
                     false,
                     MENU_ENUM_LABEL_VALUE_OFF,
                     MENU_ENUM_LABEL_VALUE_ON,
                     &group_info,
                     &subgroup_info,
                     parent_group,
                     general_write_handler,
                     general_read_handler,
                     SD_FLAG_ADVANCED);
               MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, (enum msg_hash_enums)(MENU_ENUM_LABEL_NETWORK_REMOTE_USER_1_ENABLE + user));
            }
            list_info->screen_labels = NULL;
         }

            ADD_DESC(np_desc_7);
#endif
            ADD_DESC(np_desc_8);
#endif
      }
      GROUP_END();
   }
}

static void settings_build_lakka_services(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

#if defined(HAVE_LAKKA)
         START_GROUP(list, list_info, &group_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LAKKA_SERVICES),
               parent_group);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LAKKA_SERVICES),
               &group_info, &subgroup_info, parent_group);
         /* Descriptor holdout: change_handler poke; descriptor slot deferred to the single-source phase. */
         CONFIG_BOOL(
               list, list_info,
               &settings->bools.ssh_enable,
               MENU_ENUM_LABEL_SSH_ENABLE,
               MENU_ENUM_LABEL_VALUE_SSH_ENABLE,
               true,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], ssh_enable_toggle_change_handler)

         CONFIG_BOOL(
               list, list_info,
               &settings->bools.samba_enable,
               MENU_ENUM_LABEL_SAMBA_ENABLE,
               MENU_ENUM_LABEL_VALUE_SAMBA_ENABLE,
               true,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], samba_enable_toggle_change_handler)

#ifdef HAVE_BLUETOOTH
         CONFIG_BOOL(
               list, list_info,
               &settings->bools.bluetooth_enable,
               MENU_ENUM_LABEL_BLUETOOTH_ENABLE,
               MENU_ENUM_LABEL_VALUE_BLUETOOTH_ENABLE,
               true,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], bluetooth_enable_toggle_change_handler)
#endif
#ifdef HAVE_WIFI
         CONFIG_BOOL(
               list, list_info,
               &settings->bools.localap_enable,
               MENU_ENUM_LABEL_LOCALAP_ENABLE,
               MENU_ENUM_LABEL_VALUE_LOCALAP_ENABLE,
               true,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], localap_enable_toggle_change_handler)
#endif

#ifdef HAVE_RETROFLAG
         CONFIG_BOOL(
               list, list_info,
               &settings->bools.safeshutdown_enable,
               MENU_ENUM_LABEL_SAFESHUTDOWN_ENABLE,
               MENU_ENUM_LABEL_VALUE_SAFESHUTDOWN_ENABLE,
               true,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], safeshutdown_enable_toggle_change_handler)
#endif

         CONFIG_STRING_OPTIONS(
               list, list_info,
               settings->arrays.timezone,
               sizeof(settings->arrays.timezone),
               MENU_ENUM_LABEL_TIMEZONE,
               MENU_ENUM_LABEL_VALUE_TIMEZONE,
               DEFAULT_TIMEZONE,
               config_get_all_timezones(),
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_IS_DRIVER);
         SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], setting_action_ok_uint)
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], timezone_change_handler)

         GROUP_END();
#endif

   }
}

#ifdef HAVE_LAKKA_SWITCH
static void settings_build_lakka_switch_options(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {

         START_GROUP(list, list_info, &group_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LAKKA_SWITCH_OPTIONS),
               parent_group);

         parent_group = MENU_ENUM_LABEL_SETTINGS_STR;

         START_SUB_GROUP(list, list_info,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LAKKA_SWITCH_OPTIONS),
               &group_info, &subgroup_info, parent_group);

         CONFIG_BOOL(
               list, list_info,
               &settings->bools.switch_oc,
               MENU_ENUM_LABEL_SWITCH_OC_ENABLE,
               MENU_ENUM_LABEL_VALUE_SWITCH_OC_ENABLE,
               DEFAULT_SWITCH_OC,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], switch_oc_enable_toggle_change_handler)

         CONFIG_BOOL(
               list, list_info,
               &settings->bools.switch_cec,
               MENU_ENUM_LABEL_SWITCH_CEC_ENABLE,
               MENU_ENUM_LABEL_VALUE_SWITCH_CEC_ENABLE,
               DEFAULT_SWITCH_CEC,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], switch_cec_enable_toggle_change_handler)

         CONFIG_BOOL(
               list, list_info,
               &settings->bools.bluetooth_ertm_disable,
               MENU_ENUM_LABEL_BLUETOOTH_ERTM_DISABLE,
               MENU_ENUM_LABEL_VALUE_BLUETOOTH_ERTM_DISABLE,
               DEFAULT_BLUETOOTH_ERTM,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         SETTINGS_ACTION_SET(change, &(*list)[list_info->index - 1], bluetooth_ertm_disable_toggle_change_handler)

         CONFIG_BOOL(
               list, list_info,
               &settings->bools.reboot_force_self_on_update,
               MENU_ENUM_LABEL_REBOOT_FORCE_SELF_ON_UPDATE,
               MENU_ENUM_LABEL_VALUE_REBOOT_FORCE_SELF_ON_UPDATE,
               DEFAULT_REBOOT_FORCE_SELF_ON_UPDATE,
               MENU_ENUM_LABEL_VALUE_OFF,
               MENU_ENUM_LABEL_VALUE_ON,
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler,
               SD_FLAG_NONE);
         GROUP_END();

   }
}
#endif

static void settings_build_user(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_USER_SETTINGS, MENU_ENUM_LABEL_USER_SETTINGS);

            ADD_DESC(user_desc_0);

            ADD_DESC(user2_desc_0);

#ifdef HAVE_LANGEXTRA
      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_UINT(
            list, list_info,
            msg_hash_get_uint(MSG_HASH_USER_LANGUAGE),
            MENU_ENUM_LABEL_USER_LANGUAGE,
            MENU_ENUM_LABEL_VALUE_USER_LANGUAGE,
            DEFAULT_USER_LANGUAGE,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      menu_settings_list_current_add_range(
            list,
            list_info,
            0,
            RETRO_LANGUAGE_LAST-1,
            1,
            true,
            true);
      setting_uint_refresh_actions(&(*list)[list_info->index - 1],
            setting_action_ok_uint, setting_get_string_representation_uint_user_language);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_UINT_COMBOBOX;
#endif

#ifdef HAVE_GAME_AI
            ADD_DESC(user_desc_1);
#endif

      GROUP_END();
   }
}

static void settings_build_user_accounts(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_ACCOUNTS_LIST_END, MENU_ENUM_LABEL_SETTINGS);

#ifdef HAVE_CHEEVOS
            ADD_DESC(user_accounts_desc_0_s0);
#endif
#ifdef HAVE_NETWORKING
#if !TARGET_OS_IPHONE
            ADD_DESC(user_accounts_desc_0_s1);
#endif
#endif
      GROUP_END();
   }
}

static void settings_build_user_accounts_youtube(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_ACCOUNTS_YOUTUBE, MENU_ENUM_LABEL_SETTINGS);

      /* Descriptor holdout: non-general read/write handler. */
      CONFIG_STRING(
            list, list_info,
            settings->arrays.youtube_stream_key,
            sizeof(settings->arrays.youtube_stream_key),
            MENU_ENUM_LABEL_YOUTUBE_STREAM_KEY,
            MENU_ENUM_LABEL_VALUE_YOUTUBE_STREAM_KEY,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      GROUP_END();
   }
}

static void settings_build_user_accounts_twitch(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_ACCOUNTS_TWITCH, MENU_ENUM_LABEL_SETTINGS);

      CONFIG_STRING(
            list, list_info,
            settings->arrays.twitch_stream_key,
            sizeof(settings->arrays.twitch_stream_key),
            MENU_ENUM_LABEL_TWITCH_STREAM_KEY,
            MENU_ENUM_LABEL_VALUE_TWITCH_STREAM_KEY,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      GROUP_END();
   }
}

static void settings_build_user_accounts_facebook(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_ACCOUNTS_FACEBOOK, MENU_ENUM_LABEL_SETTINGS);

      CONFIG_STRING(
            list, list_info,
            settings->arrays.facebook_stream_key,
            sizeof(settings->arrays.facebook_stream_key),
            MENU_ENUM_LABEL_FACEBOOK_STREAM_KEY,
            MENU_ENUM_LABEL_VALUE_FACEBOOK_STREAM_KEY,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      GROUP_END();
   }
}

static void settings_build_user_accounts_kick(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_ACCOUNTS_KICK, MENU_ENUM_LABEL_SETTINGS);

      CONFIG_STRING(
            list, list_info,
            settings->arrays.kick_stream_key,
            sizeof(settings->arrays.kick_stream_key),
            MENU_ENUM_LABEL_KICK_STREAM_KEY,
            MENU_ENUM_LABEL_VALUE_KICK_STREAM_KEY,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            update_streaming_url_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      GROUP_END();
   }
}


static void settings_build_directory(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   recording_state_t *recording_st = recording_state_get_ptr();
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DIRECTORY_SETTINGS),
            parent_group);
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, MENU_ENUM_LABEL_DIRECTORY_SETTINGS);

      parent_group = MENU_ENUM_LABEL_DIRECTORY_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);

                     ADD_DESC(dir_desc_0);
                     ADD_DESC(nfc_tag_desc);
      if (string_is_not_equal(settings->arrays.record_driver, "null"))
      {
         /* Descriptor holdout: value target outside settings_t. */
         CONFIG_DIR(
               list, list_info,
               recording_st->output_dir,
               sizeof(recording_st->output_dir),
               MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY,
               MENU_ENUM_LABEL_VALUE_RECORDING_OUTPUT_DIRECTORY,
               g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)

         CONFIG_DIR(
               list, list_info,
               recording_st->config_dir,
               sizeof(recording_st->config_dir),
               MENU_ENUM_LABEL_RECORDING_CONFIG_DIRECTORY,
               MENU_ENUM_LABEL_VALUE_RECORDING_CONFIG_DIRECTORY,
               g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG],
               &group_info,
               &subgroup_info,
               parent_group,
               general_write_handler,
               general_read_handler);
         SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)
      }
            ADD_DESC(dir_desc_1);

      /* Descriptor holdouts: value targets resolved through
       * dir_get_ptr() at runtime, outside settings_t. */
      CONFIG_DIR(
            list, list_info,
            dir_get_ptr(RARCH_DIR_SAVEFILE),
            dir_get_size(RARCH_DIR_SAVEFILE),
            MENU_ENUM_LABEL_SAVEFILE_DIRECTORY,
            MENU_ENUM_LABEL_VALUE_SAVEFILE_DIRECTORY,
            g_defaults.dirs[DEFAULT_DIR_SRAM],
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)

      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_DIR(
            list, list_info,
            dir_get_ptr(RARCH_DIR_SAVESTATE),
            dir_get_size(RARCH_DIR_SAVESTATE),
            MENU_ENUM_LABEL_SAVESTATE_DIRECTORY,
            MENU_ENUM_LABEL_VALUE_SAVESTATE_DIRECTORY,
            g_defaults.dirs[DEFAULT_DIR_SAVESTATE],
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], directory_action_start_generic)

                     ADD_DESC(dir_desc_2);

      GROUP_END();
   }
}

static void settings_build_privacy(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRIVACY_SETTINGS), parent_group);

      parent_group = MENU_ENUM_LABEL_PRIVACY_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State",
            &group_info, &subgroup_info, parent_group);

      /* Settings > Camera offers these whatever the driver, so a
       * driver can be picked and the camera allowed together */
            ADD_DESC(privacy_desc_0);

#ifdef HAVE_DISCORD
            ADD_DESC(privacy_desc_1);
#endif
      if (string_is_not_equal(settings->arrays.location_driver, "null"))
      {
            ADD_DESC(privacy_desc_2);
      }

      GROUP_END();
   }
}

static void settings_build_midi(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MIDI_SETTINGS), parent_group);

      parent_group = MENU_ENUM_LABEL_MIDI_SETTINGS_STR;

      START_SUB_GROUP(list, list_info, "State",
            &group_info, &subgroup_info, parent_group);

#if !defined(RARCH_CONSOLE)
            ADD_DESC(midi_devices_desc_0);

            ADD_DESC(midi_desc_0);
#endif

      GROUP_END();
   }
}

static void settings_build_manual_content_scan(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      START_GROUP(list, list_info, &group_info,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_LIST), parent_group);

      parent_group = MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST_STR;

      START_SUB_GROUP(list, list_info, "State",
            &group_info, &subgroup_info, parent_group);

      /* Descriptor holdout: value target outside settings_t. */
      CONFIG_STRING(
            list, list_info,
            manual_content_scan_get_system_name_custom_ptr(),
            manual_content_scan_get_system_name_custom_size(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME_CUSTOM,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_SYSTEM_NAME_CUSTOM,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_omit_db_ref_ptr(),
            MENU_ENUM_LABEL_SCAN_OMIT_DB_REF,
            MENU_ENUM_LABEL_VALUE_SCAN_OMIT_DB_REF,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);

      CONFIG_STRING(
            list, list_info,
            manual_content_scan_get_file_exts_custom_ptr(),
            manual_content_scan_get_file_exts_custom_size(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_FILE_EXTS,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_FILE_EXTS,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      (*list)[list_info->index - 1].ui_type       = ST_UI_TYPE_STRING_LINE_EDIT;
      SETTINGS_ACTION_SET(start, &(*list)[list_info->index - 1], setting_generic_action_start_default)

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_search_recursively_ptr(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SEARCH_RECURSIVELY,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_SEARCH_RECURSIVELY,
            true,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);
      setting_bool_refresh_actions(&(*list)[list_info->index - 1]);

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_search_archives_ptr(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SEARCH_ARCHIVES,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_SEARCH_ARCHIVES,
            true,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);

      CONFIG_PATH(
            list, list_info,
            manual_content_scan_get_dat_file_path_ptr(),
            manual_content_scan_get_dat_file_path_size(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_DAT_FILE,
            "",
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler);
      MENU_SETTINGS_LIST_CURRENT_ADD_VALUES(list, list_info, "dat|xml");

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_filter_dat_content_ptr(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DAT_FILE_FILTER,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_DAT_FILE_FILTER,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_overwrite_playlist_ptr(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_OVERWRITE,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_OVERWRITE,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);
      setting_bool_refresh_actions(&(*list)[list_info->index - 1]);

      CONFIG_BOOL(
            list, list_info,
            manual_content_scan_get_validate_entries_ptr(),
            MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_VALIDATE_ENTRIES,
            MENU_ENUM_LABEL_VALUE_MANUAL_CONTENT_SCAN_VALIDATE_ENTRIES,
            false,
            MENU_ENUM_LABEL_VALUE_OFF,
            MENU_ENUM_LABEL_VALUE_ON,
            &group_info,
            &subgroup_info,
            parent_group,
            general_write_handler,
            general_read_handler,
            SD_FLAG_NONE);

      GROUP_END();
   }
}

#ifdef HAVE_SMBCLIENT
static void settings_build_smbclient(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   (void)settings; (void)group_info; (void)subgroup_info;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SETTINGS, MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS);

            ADD_DESC(smbclient_desc_0);

      /* Descriptor holdout: non-general read/write handler. */
      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_server_address,
         sizeof(settings->arrays.smb_client_server_address),
         MENU_ENUM_LABEL_SMB_CLIENT_SERVER,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SERVER,
         "",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_share,
         sizeof(settings->arrays.smb_client_share),
         MENU_ENUM_LABEL_SMB_CLIENT_SHARE,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SHARE,
         "",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_subdir,
         sizeof(settings->arrays.smb_client_subdir),
         MENU_ENUM_LABEL_SMB_CLIENT_SUBDIR,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_SUBDIR,
         "",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_username,
         sizeof(settings->arrays.smb_client_username),
         MENU_ENUM_LABEL_SMB_CLIENT_USERNAME,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_USERNAME,
         "",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_password,
         sizeof(settings->arrays.smb_client_password),
         MENU_ENUM_LABEL_SMB_CLIENT_PASSWORD,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_PASSWORD,
         "",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);
      SETTINGS_ACTION_SET(repr, &(*list)[list_info->index - 1], setting_get_string_representation_smb_password)

      CONFIG_STRING(
         list, list_info,
         settings->arrays.smb_client_workgroup,
         sizeof(settings->arrays.smb_client_workgroup),
         MENU_ENUM_LABEL_SMB_CLIENT_WORKGROUP,
         MENU_ENUM_LABEL_VALUE_SMB_CLIENT_WORKGROUP,
         "WORKGROUP",
         &group_info,
         &subgroup_info,
         parent_group,
         general_write_handler,
         NULL);
      SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT);

            ADD_DESC(smbclient_desc_1);

      GROUP_END();
   }
}
#endif

#ifdef HAVE_NFSCLIENT
#define NFS_STRING(field, T)                                             \
   CONFIG_STRING(list, list_info, settings->arrays.field,                \
         sizeof(settings->arrays.field), MENU_ENUM_LABEL_##T,            \
         MENU_ENUM_LABEL_VALUE_##T, "", &group_info, &subgroup_info,     \
         parent_group, general_write_handler, NULL);                     \
   SETTINGS_DATA_LIST_CURRENT_ADD_FLAGS(list, list_info, SD_FLAG_ALLOW_INPUT)
#define NFS_UINT(field, T, def, mn, mx)                                  \
   CONFIG_UINT(list, list_info, &settings->uints.field,                  \
         MENU_ENUM_LABEL_##T, MENU_ENUM_LABEL_VALUE_##T, def,            \
         &group_info, &subgroup_info, parent_group, general_write_handler, \
         general_read_handler);                                          \
   SETTINGS_ACTION_SET(ok, &(*list)[list_info->index - 1], &setting_action_ok_uint) \
   menu_settings_list_current_add_range(list, list_info, mn, mx, 1, true, true)

/* Descriptor holdouts: the strings take free input, the uints are
 * plain ranges. */
static void settings_build_nfsclient(
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   {
      GROUP_STATE(MENU_ENUM_LABEL_VALUE_NFS_CLIENT_SETTINGS, MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS);
      NFS_STRING(nfs_server, NFS_CLIENT_SERVER);
      NFS_STRING(nfs_export, NFS_CLIENT_EXPORT);
      NFS_STRING(nfs_subdir, NFS_CLIENT_SUBDIR);
      NFS_UINT(nfs_timeout,      NFS_CLIENT_TIMEOUT,      DEFAULT_NFS_TIMEOUT,      1, 60);
      NFS_UINT(nfs_num_contexts, NFS_CLIENT_NUM_CONTEXTS, DEFAULT_NFS_NUM_CONTEXTS, 1, 16);
      NFS_UINT(nfs_port,         NFS_CLIENT_PORT,         DEFAULT_NFS_PORT,         0, 65535);
      NFS_UINT(nfs_mount_port,   NFS_CLIENT_MOUNT_PORT,   DEFAULT_NFS_MOUNT_PORT,   0, 65535);
      NFS_UINT(nfs_version,      NFS_CLIENT_VERSION,      DEFAULT_NFS_VERSION,      3, 4);
      NFS_UINT(nfs_readahead,    NFS_CLIENT_READAHEAD,    DEFAULT_NFS_READAHEAD,    0, DEFAULT_NFS_MAX_READAHEAD);
      /* in 64 KiB steps, as SMB's: 0 (off), 64, 128 ... */
      menu_settings_list_current_add_range(list, list_info,
            0, DEFAULT_NFS_MAX_READAHEAD, 64, true, true);
      GROUP_END();
   }
}
#undef NFS_STRING
#undef NFS_UINT
#endif

typedef struct settings_build_entry
{
   void (*build)(settings_t *settings,
         rarch_setting_t **list, rarch_setting_info_t *list_info,
         const char *parent_group);
   /* Data-driven groups: when build is NULL the generic builder runs
    * from these fields and the list needs no code at all. */
   const setting_desc_t *rows;
   uint16_t count;
   msg_hash_id_t value_label;   /* group title             */
   msg_hash_id_t idx_label;     /* enum idx, 0 for none    */
   msg_hash_id_t parent_label;  /* parent group, 0 keeps   */
} settings_build_entry_t;

static void settings_build_desc_group(
      const settings_build_entry_t *e,
      settings_t *settings,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   group_info.name    = NULL;
   subgroup_info.name = NULL;
   START_GROUP(list, list_info, &group_info,
         msg_hash_to_str((enum msg_hash_enums)e->value_label), parent_group);
   if (e->idx_label)
      MENU_SETTINGS_LIST_CURRENT_ADD_ENUM_IDX_PTR(list, list_info, (enum msg_hash_enums)e->idx_label);
   if (e->parent_label)
      parent_group = msg_hash_to_str((enum msg_hash_enums)e->parent_label);
   START_SUB_GROUP(list, list_info, "State", &group_info, &subgroup_info, parent_group);
   if (e->rows)
      settings_list_add_desc(list, list_info, settings,
            e->rows, e->count, &group_info, &subgroup_info, parent_group);
   GROUP_END();
}

static bool setting_append_list_video_screen_settings(
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   const setting_actions_t *shared = NULL;
   settings_t *settings = config_get_ptr();
   rarch_setting_group_info_t group_info;
   rarch_setting_group_info_t subgroup_info;
   unsigned first = list_info->index;
   int i;
   group_info.name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SETTINGS);
   subgroup_info.name = "Stereo 3D & Screens";
   CONFIG_UINT(list, list_info, &menu_state_get_ptr()->video_screen_selected,
         MENU_ENUM_LABEL_VIDEO_SCREEN_SELECTED,
         MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_SELECTED, 0,
         &group_info, &subgroup_info, parent_group,
         setting_video_screen_change, setting_video_screen_read);
   settings_list_add_desc(list, list_info, settings, video_screens_desc + 1,
         ARRAY_SIZE(video_screens_desc) - 1, &group_info, &subgroup_info,
         parent_group);
   /* All value rows replace every callback. Intern the final set once
    * instead of retaining each intermediate combination in the pool. */
   for (i = first; i < list_info->index; i++)
   {
      rarch_setting_t *setting = &(*list)[i];
      bool edit = setting->enum_idx == MENU_ENUM_LABEL_VIDEO_SCREEN_XR_EDIT;
      if (edit || setting->type == ST_ACTION)
      {
         setting_actions_t actions = *setting->actions;
         actions.read   = setting_video_screen_read;
         actions.change = setting_video_screen_change;
         actions.ok     = edit ? setting_video_screen_edit : setting_video_screen_reset;
         actions.sel    = actions.ok;
         setting->actions = settings_actions_intern(&actions);
      }
      else
      {
         if (!shared)
         {
            setting_actions_t actions = {0};
            actions.read   = setting_video_screen_read;
            actions.change = setting_video_screen_change;
            actions.repr   = setting_video_screen_repr;
            actions.left   = setting_video_screen_left;
            actions.right  = setting_video_screen_right;
            actions.ok     = setting_video_screen_right;
            actions.sel    = setting_video_screen_right;
            actions.start  = setting_video_screen_start;
            shared = settings_actions_intern(&actions);
         }
         setting->actions = shared;
      }
      setting_video_screen_bind(setting);
   }
   return true;
}

/* The full list and lazy rebuilds use this same order. Each entry
 * either calls a custom builder or describes a settings group. */
#define SETTINGS_BUILDER(fn) { fn, NULL, 0, MSG_UNKNOWN, MSG_UNKNOWN, MSG_UNKNOWN }
static const settings_build_entry_t settings_build_registry[] = {
   SETTINGS_BUILDER(settings_build_main_menu),
#ifndef RETROARCH_VALIDATION_DUMPS
   SETTINGS_BUILDER(settings_build_players),
   SETTINGS_BUILDER(settings_build_ports),
#endif
   SETTINGS_BUILDER(settings_build_drivers),
   SETTINGS_BUILDER(settings_build_core),
   SETTINGS_BUILDER(settings_build_configuration),
   SETTINGS_BUILDER(settings_build_logging),
   SETTINGS_BUILDER(settings_build_saving),
   SETTINGS_BUILDER(settings_build_cloud_sync),
   SETTINGS_BUILDER(settings_build_rewind),
   SETTINGS_BUILDER(settings_build_cheat_details),
   SETTINGS_BUILDER(settings_build_cheat_search),
   { NULL,
     cheats_desc_0, ARRAY_SIZE(cheats_desc_0),
     MENU_ENUM_LABEL_VALUE_CHEAT_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_CHEAT_SETTINGS },
   SETTINGS_BUILDER(settings_build_video),
   { NULL,
     crt_switchres_desc_0, ARRAY_SIZE(crt_switchres_desc_0),
     MENU_ENUM_LABEL_VALUE_CRT_SWITCHRES_SETTINGS,
     MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS,
     MENU_ENUM_LABEL_SETTINGS },
   SETTINGS_BUILDER(settings_build_audio),
#ifdef HAVE_MICROPHONE
   SETTINGS_BUILDER(settings_build_microphone),
#endif
   SETTINGS_BUILDER(settings_build_input),
   { NULL,
     input_turbo_fi_desc_0, ARRAY_SIZE(input_turbo_fi_desc_0),
     MENU_ENUM_LABEL_VALUE_INPUT_TURBO_FIRE_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS },
   SETTINGS_BUILDER(settings_build_input_hotkey),
   SETTINGS_BUILDER(settings_build_recording),
   SETTINGS_BUILDER(settings_build_frame_throttling),
   { NULL,
     frame_time_cou_desc_0, ARRAY_SIZE(frame_time_cou_desc_0),
     MENU_ENUM_LABEL_VALUE_FRAME_TIME_COUNTER_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS },
   SETTINGS_BUILDER(settings_build_onscreen_notifications),
   SETTINGS_BUILDER(settings_build_overlay),
   SETTINGS_BUILDER(settings_build_osk_overlay),
#ifdef HAVE_OVERLAY
   { NULL,
     overlay_mouse_desc_0, ARRAY_SIZE(overlay_mouse_desc_0),
     MENU_ENUM_LABEL_VALUE_OVERLAY_MOUSE_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_OVERLAY_SETTINGS },
   { NULL,
     overlay_lightg_desc_0, ARRAY_SIZE(overlay_lightg_desc_0),
     MENU_ENUM_LABEL_VALUE_OVERLAY_LIGHTGUN_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_OVERLAY_SETTINGS },
#endif
   SETTINGS_BUILDER(settings_build_menu),
   { NULL,
     menu_file_brow_desc_0, ARRAY_SIZE(menu_file_brow_desc_0),
     MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS },
   { NULL,
     multimedia_desc_0, ARRAY_SIZE(multimedia_desc_0),
     MENU_ENUM_LABEL_VALUE_MULTIMEDIA_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_SETTINGS },
#ifdef HAVE_TRANSLATE
   SETTINGS_BUILDER(settings_build_ai_service),
#endif
   { NULL,
     accessibility_desc_0, ARRAY_SIZE(accessibility_desc_0),
     MENU_ENUM_LABEL_VALUE_ACCESSIBILITY_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS },
   SETTINGS_BUILDER(settings_build_user_interface),
   SETTINGS_BUILDER(settings_build_power_management),
   { NULL,
     wifi_managemen_desc_0, ARRAY_SIZE(wifi_managemen_desc_0),
     MENU_ENUM_LABEL_VALUE_WIFI_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_WIFI_SETTINGS },
   { NULL,
     menu_sounds_desc_0, ARRAY_SIZE(menu_sounds_desc_0),
     MENU_ENUM_LABEL_VALUE_MENU_SOUNDS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_AUDIO_SETTINGS },
   SETTINGS_BUILDER(settings_build_playlist),
   SETTINGS_BUILDER(settings_build_cheevos),
   SETTINGS_BUILDER(settings_build_cheevos_appearance),
   SETTINGS_BUILDER(settings_build_cheevos_visibility),
   SETTINGS_BUILDER(settings_build_core_updater),
   SETTINGS_BUILDER(settings_build_netplay),
   SETTINGS_BUILDER(settings_build_lakka_services),
#ifdef HAVE_LAKKA_SWITCH
   SETTINGS_BUILDER(settings_build_lakka_switch_options),
#endif
   SETTINGS_BUILDER(settings_build_user),
   SETTINGS_BUILDER(settings_build_user_accounts),
   { NULL,
#ifdef HAVE_CHEEVOS
     cheevos_acct_desc, ARRAY_SIZE(cheevos_acct_desc),
#else
     /* group markers still emit without the feature, matching the
      * old function whose rows alone were guarded */
     NULL, 0,
#endif
     MENU_ENUM_LABEL_VALUE_ACCOUNTS_CHEEVOS_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_SETTINGS },
   SETTINGS_BUILDER(settings_build_user_accounts_youtube),
   SETTINGS_BUILDER(settings_build_user_accounts_twitch),
   SETTINGS_BUILDER(settings_build_user_accounts_facebook),
   SETTINGS_BUILDER(settings_build_user_accounts_kick),
   SETTINGS_BUILDER(settings_build_directory),
   SETTINGS_BUILDER(settings_build_privacy),
   SETTINGS_BUILDER(settings_build_midi),
#ifdef HAVE_MIST
   { NULL,
     steam_desc_0, ARRAY_SIZE(steam_desc_0),
     MENU_ENUM_LABEL_VALUE_STEAM_SETTINGS,
     MSG_UNKNOWN,
     MENU_ENUM_LABEL_VALUE_STEAM_SETTINGS },
#endif
#ifdef HAVE_SMBCLIENT
   SETTINGS_BUILDER(settings_build_smbclient),
#endif
#ifdef HAVE_NFSCLIENT
   SETTINGS_BUILDER(settings_build_nfsclient),
#endif
   SETTINGS_BUILDER(settings_build_manual_content_scan),
};
#undef SETTINGS_BUILDER

/* The video list is followed by one list per numbered screen. */
typedef char settings_builder_count_check[
      ARRAY_SIZE(settings_build_registry) + MAX_USERS - 1
      + RETRO_VIDEO_VIEWS_MAX <= SETTINGS_LIST_CAPACITY
      && SETTINGS_LIST_CAPACITY * 3 <= UINT8_MAX ? 1 : -1];

static void setting_append_list(settings_t *settings, unsigned index,
      rarch_setting_t **list, rarch_setting_info_t *list_info,
      const char *parent_group)
{
   const settings_build_entry_t *entry = &settings_build_registry[index];
   if (entry->build)
      entry->build(settings, list, list_info, parent_group);
   else
      settings_build_desc_group(entry, settings, list, list_info, parent_group);
}

static void menu_setting_free_rows(rarch_setting_t *setting,
      const rarch_setting_t *end)
{
   for (; setting != end && setting->type != ST_NONE; setting++)
   {
      unsigned flags = setting->free_flags;
      if (!(flags & (SD_FREE_FLAG_VALUES | SD_FREE_FLAG_NAME | SD_FREE_FLAG_SHORT)))
         continue;

      if (flags & SD_FREE_FLAG_VALUES)
      {
         free((void*)setting->aux.values);
         setting->aux.values = NULL;
      }
      if (flags & SD_FREE_FLAG_NAME)
      {
         free((void*)setting->name);
         setting->name = NULL;
      }
      if (flags & SD_FREE_FLAG_SHORT)
         free((void*)setting->short_description);
      /* A pooled description may share the name allocation. */
      if (flags & (SD_FREE_FLAG_NAME | SD_FREE_FLAG_SHORT))
         setting->short_description = NULL;
   }
}

void menu_setting_free(rarch_setting_t *setting)
{
   if (!setting)
      return;
   if (setting == settings_lazy_token)
      settings_lazy_free();
   menu_setting_free_rows(setting, NULL);
}

#define MENU_SETTING_INITIALIZE(list, _pos) \
{ \
   unsigned pos                                   = _pos; \
   (*&list)[pos].ui_type                          = ST_UI_TYPE_NONE; \
   (*&list)[pos].browser_selection_type           = ST_NONE; \
   (*&list)[pos].enum_idx                         = MSG_UNKNOWN; \
   (*&list)[pos].enum_value_idx                   = MSG_UNKNOWN; \
   (*&list)[pos].type                             = ST_NONE; \
   (*&list)[pos].index_offset                     = 0; \
   (*&list)[pos].detail.offset_by                        = 0; \
   (*&list)[pos].detail.bind_type                        = 0; \
   (*&list)[pos].size                             = 0; \
   (*&list)[pos].data.number.step                             = 0.0f; \
   (*&list)[pos].flags                            = 0; \
   (*&list)[pos].free_flags                       = 0; \
   (*&list)[pos].aux.range.min                              = 0.0; \
   (*&list)[pos].aux.range.max                              = 0.0; \
   (*&list)[pos].aux.values                       = NULL; \
   (*&list)[pos].name                             = NULL; \
   (*&list)[pos].short_description                = NULL; \
   (*&list)[pos].actions                          = &settings_actions_none; \
   (*&list)[pos].data.number.initial.fraction           = 0.0f; \
   (*&list)[pos].value.target.fraction            = NULL; \
   (*&list)[pos].cmd_trigger_idx                  = CMD_EVENT_NONE; \
}

#ifndef RETROARCH_VALIDATION_DUMPS
#ifdef HAVE_NETWORKING
/* These rows depend on settings that can change after the index was built. */
static unsigned settings_netplay_variable_rows(const settings_t *settings)
{
   unsigned rows = 0;
#ifdef HAVE_NETWORK_CMD
   rows = settings->uints.input_max_users;
   if (rows > MAX_USERS)
      rows = MAX_USERS;
#endif
#ifdef HAVE_SMBCLIENT
   if (settings->bools.settings_show_smb_client)
      rows += ARRAY_SIZE(np_desc_0);
#endif
   (void)settings;
   return rows;
}
#endif

/* Only hidden binds vary after indexing. Count them against the live
 * descriptors before taking pointers into the allocation. */
static unsigned settings_player_row_count(const settings_t *settings,
      unsigned user)
{
   unsigned rows = settings_lazy_player_rows;
   if (settings->bools.input_descriptor_hide_unbound
         && settings->bools.input_descriptor_label_show
         && core_has_set_input_descriptor())
   {
      const rarch_system_info_t *sys = &runloop_state_get_ptr()->system;
      unsigned i;
      for (i = 0; i < RARCH_LIGHTGUN_BIND_LIST_END; i++)
         if (string_is_empty(sys->input_desc_btn[user][i]))
            rows--;
   }
   return rows;
}
#endif

static rarch_setting_t *settings_lazy_get(unsigned k)
{
   rarch_setting_t *sl;
   rarch_setting_info_t li = {0};
   unsigned start, builder = k;
#ifndef RETROARCH_VALIDATION_DUMPS
   bool screen;
#endif

   if (k >= settings_lazy_nbuilders)
      return NULL;
   if (settings_lazy_lists[k])
      return settings_lazy_lists[k];

   /* Reserve the span seen at startup plus its terminator. Builders
    * still grow the list if the available settings have changed. */
   start    = k ? settings_lazy_bounds[k - 1] : 0;
   li.index = 0;
   li.size  = settings_lazy_bounds[k] >= start
         ? settings_lazy_bounds[k] - start + 1 : 32;
#ifndef RETROARCH_VALIDATION_DUMPS
   /* Only lists with a known final row count can own inline labels.
    * Budget for the common translated screen labels and numbered keys.
    * Two-digit player numbers add one byte per generated name. */
   screen = k >= settings_lazy_screen_base
         && k < settings_lazy_screen_base + RETRO_VIDEO_VIEWS_MAX;
   if (screen)
   {
      li.instance = k - settings_lazy_screen_base + 1;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
      li.label_bytes = 688;
#else
      li.label_bytes = 432;
#endif
   }
   else if (k >= settings_lazy_player_base
         && k < settings_lazy_player_base + MAX_USERS)
   {
      builder = settings_lazy_player_base;
      li.instance = k - builder + 1;
      li.size = settings_player_row_count(config_get_ptr(), li.instance - 1) + 1;
      li.label_bytes = li.instance < 10 ? 800 : 864;
   }
   else
   {
      if (k >= settings_lazy_screen_base)
         builder -= RETRO_VIDEO_VIEWS_MAX;
      if (k >= settings_lazy_player_base)
         builder -= MAX_USERS - 1;
      if (settings_build_registry[builder].build == settings_build_ports)
         li.label_bytes = 784;
      else if (settings_build_registry[builder].build == settings_build_input)
         li.label_bytes = MAX_USERS * 48;
      else if (settings_build_registry[builder].build == settings_build_drivers)
         li.label_bytes = 512;
#ifdef HAVE_NETWORKING
      else if (settings_build_registry[builder].build == settings_build_netplay)
      {
         unsigned rows = settings_netplay_variable_rows(config_get_ptr());
         if (rows > settings_lazy_netplay_variable_rows)
            li.size += rows - settings_lazy_netplay_variable_rows;
         li.label_bytes = MAX_USERS * 72;
      }
#endif
#ifdef HAVE_CLOUDSYNC
      else if (settings_build_registry[builder].build == settings_build_cloud_sync)
         li.label_bytes = 64;
#endif
   }
#endif
   sl = (rarch_setting_t*)malloc(li.size * sizeof(*sl) + li.label_bytes);
   if (!sl && li.label_bytes)
   {
      li.label_bytes = 0;
      sl = (rarch_setting_t*)malloc(li.size * sizeof(*sl));
   }
   if (!sl)
      return NULL;
#ifndef RETROARCH_VALIDATION_DUMPS
   if (screen)
      settings_build_screen(&sl, &li);
   else
#endif
      setting_append_list(config_get_ptr(), builder, &sl, &li, MENU_ENUM_LABEL_MAIN_MENU_STR);
   if (li.index == li.size && !SETTINGS_LIST_APPEND_internal(&sl, &li))
   {
      menu_setting_free_rows(sl, sl + li.index);
      free(sl);
      return NULL;
   }
   MENU_SETTING_INITIALIZE(sl, li.index);
   li.index++;
   if (!li.label_bytes && li.index < li.size)
   {
      rarch_setting_t *trimmed = (rarch_setting_t*)realloc(sl,
            li.index * sizeof(*sl));
      if (trimmed)
         sl = trimmed;
   }
   /* Three scan blocks per list fit in the one-byte enum map.
    * Walk backwards so the first of any twins wins. */
   if (li.index > 5)
   {
      size_t i = li.index - 1;
      unsigned shift = 2;
      while (((i - 1) >> shift) >= 3)
         shift++;
      settings_lazy_shift[k] = (uint8_t)shift;
      while (i)
      {
         unsigned slot;
         i--;
#ifndef RETROARCH_VALIDATION_DUMPS
         if (sl[i].type == ST_BIND && k - settings_lazy_player_base < MAX_USERS
               && sl[i].name && i <= UINT8_MAX - 2)
         {
            unsigned id = sl[i].detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
            uint8_t *rows = settings_bind_rows[k - settings_lazy_player_base];
            if (id < RARCH_FIRST_META_KEY && rows[id])
               rows[id] = (uint8_t)(i + 2);
         }
#endif
         slot = (unsigned)sl[i].enum_idx - settings_lazy_enum_base;
         if (sl[i].type > ST_GROUP || slot >= settings_lazy_enum_count)
            continue;
         slot = settings_lazy_slot(slot);
         if (settings_lazy_enum2b[slot]
               && (settings_lazy_enum2b[slot] - 1u) % SETTINGS_LIST_CAPACITY == k)
            settings_lazy_enum2b[slot] = (uint8_t)(k + 1 +
                  ((i >> shift) * SETTINGS_LIST_CAPACITY));
      }
   }
   settings_lazy_lists[k] = sl;
   return sl;
}


#if defined(RETROARCH_VALIDATION_DUMPS)
/* --- Stage A of the layout consolidation -------------------------
 * Every descriptor table, registered once with the guards of its
 * add_desc call site, so a setting is constructible by enum without
 * knowing which build function owns it.  The referee below proves,
 * entry by entry against the hand-sequenced build, that
 * index-driven construction reproduces the same setting - the same
 * interned action tuple pointer, so every callback identical - and
 * counts what the descriptor files do not yet cover. */
typedef struct settings_desc_table
{
   const setting_desc_t *rows;
   uint16_t              count;
} settings_desc_table_t;

static const settings_desc_table_t settings_desc_registry[] = {
   { mm_desc_0, (uint16_t)ARRAY_SIZE(mm_desc_0) },
   { mm_desc_1, (uint16_t)ARRAY_SIZE(mm_desc_1) },
   { mm_desc_2, (uint16_t)ARRAY_SIZE(mm_desc_2) },
   { mm_desc_3, (uint16_t)ARRAY_SIZE(mm_desc_3) },
#ifdef HAVE_CDROM
   { mm_desc_4, (uint16_t)ARRAY_SIZE(mm_desc_4) },
#endif
   { mm_desc_5, (uint16_t)ARRAY_SIZE(mm_desc_5) },
   { mm_desc_6, (uint16_t)ARRAY_SIZE(mm_desc_6) },
#if !TARGET_OS_IPHONE && !defined(HAVE_LAKKA)
   { mm_desc_7, (uint16_t)ARRAY_SIZE(mm_desc_7) },
#endif
   { mm_desc_8, (uint16_t)ARRAY_SIZE(mm_desc_8) },
#if !TARGET_OS_IPHONE
#ifdef HAVE_LAKKA
   { quit_lakka_desc, (uint16_t)ARRAY_SIZE(quit_lakka_desc) },
#endif
#endif
#if !TARGET_OS_IPHONE
#ifndef HAVE_LAKKA
   { mm_desc_9, (uint16_t)ARRAY_SIZE(mm_desc_9) },
#endif
#endif
   { mm_desc_10, (uint16_t)ARRAY_SIZE(mm_desc_10) },
   { mm_desc_11, (uint16_t)ARRAY_SIZE(mm_desc_11) },
   { mm_desc_12, (uint16_t)ARRAY_SIZE(mm_desc_12) },
#ifdef HAVE_BLUETOOTH
   { mm_desc_13, (uint16_t)ARRAY_SIZE(mm_desc_13) },
#endif
#if defined(HAVE_LAKKA) || defined(HAVE_WIFI)
   { mm_desc_14, (uint16_t)ARRAY_SIZE(mm_desc_14) },
#endif
   { mm_desc_15, (uint16_t)ARRAY_SIZE(mm_desc_15) },
   { mm_desc_16, (uint16_t)ARRAY_SIZE(mm_desc_16) },
   { configuration_desc_0, (uint16_t)ARRAY_SIZE(configuration_desc_0) },
   { frontend_log_desc, (uint16_t)ARRAY_SIZE(frontend_log_desc) },
   { logging_desc_0, (uint16_t)ARRAY_SIZE(logging_desc_0) },
   { sav_desc_0, (uint16_t)ARRAY_SIZE(sav_desc_0) },
   { saving2_desc_0, (uint16_t)ARRAY_SIZE(saving2_desc_0) },
#ifdef HAVE_CLOUDSYNC
   { cs_desc_0, (uint16_t)ARRAY_SIZE(cs_desc_0) },
#endif
#ifdef HAVE_CLOUDSYNC
   { cs_desc_1, (uint16_t)ARRAY_SIZE(cs_desc_1) },
#endif
#ifdef HAVE_CLOUDSYNC
#ifdef HAVE_S3
   { cs_desc_2, (uint16_t)ARRAY_SIZE(cs_desc_2) },
#endif
#endif
   { frame_time_cou_desc_0, (uint16_t)ARRAY_SIZE(frame_time_cou_desc_0) },
   { rewind_desc_0, (uint16_t)ARRAY_SIZE(rewind_desc_0) },
   { rewind_desc_1, (uint16_t)ARRAY_SIZE(rewind_desc_1) },
#if defined(__APPLE__) && defined(HAVE_VULKAN)
   { metal_argbuf_desc, (uint16_t)ARRAY_SIZE(metal_argbuf_desc) },
#endif
#if (!defined(RARCH_CONSOLE) && !defined(RARCH_MOBILE)) || (TARGET_OS_IPHONE && TARGET_OS_TV)
   { vid_desc_0, (uint16_t)ARRAY_SIZE(vid_desc_0) },
#endif
   { vid_desc_1, (uint16_t)ARRAY_SIZE(vid_desc_1) },
#if defined(GEKKO) || defined(_XBOX1) || defined(_XBOX360) || defined(HAVE_PSGL)
   { vid_console_desc, (uint16_t)ARRAY_SIZE(vid_console_desc) },
#endif
#if defined(ANDROID) || TARGET_OS_IOS
   { vid_desc_2, (uint16_t)ARRAY_SIZE(vid_desc_2) },
#endif
#ifdef HAVE_VULKAN
   { vid_desc_3, (uint16_t)ARRAY_SIZE(vid_desc_3) },
#endif
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
   { vulkan_driver_desc, (uint16_t)ARRAY_SIZE(vulkan_driver_desc) },
#endif
#ifdef HAVE_D3D10
   { vid_desc_4, (uint16_t)ARRAY_SIZE(vid_desc_4) },
#endif
#ifdef HAVE_D3D11
   { vid_desc_5, (uint16_t)ARRAY_SIZE(vid_desc_5) },
#endif
#ifdef HAVE_D3D12
   { vid_desc_6, (uint16_t)ARRAY_SIZE(vid_desc_6) },
#endif
#ifdef HAVE_METAL
   { vid_desc_7, (uint16_t)ARRAY_SIZE(vid_desc_7) },
#endif
#ifdef HAVE_EGL
   { vid_desc_gl_gpu, (uint16_t)ARRAY_SIZE(vid_desc_gl_gpu) },
#endif
#ifdef WIIU
   { vid_desc_8, (uint16_t)ARRAY_SIZE(vid_desc_8) },
#endif
   { vid_desc_9, (uint16_t)ARRAY_SIZE(vid_desc_9) },
   { fs_desc, (uint16_t)ARRAY_SIZE(fs_desc) },
#if defined(DINGUX) && defined(DINGUX_BETA)
   { dingux_rr_desc, (uint16_t)ARRAY_SIZE(dingux_rr_desc) },
#endif
   { refresh_desc, (uint16_t)ARRAY_SIZE(refresh_desc) },
   { autoswitch_desc, (uint16_t)ARRAY_SIZE(autoswitch_desc) },
   { vid_desc_10, (uint16_t)ARRAY_SIZE(vid_desc_10) },
   { bias_desc, (uint16_t)ARRAY_SIZE(bias_desc) },
   { aspect_desc, (uint16_t)ARRAY_SIZE(aspect_desc) },
   { vid_desc_11, (uint16_t)ARRAY_SIZE(vid_desc_11) },
#if defined(HAVE_WINDOW_OFFSET)
   { vid_desc_12, (uint16_t)ARRAY_SIZE(vid_desc_12) },
#endif
   { vp_size_desc, (uint16_t)ARRAY_SIZE(vp_size_desc) },
#if defined(DINGUX)
   { dingux_ka_desc, (uint16_t)ARRAY_SIZE(dingux_ka_desc) },
#endif
   { vid_desc_13, (uint16_t)ARRAY_SIZE(vid_desc_13) },
   { winscale_desc, (uint16_t)ARRAY_SIZE(winscale_desc) },
   { vid_desc_14, (uint16_t)ARRAY_SIZE(vid_desc_14) },
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   { vid_desc_15, (uint16_t)ARRAY_SIZE(vid_desc_15) },
#endif
#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) ||   (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) || defined(HAVE_SDL3)
   { vid_desc_16, (uint16_t)ARRAY_SIZE(vid_desc_16) },
#endif
#if !((defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) ||   (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) || defined(HAVE_SDL3))
   { vid_desc_17, (uint16_t)ARRAY_SIZE(vid_desc_17) },
#endif
   { video2_desc_0, (uint16_t)ARRAY_SIZE(video2_desc_0) },
#ifdef GEKKO
   { gx_desc, (uint16_t)ARRAY_SIZE(gx_desc) },
#endif
#if defined(DINGUX)
   { dingux_ipu_desc, (uint16_t)ARRAY_SIZE(dingux_ipu_desc) },
#endif
#if defined(DINGUX)
#if defined(RS90) || defined(MIYOO)
   { dingux_rs90_desc, (uint16_t)ARRAY_SIZE(dingux_rs90_desc) },
#endif
#endif
   { smooth_desc, (uint16_t)ARRAY_SIZE(smooth_desc) },
#ifdef HAVE_ODROIDGO2
   { vid_ctx_desc, (uint16_t)ARRAY_SIZE(vid_ctx_desc) },
#endif
   { rot_desc, (uint16_t)ARRAY_SIZE(rot_desc) },
   { video_sdl_display_server_desc, (uint16_t)ARRAY_SIZE(video_sdl_display_server_desc) },
   { vid_desc_18, (uint16_t)ARRAY_SIZE(vid_desc_18) },
   { hdr_desc, (uint16_t)ARRAY_SIZE(hdr_desc) },
   { vid_desc_19, (uint16_t)ARRAY_SIZE(vid_desc_19) },
   { hdr_desc2, (uint16_t)ARRAY_SIZE(hdr_desc2) },
#ifdef HAVE_TEMPORAL_UPSCALER
   { upscaler_desc, (uint16_t)ARRAY_SIZE(upscaler_desc) },
#endif
   { vid_desc_20, (uint16_t)ARRAY_SIZE(vid_desc_20) },
   { sync_desc, (uint16_t)ARRAY_SIZE(sync_desc) },
   { avsync_desc, (uint16_t)ARRAY_SIZE(avsync_desc) },
#if defined(HAVE_OPENGL_CORE) && defined(HAVE_SLANG)
   { glspirv_desc, (uint16_t)ARRAY_SIZE(glspirv_desc) },
#endif
#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
   { shader_compiler_desc, (uint16_t)ARRAY_SIZE(shader_compiler_desc) },
#endif
   { fdelay_desc, (uint16_t)ARRAY_SIZE(fdelay_desc) },
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   { sdelay_desc, (uint16_t)ARRAY_SIZE(sdelay_desc) },
#endif
#ifdef HAVE_SLANG
   { simres_desc, (uint16_t)ARRAY_SIZE(simres_desc) },
#endif
   { shader_desc, (uint16_t)ARRAY_SIZE(shader_desc) },
   { vid_desc_21, (uint16_t)ARRAY_SIZE(vid_desc_21) },
   { misc_desc, (uint16_t)ARRAY_SIZE(misc_desc) },
   { video_filter_desc, (uint16_t)ARRAY_SIZE(video_filter_desc) },
   { audio_ratectl_desc, (uint16_t)ARRAY_SIZE(audio_ratectl_desc) },
   { audio_en_desc, (uint16_t)ARRAY_SIZE(audio_en_desc) },
   { audio_state_desc, (uint16_t)ARRAY_SIZE(audio_state_desc) },
   { audio_sync_desc, (uint16_t)ARRAY_SIZE(audio_sync_desc) },
   { audio_latency_desc, (uint16_t)ARRAY_SIZE(audio_latency_desc) },
   { audio_rq_desc, (uint16_t)ARRAY_SIZE(audio_rq_desc) },
   { audio_fmt_desc, (uint16_t)ARRAY_SIZE(audio_fmt_desc) },
   { audio_skew_desc, (uint16_t)ARRAY_SIZE(audio_skew_desc) },
   { audio_dev_desc, (uint16_t)ARRAY_SIZE(audio_dev_desc) },
   { audio_dsp_desc, (uint16_t)ARRAY_SIZE(audio_dsp_desc) },
#ifdef HAVE_WASAPI
   { audio_wasapi_desc, (uint16_t)ARRAY_SIZE(audio_wasapi_desc) },
#endif
#ifdef HAVE_ASIO
   { audio_asio_desc, (uint16_t)ARRAY_SIZE(audio_asio_desc) },
#endif
#ifdef HAVE_MICROPHONE
   { mic_enable_desc, (uint16_t)ARRAY_SIZE(mic_enable_desc) },
#ifdef HAVE_MICROPHONE
   { microphone_lat_desc, (uint16_t)ARRAY_SIZE(microphone_lat_desc) },
#endif
#endif
#ifdef HAVE_MICROPHONE
#ifdef RARCH_MOBILE
   { mic_block_desc, (uint16_t)ARRAY_SIZE(mic_block_desc) },
#endif
#endif
#ifdef HAVE_MICROPHONE
   { mic_misc_desc, (uint16_t)ARRAY_SIZE(mic_misc_desc) },
#endif
#ifdef HAVE_MICROPHONE
#ifdef HAVE_WASAPI
   { mic_wasapi_desc, (uint16_t)ARRAY_SIZE(mic_wasapi_desc) },
#endif
#endif
   { inp_desc_0, (uint16_t)ARRAY_SIZE(inp_desc_0) },
#ifdef GEKKO
   { inp_desc_1, (uint16_t)ARRAY_SIZE(inp_desc_1) },
#endif
   { inp_desc_2, (uint16_t)ARRAY_SIZE(inp_desc_2) },
#ifdef UDEV_TOUCH_SUPPORT
   { inp_desc_3, (uint16_t)ARRAY_SIZE(inp_desc_3) },
#endif
#ifdef VITA
   { inp_desc_4, (uint16_t)ARRAY_SIZE(inp_desc_4) },
#endif
#if TARGET_OS_IPHONE
   { inp_desc_5, (uint16_t)ARRAY_SIZE(inp_desc_5) },
#endif
   { inp_desc_6, (uint16_t)ARRAY_SIZE(inp_desc_6) },
#if defined(HAVE_DINPUT) || defined(HAVE_WINRAWINPUT)
   { inp_desc_7, (uint16_t)ARRAY_SIZE(inp_desc_7) },
#endif
   { inp_desc_8, (uint16_t)ARRAY_SIZE(inp_desc_8) },
#ifdef ANDROID
   { inp_desc_9, (uint16_t)ARRAY_SIZE(inp_desc_9) },
#endif
   { inp_desc_10, (uint16_t)ARRAY_SIZE(inp_desc_10) },
   { inp_desc_11, (uint16_t)ARRAY_SIZE(inp_desc_11) },
   { inp_desc_12, (uint16_t)ARRAY_SIZE(inp_desc_12) },
   { inp_desc_13, (uint16_t)ARRAY_SIZE(inp_desc_13) },
   { recording_desc_0, (uint16_t)ARRAY_SIZE(recording_desc_0) },
   { recording2_desc_0, (uint16_t)ARRAY_SIZE(recording2_desc_0) },
   { recording_desc_1, (uint16_t)ARRAY_SIZE(recording_desc_1) },
   { recording2_desc_1, (uint16_t)ARRAY_SIZE(recording2_desc_1) },
   { recording_desc_2, (uint16_t)ARRAY_SIZE(recording_desc_2) },
   { recording_desc_3, (uint16_t)ARRAY_SIZE(recording_desc_3) },
#ifdef HAVE_RUNAHEAD
   { runahead_frames_desc, (uint16_t)ARRAY_SIZE(runahead_frames_desc) },
#endif
   { frame_throttli_desc_0, (uint16_t)ARRAY_SIZE(frame_throttli_desc_0) },
   { menu_frame_rate_desc, (uint16_t)ARRAY_SIZE(menu_frame_rate_desc) },
   { frame_throttli_desc_1, (uint16_t)ARRAY_SIZE(frame_throttli_desc_1) },
#ifdef HAVE_RUNAHEAD
   { frame_throttli_desc_2, (uint16_t)ARRAY_SIZE(frame_throttli_desc_2) },
#endif
#ifdef ANDROID
   { frame_throttli_desc_3, (uint16_t)ARRAY_SIZE(frame_throttli_desc_3) },
#endif
#ifdef HAVE_OVERLAY
   { osk_overlay_desc_0, (uint16_t)ARRAY_SIZE(osk_overlay_desc_0) },
#endif
#ifdef HAVE_GFX_WIDGETS
   { osn_desc_0, (uint16_t)ARRAY_SIZE(osn_desc_0) },
#endif
#ifdef HAVE_GFX_WIDGETS
#if (defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
   { osn_desc_1, (uint16_t)ARRAY_SIZE(osn_desc_1) },
#endif
#endif
#ifdef HAVE_GFX_WIDGETS
#if !((defined(RARCH_CONSOLE) || defined(RARCH_MOBILE)))
   { widget_fs_desc, (uint16_t)ARRAY_SIZE(widget_fs_desc) },
#endif
#endif
#ifdef HAVE_GFX_WIDGETS
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
   { osn_desc_2, (uint16_t)ARRAY_SIZE(osn_desc_2) },
#endif
#endif
   { osn_desc_3, (uint16_t)ARRAY_SIZE(osn_desc_3) },
   { onscreen_not2_desc_0, (uint16_t)ARRAY_SIZE(onscreen_not2_desc_0) },
   { osn_desc_4, (uint16_t)ARRAY_SIZE(osn_desc_4) },
   { osn_desc_5, (uint16_t)ARRAY_SIZE(osn_desc_5) },
#ifdef HAVE_OVERLAY
   { ovl_desc_0, (uint16_t)ARRAY_SIZE(ovl_desc_0) },
#ifdef HAVE_OVERLAY
   { ovl_autoload_desc, (uint16_t)ARRAY_SIZE(ovl_autoload_desc) },
#endif
#ifdef HAVE_OVERLAY
   { ovl_display_desc_0, (uint16_t)ARRAY_SIZE(ovl_display_desc_0) },
#endif
#ifdef HAVE_OVERLAY
   { ovl_eightway_desc_0, (uint16_t)ARRAY_SIZE(ovl_eightway_desc_0) },
#endif
#endif
#ifdef HAVE_OVERLAY
   { ovl_desc_1, (uint16_t)ARRAY_SIZE(ovl_desc_1) },
#endif
#ifdef HAVE_OVERLAY
   { overlay2_desc_0, (uint16_t)ARRAY_SIZE(overlay2_desc_0) },
#endif
#ifdef HAVE_OVERLAY
   { ovl_desc_2, (uint16_t)ARRAY_SIZE(ovl_desc_2) },
#endif
#ifdef HAVE_OVERLAY
   { ovl_desc_3, (uint16_t)ARRAY_SIZE(ovl_desc_3) },
#endif
   { menu2_desc_0, (uint16_t)ARRAY_SIZE(menu2_desc_0) },
   { menu_desc_0, (uint16_t)ARRAY_SIZE(menu_desc_0) },
   { menu_desc_1, (uint16_t)ARRAY_SIZE(menu_desc_1) },
   { menu_desc_2, (uint16_t)ARRAY_SIZE(menu_desc_2) },
   { menu_desc_3, (uint16_t)ARRAY_SIZE(menu_desc_3) },
#if (defined(HAVE_MATERIALUI) || defined(HAVE_XMB) || defined(HAVE_OZONE)) && !defined(_3DS)
   { menu_desc_4, (uint16_t)ARRAY_SIZE(menu_desc_4) },
#endif
   { menu_desc_5, (uint16_t)ARRAY_SIZE(menu_desc_5) },
   { menu_desc_6, (uint16_t)ARRAY_SIZE(menu_desc_6) },
   { menu_desc_7, (uint16_t)ARRAY_SIZE(menu_desc_7) },
#ifdef HAVE_PIX16
   { menu_pix16_desc, (uint16_t)ARRAY_SIZE(menu_pix16_desc) },
#endif
#if !defined(DINGUX)
   { menu_desc_8, (uint16_t)ARRAY_SIZE(menu_desc_8) },
#endif
   { menu_desc_9, (uint16_t)ARRAY_SIZE(menu_desc_9) },
   { menu2_desc_1, (uint16_t)ARRAY_SIZE(menu2_desc_1) },
   { menu_desc_10, (uint16_t)ARRAY_SIZE(menu_desc_10) },
   { menu_desc_11, (uint16_t)ARRAY_SIZE(menu_desc_11) },
#if defined(HAVE_XMB) || defined (HAVE_OZONE)
   { menu_desc_12, (uint16_t)ARRAY_SIZE(menu_desc_12) },
#endif
#if defined(HAVE_XMB) || defined (HAVE_OZONE)
   { menu_desc_13, (uint16_t)ARRAY_SIZE(menu_desc_13) },
#endif
   { menu_desc_14, (uint16_t)ARRAY_SIZE(menu_desc_14) },
   { menu_desc_15, (uint16_t)ARRAY_SIZE(menu_desc_15) },
   { menu_desc_16, (uint16_t)ARRAY_SIZE(menu_desc_16) },
   { menu2_desc_2, (uint16_t)ARRAY_SIZE(menu2_desc_2) },
#ifdef HAVE_THREADS
   { menu_desc_17, (uint16_t)ARRAY_SIZE(menu_desc_17) },
#endif
   { menu_desc_18, (uint16_t)ARRAY_SIZE(menu_desc_18) },
#ifdef HAVE_XMB
   { menu_desc_19, (uint16_t)ARRAY_SIZE(menu_desc_19) },
#endif
#ifdef HAVE_XMB
   { menu2_desc_3, (uint16_t)ARRAY_SIZE(menu2_desc_3) },
#endif
#ifdef HAVE_XMB
   { menu_desc_20, (uint16_t)ARRAY_SIZE(menu_desc_20) },
#endif
#ifdef HAVE_XMB
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#ifdef HAVE_SHADERPIPELINE
   { menu_desc_21, (uint16_t)ARRAY_SIZE(menu_desc_21) },
#endif
#endif
#endif
#ifdef HAVE_XMB
   { menu_desc_22, (uint16_t)ARRAY_SIZE(menu_desc_22) },
#endif
   { menu_desc_23, (uint16_t)ARRAY_SIZE(menu_desc_23) },
   { menu_desc_24, (uint16_t)ARRAY_SIZE(menu_desc_24) },
#ifdef HAVE_LAKKA
   { menu_quit_lakka_desc, (uint16_t)ARRAY_SIZE(menu_quit_lakka_desc) },
#endif
#if !defined(HAVE_LAKKA) && !TARGET_OS_IPHONE
   { menu_desc_25, (uint16_t)ARRAY_SIZE(menu_desc_25) },
#endif
#if defined(HAVE_LAKKA) || defined(HAVE_ODROIDGO2)
   { menu_desc_26, (uint16_t)ARRAY_SIZE(menu_desc_26) },
#endif
#if !(defined(HAVE_LAKKA) || defined(HAVE_ODROIDGO2))
#if !TARGET_OS_IPHONE
   { menu_desc_27, (uint16_t)ARRAY_SIZE(menu_desc_27) },
#endif
#endif
   { menu_desc_28, (uint16_t)ARRAY_SIZE(menu_desc_28) },
   { menu2_desc_4, (uint16_t)ARRAY_SIZE(menu2_desc_4) },
   { menu_desc_29, (uint16_t)ARRAY_SIZE(menu_desc_29) },
#ifdef HAVE_MATERIALUI
   { menu_desc_30, (uint16_t)ARRAY_SIZE(menu_desc_30) },
#endif
#ifdef HAVE_OZONE
   { menu_desc_31, (uint16_t)ARRAY_SIZE(menu_desc_31) },
#endif
#ifdef HAVE_OZONE
   { menu2_desc_5, (uint16_t)ARRAY_SIZE(menu2_desc_5) },
#endif
#ifdef HAVE_OZONE
   { menu_desc_32, (uint16_t)ARRAY_SIZE(menu_desc_32) },
#endif
   { menu_desc_33, (uint16_t)ARRAY_SIZE(menu_desc_33) },
   { menu_desc_34, (uint16_t)ARRAY_SIZE(menu_desc_34) },
   { menu_desc_35, (uint16_t)ARRAY_SIZE(menu_desc_35) },
   { menu_desc_36, (uint16_t)ARRAY_SIZE(menu_desc_36) },
   { menu_desc_37, (uint16_t)ARRAY_SIZE(menu_desc_37) },
   { menu_desc_38, (uint16_t)ARRAY_SIZE(menu_desc_38) },
   { menu_desc_39, (uint16_t)ARRAY_SIZE(menu_desc_39) },
   { menu_desc_40, (uint16_t)ARRAY_SIZE(menu_desc_40) },
#ifdef ANDROID
   { power_manageme_desc_0_s0, (uint16_t)ARRAY_SIZE(power_manageme_desc_0_s0) },
#endif
#ifdef HAVE_LAKKA
   { power_manageme_desc_0_s1, (uint16_t)ARRAY_SIZE(power_manageme_desc_0_s1) },
#endif
#ifndef HAVE_LAKKA
   { power_manageme_desc_1, (uint16_t)ARRAY_SIZE(power_manageme_desc_1) },
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   { power_manageme_desc_2, (uint16_t)ARRAY_SIZE(power_manageme_desc_2) },
#endif
#ifdef HAVE_TRANSLATE
   { ai_service_desc_0, (uint16_t)ARRAY_SIZE(ai_service_desc_0) },
#endif
#ifdef HAVE_TRANSLATE
   { ai_service_desc_1, (uint16_t)ARRAY_SIZE(ai_service_desc_1) },
#endif
   { menu_scroll_fast_desc, (uint16_t)ARRAY_SIZE(menu_scroll_fast_desc) },
   { ui_desc_0, (uint16_t)ARRAY_SIZE(ui_desc_0) },
   /* ui_desc_1 (3DS display mode) is deliberately absent: its range
    * is computed from the console model at runtime, so the table is
    * function-local and cannot be registered. It stays a documented
    * runtime-descriptor exception until the row grammar can express
    * computed ranges. */
#ifdef _3DS
   { ui_desc_2, (uint16_t)ARRAY_SIZE(ui_desc_2) },
#endif
#ifdef _3DS
   { ui_desc_3, (uint16_t)ARRAY_SIZE(ui_desc_3) },
#endif
#ifdef HAVE_NETWORKING
   { ui_desc_4, (uint16_t)ARRAY_SIZE(ui_desc_4) },
#endif
#ifdef HAVE_NETWORKING
#if !defined(HAVE_LAKKA)
   { ui_desc_5, (uint16_t)ARRAY_SIZE(ui_desc_5) },
#endif
#endif
#ifdef HAVE_MIST
   { ui_desc_6, (uint16_t)ARRAY_SIZE(ui_desc_6) },
#endif
   { ui_desc_7, (uint16_t)ARRAY_SIZE(ui_desc_7) },
#ifdef HAVE_MIST
   { ui_desc_8, (uint16_t)ARRAY_SIZE(ui_desc_8) },
#endif
#ifdef HAVE_SMBCLIENT
   { ui_desc_9, (uint16_t)ARRAY_SIZE(ui_desc_9) },
#endif
   { ui_desc_10, (uint16_t)ARRAY_SIZE(ui_desc_10) },
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   { ui_desc_11, (uint16_t)ARRAY_SIZE(ui_desc_11) },
#endif
   { ui_desc_12, (uint16_t)ARRAY_SIZE(ui_desc_12) },
   { ui_desc_13, (uint16_t)ARRAY_SIZE(ui_desc_13) },
   { pl_desc_0, (uint16_t)ARRAY_SIZE(pl_desc_0) },
   { pl_desc_1, (uint16_t)ARRAY_SIZE(pl_desc_1) },
   { pl_desc_2, (uint16_t)ARRAY_SIZE(pl_desc_2) },
   { pl_desc_3, (uint16_t)ARRAY_SIZE(pl_desc_3) },
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
   { pl_desc_4, (uint16_t)ARRAY_SIZE(pl_desc_4) },
#endif
#ifdef HAVE_CHEEVOS
   { cheevos_desc_0, (uint16_t)ARRAY_SIZE(cheevos_desc_0) },
#endif
#ifdef HAVE_CHEEVOS
   { chv_desc_0, (uint16_t)ARRAY_SIZE(chv_desc_0) },
#endif
#ifdef HAVE_CHEEVOS
   { chv_desc_1, (uint16_t)ARRAY_SIZE(chv_desc_1) },
#endif
#ifdef HAVE_NETWORKING
   { core_updater_desc_0, (uint16_t)ARRAY_SIZE(core_updater_desc_0) },
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_UPDATE_CORES
   { core_updater_desc_1, (uint16_t)ARRAY_SIZE(core_updater_desc_1) },
#endif
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_UPDATE_CORES
   { core_updater_desc_2, (uint16_t)ARRAY_SIZE(core_updater_desc_2) },
#endif
#endif
#ifdef HAVE_SMBCLIENT
   { np_desc_0, (uint16_t)ARRAY_SIZE(np_desc_0) },
#endif
#if defined(HAVE_NETWORKING)
   { np_desc_1, (uint16_t)ARRAY_SIZE(np_desc_1) },
#endif
#if defined(HAVE_NETWORKING)
   { netplay2_desc_0, (uint16_t)ARRAY_SIZE(netplay2_desc_0) },
#endif
#if defined(HAVE_NETWORKING)
   { np_desc_2, (uint16_t)ARRAY_SIZE(np_desc_2) },
#endif
#if defined(HAVE_NETWORKING)
   { netplay2_desc_1, (uint16_t)ARRAY_SIZE(netplay2_desc_1) },
#endif
#if defined(HAVE_NETWORKING)
   { np_desc_3, (uint16_t)ARRAY_SIZE(np_desc_3) },
#endif
#if defined(HAVE_NETWORKING)
   { np_desc_4, (uint16_t)ARRAY_SIZE(np_desc_4) },
#endif
#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
   { np_desc_5, (uint16_t)ARRAY_SIZE(np_desc_5) },
#endif
#endif
#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
   { np_desc_6, (uint16_t)ARRAY_SIZE(np_desc_6) },
#endif
#endif
#if defined(HAVE_NETWORKING)
#if defined(HAVE_NETWORK_CMD)
   { np_desc_7, (uint16_t)ARRAY_SIZE(np_desc_7) },
#endif
#endif
#if defined(HAVE_NETWORKING)
   { np_desc_8, (uint16_t)ARRAY_SIZE(np_desc_8) },
#endif
   { user_desc_0, (uint16_t)ARRAY_SIZE(user_desc_0) },
   { user2_desc_0, (uint16_t)ARRAY_SIZE(user2_desc_0) },
#ifdef HAVE_GAME_AI
   { user_desc_1, (uint16_t)ARRAY_SIZE(user_desc_1) },
#endif
#ifdef HAVE_CHEEVOS
   { user_accounts_desc_0_s0, (uint16_t)ARRAY_SIZE(user_accounts_desc_0_s0) },
#endif
#ifdef HAVE_NETWORKING
#if !TARGET_OS_IPHONE
   { user_accounts_desc_0_s1, (uint16_t)ARRAY_SIZE(user_accounts_desc_0_s1) },
#endif
#endif
   { dir_desc_0, (uint16_t)ARRAY_SIZE(dir_desc_0) },
   { nfc_tag_desc, (uint16_t)ARRAY_SIZE(nfc_tag_desc) },
   { dir_desc_1, (uint16_t)ARRAY_SIZE(dir_desc_1) },
   { dir_desc_2, (uint16_t)ARRAY_SIZE(dir_desc_2) },
   { privacy_desc_0, (uint16_t)ARRAY_SIZE(privacy_desc_0) },
#ifdef HAVE_DISCORD
   { privacy_desc_1, (uint16_t)ARRAY_SIZE(privacy_desc_1) },
#endif
   { privacy_desc_2, (uint16_t)ARRAY_SIZE(privacy_desc_2) },
#if !defined(RARCH_CONSOLE)
   { midi_devices_desc_0, (uint16_t)ARRAY_SIZE(midi_devices_desc_0) },
   { midi_desc_0, (uint16_t)ARRAY_SIZE(midi_desc_0) },
#endif
#ifdef HAVE_MIST
   { steam_desc_0, (uint16_t)ARRAY_SIZE(steam_desc_0) },
#endif
#ifdef HAVE_SMBCLIENT
   { smbclient_desc_0, (uint16_t)ARRAY_SIZE(smbclient_desc_0) },
#endif
#ifdef HAVE_SMBCLIENT
   { smbclient_desc_1, (uint16_t)ARRAY_SIZE(smbclient_desc_1) },
#endif
};

static const setting_desc_t *settings_master_find(enum msg_hash_enums e)
{
   unsigned t, r;
   for (t = 0; t < ARRAY_SIZE(settings_desc_registry); t++)
   {
      const settings_desc_table_t *tab = &settings_desc_registry[t];
      for (r = 0; r < tab->count; r++)
         if (tab->rows[r].name_enum == e)
            return &tab->rows[r];
   }
   return NULL;
}
#endif /* RETROARCH_VALIDATION_DUMPS */

static INLINE void settings_lazy_key_init(settings_lazy_key_t *key,
      unsigned id, const char *name)
{
   if (id >= MSG_LAST)
      id = MSG_UNKNOWN;
   if (name)
      settings_lazy_key_hash(key, id, settings_lazy_hash(name));
   else
      settings_lazy_key_id(key, (uint16_t)(id | SETTINGS_KEY_UNNAMED));
}

#ifndef RETROARCH_VALIDATION_DUMPS
/* Player and screen key formats have one %u and fit the 64-byte label slot.
 * Once the number is consumed, resume the ordinary hash at the next
 * pair boundary. */
static uint32_t settings_numbered_hash(const char *format, const char *number)
{
   uint32_t h = 5381;
   while (*number)
   {
      unsigned pair = 0;
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         unsigned c;
         if (format[0] == '%' && format[1] == 'u')
         {
            c = (uint8_t)*number++;
            if (!*number)
               format += 2;
         }
         else if (*format)
            c = (uint8_t)*format++;
         else
            break;
         pair = (pair << 8) | c;
      }
      if (!i)
         break;
      h = h * 2654435761u + pair;
   }
   return settings_lazy_hash_tail(h, format);
}

static settings_lazy_key_t *settings_index_desc(settings_lazy_key_t *keys,
      const setting_desc_t *desc, unsigned count)
{
   unsigned j;
   for (j = 0; j < count; j++)
   {
      enum msg_hash_enums id = (enum msg_hash_enums)desc[j].name_enum;
      settings_lazy_key_init(--keys, id, msg_hash_to_str(id));
   }
   return keys;
}

static settings_lazy_key_t *settings_index_run(settings_lazy_key_t *keys,
      const struct setting_index_run *run)
{
   unsigned r;
   if (run->type == SETTING_RUN_HOTKEYS)
   {
      for (r = RARCH_FIRST_META_KEY; r < RARCH_BIND_LIST_END; r++)
      {
#ifndef HAVE_COMPANION_WIMP
         if (r == RARCH_UI_COMPANION_TOGGLE)
            continue;
#endif
         settings_lazy_key_init(--keys,
               (enum msg_hash_enums)(MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_BEGIN + r),
               INPUT_CONFIG_BIND_MAP_GET(r)->base);
      }
      return keys;
   }
   if (run->type == SETTING_RUN_NUMBERED)
   {
      const char *format = run->source.format;
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORK_CMD)
      /* This key alone supplies a bare prefix instead of a %u format. */
      char remote[sizeof(MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE_STR)
            + sizeof("_user_p%u") - 1];
      if (run->base == MENU_ENUM_LABEL_NETWORK_REMOTE_USER_1_ENABLE)
      {
         size_t len = sizeof(MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE_STR) - 1;
         memcpy(remote, format, len);
         memcpy(remote + len, "_user_p%u", sizeof("_user_p%u"));
         format = remote;
      }
#endif
      /* Input bind keys have consecutive enums with individual names. */
      if (!format)
      {
         for (r = 0; r < run->count; r++)
            settings_lazy_key_init(--keys, run->base + r,
                  msg_hash_to_str((enum msg_hash_enums)(run->base + r)));
         return keys;
      }
      for (r = 0; r < run->count; r++)
      {
         char number[16];
         setting_number_digits(number, sizeof(number), r + 1);
         settings_lazy_key_hash(--keys, run->base + r,
               settings_numbered_hash(format, number));
      }
      return keys;
   }
   return settings_index_desc(keys, run->source.desc, run->count);
}

/* Index each screen in the same order used to build its list. */
static settings_lazy_key_t *settings_index_screen(settings_lazy_key_t *keys,
      const struct setting_index *index, unsigned screen)
{
   unsigned i;
   char number[16];
   setting_number_digits(number, sizeof(number), screen + 1);
   for (i = 0; i < index->numbered_count; i++)
   {
      const struct screen_index_run *run = &index->numbered[i];
      unsigned r;
      if (screen >= run->screens)
         continue;
      for (r = 0; r < run->count; r++)
         settings_lazy_key_hash(--keys, run->rows[r].row + screen,
               settings_numbered_hash(run->rows[r].name, number));
   }
   return keys;
}

/* Index the static suffixes once, independent of player number. */
static void settings_index_binds(void)
{
   unsigned i;
   memset(settings_bind_ids, 0, sizeof(settings_bind_ids));
   for (i = 0; i < RARCH_FIRST_META_KEY; i++)
   {
      unsigned slot = settings_lazy_hash(INPUT_CONFIG_BIND_MAP_GET(i)->base) & (SETTINGS_BIND_SLOTS - 1);
      while (settings_bind_ids[slot])
         slot = (slot + 1) & (SETTINGS_BIND_SLOTS - 1);
      settings_bind_ids[slot] = (uint8_t)(i + 1);
   }
}

static settings_lazy_key_t *settings_index_players(settings_lazy_key_t *keys,
      const settings_t *settings, const rarch_setting_t *rows, int span,
      unsigned *total, const settings_lazy_key_t *end, unsigned *bounds)
{
   unsigned user;
   bool hide = settings->bools.input_descriptor_hide_unbound
         && settings->bools.input_descriptor_label_show
         && core_has_set_input_descriptor();
   settings_index_binds();
   memset(settings_bind_rows, 1, sizeof(settings_bind_rows));
   for (user = 0; user < MAX_USERS; user++)
   {
      int j;
      char number[sizeof(((struct player_setting_labels*)0)->number)];
      setting_number_digits(number, sizeof(number), user + 1);
      settings_lazy_key_init(--keys, MSG_UNKNOWN,
            msg_hash_to_str((enum msg_hash_enums)
               (MENU_ENUM_LABEL_INPUT_USER_1_BINDS + user)));
      for (j = 1; j < span; j++)
      {
         const rarch_setting_t *item = rows + j;
         unsigned id;
         if (item->type > ST_GROUP)
            continue;
         id = item->enum_idx ? item->enum_idx + user : MSG_UNKNOWN;
         if (item->name)
            settings_lazy_key_hash(--keys, id, settings_numbered_hash(item->name, number));
         else
            settings_lazy_key_id(--keys, (uint16_t)(id | SETTINGS_KEY_UNNAMED));
      }
      *total += span + RARCH_FIRST_META_KEY;
      if (hide)
      {
         const rarch_system_info_t *sys = &runloop_state_get_ptr()->system;
         for (j = 0; j < RARCH_LIGHTGUN_BIND_LIST_END; j++)
            if (string_is_empty(sys->input_desc_btn[user][j]))
            {
               settings_bind_rows[user][j] = 0;
               (*total)--;
            }
      }
      bounds[user] = (unsigned)(end - keys);
      settings_lazy_bounds[settings_lazy_player_base + user] = (uint16_t)*total;
   }
   return keys;
}
#endif

static rarch_setting_t *menu_setting_new_internal(rarch_setting_t **list)
{
   rarch_setting_info_t info = {0, 80, NULL, 0, NULL, 0, false, 0};
   settings_t *settings = config_get_ptr();
   settings_lazy_key_t *keys = NULL;
   unsigned count = 0, total = 0;
   unsigned k, peak = settings_lazy_peak;
   /* One boundary per lazy list, including each player. */
   unsigned bounds[SETTINGS_LIST_CAPACITY];
   unsigned lists = 0;
   rarch_setting_t *token = NULL;
#ifndef RETROARCH_VALIDATION_DUMPS
   struct setting_index deferred;
   info.indexing = true;
#ifdef HAVE_NETWORKING
   settings_lazy_netplay_variable_rows = settings_netplay_variable_rows(settings);
#endif
#endif

   /* Rows grow from the front and compact keys from the back. Reuse
    * the peak of their combined live storage on subsequent builds.
    * Start with room for a typical main menu and its deferred keys. */
   if (settings_lazy_peak > 32)
      info.size = settings_lazy_peak;
   *list = (rarch_setting_t*)malloc(info.size * sizeof(**list));
   if (!*list && info.size > 32)
   {
      info.size = 32;
      *list = (rarch_setting_t*)malloc(info.size * sizeof(**list));
   }
   if (!*list)
      goto error;

   for (k = 0; k < ARRAY_SIZE(settings_build_registry); k++)
   {
      int i = info.index;
      settings_lazy_key_t *end;
      unsigned rows;
#ifndef RETROARCH_VALIDATION_DUMPS
      const settings_build_entry_t *group = &settings_build_registry[k];
      unsigned run = 0;
      deferred.count = deferred.total = 0;
      deferred.numbered_count = deferred.numbered_total = 0;
      info.deferred = (group->build == settings_build_video
            || group->build == settings_build_ports
            || group->build == settings_build_main_menu
            || group->build == settings_build_input
            || group->build == settings_build_input_hotkey
            || group->build == settings_build_menu
            || group->build == settings_build_directory
            || group->build == settings_build_netplay
            || group->build == settings_build_user_interface)
            ? &deferred : NULL;

      /* Descriptor groups retain their title and end marker. */
      if (!group->build)
         rows = group->count + 2;
      else
#endif
      {
         setting_append_list(settings, k, list, &info, MENU_ENUM_LABEL_MAIN_MENU_STR);
         rows = info.index - i;
#ifndef RETROARCH_VALIDATION_DUMPS
         rows += deferred.total;
         if (group->build == settings_build_players)
            rows = MAX_USERS * info.index;
#endif
      }
      /* Leave the active builder intact until all its names have been
       * hashed. Reserve one key per possible row, including deferred ones. */
      {
         unsigned slots, needed;
         unsigned capacity = count + rows;
#ifndef RETROARCH_VALIDATION_DUMPS
         capacity += deferred.numbered_total;
#endif
         slots = (capacity * sizeof(*keys) + sizeof(**list) - 1)
               / sizeof(**list);
         /* Leave one row for the validation list terminator. */
         needed = info.index + slots + 1;
         if (needed > peak)
            peak = needed;
         while (needed > info.size + info.reserved)
            if (!SETTINGS_LIST_APPEND_internal(list, &info))
            {
               menu_setting_free_rows(*list, *list + info.index);
               goto error;
            }
         info.size += info.reserved;
         end = (settings_lazy_key_t*)(*list + info.size);
         keys = end - count;
         info.reserved = slots;
         info.size -= slots;
      }
#ifndef RETROARCH_VALIDATION_DUMPS
      if (group->build == settings_build_players)
      {
         settings_lazy_player_base = lists;
         settings_lazy_player_rows = info.index + RARCH_FIRST_META_KEY;
         keys = settings_index_players(keys, settings, *list, info.index,
               &total, end, bounds + lists);
         lists += MAX_USERS;
         count = (unsigned)(end - keys);
         menu_setting_free_rows(*list, *list + info.index);
         info.index = 0;
         continue;
      }
#endif
      total += rows;
#ifndef RETROARCH_VALIDATION_DUMPS
      if (!group->build)
      {
         settings_lazy_key_init(--keys, group->idx_label,
               msg_hash_to_str((enum msg_hash_enums)group->value_label));
         keys = settings_index_desc(keys, group->rows, group->count);
         count = (unsigned)(end - keys);
         bounds[lists] = count;
         settings_lazy_bounds[lists++] = (uint16_t)total;
         continue;
      }
#endif
      for (; i < info.index; i++)
      {
         const rarch_setting_t *row = *list + i;
#ifndef RETROARCH_VALIDATION_DUMPS
         /* Adjacent deferred runs share an insertion point. */
         while (run < deferred.count && i == deferred.runs[run].at)
            keys = settings_index_run(keys, &deferred.runs[run++]);
#endif
         if (row->type <= ST_GROUP)
            settings_lazy_key_init(--keys, row->enum_idx, row->name);
      }
#ifndef RETROARCH_VALIDATION_DUMPS
      /* Names may share a block. Release only after the entire group
       * has been hashed, then reuse the rows for the next builder. */
      menu_setting_free_rows(*list, *list + info.index);
      info.index = 0;
#endif
      count = (unsigned)(end - keys);
      bounds[lists] = count;
      settings_lazy_bounds[lists++] = (uint16_t)total;
#ifndef RETROARCH_VALIDATION_DUMPS
      if (group->build == settings_build_video)
      {
         unsigned screen;
         settings_lazy_screen_base = lists;
         for (screen = 0; screen < RETRO_VIDEO_VIEWS_MAX; screen++)
         {
            const settings_lazy_key_t *start = keys;
            keys = settings_index_screen(keys, &deferred, screen);
            total += (unsigned)(start - keys);
            count = (unsigned)(end - keys);
            bounds[lists] = count;
            settings_lazy_bounds[lists++] = (uint16_t)total;
         }
      }
#endif
   }
   settings_lazy_nbuilders = lists;
   settings_lazy_peak = peak;
   token = settings_lazy_learn(keys, count, bounds);
#ifdef RETROARCH_VALIDATION_DUMPS
   {
      rarch_setting_t *full = *list;
      MENU_SETTING_INITIALIZE(full, info.index);
   }
#else
   free(*list);
   *list = NULL;
#endif
   return token;

error:
   free(*list);
   *list = NULL;
   return NULL;
}

/**
 * menu_setting_new:
 * @mask               : Bitmask of settings to include.
 *
 * Request a list of settings based on @mask.
 *
 * Returns: settings list composed of all requested
 * settings on success, otherwise NULL.
 **/
#if defined(RETROARCH_VALIDATION_DUMPS)
/* Validation harness for settings-list refactoring.
 *
 * When the RETROARCH_SETTINGS_DUMP environment variable is set to a
 * file path, the fully constructed settings list is serialised there
 * in a canonical text form at menu init.  Dumps taken before and
 * after a registration refactor (e.g. converting imperative
 * CONFIG_* runs to setting_desc_t tables) must be byte-identical.
 *
 * Handler pointers cannot be compared across binaries, so the
 * handlers most affected by conversions are reported as symbolic
 * tags, and get_string_representation is exercised directly for
 * value types so that a wrongly wired representation callback shows
 * up as a differing string rather than an invisible pointer.
 *
 * Zero cost unless the environment variable is set. */
static void menu_setting_validation_dump(rarch_setting_t *list)
{
   unsigned i;
   RFILE *f;
   const char *path = getenv("RETROARCH_SETTINGS_DUMP");

   if (!path || !list)
      return;

   f = filestream_open(path,
         RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f)
      return;

   for (i = 0; list[i].type != ST_NONE; i++)
   {
      char repr[512];
      rarch_setting_t *s   = &list[i];
      const char *ok_tag   = "-";
      const char *left_tag = "-";
      const char *rght_tag = "-";
      const char *strt_tag = "0";
      const char *sel_tag  = "0";
      char dflt[64];

      if (s->actions->ok == setting_bool_action_left_with_refresh)
         ok_tag   = "boolrefL";
      else if (s->actions->ok == setting_action_ok_uint)
         ok_tag   = "okuint";
      if (s->actions->left == setting_bool_action_left_with_refresh)
         left_tag = "boolrefL";
      else if (s->actions->left == setting_uint_action_left_with_refresh)
         left_tag = "uintrefL";
      else if (s->actions->left == setting_uint_action_left_default)
         left_tag = "Du";
      else if (s->actions->left == setting_int_action_left_default)
         left_tag = "Di";
      else if (s->actions->left == setting_bool_action_ok_default)
         left_tag = "Db";
      else if (s->actions->left == setting_fraction_action_left_default)
         left_tag = "Df";
      else if (s->actions->left)
         left_tag = "C";
      else
         left_tag = "0";
      if (s->actions->right == setting_bool_action_right_with_refresh)
         rght_tag = "boolrefR";
      else if (s->actions->right == setting_uint_action_right_with_refresh)
         rght_tag = "uintrefR";
      else if (s->actions->right == setting_uint_action_right_default)
         rght_tag = "Du";
      else if (s->actions->right == setting_int_action_right_default)
         rght_tag = "Di";
      else if (s->actions->right == setting_bool_action_ok_default)
         rght_tag = "Db";
      else if (s->actions->right == setting_fraction_action_right_default)
         rght_tag = "Df";
      else if (s->actions->right)
         rght_tag = "C";
      else
         rght_tag = "0";
      if (s->actions->start == setting_generic_action_start_default)
         strt_tag = "D";
      else if (s->actions->start)
         strt_tag = "C";
      if (s->actions->sel == setting_generic_action_ok_default)
         sel_tag  = "D";
      else if (s->actions->sel)
         sel_tag  = "C";

      dflt[0] = '\0';
      repr[0] = '\0';

      switch (s->type)
      {
         case ST_BOOL:
            snprintf(dflt, sizeof(dflt), "%d",
                  s->data.number.initial.boolean ? 1 : 0);
            break;
         case ST_INT:
            snprintf(dflt, sizeof(dflt), "%d",
                  s->data.number.initial.integer);
            break;
         case ST_UINT:
            snprintf(dflt, sizeof(dflt), "%u",
                  s->data.number.initial.unsigned_integer);
            break;
         case ST_SIZE:
            snprintf(dflt, sizeof(dflt), "%u",
                  (unsigned)s->data.number.initial.sizet);
            break;
         case ST_FLOAT:
            snprintf(dflt, sizeof(dflt), "%.6g",
                  s->data.number.initial.fraction);
            break;
         case ST_PATH:
         case ST_DIR:
         case ST_STRING:
         case ST_STRING_OPTIONS:
            snprintf(dflt, sizeof(dflt), "%s",
                  s->data.string ? s->data.string : "");
            break;
         default:
            break;
      }

      switch (s->type)
      {
         case ST_BOOL:
         case ST_INT:
         case ST_UINT:
         case ST_SIZE:
         case ST_FLOAT:
            if (s->actions->repr)
               s->actions->repr(s, repr, sizeof(repr));
            break;
         default:
            break;
      }

      filestream_printf(f,
            "%u|%s|%d|%d|%d|%08x|%02x|%.6g|%.6g|%.6g|%d|%d|%d|%d|%u|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s\n",
            i,
            s->name ? s->name : "",
            (int)s->type,
            (int)s->enum_idx,
            (int)s->enum_value_idx,
            (unsigned)s->flags,
            (unsigned)s->free_flags,
            (double)((s->type >= ST_BOOL && s->type <= ST_FLOAT) ? s->aux.range.min : 0.0f),
            (double)((s->type >= ST_BOOL && s->type <= ST_FLOAT) ? s->aux.range.max : 0.0f),
            (double)((s->flags & SD_FLAG_HAS_RANGE) ? s->data.number.step : 0.0f),
            (int)(s->type == ST_BIND || s->type == ST_FLOAT ? 0 : s->detail.offset_by),
            (int)s->ui_type,
            (int)s->browser_selection_type,
            (int)s->cmd_trigger_idx,
            (unsigned)s->size,
            dflt,
            (s->type == ST_FLOAT && setting_float_format(s))
                  ? setting_float_format(s) : "",
            ok_tag, left_tag, rght_tag, strt_tag, sel_tag,
            s->short_description ? s->short_description : "",
            ((s->type == ST_ACTION || (s->type >= ST_PATH && s->type <= ST_STRING_OPTIONS)) && s->aux.values)
                  ? s->aux.values : "",
            repr);
   }

   filestream_close(f);
}
#endif

rarch_setting_t *menu_setting_new(void)
{
   rarch_setting_t *list           = NULL;
   rarch_setting_t *token          = menu_setting_new_internal(&list);

   if (!token)
   {
      menu_setting_free(list);
      free(list);
      return NULL;
   }

#if defined(RETROARCH_VALIDATION_DUMPS)
   /* Descriptor-index referee: for every enum-bearing entry the
    * hand-sequenced build produced, construct the same setting from
    * the master index alone and compare. Pointer equality on the
    * interned actions tuple covers all eight callbacks at once. */
   if (getenv("RETROARCH_DESC_REFEREE"))
   {
      settings_t *settings = config_get_ptr();
      unsigned i2, n_checked = 0, n_nodesc = 0, n_ident = 0;
      unsigned n_nodesc_nonbind = 0;
      /* LV twins share one enum; only the first entry per enum is
       * reachable through find_enum, so only it is compared. */
      uint8_t *seen = (uint8_t*)calloc(MSG_LAST, 1);
      unsigned mm_act = 0, mm_name = 0, mm_tgt = 0, mm_def = 0;
      unsigned mm_rng = 0, mm_flag = 0, mm_other = 0;
      for (i2 = 0; list[i2].type != ST_NONE; i2++)
      {
         rarch_setting_t *e = &list[i2];
         const setting_desc_t *d;
         rarch_setting_t *sc = NULL;
         rarch_setting_info_t li = {0};
         rarch_setting_group_info_t gi, sgi;
         rarch_setting_t *one;
         bool diff = false;
         if (e->type > ST_GROUP || e->type == ST_GROUP)
            continue;
         if (e->enum_idx == MSG_UNKNOWN)
            continue;
         if (seen && seen[e->enum_idx])
            continue;
         if (seen)
            seen[e->enum_idx] = 1;
         n_checked++;
         if (!(d = settings_master_find(e->enum_idx)))
         {
            n_nodesc++;
            if (e->type != ST_BIND && n_nodesc_nonbind++ < 200)
               fprintf(stderr, "REFEREE nodesc(%u): %s\n",
                     (unsigned)e->type, e->name);
            continue;
         }
         li.index = 0;
         li.size  = 8;
         if (!(sc = (rarch_setting_t*)calloc(li.size, sizeof(*sc))))
            continue;
         {
            unsigned j2;
            for (j2 = 0; j2 < 8; j2++)
            {
               MENU_SETTING_INITIALIZE((&sc)[0], j2);
            }
         }
         gi.name  = "Referee";
         sgi.name = "Referee";
         settings_list_add_desc(&sc, &li, settings, d, 1,
               &gi, &sgi, MENU_ENUM_LABEL_MAIN_MENU_STR);
         if (li.index < 1)
         {
            free(sc);
            n_nodesc++;
            continue;
         }
         one = &sc[0];
         if (one->actions != e->actions)
         {
            mm_act++; diff = true;
            if (mm_act <= 20)
               fprintf(stderr, "REFEREE actions: %s\n", e->name);
         }
         if (!string_is_equal(one->name, e->name))
         {  mm_name++; diff = true; }
         if (one->value.target.string != e->value.target.string)
         {
            mm_tgt++; diff = true;
            if (mm_tgt <= 3)
               fprintf(stderr, "REFEREE target: %s\n", e->name);
         }
         if (memcmp(&one->data, &e->data,
               sizeof(one->data)))
         {
            mm_def++; diff = true;
            if (mm_def <= 3)
               fprintf(stderr, "REFEREE default: %s\n", e->name);
         }
         if (((one->type >= ST_BOOL && one->type <= ST_FLOAT)
               && (one->aux.range.min != e->aux.range.min
               || one->aux.range.max != e->aux.range.max))
               || ((one->flags & SD_FLAG_HAS_RANGE) && one->data.number.step != e->data.number.step))
         {
            mm_rng++; diff = true;
            if (mm_rng <= 20)
               fprintf(stderr, "REFEREE range: %s\n", e->name);
         }
         if ((one->flags | SD_FLAG_ADVANCED)
               != (e->flags | SD_FLAG_ADVANCED))
         {
            mm_flag++; diff = true;
            if (mm_flag <= 20)
               fprintf(stderr, "REFEREE flags %08x vs %08x: %s\n",
                     one->flags, e->flags, e->name);
         }
         if (one->cmd_trigger_idx != e->cmd_trigger_idx
               || one->browser_selection_type != e->browser_selection_type
               || one->type != e->type)
         {
            mm_other++; diff = true;
            if (mm_other <= 20)
               fprintf(stderr, "REFEREE other: %s\n", e->name);
         }
         if (!diff)
            n_ident++;
         menu_setting_free(sc);
         free(sc);
      }
      if (seen)
         free(seen);
      fprintf(stderr,
            "DESC_REFEREE checked=%u identical=%u no-desc=%u nonbind-nodesc=%u "
            "act=%u name=%u tgt=%u def=%u rng=%u flag=%u other=%u\n",
            n_checked, n_ident, n_nodesc, n_nodesc_nonbind,
            mm_act, mm_name, mm_tgt, mm_def, mm_rng, mm_flag, mm_other);
      /* Per-builder verdict: a build function may only collapse into
       * the registry walker when every entry it produces is
       * index-identical; print the green list. */
      {
         unsigned k2, b2 = 0;
         for (k2 = 0; k2 < settings_lazy_nbuilders; k2++)
         {
            unsigned lo2 = b2;
            unsigned hi2 = settings_lazy_bounds[k2];
            unsigned bad2 = 0, tot2 = 0, nd2 = 0;
            for (i2 = lo2; i2 < hi2 && list[i2].type != ST_NONE; i2++)
            {
               rarch_setting_t *e2 = &list[i2];
               const setting_desc_t *d2;
               if (e2->type >= ST_GROUP || e2->enum_idx == MSG_UNKNOWN)
                  continue;
               tot2++;
               if (!(d2 = settings_master_find(e2->enum_idx)))
               {
                  nd2++;
                  continue;
               }
            }
            fprintf(stderr, "BUILDER %u span=%u..%u settings=%u nodesc=%u\n",
                  k2, lo2, hi2, tot2, nd2);
            b2 = hi2;
         }
      }
   }
   menu_setting_validation_dump(list);
   menu_displaylist_validation_dump(list);
   menu_setting_free(list);
   free(list);
#endif

   /* The caller owns this terminator and the tables following it. */
   settings_lazy_token = token;
   return token;
}
