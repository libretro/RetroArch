/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2018 - Alfredo Monclús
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

#include <memory/mempool.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>

#include <file/file_path.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <formats/image.h>
#include <string/stdstring.h>
#include <gfx/math/matrix_types.h>
#include <streams/file_stream.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>
#include "../menu_playlist_index.h"
#include <math.h>
#include <retro_math.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../gfx/gfx_surface.h"
#include "../../frontend/frontend_driver.h"

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../menu_value_color.h"
#include "../menu_media_controls.h"
#include "../../frontend/clipboard.h"
#include "../menu_media_browser.h"
#include "../menu_str.h"
#include "../menu_entries.h"
#include "../menu_screensaver.h"

#include "../../gfx/gfx_animation.h"
#include "../../gfx/gfx_thumbnail.h"
#include "xmb_effects.h"
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include "../../gfx/common/win32_common.h"
#endif

#include "../../configuration.h"
#include "../../content.h"
#include "../../core_info.h"
#include "../../file_path_special.h"
#include "menu_core_art.h"
#include "menu_settings_icons.h"
#include "../../input/input_osk.h"
#include "../../tasks/tasks_internal.h"
#include "../../msg_hash_lbl_str.h"

#ifdef HAVE_AUDIOMIXER
#include "../../audio/audio_driver.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../../cheevos/cheevos_menu.h"
#endif

/* Force a helper out of line even though it has a single call site.
 *
 * Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.
 *
 * Two reasons it is needed here.  An inlined helper's stack slots are
 * charged to the caller's frame on every call, whether or not the
 * helper's branch is taken, which matters on the per-entry draw path.
 * And xmb_frame() is already factored into named phases, but the ones
 * called exactly once get inlined straight back into it, so branches
 * that are not taken on a given frame still occupy the fall-through
 * path in L1i.
 *
 * Under -Os the compiler already optimises for size and the forced
 * outlining only adds call overhead, so it is disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define XMB_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define XMB_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define XMB_NOINLINE __declspec(noinline)
#else
#define XMB_NOINLINE
#endif

#define XMB_RIBBON_ROWS (64)
#define XMB_RIBBON_COLS (64)
#define XMB_RIBBON_VERTICES (XMB_RIBBON_ROWS * (2 * XMB_RIBBON_COLS)) - (2 * XMB_RIBBON_COLS)

#define XMB_TAB_MAX_LENGTH 255

#define XMB_DELAY (166.66667f)
#define XMB_PARENT_DEPTHS 8

/* How long (us) xmb_render() keeps retrying xmb_set_title()
 * while an async-loaded icon handle is still unresolved */
#define XMB_ICON_RETRY_TIMEOUT 1000000

#define XMB_EASING_ALPHA EASING_OUT_CIRC
#define XMB_EASING_XY    EASING_OUT_QUAD

/* Specifies minimum period (in usec) between
 * tab switch events when input repeat is
 * active (i.e. when navigating between top level
 * menu categories by *holding* left/right on
 * RetroPad or keyboard)
 * > Note: We want to set a value of 100 ms
 *   here, but doing so leads to bad pacing when
 *   running at 60 Hz (due to random frame time
 *   deviations - input repeat cycles always take
 *   slightly more or less than 100 ms, so tab
 *   switches occur every n or (n + 1) frames,
 *   which gives the appearance of stuttering).
 *   Reducing the delay by 1 ms accommodates
 *   any timing fluctuations, resulting in
 *   smooth motion */
#define XMB_TAB_SWITCH_REPEAT_DELAY (99000)
#define XMB_ACTION_BAR_TIMEOUT 4000000
#define XMB_ACTION_BAR_HEIGHT(font, height) \
   MIN((int)MAX(28.0f, (font) * 1.6f), (int)(height) / 4)

/* XMB does not have a clean colour theme
 * implementation. Until this is available,
 * the menu screensaver tint will be set to
 * a fixed colour: HTML WhiteSmoke */
#define XMB_SCREENSAVER_TINT 0xF5F5F5

enum
{
   XMB_TEXTURE_MAIN_MENU = 0,
   XMB_TEXTURE_SETTINGS,
   XMB_TEXTURE_HISTORY,
   XMB_TEXTURE_FAVORITES,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   XMB_TEXTURE_IMAGES,
#endif
   XMB_TEXTURE_MUSICS,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   XMB_TEXTURE_MOVIES,
#endif
#ifdef HAVE_NETWORKING
   XMB_TEXTURE_NETPLAY,
   XMB_TEXTURE_ROOM,
   XMB_TEXTURE_ROOM_LAN,
   XMB_TEXTURE_ROOM_RELAY,
#endif
   XMB_TEXTURE_SETTING,
   XMB_TEXTURE_SUBSETTING,
   XMB_TEXTURE_ARROW,
   XMB_TEXTURE_RUN,
   XMB_TEXTURE_CLOSE,
   XMB_TEXTURE_RESUME,
   XMB_TEXTURE_SAVESTATE,
   XMB_TEXTURE_LOADSTATE,
   XMB_TEXTURE_UNDO,
   XMB_TEXTURE_CORE_INFO,
   XMB_TEXTURE_BLUETOOTH,
   XMB_TEXTURE_WIFI,
   XMB_TEXTURE_CORE_OPTIONS,
   XMB_TEXTURE_INPUT_REMAPPING_OPTIONS,
   XMB_TEXTURE_CHEAT_OPTIONS,
   XMB_TEXTURE_DISK_OPTIONS,
   XMB_TEXTURE_SHADER_OPTIONS,
   XMB_TEXTURE_ACHIEVEMENT_LIST,
   XMB_TEXTURE_SCREENSHOT,
   XMB_TEXTURE_RELOAD,
   XMB_TEXTURE_RENAME,
   XMB_TEXTURE_FILE,
   XMB_TEXTURE_FOLDER,
   XMB_TEXTURE_ZIP,
   XMB_TEXTURE_FAVORITE,
   XMB_TEXTURE_ADD_FAVORITE,
   XMB_TEXTURE_IMAGE,
   XMB_TEXTURE_MUSIC,
   XMB_TEXTURE_MOVIE,
   XMB_TEXTURE_CORE,
   XMB_TEXTURE_RDB,
   XMB_TEXTURE_CURSOR,
   XMB_TEXTURE_SWITCH_ON,
   XMB_TEXTURE_SWITCH_OFF,
   XMB_TEXTURE_CLOCK,
   XMB_TEXTURE_BATTERY_FULL,
   XMB_TEXTURE_BATTERY_CHARGING,
   XMB_TEXTURE_BATTERY_80,
   XMB_TEXTURE_BATTERY_60,
   XMB_TEXTURE_BATTERY_40,
   XMB_TEXTURE_BATTERY_20,
   XMB_TEXTURE_POINTER,
   XMB_TEXTURE_ADD,
   XMB_TEXTURE_KEY,
   XMB_TEXTURE_KEY_HOVER,
   XMB_TEXTURE_DIALOG_SLICE,
   XMB_TEXTURE_ACHIEVEMENTS,
   XMB_TEXTURE_AUDIO,
   XMB_TEXTURE_EXIT,
   XMB_TEXTURE_FRAMESKIP,
   XMB_TEXTURE_INFO,
   XMB_TEXTURE_NETWORK,
   XMB_TEXTURE_POWER,
   XMB_TEXTURE_SAVING,
   XMB_TEXTURE_UPDATER,
   XMB_TEXTURE_VIDEO,
   XMB_TEXTURE_RECORD,
   XMB_TEXTURE_INPUT_SETTINGS,
   XMB_TEXTURE_MIXER,
   XMB_TEXTURE_LOG,
   XMB_TEXTURE_OSD,
   XMB_TEXTURE_UI,
   XMB_TEXTURE_USER,
   XMB_TEXTURE_PRIVACY,
   XMB_TEXTURE_LATENCY,
   XMB_TEXTURE_DRIVERS,
   XMB_TEXTURE_PLAYLIST,
   XMB_TEXTURE_QUICKMENU,
   XMB_TEXTURE_REWIND,
   XMB_TEXTURE_OVERLAY,
   XMB_TEXTURE_OVERRIDE,
   XMB_TEXTURE_NOTIFICATIONS,
   XMB_TEXTURE_STREAM,
   XMB_TEXTURE_SHUTDOWN,
   XMB_TEXTURE_INPUT_DPAD_U,
   XMB_TEXTURE_INPUT_DPAD_D,
   XMB_TEXTURE_INPUT_DPAD_L,
   XMB_TEXTURE_INPUT_DPAD_R,
   XMB_TEXTURE_INPUT_STCK_U,
   XMB_TEXTURE_INPUT_STCK_D,
   XMB_TEXTURE_INPUT_STCK_L,
   XMB_TEXTURE_INPUT_STCK_R,
   XMB_TEXTURE_INPUT_STCK_P,
   XMB_TEXTURE_INPUT_SELECT,
   XMB_TEXTURE_INPUT_START,
   XMB_TEXTURE_INPUT_BTN_U,
   XMB_TEXTURE_INPUT_BTN_D,
   XMB_TEXTURE_INPUT_BTN_L,
   XMB_TEXTURE_INPUT_BTN_R,
   XMB_TEXTURE_INPUT_LB,
   XMB_TEXTURE_INPUT_RB,
   XMB_TEXTURE_INPUT_LT,
   XMB_TEXTURE_INPUT_RT,
   XMB_TEXTURE_INPUT_ADC,
   XMB_TEXTURE_INPUT_BIND_ALL,
   XMB_TEXTURE_INPUT_MOUSE,
   XMB_TEXTURE_INPUT_LGUN,
   XMB_TEXTURE_INPUT_TURBO,
   XMB_TEXTURE_CHECKMARK,
   XMB_TEXTURE_MENU_ADD,
   XMB_TEXTURE_BRIGHTNESS,
   XMB_TEXTURE_PAUSE,
   XMB_TEXTURE_DEFAULT,
   XMB_TEXTURE_DEFAULT_CONTENT,
   XMB_TEXTURE_MENU_APPLY_TOGGLE,
   XMB_TEXTURE_MENU_APPLY_COG,
   XMB_TEXTURE_DISC,
   /* Only Monochrome has this set. Other themes stop at DISC. */
   XMB_TEXTURE_MONO_FIRST,
   XMB_TEXTURE_MONO_ACCESSIBILITY = XMB_TEXTURE_MONO_FIRST,
   XMB_TEXTURE_MONO_AI_SERVICE,
   XMB_TEXTURE_MONO_AI_ENABLE,
   XMB_TEXTURE_MONO_HELP,
   XMB_TEXTURE_MONO_WIFI_SETTINGS,
   XMB_TEXTURE_MONO_WIFI_SCAN,
   XMB_TEXTURE_MONO_WIFI_DISCONNECT,
   XMB_TEXTURE_GLYPH_FIRST,
   XMB_TEXTURE_QR_FIRST = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_COUNT,
   XMB_TEXTURE_LAST = XMB_TEXTURE_QR_FIRST + MENU_QR_ICON_COUNT
};

enum
{
   XMB_SYSTEM_TAB_MAIN = 0,
   XMB_SYSTEM_TAB_SETTINGS,
   XMB_SYSTEM_TAB_HISTORY,
   XMB_SYSTEM_TAB_FAVORITES,
   XMB_SYSTEM_TAB_MUSIC,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   XMB_SYSTEM_TAB_VIDEO,
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   XMB_SYSTEM_TAB_IMAGES,
#endif
#ifdef HAVE_NETWORKING
   XMB_SYSTEM_TAB_NETPLAY,
#endif
   XMB_SYSTEM_TAB_ADD,
   XMB_SYSTEM_TAB_CONTENTLESS_CORES,
#if defined(HAVE_LIBRETRODB)
   XMB_SYSTEM_TAB_EXPLORE,
#endif

   /* End of this enum - use the last one to determine num of possible tabs */
   XMB_SYSTEM_TAB_MAX_LENGTH
};

enum xmb_pending_thumbnail_type
{
   XMB_PENDING_THUMBNAIL_NONE = 0,
   XMB_PENDING_THUMBNAIL_RIGHT,
   XMB_PENDING_THUMBNAIL_LEFT,
   XMB_PENDING_THUMBNAIL_BOTH,
   XMB_PENDING_THUMBNAIL_ICONS
};

/* NOTE: If you change this you HAVE to update
 * xmb_alloc_node().
 *
 * Layout rule: everything xmb_draw_item() reads for a visible entry
 * lives at the front, so a node's entire per-frame working set is one
 * 64-byte cacheline.  One node is allocated per list entry, so a MAME
 * or FBNeo playlist means tens of thousands of them; the draw path
 * walks the visible window every frame and nothing else, so any cold
 * member placed ahead of the hot ones costs a line fetch (and, once
 * the node grows past a page, a dTLB entry) per entry per frame.
 *
 * Only visible playlist entries acquire an icon. Path resolution uses
 * one scratch buffer shared by the driver. */
typedef struct
{
   /* --- hot: xmb_draw_item(), every visible entry, every frame --- */
   float alpha;
   float label_alpha;
   uint16_t core_platform;
   bool borrowed_icon;
   bool borrowed_content;
   float zoom;
   float x;
   float y;
   gfx_surface_t *icon;
   gfx_surface_t *content_icon;
   /* --- cold --- */
   char *fullpath;
   gfx_thumbnail_t *thumbnail_icon; /* lazily allocated, may be NULL */
} xmb_node_t;

static void xmb_set_core_platform(void *data, unsigned platform)
{
   ((xmb_node_t*)data)->core_platform = platform;
}

enum xmb_drag_mode
{
   XMB_DRAG_NONE = 0,
   XMB_DRAG_DETECTING,
   XMB_DRAG_HORIZONTAL,
   XMB_DRAG_VERTICAL
};

typedef struct
{
   char *path;
   char *label;
   size_t capacity;
   size_t selection;
   unsigned system_tab;
   unsigned type;
} xmb_tab_selection_t;

typedef struct
{
   int y;
   int height;
   unsigned count;
   enum menu_action actions[4];
   enum msg_hash_enums labels[4];
   bool controller_hint;
} xmb_action_bar_t;

typedef struct
{
   int x, y, width, row_height, rows;
   int general_y;
   unsigned general_rows;
   float font_scale;
   size_t first;
} xmb_context_layout_t;

/* The outgoing menu list owns neither the database map nor theme surfaces.
 * Keep semantic identifiers, and borrow current surfaces only while drawing. */
typedef struct
{
   char *label;
   char *db_name;
   char *sublabel;
   size_t entry_idx;
   enum msg_hash_enums enum_idx;
   unsigned type;
} xmb_context_row_t;

typedef struct
{
   uintptr_t clock_icon;
   uintptr_t charging, full, level_80, level_60, level_40, level_20;
} xmb_status_icons_t;

typedef struct
{
   const char *timedate, *battery;
   uintptr_t clock_icon, battery_icon;
   int timedate_width, battery_width;
} xmb_status_data_t;

typedef struct
{
   float x, y, width, height, scale, baseline, icon_size;
   float date_right, date_width, clock_x, battery_right, battery_icon_x;
} xmb_status_layout_t;

typedef struct
{
   uint64_t step, pixel;
} xmb_ticker_origin_t;

typedef struct
{
   enum msg_hash_enums enum_idx;
   unsigned type;
} xmb_parent_icon_t;

typedef struct
{
   float shift, selected_alpha, passive_alpha;
} xmb_parent_motion_t;

typedef struct
{
   xmb_parent_icon_t icons[16];
   xmb_parent_motion_t start;
   unsigned count, selected;
} xmb_parent_icons_t;

#include "menu_core_aliases.h"
#include "xmb_monochrome.h"
#include "menu_icon_size.h"

#include "menu_main_editor.h"

typedef struct xmb_handle
{
   menu_main_editor_t main_editor;
   bool main_layout;
   unsigned main_scale[3];
   /* The ribbon's grid, drawn by the ribbon programs */
   gfx_display_mesh_t *ribbon_mesh;
   bool ribbon_mesh_attempted;
   gfx_thumbnail_path_data_t *icon_paths;
#ifdef HAVE_SHADERPIPELINE
   /* The background effects, installed once */
   const gfx_display_effect_t *effects[XMB_EFFECT_COUNT];
#endif
   /* Keeps track of the last time tabs were switched
    * via a MENU_ACTION_LEFT/MENU_ACTION_RIGHT event */
   retro_time_t last_tab_switch_time; /* uint64_t alignment */
   retro_time_t draw_entry_hold_until;
   retro_time_t action_bar_last_activity;
   xmb_ticker_origin_t context_ticker;
   unsigned changed_setting_color;
   struct menu_value_tint_cache changed_tint;
   /* Deadline (us) until which xmb_render() retries
    * xmb_set_title() after a context reset left an
    * async-loaded sidebar / db-node icon unresolved; zero
    * when no retry is pending */
   retro_time_t current_menu_icon_retry_until;

   char *bg_file_path;
   /* The font the clock's cached width was measured with */
   const void *timedate_font;

   xmb_context_row_t *context_rows;
   char *context_title;
   size_t context_selection;
   size_t context_option;
   size_t context_first;
   unsigned context_count;
   unsigned context_depth;
   unsigned submenu_order_count;
   unsigned char submenu_order[XMB_PARENT_DEPTHS];
   float submenu_progress;
   int submenu_from_depth;
   menu_rows_t horizontal_list;   /* ptr alignment */
   /* Maps console tabs to playlist database names */
   struct menu_playlist_index playlist_node_index;

   xmb_node_t main_menu_node;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   xmb_node_t images_tab_node;
#endif
   xmb_node_t music_tab_node;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   xmb_node_t video_tab_node;
#endif
   xmb_node_t settings_tab_node;
   xmb_node_t history_tab_node;
   xmb_node_t favorites_tab_node;
   xmb_node_t add_tab_node;
   xmb_node_t contentless_cores_tab_node;
#if defined(HAVE_LIBRETRODB)
   xmb_node_t explore_tab_node;
#endif
   xmb_node_t netplay_tab_node;
   menu_input_pointer_t pointer;
   enum menu_action pointer_bar_action;
   unsigned controls_input; /* 0: initial mode, 1: gamepad/keyboard, 2: pointer */
   menu_media_controls_t media;
   menu_core_art_t core_art;
   struct xmb_mono_art *mono_core_icons;
   size_t mono_core_count;
   struct xmb_mono_art *playlist_art;
   size_t playlist_art_count;
   menu_tile_icon_set_t browser_icons;

   /* Touch drag state for direction locking */
   enum xmb_drag_mode drag_mode;
   float drag_start_x;
   float drag_start_y;
   float categories_drag_start_pos;
   size_t drag_start_selection;

   font_data_t *font;
   font_data_t *font2;
   font_data_t *font_bloom;
   bool font_bloom_layout;
   video_font_raster_block_t raster_block;
   video_font_raster_block_t raster_block2;
   video_font_raster_block_t raster_block_bloom;

   size_t (*word_wrap)(
         char *s, size_t len,
         const char *src, size_t src_len,
         int line_width, int wideglyph_width, unsigned max_lines);

   menu_screensaver_t *screensaver;

   struct {
      gfx_thumbnail_t previous_picture;
      gfx_thumbnail_t right;
      gfx_thumbnail_t left;
      gfx_thumbnail_t icon;
      gfx_thumbnail_t savestate;
      gfx_thumbnail_t camera;      /* Settings > Camera > Preview */
      enum xmb_pending_thumbnail_type pending;
      enum xmb_pending_thumbnail_type pending_icons;
   } thumbnails;

   struct
   {
      gfx_surface_t *bg;
      gfx_surface_t *list[XMB_TEXTURE_LAST];
   } textures;

   uintptr_t current_menu_icon;

   size_t categories_selection_ptr;
   size_t categories_selection_ptr_old;
   size_t selection_ptr_old;
   size_t fullscreen_thumbnail_selection;

   xmb_tab_selection_t *tab_selection[XMB_TAB_MAX_LENGTH];

   int depth;
   int old_depth;
   int icon_size;
   int cursor_size;
   int osk_textbox_x;
   int osk_textbox_y;
   int osk_textbox_w;
   int osk_textbox_h;
   int wideglyph_width;
   float font_glyph_width;
   float font2_glyph_width;
   /* The string wideglyph_width was measured from, and the
    * font_driver generation it was measured at. A font rebuilt
    * underneath - a language switch picks a different face - moves
    * the generation and the width is worked out again. */
   const char *wideglyph_str;
   uint32_t wideglyph_generation;

   unsigned categories_active_idx;
   unsigned categories_active_idx_old;
   /* The clock's width, at timedate_gen with timedate_font at
    * timedate_font_size; drawing thread only */
   unsigned timedate_gen;
   int timedate_width;

   float fullscreen_thumbnail_alpha;
   float x;
   float alpha;
   float alpha_list;
   float context_progress;
   float context_focus;
   unsigned context_general_rows;
   float above_subitem_offset;
   float above_item_offset;
   float active_item_factor;
   float under_item_offset;
   float shadow_offset;
   float font_size;
   float font2_size;
   /* The font size the clock's cached width was measured at */
   float timedate_font_size;
   float last_scale_factor;
   /* Snapshot of menu_scale_factor clamped to a floor of 1, taken by
    * xmb_layout() at the same time as scale_mod and the margins. The
    * draw path must read this rather than the live setting, so that
    * every scale-derived value on screen comes from one snapshot. */
   float scale_cap;

   float margins_screen_left;
   float margins_screen_top;
   float margins_setting_left;
   float margins_title_left;
   float margins_title_top;
   float margins_title_bottom;
   float margins_title;
   float margins_title_horizontal_offset;
   float last_margins_title;
   float last_margins_title_horizontal_offset;
   float margins_label_left;
   float margins_label_top;
   float icon_spacing_horizontal;
   float icon_spacing_vertical;
   float items_active_alpha;
   float items_active_zoom;
   float items_passive_alpha;
   float items_passive_zoom;
   float margins_dialog;
   float margins_slice;
   float categories_x_pos;
   float categories_passive_alpha;
   float categories_passive_zoom;
   float categories_active_zoom;
   float categories_active_alpha;

   uint8_t system_tab_end;
   uint8_t tabs[XMB_SYSTEM_TAB_MAX_LENGTH];

   char title_name[NAME_MAX_LENGTH];
   char title_name_alt[NAME_MAX_LENGTH];

   char entry_index_str[32];
   char entry_index_offset;

   /* The box's button labels as last measured */
   menu_dialog_label_widths_t label_widths;

   /* The message box's text as last wrapped and measured, by the
    * thread that draws it: a box whose text and layout are unchanged
    * draws from here. len is 0 when it holds nothing. */
   struct
   {
      char *lines[512];
      font_data_t *font;
      size_t len;
      size_t wrapped_len;
      uint32_t font_generation;
      float font_size;
      float margins_dialog;
      unsigned dims;
      unsigned line_count;
      unsigned rule_line; /* where the heading's rule goes; 0 for none */
      unsigned buttons;
      int wideglyph_width;
      int stack_h;
      int usable_width;
      int longest_width;
      bool assets_missing;
      bool heading;
      char text[MENU_LABEL_MAX_LENGTH];
      char wrapped[MENU_LABEL_MAX_LENGTH];
   } box_wrap;

   /* The menu font path the fonts are built from. xmb_render()
    * watches it alongside the scale factor and schedules the same
    * deferred rebuild. */
   char last_font_path[PATH_MAX_LENGTH];
   char savestate_thumbnail_file_path[PATH_MAX_LENGTH];
   /* Slot and state name the path above was built for: see
    * menu_savestate_thumbnail_path_update() */
   uint64_t savestate_thumbnail_key;
   char fullscreen_thumbnail_label[NAME_MAX_LENGTH];

   char thumbnails_left_status_prev;
   char thumbnails_right_status_prev;

   bool submenu_reversing;
   bool allow_horizontal_animation;
   bool allow_dynamic_wallpaper;
   bool wallpaper_request_failed;
   bool fullscreen_thumbnails_available;
   bool show_fullscreen_thumbnails;
   bool want_fullscreen_thumbnails;
   bool skip_thumbnail_reset;
   /* Set by xmb_populate_entries when it wanted to run
    * xmb_populate_dynamic_icons but deferred the work because the user
    * is actively mashing / holding a navigation button
    * (menu_st->scroll.acceleration > 0). xmb_render fires the actual
    * work on a later frame, once input settles and acceleration drops
    * to 0. This avoids the per-tab unload+path_data churn for
    * intermediate tabs the user blows through during held-repeat tab
    * traversal, without delaying the work behind any visible animation
    * — the instant input lets go, the populate runs. */
   bool pending_dynamic_icons_repopulate;
   bool show_thumbnails;
   bool show_mouse;
   bool show_screensaver;
   bool action_bar_active;
   bool pointer_action;
   bool show_playlist_tabs;
   bool show_horizontal_list;
   bool context_active;
   bool context_choice;
   bool context_edit;
   bool context_closing;
   bool context_press_active;
   bool use_ps3_layout;
   bool last_use_ps3_layout;
   bool assets_missing;
   bool use_monochrome;

   /* Favorites, History, Images, Music, Videos, user generated */
   bool is_playlist;
   bool is_playlist_tab;
   bool is_playlist_information;
   bool is_db_manager_list;
   bool is_explore_list;
   bool is_contentless_cores;

   /* Load Content file browser */
   bool is_file_list;
   bool is_quick_menu;
   bool is_state_slot;
   bool libretro_running;

   /* True from xmb_init() until the first xmb_frame() completes.
    * Used to skip the toggle-fade-in that would otherwise render
    * the very first frame at alpha=0 (a black screen) before the
    * fade-in animation starts. */
   bool is_first_frame;

   /* Per-instance layout scale modifiers (was file-scope static) */
   float scale_mod[8];
   /* Base item color: 0,0,0 for inverted themes, 1,1,1 otherwise
    * (was file-scope static xmb_item_color) */
   float item_color_base[16];

   /* Incremented on context destroy; the render path snapshots
    * this at frame start and bails if it changes mid-frame.
    * Prevents use-after-free on textures/fonts during driver
    * reinit under threaded video. */
   uint32_t context_generation;
   uint32_t context_pointer_pos;

   /* Surface size last seen by xmb_frame.  Updated every frame
    * from video_info->{width,height} so non-render code paths
    * (selection_pointer_changed, list_open_new, list_switch_new,
    * list_cache, pointer_up, layout) can read the size without
    * locking video_st via video_driver_get_output_dims. */
   /* The video size this was last laid out for, one word,
    * VIDEO_SCALE_PACK's layout. */
   unsigned last_dims;
   /* Word-wrap scratch for the sublabel line ticker, grown on demand
    * and kept for the menu's lifetime; it was malloc'd and freed on
    * every frame the ticker ran. */
   char  *wrap_scratch;
   size_t wrap_scratch_cap;

   /* Pointer dispatch can run independently of row drawing. */
   struct menu_row_view render_entry;
   /* Frame drawing borrows this until the next item, independently of
    * pointer dispatch's scratch entry. */
   struct menu_row_view draw_entry;
   char sublabel_ticker[MENU_LABEL_MAX_LENGTH];
   char draw_sublabel[MENU_LABEL_MAX_LENGTH];
   char draw_title[MENU_LABEL_MAX_LENGTH];
   struct menu_row_text draw_fields;
   xmb_parent_icons_t parent_icons[XMB_PARENT_DEPTHS];
} xmb_handle_t;

/* Compact halo for the back arrow. */
static const float xmb_selection_halo[12][3] = {
   {-1, 0, 0.10f}, {1, 0, 0.10f}, {0, -1, 0.10f}, {0, 1, 0.10f},
   {-2.5f, 0, 0.03f}, {2.5f, 0, 0.03f}, {0, -2.5f, 0.03f}, {0, 2.5f, 0.03f},
   {-1.8f, -1.8f, 0.03f}, {1.8f, -1.8f, 0.03f},
   {-1.8f, 1.8f, 0.03f}, {1.8f, 1.8f, 0.03f}
};


/* Constant color templates — safe to share across threads.
 * Mutable scratch copies are created on the stack where needed. */
static const float xmb_color_black[16] = {
   0.0f, 0.0f, 0.0f, 0.0f,
   0.0f, 0.0f, 0.0f, 0.0f,
   0.0f, 0.0f, 0.0f, 0.0f,
   0.0f, 0.0f, 0.0f, 0.0f,
};

static const float xmb_color_white[16] = {
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
};

/* Forward declarations */
extern int action_switch_thumbnail(const char *path,
      const char *label, unsigned type, size_t idx);
extern int action_delete_savestate(const char *path,
      const char *label, unsigned type, size_t idx);
static bool xmb_controls_bar(const xmb_handle_t *xmb);
static bool xmb_action_bar_visible(const xmb_handle_t *xmb);
static int xmb_action_bar_height(const xmb_handle_t *xmb, unsigned dims);
static int xmb_action_bar_top(const xmb_handle_t *xmb, unsigned dims);
static int xmb_menu_entry_action(void *userdata,
      struct menu_row_view *entry, size_t i, enum menu_action action);
static bool xmb_load_image(void *userdata, void *data,
      enum menu_image_type type);
static void xmb_context_bg_destroy(xmb_handle_t *xmb);
static void xmb_navigation_set(void *data, bool scroll);
static uintptr_t xmb_icon_get_id(xmb_handle_t *xmb,
      xmb_node_t *core_node, xmb_node_t *node,
      enum msg_hash_enums enum_idx, const char *enum_path,
      const char *enum_label, unsigned type, bool active,
      bool checked, int input_turbo_bind, unsigned input_turbo_button);


static INLINE float xmb_row_scale(const xmb_handle_t *xmb)
{
   if (xmb->main_layout)
   {
      const unsigned *scale = xmb->main_editor.history[xmb->main_editor.at].scale;
      return MAX(scale[1], scale[0] * 0.8f) * 0.01f;
   }
   return 1.0f;
}

static INLINE float xmb_item_y(const xmb_handle_t *xmb,
      int i, size_t current)
{
   float icon_spacing_vertical = xmb->icon_spacing_vertical;
   float delta = i - (int)current;
   if (xmb->main_layout && delta)
   {
      const unsigned *scale = xmb->main_editor.history[xmb->main_editor.at].scale;
      float gap = (scale[2] - 100.0f) * 0.005f;
      delta = delta * xmb_row_scale(xmb)
            + (delta < 0 ? -gap : gap);
   }

   if (i < (int)current)
   {
      if (!xmb->show_horizontal_list)
         return icon_spacing_vertical * (delta + xmb->above_subitem_offset);
      if (xmb->depth > 1)
         return icon_spacing_vertical * (delta + xmb->above_subitem_offset);
      return icon_spacing_vertical    * (delta + xmb->above_item_offset);
   }
   else if (i == (int)current)
      return icon_spacing_vertical    * xmb->active_item_factor;

   return icon_spacing_vertical       * (delta + xmb->under_item_offset);
}

/* Retained rows keep their list depth but follow the live layout geometry. */
static INLINE float xmb_parent_item_y(const xmb_handle_t *xmb,
      const xmb_parent_icons_t *parent, unsigned i, unsigned depth)
{
   float offset = xmb->under_item_offset;
   if (i == parent->selected)
      return xmb->icon_spacing_vertical * xmb->active_item_factor;
   if (i < parent->selected)
      offset = !xmb->show_horizontal_list || depth > 1
         ? xmb->above_subitem_offset : xmb->above_item_offset;
   return xmb->icon_spacing_vertical * ((int)i - (int)parent->selected + offset);
}

static INLINE bool xmb_row_contains_y(const xmb_handle_t *xmb,
      size_t i, size_t selection, int y)
{
   float height = xmb->icon_spacing_vertical;
   float centre = xmb_item_y(xmb, (int)i, selection) + xmb->margins_screen_top;
   if (i == selection)
      height *= xmb->active_item_factor;
   else
      height *= xmb_row_scale(xmb);
   return y > (int)(centre - height * 0.5f + 0.5f)
       && y < (int)(centre + height * 0.5f + 0.5f);
}

/* Keep the list edge as the fallback when even the nearest neighbour
 * is clipped. List caching and page swipes need only one boundary. */
static void xmb_calculate_visible_range(const xmb_handle_t *xmb,
      unsigned height, size_t list_size, unsigned current,
      unsigned *first, unsigned *last)
{
   unsigned j;

   if (first)
   {
      *first = 0;
      for (j = current; j-- > 0;)
      {
         float bottom = xmb_item_y(xmb, j, current)
               + xmb->margins_screen_top + xmb->icon_size;
         if (bottom < 0)
            break;
         *first = j;
      }
   }

   if (last)
   {
      *last = (unsigned)(list_size ? list_size - 1 : 0);
      for (j = current + 1; j < list_size; j++)
      {
         float top = xmb_item_y(xmb, j, current) + xmb->margins_screen_top;
         if (top > height)
            break;
         *last = j;
      }
   }
}

const char* xmb_theme_ident(void)
{
   unsigned menu_xmb_theme = config_get_ptr()->uints.menu_xmb_theme;

   switch (menu_xmb_theme)
   {
      case XMB_ICON_THEME_FLATUI:
         return "flatui";
      case XMB_ICON_THEME_FLATUX:
         return "flatux";
      case XMB_ICON_THEME_RETROSYSTEM:
         return "retrosystem";
      case XMB_ICON_THEME_PIXEL:
         return "pixel";
      case XMB_ICON_THEME_SYSTEMATIC:
         return "systematic";
      case XMB_ICON_THEME_DOTART:
         return "dot-art";
      case XMB_ICON_THEME_CUSTOM:
         return "custom";
      case XMB_ICON_THEME_MONOCHROME_INVERTED:
         return "monochrome";
      case XMB_ICON_THEME_AUTOMATIC:
         return "automatic";
      case XMB_ICON_THEME_AUTOMATIC_INVERTED:
         return "automatic";
      case XMB_ICON_THEME_DAITE:
         return "daite";
      case XMB_ICON_THEME_MONOCHROME:
      default:
         break;
   }
   return "monochrome";
}

/* Nodes come from a pool, not one malloc() per list entry: a list's
 * nodes are taken and given back as it is built and cleared, and a
 * large playlist reaches libc a few dozen times instead of once per
 * row. Every node goes back through xmb_free_node(), the
 * userdata_free hook of each list holding one. Lists can outlive the
 * driver, so once it is freed the pool is released by the last node
 * back. Main thread only. */
static mempool_t xmb_node_pool;
static mempool_t xmb_icon_pool;
static bool      xmb_node_pool_ready;
static bool      xmb_node_pool_release;

static void xmb_node_pool_release_if_idle(void)
{
   if (     xmb_node_pool_ready
         && xmb_node_pool_release
         && !xmb_node_pool.live)
   {
      mempool_deinit(&xmb_icon_pool);
      mempool_deinit(&xmb_node_pool);
      xmb_node_pool_ready   = false;
      xmb_node_pool_release = false;
   }
}

/* Initialise only the fields needed by a fresh row. */
static xmb_node_t *xmb_alloc_node(void)
{
   xmb_node_t *node;
   if (!xmb_node_pool_ready)
   {
      mempool_init(&xmb_node_pool, sizeof(xmb_node_t), 256);
      xmb_node_pool_ready = true;
   }
   xmb_node_pool_release = false;
   /* Pool blocks keep their previous contents: every field is set
    * below, as it was after malloc() */
   node = (xmb_node_t*)mempool_alloc(&xmb_node_pool);

   if (!node)
      return NULL;

   node->alpha          = node->label_alpha  = 0;
   node->core_platform  = 0;
   node->borrowed_icon  = node->borrowed_content = false;
   node->zoom           = node->x = node->y  = 0;
   node->icon           = node->content_icon = NULL;
   node->fullpath       = NULL;
   node->thumbnail_icon = NULL;

   return node;
}

/* Keep the asynchronous target stable as the visible range grows. */
static gfx_thumbnail_t *xmb_node_icons_get(xmb_node_t *node)
{
   if (!node->thumbnail_icon)
   {
      if (!xmb_icon_pool.block_size)
         mempool_init(&xmb_icon_pool, sizeof(*node->thumbnail_icon), 16);
      node->thumbnail_icon = (gfx_thumbnail_t*)mempool_alloc(&xmb_icon_pool);
      if (node->thumbnail_icon)
         gfx_thumbnail_init_blank(node->thumbnail_icon);
   }
   return node->thumbnail_icon;
}

static void xmb_node_icons_free(xmb_node_t *node)
{
   if (!node || !node->thumbnail_icon)
      return;
   if (node->thumbnail_icon->status == GFX_THUMBNAIL_STATUS_PENDING
         && node->thumbnail_icon->list_id == gfx_thumb_get_ptr()->list_id)
      gfx_thumbnail_cancel_pending_requests();
   gfx_thumbnail_reset(node->thumbnail_icon);
   mempool_free(&xmb_icon_pool, node->thumbnail_icon);
   node->thumbnail_icon = NULL;
}

static void xmb_node_detach_icons(xmb_node_t *node)
{
   if (node->borrowed_icon)
      node->icon = NULL;
   if (node->borrowed_content)
      node->content_icon = NULL;
   node->borrowed_icon = node->borrowed_content = false;
}

static void xmb_node_free_icons(xmb_node_t *node)
{
   xmb_node_detach_icons(node);
   gfx_surface_free(node->icon);
   gfx_surface_free(node->content_icon);
   node->icon         = NULL;
   node->content_icon = NULL;
}

static void xmb_free_node(xmb_node_t *node)
{
   if (!node)
      return;

   xmb_node_free_icons(node);

   /* Shared with every other node of the same list; released by
    * reference, never with free(). */
   if (node->fullpath)
      menu_str_unref(node->fullpath);

   node->fullpath = NULL;
   xmb_node_icons_free(node);

   mempool_free(&xmb_node_pool, node);
   xmb_node_pool_release_if_idle();
}

/* menu_rows_t::userdata_free hook.  Installed wherever a node is put
 * into a list, so that a list holding one knows how to take it apart
 * however it is destroyed -- including menu_rows_pop() and the bare
 * menu_rows_deinitialize() paths, which reached free() directly and
 * leaked whatever the node owned. */
static void xmb_free_node_cb(void *userdata)
{
   xmb_free_node((xmb_node_t*)userdata);
}

/**
 * @brief frees all xmb_node_t in a menu_rows_t
 *
 * menu_rows_t assumes userdata holds a simple structure and
 * free()'s it. Can't change this at the time because other
 * code depends on this behavior.
 *
 * @param list
 * @param actiondata whether to free actiondata too
 */
static void xmb_free_list_nodes(menu_rows_t *list, bool actiondata)
{
   unsigned i;
   unsigned size = list ? (unsigned)list->size : 0;
   uintptr_t tag = (uintptr_t)list;

   /* Kill any in-flight tweens whose subject points into a node we are
    * about to free.  Horizontal-list node highlight animations are tagged
    * with the address of their owning menu_rows_t (see
    * xmb_list_open_horizontal_list / xmb_list_switch_horizontal_list);
    * without this the next gfx_animation_update() would write through a
    * freed node->alpha.  No-op when nothing is tagged for this list. */
   gfx_animation_kill_by_tag(&tag);

   for (i = 0; i < size; ++i)
   {
      xmb_free_node((xmb_node_t*)menu_rows_get_userdata_at_offset(list, i));

      list->list[i].userdata = NULL;

      if (actiondata)
         menu_rows_free_actiondata(list, i);
   }
}

static float *xmb_gradient_ident(unsigned xmb_color_theme)
{
   static float gradient_golden[16]          = {
      174/255.0, 123/255.0,  44/255.0, 1.0,
      205/255.0, 174/255.0,  84/255.0, 1.0,
       58/255.0,  43/255.0,  24/255.0, 1.0,
       58/255.0,  43/255.0,  24/255.0, 1.0,
   };
   static float gradient_legacy_red[16]      = {
      171/255.0,  70/255.0,  59/255.0, 1.0,
      171/255.0,  70/255.0,  59/255.0, 1.0,
      190/255.0,  80/255.0,  69/255.0, 1.0,
      190/255.0,  80/255.0,  69/255.0, 1.0,
   };
   static float gradient_electric_blue[16]   = {
        1/255.0,   2/255.0,  67/255.0, 1.0,
        1/255.0,  73/255.0, 183/255.0, 1.0,
        1/255.0,  93/255.0, 194/255.0, 1.0,
        3/255.0, 162/255.0, 254/255.0, 1.0,
   };
   static float gradient_dark_purple[16]     = {
       20/255.0,  13/255.0,  20/255.0, 1.0,
       20/255.0,  13/255.0,  20/255.0, 1.0,
       92/255.0,  44/255.0,  92/255.0, 1.0,
      148/255.0,  90/255.0, 148/255.0, 1.0,
   };
   static float gradient_midnight_blue[16]   = {
       44/255.0,  62/255.0,  80/255.0, 1.0,
       44/255.0,  62/255.0,  80/255.0, 1.0,
       44/255.0,  62/255.0,  80/255.0, 1.0,
       44/255.0,  62/255.0,  80/255.0, 1.0,
   };
   static float gradient_apple_green[16]     = {
      102/255.0, 134/255.0,  58/255.0, 1.0,
      122/255.0, 131/255.0,  52/255.0, 1.0,
       82/255.0, 101/255.0,  35/255.0, 1.0,
       63/255.0,  95/255.0,  30/255.0, 1.0,
   };
   static float gradient_undersea[16]        = {
       23/255.0,  18/255.0,  41/255.0, 1.0,
       30/255.0,  72/255.0, 114/255.0, 1.0,
       52/255.0,  88/255.0, 110/255.0, 1.0,
       69/255.0, 125/255.0, 140/255.0, 1.0,
   };
   static float gradient_morning_blue[16]    = {
      221/255.0, 241/255.0, 254/255.0, 1.0,
      135/255.0, 206/255.0, 250/255.0, 1.0,
            0.7,       0.7,       0.7, 1.0,
      170/255.0, 200/255.0, 252/255.0, 1.0,
   };
   static float gradient_sunbeam[16]         = {
       20/255.0,  13/255.0,  20/255.0, 1.0,
       30/255.0,  72/255.0, 114/255.0, 1.0,
            0.7,       0.7,       0.7, 1.0,
            0.1,       0.0,       0.1, 1.0,
   };
   static float gradient_lime_green[16]      = {
      209/255.0, 255/255.0,  82/255.0, 1.0,
      146/255.0, 232/255.0,  66/255.0, 1.0,
       82/255.0, 101/255.0,  35/255.0, 1.0,
       63/255.0,  95/255.0,  30/255.0, 1.0,
   };
   static float gradient_pikachu_yellow[16]  = {
       63/255.0,  63/255.0,   1/255.0, 1.0,
      174/255.0, 174/255.0,   1/255.0, 1.0,
      191/255.0, 194/255.0,   1/255.0, 1.0,
      254/255.0, 221/255.0,   3/255.0, 1.0,
   };
   static float gradient_gamecube_purple[16] = {
       40/255.0,  20/255.0,  91/255.0, 1.0,
      160/255.0, 140/255.0, 211/255.0, 1.0,
      107/255.0,  92/255.0, 177/255.0, 1.0,
       84/255.0,  71/255.0, 132/255.0, 1.0,
   };
   static float gradient_famicom_red[16]     = {
      255/255.0, 191/255.0, 171/255.0, 1.0,
      119/255.0,  49/255.0,  28/255.0, 1.0,
      148/255.0,  10/255.0,  36/255.0, 1.0,
      206/255.0, 126/255.0, 110/255.0, 1.0,
   };
   static float gradient_flaming_hot[16]     = {
      231/255.0,  53/255.0,  53/255.0, 1.0,
      242/255.0, 138/255.0,  97/255.0, 1.0,
      236/255.0,  97/255.0,  76/255.0, 1.0,
      255/255.0, 125/255.0,   3/255.0, 1.0,
   };
   static float gradient_ice_cold[16]        = {
       66/255.0, 183/255.0, 229/255.0, 1.0,
       29/255.0, 164/255.0, 255/255.0, 1.0,
      176/255.0, 255/255.0, 247/255.0, 1.0,
      174/255.0, 240/255.0, 255/255.0, 1.0,
   };
   static float gradient_midgar[16]          = {
      255/255.0,   0/255.0,   0/255.0, 1.0,
        0/255.0,   0/255.0, 255/255.0, 1.0,
        0/255.0, 255/255.0,   0/255.0, 1.0,
       32/255.0,  32/255.0,  32/255.0, 1.0,
   };
   static float gradient_volcanic_red[16]    = {
            1.0,       0.0,       0.1, 1.0,
            1.0,       0.1,       0.0, 1.0,
            0.1,       0.0,       0.1, 1.0,
            0.1,       0.0,       0.1, 1.0,
   };
   static float gradient_dark[16]            = {
           0.05,      0.05,      0.05, 1.0,
           0.05,      0.05,      0.05, 1.0,
           0.05,      0.05,      0.05, 1.0,
           0.05,      0.05,      0.05, 1.0,
   };
   static float gradient_light[16]           = {
           0.50,      0.50,      0.50, 1.0,
           0.50,      0.50,      0.50, 1.0,
           0.50,      0.50,      0.50, 1.0,
           0.50,      0.50,      0.50, 1.0,
   };
   static float gradient_gray_dark[16]       = {
       16/255.0,  16/255.0,  16/255.0, 1.0,
       16/255.0,  16/255.0,  16/255.0, 1.0,
       16/255.0,  16/255.0,  16/255.0, 1.0,
       16/255.0,  16/255.0,  16/255.0, 1.0,
   };
   static float gradient_gray_light[16]      = {
       32/255.0,  32/255.0,  32/255.0, 1.0,
       32/255.0,  32/255.0,  32/255.0, 1.0,
       32/255.0,  32/255.0,  32/255.0, 1.0,
       32/255.0,  32/255.0,  32/255.0, 1.0,
   };

   switch (xmb_color_theme)
   {
      case XMB_THEME_DARK_PURPLE:
         return &gradient_dark_purple[0];
      case XMB_THEME_MIDNIGHT_BLUE:
         return &gradient_midnight_blue[0];
      case XMB_THEME_GOLDEN:
         return &gradient_golden[0];
      case XMB_THEME_ELECTRIC_BLUE:
         return &gradient_electric_blue[0];
      case XMB_THEME_APPLE_GREEN:
         return &gradient_apple_green[0];
      case XMB_THEME_UNDERSEA:
         return &gradient_undersea[0];
      case XMB_THEME_VOLCANIC_RED:
         return &gradient_volcanic_red[0];
      case XMB_THEME_DARK:
         return &gradient_dark[0];
      case XMB_THEME_LIGHT:
         return &gradient_light[0];
      case XMB_THEME_MORNING_BLUE:
         return &gradient_morning_blue[0];
      case XMB_THEME_SUNBEAM:
         return &gradient_sunbeam[0];
      case XMB_THEME_LIME:
         return &gradient_lime_green[0];
      case XMB_THEME_MIDGAR:
         return &gradient_midgar[0];
      case XMB_THEME_PIKACHU_YELLOW:
         return &gradient_pikachu_yellow[0];
      case XMB_THEME_GAMECUBE_PURPLE:
         return &gradient_gamecube_purple[0];
      case XMB_THEME_FAMICOM_RED:
         return &gradient_famicom_red[0];
      case XMB_THEME_FLAMING_HOT:
         return &gradient_flaming_hot[0];
      case XMB_THEME_ICE_COLD:
         return &gradient_ice_cold[0];
      case XMB_THEME_LEGACY_RED:
         return &gradient_legacy_red[0];
      case XMB_THEME_GRAY_DARK:
         return &gradient_gray_dark[0];
      case XMB_THEME_GRAY_LIGHT:
         return &gradient_gray_light[0];
      default:
         return &gradient_dark[0];
   }
}

static size_t xmb_list_get_selection(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (!xmb)
      return 0;

   return xmb->categories_selection_ptr;
}

static size_t xmb_list_get_size(void *data,
      enum menu_list_type type)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   switch (type)
   {
      case MENU_LIST_PLAIN:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            menu_list_t *menu_list     = menu_st->entries.list;
            if (menu_list)
               return MENU_LIST_GET_STACK_SIZE(menu_list, 0);
         }
         break;
      case MENU_LIST_HORIZONTAL:
         return xmb->horizontal_list.size;
      case MENU_LIST_TABS:
         return xmb->system_tab_end;
      default:
         break;
   }

   return 0;
}

static void *xmb_list_get_entry(void *data,
      enum menu_list_type type, unsigned i)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   size_t list_size  = 0;

   switch (type)
   {
      case MENU_LIST_PLAIN:
         {
            struct menu_state *menu_st = menu_state_get_ptr();
            menu_list_t *menu_list     = menu_st->entries.list;
            menu_rows_t *menu_stack    = MENU_LIST_GET_SELECTION(menu_list,  0);
            list_size                  = MENU_LIST_GET_STACK_SIZE(menu_list, 0);
            if (i < list_size)
               return (void*)&menu_stack->list[i];
         }
         break;
      case MENU_LIST_HORIZONTAL:
         list_size = xmb->horizontal_list.size;
         if (i < list_size)
            return (void*)&xmb->horizontal_list.list[i];
         break;
      default:
         break;
   }

   return NULL;
}

static void xmb_draw_icon(
      void *userdata,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      unsigned video_dims,
      bool shadows_enable,
      bool plastic,
      int icon_size_x,
      int icon_size_y,
      uintptr_t texture,
      float x,
      float y,
      float alpha,
      float rotation,
      float scale_factor,
      float *color,
      float shadow_offset,
      math_matrix_4x4 *mymat)
{
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   math_matrix_4x4 mymat_tmp;
   unsigned width  = VIDEO_SCALE_W(video_dims);
   unsigned height = VIDEO_SCALE_H(video_dims);

   /* Skip drawing when the texture hasn't loaded yet
    * (async loads start at 0 and are written on completion) */
   if (!texture)
      return;

   if (     (x < (-icon_size_x / 2.0f))
         || (x > width)
         || (y < (icon_size_y / 2.0f))
         || (y > height + icon_size_y)
      )
      return;

   /* Every draw below goes through dispctx; without one there is
    * nothing to render (the context is torn down around a video
    * driver reinit while cached frames may still be submitted). */
   if (!dispctx)
      return;

   /* Standalone panel draws may have no frame matrix. */
   if (!dispctx->handles_transform && !mymat)
      mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Borrow the frame's default MVP unchanged for ordinary icons.
    * Left multiplication by a Z rotation and XY scale only changes
    * the first two rows. Never modify the shared frame matrix. */
   if (!dispctx->handles_transform && (rotation != 0.0f || scale_factor != 1.0f))
   {
      unsigned col;
      float cosine = rotation != 0.0f ? cosf(rotation) : 1.0f;
      float sine   = rotation != 0.0f ? sinf(rotation) : 0.0f;

      for (col = 0; col < 4; col++)
      {
         float vx = MAT_ELEM_4X4(*mymat, 0, col);
         float vy = MAT_ELEM_4X4(*mymat, 1, col);
         float rx = rotation != 0.0f ? cosine * vx - sine * vy : vx;
         float ry = rotation != 0.0f ? sine * vx + cosine * vy : vy;
         MAT_ELEM_4X4(mymat_tmp, 0, col) = scale_factor * rx;
         MAT_ELEM_4X4(mymat_tmp, 1, col) = scale_factor * ry;
         MAT_ELEM_4X4(mymat_tmp, 2, col) = MAT_ELEM_4X4(*mymat, 2, col);
         MAT_ELEM_4X4(mymat_tmp, 3, col) = MAT_ELEM_4X4(*mymat, 3, col);
      }
      mymat = &mymat_tmp;
   }

   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;

#if defined(VITA) || defined(WIIU) || defined(__PS3__)
   /* These backends take the scale in the size rather than through
    * the matrix. */
   draw.dims            = VIDEO_SCALE_PACK(
         (unsigned)(icon_size_x * scale_factor),
         (unsigned)(icon_size_y * scale_factor));
#else
   draw.dims            = VIDEO_SCALE_PACK(icon_size_x, icon_size_y);
#endif
   draw.rotation        = rotation;
   draw.scale_factor    = scale_factor;
   draw.coords          = &coords;
   draw.matrix_data     = mymat;
   draw.texture         = texture;
   draw.pipeline_id     = 0;
   draw.effect          = NULL;

   if (shadows_enable)
   {
      float shadow_color[16] = {
         0.0f, 0.0f, 0.0f, 0.0f,
         0.0f, 0.0f, 0.0f, 0.0f,
         0.0f, 0.0f, 0.0f, 0.0f,
         0.0f, 0.0f, 0.0f, 0.0f,
      };

      if (plastic)
      {
         gfx_display_set_alpha(shadow_color, color[3] * GFX_SHADOW_ALPHA * 0.18f);

         coords.color      = shadow_color;
         draw.pos          = VIDEO_POS_PACK(VIDEO_PX(x),
               VIDEO_PX(height - y + shadow_offset));
      }
      else
      {
         gfx_display_set_alpha(shadow_color, color[3] * GFX_SHADOW_ALPHA);

         coords.color      = shadow_color;
         draw.pos          = VIDEO_POS_PACK(VIDEO_PX(x + shadow_offset),
               VIDEO_PX(height - y - shadow_offset));
      }

#if defined(VITA) || defined(WIIU) || defined(__PS3__)
      if (scale_factor < 1)
         draw.pos       = VIDEO_POS_PACK(
               VIDEO_POS_X(draw.pos)
                  + (icon_size_x - (int)VIDEO_SCALE_W(draw.dims)) / 2,
               VIDEO_POS_Y(draw.pos)
                  + (icon_size_y - (int)VIDEO_SCALE_H(draw.dims)) / 2);
#endif
      if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
         gfx_display_draw(dispctx, &draw, userdata,
               video_dims);
   }

   coords.color         = (const float*)color;
   if (plastic)
      draw.pipeline_id  = VIDEO_SHADER_XMB_PLASTIC;
   draw.pos             = VIDEO_POS_PACK(VIDEO_PX(x), VIDEO_PX(height - y));

#if defined(VITA) || defined(WIIU) || defined(__PS3__)
   if (scale_factor < 1)
      draw.pos          = VIDEO_POS_PACK(
            VIDEO_POS_X(draw.pos)
               + (icon_size_x - (int)VIDEO_SCALE_W(draw.dims)) / 2,
            VIDEO_POS_Y(draw.pos)
               + (icon_size_y - (int)VIDEO_SCALE_H(draw.dims)) / 2);
#endif
   if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
      gfx_display_draw(dispctx, &draw, userdata,
            video_dims);
}

static INLINE bool xmb_text_is_light(unsigned red, unsigned green, unsigned blue)
{
   return red * 299 + green * 587 + blue * 114 >= 128000;
}

/* The built-in bitmap font substitutes '?' for Unicode arrows. */
static bool xmb_bitmap_font(const xmb_handle_t *xmb)
{
   return string_is_equal(xmb->last_font_path, FILE_PATH_UNKNOWN);
}

/* One frame clock keeps the selected title and back cue in phase. */
static float xmb_focus_pulse(retro_time_t frame_time)
{
   /* Reduce before converting to float so long sessions retain the pulse. */
   float phase = (frame_time % 1200000) * (1.0f / 1200000.0f);
   return 0.55f + 0.45f * cosf(phase * 6.28318530718f);
}

static void xmb_draw_text_internal(
      bool shadows_enable,
      xmb_handle_t *xmb,
      const video_frame_info_t *video_info,
      const char *str,
      float x, float y,
      float scale_factor,
      float alpha,
      enum text_alignment text_align,
      unsigned video_dims,
      font_data_t* font,
      bool changed, bool selected)
{
   uint32_t color;
   uint8_t a8;
   float alpha_hp;
   float color_hp[4];

   if (alpha > xmb->alpha)
      alpha = xmb->alpha;

   a8       = 0xFF * alpha;
   alpha_hp = alpha;

   /* Avoid drawing 100% transparent text */
   if (a8 == 0)
      return;

   if (     !strcmp(str, "null")
         || !strcmp(str, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF))
         || !strcmp(str, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE)))
   {
      a8       = 0x7F * alpha;
      alpha_hp = alpha * (127.0f / 255.0f);
   }

   color    = FONT_COLOR_RGBA(
         video_info->menu.font_color_red,
         video_info->menu.font_color_green,
         video_info->menu.font_color_blue, a8);

   /* Full-precision copy of the same colour: the RGB is the user's 8-bit
    * menu_font_color_* setting, but the alpha (which XMB animates as a float
    * for fade in/out) is passed un-quantised so the fade is not capped at
    * 256 steps on a deep-colour framebuffer. Backends that ignore the
    * high-precision path fall back to 'color', so the 8-bit result is
    * unchanged there. */
   color_hp[0] = video_info->menu.font_color_red   * (1.0f / 255.0f);
   color_hp[1] = video_info->menu.font_color_green * (1.0f / 255.0f);
   color_hp[2] = video_info->menu.font_color_blue  * (1.0f / 255.0f);
   color_hp[3] = alpha_hp < 0.0f ? 0.0f : (alpha_hp > 1.0f ? 1.0f : alpha_hp);
   if (changed)
   {
      color = menu_value_changed_tint(&xmb->changed_tint, color,
            xmb->changed_setting_color);
      color_hp[0] = ((color >> 24) & 0xff) * (1.0f / 255.0f);
      color_hp[1] = ((color >> 16) & 0xff) * (1.0f / 255.0f);
      color_hp[2] = ((color >>  8) & 0xff) * (1.0f / 255.0f);
   }

   /* A black offset shadow muddies dark ink instead of separating it
    * from a light theme. Keep the ordinary shadow for light PS3 text. */
   if (xmb->use_ps3_layout && !xmb_text_is_light(
            (color >> 24) & 0xff, (color >> 16) & 0xff, (color >> 8) & 0xff))
      shadows_enable = false;

   if (selected && xmb->use_ps3_layout && !video_info->menu.xmb_hide_selection_glow)
   {
      float foreground_alpha = color_hp[3];
      float bloom = xmb_focus_pulse(video_info->frame_time);
      if (xmb->font_bloom)
      {
         uint32_t halo;
         color_hp[3] = foreground_alpha * bloom;
         halo = (color & 0xffffff00) | (unsigned)(color_hp[3] * 255);
         gfx_display_draw_text_hp(xmb->font_bloom, str, x, y,
               video_dims, halo, color_hp, text_align, scale_factor,
               false, 0, false);
      }
      color_hp[3] = foreground_alpha;
      shadows_enable = false;
   }

   gfx_display_draw_text_hp(font, str, x, y,
         video_dims, color, color_hp, text_align, scale_factor,
         shadows_enable,
         xmb->shadow_offset, false);
}

static void xmb_draw_text(
      bool shadows_enable, xmb_handle_t *xmb,
      const video_frame_info_t *video_info, const char *str,
      float x, float y, float scale_factor, float alpha,
      enum text_alignment text_align, unsigned video_dims, font_data_t *font)
{
   xmb_draw_text_internal(shadows_enable, xmb, video_info, str, x, y,
         scale_factor, alpha, text_align, video_dims, font, false, false);
}


/* A confirm box's height on screen with n lines of text and stack_h
 * of stacked buttons; *slice_h gets the slice's, which is taller
 * without assets */
static int xmb_confirm_box_h(const xmb_handle_t *xmb,
      float line_height, unsigned n, int stack_h, int *slice_h)
{
   int h  = (line_height * n) + (xmb->margins_dialog * 2);
   h     += line_height * 2;
   h     += stack_h;
   if (slice_h)
      *slice_h = h;
   if (xmb->assets_missing)
      h  -= line_height / 2;
   return h;
}

static bool xmb_legend_is_text(const char *key)
{
   unsigned direction;
   if (string_is_empty(key))
      return false;
   if (menu_button_uses_keyboard(menu_state_get_ptr()))
      return menu_key_symbol_id(key) == MENU_SYMBOL_NONE;
   for (direction = MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_UP;
         direction <= MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_RIGHT; direction++)
      if (key == msg_hash_to_str((enum msg_hash_enums)direction))
         return false;
   return menu_button_symbol_id(key) == MENU_SYMBOL_NONE;
}

static float xmb_confirmation_scale(xmb_handle_t *xmb, unsigned width,
      unsigned height, char **lines, unsigned count)
{
   float scale = 0.75f;
   unsigned i;
   /* In portrait the base XMB font can be only a few pixels high.
    * Fit the actual wrapped lines before enlarging the dialog. */
   if (height > width && xmb->font->size > 0)
   {
      scale = MAX(scale, MIN(width / 26.0f, height / 36.0f) / xmb->font->size);
      for (i = 0; i < count && scale > 0.75f; i++)
      {
         int pixels = font_driver_get_message_width(xmb->font,
               lines[i], strlen(lines[i]), 1.0f);
         if (pixels > 0)
            scale = MAX(0.75f, MIN(scale, width * 0.90f / pixels));
      }
   }
   return scale;
}

XMB_NOINLINE static void xmb_render_ps3_confirmation(
      void *userdata, const video_frame_info_t *video,
      gfx_display_t *display, gfx_display_ctx_driver_t *backend,
      xmb_handle_t *xmb, const menu_dialog_buttons_t *buttons,
      char **lines, unsigned line_count, math_matrix_4x4 *matrix)
{
   static const uint16_t textures[] = MENU_BUTTON_TEXTURES(
         XMB_TEXTURE_INPUT_, XMB_TEXTURE_LAST);
   float rule_color[16] = {
      1, 1, 1, 0.55f, 1, 1, 1, 0.55f,
      1, 1, 1, 0.55f, 1, 1, 1, 0.55f
   };
   float ink[16] = {1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1};
   unsigned width = VIDEO_SCALE_W(video->dims);
   unsigned height = VIDEO_SCALE_H(video->dims);
   float scale = xmb_confirmation_scale(xmb, width, height, lines, line_count);
   float line_height = xmb->font->size * scale * 1.3f;
   float icon_size = MAX(1, xmb->font->size * scale);
   float text_center = xmb->font->metrics.ascender > 0
         ? (xmb->font->metrics.ascender - xmb->font->metrics.descender) * scale * 0.5f
         : icon_size * 0.35f;
   int gap = MAX(8, (int)(width * 0.04f));
   int widths[MENU_DIALOG_BUTTONS_MAX];
   int positions[MENU_DIALOG_BUTTONS_MAX];
   int row_width = 0;
   int thickness = MAX(1, (int)xmb->last_scale_factor);
   float prompt_y, row_y;
   bool stacked;
   int hover = -1;
   unsigned i;

   for (i = 0; i < buttons->count; i++)
   {
      const char *label = xmb->label_widths.str[i];
      widths[i] = font_driver_get_message_width(xmb->font,
            label, strlen(label), scale) + (int)(line_height * 1.5f);
      row_width += widths[i] + (i ? gap : 0);
   }
   stacked = row_width > (int)(width * 0.9f);
   if (stacked)
   {
      row_width = 0;
      for (i = 0; i < buttons->count; i++)
         row_width = MAX(row_width, widths[i]);
      row_width = MIN(row_width, (int)(width * 0.9f));
      for (i = 0; i < buttons->count; i++)
      {
         widths[i] = row_width;
         positions[i] = ((int)width - row_width) / 2;
      }
   }
   else
      menu_dialog_buttons_layout(widths, buttons->count, gap,
            ((int)width - row_width) / 2, row_width, positions);

   /* Keep multiline confirmations above the choices. */
   row_y = MIN(height * 0.55f, height * 0.80f
         - (stacked ? buttons->count - 1 : 0) * line_height * 1.8f);
   prompt_y = MIN(height * 0.48f - (line_count - 1) * line_height * 0.5f,
         row_y - (line_count - 1) * line_height - line_height * 2.5f);
   for (i = 0; i < 2; i++)
      gfx_display_draw_quad(display, userdata, video->dims, 0,
            height * (i ? 0.825f : 0.1875f),
            VIDEO_SCALE_PACK(width, thickness), video->dims, rule_color, NULL);
   for (i = 0; i < line_count; i++)
      gfx_display_draw_text(xmb->font, lines[i], width * 0.5f,
            prompt_y + i * line_height, video->dims, 0xffffffff,
            TEXT_ALIGN_CENTER, scale, true, xmb->shadow_offset, false);

   for (i = 0; i < buttons->count; i++)
   {
      const char *label = xmb->label_widths.str[i];
      float y = row_y + (stacked ? i * line_height * 1.8f : 0);
      float x = positions[i] + widths[i] * 0.5f;
      bool pointed = VIDEO_POS_X(xmb->pointer.pos) >= positions[i]
            && VIDEO_POS_X(xmb->pointer.pos) < positions[i] + widths[i]
            && VIDEO_POS_Y(xmb->pointer.pos) >= y - line_height
            && VIDEO_POS_Y(xmb->pointer.pos) < y + line_height * 0.5f;
      if (pointed)
         hover = i;
      /* Keep keyboard/pad focus distinct from hover even without bloom. */
      if ((int)i == buttons->highlight)
      {
         int bar = MAX(2, thickness * 2);
         gfx_display_draw_quad(display, userdata, video->dims, positions[i],
               y + line_height * 0.3f, VIDEO_SCALE_PACK(widths[i], bar),
               video->dims, ink, NULL);
      }
      if (xmb->font_bloom && !video->menu.xmb_hide_selection_glow
            && ((int)i == buttons->highlight || pointed))
         gfx_display_draw_text(xmb->font_bloom, label, x, y,
               video->dims, 0xffffff00 | (unsigned)(255 * xmb_focus_pulse(video->frame_time)),
               TEXT_ALIGN_CENTER, scale, false, 0, false);
      gfx_display_draw_text(xmb->font, label, x, y, video->dims,
            0xffffffff, TEXT_ALIGN_CENTER, scale, true, xmb->shadow_offset, false);
   }
   menu_dialog_set_hover(menu_state_get_ptr(), hover);

   for (i = 0; i < 2; i++)
   {
      enum menu_action action = i ? MENU_ACTION_CANCEL : MENU_ACTION_OK;
      const char *label = msg_hash_to_str(i
            ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
            : MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CONFIRM);
      float label_width = font_driver_get_message_width(xmb->font,
            label, strlen(label), scale);
      const char *key = menu_button_label(action);
      bool text_key = xmb_legend_is_text(key);
      float key_width = text_key ? font_driver_get_message_width(xmb->font,
            key, strlen(key), scale) : icon_size;
      float group_width = label_width + key_width + icon_size * 0.5f;
      float fit = MIN(1.0f, width * 0.22f / MAX(1.0f, group_width));
      float size = icon_size * fit;
      float x = width * (i ? 0.62f : 0.38f) - group_width * fit * 0.5f;
      float y = height * 0.865f;
      float top = y - text_center * fit - size * 0.5f;
      gfx_display_blend_begin(backend, userdata);
      if (text_key)
         gfx_display_draw_text(xmb->font, key, x, y, video->dims,
               0xffffffff, TEXT_ALIGN_LEFT, scale * fit, true, xmb->shadow_offset, false);
      else
      {
         unsigned icon = menu_button_draw_legend(NULL, display, userdata,
               xmb->font, action, top, x, y, size,
               video->dims, 0xffffffff, textures);
         if (icon != XMB_TEXTURE_LAST)
            xmb_draw_icon(userdata, display, backend, video->dims,
                  false, false, size, size,
                  GFX_SURFACE_HANDLE(xmb->textures.list[icon]),
                  x, top + size,
                  xmb->alpha, 0, 1, ink, xmb->shadow_offset, matrix);
      }
      gfx_display_draw_text(xmb->font, label, x + (key_width + icon_size * 0.5f) * fit,
            y, video->dims, 0xffffffff, TEXT_ALIGN_LEFT,
            scale * fit, true, xmb->shadow_offset, false);
      gfx_display_blend_end(backend, userdata);
   }
}

XMB_NOINLINE static void xmb_render_messagebox_internal(
      void *userdata,
      const video_frame_info_t *video_info,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      unsigned video_dims,
      xmb_handle_t *xmb,
      const char *message,
      bool draw_caret,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned i, line_count              = 0;
   int x, y                            = 0;
   float line_height                   = 0;
   int longest_width                   = 0;
   int usable_width                    = 0;
   unsigned y_position                 = 0;
   int slice_x                         = 0;
   int slice_y                         = 0;
   int slice_w                         = 0;
   int slice_h                         = 0;
   unsigned kb_state   = draw_caret ? input_driver_keyboard_line_state() : 0;
   bool draw_selection = (kb_state & INPUT_KEYBOARD_LINE_SELECTED) != 0;
   unsigned selection_first_line = 1;
   float selection_color[16] = {
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
   };
   unsigned cursor_line                = 0;
   int cursor_x                        = 0;
   struct menu_state *menu_st          = menu_state_get_ptr();
   bool landscape                      = video_width >= video_height;
   menu_dialog_buttons_t buttons;
   int button_w[MENU_DIALOG_BUTTONS_MAX];
   int button_x[MENU_DIALOG_BUTTONS_MAX];
   const int *label_w                  = NULL;
   int cursor_h                        = 0;
   int row_y                           = 0;
   int row_need                        = 0;
   float legend_width                  = 0.0f;
   int stack_h                         = 0;
   bool text_only                      = menu_st->legend_pointer;
   bool stacked                        = false;
   bool input_dialog_display_kb        = menu_input_dialog_get_display_kb();
   bool ps3_dialog                     = xmb->use_ps3_layout
         && !draw_caret && !input_dialog_display_kb;
   uint32_t text_color                  = ps3_dialog ? 0xffffffff : 0x444444ff;
   unsigned rule_line                  = 0;
   bool add_row                        = false;
   bool heading                        = false;
   size_t wrapped_len                  = 0;
   size_t msg_len                      = strlen(message);
   char wrapped_buf[MENU_LABEL_MAX_LENGTH];
   char *wrapped_message               = wrapped_buf;
   char **lines                        = xmb->box_wrap.lines;
   bool keep_wrap                      = false;
   uint32_t font_generation            = 0;
   char *start, *nl, *end;

   if (ps3_dialog)
      for (i = 0; i < 16; i += 4)
      {
         selection_color[i] = selection_color[i + 1] = selection_color[i + 2] = 1;
         selection_color[i + 3] = 0.12f;
      }

   menu_dialog_get_buttons(menu_st, &buttons);
   /* The input dialog's label is no heading */
   if (!draw_caret)
      heading = menu_st->dialog_st.heading;

   usable_width = (int)video_width - (xmb->margins_dialog * (landscape ? 4 : 1));
   if (usable_width < 1)
      usable_width = video_width;

   if (buttons.count)
   {
      float icon_size    = 50 * xmb->last_scale_factor;
      float icon_padding = 10 * xmb->last_scale_factor;
      int row_max        = (int)video_width - (int)(xmb->margins_dialog * 4);
      unsigned b;
      /* Key names such as Enter need more room than a face symbol. */
      legend_width       = menu_button_uses_keyboard(menu_st)
            ? MAX(icon_size, xmb->font2_size * 3.0f) : icon_size;
      label_w            = menu_dialog_label_widths(&xmb->label_widths,
            &buttons, xmb->font2,
            xmb->last_scale_factor);
      row_need = (int)(buttons.count - 1) * (int)(icon_padding * 4);
      for (b = 0; b < buttons.count; b++)
      {
         button_w[b]     = label_w[b] + (int)(icon_padding * 4)
            + (text_only ? 0 : (int)legend_width);
         row_need += button_w[b];
      }
      /* Named buttons too wide with their icons go without */
      if (row_need > row_max && (!buttons.classic || text_only
               || legend_width > icon_size))
      {
         if (!text_only)
         {
            text_only = true;
            for (b = 0; b < buttons.count; b++)
               button_w[b] -= (int)legend_width;
            row_need -= (int)buttons.count * (int)legend_width;
         }
         /* Too wide even so: one under another, with their icons
          * unless a label would then end past its button */
         if (row_need > row_max)
         {
            int widest_label = label_w[0];
            text_only    = menu_st->legend_pointer;
            stacked      = true;
            for (b = 1; b < buttons.count; b++)
               widest_label = MAX(widest_label, label_w[b]);
            if (widest_label + icon_padding * 2 + legend_width > row_max)
               text_only = true;
            row_need = MAX(0, widest_label + (int)(icon_padding * 4)
                  + (text_only ? 0 : (int)legend_width));
         }
      }
      cursor_h           = (int)(icon_size + icon_padding * 2);
      if (stacked)
         stack_h         = cursor_h * (int)(buttons.count - 1);
      /* A row wider than the screen packs from the left instead of
       * pushing the box and the text off it */
      if (row_need > row_max)
         row_need = row_max;
   }

   /* A box's text is wrapped and measured again only when it or its
    * layout changes */
   if (msg_len < sizeof(xmb->box_wrap.text))
   {
      wrapped_message = xmb->box_wrap.wrapped;
      lines           = xmb->box_wrap.lines;
      keep_wrap       = true;
      font_generation = font_driver_get_generation();
      if (     xmb->box_wrap.len             == msg_len
            && xmb->box_wrap.font            == xmb->font
            && xmb->box_wrap.font_generation == font_generation
            && xmb->box_wrap.font_size       == xmb->font_size
            && xmb->box_wrap.margins_dialog  == xmb->margins_dialog
            && xmb->box_wrap.dims            == video_dims
            && xmb->box_wrap.buttons         == buttons.count
            && xmb->box_wrap.wideglyph_width == xmb->wideglyph_width
            && xmb->box_wrap.stack_h         == stack_h
            && xmb->box_wrap.assets_missing  == xmb->assets_missing
            && xmb->box_wrap.heading         == heading
            && !memcmp(xmb->box_wrap.text, message, msg_len))
      {
         line_count    = xmb->box_wrap.line_count;
         rule_line     = xmb->box_wrap.rule_line;
         wrapped_len   = xmb->box_wrap.wrapped_len;
         usable_width  = xmb->box_wrap.usable_width;
         longest_width = xmb->box_wrap.longest_width;
      }
   }

   /* Uncached text borrows the cache's line slots only for this draw. */
   if (!keep_wrap)
      xmb->box_wrap.len = 0;

   if (!line_count)
   {
      if (keep_wrap)
         xmb->box_wrap.len = 0;
      wrapped_len = (xmb->word_wrap)(
            wrapped_message, MENU_LABEL_MAX_LENGTH,
            message, msg_len,
            usable_width / (xmb->font_size * 0.85f),
            xmb->wideglyph_width, 0);

      if (wrapped_len == 0)
         return;

      /* A box that would still be taller than the screen after the lift
       * wraps by the font's measured width, when that fits more on a line */
      if (buttons.count)
      {
         unsigned n = string_count_occurrences_single_character(
               wrapped_message, '\n')
               + (wrapped_message[wrapped_len - 1] != '\n');
         if (xmb_confirm_box_h(xmb, xmb->font->size * 1.30f, n, stack_h,
               NULL) > (int)video_height)
         {
            int char_w = font_driver_get_message_width(
                  xmb->font, "a", 1, 1.0f);
            int wide   = (int)video_width
                  - (int)(xmb->margins_dialog * 4);
            if (wide > usable_width)
               wide    = usable_width;
            if (     char_w > 0
                  && wide / char_w
                     > (int)(usable_width / (xmb->font_size * 0.85f)))
            {
               usable_width = wide;
               wrapped_len  = (xmb->word_wrap)(
                     wrapped_message, MENU_LABEL_MAX_LENGTH,
                     message, msg_len,
                     usable_width / char_w,
                     xmb->wideglyph_width, 0);
               if (wrapped_len == 0)
                  return;
            }
         }
      }

      /* Single-pass: find lines, null-terminate, measure width */
      start = wrapped_message;
      end   = wrapped_message + wrapped_len;

      while (start < end && line_count < 512)
      {
         nl = (char *)memchr(start, '\n', end - start);
         if (nl)
            *nl = '\0';
         lines[line_count++] = start;
         if (*start)
         {
            int msg_width = font_driver_get_message_width(
                  xmb->font, start, (nl ? nl : end) - start, 1.0f);
            if (msg_width > longest_width)
               longest_width = msg_width;
            if (longest_width > usable_width)
               longest_width = usable_width;
         }
         start = nl ? nl + 1 : end + 1;
      }

      if (line_count == 0)
         return;

      if (heading)
         rule_line = menu_dialog_rule_line(message, wrapped_message,
               wrapped_len, line_count);

      if (keep_wrap)
      {
         /* The input dialog may hand back the kept text itself, and
          * the box measures what it is handed by its terminator */
         if (message != xmb->box_wrap.text)
            memcpy(xmb->box_wrap.text, message, msg_len + 1);
         xmb->box_wrap.font            = xmb->font;
         xmb->box_wrap.font_generation = font_generation;
         xmb->box_wrap.font_size       = xmb->font_size;
         xmb->box_wrap.margins_dialog  = xmb->margins_dialog;
         xmb->box_wrap.dims            = video_dims;
         xmb->box_wrap.buttons         = buttons.count;
         xmb->box_wrap.wideglyph_width = xmb->wideglyph_width;
         xmb->box_wrap.stack_h         = stack_h;
         xmb->box_wrap.assets_missing  = xmb->assets_missing;
         xmb->box_wrap.heading         = heading;
         xmb->box_wrap.line_count      = line_count;
         xmb->box_wrap.rule_line       = rule_line;
         xmb->box_wrap.wrapped_len     = wrapped_len;
         xmb->box_wrap.usable_width    = usable_width;
         xmb->box_wrap.longest_width   = longest_width;
         xmb->box_wrap.len             = msg_len;
      }
   }

   if (ps3_dialog && buttons.count && !heading && line_count <= 4)
   {
      xmb_render_ps3_confirmation(userdata, video_info, p_disp, dispctx,
            xmb, &buttons, lines, line_count, mymat);
      return;
   }

   line_height             = xmb->font->size * 1.30f;
   y_position              = (input_dialog_display_kb)
                           ? video_height / 4 : video_height / 2;
   x                       = video_width / 2;

   /* The heading's rule, in the blank line under it or in a row added
    * there, only while the box fits the screen with it */
   if (rule_line)
   {
      bool blank = rule_line < line_count && !*lines[rule_line];
      if (     buttons.count
            && xmb_confirm_box_h(xmb, line_height, line_count + !blank,
                  stack_h, NULL) > (int)video_height)
         rule_line = 0;
      add_row    = rule_line && !blank;
   }

   y                       = y_position
         - (line_count + add_row - 1) * line_height / 2;

   if (buttons.count)
   {
      /* Narrow font can make the box too narrow for Back & OK */
      if (longest_width < (int)video_width / 4)
         longest_width = video_width / 4;
      if (longest_width < row_need)
         longest_width = row_need;
   }

   if (draw_caret)
   {
      size_t line_cursor             = 0;
      const char *line_text          = input_driver_keyboard_line_view(&line_cursor);
      const char *input              = strchr(message, '\n');

      draw_caret = false;

      if (input && line_text
            && (draw_selection || ((menu_driver_get_current_time() / 500000) & 1)))
      {
         size_t len = (size_t)(input - message + 1);
         size_t at  = len + line_cursor;
         size_t d, n;
         unsigned l;

         if (at > msg_len)
            at = msg_len;
         if (draw_selection)
         {
            d = word_wrap_offset(message, len, wrapped_message, wrapped_len);
            for (l = line_count - 1;
                  l > 0 && (size_t)(lines[l] - wrapped_message) > d; l--);
            selection_first_line = l ? l : 1;
         }
         d = word_wrap_offset(message, at, wrapped_message, wrapped_len);
         for (l = line_count - 1;
               l > 0 && (size_t)(lines[l] - wrapped_message) > d; l--);
         d -= (size_t)(lines[l] - wrapped_message);
         if (d > (n = strlen(lines[l])))
            d = n;
         cursor_line = l;
         /* Among Hebrew or Arabic, where the caret lands as drawn */
         cursor_x    = (kb_state & INPUT_KEYBOARD_LINE_RTL)
            ? font_driver_get_caret_x(xmb->font, lines[l], n, d, 1.0f)
            : font_driver_get_message_width(xmb->font, lines[l], d, 1.0f);

         draw_caret  = !draw_selection;
      }
   }

   slice_x                 = x - (longest_width / 2) - xmb->margins_dialog;
   slice_y                 = y + xmb->margins_slice - xmb->margins_dialog;
   slice_w                 = longest_width + (xmb->margins_dialog * 2);
   slice_h                 = (line_height * (line_count + add_row))
         + (xmb->margins_dialog * 2);

   /* Extra room for confirm buttons */
   if (buttons.count)
   {
      /* The slice is drawn up to margins_slice (scaled) above slice_y */
      int box_top          = slice_y - (xmb->assets_missing
            ? 0 : (int)(xmb->margins_slice * xmb->last_scale_factor));
      int box_h            = xmb_confirm_box_h(xmb, line_height,
            line_count + add_row, stack_h, &slice_h);
      /* Centred with its buttons, but not above the top */
      int lift             = box_top + box_h / 2 - (int)y_position;
      if (lift > box_top)
         lift              = box_top;
      y                   -= lift;
      slice_y             -= lift;
      box_top             -= lift;
      row_y                = box_top + box_h - cursor_h - stack_h
            - (int)(xmb->margins_dialog / 2);
      /* Still taller than the screen: as tall as the screen, the row
       * at its bottom and the text stopped above the row */
      if (box_h > (int)video_height)
      {
         unsigned all      = line_count;
         row_y            -= box_h - (int)video_height;
         slice_h          -= box_h - (int)video_height;
         while (line_count && y + line_count * line_height > row_y)
            line_count--;
         /* Only whole paragraphs: back to the blank line above the
          * cut, or the first paragraph cut short with "..." */
         if (line_count < all && *lines[line_count])
         {
            unsigned keep  = line_count;
            while (keep && *lines[keep - 1])
               keep--;
            if (keep > 1)
               line_count  = keep - 1;
            else if (line_count)
            {
               char *s     = lines[line_count - 1];
               size_t len  = strlen(s);
               int dots_w  = font_driver_get_message_width(
                     xmb->font, "...", 3, 1.0f);
               /* The kept lines are cut: wrap again next frame */
               xmb->box_wrap.len = 0;
               while (len && font_driver_get_message_width(
                     xmb->font, s, len, 1.0f) + dots_w > longest_width)
               {
                  len--;
                  while (len && (s[len] & 0xC0) == 0x80)
                     len--;
               }
               while (len && s[len - 1] == ' ')
                  len--;
               if ((size_t)(s - wrapped_message) + len + 4
                     <= MENU_LABEL_MAX_LENGTH)
                  memcpy(s + len, "...", 4);
            }
         }
      }
   }

   if (input_dialog_display_kb)
   {
      xmb->osk_textbox_x = slice_x;
      xmb->osk_textbox_y = slice_y;
      xmb->osk_textbox_w = slice_w;
      xmb->osk_textbox_h = slice_h;
   }

   /* The box's slices in one blend group; quads blend on their own and
    * are gathered into one strip ahead of the text */
   if (     (!ps3_dialog && !xmb->assets_missing)
         || (input_dialog_display_kb
            && input_driver_keyboard_textbox_focus() && line_count > 1))
   {
      gfx_display_blend_begin(dispctx, userdata);

      if (input_dialog_display_kb && input_driver_keyboard_textbox_focus() && line_count > 1)
      {
         int cursor_offset = (xmb->margins_dialog + (xmb->margins_slice * 2)) / 3;

         gfx_display_draw_texture_slice(
               p_disp,
               userdata,
               video_dims,
               slice_x - cursor_offset,
               slice_y - cursor_offset,
               VIDEO_SCALE_PACK(256, 256),
               VIDEO_SCALE_PACK(slice_w + (cursor_offset * 2),
                     slice_h + (cursor_offset * 2)),
               video_dims,
               NULL,
               xmb->margins_slice,
               xmb->last_scale_factor,
               GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_KEY_HOVER]),
               mymat);
      }

      if (!xmb->assets_missing)
         gfx_display_draw_texture_slice(
               p_disp,
               userdata,
               video_dims,
               slice_x,
               slice_y,
               VIDEO_SCALE_PACK(256, 256),
               VIDEO_SCALE_PACK(slice_w, slice_h),
               video_dims,
               NULL,
               xmb->margins_slice,
               xmb->last_scale_factor,
               GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DIALOG_SLICE]),
               mymat);

      gfx_display_blend_end(dispctx, userdata);
   }

   if (!ps3_dialog && xmb->assets_missing)
   {
      /* Fallback background without assets */
      float frame_color[16]                  = {
            0.85f, 0.85f, 0.85f, 1.0f,
            0.85f, 0.85f, 0.85f, 1.0f,
            0.85f, 0.85f, 0.85f, 1.0f,
            0.85f, 0.85f, 0.85f, 1.0f,
      };

      slice_h -= line_height / 2;

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            slice_x,
            slice_y,
            VIDEO_SCALE_PACK(slice_w, slice_h),
            video_dims,
            frame_color,
            NULL);
   }

   if (ps3_dialog)
   {
      float rule_color[16] = {
         1, 1, 1, 0.55f, 1, 1, 1, 0.55f,
         1, 1, 1, 0.55f, 1, 1, 1, 0.55f
      };
      int inset = MIN((int)(xmb->margins_dialog * 2), (int)video_width / 4);
      int thickness = MAX(1, (int)xmb->last_scale_factor);
      int top = MIN((int)video_height - thickness,
            MAX(0, slice_y - (int)(xmb->margins_slice * xmb->last_scale_factor)));
      int bottom = MIN((int)video_height - thickness, top + slice_h);
      gfx_display_draw_quad(p_disp, userdata, video_dims, inset, top,
            VIDEO_SCALE_PACK(video_width - inset * 2, thickness),
            video_dims, rule_color, NULL);
      gfx_display_draw_quad(p_disp, userdata, video_dims, inset, bottom,
            VIDEO_SCALE_PACK(video_width - inset * 2, thickness),
            video_dims, rule_color, NULL);
   }

   if (draw_selection)
      for (i = selection_first_line; i < line_count; i++)
      {
         const char *msg = lines[i];
         unsigned row    = (add_row && i >= rule_line) ? i + 1 : i;
         if (msg && *msg)
            gfx_display_draw_quad(p_disp, userdata, video_dims,
                  x - (longest_width / 2.0), y + (row * line_height),
                  VIDEO_SCALE_PACK(font_driver_get_message_width(
                        xmb->font, msg, strlen(msg), 1.0f), line_height),
                  video_dims, selection_color, NULL);
      }

   if (heading)
   {
      unsigned firmware_line_state = 0;

      for (i = 0; i < line_count; i++)
      {
         unsigned row = (add_row && i >= rule_line) ? i + 1 : i;
         menu_dialog_draw_path_underline(menu_st, &firmware_line_state,
               lines[i], xmb->font, p_disp, userdata, video_dims,
               x - (longest_width / 2.0), y + ((row + 0.85) * line_height),
               text_color);
      }

      if (rule_line)
      {
         /* The path underline's colour */
         float rule_color[16] = {
               0.27f, 0.27f, 0.27f, 1.0f,
               0.27f, 0.27f, 0.27f, 1.0f,
               0.27f, 0.27f, 0.27f, 1.0f,
               0.27f, 0.27f, 0.27f, 1.0f,
         };

         if (ps3_dialog)
            for (i = 0; i < 16; i += 4)
               rule_color[i] = rule_color[i + 1] = rule_color[i + 2] = 1;

         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               x - (longest_width / 2.0),
               y + ((rule_line + 0.6) * line_height),
               VIDEO_SCALE_PACK(longest_width, 1),
               video_dims,
               rule_color,
               NULL);
      }
   }

   for (i = 0; i < line_count; i++)
   {
      const char *msg = lines[i];
      unsigned row    = (add_row && i >= rule_line) ? i + 1 : i;
      if (msg)
         gfx_display_draw_text(xmb->font, msg,
               x - (longest_width / 2.0),
               y + ((row + 0.85) * line_height),
               video_dims, text_color,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);
   }

   if (draw_caret && (cursor_line < line_count))
   {
      float caret_color[16] = {
            0.27f, 0.27f, 0.27f, 1.0f,
            0.27f, 0.27f, 0.27f, 1.0f,
            0.27f, 0.27f, 0.27f, 1.0f,
            0.27f, 0.27f, 0.27f, 1.0f,
      };

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x - (longest_width / 2.0) + cursor_x,
            y + ((cursor_line + 0.85) * line_height) - xmb->font->size,
            VIDEO_SCALE_PACK(2, xmb->font->size),
            video_dims,
            caret_color,
            NULL);
   }

   if (input_dialog_display_kb)
   {
      struct menu_state *menu_st     = menu_state_get_ptr();
      gfx_display_draw_keyboard(
            p_disp,
            userdata,
            video_dims,
            GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_KEY_HOVER]),
            xmb->font,
            menu_st->osk_grid,
            input_driver_keyboard_textbox_focus() ? 44 : menu_st->osk_ptr,
            0xffffffff);
   }

   if (buttons.count)
   {
      float frame_color[16]                  = {
            0.75f, 0.75f, 0.75f, 0.5f,
            0.75f, 0.75f, 0.75f, 0.5f,
            0.75f, 0.75f, 0.75f, 0.5f,
            0.75f, 0.75f, 0.75f, 0.5f,
      };
      static const uint16_t textures[] = MENU_BUTTON_TEXTURES(
            XMB_TEXTURE_INPUT_, XMB_TEXTURE_LAST);
      float *col         = frame_color;
      float scale_factor = xmb->last_scale_factor;
      float icon_size    = 50 * scale_factor;
      float icon_padding = 10 * scale_factor;
      float label_y      = row_y + icon_padding + icon_size
            - (line_height / 2.2f);
      int hover          = -1;
      unsigned b;

      if (stacked)
         for (b = 0; b < buttons.count; b++)
         {
            button_x[b] = x - longest_width / 2;
            button_w[b] = longest_width;
         }
      else
         menu_dialog_buttons_layout(button_w, buttons.count,
               (int)(icon_padding * 4), x - longest_width / 2,
               longest_width, button_x);

      for (b = 0; b < buttons.count; b++)
      {
         const char *str = xmb->label_widths.str[b];
         float label_x   = button_x[b] + icon_padding * 2;
         float icon_x    = button_x[b] + icon_padding;
         int dy          = stacked ? cursor_h * (int)b : 0;
         float guide_size = ps3_dialog ? xmb->font2->size : icon_size;
         float guide_center = xmb->font2->metrics.ascender > 0
               ? (xmb->font2->metrics.ascender - xmb->font2->metrics.descender) * 0.5f
               : guide_size * 0.35f;
         const char *key = menu_button_label(menu_dialog_button_action(buttons.icon[b]));
         unsigned icon;
         bool lit        = ((int)b == buttons.highlight);

         /* Icon and label centred on what shows: the default theme's
          * icon ink is 40/256 of its width in from each edge. Stacked,
          * the labels line up */
         if (!buttons.classic && !text_only && !stacked)
         {
            float inset  = icon_size * 40.0f / 256.0f;
            icon_x       = button_x[b] + (button_w[b] - label_w[b]
                  - legend_width - icon_padding - inset) / 2.0f;
            label_x      = icon_x + icon_padding;
         }

         if (     VIDEO_POS_X(xmb->pointer.pos) >= button_x[b]
               && VIDEO_POS_X(xmb->pointer.pos) <= button_x[b] + button_w[b]
               && VIDEO_POS_Y(xmb->pointer.pos) >= row_y + dy
               && VIDEO_POS_Y(xmb->pointer.pos) <= row_y + dy + cursor_h)
            hover = (int)b;

         /* Reuse the hover colors for the guide after the highlight draw. */
         for (i = 0; i < 16; i += 4)
         {
            col[i] = col[i + 1] = col[i + 2] = 0.75f;
            col[i + 3] = 0.5f;
         }
         /* The highlighted button, and the one under the pointer */
         if (lit || (int)b == hover)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  button_x[b],
                  row_y + dy,
                  VIDEO_SCALE_PACK(button_w[b], cursor_h),
                  video_dims,
                  lit ? selection_color : frame_color,
                  NULL);

         gfx_display_blend_begin(dispctx, userdata);

         if (buttons.icon[b] && !text_only && ps3_dialog && xmb_legend_is_text(key))
         {
            float key_width = font_driver_get_message_width(xmb->font2,
                  key, strlen(key), 1.0f);
            float fit = MIN(1.0f, legend_width / MAX(1.0f, key_width));
            gfx_display_draw_text(xmb->font2, key,
                  icon_x + (legend_width - key_width * fit) * 0.5f,
                  label_y + dy, video_dims, text_color,
                  TEXT_ALIGN_LEFT, fit, false, 0, false);
         }
         else if (buttons.icon[b] && !text_only
               && (icon = menu_button_draw_legend(NULL, p_disp, userdata, xmb->font2,
                     menu_dialog_button_action(buttons.icon[b]),
                     ps3_dialog ? label_y + dy - guide_center - guide_size * 0.5f
                        : row_y + dy + icon_padding,
                     ps3_dialog ? icon_x + (legend_width - guide_size) * 0.5f : icon_x,
                     label_y + dy, ps3_dialog ? guide_size : legend_width, video_dims,
                     text_color, textures)) != XMB_TEXTURE_LAST)
         {
            /* Match the dialog ink, independently of menu icons. */
            for (i = 0; i < 16; i += 4)
            {
               col[i] = col[i + 1] = col[i + 2] = ps3_dialog ? 1.0f : 68.0f / 255.0f;
               col[i + 3] = buttons.icon[b] == MENU_DIALOG_ICON_OK_DIM ? 0.75f : 1.0f;
            }
            xmb_draw_icon(
                  userdata,
                  p_disp,
                  dispctx,
                  video_dims,
                  false,
                  false,
                  ps3_dialog ? guide_size : icon_size,
                  ps3_dialog ? guide_size : icon_size,
                  GFX_SURFACE_HANDLE(xmb->textures.list[icon]),
                  ps3_dialog ? icon_x + (legend_width - guide_size) * 0.5f : icon_x,
                  ps3_dialog ? label_y + dy - guide_center + guide_size * 0.5f
                     : row_y + dy + icon_padding + icon_size,
                  xmb->alpha,
                  0,
                  1,
                  col,
                  xmb->shadow_offset,
                  mymat);
         }
         if (text_only)
            label_x = button_x[b] + (button_w[b] - label_w[b]) * 0.5f;
         else
            label_x += legend_width;

         gfx_display_draw_text(
               xmb->font2,
               str,
               label_x,
               label_y + dy,
               video_dims,
               text_color,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               false);

         gfx_display_blend_end(dispctx, userdata);
      }

      menu_dialog_set_hover(menu_st, hover);
   }
}

static bool xmb_osk_pointer_over_textbox(
      void *data,
      int x,
      int y,
      unsigned dims)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (     xmb
         && menu_input_dialog_get_display_kb()
         && x > xmb->osk_textbox_x
         && x < xmb->osk_textbox_x + xmb->osk_textbox_w
         && y > xmb->osk_textbox_y
         && y < xmb->osk_textbox_y + xmb->osk_textbox_h)
      return true;

   return false;
}

#ifdef HAVE_LIBRETRODB
static bool xmb_is_main_menu_explore(void)
{
   return menu_entries_get_type(0) == FILE_TYPE_RDB;
}
#endif

static void xmb_path_dynamic_wallpaper(xmb_handle_t *xmb, char *s, size_t len)
{
   settings_t *settings               = config_get_ptr();
   bool menu_dynamic_wallpaper_enable = settings->bools.menu_dynamic_wallpaper_enable;
   unsigned xmb_color_theme           = settings->uints.menu_xmb_color_theme;
   const char *path_menu_wallpaper    = settings->paths.path_menu_wallpaper;
   const char *dir_dynamic_wallpapers = settings->paths.directory_dynamic_wallpapers;
   unsigned depth                     = (unsigned)xmb_list_get_size(xmb, MENU_LIST_PLAIN);

   /* Dynamic wallpaper takes precedence as reset background,
    * then comes 'menu_wallpaper', and then iconset 'bg.png' */
   if (menu_dynamic_wallpaper_enable)
   {
      size_t _len = fill_pathname_join_special(s,
               dir_dynamic_wallpapers,
               xmb->title_name,
               len);
      strlcpy_lit(s + _len, ".png", len - _len);
   }

   if (s && *s && path_is_valid(s))
      ;/* no-op */
   else if (path_menu_wallpaper && *path_menu_wallpaper)
      strlcpy(s, path_menu_wallpaper, len);
   else if (xmb_color_theme == XMB_THEME_WALLPAPER)
      fill_pathname_application_special(s, len,
            APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_BG);

   /* Keep previous wallpaper in playlists and explore lists */
   if (     (xmb->categories_selection_ptr == XMB_SYSTEM_TAB_MAIN && depth > 3)
         || (xmb->categories_selection_ptr > xmb->system_tab_end && depth > 1)
#ifdef HAVE_LIBRETRODB
         || (xmb->categories_selection_ptr == xmb->system_tab_end && menu_explore_is_content_list())
         || (xmb->is_explore_list && !menu_explore_is_content_list() && !xmb_is_main_menu_explore())
#endif
      )
   {
      if ((xmb->bg_file_path && *xmb->bg_file_path) && !path_is_valid(s))
         strlcpy(s, xmb->bg_file_path, len);
   }
}

static void xmb_set_wallpaper(xmb_handle_t *xmb, const char *path, bool reset)
{
   if (path[0])
   {
      gfx_surface_t *surface;
      bool changed = !string_is_equal(path, xmb->bg_file_path);
      if (reset)
         xmb_context_bg_destroy(xmb);
      surface = gfx_surface_still(&xmb->textures.bg, gfx_display_texture_filter());
      /* The surface owns the decode generation and survives its callbacks.
       * Older requests cannot replace a newer category or a retired surface. */
      if ((!reset || !menu_display_submit_wallpaper_file(surface,
                  path, gfx_surface_wants_rgba()))
            && !gfx_surface_submit_path_capped(surface, path,
                  gfx_surface_wants_rgba(), menu_display_wallpaper_cap()))
      {
         xmb->wallpaper_request_failed = true;
         if (reset)
         {
            free(xmb->bg_file_path);
            xmb->bg_file_path = NULL;
         }
         return;
      }

      if (changed)
      {
         char *next_path = strdup(path);
         if (!next_path)
         {
            xmb->wallpaper_request_failed = true;
            return;
         }
         free(xmb->bg_file_path);
         xmb->bg_file_path = next_path;
      }
      xmb->wallpaper_request_failed = false;
   }
   else
   {
      xmb_load_image(xmb, NULL, MENU_IMAGE_NONE);
      xmb->wallpaper_request_failed = false;

      free(xmb->bg_file_path);
      xmb->bg_file_path = NULL;
   }
}

static void xmb_update_dynamic_wallpaper(xmb_handle_t *xmb, bool reset)
{
   char path[PATH_MAX_LENGTH];

   path[0] = '\0';

   xmb_path_dynamic_wallpaper(xmb, path, sizeof(path));

   /* No file: no wallpaper, as a NULL bg_file_path is */
   if (!path_is_valid(path))
      path[0] = '\0';

   /* A refused replacement can invalidate the cached path's pending decode. */
   if (reset || xmb->wallpaper_request_failed
         || !string_is_equal(path, xmb->bg_file_path ? xmb->bg_file_path : ""))
      xmb_set_wallpaper(xmb, path, reset);
}

static void xmb_update_savestate_thumbnail_path(void *data, unsigned i)
{
   /* Off the frame and off the heap: the path is built straight into
    * the one this driver keeps, and only when the slot or the
    * content's state name changed, not on every selection move.
    * The row's label is read in place. */
   xmb_handle_t *xmb        = (xmb_handle_t*)data;
   settings_t *settings     = config_get_ptr();
   bool force               = (i & MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD) ? true : false;
   bool slot_dropdown;
   int state_slot;

   if (!xmb || xmb->skip_thumbnail_reset)
      return;

   i &= ~MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD;

   /* Savestate thumbnails are only relevant
    * when viewing the running quick menu or state slots */
   if (!((xmb->is_quick_menu && menu_is_running_quick_menu()) || xmb->is_state_slot))
   {
      xmb->savestate_thumbnail_file_path[0] = '\0';
      xmb->savestate_thumbnail_key = 0;
      return;
   }
   xmb->fullscreen_thumbnails_available = false;

   if (     !settings->bools.savestate_thumbnail_enable
         || (state_slot = menu_savestate_row_slot(i,
               settings->ints.state_slot, &slot_dropdown))
               == MENU_SAVESTATE_ROW_NONE)
   {
      xmb->savestate_thumbnail_file_path[0] = '\0';
      xmb->savestate_thumbnail_key = 0;
      return;
   }

   if (slot_dropdown)
      xmb->is_state_slot = true;

   if (menu_savestate_thumbnail_path_update(
         xmb->savestate_thumbnail_file_path,
         sizeof(xmb->savestate_thumbnail_file_path),
         &xmb->savestate_thumbnail_key, state_slot, force))
   {
      gfx_thumbnail_reset(&xmb->thumbnails.savestate);
   }

   xmb->fullscreen_thumbnails_available = true;

   menu_update_fullscreen_thumbnail_label(
         xmb->fullscreen_thumbnail_label,
         sizeof(xmb->fullscreen_thumbnail_label),
         xmb->is_quick_menu,
         NULL);
}

static void xmb_update_thumbnail_image(void *data)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!xmb || menu_media_controls_settings_active(&xmb->media))
      return;

   xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
   gfx_thumbnail_cancel_pending_requests();

   if (!xmb->skip_thumbnail_reset)
   {
      gfx_thumbnail_reset(&xmb->thumbnails.right);
      gfx_thumbnail_reset(&xmb->thumbnails.left);
      gfx_thumbnail_reset(&xmb->thumbnails.icon);
   }

   /* imageviewer content requires special treatment... */
   if (
            *menu_st->thumbnail_path_data->content_core_name
         && (string_is_equal(menu_st->thumbnail_path_data->content_core_name,
            "imageviewer") || string_is_equal(menu_st->thumbnail_path_data->content_core_name,
            "musicplayer")))
   {
      /* Right thumbnail */
      if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT))
         xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_RIGHT;
      /* Left thumbnail */
      else if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_LEFT;
   }
   else
   {
      /* Right thumbnail */
      if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT))
         xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_RIGHT;

      /* Left thumbnail */
      if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         xmb->thumbnails.pending =
               (xmb->thumbnails.pending == XMB_PENDING_THUMBNAIL_RIGHT)
                     ? XMB_PENDING_THUMBNAIL_BOTH : XMB_PENDING_THUMBNAIL_LEFT;
   }

   if (xmb->want_fullscreen_thumbnails)
      menu_update_fullscreen_thumbnail_label(
            xmb->fullscreen_thumbnail_label,
            sizeof(xmb->fullscreen_thumbnail_label),
            xmb->is_quick_menu ? true : false,
            xmb->title_name);
}

static unsigned xmb_get_system_tab(xmb_handle_t *xmb, unsigned i)
{
   if (i <= xmb->system_tab_end)
      return xmb->tabs[i];
   return UINT_MAX;
}

static unsigned xmb_get_horizontal_selection_type(xmb_handle_t *xmb)
{
   if (xmb->categories_selection_ptr > xmb->system_tab_end)
   {
      size_t i = xmb->categories_selection_ptr - xmb->system_tab_end - 1;
      return (xmb->horizontal_list.size) ? xmb->horizontal_list.list[i].type : 0;
   }
   return 0;
}

static void xmb_refresh_thumbnail_image(void *data, size_t i,
      enum menu_thumbnail_refresh_reason reason)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!xmb)
      return;

   if (reason == MENU_THUMBNAIL_REFRESH_ICON)
   {
      if (xmb->is_playlist && menu_st->entries.list)
      {
         menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
         xmb_node_t *node = NULL;
         /* Search results may put the playlist entry at another row. */
         if (list && (i >= list->size || list->list[i].entry_idx != i))
         {
            size_t row;
            for (row = 0; row < list->size; row++)
               if (list->list[row].entry_idx == i)
                  break;
            i = row;
         }
         if (list && i < list->size && list->list[i].type == FILE_TYPE_RPL_ENTRY)
            node = (xmb_node_t*)list->list[i].userdata;
         if (node && node->thumbnail_icon &&
               node->thumbnail_icon->status == GFX_THUMBNAIL_STATUS_MISSING)
         {
            gfx_thumbnail_reset(node->thumbnail_icon);
            xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_ICONS;
         }
      }
      return;
   }

   /* Only refresh thumbnails if thumbnails are enabled */
   if (     (xmb->is_quick_menu || xmb->is_playlist || xmb->is_explore_list)
         && (  gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
      )
      xmb_update_thumbnail_image(xmb);
}

static void xmb_unload_thumbnail_textures(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (!xmb)
      return;

   xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
   gfx_thumbnail_cancel_pending_requests();
   gfx_thumbnail_reset(&xmb->thumbnails.right);
   gfx_thumbnail_reset(&xmb->thumbnails.left);
   gfx_thumbnail_reset(&xmb->thumbnails.icon);
   gfx_thumbnail_reset(&xmb->thumbnails.savestate);
   gfx_thumbnail_reset(&xmb->thumbnails.camera);
   gfx_thumbnail_reset(&xmb->thumbnails.previous_picture);
}

static void xmb_unload_icon_thumbnail_textures(void *xmb_handle_ptr)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)xmb_handle_ptr;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t list_size           = (unsigned)selection_buf->size;
   size_t i;

   if (!xmb)
      return;

   xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_NONE;
   gfx_thumbnail_cancel_pending_requests();

   for (i = 0; i < list_size; i++)
   {
      xmb_node_t *node = (xmb_node_t*)selection_buf->list[i].userdata;
      xmb_node_icons_free(node);
   }
}

/* Resolve the filename once. The thumbnail setter consumes the
 * borrowed browser path before this selection can change. */
XMB_NOINLINE static bool xmb_set_file_preview(menu_rows_t *list,
      size_t selection, gfx_thumbnail_path_data_t *paths)
{
   const xmb_node_t *node;
   struct menu_row_view entry;
   char path_text[NAME_MAX_LENGTH];
   const char *path;

   if (!list || selection >= list->size)
      return false;
   node = (const xmb_node_t*)list->list[selection].userdata;
   if (!node || !node->fullpath || !*node->fullpath)
      return false;

   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = path_text;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
   path = menu_entry_get_draw(&entry, selection, list);
   if (!*path || (entry.type != FILE_TYPE_IMAGEVIEWER
         && entry.type != FILE_TYPE_IMAGE
         && !image_type_is_movie(image_texture_get_type(path))
         && !menu_media_music_supported(path)))
      return false;

   return gfx_thumbnail_set_content_image(paths, node->fullpath, path);
}

static void xmb_set_thumbnail_content(void *data, const char *s)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;

   if (!xmb || menu_media_controls_settings_active(&xmb->media))
      return;

   /* Disable fullscreen thumbnails by default,
    * and only enable if thumbnail content is
    * actually set
    * > This is the easiest method for verifying
    *   that we are currently viewing a relevant
    *   menu type */
   xmb->fullscreen_thumbnails_available = false;

   if (xmb->is_playlist)
   {
      /* Playlist content */
      if (!s || !*s)
      {
         menu_list_t *menu_list = menu_st->entries.list;
         size_t list_size       = (unsigned)MENU_LIST_GET_SELECTION(menu_list, 0)->size;
         menu_rows_t *list      = MENU_LIST_GET_SELECTION(menu_list, 0);
         bool playlist_valid    = false;
         size_t playlist_index  = selection;

         /* Get playlist index corresponding
          * to the selected entry */
         if (    list
             && (selection < list_size)
             && (list->list[selection].type == FILE_TYPE_RPL_ENTRY))
         {
            playlist_valid = true;
            playlist_index = list->list[selection].entry_idx;
         }

         xmb->fullscreen_thumbnails_available = gfx_thumbnail_set_content_playlist(
               menu_st->thumbnail_path_data,
               playlist_valid ? playlist_get_cached() : NULL, playlist_index);
      }
   }
   else if (xmb->is_db_manager_list)
   {
      /* Database list content */
      if (!s || !*s)
      {
         struct menu_row_view entry;
         char path_text[NAME_MAX_LENGTH];
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = path_text;
         entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
         menu_entry_get(&entry, 0, selection, NULL, true);

         if (*entry.path)
         {
            gfx_thumbnail_set_content(menu_st->thumbnail_path_data, entry.path);
            xmb->fullscreen_thumbnails_available = true;
         }
      }
   }
#if defined(HAVE_LIBRETRODB)
   else if (xmb->is_explore_list)
   {
      /* Explore list */
      if (!s || !*s)
      {
         xmb->fullscreen_thumbnails_available =
               (menu_explore_set_playlist_thumbnail(
                  menu_entries_get_type(selection),
                  menu_st->thumbnail_path_data) >= 0);
      }
   }
#endif
   else if (s && string_is_equal(s, "imageviewer"))
      xmb->fullscreen_thumbnails_available = xmb_set_file_preview(
            MENU_LIST_GET_SELECTION(menu_st->entries.list, 0),
            selection, menu_st->thumbnail_path_data);
   else if (s && *s)
   {
      /* Annoying leftovers...
       * This is required to ensure that thumbnails are
       * updated correctly when navigating deeply through
       * the sublevels of database manager lists.
       * Showing thumbnails on database entries is a
       * pointless nuisance and a waste of CPU cycles, IMHO... */
      gfx_thumbnail_set_content(menu_st->thumbnail_path_data, s);
      xmb->fullscreen_thumbnails_available = true;
   }
}

/* Resolve only when the stream delay expires. gfx_thumbnail_request()
 * consumes the metadata synchronously and gives the task its own path. */
static void xmb_request_icon(xmb_handle_t *xmb, const struct menu_row *row,
      playlist_t *playlist, size_t index, gfx_thumbnail_t *icon,
      float delta_time, const settings_t *settings)
{
   gfx_thumbnail_reset_if_orphaned(icon);
   if (icon->status != GFX_THUMBNAIL_STATUS_UNKNOWN)
      return;
   icon->delay_timer += delta_time;
   if (icon->delay_timer <= gfx_thumb_get_ptr()->stream_delay)
      return;
   if (!xmb->icon_paths && !(xmb->icon_paths = gfx_thumbnail_path_init()))
      return;
   xmb->icon_paths->icon_path[0] = '\0';
   gfx_thumbnail_set_content_playlist(xmb->icon_paths,
         xmb->is_playlist && row->type == FILE_TYPE_RPL_ENTRY ? playlist : NULL,
         row->entry_idx);
   /* Icons follow the global filename policy. */
   xmb->icon_paths->playlist_use_filename = false;
   gfx_thumbnail_request(xmb->icon_paths, GFX_THUMBNAIL_ICON, playlist, index,
         icon, settings->uints.gfx_thumbnail_upscale_threshold,
         settings->bools.network_on_demand_thumbnails);
}

static void xmb_update_savestate_thumbnail_image(void *data)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)data;
   unsigned upscale_threshold = config_get_ptr()->uints.gfx_thumbnail_upscale_threshold;

   if (!xmb || xmb->skip_thumbnail_reset)
      return;

   /* If path is empty, just reset thumbnail */
   if (!*xmb->savestate_thumbnail_file_path)
      gfx_thumbnail_reset(&xmb->thumbnails.savestate);
   else if (xmb->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
   {
      /* A slot the state folder's walk saw without a thumbnail is
       * missing without a stat */
      if (menu_savestate_thumbnail_known_missing(
               xmb->savestate_thumbnail_key))
         gfx_thumbnail_set_missing(&xmb->thumbnails.savestate);
      else
         gfx_thumbnail_request_file(
               xmb->savestate_thumbnail_file_path,
               &xmb->thumbnails.savestate,
               upscale_threshold);
   }

   xmb->thumbnails.savestate.flags |= GFX_THUMB_FLAG_CORE_ASPECT | GFX_THUMB_FLAG_BG_ONLY;
}

/* gfx_animation_push() discards unchanged targets. Most rows only
 * change position, so avoid submitting their other properties. */
static void xmb_tween_to(gfx_animation_ctx_entry_t *entry,
      float *subject, float target)
{
   if (*subject != target)
   {
      entry->subject = subject;
      entry->target_value = target;
      gfx_animation_push(entry);
   }
}

static void xmb_slide_row(xmb_node_t *node, uintptr_t tag, float alpha)
{
   gfx_animation_ctx_entry_t entry = {0};
   entry.duration    = XMB_DELAY;
   entry.easing_enum = XMB_EASING_ALPHA;
   entry.tag         = tag;
   node->alpha      /= 5;
   xmb_tween_to(&entry, &node->alpha, alpha);
   xmb_tween_to(&entry, &node->label_alpha, alpha);
   entry.easing_enum = XMB_EASING_XY;
   xmb_tween_to(&entry, &node->x, 0);
}

/* Rows on the same side of the selection share every target except Y. */
XMB_NOINLINE static void xmb_settle_rows(const xmb_handle_t *xmb,
      const menu_rows_t *list, unsigned first, unsigned end, int current, float offset)
{
   unsigned i;
   for (i = first; i < end; i++)
   {
      xmb_node_t *node = (xmb_node_t*)list->list[i].userdata;
      if (!node)
         continue;
      node->alpha = node->label_alpha = xmb->items_passive_alpha;
      node->zoom = xmb->items_passive_zoom;
      node->x = 0;
      node->y = xmb->icon_spacing_vertical * ((int)i - current + offset);
   }
}

/* Is called when the pointer position changes
 * within a list/sub-list (vertically) */
static void xmb_selection_pointer_changed(
      xmb_handle_t *xmb, bool allow_animations)
{
   gfx_animation_ctx_entry_t motion = {0};
   unsigned i, end, height, first = 0, last;
   int threshold              = 0;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   uintptr_t tag              = (uintptr_t)selection_buf;
   size_t selection           = menu_st->selection_ptr;
   unsigned anim_move_up_down = config_get_ptr()->uints.menu_xmb_animation_move_up_down;

   if (anim_move_up_down > 1)
      allow_animations = false;

   if (!xmb)
      return;

   end                        = (unsigned)selection_buf->size;
   threshold                  = xmb->icon_size * 10;
   menu_st->entries.begin     = 0;

   height                     = VIDEO_SCALE_H(xmb->last_dims);

   /* On cursor movement within a playlist, invalidate any in-flight
    * icon thumbnail requests (they're for the previous cursor position
    * and no longer relevant) and raise pending_icons so the render
    * dispatcher will lazily resolve paths + load textures for the new
    * visible range under its per-frame cap. We deliberately do NOT
    * eagerly pre-resolve paths for all visible entries here — the
    * selection pointer can move many times per second during held-down
    * scrolling, and re-resolving up to ~20 paths per step (including
    * path_is_valid syscalls, amplified up to ×7 by
    * playlist_allow_non_png)
    * is enough to blow frame budgets. Lazy resolution in the
    * dispatcher gets the same visible result for a fraction of the
    * work. The is_playlist / title-name gates match the ones the old
    * xmb_refresh_visible_icon_paths helper used internally. */
   if (     xmb->is_playlist
         && gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON)
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB))
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB))
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB)))
   {
      gfx_thumbnail_cancel_pending_requests();
      xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_ICONS;
   }

   /* Selection-only work, hoisted out of the loop below.
    *
    * This all used to sit inside the per-entry loop under an
    * `if (i == selection)` guard, so its whole body -- a struct menu_row_view,
    * the thumbnail-content dispatch and the savestate path buffers --
    * was inlined into a loop that runs once per list entry.  On a MAME
    * or FBNeo playlist that loop is tens of thousands of iterations and
    * it runs on every cursor movement, so the register pressure the
    * block created was being paid per entry per keypress.
    *
    * Ordering: this now runs before the loop rather than partway
    * through it.  Nothing here reads or writes the node animation
    * fields the loop sets, and the thumbnail animations it can kill are
    * tagged by thumbnail address, never by selection_buf, so they
    * cannot collide with the tag the loop pushes under. */
   if (     selection < end
         && selection_buf->list[selection].userdata)
   {
      unsigned depth          = (unsigned)xmb_list_get_size(xmb, MENU_LIST_PLAIN);

      /* Update entry index text */
      xmb->entry_index_str[0] = '\0';
      if (     config_get_ptr()->bools.playlist_show_entry_idx
            && (xmb->is_playlist || xmb->is_explore_list))
      {
         size_t entry_idx_selection = selection + 1;
         size_t list_size           = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
         unsigned entry_idx_offset  = xmb->entry_index_offset;
         bool show_entry_idx        = true;

         if (xmb->is_explore_list)
         {
            if (entry_idx_selection > entry_idx_offset && entry_idx_offset)
               entry_idx_selection -= entry_idx_offset;
            else
               show_entry_idx = false;

            if (list_size >= entry_idx_offset)
               list_size           -= entry_idx_offset;
         }

         if (show_entry_idx)
            snprintf(xmb->entry_index_str, sizeof(xmb->entry_index_str),
                  "%lu/%lu", (unsigned long)entry_idx_selection,
                             (unsigned long)list_size);
      }

      if (     gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
      {
         bool update_thumbnails = false;

         /* Playlist updates */
         if (xmb->is_playlist)
         {
            xmb_set_thumbnail_content(xmb, NULL);
            update_thumbnails = true;
         }
         /* Database + Explore list updates */
         else if ((xmb->is_db_manager_list && depth <= 4)
               || xmb->is_explore_list)
         {
            xmb_set_thumbnail_content(xmb, NULL);
            update_thumbnails         = true;
            xmb->skip_thumbnail_reset = false;
         }
         else if (xmb->is_db_manager_list && depth == 5)
            xmb->skip_thumbnail_reset = true;
         /* Filebrowser image updates */
         else if (xmb->is_file_list && !menu_media_controls_settings_active(&xmb->media))
         {
            update_thumbnails = xmb_set_file_preview(selection_buf,
                  selection, menu_st->thumbnail_path_data);
            xmb->fullscreen_thumbnails_available = update_thumbnails;
            if (!update_thumbnails)
            {
               /* If this is a file list and current
                * entry is not an image, have to 'reset'
                * content + right/left thumbnails
                * (otherwise last loaded thumbnail will
                * persist, and be shown on the wrong entry) */
               xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
               gfx_thumbnail_set_content(menu_st->thumbnail_path_data, NULL);
               gfx_thumbnail_cancel_pending_requests();
               gfx_thumbnail_reset(&xmb->thumbnails.right);
               gfx_thumbnail_reset(&xmb->thumbnails.left);
               gfx_thumbnail_reset(&xmb->thumbnails.icon);
            }
         }

         if (update_thumbnails && end > 1)
            xmb_update_thumbnail_image(xmb);
      }

      if (end > 1)
      {
         xmb_update_savestate_thumbnail_path(xmb, (unsigned)selection);
         xmb_update_savestate_thumbnail_image(xmb);
      }
   }

   /* Retarget from the current values, including immediate reversals
    * whose replacement tween would otherwise be born at its target. */
   gfx_animation_kill_by_tag(&tag);
   motion.tag         = tag;
   motion.duration    = anim_move_up_down ? XMB_DELAY * 4 : XMB_DELAY;
   motion.easing_enum = anim_move_up_down ? EASING_OUT_EXPO : EASING_OUT_QUAD;
   last = end;

   /* On long lists, find the animation window once. Keep the final Y
    * of every row current for jumps and immediate reversals. Short lists
    * cost less to handle in a single pass. */
   if (end > 128 && end <= INT_MAX && selection < end
         && xmb->icon_spacing_vertical > 0)
   {
      first = (unsigned)selection;
      last  = first + 1;
      if (allow_animations)
      {
         while (first && xmb_item_y(xmb, first - 1, selection)
               + xmb->margins_screen_top >= -threshold)
            first--;
         while (last < end && xmb_item_y(xmb, last, selection)
               + xmb->margins_screen_top <= height + threshold)
            last++;
      }
      xmb_settle_rows(xmb, selection_buf, 0, first, (int)selection,
            !xmb->show_horizontal_list || xmb->depth > 1
            ? xmb->above_subitem_offset : xmb->above_item_offset);
      xmb_settle_rows(xmb, selection_buf, last, end, (int)selection,
            xmb->under_item_offset);
   }

   for (i = first; i < last; i++)
   {
      float iy, real_iy;
      float ia;
      float iz;
      xmb_node_t *node = (xmb_node_t*)selection_buf->list[i].userdata;

      if (!node)
         continue;

      if (i == selection)
      {
         ia            = xmb->items_active_alpha;
         iz            = xmb->items_active_zoom;
      }
      else
      {
         ia            = xmb->items_passive_alpha;
         iz            = xmb->items_passive_zoom;
      }

      iy               = xmb_item_y(xmb, i, selection);
      real_iy          = iy + xmb->margins_screen_top;

      if (     !allow_animations
            || real_iy < -threshold
            || real_iy > height + threshold)
      {
         node->alpha = node->label_alpha = ia;
         node->y     = iy;
         node->zoom  = iz;
         node->x     = 0;
      }
      else
      {
         xmb_tween_to(&motion, &node->alpha, ia);
         xmb_tween_to(&motion, &node->label_alpha, ia);
         xmb_tween_to(&motion, &node->zoom, iz);
         xmb_tween_to(&motion, &node->y, iy);
         /* A selection change may interrupt an incoming list slide. */
         xmb_tween_to(&motion, &node->x, 0);
      }
   }
}

static void xmb_list_open_new(xmb_handle_t *xmb,
      bool horizontal_animation,
      bool savestate_thumbnail,
      menu_rows_t *list, int dir, size_t current)
{
   unsigned i;
   unsigned height            = VIDEO_SCALE_H(xmb->last_dims);
   size_t skip                = 0;
   int threshold              = xmb->icon_size * 10;
   size_t end                 = list ? list->size : 0;
   struct menu_state *menu_st = menu_state_get_ptr();

   for (i = 0; i < end; i++)
   {
      float ia;
      float real_y;
      xmb_node_t *node = (xmb_node_t*)list->list[i].userdata;

      if (!node)
         continue;

      node->y        = xmb_item_y(xmb, i, current);
      node->zoom     = xmb->categories_passive_zoom;

      real_y         = node->y + xmb->margins_screen_top;

      if (i == current)
      {
         node->zoom  = xmb->categories_active_zoom;
         ia          = xmb->items_active_alpha;
      }
      else
         ia          = xmb->items_passive_alpha;

      if (     !horizontal_animation
            || real_y < -threshold
            || real_y > height + threshold)
      {
         node->alpha = node->label_alpha = ia;
         node->x     = 0;
      }
      else
      {
         if (dir == 1 || dir == -1)
         {
            if (dir == 1 || i != current)
               node->alpha = 0;
            node->label_alpha = 0;
         }
         node->x = xmb->icon_size * dir * 2;
         xmb_slide_row(node, (uintptr_t)list, ia);
      }
   }

   menu_st->entries.begin = skip;

   if (     gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
   {
      if (xmb->is_playlist || xmb->is_db_manager_list || xmb->is_explore_list)
      {
         if (     !(xmb->is_db_manager_list && xmb->depth > 3)
               && !xmb->skip_thumbnail_reset)
            xmb_unload_thumbnail_textures(xmb);

         xmb_set_thumbnail_content(xmb, NULL);
         xmb_update_thumbnail_image(xmb);

         if (!xmb->is_explore_list)
            xmb->skip_thumbnail_reset = false;
      }
   }

   if (        savestate_thumbnail
          && ((xmb->is_quick_menu && xmb->depth >= 2)
          ||  (xmb->is_state_slot)))
   {
      /* This shows savestate thumbnail after
       * opening savestate submenu */
      xmb->skip_thumbnail_reset = false;
      xmb_update_savestate_thumbnail_path(xmb, (unsigned)current);
      xmb_update_savestate_thumbnail_image(xmb);
   }

   xmb->old_depth = xmb->depth;
}

XMB_NOINLINE static xmb_node_t *xmb_node_allocate_userdata(
      xmb_handle_t *xmb, unsigned i)
{
   xmb_node_t *tmp  = NULL;
   xmb_node_t *node = xmb_alloc_node();

   if (!node)
      return NULL;

   node->alpha      = xmb->categories_passive_alpha;
   node->zoom       = xmb->categories_passive_zoom;

   if ((i + xmb->system_tab_end) == xmb->categories_active_idx)
   {
      node->alpha   = xmb->categories_active_alpha;
      node->zoom    = xmb->categories_active_zoom;
   }

   tmp = (xmb_node_t*)menu_rows_get_userdata_at_offset(&xmb->horizontal_list, i);
   if (tmp)
   {
      /* Kill in-flight highlight tweens on the node before freeing it;
       * they are tagged by the horizontal list (see below). */
      uintptr_t tag = (uintptr_t)&xmb->horizontal_list;
      gfx_animation_kill_by_tag(&tag);
   }
   xmb_free_node(tmp);

   xmb->horizontal_list.userdata_free    = xmb_free_node_cb;
   xmb->horizontal_list.list[i].userdata = node;

   return node;
}

static xmb_node_t* xmb_get_userdata_from_horizontal_list(
      xmb_handle_t *xmb, unsigned i)
{
   return (xmb_node_t*)menu_rows_get_userdata_at_offset(&xmb->horizontal_list, i);
}

XMB_NOINLINE static void xmb_animation_list_alpha(xmb_handle_t *xmb, bool fade_in)
{
   struct gfx_animation_ctx_entry entry;

   entry.cb                     = NULL;
   entry.duration               = XMB_DELAY * 4;
   entry.easing_enum            = XMB_EASING_ALPHA;
   entry.subject                = &xmb->alpha_list;
   entry.tag                    = (uintptr_t)NULL;
   entry.target_value           = (fade_in) ? 1.0f : 0.0f;
   entry.userdata               = xmb;

   gfx_animation_push(&entry);
}

static void xmb_list_switch_new(xmb_handle_t *xmb,
      menu_rows_t *list, int dir, size_t current)
{
   unsigned i;
   unsigned first = 0, last = 0;
   size_t end = list ? list->size : 0;
   bool animate = config_get_ptr()->bools.menu_horizontal_animation;

   if (animate)
      xmb_calculate_visible_range(xmb, VIDEO_SCALE_H(xmb->last_dims),
            end, (unsigned)current, &first, &last);

   for (i = 0; i < end; i++)
   {
      xmb_node_t *node = (xmb_node_t*)list->list[i].userdata;
      float ia = i == current ? xmb->items_active_alpha : xmb->items_passive_alpha;
      if (!node)
         continue;

      if (animate && i >= first && i <= last)
      {
         node->x = xmb->icon_spacing_horizontal * dir;
         node->alpha = node->label_alpha = 0;
         xmb_slide_row(node, (uintptr_t)list, ia);
      }
      else
      {
         node->x = 0;
         node->alpha = node->label_alpha = ia;
      }
   }
}


static enum msg_hash_enums xmb_search_enum(const char *label)
{
   unsigned i;
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;

   for (i = 0; i < MSG_LAST && enum_idx == MSG_UNKNOWN; i++)
   {
      if (string_is_equal(label, msg_hash_to_str((enum msg_hash_enums)i)))
         enum_idx = (enum msg_hash_enums)i;
   }

   return enum_idx;
}

/* Missing-icon retry: a fresh miss opens a window of
 * XMB_ICON_RETRY_TIMEOUT us against the menu's frame-sampled
 * clock; a miss inside the window keeps it, and a miss after
 * it has passed gives up, so a permanently-missing asset
 * cannot cause a perpetual retry loop */
static retro_time_t xmb_icon_retry_next(retro_time_t prev)
{
   retro_time_t now = menu_driver_get_current_time();
   if (!prev)
      return now + XMB_ICON_RETRY_TIMEOUT;
   return (now < prev) ? prev : 0;
}

static const char *xmb_category_label(xmb_handle_t *xmb);

static void xmb_set_title(xmb_handle_t *xmb)
{
   char *scrub_char_ptr   = NULL;
   if (xmb->context_active && xmb->context_title)
   {
      strlcpy(xmb->title_name, xmb->context_title, sizeof(xmb->title_name));
      strlcpy(xmb->title_name_alt, xmb_category_label(xmb), sizeof(xmb->title_name_alt));
      return;
   }
   xmb->title_name_alt[0] = '\0';

   if (     (xmb->categories_selection_ptr <= xmb->system_tab_end)
         || (xmb->is_quick_menu && !menu_is_running_quick_menu())
         || (xmb->depth > 1))
   {
      menu_entries_get_title(xmb->title_name, sizeof(xmb->title_name));
      strlcpy(xmb->title_name_alt, xmb->title_name, sizeof(xmb->title_name_alt));
   }
   else
   {
      const struct menu_row *item = &xmb->horizontal_list.list[
            xmb->categories_selection_ptr - (xmb->system_tab_end + 1)];
      const char *path = item->path;
      size_t used;

      if (!path)
         return;

      /* Use real title for dynamic backgrounds */
      fill_pathname(xmb->title_name, path_basename(path), "", sizeof(xmb->title_name));

      /* Set alternative title for visible header */
      used = strlcpy(xmb->title_name_alt, item->alt ? item->alt : path,
            sizeof(xmb->title_name_alt));
      menu_entries_search_append_terms_len(xmb->title_name_alt,
            sizeof(xmb->title_name_alt), used);
   }

   while ((scrub_char_ptr = strchr(xmb->title_name, '/')))
      *scrub_char_ptr = '-';

   while ((scrub_char_ptr = strchr(xmb->title_name, ':')))
      *scrub_char_ptr = '_';

   if (*xmb->title_name)
   {
      int sub = string_find_index_substring_string(xmb->title_name, " (");
      if (sub > 0)
         xmb->title_name[sub] = '\0';
   }

   if (     !xmb->assets_missing
         && config_get_ptr()->uints.menu_xmb_current_menu_icon)
   {
      char label_temp[NAME_MAX_LENGTH];
      unsigned type                = FILE_TYPE_NONE;
      size_t entry_idx             = 0;
      enum msg_hash_enums enum_idx = MSG_UNKNOWN;
      const char *path             = NULL;
      const char *label            = NULL;
      const char *label_original   = NULL;
      uintptr_t texture            = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_QUICKMENU]);
      bool search                  = true;

      /* Preserve any in-flight retry deadline. Cleared
       * unconditionally first — a fallback branch below sets
       * the next value via xmb_icon_retry_next() */
      retro_time_t prev_retry      = xmb->current_menu_icon_retry_until;
      xmb->current_menu_icon_retry_until = 0;

      menu_entries_get_last_stack(&path, &label, &type, &enum_idx, &entry_idx);
      label_original               = label;

      /* Direct exceptions */
      if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST_STR))
         enum_idx = MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST_STR))
         enum_idx = MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET_STR))
         enum_idx = MENU_ENUM_LABEL_CORE_LIST;
      else if (string_is_equal(label, MENU_ENUM_LABEL_MAIN_MENU_STR))
         enum_idx = MENU_ENUM_LABEL_MAIN_MENU;
      else if (string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_SETTINGS_TAB;
      else if (string_is_equal(label, MENU_ENUM_LABEL_HISTORY_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_GOTO_FAVORITES;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_IMAGES_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_GOTO_IMAGES;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_MUSIC_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_GOTO_MUSIC;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_GOTO_VIDEO;
      else if (string_is_equal(label, MENU_ENUM_LABEL_ADD_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_ADD_CONTENT_LIST;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_GOTO_CONTENTLESS_CORES;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR))
         enum_idx = MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST;
      else if (string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
         enum_idx = MENU_ENUM_LABEL_EXPLORE_TAB;
      else if (string_is_equal(label, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR))
         enum_idx = MENU_ENUM_LABEL_HORIZONTAL_MENU;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR))
         enum_idx = MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DEVICE_TYPE_STR))
         enum_idx = MENU_ENUM_LABEL_INPUT_DEVICE_INDEX;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_SELECT_RESERVED_DEVICE_STR))
         enum_idx = MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME;
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD_STR))
      {
         unsigned input_id;
         if (type < MENU_SETTINGS_INPUT_DESC_KBD_BEGIN)
            input_id = MENU_SETTINGS_INPUT_DESC_BEGIN;
         else
            input_id = MENU_SETTINGS_INPUT_DESC_KBD_BEGIN;

         while (type > (input_id + (RARCH_ANALOG_BIND_LIST_END - 1)))
            input_id = (input_id + RARCH_ANALOG_BIND_LIST_END);

         type     = type - input_id;
         enum_idx = MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION;
      }
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND_STR))
         enum_idx = (enum msg_hash_enums)atoi(path);
      else if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR))
      {
         enum_idx = (enum msg_hash_enums)atoi(path);
         if (     enum_idx >= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX
               && enum_idx <= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_DEVICE_INDEX;
         else if (enum_idx >= MENU_ENUM_LABEL_INPUT_MOUSE_INDEX
               && enum_idx <= MENU_ENUM_LABEL_INPUT_MOUSE_INDEX_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_MOUSE_INDEX;
         else if (enum_idx >= MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX
               && enum_idx <= MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX;
         else if (enum_idx >= MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE
               && enum_idx <= MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE;
         else if (enum_idx >= MENU_ENUM_LABEL_INPUT_REMAP_PORT
               && enum_idx <= MENU_ENUM_LABEL_INPUT_REMAP_PORT_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_REMAP_PORT;
         else if (enum_idx >= MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE
               && enum_idx <= MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE_LAST)
            enum_idx = MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE;
      }

      if (type == MENU_SETTING_ACTION_CORE_OPTIONS)
         path = xmb->title_name;
      else if (string_ends_with(path, FILE_PATH_RDB_EXTENSION))
         type = FILE_TYPE_RDB_ENTRY;

      if (type == FILE_TYPE_RDB_ENTRY || enum_idx != MSG_UNKNOWN)
         search = false;

      if (search)
      {
         /* Due to inconsistent standards in 'msg_hash_lbl.h'
          * and in order to avoid adding each and every
          * deferred enum variant in 'xmb_icon_get_id()'
          * search must be done in separate segments first
          * removing prefix and then suffix if warranted. */
         if (string_starts_with(label, "deferred_"))
         {
            strlcpy(label_temp, label + STRLEN_CONST("deferred_"), sizeof(label_temp));
            label = label_temp;
         }

         if (enum_idx == MSG_UNKNOWN)
            enum_idx = xmb_search_enum(label);

         if (enum_idx == MSG_UNKNOWN)
         {
            if (string_ends_with(label, "_list"))
            {
               label_temp[strlen(label_temp) - STRLEN_CONST("_list")] = '\0';
               label    = label_temp;
               enum_idx = xmb_search_enum(label);
            }
            else if (string_starts_with(label, "dropdown_box_list_"))
            {
               label    = label_original;
               enum_idx = xmb_search_enum(label);
            }
         }
      }

      switch (enum_idx)
      {
         default:
            break;
         case MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS:
         case MENU_ENUM_LABEL_HORIZONTAL_MENU:
         {
            const struct playlist_entry *pl_entry = NULL;
            xmb_node_t *db_node                   = NULL;

            /* Horizontal menu */
            if (xmb->categories_selection_ptr > xmb->system_tab_end)
            {
               xmb_node_t *sidebar_node = NULL;
               size_t i = xmb->categories_selection_ptr - xmb->system_tab_end - 1;

               /* Explore views */
               if (string_ends_with_size(xmb->horizontal_list.list[i].label, ".lvw",
                     strlen(xmb->horizontal_list.list[i].label), STRLEN_CONST(".lvw")))
               {
                  texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CURSOR]);
                  goto end;
               }

               /* Playlists */
               sidebar_node = (xmb_node_t*)menu_rows_get_userdata_at_offset(&xmb->horizontal_list, i);
               if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->icon))
                  texture = GFX_SURFACE_HANDLE(sidebar_node->icon);
               else if (sidebar_node)
                  /* Async load still in flight (e.g. right after a
                   * fullscreen toggle triggered xmb_context_reset) —
                   * ask xmb_render() to retry. Fresh trigger arms to
                   * 60 frames (~1s); ongoing retry decrements one
                   * step so a missing asset terminates the loop. */
                  xmb->current_menu_icon_retry_until = xmb_icon_retry_next(prev_retry);
            }

            /* Playlists entries */
            entry_idx = menu_state_get_ptr()->thumbnail_path_data->playlist_index;
            playlist_get_index(playlist_get_cached(), entry_idx, &pl_entry);

            if (     pl_entry
                  && (pl_entry->db_name && *pl_entry->db_name)
                  && (db_node = (xmb_node_t*)menu_playlist_index_get(&xmb->playlist_node_index,
                        &xmb->horizontal_list, pl_entry->db_name)))
            {
               /* Sidebar / content icons load asynchronously via
                * xmb_context_reset_horizontal_list(). A context reset
                * (e.g. fullscreen toggle) will zero these handles and
                * re-queue the loads; xmb_set_title() runs before the
                * tasks complete. Fall back to the existing `texture`
                * (XMB_TEXTURE_QUICKMENU by default, or sidebar_node->icon
                * if that happened to be set above) rather than assigning
                * a 0 handle — which would blank the icon until the next
                * navigation refresh. Flag pending so xmb_render() retries. */
               uintptr_t db_icon = (enum_idx == MENU_ENUM_LABEL_HORIZONTAL_MENU)
                     ? GFX_SURFACE_HANDLE(db_node->icon) : GFX_SURFACE_HANDLE(db_node->content_icon);
               if (db_icon)
                  texture = db_icon;
               else
                  xmb->current_menu_icon_retry_until = xmb_icon_retry_next(prev_retry);
            }
            else
            {
               const playlist_config_t *pl_config = playlist_get_config(playlist_get_cached());

               /* playlist_get_cached() is NULL while a deferred
                * cached init is part way through its parse.  Keep
                * the default texture for this frame and arm the
                * retry, like the async sidebar/db icon loads above -
                * xmb_render() calls back in and the icon resolves
                * once the parse lands. */
               if (!pl_config)
                  xmb->current_menu_icon_retry_until = xmb_icon_retry_next(prev_retry);
               else if (string_ends_with(pl_config->path, FILE_PATH_CONTENT_IMAGE_HISTORY))
                  texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
               else if (string_ends_with(pl_config->path, FILE_PATH_CONTENT_MUSIC_HISTORY))
                  texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSIC]);
               else if (string_ends_with(pl_config->path, FILE_PATH_CONTENT_VIDEO_HISTORY))
                  texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIE]);
               else if (xmb->categories_selection_ptr < xmb->system_tab_end)
                  texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
            }
            goto end;
         }
#ifdef HAVE_LIBRETRODB
      case MENU_ENUM_LABEL_EXPLORE_TAB:
         if (xmb_is_main_menu_explore() || !menu_explore_is_content_list())
            enum_idx = MENU_ENUM_LABEL_GOTO_EXPLORE;
         else
            enum_idx = MENU_ENUM_LABEL_EXPLORE_ITEM;
         break;
      case MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST:
         if (!string_is_equal(path, MENU_ENUM_LABEL_GOTO_EXPLORE_STR))
            enum_idx = MENU_ENUM_LABEL_EXPLORE_ITEM;
         else
            enum_idx = MENU_ENUM_LABEL_GOTO_EXPLORE;
         break;
#endif
      }
      {
         /* Main-thread path (menu navigation): the live settings are
          * this context's source, exactly as the snapshot is the
          * frame path's. */
         settings_t *settings = config_get_ptr();
         texture = xmb_icon_get_id(xmb, NULL, NULL, enum_idx, path,
               label, type, 0, false,
               settings->ints.input_turbo_bind,
               settings->uints.input_turbo_button);
      }
end:
      xmb->current_menu_icon = texture;
   }
}

static xmb_node_t* xmb_get_node(xmb_handle_t *xmb, unsigned i)
{
   switch (xmb_get_system_tab(xmb, i))
   {
      case XMB_SYSTEM_TAB_SETTINGS:
         return &xmb->settings_tab_node;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case XMB_SYSTEM_TAB_IMAGES:
         return &xmb->images_tab_node;
#endif
      case XMB_SYSTEM_TAB_MUSIC:
         return &xmb->music_tab_node;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case XMB_SYSTEM_TAB_VIDEO:
         return &xmb->video_tab_node;
#endif
      case XMB_SYSTEM_TAB_HISTORY:
         return &xmb->history_tab_node;
      case XMB_SYSTEM_TAB_FAVORITES:
         return &xmb->favorites_tab_node;
#ifdef HAVE_NETWORKING
      case XMB_SYSTEM_TAB_NETPLAY:
         return &xmb->netplay_tab_node;
#endif
      case XMB_SYSTEM_TAB_ADD:
         return &xmb->add_tab_node;
#if defined(HAVE_LIBRETRODB)
      case XMB_SYSTEM_TAB_EXPLORE:
         return &xmb->explore_tab_node;
#endif
      case XMB_SYSTEM_TAB_CONTENTLESS_CORES:
         return &xmb->contentless_cores_tab_node;
      default:
         if (i > xmb->system_tab_end)
            return xmb_get_userdata_from_horizontal_list(
                  xmb, i - (xmb->system_tab_end + 1));
   }

   return &xmb->main_menu_node;
}

static const char *xmb_category_label(xmb_handle_t *xmb)
{
   static const enum msg_hash_enums labels[XMB_SYSTEM_TAB_MAX_LENGTH] = {
      MENU_ENUM_LABEL_VALUE_MAIN_MENU,
      MENU_ENUM_LABEL_VALUE_SETTINGS_TAB,
      MENU_ENUM_LABEL_VALUE_HISTORY_TAB,
      MENU_ENUM_LABEL_VALUE_FAVORITES_TAB,
      MENU_ENUM_LABEL_VALUE_MUSIC_TAB,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      MENU_ENUM_LABEL_VALUE_VIDEO_TAB,
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      MENU_ENUM_LABEL_VALUE_IMAGES_TAB,
#endif
#ifdef HAVE_NETWORKING
      MENU_ENUM_LABEL_VALUE_NETPLAY_TAB,
#endif
      MENU_ENUM_LABEL_VALUE_ADD_TAB,
      MENU_ENUM_LABEL_VALUE_CONTENTLESS_CORES_TAB,
#if defined(HAVE_LIBRETRODB)
      MENU_ENUM_LABEL_VALUE_EXPLORE_TAB,
#endif
   };
   unsigned tab = xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr);
   if (tab < XMB_SYSTEM_TAB_MAX_LENGTH)
      return msg_hash_to_str(labels[tab]);
   if (xmb->categories_selection_ptr > xmb->system_tab_end)
   {
      size_t index = xmb->categories_selection_ptr - xmb->system_tab_end - 1;
      if (index < xmb->horizontal_list.size)
      {
         const struct menu_row *item = &xmb->horizontal_list.list[index];
         if (!string_is_empty(item->alt))
            return item->alt;
         if (!string_is_empty(item->path))
            return path_basename_nocompression(item->path);
      }
   }
   return "";
}

static void xmb_context_clear(xmb_handle_t *xmb)
{
   uintptr_t tag = (uintptr_t)&xmb->context_progress;
   gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&xmb->context_focus;
   gfx_animation_kill_by_tag(&tag);
   xmb->context_progress = 0;
   xmb->context_focus = 0;
   xmb->context_option = SIZE_MAX;
   xmb->context_first = 0;
   xmb->context_general_rows = 0;
   xmb->context_pointer_pos = UINT32_MAX;
   free(xmb->context_rows);
   xmb->context_title = NULL;
   xmb->context_rows = NULL;
   xmb->context_count = 0;
   xmb->context_active = false;
   xmb->context_choice = false;
   xmb->context_edit = false;
   xmb->context_closing = false;
   xmb->context_press_active = false;
}

XMB_NOINLINE static bool xmb_context_capture(xmb_handle_t *xmb, menu_rows_t *list,
      size_t selection)
{
   unsigned first = 0, last = 0, i;
   size_t offsets[32][2];
   size_t used, capacity, count, help_offset = 0;
   xmb_context_row_t *rows;
   char *text;
   struct menu_row_view view;
   struct menu_row_view *entry = &view;
   char context_path[NAME_MAX_LENGTH];
   char title[MENU_LABEL_MAX_LENGTH];
   char sublabel[MENU_LABEL_MAX_LENGTH];
   xmb_context_clear(xmb);
   if (!list || selection >= list->size || list->size > UINT_MAX)
      return false;
   xmb_calculate_visible_range(xmb, VIDEO_SCALE_H(xmb->last_dims),
         list->size, (unsigned)selection, &first, &last);
   if (first > selection || last < selection || last >= list->size
         || last - first >= ARRAY_SIZE(offsets))
   {
      first = selection > 15 ? (unsigned)selection - 15 : 0;
      last = first + MIN(list->size - first, ARRAY_SIZE(offsets)) - 1;
   }
   /* Resolve each caption once. Keep offsets until the block can no
    * longer move, then lend the packed strings to the draw code. */
   count = last - first + 1;
   used = strlen(xmb->title_name) + 1;
   capacity = used + count * 128 + NAME_MAX_LENGTH;
   rows = (xmb_context_row_t*)malloc(count * sizeof(*rows) + capacity);
   if (!rows)
      return false;
   text = (char*)(rows + count);
   memcpy(text, xmb->title_name, used);
   for (i = first; i <= last; i++)
   {
      const char *label;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)list->list[i].actiondata;
      const struct playlist_entry *pl_entry = NULL;
      const char *db_name = "";
      size_t label_size, db_size, sublabel_size, needed;
      size_t index = i - first;
      MENU_ENTRY_INITIALIZE((*entry));
      entry->rich_label = title;
      entry->path_buffer = context_path;
      if (list->list[i].type != FILE_TYPE_RPL_ENTRY || (cbs && cbs->setting))
         entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
      if (i == selection)
         entry->sublabel_buffer = sublabel;
      /* Borrow playlist captions until the owned snapshot below is filled. */
      label = menu_entry_get_caption(entry, i, list);
      label = *entry->rich_label ? entry->rich_label
            : (*label ? label : list->list[i].path);
      if (entry->type == FILE_TYPE_RPL_ENTRY)
         playlist_get_index(playlist_get_cached(), entry->entry_idx, &pl_entry);
      if (pl_entry && pl_entry->db_name)
         db_name = pl_entry->db_name;
      label_size = strlen(label ? label : "") + 1;
      db_size = strlen(db_name) + 1;
      sublabel_size = i == selection ? strlen(entry->sublabel) + 1 : 0;
      if (label_size > SIZE_MAX - used || db_size > SIZE_MAX - used - label_size
            || sublabel_size > SIZE_MAX - used - label_size - db_size)
         goto error;
      needed = used + label_size + db_size + sublabel_size;
      if (needed > capacity)
      {
         xmb_context_row_t *grown;
         capacity = capacity <= SIZE_MAX / 2 ? MAX(needed, capacity * 2) : needed;
         if (capacity > SIZE_MAX - count * sizeof(*rows))
            goto error;
         grown = (xmb_context_row_t*)realloc(rows, count * sizeof(*rows) + capacity);
         if (!grown)
            goto error;
         rows = grown;
         text = (char*)(rows + count);
      }
      offsets[index][0] = used;
      memcpy(text + used, label ? label : "", label_size);
      used += label_size;
      offsets[index][1] = used;
      memcpy(text + used, db_name, db_size);
      used += db_size;
      if (sublabel_size)
      {
         help_offset = used;
         memcpy(text + used, entry->sublabel, sublabel_size);
         used += sublabel_size;
      }
      rows[index].entry_idx = entry->entry_idx;
      rows[index].enum_idx = entry->enum_idx;
      rows[index].type = entry->type;
   }
   for (i = 0; i < count; i++)
   {
      rows[i].label = text + offsets[i][0];
      rows[i].db_name = text + offsets[i][1];
      rows[i].sublabel = i == selection - first && help_offset
            ? text + help_offset : NULL;
   }
   xmb->context_rows = rows;
   xmb->context_title = text;
   xmb->context_count = count;
   xmb->context_selection = selection - first;
   xmb->context_depth = xmb->depth;
   return true;

error:
   free(rows);
   return false;
}

static bool xmb_playlist_options_row(const menu_rows_t *list, size_t selection)
{
   const struct menu_row *row;
   const menu_file_list_cbs_t *cbs;
   if (!list || selection >= list->size)
      return false;
   row = &list->list[selection];
   if (row->type == FILE_TYPE_RPL_ENTRY)
      return true;
   cbs = (const menu_file_list_cbs_t*)row->actiondata;
   if (row->type == FILE_TYPE_DIRECTORY)
      return cbs && cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_FOLDER;
   return (row->type == MENU_SETTING_NO_ITEM || row->type == FILE_TYPE_NONE
         || row->type == MENU_INFO_MESSAGE) && playlist_get_cached();
}

static bool xmb_context_label(const char *label)
{
   return string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
      || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_OPTIONS_STR);
}

static void xmb_context_sync(xmb_handle_t *xmb, const char *label, unsigned depth)
{
   menu_rows_t *stack;
   bool was_active = xmb->context_active;
   bool was_choice = xmb->context_choice;
   if (!xmb->context_rows)
      return;
   stack = MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0);
   if (depth <= xmb->context_depth || !stack
         || stack->size <= xmb->context_depth
         || !xmb_context_label(stack->list[xmb->context_depth].label))
   {
      xmb_context_clear(xmb);
      return;
   }
   xmb->context_choice = xmb->use_ps3_layout && depth == xmb->context_depth + 2
         && (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_GROUP_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT_STR));
   xmb->context_edit = xmb->context_choice
         && string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT_STR);
   xmb->context_active = xmb->context_choice || (depth == xmb->context_depth + 1
         && xmb_context_label(label));
   if (was_choice != xmb->context_choice)
   {
      xmb->context_first = 0;
      xmb->context_option = SIZE_MAX;
   }
   if (xmb->context_active)
   {
      menu_list_t *lists = menu_state_get_ptr()->entries.list;
      menu_rows_t *options = lists && lists->selection_buf
            && lists->selection_buf_size ? lists->selection_buf[0] : NULL;
      menu_file_list_cbs_t *cbs = options && options->size >= 2
            ? (menu_file_list_cbs_t*)options->list[0].actiondata : NULL;
      xmb->context_general_rows = cbs && cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_SORT ? 2 : 0;
      if (xmb->context_general_rows && options->size > 2)
      {
         const menu_file_list_cbs_t *third = (const menu_file_list_cbs_t*)options->list[2].actiondata;
         if (third && third->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_EDIT)
            xmb->context_general_rows++;
      }
      if (!was_active && xmb->context_option == SIZE_MAX
            && !xmb->context_progress && xmb->context_general_rows
            && options->size > xmb->context_general_rows)
         menu_state_get_ptr()->selection_ptr = xmb->context_general_rows;
   }
   if (xmb->context_active && !was_active && xmb->context_progress < 1)
   {
      if (config_get_ptr()->bools.menu_horizontal_animation
            && xmb->allow_horizontal_animation)
      {
         gfx_animation_ctx_entry_t entry = {0};
         entry.subject = &xmb->context_progress;
         entry.tag = (uintptr_t)&xmb->context_progress;
         entry.target_value = 1;
         entry.duration = XMB_DELAY;
         entry.easing_enum = EASING_OUT_QUAD;
         if (!gfx_animation_push(&entry))
            xmb->context_progress = 1;
      }
      else
         xmb->context_progress = 1;
   }
   else if (!xmb->context_active)
   {
      uintptr_t tag = (uintptr_t)&xmb->context_progress;
      gfx_animation_kill_by_tag(&tag);
      xmb->context_progress = 1;
      xmb->context_press_active = false;
      xmb->context_closing = false;
   }
   if (was_active || xmb->context_active)
   {
      uintptr_t tag = (uintptr_t)&xmb->x;
      unsigned view_depth = xmb->context_active ? xmb->context_depth : depth;
      gfx_animation_kill_by_tag(&tag);
      tag = (uintptr_t)&xmb->submenu_progress;
      gfx_animation_kill_by_tag(&tag);
      xmb->submenu_progress = 1;
      xmb->submenu_reversing = false;
      xmb->x = xmb->icon_size * (xmb->use_ps3_layout ? 1.1f : 0.7f)
            * -(float)(view_depth > 1 ? 2 : 0);
   }
}

static void xmb_list_switch_horizontal_list(xmb_handle_t *xmb,
      bool horizontal_animation,
      unsigned animation_horizontal_highlight)
{
   unsigned j;
   uintptr_t tag = (uintptr_t)&xmb->horizontal_list;
   size_t list_size = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL)
         + xmb->system_tab_end;

   /* One owner for built-in and playlist category highlights. */
   gfx_animation_kill_by_tag(&tag);
   for (j = 0; j <= list_size; j++)
   {
      gfx_animation_ctx_entry_t entry = {0};
      float ia           = xmb->categories_passive_alpha;
      float iz           = xmb->categories_passive_zoom;
      xmb_node_t *node   = xmb_get_node(xmb, j);

      if (!node)
         continue;

      if (j == xmb->categories_active_idx)
      {
         ia              = xmb->categories_active_alpha;
         iz              = xmb->categories_active_zoom;
      }

      if (     !xmb->allow_horizontal_animation
            || !horizontal_animation)
      {
         node->alpha = ia;
         node->zoom  = iz;
         continue;
      }

      /* Horizontal icon highlight animation */
      entry.target_value = ia;
      entry.subject      = &node->alpha;
      entry.tag          = tag;
      entry.cb           = NULL;

      switch (animation_horizontal_highlight)
      {
         default: /* a value out of range in the config file */
         case 0:
            entry.duration     = XMB_DELAY;
            entry.easing_enum  = EASING_OUT_QUAD;
            break;
         case 1:
            entry.duration     = XMB_DELAY + (XMB_DELAY / 2);
            entry.easing_enum  = EASING_IN_SINE;
            break;
         case 2:
            entry.duration     = XMB_DELAY * 2;
            entry.easing_enum  = EASING_OUT_BOUNCE;
            break;
      }

      gfx_animation_push(&entry);

      entry.target_value = iz;
      entry.subject      = &node->zoom;

      gfx_animation_push(&entry);
   }
}

/* A NULL item only looks up the current tab. The saved strings outlive
 * both the horizontal list and the selection buffer. */
static xmb_tab_selection_t *xmb_tab_selection_get(
      xmb_handle_t *xmb, const struct menu_row *item)
{
   unsigned i;
   unsigned system_tab = xmb_get_system_tab(xmb,
         (unsigned)xmb->categories_selection_ptr);
   const char *category = "";
   xmb_tab_selection_t **slot = NULL;
   xmb_tab_selection_t *saved;
   const char *path, *label;
   size_t path_size, label_size;
   bool path_changed, label_changed;

   if (system_tab == UINT_MAX)
   {
      size_t horizontal = xmb->categories_selection_ptr - xmb->system_tab_end - 1;
      if (horizontal >= xmb->horizontal_list.size)
         return NULL;
      category = xmb->horizontal_list.list[horizontal].path;
      if (!category)
         return NULL;
   }
   for (i = 0; i < XMB_TAB_MAX_LENGTH; i++)
   {
      saved = xmb->tab_selection[i];
      if (!saved || (saved->system_tab == system_tab
            && string_is_equal((const char*)(saved + 1), category)))
      {
         slot = &xmb->tab_selection[i];
         break;
      }
   }
   if (!slot || !item)
      return slot ? *slot : NULL;

   saved = *slot;
   path = item->path ? item->path : "";
   label = item->label ? item->label : "";
   path_changed = !saved || !string_is_equal(saved->path, path);
   label_changed = !saved || !string_is_equal(saved->label, label);
   if (!path_changed && !label_changed)
      return saved;

   /* Grow the path and label from opposite ends of the same space so
    * changing one leaves the other in place while both still fit. */
   path_size = strlen(path) + 1;
   label_size = strlen(label) + 1;
   if (path_size > SIZE_MAX - label_size)
      return NULL;
   if (!saved || path_size + label_size > saved->capacity)
   {
      size_t category_size = strlen(category) + 1;
      size_t capacity = path_size + label_size;
      bool create = !saved;
      xmb_tab_selection_t *grown;
      if (saved && saved->capacity <= SIZE_MAX / 2)
         capacity = MAX(capacity, saved->capacity * 2);
      if (category_size > SIZE_MAX - sizeof(*saved)
            || capacity > SIZE_MAX - sizeof(*saved) - category_size)
         return NULL;
      grown = (xmb_tab_selection_t*)realloc(saved,
            sizeof(*saved) + category_size + capacity);
      if (!grown)
         return NULL;
      if (create)
         memcpy(grown + 1, category, category_size);
      *slot = saved = grown;
      saved->system_tab = system_tab;
      saved->capacity = capacity;
      saved->path = (char*)(saved + 1) + category_size;
      label_changed = true;
   }
   if (path_changed)
      memcpy(saved->path, path, path_size);
   if (label_changed)
   {
      saved->label = saved->path + saved->capacity - label_size;
      memcpy(saved->label, label, label_size);
   }
   return saved;
}

static void xmb_tab_remember_selection(xmb_handle_t *xmb,
      const menu_rows_t *list, size_t selection)
{
   xmb_tab_selection_t *saved;
   if (!list || selection >= list->size)
      return;
   saved = xmb_tab_selection_get(xmb, &list->list[selection]);
   if (!saved)
      return;
   saved->selection = selection;
   saved->type      = list->list[selection].type;
}

static void xmb_tab_set_selection(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   xmb_tab_selection_t *saved = xmb ? xmb_tab_selection_get(xmb, NULL) : NULL;
   size_t i, selection;

   if (!saved || !list || !list->size)
      return;
   selection = menu_entries_restorable_selection(list, saved->selection);
   /* Prefer the old position when duplicate content is present. */
   for (i = 0; i < list->size; i++)
   {
      size_t candidate = (i == 0) ? selection
            : ((i <= selection) ? i - 1 : i);
      if (list->list[candidate].type == saved->type
            && string_is_equal(list->list[candidate].path, saved->path)
            && string_is_equal(list->list[candidate].label, saved->label))
      {
         selection = candidate;
         break;
      }
   }
   menu_st->selection_ptr = selection;
}

static void xmb_populate_dynamic_icons(xmb_handle_t *xmb)
{
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
      return;

   /* Used when the displayed list changes (new playlist pushed or
    * context reset): wipe the per-node icon textures and path_data so
    * the render dispatcher will lazily re-resolve and re-load them for
    * currently-visible entries, under its per-frame cap. Doing the
    * path resolution upfront for every visible entry here would cost
    * one path_is_valid syscall per entry (or up to seven per entry with
    * playlist_allow_non_png enabled, due to the .png/.jpg/.jpeg/.bmp/
    * .tga/.webp/.webm fallback chain in gfx_thumbnail_update_path) — enough to
    * blow a frame budget on the populate frame. */
   xmb_unload_icon_thumbnail_textures(xmb);

   if (     xmb->is_playlist
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB))
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB))
         && !string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB)))
      xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_ICONS;
}

static void xmb_list_switch(xmb_handle_t *xmb)
{
   gfx_animation_ctx_entry_t anim_entry;
   settings_t *settings             = config_get_ptr();
   struct menu_state *menu_st       = menu_state_get_ptr();
   menu_list_t *menu_list           = menu_st->entries.list;
   menu_rows_t *selection_buf       = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t selection                 = 0;
   int dir                          = -1;
   unsigned remember_selection_type = settings->uints.menu_remember_selection;
   unsigned xmb_system_tab          = xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr);
   bool xmb_main_tab_selected       = false;
   bool horizontal_animation        = settings->bools.menu_horizontal_animation && xmb->allow_horizontal_animation;
   int list_delta                   = 0;
   unsigned animation_horizontal_highlight
                                    = settings->uints.menu_xmb_animation_horizontal_highlight;

   if (xmb->categories_selection_ptr > xmb->categories_selection_ptr_old)
      dir = 1;

   list_delta = (int)xmb->categories_selection_ptr
         - (int)xmb->categories_selection_ptr_old;

   xmb->categories_active_idx += dir;

   if (     (xmb_system_tab == XMB_SYSTEM_TAB_MAIN)
         || (xmb_system_tab == XMB_SYSTEM_TAB_SETTINGS))
      xmb_main_tab_selected = true;

   /* Restore last selection per tab */
   if (      (remember_selection_type == MENU_REMEMBER_SELECTION_ALWAYS)
         || ((remember_selection_type == MENU_REMEMBER_SELECTION_PLAYLISTS) && (xmb->is_playlist))
         || ((remember_selection_type == MENU_REMEMBER_SELECTION_MAIN) && (xmb_main_tab_selected)))
      xmb_tab_set_selection(xmb);

   /* Sorted rows need their display positions even on the first visit,
    * before this tab has a remembered selection. Reflow only once. */
   xmb_selection_pointer_changed(xmb, false);

   /* Selection needs to be taken after tab restore */
   selection = menu_st->selection_ptr;

   xmb_list_switch_horizontal_list(xmb, horizontal_animation,
         animation_horizontal_highlight);

   /* Horizontal tab icon scroll */
   if (horizontal_animation)
   {
      uintptr_t cat_tag       = (uintptr_t)&xmb->categories_x_pos;

      anim_entry.duration     = XMB_DELAY;
      anim_entry.target_value = xmb->icon_spacing_horizontal * -(float)xmb->categories_selection_ptr;
      anim_entry.subject      = &xmb->categories_x_pos;
      anim_entry.easing_enum  = XMB_EASING_XY;
      anim_entry.tag          = cat_tag;
      anim_entry.cb           = NULL;

      /* Kill any in-flight tween on categories_x_pos before pushing a
       * new one. gfx_animation_push appends rather than replaces, so
       * rapid left/right input would otherwise stack two or more tweens
       * that fight each frame over the same float (last-write-wins in
       * iteration order) and the visible settled position would depend
       * on which one happens to be appended last. Tagging the tween
       * and killing prior ones makes back-to-back transitions atomic
       * and gives a reliable "settled" predicate for callers that want
       * to know when the horizontal scroll is done. */
      gfx_animation_kill_by_tag(&cat_tag);

      if (anim_entry.subject)
         gfx_animation_push(&anim_entry);
   }
   else
   {
      /* Direct-set path: also kill any in-flight tween so it doesn't
       * clobber the assignment on the next animation tick. This matters
       * when menu_horizontal_animation was toggled off while a previous
       * tween was still running. */
      uintptr_t cat_tag       = (uintptr_t)&xmb->categories_x_pos;
      gfx_animation_kill_by_tag(&cat_tag);
      xmb->categories_x_pos = xmb->icon_spacing_horizontal * -(float)xmb->categories_selection_ptr;
   }

   /* Check if we are to have horizontal animations. */
   if (horizontal_animation)
      xmb_list_switch_new(xmb, selection_buf, list_delta, selection);

   xmb->categories_active_idx_old = (unsigned)xmb->categories_selection_ptr;

   if (     gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
   {
      xmb_unload_thumbnail_textures(xmb);

      if (xmb->is_playlist || xmb->is_explore_list)
      {
         xmb_set_thumbnail_content(xmb, NULL);
         xmb_update_thumbnail_image(xmb);
      }
   }
}

static void xmb_list_open_horizontal_list(xmb_handle_t *xmb, bool animate)
{
   unsigned j;
   uintptr_t tag = (uintptr_t)&xmb->horizontal_list;
   size_t list_size = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL) + xmb->system_tab_end;

   gfx_animation_kill_by_tag(&tag);
   for (j = 0; j <= list_size; j++)
   {
      gfx_animation_ctx_entry_t anim_entry = {0};
      float ia                = 0;
      float iz                = j == xmb->categories_active_idx
            ? xmb->categories_active_zoom : xmb->categories_passive_zoom;
      xmb_node_t *node        = xmb_get_node(xmb, j);

      if (!node)
         continue;

      if (j == xmb->categories_active_idx)
         ia                   = xmb->categories_active_alpha;
      else if (xmb->depth <= 1 || xmb->context_active)
         ia                   = xmb->categories_passive_alpha;

      if (animate)
      {
         anim_entry.duration     = XMB_DELAY;
         anim_entry.target_value = ia;
         anim_entry.subject      = &node->alpha;
         anim_entry.easing_enum  = XMB_EASING_ALPHA;
         anim_entry.tag          = tag;
         anim_entry.cb           = NULL;

         gfx_animation_push(&anim_entry);
         anim_entry.target_value = iz;
         anim_entry.subject      = &node->zoom;
         gfx_animation_push(&anim_entry);
      }
      else
      {
         node->alpha = ia;
         node->zoom  = iz;
      }
   }
}

/* Each built-in drawing belongs to either the core or the playlist cache. */
struct xmb_mono_art
{
   size_t index;
   gfx_surface_t *surface;
};

static void xmb_free_playlist_art(xmb_handle_t *xmb)
{
   while (xmb->playlist_art_count)
      gfx_surface_free(xmb->playlist_art[--xmb->playlist_art_count].surface);
   free(xmb->playlist_art);
   xmb->playlist_art = NULL;
}

static void xmb_context_destroy_horizontal_list(xmb_handle_t *xmb)
{
   unsigned i;
   size_t list_size = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL);

   for (i = 0; i < list_size; i++)
   {
      const char *path = NULL;
      xmb_node_t *node = xmb_get_userdata_from_horizontal_list(xmb, i);

      if (!node)
         continue;
      if (!(path = xmb->horizontal_list.list[i].path))
         continue;
      if (string_ends_with_size(path, ".lpl", strlen(path), STRLEN_CONST(".lpl")))
      {
         xmb_node_free_icons(node);
      }
   }
   xmb_free_playlist_art(xmb);
}

/* Saved views use the localized prefix for sorting, but display the
 * complete title after it, including dots and further separators. */
static void xmb_set_view_name(menu_rows_t *list, size_t i)
{
   struct menu_row *item = &list->list[i];
   char *sep = item->path ? strstr(item->path, ": ") : NULL;
   if (!sep)
      return;
   /* A suffix in the list's string store has the same lifetime as
    * the row. Otherwise the list needs its own copy. */
   if (!item->alt && menu_string_store_has(list->strings, item->path))
      item->alt = sep + 2;
   else
      menu_rows_set_alt_at_offset(list, i, sep + 2);
}

static void xmb_prepare_horizontal_nodes(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   size_t i;
   for (i = 0; i < xmb->horizontal_list.size; i++)
      xmb_node_allocate_userdata(xmb, (unsigned)i);
}

#if defined(_MSC_VER) && _MSC_VER == 1400
/* VC8's P2 optimizer crashes here in /O2 Griffin builds. Keep this
 * cold playlist setup out of that optimizer, as for dialog setup. */
#pragma optimize("", off)
#endif
static void xmb_init_horizontal_list(xmb_handle_t *xmb)
{
   settings_t *settings = config_get_ptr();
   menu_rows_t *list    = &xmb->horizontal_list;
   bool truncate        = settings->bools.ozone_truncate_playlist_name;
   bool sort            = truncate && settings->bools.ozone_sort_after_truncate_playlist_name;
   size_t i;

   if (!*settings->paths.directory_playlist)
      return;
   menu_displaylist_horizontal_playlists(list, settings,
         xmb_prepare_horizontal_nodes, xmb);

   for (i = 0; i < list->size; i++)
   {
      if (!sort && list->list[i].type == MENU_EXPLORE_TAB)
         xmb_set_view_name(list, i);
      else
         menu_displaylist_set_playlist_name(list, i, truncate, false);
   }
   if (sort && list->size)
   {
      menu_rows_sort_on_alt(list);
      for (i = 0; i < list->size; i++)
         if (list->list[i].type == MENU_EXPLORE_TAB)
            xmb_set_view_name(list, i);
   }
}

#if defined(_MSC_VER) && _MSC_VER == 1400
#pragma optimize("", on)
#endif

static void xmb_toggle_horizontal_list(xmb_handle_t *xmb)
{
   unsigned i;
   uintptr_t tag = (uintptr_t)&xmb->horizontal_list;
   size_t list_size = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL) + xmb->system_tab_end;

   gfx_animation_kill_by_tag(&tag);
   for (i = 0; i <= list_size; i++)
   {
      xmb_node_t *node = xmb_get_node(xmb, i);

      if (!node)
         continue;

      node->alpha      = 0;
      node->zoom       = xmb->categories_passive_zoom;

      if (i == xmb->categories_active_idx)
      {
         node->alpha   = xmb->categories_active_alpha;
         node->zoom    = xmb->categories_active_zoom;
      }
      else if (xmb->depth <= 1)
         node->alpha   = xmb->categories_passive_alpha;
   }
}

static enum menu_art_style xmb_system_style(void)
{
   switch (config_get_ptr()->uints.menu_xmb_theme)
   {
      case XMB_ICON_THEME_FLATUI:
      case XMB_ICON_THEME_FLATUX:
         return MENU_ART_FLAT;
      case XMB_ICON_THEME_RETROSYSTEM:
      case XMB_ICON_THEME_SYSTEMATIC:
      case XMB_ICON_THEME_DAITE:
         return MENU_ART_HARDWARE;
      case XMB_ICON_THEME_PIXEL:
      case XMB_ICON_THEME_DOTART:
         return MENU_ART_SPRITE;
      default:
         return MENU_ART_SILVER;
   }
}

XMB_NOINLINE static bool xmb_mono_submit(struct gfx_mono_work *work,
      gfx_surface_t **slot, unsigned side, bool rgba, size_t count)
{
   struct texture_image img = {0};
   if (!side)
      return false;
   img.width = img.height = side;
   img.pixels = work->pixels;
   img.supports_rgba = rgba;
   return menu_icon_submit(gfx_surface_still(slot, gfx_display_texture_filter()),
         &img, count);
}

static bool xmb_mono_submit_icon(struct gfx_mono_work *work,
      gfx_surface_t **slot, size_t id, bool rgba, size_t count)
{
   unsigned side = xmb_mono_draw_icon(work, id, menu_icon_limit(count));
   return xmb_mono_submit(work, slot, side, rgba, count);
}

static bool xmb_mono_upload(struct gfx_mono_work *work,
      gfx_surface_t **slot, const char *name, size_t len, bool rgba, size_t count)
{
   return work && xmb_mono_submit(work, slot,
         xmb_mono_render(work, name, len, menu_icon_limit(count)), rgba, count);
}

/* System art uploads finish before the next monochrome rasterization.
 * Keep the separately owned scratch for callers without a fitting canvas. */
static bool xmb_upload_system_art(struct gfx_mono_work *mono, gfx_surface_t **slot,
      unsigned id, enum menu_art_style style, uint32_t **scratch, size_t count)
{
   if (mono && MENU_ART_SIZE <= GFX_MONO_SIDE)
   {
      uint32_t *pixels = mono->pixels;
      return menu_core_art_upload(slot, id, style, &pixels, count);
   }
   return menu_core_art_upload(slot, id, style, scratch, count);
}

/* Keep exact variants ahead of their parent system. Only match the
 * playlist part of a core label, never a partial name or a menu action. */
static size_t xmb_core_mono_index(const char *display, unsigned platform)
{
   const char *alias, *suffix;
   size_t i;
   if (string_is_empty(display))
      return ARRAY_SIZE(xmb_mono_icons);

   alias = menu_core_playlist_alias(display);
   if (alias)
   {
      i = xmb_mono_find_png(alias, strlen(alias), false);
      if (i < ARRAY_SIZE(xmb_mono_icons))
         return i;
   }

   if (isupper((unsigned char)display[0]) || isdigit((unsigned char)display[0]))
   {
      i = xmb_mono_find_png(display, strlen(display), false);
      if (i < ARRAY_SIZE(xmb_mono_icons))
         return i;
      suffix = strstr(display, " (");
      if (suffix)
      {
         i = xmb_mono_find_png(display, (size_t)(suffix - display), false);
         if (i < ARRAY_SIZE(xmb_mono_icons))
            return i;
      }
   }
   if (!platform)
   {
      const char *family = menu_core_family(display);
      return family ? xmb_mono_find(family) : ARRAY_SIZE(xmb_mono_icons);
   }
   if (platform == MENU_PLATFORM_AUDIO && string_starts_with_size(display,
            "Internet Radio", STRLEN_CONST("Internet Radio")))
      return xmb_mono_find("~core-RADIO");
   return menu_mono_index(platform);
}

/* Equal paths can still have different platform-specific details. */
static XMB_NOINLINE struct xmb_mono_art *xmb_match_mono_art(
      struct xmb_mono_art *art, size_t count, size_t id)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      size_t other = art[i].index;
      if (xmb_mono_icons[other].start == xmb_mono_icons[id].start
            && xmb_mono_icons[other].count == xmb_mono_icons[id].count
            && (other == id || menu_mono_detail_for(xmb_mono_name(other)) ==
                  menu_mono_detail_for(xmb_mono_name(id))))
         return &art[i];
   }
   return NULL;
}

/* Core slots are append-only until context teardown. Rows store the
 * slot number so growing the array never invalidates a draw lookup. */
static struct xmb_mono_art *xmb_find_mono_art(xmb_handle_t *xmb,
      size_t id, bool core)
{
   size_t count = xmb->mono_core_count;
   struct xmb_mono_art *playlist;
   struct xmb_mono_art *slot = xmb_match_mono_art(xmb->mono_core_icons,
         count, id);
   if (slot)
      return slot;
   playlist = xmb_match_mono_art(xmb->playlist_art, xmb->playlist_art_count, id);
   if (!core)
      return playlist;

   if (!(count % 16))
   {
      struct xmb_mono_art *icons = (struct xmb_mono_art*)realloc(
            xmb->mono_core_icons, (count + 16) * sizeof(*icons));
      if (!icons)
         return NULL;
      xmb->mono_core_icons = icons;
   }
   slot = &xmb->mono_core_icons[xmb->mono_core_count++];
   slot->index = id;
   slot->surface = playlist ? playlist->surface : NULL;
   /* Core rows survive playlist refreshes. Transfer ownership while
    * existing playlist nodes keep borrowing the surface. */
   if (playlist)
      *playlist = xmb->playlist_art[--xmb->playlist_art_count];
   return slot;
}

static void xmb_bind_core_art(xmb_handle_t *xmb, const menu_rows_t *list)
{
   struct gfx_mono_work *work = NULL;
   uint32_t *scratch = NULL;
   bool rgba = gfx_surface_wants_rgba();
   size_t i;
   if (!xmb->use_monochrome)
   {
      menu_core_art_bind(&xmb->core_art, list,
            xmb_set_core_platform, xmb_system_style());
      return;
   }

   xmb->core_art.pending = false;
   if (xmb->core_art.style != MENU_ART_SILVER)
      menu_core_art_free(&xmb->core_art);
   xmb->core_art.style = MENU_ART_SILVER;
   if (!list)
      return;
   for (i = 0; i < list->size; i++)
   {
      const struct menu_row *row = &list->list[i];
      xmb_node_t *node = (xmb_node_t*)row->userdata;
      unsigned platform;
      size_t id;
      if (!node || !menu_core_art_row(row->type))
         continue;
      platform = menu_core_platform(row->alt);
      id = xmb_core_mono_index(row->alt, platform);
      if (id < ARRAY_SIZE(xmb_mono_icons))
      {
         size_t old_count = xmb->mono_core_count;
         struct xmb_mono_art *art = xmb_find_mono_art(xmb, id, true);
         if (!art)
            goto platform_fallback;
         if (!GFX_SURFACE_HANDLE(art->surface) && !work)
            work = (struct gfx_mono_work*)malloc(sizeof(*work));
         if (GFX_SURFACE_HANDLE(art->surface) ||
               (work && xmb_mono_submit_icon(work, &art->surface, id, rgba,
                     MAX(list->size, xmb->mono_core_count) + xmb->playlist_art_count)))
         {
            node->core_platform = MENU_PLATFORM_COUNT
                  + (unsigned)(art - xmb->mono_core_icons);
            continue;
         }
         if (old_count != xmb->mono_core_count)
         {
            gfx_surface_free(art->surface);
            xmb->mono_core_count = old_count;
         }
      }
platform_fallback:
      node->core_platform = platform;
      if (platform && !GFX_SURFACE_HANDLE(xmb->core_art.icons[platform]))
         xmb_upload_system_art(work, &xmb->core_art.icons[platform],
               platform, MENU_ART_SILVER, &scratch, list->size);
   }
   free(scratch);
   free(work);
}

static MENU_ICON_GCC_SIZE bool xmb_bind_playlist_art(xmb_handle_t *xmb,
      gfx_surface_t **slot, bool *borrowed, struct gfx_mono_work *mono,
      const char *name, size_t len, bool rgba, size_t count)
{
   size_t i, id;
   struct xmb_mono_art *shared;
   if (!mono)
      return false;
   if (!xmb->playlist_art)
      return xmb_mono_upload(mono, slot, name, len, rgba, count);
   id = xmb_mono_find_len(name, len);
   /* Pointer and keyboard art have dedicated renderers outside the table. */
   if (id == ARRAY_SIZE(xmb_mono_icons))
      return xmb_mono_upload(mono, slot, name, len, rgba, count);
   shared = xmb_find_mono_art(xmb, id, false);
   if (shared && GFX_SURFACE_HANDLE(shared->surface))
   {
      gfx_surface_free(*slot);
      *slot = shared->surface;
      *borrowed = true;
      return true;
   }
   if (!xmb_mono_submit_icon(mono, slot, id, rgba, count))
      return false;
   i = xmb->playlist_art_count++;
   xmb->playlist_art[i].index = id;
   xmb->playlist_art[i].surface = *slot;
   *borrowed = true;
   return true;
}

/* Unknown playlists can still supply their own files. If neither a
 * drawing nor a file exists, use the theme's generic artwork. Return
 * true only when the slot borrows the fixed texture. */
static bool xmb_playlist_file(struct gfx_mono_work *mono, gfx_surface_t **slot,
      gfx_surface_t *generic, char dir[PATH_MAX_LENGTH], const char *name,
      const char *fallback, bool rgba, size_t count)
{
   char path[PATH_MAX_LENGTH];
   if (!dir[0])
      fill_pathname_application_special(dir, PATH_MAX_LENGTH,
            APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_ICONS);
   fill_pathname_join_special(path, dir, name, sizeof(path));
   if (!path_is_valid(path))
   {
      if (mono && GFX_SURFACE_HANDLE(generic))
      {
         gfx_surface_free(*slot);
         *slot = generic;
         return true;
      }
      if (xmb_mono_upload(mono, slot, fallback, 0, rgba, count))
         return false;
      fill_pathname_join_special(path, dir, fallback, sizeof(path));
   }
   gfx_surface_submit_path(gfx_surface_still(slot,
         gfx_display_texture_filter()), path, rgba);
   return false;
}

/* Before any uploads, borrow the empty playlist cache as a set of
 * drawing indices. Use the same geometry and detail comparison as
 * the real cache. Unknown files still reserve one slot each. */
static size_t xmb_playlist_art_count(const menu_rows_t *list,
      struct xmb_mono_art *art, struct xmb_mono_art *cores, size_t core_count)
{
   size_t i, unique = 0, count = core_count;
   for (i = 0; i < list->size; i++)
   {
      const char *path = list->list[i].path;
      char sysname[NAME_MAX_LENGTH];
      char filename[NAME_MAX_LENGTH + sizeof("-content.png")];
      unsigned content;
      if (!path || !string_ends_with_size(path, ".lpl", strlen(path),
               STRLEN_CONST(".lpl")))
         continue;
      fill_pathname(sysname, path_basename(path), "", sizeof(sysname));
      for (content = 0; content < 2; content++)
      {
         size_t len = fill_pathname_join_delim(filename, sysname,
               content ? FILE_PATH_CONTENT_BASENAME : "png",
               content ? '-' : '.', sizeof(filename));
         size_t id = xmb_mono_find_len(filename, len);
         if (id < ARRAY_SIZE(xmb_mono_icons))
         {
            if (xmb_match_mono_art(art, unique, id)
                  || xmb_match_mono_art(cores, core_count, id))
               continue;
            art[unique++].index = id;
         }
         count++;
      }
   }
   return count;
}

static void xmb_context_reset_horizontal_list(xmb_handle_t *xmb)
{
   unsigned i;
   uint32_t *scratch = NULL;
   enum menu_art_style style = xmb_system_style();
   bool need_mono = xmb->use_monochrome;
   bool custom = !need_mono
         && config_get_ptr()->uints.menu_xmb_theme == XMB_ICON_THEME_CUSTOM;
   struct gfx_mono_work *mono = NULL;
   char iconpath[PATH_MAX_LENGTH];
   bool supports_rgba               = gfx_surface_wants_rgba();
   int depth                        = 1;
   size_t list_size                 = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL);
   /* Budget both slots even if the sharing table cannot be allocated. */
   size_t art_count                 = 2 * list_size + xmb->mono_core_count;
   uintptr_t tag                    = (uintptr_t)&xmb->x;
   uintptr_t cat_tag                = (uintptr_t)&xmb->categories_x_pos;

   iconpath[0] = '\0';
   gfx_animation_kill_by_tag(&tag);
   /* Also kill tweens on categories_x_pos: a pending tween would
    * otherwise clobber the direct assignment below on the next
    * animation tick. */
   gfx_animation_kill_by_tag(&cat_tag);

   xmb->categories_x_pos           = xmb->icon_spacing_horizontal * -(float)xmb->categories_selection_ptr;

   if (xmb->depth > 1)
      depth++;

   xmb->x                          = xmb->icon_size * (xmb->use_ps3_layout ? 1.1f : 0.7f) * -(depth * 2 - 2);

   xmb_free_playlist_art(xmb);
   menu_playlist_index_begin(&xmb->playlist_node_index, list_size);

   for (i = 0; i < list_size; i++)
   {
      const char *path = NULL;
      xmb_node_t *node = xmb_get_userdata_from_horizontal_list(xmb, i);

      if (!node)
         if (!(node = xmb_node_allocate_userdata(xmb, i)))
            continue;

      if (!(path = xmb->horizontal_list.list[i].path))
         continue;

      if (string_ends_with_size(path, ".lpl", strlen(path), STRLEN_CONST(".lpl")))
      {
         char sysname[NAME_MAX_LENGTH];
         char filename[NAME_MAX_LENGTH + sizeof("-content.png")];
         size_t filename_len;

         xmb_node_detach_icons(node);
         if (need_mono)
         {
            mono = (struct gfx_mono_work*)malloc(sizeof(*mono));
            /* Two drawings per playlist, bounded by the contour table. */
            if (mono && list_size > 1)
            {
               size_t capacity = ARRAY_SIZE(xmb_mono_icons);
               if (list_size <= capacity / 2)
                  capacity = list_size * 2;
               xmb->playlist_art = (struct xmb_mono_art*)malloc(
                     capacity * sizeof(*xmb->playlist_art));
               /* Skip the extra pass unless sharing could raise the tier. */
               if (xmb->playlist_art && menu_icon_limit(art_count) < menu_icon_limit(0))
                  art_count = xmb_playlist_art_count(&xmb->horizontal_list,
                        xmb->playlist_art, xmb->mono_core_icons, xmb->mono_core_count);
            }
            need_mono = false;
         }

         menu_playlist_index_add(&xmb->playlist_node_index, &xmb->horizontal_list, i);

         fill_pathname(sysname, path_basename(path), "", sizeof(sysname));
         filename_len = fill_pathname_join_delim(filename, sysname,
               "png", '.', sizeof(filename));
         if (!xmb_bind_playlist_art(xmb, &node->icon, &node->borrowed_icon,
                  mono, filename, filename_len, supports_rgba, art_count)
               && (custom || !xmb_upload_system_art(mono, &node->icon,
                     menu_playlist_icon_id(sysname), style, &scratch, list_size)))
            node->borrowed_icon = xmb_playlist_file(mono, &node->icon,
                  xmb->textures.list[XMB_TEXTURE_DEFAULT], iconpath,
                  filename, "default.png", supports_rgba, art_count);

         filename_len = fill_pathname_join_delim(filename, sysname,
               FILE_PATH_CONTENT_BASENAME, '-', sizeof(filename));
         if (!xmb_bind_playlist_art(xmb, &node->content_icon, &node->borrowed_content,
                  mono, filename, filename_len, supports_rgba, art_count))
            node->borrowed_content = xmb_playlist_file(mono, &node->content_icon,
                  xmb->textures.list[XMB_TEXTURE_DEFAULT_CONTENT], iconpath,
                  filename, "default-content.png", supports_rgba, art_count);
      }
   }

   free(mono);
   free(scratch);
   xmb_toggle_horizontal_list(xmb);
}

static void xmb_refresh_horizontal_list(xmb_handle_t *xmb)
{
   struct menu_state *menu_st = menu_state_get_ptr();

   xmb_context_destroy_horizontal_list(xmb);

   /* Invalidate row indices before replacing the horizontal list. */
   xmb->playlist_node_index.count = 0;
   xmb_free_list_nodes(&xmb->horizontal_list, false);
   menu_rows_deinitialize(&xmb->horizontal_list);

   menu_st->flags |=  MENU_ST_FLAG_PREVENT_POPULATE;

   xmb_init_horizontal_list(xmb);

   xmb_context_reset_horizontal_list(xmb);
}

static void xmb_refresh_system_tabs_list(xmb_handle_t *xmb)
{
   settings_t *settings = config_get_ptr();

   xmb->system_tab_end                = 0;
   xmb->tabs[xmb->system_tab_end]     = XMB_SYSTEM_TAB_MAIN;

   if (      settings->bools.menu_content_show_settings
         && !settings->bools.kiosk_mode_enable)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_SETTINGS;

   if (settings->bools.menu_content_show_favorites_first)
   {
      if (settings->bools.menu_content_show_favorites)
         xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_FAVORITES;
      if (settings->bools.menu_content_show_history && settings->bools.history_list_enable)
         xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_HISTORY;
   }
   else
   {
      if (settings->bools.menu_content_show_history && settings->bools.history_list_enable)
         xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_HISTORY;
      if (settings->bools.menu_content_show_favorites)
         xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_FAVORITES;
   }

#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   if (settings->bools.menu_content_show_images && settings->bools.history_list_enable)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_IMAGES;
#endif

   if (settings->bools.menu_content_show_music && settings->bools.history_list_enable)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_MUSIC;

#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   if (settings->bools.menu_content_show_video && settings->bools.history_list_enable)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_VIDEO;
#endif

#ifdef HAVE_NETWORKING
   if (settings->uints.menu_content_show_netplay == MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_NETPLAY;
#endif

   if (      settings->uints.menu_content_show_add_entry == MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB
         && !settings->bools.kiosk_mode_enable)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_ADD;

#if defined(HAVE_DYNAMIC)
   if (     settings->uints.menu_content_show_contentless_cores
         != MENU_CONTENTLESS_CORES_DISPLAY_NONE)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_CONTENTLESS_CORES;
#endif

#if defined(HAVE_LIBRETRODB)
   if (settings->bools.menu_content_show_explore)
      xmb->tabs[++xmb->system_tab_end] = XMB_SYSTEM_TAB_EXPLORE;
#endif
}

/* Resolve the two side panels on release. No tracking while scrolling. */
static int xmb_drop_side_image(xmb_handle_t *xmb, const struct menu_file_drop *drop,
      bool include_empty)
{
   settings_t *settings = config_get_ptr();
   gfx_thumbnail_path_data_t *path = menu_state_get_ptr()->thumbnail_path_data;
   float icon = xmb->icon_size;
   float width = VIDEO_SCALE_W(xmb->last_dims);
   float height = VIDEO_SCALE_H(xmb->last_dims);
   float scale = settings->uints.menu_xmb_thumbnail_scale_factor / 100.0f;
   float rw = width - icon * 0.25f - xmb->margins_screen_left * xmb->scale_mod[5]
         - 5 * xmb->icon_spacing_horizontal;
   bool stacked = xmb->use_ps3_layout && settings->bools.menu_xmb_vertical_thumbnails;
   bool right, left;
   unsigned i;
   if (!path || !xmb->fullscreen_thumbnails_available || xmb->show_fullscreen_thumbnails
         || xmb->show_screensaver || menu_media_view(&xmb->media)->settings_preview
         || ((xmb->is_quick_menu || xmb->is_state_slot) && *xmb->savestate_thumbnail_file_path)
         || menu_input_dialog_get_display_kb())
      return -1;
   right = xmb->show_thumbnails && gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_RIGHT)
         && (xmb->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE || include_empty);
   left = gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_LEFT)
         && (xmb->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE || include_empty);
   for (i = 0; i < 2; i++)
   {
      float w = rw, h = height - xmb->margins_screen_top - icon;
      float x = width - icon * 0.25f - rw, y = xmb->margins_screen_top + icon / 1.5f;
      bool centre = settings->bools.menu_thumbnail_background_enable;
      if ((i && !left) || (!i && !right) || (!xmb->use_ps3_layout && !i && left)
            || (stacked && !xmb->show_thumbnails))
         continue;
      if (stacked && left && right)
      {
         h = (height - xmb->margins_title_top - 0.75f * icon) * 0.5f;
         y = xmb->margins_title_top + icon * 0.25f + h * (1.0f - scale) * 0.5f;
         if (i)
            y += h + icon / 8.0f;
         centre = true;
      }
      else if (!xmb->use_ps3_layout || (i && !stacked))
      {
         bool icons = settings->uints.menu_icon_thumbnails != 0;
         float offset = (settings->uints.menu_xmb_current_menu_icon != XMB_CURRENT_MENU_ICON_NORMAL && !icons)
               ? 0.0f : icon * (!xmb->use_ps3_layout ? 1.25f : (icons ? 2.05f : 1.5f));
         w = floorf(icon * (xmb->use_ps3_layout ? 3.3f : 2.0f));
         x = xmb->use_ps3_layout ? icon / 4.0f : 0.0f;
         h -= MAX(xmb->margins_title_bottom, -icon / 5.0f) + offset;
         y += offset;
         if (h <= icon)
            continue;
      }
      x += w * (1.0f - scale) * 0.5f;
      if ((!include_empty || (i ? xmb->thumbnails.left.status : xmb->thumbnails.right.status)
               == GFX_THUMBNAIL_STATUS_MISSING)
            && w > 0 && h > 0 && menu_drop_hits_thumbnail(drop,
               i ? &xmb->thumbnails.left : &xmb->thumbnails.right, x, y,
               VIDEO_SCALE_PACK((unsigned)(w * scale), (unsigned)(h * scale)),
               centre ? GFX_THUMBNAIL_ALIGN_CENTRE : GFX_THUMBNAIL_ALIGN_TOP))
      {
         if (gfx_thumbnail_update_path(path, i ? GFX_THUMBNAIL_LEFT : GFX_THUMBNAIL_RIGHT)
               && menu_thumbnail_replace(drop, i ? path->left_path : path->right_path, path))
            xmb_refresh_thumbnail_image(xmb, path->playlist_index, MENU_THUMBNAIL_REFRESH_CONTENT);
         return 0;
      }
   }
   return -1;
}

static int xmb_environ(enum menu_environ_cb type, void *data, void *userdata)
{
   xmb_handle_t *xmb     = (xmb_handle_t*)userdata;

   if (!xmb)
      return -1;

   switch (type)
   {
      case MENU_ENVIRON_SET_WALLPAPER:
         xmb_set_wallpaper(xmb, (const char*)data, false);
         return 0;
      case MENU_ENVIRON_DROP_HIT_ENTRY:
         {
            const struct menu_drop_row *row = (const struct menu_drop_row*)data;
            size_t selection = menu_state_get_ptr()->selection_ptr;
            float y = xmb_item_y(xmb, (int)row->index, selection) + xmb->margins_screen_top;
            float half = xmb->icon_spacing_vertical * 0.5f
                  * (row->index == selection ? xmb->active_item_factor : 1.0f);
            int bar_y = xmb_action_bar_top(xmb, xmb->last_dims);
            return !xmb->context_active && !xmb->show_fullscreen_thumbnails && !xmb->show_screensaver
                  && row->x > xmb->margins_screen_left
                  && row->x < VIDEO_SCALE_W(xmb->last_dims) - xmb->margins_screen_left
                  && row->y < bar_y && row->y > y - half && row->y < y + half ? 0 : -1;
         }
      case MENU_ENVIRON_DROP_THUMBNAIL:
         if (xmb_drop_side_image(xmb, (const struct menu_file_drop*)data, false) == 0)
            return 0;
         return xmb_drop_side_image(xmb, (const struct menu_file_drop*)data, true);
      case MENU_ENVIRON_HAS_HTTP_MOVIE:
         return gfx_thumbnail_has_file(&xmb->thumbnails.left, (const char*)data)
               && xmb->thumbnails.left.http_movie ? 0 : -1;
#ifdef HAVE_AUDIOMIXER
      case MENU_ENVIRON_OPEN_MUSIC:
#endif
      case MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE:
#ifdef HAVE_NETWORKING
      case MENU_ENVIRON_OPEN_HTTP_MOVIE:
         if (type == MENU_ENVIRON_OPEN_HTTP_MOVIE)
         {
            if (!gfx_thumbnail_request_http_movie((const char*)data, &xmb->thumbnails.left))
               return -1;
         }
         else
#endif
#ifdef HAVE_AUDIOMIXER
         if (type == MENU_ENVIRON_OPEN_MUSIC)
         {
            if (!gfx_thumbnail_request_music_file((const char*)data, &xmb->thumbnails.left))
               return -1;
         }
         else
#endif
         if (!gfx_thumbnail_show_image(&xmb->thumbnails.left,
                  (struct texture_image*)data))
            return -1;
         gfx_thumbnail_reset(&xmb->thumbnails.right);
         xmb->fullscreen_thumbnail_selection = menu_state_get_ptr()->selection_ptr;
         xmb->show_fullscreen_thumbnails = true;
         xmb->want_fullscreen_thumbnails = true;
         xmb->fullscreen_thumbnails_available = true;
         xmb->fullscreen_thumbnail_alpha = 1.0f;
         strlcpy(xmb->fullscreen_thumbnail_label, type != MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE
               ? path_basename((const char*)data) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE),
               sizeof(xmb->fullscreen_thumbnail_label));
         return 0;
      case MENU_ENVIRON_OPEN_DVD:
         if (!menu_media_open_dvd_file(&xmb->thumbnails.left,
                  &xmb->thumbnails.right, (const char*)data)) return -1;
         xmb->fullscreen_thumbnail_selection = menu_state_get_ptr()->selection_ptr;
         xmb->show_fullscreen_thumbnails = true;
         xmb->want_fullscreen_thumbnails = true;
         xmb->fullscreen_thumbnails_available = true;
         xmb->fullscreen_thumbnail_alpha = 1.0f;
         strlcpy(xmb->fullscreen_thumbnail_label, "DVD",
               sizeof(xmb->fullscreen_thumbnail_label));
         return 0;
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      case MENU_ENVIRON_COPY_VIEWER_IMAGE:
         return menu_media_copy_thumbnail(&xmb->media, (const struct texture_image*)data) ? 0 : -1;
#endif
      case MENU_ENVIRON_QUERY_FULLSCREEN_THUMBNAILS:
         return (xmb->show_fullscreen_thumbnails) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_PRESET_APPLIED:
         return menu_media_controls_preset_applied(&xmb->media) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_SHADERS:
         return menu_media_controls_toggle_shaders(&xmb->media) ? 0 : -1;
      case MENU_ENVIRON_ENABLE_MOUSE_CURSOR:
         xmb->show_mouse = true;
         break;
      case MENU_ENVIRON_DISABLE_MOUSE_CURSOR:
         xmb->show_mouse = false;
         break;
      case MENU_ENVIRON_RESET_HORIZONTAL_LIST:
         xmb_refresh_system_tabs_list(xmb);
         xmb_refresh_horizontal_list(xmb);
         break;
      case MENU_ENVIRON_ENABLE_SCREENSAVER:
         xmb->show_screensaver = true;
         break;
      case MENU_ENVIRON_DISABLE_SCREENSAVER:
         xmb->show_screensaver = false;
         break;
      default:
         return -1;
   }

   return 0;
}

/* One progress writer owns every visible parent, including trails left by
 * consecutive opens/closes. Offsets stay in icon-spacing units for reflow. */
static bool xmb_submenu_parent_motion(const xmb_handle_t *xmb,
      unsigned slot, xmb_parent_motion_t *motion)
{
   float progress = MAX(0.0f, MIN(1.0f, xmb->submenu_progress));
   unsigned current = xmb->depth > 1 ? (unsigned)xmb->depth - 2 : 0;
   unsigned previous = xmb->submenu_from_depth > 1
         ? (unsigned)xmb->submenu_from_depth - 2 : current;
   bool opening = xmb->depth > xmb->submenu_from_depth;
   if (xmb->submenu_reversing)
   {
      const xmb_parent_motion_t *start = &xmb->parent_icons[slot].start;
      bool active = slot == current && xmb->depth > 1;
      float shift = active || opening ? -1 : 0;
      float selected = active ? 0.75f : 0;
      float passive = active ? 0.22f : 0;
      motion->shift = start->shift + (shift - start->shift) * progress;
      motion->selected_alpha = start->selected_alpha
            + (selected - start->selected_alpha) * progress;
      motion->passive_alpha = start->passive_alpha
            + (passive - start->passive_alpha) * progress;
   }
   else
   {
      motion->shift = motion->selected_alpha = motion->passive_alpha = 0;
      if (slot == current)
      {
         if (xmb->depth <= 2 && xmb->submenu_from_depth <= 2)
            motion->shift = xmb->icon_size > 0
                  ? xmb->x / (xmb->icon_size * 2.2f) : 0;
         else
            motion->shift = opening ? -progress : -1;
         if (xmb->depth <= 1)
         {
            motion->selected_alpha = 0.75f * (1 - progress);
            motion->passive_alpha = 0.22f * (1 - progress);
         }
         else
         {
            motion->selected_alpha = opening ? 1 - 0.25f * progress : 0.75f * progress;
            motion->passive_alpha = opening
                  ? xmb->items_passive_alpha * (1 - progress) + 0.22f * progress
                  : 0.22f * progress;
         }
      }
      else if (slot == previous && xmb->submenu_from_depth > 1)
      {
         motion->shift = opening ? -1 : -(1 - progress);
         motion->selected_alpha = 0.75f * (1 - progress);
      }
   }
   return motion->selected_alpha > 0 || motion->passive_alpha > 0;
}

static void xmb_submenu_parent_retarget(xmb_handle_t *xmb, int next_depth)
{
   unsigned i, count = 0;
   unsigned current = xmb->depth > 1 ? (unsigned)xmb->depth - 2 : 0;
   unsigned previous = xmb->submenu_from_depth > 1
         ? (unsigned)xmb->submenu_from_depth - 2 : current;
   unsigned next = next_depth > 1 ? (unsigned)next_depth - 2 : 0;
   bool found = false;
   /* Each evaluation reads only this slot's old origin. Keep the visible
    * order while replacing origins, so overlapping rows cannot swap layers. */
   for (i = 0; i < ARRAY_SIZE(xmb->parent_icons); i++)
   {
      xmb_parent_motion_t motion;
      xmb_submenu_parent_motion(xmb, i, &motion);
      xmb->parent_icons[i].start = motion;
   }
   for (i = 0; i < (xmb->submenu_reversing ? xmb->submenu_order_count : 2); i++)
   {
      unsigned slot = xmb->submenu_reversing ? xmb->submenu_order[i]
            : (i ? previous : current);
      const xmb_parent_motion_t *start;
      if (slot >= ARRAY_SIZE(xmb->parent_icons) || (!xmb->submenu_reversing && i && slot == current))
         continue;
      start = &xmb->parent_icons[slot].start;
      if (start->selected_alpha <= 0 && start->passive_alpha <= 0)
         continue;
      xmb->submenu_order[count++] = (unsigned char)slot;
      found |= slot == next;
   }
   if (!found && next_depth > 1)
   {
      xmb_parent_motion_t *start = &xmb->parent_icons[next].start;
      bool opening = next_depth > xmb->depth;
      start->shift = opening ? 0 : -1;
      start->selected_alpha = opening ? 1 : 0;
      start->passive_alpha = opening ? xmb->items_passive_alpha : 0;
      if (opening)
         xmb->submenu_order[count] = (unsigned char)next;
      else
      {
         for (i = count; i > 0; i--)
            xmb->submenu_order[i] = xmb->submenu_order[i - 1];
         xmb->submenu_order[0] = (unsigned char)next;
      }
      count++;
   }
   xmb->submenu_order_count = count;
}

static void xmb_list_open(xmb_handle_t *xmb,
      unsigned animation_opening_main_menu,
      bool horizontal_animation,
      bool st_thumbnail_enable)
{
   gfx_animation_ctx_entry_t entry = {0};
   uintptr_t tag;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t selection           = menu_st->selection_ptr;
   int dir                    = 0;
   int previous_depth         = xmb->old_depth;
   int next_depth             = (int)xmb_list_get_size(xmb, MENU_LIST_PLAIN);
   bool submenu_animation     = horizontal_animation && xmb->use_ps3_layout
         && xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               == XMB_SYSTEM_TAB_SETTINGS;

   bool reverse = submenu_animation && !xmb->context_active
         && previous_depth > 0 && next_depth > 0
         && previous_depth <= XMB_PARENT_DEPTHS + 1 && next_depth <= XMB_PARENT_DEPTHS + 1
         && (next_depth == previous_depth + 1 || next_depth == previous_depth - 1)
         && xmb->submenu_from_depth > 0 && xmb->submenu_from_depth != previous_depth
         && xmb->submenu_progress < 1;

   if (reverse)
      xmb_submenu_parent_retarget(xmb, next_depth);
   xmb->depth = next_depth;

   if (xmb->depth > xmb->old_depth)
      dir = 1;
   else if (xmb->depth < xmb->old_depth)
      dir = -1;
   else
   {
      /* Playlists can reorder rows at the same depth. Load Core also
       * sorts its rows and prepends Categories or Back after insertion,
       * leaving two nodes at slot zero when returning from the grid. */
      if (xmb->is_playlist || (selection_buf && selection_buf->size
               && (selection_buf->list[0].type == FILE_TYPE_CORE_VIEW
                  || selection_buf->list[0].type == FILE_TYPE_CORE_BACK)))
         xmb_selection_pointer_changed(xmb, false);
      return;
   }

   if (xmb->context_active)
   {
      xmb_list_open_new(xmb, false, false, selection_buf, dir, selection);
      xmb_list_open_horizontal_list(xmb, horizontal_animation);
      return;
   }
   xmb_list_open_horizontal_list(xmb, horizontal_animation);
   xmb_list_open_new(xmb, horizontal_animation, st_thumbnail_enable,
         selection_buf, dir, selection);

   /* Main Menu opening animation */
   /* Align icon size with left thumbnail area */
   entry.target_value = xmb->icon_size * (xmb->use_ps3_layout ? 1.1f : 0.7f) * -(xmb->depth * 2 - 2);
   entry.subject      = &xmb->x;
   tag                = (uintptr_t)&xmb->x;
   entry.tag          = tag;
   entry.cb           = NULL;

   switch (animation_opening_main_menu)
   {
      default: /* a value out of range in the config file */
      case 0:
         entry.easing_enum  = EASING_OUT_QUAD;
         entry.duration     = XMB_DELAY;
         break;
      case 1:
         entry.easing_enum  = EASING_OUT_CIRC;
         entry.duration     = XMB_DELAY * 2;
         break;
      case 2:
         entry.easing_enum  = EASING_OUT_EXPO;
         entry.duration     = XMB_DELAY * 3;
         break;
      case 3:
         entry.easing_enum  = EASING_OUT_BOUNCE;
         entry.duration     = XMB_DELAY * 4;
         break;
   }

   if (xmb->depth <= 2 || !horizontal_animation)
      gfx_animation_kill_by_tag(&tag);
   xmb->submenu_reversing = reverse;
   xmb->submenu_from_depth = previous_depth;
   if (xmb->depth <= 2)
   {
      if (horizontal_animation)
         gfx_animation_push(&entry);
      else
         xmb->x = entry.target_value;
   }
   else if (!horizontal_animation)
      xmb->x = xmb->icon_size * (xmb->use_ps3_layout ? -2.2f : -1.4f);

   tag = (uintptr_t)&xmb->submenu_progress;
   gfx_animation_kill_by_tag(&tag);
   xmb->submenu_progress = submenu_animation ? 0 : 1;
   if (submenu_animation)
   {
      entry.subject = &xmb->submenu_progress;
      entry.target_value = 1;
      entry.tag = tag;
      gfx_animation_push(&entry);
   }
   xmb->old_depth = xmb->depth;
}

/* Is called whenever the list/sub-list changes */
static void xmb_populate_entries(void *data,
      const char *path, const char *label, unsigned k)
{
   unsigned xmb_system_tab, xmb_horizontal_type;
   xmb_handle_t *xmb                  = (xmb_handle_t*)data;
   settings_t *settings               = config_get_ptr();
   struct menu_state *menu_st         = menu_state_get_ptr();
   menu_list_t *menu_list             = menu_st->entries.list;
   bool was_db_manager_list           = false;
   bool returning_from_context;
   int depth                          = (unsigned)xmb_list_get_size(xmb, MENU_LIST_PLAIN);

   if (!xmb)
      return;

   if (xmb->core_art.pending)
      xmb_bind_core_art(xmb, MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0));

   returning_from_context = xmb->context_active && depth <= (int)xmb->context_depth;
   xmb_context_sync(xmb, label, (unsigned)depth);
   xmb->show_playlist_tabs            = settings->bools.menu_content_show_playlist_tabs;
   xmb->show_horizontal_list          = settings->bools.menu_xmb_show_horizontal_list;

   xmb->skip_thumbnail_reset          = false;
   if (xmb->is_quick_menu && depth < xmb->old_depth)
      xmb->skip_thumbnail_reset       = true;

   xmb_system_tab      = xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr);
   if (depth != 1 || xmb_system_tab != XMB_SYSTEM_TAB_MAIN)
   {
      xmb->main_layout = false;
      xmb->main_editor.open = false;
   }
   xmb_horizontal_type = ((xmb_system_tab == UINT_MAX)
         ? xmb_get_horizontal_selection_type(xmb) : 0);

   /* Determine whether this is a playlist */
   xmb->is_playlist =
         (  depth == 1
         && (  (xmb_system_tab == XMB_SYSTEM_TAB_FAVORITES)
            || (xmb_system_tab == XMB_SYSTEM_TAB_HISTORY)
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
            || (xmb_system_tab == XMB_SYSTEM_TAB_IMAGES)
#endif
            || (xmb_system_tab == XMB_SYSTEM_TAB_MUSIC)
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            || (xmb_system_tab == XMB_SYSTEM_TAB_VIDEO)
#endif
            )
         )
         || string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR);

   xmb->is_playlist |=
            (xmb_horizontal_type == FILE_TYPE_PLAYLIST_COLLECTION)
         && (  (xmb_system_tab > XMB_SYSTEM_TAB_SETTINGS && depth == 1)
            || (xmb_system_tab < XMB_SYSTEM_TAB_SETTINGS && depth == 4));

   xmb->is_playlist =
             xmb->is_playlist
         && !string_is_equal(label, MENU_ENUM_LABEL_INFORMATION_STR)
         && !string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL_STR);

   xmb->is_playlist_tab = !xmb->is_playlist && string_is_equal(label,
         MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);

   xmb->is_playlist_information =
            string_is_equal(label, MENU_ENUM_LABEL_INFORMATION_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL_STR);

   /* Determine whether this is a database manager list */
   was_db_manager_list     = xmb->is_db_manager_list && depth >= 4;
   xmb->is_db_manager_list = string_is_equal(label,
         MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST_STR);

   if (was_db_manager_list)
   {
      xmb->is_db_manager_list   = true;
      xmb->skip_thumbnail_reset = true;
   }

   /* Determine whether this is the contentless cores menu */
   xmb->is_contentless_cores    =
            string_is_equal(label,
                  MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR);

   /* Determine whether this is a 'file list'
    * (needed for handling thumbnails when viewing images
    * via 'load content')
    * > Note: MENU_ENUM_LABEL_FAVORITES is always set
    *   as the 'label' when navigating directories after
    *   selecting 'load content' */
   xmb->is_file_list =
            string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_MENU_WALLPAPER_STR);

   /* Determine whether this is the quick menu */
   xmb->is_quick_menu =
            string_is_equal(label,
                  MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_CONTENT_SETTINGS_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_SAVESTATE_LIST_STR);

   xmb->is_state_slot =
            string_to_unsigned(path) == MENU_ENUM_LABEL_STATE_SLOT
         || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR);

#if defined(HAVE_LIBRETRODB)
   /* Explore list */
   xmb->is_explore_list =
            string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR)
         || xmb_horizontal_type == MENU_EXPLORE_TAB;

   if (xmb->is_explore_list)
   {
      if (menu_entries_explore_is_quick_menu())
      {
         xmb->is_quick_menu = true;
         xmb->is_explore_list = false;
      }
      else if (!xmb->is_quick_menu && depth < xmb->old_depth)
         xmb->skip_thumbnail_reset = true;

      /* 'is_playlist' must be cleared for 'xmb_set_thumbnail_content' */
      if (xmb->is_explore_list)
         xmb->is_playlist = false;
   }
#endif

   if ((menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE) > 0)
   {
      xmb_selection_pointer_changed(xmb, false);
      menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;

      /* Refresh title for search terms */
      xmb_set_title(xmb);
      return;
   }

   if (xmb->categories_selection_ptr != xmb->categories_active_idx_old)
      xmb_list_switch(xmb);
   else
      xmb_list_open(xmb,
            settings->uints.menu_xmb_animation_opening_main_menu,
            settings->bools.menu_horizontal_animation && xmb->allow_horizontal_animation
                  && !returning_from_context,
            settings->bools.savestate_thumbnail_enable);

   xmb_set_title(xmb);

   if (xmb->is_playlist)
   {
      if (settings->uints.menu_icon_thumbnails)
      {
         /* Defer the expensive dynamic-icon unload + path_data refresh
          * when the user is currently mashing or holding a navigation
          * button (menu_st->scroll.acceleration > 0). Running it for
          * every intermediate tab during rapid left/right traversal
          * is pure waste — the work gets clobbered by the next tab's
          * populate ~16 ms later before any of it becomes visible.
          * xmb_render fires the deferred call on the next frame where
          * acceleration has dropped to 0 (i.e. input has settled on
          * whichever tab the user actually stopped on). */
         if (menu_st->scroll.acceleration > 0)
            xmb->pending_dynamic_icons_repopulate = true;
         else
            xmb_populate_dynamic_icons(xmb);
      }
   }
   else if (xmb->thumbnails.pending_icons != XMB_PENDING_THUMBNAIL_NONE)
      xmb_unload_icon_thumbnail_textures(xmb);

   if (xmb->allow_dynamic_wallpaper)
      xmb_update_dynamic_wallpaper(xmb, false);

   /* Determine whether to show entry index */
   xmb->entry_index_str[0] = '\0';
   if (     settings->bools.playlist_show_entry_idx
         && (xmb->is_playlist || xmb->is_explore_list))
   {
      size_t entry_idx_selection = menu_st->selection_ptr + 1;
      size_t list_size           = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
      unsigned entry_idx_offset  = 0;
      bool show_entry_idx        = true;

      if (xmb->is_explore_list)
      {
         if (     string_is_equal(path, MENU_ENUM_LABEL_GOTO_EXPLORE_STR)
               || (xmb->depth == 1 && !string_is_equal(label, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR)))
            show_entry_idx = false;
         else
         {
            /* Skip header items (Search Name + Add Additional Filter + Save as View + Delete this View) */
            unsigned type = menu_entries_get_type(0);
            if (type == MENU_SETTINGS_LAST + 1 || type == FILE_TYPE_PLAIN)
               entry_idx_offset = 1;
            else if (type == FILE_TYPE_RDB)
               entry_idx_offset = 2;
         }

         if (entry_idx_selection > entry_idx_offset && entry_idx_offset)
            entry_idx_selection -= entry_idx_offset;
         else
            show_entry_idx = false;

         if (list_size >= entry_idx_offset)
            list_size           -= entry_idx_offset;
      }

      xmb->entry_index_offset = entry_idx_offset;

      if (show_entry_idx)
         snprintf(xmb->entry_index_str, sizeof(xmb->entry_index_str),
            "%lu/%lu", (unsigned long)entry_idx_selection,
                       (unsigned long)list_size);
   }

   /* Cache previous state to prevent thumbnail flashing */
   xmb->thumbnails_left_status_prev  = xmb->thumbnails.left.status;
   xmb->thumbnails_right_status_prev = xmb->thumbnails.right.status;

   /* By default, fullscreen thumbnails are only
    * enabled on playlists, database manager
    * lists and file lists, in cases where ordinary
    * thumbnails would normally be shown
    * > This is refined on a case-by-case basis
    *   inside xmb_set_thumbnail_content() */
   xmb->fullscreen_thumbnails_available =
            (xmb->is_playlist || xmb->is_db_manager_list || xmb->is_file_list)
         && !(xmb_system_tab > XMB_SYSTEM_TAB_SETTINGS && xmb->depth > 2);

   if (     (xmb->is_quick_menu || xmb->is_state_slot)
         && *xmb->savestate_thumbnail_file_path)
   {
      xmb->fullscreen_thumbnails_available = true;
   }
   else if (xmb->is_quick_menu)
      xmb->fullscreen_thumbnails_available = !menu_is_running_quick_menu();
   else if (xmb->is_explore_list)
   {
      xmb_set_thumbnail_content(xmb, "");
      xmb_update_thumbnail_image(xmb);
   }
   /* Hack: XMB gets into complete muddle when
    * performing 'complex' directory navigation
    * via 'load content'. We have to work around
    * this by resetting thumbnails whenever a
    * file list is populated... */
   else if (xmb->is_file_list && !menu_media_controls_settings_active(&xmb->media))
   {
      xmb->fullscreen_thumbnails_available = false;
      xmb->thumbnails.pending              = XMB_PENDING_THUMBNAIL_NONE;
      gfx_thumbnail_set_content(menu_st->thumbnail_path_data, NULL);
      gfx_thumbnail_cancel_pending_requests();
      gfx_thumbnail_reset(&xmb->thumbnails.right);
      gfx_thumbnail_reset(&xmb->thumbnails.left);
      gfx_thumbnail_reset(&xmb->thumbnails.icon);

      xmb_set_thumbnail_content(xmb, "imageviewer");
      xmb_update_thumbnail_image(xmb);
   }
}

#define TEXTURE_RETROPAD(id) \
   switch (id) \
   { \
      case RETRO_DEVICE_ID_JOYPAD_UP: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_U]); \
      case RETRO_DEVICE_ID_JOYPAD_DOWN: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_D]); \
      case RETRO_DEVICE_ID_JOYPAD_LEFT: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_L]); \
      case RETRO_DEVICE_ID_JOYPAD_RIGHT: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_R]); \
      case RETRO_DEVICE_ID_JOYPAD_B: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_D]); \
      case RETRO_DEVICE_ID_JOYPAD_A: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_R]); \
      case RETRO_DEVICE_ID_JOYPAD_Y: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_L]); \
      case RETRO_DEVICE_ID_JOYPAD_X: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_U]); \
      case RETRO_DEVICE_ID_JOYPAD_SELECT: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SELECT]); \
      case RETRO_DEVICE_ID_JOYPAD_START: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_START]); \
      case RETRO_DEVICE_ID_JOYPAD_L: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_LB]); \
      case RETRO_DEVICE_ID_JOYPAD_R: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_RB]); \
      case RETRO_DEVICE_ID_JOYPAD_L2: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_LT]); \
      case RETRO_DEVICE_ID_JOYPAD_R2: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_RT]); \
      case RETRO_DEVICE_ID_JOYPAD_L3: \
      case RETRO_DEVICE_ID_JOYPAD_R3: \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_P]); \
      case 19: /* Left Analog Up */ \
      case 23: /* Right Analog Up */ \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_U]); \
      case 18: /* Left Analog Down */ \
      case 22: /* Right Analog Down */ \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_D]); \
      case 17: /* Left Analog Left */ \
      case 21: /* Right Analog Left */ \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_L]); \
      case 16: /* Left Analog Right */ \
      case 20: /* Right Analog Right */ \
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_R]); \
      default: \
         break; \
   } \

static uintptr_t xmb_database_icon(xmb_handle_t *xmb, const char *db_name,
      unsigned mode, uintptr_t fallback)
{
   xmb_node_t *node = !string_is_empty(db_name)
         ? (xmb_node_t*)menu_playlist_index_get(&xmb->playlist_node_index,
                        &xmb->horizontal_list, db_name) : NULL;
   if (node)
   {
      if (mode == PLAYLIST_SHOW_HISTORY_ICONS_MAIN)
         return GFX_SURFACE_HANDLE(node->icon);
      if (mode == PLAYLIST_SHOW_HISTORY_ICONS_CONTENT)
         return GFX_SURFACE_HANDLE(node->content_icon);
   }
   return fallback;
}

static uintptr_t xmb_icon_get_id(xmb_handle_t *xmb,
      xmb_node_t *core_node, xmb_node_t *node,
      enum msg_hash_enums enum_idx, const char *enum_path,
      const char *enum_label, unsigned type, bool active,
      bool checked, int input_turbo_bind, unsigned input_turbo_button)
{
   /* Missing optional artwork falls through to the normal label
    * and entry type rules, including when another theme is active. */
   unsigned extra = XMB_TEXTURE_LAST;
#ifdef HAVE_RQR
   if (type >= MENU_SETTING_QR_SHARE && type <= MENU_SETTING_QR_UNDO)
      return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_QR_FIRST + type - MENU_SETTING_QR_SHARE]);
#endif
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_SPEAKER;
         break;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_MIC;
         break;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_STATE_STACK;
         break;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_REPLAY;
         break;
      case MENU_ENUM_LABEL_XMB_RIBBON_PARTICLES_ENABLE:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_SPARKLES;
         break;
      case MENU_ENUM_LABEL_MENU_XMB_VERTICAL_FADE_FACTOR:
      case MENU_ENUM_LABEL_XMB_ALPHA_FACTOR:
      case MENU_ENUM_LABEL_XMB_RIBBON_OPACITY:
      case MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY:
      case MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_OPACITY;
         break;
      case MENU_ENUM_LABEL_MENU_SETTINGS:
      case MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_PALETTE;
         break;
      case MENU_ENUM_LABEL_MENU_VIEWS_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_VISIBILITY;
         break;
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN:
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET:
      case MENU_ENUM_LABEL_MENU_SCALE_FACTOR:
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_RESIZE;
         break;
      case MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_HAPTIC;
         break;
      case MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_STEREO;
         break;
      case MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACCESSIBILITY:
      case MENU_ENUM_LABEL_ACCESSIBILITY_ENABLED:
         extra = XMB_TEXTURE_MONO_ACCESSIBILITY;
         break;
      case MENU_ENUM_LABEL_AI_SERVICE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AI_SERVICE:
         extra = XMB_TEXTURE_MONO_AI_SERVICE;
         break;
      case MENU_ENUM_LABEL_AI_SERVICE_ENABLE:
         extra = XMB_TEXTURE_MONO_AI_ENABLE;
         break;
      case MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER:
         extra = XMB_TEXTURE_GLYPH_FIRST + MENU_GLYPH_FILE_BROWSER;
         break;
      case MENU_ENUM_LABEL_HELP:
         extra = XMB_TEXTURE_MONO_HELP;
         break;
      case MENU_ENUM_LABEL_WIFI_SETTINGS:
      case MENU_ENUM_LABEL_WIFI_ENABLED:
         extra = XMB_TEXTURE_MONO_WIFI_SETTINGS;
         break;
      case MENU_ENUM_LABEL_WIFI_NETWORK_SCAN:
         extra = XMB_TEXTURE_MONO_WIFI_SCAN;
         break;
      case MENU_ENUM_LABEL_WIFI_DISCONNECT:
         extra = XMB_TEXTURE_MONO_WIFI_DISCONNECT;
         break;
      default:
         break;
   }
   if (extra != XMB_TEXTURE_LAST && GFX_SURFACE_HANDLE(xmb->textures.list[extra]))
      return GFX_SURFACE_HANDLE(xmb->textures.list[extra]);

   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_MAIN_MENU:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MAIN_MENU]);
      case MENU_ENUM_LABEL_SETTINGS_TAB:
      case MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTINGS]);
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE_OPTIONS]);
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER:
      case MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS:
      case MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_LIST:
      case MENU_ENUM_LABEL_REMAP_FILE_MANAGER_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTING]);
      case MENU_ENUM_LABEL_ADD_TO_FAVORITES:
      case MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_FAVORITES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ADD_FAVORITE]);
      case MENU_ENUM_LABEL_ADD_TO_PLAYLIST:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_PLAYLIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_PLAYLIST]);
      case MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST:
      case MENU_ENUM_LABEL_SIDELOAD_CORE_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ADD]);
      case MENU_ENUM_LABEL_PARENT_DIRECTORY:
      case MENU_ENUM_LABEL_UNDO_LOAD_STATE:
      case MENU_ENUM_LABEL_UNDO_SAVE_STATE:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_RESET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RESET_CORES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_UNDO]);
      case MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_REMAPPING_OPTIONS]);
      case MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHEAT_OPTIONS]);
      case MENU_ENUM_LABEL_DISK_OPTIONS:
      case MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX:
      case MENU_ENUM_LABEL_DISK_INDEX:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DISK_OPTIONS]);
      case MENU_ENUM_LABEL_DISK_TRAY_EJECT:
      case MENU_ENUM_LABEL_DISK_TRAY_INSERT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
      case MENU_ENUM_LABEL_DISK_IMAGE_APPEND:
      case MENU_ENUM_LABEL_INPUT_PLAYS_AS_ADD:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MENU_ADD]);
      case MENU_ENUM_LABEL_SHADER_OPTIONS:
      case MENU_ENUM_LABEL_XMB_RIBBON_ENABLE:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SHADERS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SHADER_OPTIONS]);
      case MENU_ENUM_LABEL_ACHIEVEMENT_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ACHIEVEMENT_LIST]);
      case MENU_ENUM_LABEL_SAVESTATE_LIST:
      case MENU_ENUM_LABEL_SAVE_STATE:
      case MENU_ENUM_LABEL_CORE_CREATE_BACKUP:
      case MENU_ENUM_LABEL_GAME_SPECIFIC_CORE_OPTIONS_CREATE:
      case MENU_ENUM_LABEL_FOLDER_SPECIFIC_CORE_OPTIONS_CREATE:
      case MENU_ENUM_LABEL_REMAP_FILE_SAVE_CORE:
      case MENU_ENUM_LABEL_REMAP_FILE_SAVE_CONTENT_DIR:
      case MENU_ENUM_LABEL_REMAP_FILE_SAVE_GAME:
      case MENU_ENUM_LABEL_VIDEO_GAME_LAYOUTS_SAVE:
      case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CORE:
      case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CONTENT_DIR:
      case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_GAME:
      case MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SAVESTATE]);
      case MENU_ENUM_LABEL_LOAD_STATE:
      case MENU_ENUM_LABEL_STATE_SLOT_RUN:
      case MENU_ENUM_LABEL_MENU_SHOW_CONFIGURATIONS:
      case MENU_ENUM_LABEL_CONFIGURATIONS:
      case MENU_ENUM_LABEL_GAME_SPECIFIC_OPTIONS:
      case MENU_ENUM_LABEL_REMAP_FILE_LOAD:
      case MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD:
      case MENU_ENUM_LABEL_AUTO_OVERRIDES_ENABLE:
      case MENU_ENUM_LABEL_AUTO_REMAPS_ENABLE:
      case MENU_ENUM_LABEL_INITIAL_DISK_CHANGE_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
      case MENU_ENUM_LABEL_CHEAT_FILE_LOAD:
      case MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND:
      case MENU_ENUM_LABEL_CORE_RESTORE_BACKUP_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_LOADSTATE]);
      case MENU_ENUM_LABEL_TAKE_SCREENSHOT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_TAKE_SCREENSHOT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SCREENSHOT]);
      case MENU_ENUM_LABEL_CORE_LIST_UNLOAD:
      case MENU_ENUM_LABEL_DELETE_ENTRY:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CLOSE_CONTENT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
      case MENU_ENUM_LABEL_RESTART_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESTART_CONTENT:
      case MENU_ENUM_LABEL_REBOOT:
      case MENU_ENUM_LABEL_CHEAT_COPY_AFTER:
      case MENU_ENUM_LABEL_CHEAT_COPY_BEFORE:
      case MENU_ENUM_LABEL_CHEAT_RELOAD_CHEATS:
#if !TARGET_OS_IPHONE
      case MENU_ENUM_LABEL_MENU_SHOW_RESTART_RETROARCH:
#endif
      case MENU_ENUM_LABEL_MENU_SHOW_REBOOT:
      case MENU_ENUM_LABEL_RESTART_RETROARCH:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_NOW:
      case MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_CLEAN_PLAYLIST:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_ALL_PLAYLISTS:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SETTINGS:
      case MENU_ENUM_LABEL_SESSION_CLEAR:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
      case MENU_ENUM_LABEL_VRR_RUNLOOP_ENABLE:
         /* Only show icon in Throttle settings */
         if (xmb->depth < 3)
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
         break;
      case MENU_ENUM_LABEL_RENAME_ENTRY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RENAME]);
      case MENU_ENUM_LABEL_RESUME_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESUME_CONTENT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RESUME]);
      case MENU_ENUM_LABEL_DIRECTORY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DIRECTORY:
      case MENU_ENUM_LABEL_SCAN_DIRECTORY:
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST:
      case MENU_ENUM_LABEL_FAVORITES: /* "Start Directory" */
      case MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST:
      case MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FOLDER]);
      case MENU_ENUM_LABEL_ADD_CONTENT_LIST:
         if (xmb->depth > 1 || string_is_equal(enum_label, MENU_ENUM_LABEL_ADD_TAB_STR))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ADD]);
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MENU_ADD]);
      case MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR:
      case MENU_ENUM_LABEL_VALUE_CONTENTLESS_CORES_TAB:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RDB]);

      /* Menu collection submenus */
      case MENU_ENUM_LABEL_MENU_XMB_SHOW_HORIZONTAL_LIST:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLIST_TABS:
      case MENU_ENUM_LABEL_PLAYLISTS_TAB:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_PLAYLIST]);
      case MENU_ENUM_LABEL_CONTENT_SHOW_HISTORY:
      case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_HISTORY]);
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES_FIRST:
      case MENU_ENUM_LABEL_GOTO_FAVORITES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FAVORITES]);
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case MENU_ENUM_LABEL_CONTENT_SHOW_IMAGES:
      case MENU_ENUM_LABEL_MENU_WALLPAPER:
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPER:
      case MENU_ENUM_LABEL_GOTO_IMAGES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGES]);
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_MUSIC:
      case MENU_ENUM_LABEL_GOTO_MUSIC:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSICS]);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case MENU_ENUM_LABEL_CONTENT_SHOW_VIDEO:
      case MENU_ENUM_LABEL_GOTO_VIDEO:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIES]);
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CURSOR]);
      case MENU_ENUM_LABEL_GOTO_EXPLORE:
         if (xmb->depth > 1 && !string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_GOTO_EXPLORE)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CURSOR]);
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RDB]);
#if defined(HAVE_DYNAMIC)
      case MENU_ENUM_LABEL_CONTENT_SHOW_CONTENTLESS_CORES:
#endif
      case MENU_ENUM_LABEL_GOTO_CONTENTLESS_CORES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE]);
      case MENU_ENUM_LABEL_CONTENT_SHOW_ADD_ENTRY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ADD]);
#if defined(HAVE_CDROM) && defined(HAVE_LAKKA)
      case MENU_ENUM_LABEL_MENU_SHOW_EJECT_DISC:
#endif
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_DISC:
      case MENU_ENUM_LABEL_MENU_SHOW_DUMP_DISC:
      case MENU_ENUM_LABEL_LOAD_DISC:
      case MENU_ENUM_LABEL_DUMP_DISC:
#ifdef HAVE_LAKKA
      case MENU_ENUM_LABEL_EJECT_DISC:
#endif
      case MENU_ENUM_LABEL_DISC_INFORMATION:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DISC]);
      case MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SETTINGS:
      case MENU_ENUM_LABEL_UPDATE_ASSETS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_QUICKMENU]);
      case MENU_ENUM_LABEL_START_CORE:
      case MENU_ENUM_LABEL_CHEAT_START_OR_CONT:
      case MENU_ENUM_LABEL_SESSION_START:
      case MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RUN]);
      case MENU_ENUM_LABEL_CORE_ENABLE:
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CORE:
      case MENU_ENUM_LABEL_CORE_LIST:
      case MENU_ENUM_LABEL_CORE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CORE:
      case MENU_ENUM_LABEL_CORE_UPDATER_LIST:
      case MENU_ENUM_LABEL_CORE_MANAGER_LIST:
      case MENU_ENUM_LABEL_CORE_MANAGER_ENTRY:
      case MENU_ENUM_LABEL_UPDATE_INSTALLED_CORES:
      case MENU_ENUM_LABEL_SWITCH_INSTALLED_CORES_PFD:
      case MENU_ENUM_LABEL_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_CORE_INFORMATION:
      case MENU_ENUM_LABEL_SESSION_CORE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE]);
      case MENU_ENUM_LABEL_CORE_INFO_ENTRY:
            if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_REQUIRED)))
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
            else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_OPTIONAL)))
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INFO]);
            else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_REQUIRED))
                  || strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_OPTIONAL)))
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
         break;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT:
      case MENU_ENUM_LABEL_MENU_SHOW_START_SESSION:
      case MENU_ENUM_LABEL_LOAD_CONTENT_LIST:
      case MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS:
      case MENU_ENUM_LABEL_SCAN_FILE:
      case MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES:
      case MENU_ENUM_LABEL_SESSION_SETUP:
      case MENU_ENUM_LABEL_SESSION_ADD_ROM:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_MENU_SHOW_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_MENU_SHOW_CORE_UPDATER:
#endif
      case MENU_ENUM_LABEL_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_UPDATER_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_UPDATER]);
      case MENU_ENUM_LABEL_UPDATE_LAKKA:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MAIN_MENU]);
      case MENU_ENUM_LABEL_UPDATE_CHEATS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CHEATS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHEAT_OPTIONS]);
      case MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST:
      case MENU_ENUM_LABEL_DOWNLOAD_PL_ENTRY_THUMBNAILS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_DOWNLOAD_THUMBNAILS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
      case MENU_ENUM_LABEL_UPDATE_OVERLAYS:
      case MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS:
      case MENU_ENUM_LABEL_OVERLAY_EDITOR:
      case MENU_ENUM_LABEL_CONTENT_SHOW_OVERLAYS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERLAY]);
      case MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS:
      case MENU_ENUM_LABEL_OVERLAY_PARAMETERS:
      case MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS:
      case MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTING]);
      case MENU_ENUM_LABEL_UPDATE_CG_SHADERS:
      case MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS:
      case MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS:
      case MENU_ENUM_LABEL_AUTO_SHADERS_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SHADER_OPTIONS]);
      case MENU_ENUM_LABEL_INFORMATION:
      case MENU_ENUM_LABEL_RGUI_SHOW_START_SCREEN:
      case MENU_ENUM_LABEL_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_INFORMATION_LIST:
      case MENU_ENUM_LABEL_SYSTEM_INFORMATION:
      case MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_INFORMATION:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INFO]);
      case MENU_ENUM_LABEL_UPDATE_DATABASES:
      case MENU_ENUM_LABEL_DATABASE_MANAGER:
      case MENU_ENUM_LABEL_DATABASE_MANAGER_LIST:
      case MENU_ENUM_LABEL_RDB_ENTRY_DETAIL:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RDB]);
      case MENU_ENUM_LABEL_CURSOR_MANAGER_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CURSOR]);
#if !TARGET_OS_IPHONE
      case MENU_ENUM_LABEL_MENU_SHOW_QUIT_RETROARCH:
#endif
      case MENU_ENUM_LABEL_QUIT_RETROARCH:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_EXIT]);

      /* Settings icons */
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
      case MENU_ENUM_LABEL_MENU_HDR_BRIGHTNESS_NITS:
      case MENU_ENUM_LABEL_XMB_RIBBON_BLOOM_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_BRIGHTNESS]);
      case MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
      case MENU_ENUM_LABEL_MIDI_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSIC]);
      case MENU_ENUM_LABEL_MENU_SOUNDS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_NOTIFICATIONS]);
      case MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BIND_ALL]);
      case MENU_ENUM_LABEL_XMB_CONTROLS:
      case MENU_ENUM_LABEL_XMB_CONTROLS_AUTO:
      case MENU_ENUM_LABEL_INPUT_MENU_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_U]);
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS:
#endif
      case MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS:
      case MENU_ENUM_LABEL_DRIVER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DRIVERS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DRIVERS]);
      case MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_DISPLAY_INFORMATION:
         {
            uintptr_t monitor = GFX_SURFACE_HANDLE(xmb->browser_icons.theme.quick[QUICK_ICON_DISPLAY]);
            return monitor ? monitor : GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_VIDEO]);
         }
      case MENU_ENUM_LABEL_VIDEO_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_VIDEO:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SCALING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_HDR:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_SCREENS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_VIDEO]);
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AUDIO:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_AUDIO]);
      case MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MIXER]);
      case MENU_ENUM_LABEL_CONFIGURATION_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CONFIGURATION:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTING]);
      case MENU_ENUM_LABEL_INPUT_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_INFORMATION:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_INPUT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CONTROLS:
      case MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES:
      case MENU_ENUM_LABEL_INPUT_LIBRETRO_DEVICE:
      case MENU_ENUM_LABEL_INPUT_DEVICE_INDEX:
#ifdef HAVE_REMOTE_RETROPAD
      case MSG_INPUT_PORT_TEST:
      case MSG_REMOTE_PAD_TEST:
#endif
      case MENU_ENUM_LABEL_INPUT_PORT_SETUP_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_MAPPING_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_PERIPHERAL_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_BEHAVIOR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS:
      case MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS:
      case MENU_ENUM_LABEL_INPUT_PORT_ANALOG:
      case MENU_ENUM_LABEL_INPUT_PORT_OPTIONS:
      case MENU_ENUM_LABEL_INPUT_PORT_PERIPHERALS:
      case MENU_ENUM_LABEL_INPUT_CONTROLLERS:
      case MENU_ENUM_LABEL_INPUT_PLAYS_AS:
      case MENU_ENUM_LABEL_INPUT_USER_1_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_2_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_3_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_4_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_5_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_6_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_7_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_8_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_9_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_10_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_11_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_12_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_13_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_14_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_15_BINDS:
      case MENU_ENUM_LABEL_INPUT_USER_16_BINDS:
      case MENU_ENUM_LABEL_START_NET_RETROPAD:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
      case MENU_ENUM_LABEL_INPUT_MOUSE_INDEX:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_MOUSE]);
      case MENU_ENUM_LABEL_INPUT_KEYBOARD_INDEX:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
      case MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_ADC]);
      case MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_TURBO]);
      case MENU_ENUM_LABEL_INPUT_TURBO_BIND:
      case MENU_ENUM_LABEL_INPUT_TURBO_BUTTON:
      {
         int turbo_bind = input_turbo_bind;

         if (enum_idx == MENU_ENUM_LABEL_INPUT_TURBO_BUTTON)
            turbo_bind = (int)input_turbo_button;

         TEXTURE_RETROPAD(turbo_bind)
         break;
      }
      case MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION:
      case MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_RETROPAD_BIND:
         TEXTURE_RETROPAD(type)
         break;
      case MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS:
      case MENU_ENUM_LABEL_LATENCY_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_LATENCY:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LATENCY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_LATENCY]);
      case MENU_ENUM_LABEL_SAVING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_SAVING:
      case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG:
      case MENU_ENUM_LABEL_SAVE_NEW_CONFIG:
      case MENU_ENUM_LABEL_SAVE_AS_CONFIG:
      case MENU_ENUM_LABEL_SAVE_MAIN_CONFIG:
      case MENU_ENUM_LABEL_CONFIG_SAVE_ON_EXIT:
      case MENU_ENUM_LABEL_REMAP_SAVE_ON_EXIT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CURRENT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CORE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_PARENT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GAME:
      case MENU_ENUM_LABEL_CHEAT_FILE_SAVE_AS:
      case MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS:
      case MENU_ENUM_LABEL_REMAP_FILE_SAVE_AS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SAVING]);
      case MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS:
      case MENU_ENUM_LABEL_LOGGING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LOGGING:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_LOG]);
      case MENU_ENUM_LABEL_FASTFORWARD_RATIO:
      case MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FRAME_THROTTLE:
      case MENU_ENUM_LABEL_FASTFORWARD_FRAMESKIP:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FRAMESKIP]);
      case MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_RECORDING:
      case MENU_ENUM_LABEL_RECORDING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_RECORDING:
      case MENU_ENUM_LABEL_CAMERA_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CAMERA:
      case MENU_ENUM_LABEL_CAMERA_PREVIEW:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RECORD]);
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_PYROWAVE_SEND:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_STREAMING:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_STREAM]);
      case MENU_ENUM_LABEL_QUICK_MENU_STOP_STREAMING:
      case MENU_ENUM_LABEL_QUICK_MENU_STOP_RECORDING:
      case MENU_ENUM_LABEL_CHEAT_DELETE:
      case MENU_ENUM_LABEL_CHEAT_DELETE_ALL:
      case MENU_ENUM_LABEL_CHEAT_DELETE_MATCH:
      case MENU_ENUM_LABEL_CORE_DELETE:
      case MENU_ENUM_LABEL_DELETE_PLAYLIST:
      case MENU_ENUM_LABEL_CORE_DELETE_BACKUP_LIST:
      case MENU_ENUM_LABEL_VIDEO_FILTER_REMOVE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GLOBAL:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_CORE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_PARENT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GAME:
      case MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN_REMOVE:
      case MENU_ENUM_LABEL_GAME_SPECIFIC_CORE_OPTIONS_REMOVE:
      case MENU_ENUM_LABEL_FOLDER_SPECIFIC_CORE_OPTIONS_REMOVE:
      case MENU_ENUM_LABEL_REMAP_FILE_REMOVE_CORE:
      case MENU_ENUM_LABEL_REMAP_FILE_REMOVE_CONTENT_DIR:
      case MENU_ENUM_LABEL_REMAP_FILE_REMOVE_GAME:
      case MENU_ENUM_LABEL_VIDEO_GAME_LAYOUTS_REMOVE:
      case MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_CORE:
      case MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_CONTENT_DIR:
      case MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_GAME:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
      case MENU_ENUM_LABEL_RESET_TO_DEFAULT_CONFIG:
      case MENU_ENUM_LABEL_CORE_OPTIONS_RESET:
      case MENU_ENUM_LABEL_REMAP_FILE_RESET:
      case MENU_ENUM_LABEL_OVERRIDE_UNLOAD:
      case MENU_ENUM_LABEL_MENU_DISABLE_KIOSK_MODE:
      case MENU_ENUM_LABEL_XMB_MAIN_MENU_ENABLE_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_UNDO]);
      case MENU_ENUM_LABEL_CORE_OPTIONS_FLUSH:
      case MENU_ENUM_LABEL_REMAP_FILE_FLUSH:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CORE_OPTIONS_FLUSH:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
      case MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK:
      case MENU_ENUM_LABEL_CORE_TRUST:
      case MENU_ENUM_LABEL_CORE_LOCK:
      case MENU_ENUM_LABEL_CORE_SET_STANDALONE_EXEMPT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE]);
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS:
      case MENU_ENUM_LABEL_ONSCREEN_DISPLAY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ONSCREEN_DISPLAY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OSD]);
      case MENU_ENUM_LABEL_SHOW_WIMP:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS:
      case MENU_ENUM_LABEL_MENU_SETTINGS:
      case MENU_ENUM_LABEL_XMB_LAYOUT:
      case MENU_ENUM_LABEL_MENU_XMB_SHOW_TITLE_HEADER:
      case MENU_ENUM_LABEL_XMB_THEME:
      case MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER_INTERFACE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_UI]);
#if defined(HAVE_LIBNX)
      case MENU_ENUM_LABEL_SWITCH_CPU_PROFILE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_POWER]);
#endif
      case MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_POWER_MANAGEMENT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_POWER]);
      case MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACHIEVEMENTS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ACHIEVEMENTS]);
      case MENU_ENUM_LABEL_PLAYLIST_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_PLAYLISTS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_PLAYLIST]);
      case MENU_ENUM_LABEL_USER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_USER]);
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS_PASSWORD:
      case MENU_ENUM_LABEL_PRIVACY_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_PRIVACY]);
      case MENU_ENUM_LABEL_REWIND_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_REWIND:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_REWIND]);
      case MENU_ENUM_LABEL_INPUT_REMAP_PORT:
      case MENU_ENUM_LABEL_INPUT_DEVICE_RESERVATION_TYPE:
      case MENU_ENUM_LABEL_INPUT_DEVICE_RESERVED_DEVICE_NAME:
      case MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERRIDE]);
      case MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_SETTINGS:
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_NOTIFICATIONS]);
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_CONTENT_SHOW_NETPLAY:
      case MENU_ENUM_LABEL_NETPLAY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_NETPLAY]);
      case MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RUN]);
      case MENU_ENUM_LABEL_NETPLAY_DISCONNECT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
      case MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ROOM]);
      case MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
#ifdef HAVE_NETPLAYDISCOVERY
      case MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
#endif
      case MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SUBSETTING]);
      case MENU_ENUM_LABEL_SETTINGS_SHOW_BLUETOOTH:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_BLUETOOTH]);
      case MENU_ENUM_LABEL_NETWORK_INFORMATION:
      case MENU_ENUM_LABEL_NETWORK_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_NETWORK:
      case MENU_ENUM_LABEL_WIFI_SETTINGS:
      case MENU_ENUM_LABEL_NETWORK_INFO_ENTRY:
      case MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS:
      case MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS:
      case MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM:
      case MENU_ENUM_LABEL_NETPLAY_KICK:
      case MENU_ENUM_LABEL_NETPLAY_BAN:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_NETWORK]);
#endif
      case MENU_ENUM_LABEL_BLUETOOTH_SETTINGS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_BLUETOOTH]);
      case MENU_ENUM_LABEL_MENU_SHOW_SHUTDOWN:
      case MENU_ENUM_LABEL_SHUTDOWN:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SHUTDOWN]);
      case MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES:
      case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
      case MENU_ENUM_LABEL_CHEAT_COPY_MATCH:
      case MENU_ENUM_LABEL_CHEAT_ADD_MATCHES:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_AFTER:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_BEFORE:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_TOP:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_BOTTOM:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MENU_ADD]);
      case MENU_ENUM_LABEL_CHEAT_APPLY_AFTER_TOGGLE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MENU_APPLY_TOGGLE]);
      case MENU_ENUM_LABEL_CHEAT_APPLY_AFTER_LOAD:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MENU_APPLY_COG]);
      case MENU_ENUM_LABEL_SLOWMOTION_RATIO:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RESUME]);
      case MENU_ENUM_LABEL_START_VIDEO_PROCESSOR:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIE]);
#ifdef HAVE_LIBRETRODB
      case MENU_ENUM_LABEL_EXPLORE_ITEM:
      {
         uintptr_t icon = menu_explore_get_entry_icon(type);
         if (icon)
            return icon;
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_SAVE_VIEW)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SAVING]);
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_DELETE_VIEW)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
         else if (type != FILE_TYPE_RDB)
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CURSOR]);
         break;
      }
#endif
      case MENU_ENUM_LABEL_CONTENTLESS_CORE:
      {
         uintptr_t icon = menu_contentless_cores_get_entry_icon(enum_label);
         if (icon)
            return icon;
         break;
      }
      default:
         break;
   }

   switch (type)
   {
      case FILE_TYPE_DIRECTORY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FOLDER]);
      case FILE_TYPE_PLAIN:
      case FILE_TYPE_IN_CARCHIVE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
      case FILE_TYPE_RPL_ENTRY:
      case FILE_TYPE_PLAYLIST_COLLECTION:
         if (core_node)
            return GFX_SURFACE_HANDLE(core_node->content_icon);

         switch (xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr))
         {
            case XMB_SYSTEM_TAB_MAIN:
               {
                  const struct playlist_entry *pl_entry = NULL;
                  xmb_node_t *db_node                   = NULL;

                  playlist_get_index(playlist_get_cached(), 0, &pl_entry);

                  if (      pl_entry
                        && (pl_entry->db_name && *pl_entry->db_name)
                        && (db_node = (xmb_node_t*)menu_playlist_index_get(&xmb->playlist_node_index,
                        &xmb->horizontal_list, pl_entry->db_name)))
                  {
                     switch (type)
                     {
                        case FILE_TYPE_RPL_ENTRY:
                           return GFX_SURFACE_HANDLE(db_node->content_icon);
                        case FILE_TYPE_PLAYLIST_COLLECTION:
                           return GFX_SURFACE_HANDLE(db_node->icon);
                        default:
                           break;
                     }
                  }
                  else
                  {
                     if (string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB)))
                        return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
                     else if (string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB)))
                        return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSIC]);
                     else if (string_is_equal(xmb->title_name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB)))
                        return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIE]);
                  }
               }
               break;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
            case XMB_SYSTEM_TAB_IMAGES:
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
#endif
            case XMB_SYSTEM_TAB_MUSIC:
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSIC]);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            case XMB_SYSTEM_TAB_VIDEO:
               return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIE]);
#endif
            default:
               break;
         }
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
      case MENU_SET_CDROM_INFO:
      case MENU_SET_CDROM_LIST:
      case MENU_SET_LOAD_CDROM_LIST:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DISC]);
      case FILE_TYPE_SHADER:
      case FILE_TYPE_SHADER_PRESET:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SHADER_OPTIONS]);
      case FILE_TYPE_USE_DIRECTORY:
      case FILE_TYPE_VULKAN_DRIVER_SYSTEM:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
      case FILE_TYPE_CARCHIVE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ZIP]);
      case FILE_TYPE_IMAGE:
      case FILE_TYPE_IMAGEVIEWER:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]);
      case FILE_TYPE_MUSIC:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSIC]);
      case FILE_TYPE_MOVIE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIE]);
      case FILE_TYPE_CORE:
      case FILE_TYPE_DOWNLOAD_CORE:
      case FILE_TYPE_DIRECT_LOAD:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE]);
      case FILE_TYPE_RDB:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RDB]);
      case FILE_TYPE_RDB_ENTRY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
      case FILE_TYPE_PLAYLIST_ENTRY:
      case MENU_SETTING_ACTION_RUN:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RUN]);
      case MENU_SETTING_ACTION_RESUME_ACHIEVEMENTS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RESUME]);
      case MENU_SETTING_ACTION_CLOSE:
      case MENU_SETTING_ACTION_HALTREPLAY:
      case MENU_SETTING_ACTION_CLOSE_HORIZONTAL:
      case MENU_SETTING_ACTION_DELETE_ENTRY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CLOSE]);
      case MENU_SETTING_ACTION_RECORDREPLAY:
      case MENU_SETTING_ACTION_SAVESTATE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SAVESTATE]);
      case MENU_SETTING_ACTION_PLAYREPLAY:
      case MENU_SETTING_ACTION_LOADSTATE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_LOADSTATE]);
      case MENU_SETTING_ACTION_CORE_OPTIONS:
         /* Exact matches first: an entry whose label *is* one of these
          * must not be captured by a shorter label that happens to be
          * its prefix (hu: VIDEO_SETTINGS is "Kép", and the OSD label
          * "Képernyőn megjelenő elemek (OSD)" starts with it). */
         if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ONSCREEN_DISPLAY_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OSD]);
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LATENCY_SETTINGS))
               || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TIMING_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_LATENCY]);
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MEDIA_SETTINGS))
               || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STORAGE_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RDB]);
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_SETTINGS))
               || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SPECS_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DRIVERS]);
         /* then prefix matches, in their original relative order */
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_VIDEO]);
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_SETTINGS))
               || string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SOUND_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_AUDIO]);
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PERFORMANCE_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FRAMESKIP]);
         /* then substring matches, last as before */
         else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HACKS_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_POWER]);
         else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAPPING_SETTINGS)))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERRIDE]);
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE_OPTIONS]);
      case MENU_SETTING_ACTION_CORE_INPUT_REMAPPING_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_REMAPPING_OPTIONS]);
      case MENU_SETTING_ACTION_CORE_CHEAT_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHEAT_OPTIONS]);
      case MENU_SETTING_ACTION_CORE_DISK_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_DISK_OPTIONS]);
      case MENU_SETTING_ACTION_CORE_SHADER_OPTIONS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SHADER_OPTIONS]);
      case MENU_SETTING_ACTION_SCREENSHOT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SCREENSHOT]);
      case MENU_SETTING_ACTION_RESET:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
      case MENU_SETTING_ACTION_PAUSE_ACHIEVEMENTS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_PAUSE]);
      case MENU_ENUM_LABEL_ACHIEVEMENT_SERVER_UNREACHABLE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_NETWORK]);
      case MENU_SET_SCREEN_BRIGHTNESS:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_BRIGHTNESS]);
      case MENU_SETTING_GROUP:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTING]);
      case MENU_INFO_MESSAGE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CORE_INFO]);
      case MENU_BLUETOOTH:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_BLUETOOTH]);
      case MENU_WIFI:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_WIFI]);
#ifdef HAVE_NETWORKING
      case MENU_ROOM:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ROOM]);
      case MENU_ROOM_LAN:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ROOM_LAN]);
      case MENU_ROOM_RELAY:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ROOM_RELAY]);
#endif
      case MENU_SETTINGS_INPUT_LIBRETRO_DEVICE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
      case MENU_SETTINGS_INPUT_ANALOG_DPAD_MODE:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_ADC]);
      case MENU_SETTINGS_INPUT_INPUT_REMAP_PORT:
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERRIDE]);
   }

#ifdef HAVE_CHEEVOS
   if (     type >= MENU_SETTINGS_CHEEVOS_START
         && type <  MENU_SETTINGS_NETPLAY_ROOMS_START)
   {
      char buffer[64];
      int index               = type - MENU_SETTINGS_CHEEVOS_START;
      uintptr_t badge_texture = rcheevos_menu_get_badge_texture(index);
      if (badge_texture)
         return badge_texture;

      /* No state means it's a header, show info icon */
      if (!rcheevos_menu_get_state(index, buffer, sizeof(buffer)))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INFO]);

      /* Placeholder badge image was not found, show generic menu icon */
      return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ACHIEVEMENTS]);
   }
#endif

   if (     type >= MENU_SETTINGS_INPUT_BEGIN
         && type <= MENU_SETTINGS_INPUT_DESC_KBD_END)
   {
      size_t enum_label_len = strlen(enum_label);

      /* This part is only utilized by Input User # Binds */
      if (type < MENU_SETTINGS_INPUT_DESC_BEGIN)
      {
         if (     string_ends_with_size(enum_label, "_joypad_index", enum_label_len, STRLEN_CONST("_joypad_index")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
         else if (string_ends_with_size(enum_label, "_mouse_index", enum_label_len, STRLEN_CONST("_mouse_index")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_MOUSE]);
         else if (string_ends_with_size(enum_label, "_keyboard_index", enum_label_len, STRLEN_CONST("_keyboard_index")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
         else if (string_ends_with_size(enum_label, "_analog_dpad_mode", enum_label_len, STRLEN_CONST("_analog_dpad_mode")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_ADC]);
         else if (string_ends_with_size(enum_label, "_bind_all", enum_label_len, STRLEN_CONST("_bind_all")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BIND_ALL]);
         else if (string_ends_with_size(enum_label, "_bind_defaults", enum_label_len, STRLEN_CONST("_bind_defaults")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_RELOAD]);
         else if (string_ends_with_size(enum_label, "_save_autoconfig", enum_label_len, STRLEN_CONST("_save_autoconfig")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SAVING]);
         else if (string_ends_with_size(enum_label, "_turbo", enum_label_len, STRLEN_CONST("_turbo"))
               || string_ends_with_size(enum_label, "_hold", enum_label_len, STRLEN_CONST("_hold")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_TURBO]);
         else if (strstr(enum_label, "_gun_")
               || strstr(enum_label, "_aim_"))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_LGUN]);
         else if (strstr(enum_label, "_touchpad"))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERLAY]);
         else if (string_starts_with_size(enum_label, "input_device_reserv", STRLEN_CONST("input_device_reserv")))
            return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_OVERRIDE]);
      }

      /* This is used for both Input Port Binds and Quickmenu controls */
      if (     string_ends_with_size(enum_label, "_up", enum_label_len, STRLEN_CONST("_up")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_U]);
      else if (string_ends_with_size(enum_label, "_down", enum_label_len, STRLEN_CONST("_down")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_D]);
      else if (string_ends_with_size(enum_label, "_left", enum_label_len, STRLEN_CONST("_left")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_L]);
      else if (string_ends_with_size(enum_label, "_right", enum_label_len, STRLEN_CONST("_right")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_DPAD_R]);
      else if (string_ends_with_size(enum_label, "_b", enum_label_len, STRLEN_CONST("_b")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_D]);
      else if (string_ends_with_size(enum_label, "_a", enum_label_len, STRLEN_CONST("_a")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_R]);
      else if (string_ends_with_size(enum_label, "_y", enum_label_len, STRLEN_CONST("_y")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_L]);
      else if (string_ends_with_size(enum_label, "_x", enum_label_len, STRLEN_CONST("_x")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_BTN_U]);
      else if (string_ends_with_size(enum_label, "_select", enum_label_len, STRLEN_CONST("_select")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SELECT]);
      else if (string_ends_with_size(enum_label, "_start", enum_label_len, STRLEN_CONST("_start")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_START]);
      else if (string_ends_with_size(enum_label, "_l", enum_label_len, STRLEN_CONST("_l")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_LB]);
      else if (string_ends_with_size(enum_label, "_r", enum_label_len, STRLEN_CONST("_r")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_RB]);
      else if (string_ends_with_size(enum_label, "_l2", enum_label_len, STRLEN_CONST("_l2")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_LT]);
      else if (string_ends_with_size(enum_label, "_r2", enum_label_len, STRLEN_CONST("_r2")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_RT]);
      else if (string_ends_with_size(enum_label, "_l3", enum_label_len, STRLEN_CONST("_l3")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_P]);
      else if (string_ends_with_size(enum_label, "_r3", enum_label_len, STRLEN_CONST("_r3")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_P]);

      else if (string_ends_with_size(enum_label, "_y_minus", enum_label_len, STRLEN_CONST("_y_minus")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_U]);
      else if (string_ends_with_size(enum_label, "_y_plus", enum_label_len, STRLEN_CONST("_y_plus")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_D]);
      else if (string_ends_with_size(enum_label, "_x_minus", enum_label_len, STRLEN_CONST("_x_minus")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_L]);
      else if (string_ends_with_size(enum_label, "_x_plus", enum_label_len, STRLEN_CONST("_x_plus")))
         return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_STCK_R]);
   }
   if (     type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
         && type <= MENU_SETTINGS_REMAPPING_PORT_END)
      return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS]);
   if (checked)
      return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
   if (type == MENU_SETTING_ACTION)
      return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SETTING]);
   return GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SUBSETTING]);
}

/* Loop-invariant state for xmb_draw_item().
 *
 * xmb_draw_item() used to take eighteen parameters, sixteen of which
 * do not change across the visible-item loop in xmb_draw_items().  The
 * x86-64 SysV ABI passes six arguments in registers, so twelve of them
 * were written to the outgoing argument area by the caller and read
 * back by the callee for every visible entry, every frame; the callee
 * prologue then re-spilled several of them straight into its own frame.
 *
 * Bundling the invariants here means the caller fills one struct once
 * per frame and passes a single pointer.
 *
 * Note that xmb_draw_items() was being handed the video dimensions
 * twice -- as video_width/video_height and again as width/height --
 * with identical values at the only call site.  They are stored once. */
typedef struct
{
   struct menu_state        *menu_st;
   void                     *userdata;
   gfx_display_t            *p_disp;
   gfx_animation_t          *p_anim;
   gfx_display_ctx_driver_t *dispctx;
   const video_frame_info_t *video_info;
   math_matrix_4x4          *mymat;
   xmb_handle_t             *xmb;
   xmb_node_t               *core_node;
   menu_rows_t              *list;
   float                    *color;
   /* The output size, both axes in one word,
    * VIDEO_SCALE_PACK's layout. */
   unsigned                  video_dims;
   unsigned                  content_height;
   unsigned                  playlist_layout;
   float                     artwork_inset;
   bool                      shadows_enable;
   bool                      settings_page;
   size_t                    group_begin;
   size_t                    group_end;
   rarch_setting_t          *dropdown_setting;
} xmb_draw_ctx_t;

/* Keep the fade buffers and line tickers off the stack for unselected rows. */
XMB_NOINLINE static void xmb_draw_item_sublabel(
      const xmb_draw_ctx_t *ctx,
      const xmb_node_t *node,
      const char *sublabel,
      enum gfx_animation_ticker_type menu_ticker_type,
      unsigned line_ticker_width,
      bool use_smooth_ticker,
      bool show_entry_icons, float label_alpha, float sublabel_width)
{
   xmb_handle_t *xmb      = ctx->xmb;
   const video_frame_info_t *video_info = ctx->video_info;
   bool shadows_enable    = ctx->shadows_enable;
   /* XMB reads the label directly from the list. */
   char *entry_sublabel = xmb->sublabel_ticker;
   char entry_sublabel_top_fade[MENU_LABEL_MAX_LENGTH >> 2];
   char entry_sublabel_bottom_fade[MENU_LABEL_MAX_LENGTH >> 2];
   gfx_animation_ctx_line_ticker_t line_ticker;
   gfx_animation_ctx_line_ticker_smooth_t line_ticker_smooth;
   float ticker_y_offset             = 0.0f;
   float ticker_top_fade_y_offset    = 0.0f;
   float ticker_bottom_fade_y_offset = 0.0f;
   float ticker_top_fade_alpha       = 0.0f;
   float ticker_bottom_fade_alpha    = 0.0f;
   float sublabel_x                  = node->x + xmb->margins_screen_left +
         xmb->icon_spacing_horizontal + xmb->margins_label_left;
   float sublabel_offset             = xmb->margins_label_top * 3.5f;
   float sublabel_y;
   float sublabel_height;

   if (xmb->use_ps3_layout)
   {
      float descender = xmb->font && xmb->font->metrics.descender > 0
         ? xmb->font->metrics.descender : xmb->font_size * 0.25f;
      float ascender = xmb->font2 && xmb->font2->metrics.ascender > 0
         ? xmb->font2->metrics.ascender : xmb->font2_size * 0.8f;
      /* The selected title's baseline is one label margin above the node. */
      sublabel_offset = MAX(xmb->font_size * 0.9f,
            descender + ascender + MAX(1.0f, xmb->font_size * 0.1f))
         - xmb->margins_label_top;
   }
   sublabel_y = xmb->margins_screen_top + node->y + sublabel_offset;
   sublabel_height = MAX(1.0f,
         (xmb->icon_spacing_vertical * ((1 + xmb->under_item_offset) - xmb->active_item_factor))
            - sublabel_offset - xmb->under_item_offset);

   entry_sublabel[0]                 = '\0';
   entry_sublabel_top_fade[0]        = '\0';
   entry_sublabel_bottom_fade[0]     = '\0';

   if (!show_entry_icons)
      sublabel_x -= xmb->icon_size;

   if (use_smooth_ticker)
   {
      line_ticker_smooth.fade_enabled         = true;
      line_ticker_smooth.type_enum            = menu_ticker_type;
      line_ticker_smooth.idx                  = ctx->p_anim->ticker_pixel_line_idx;

      line_ticker_smooth.font                 = xmb->font2;
      line_ticker_smooth.font_scale           = 1.0f;

      line_ticker_smooth.field_dims           = VIDEO_SCALE_PACK(
            (unsigned)sublabel_width,
            (unsigned)sublabel_height);

      line_ticker_smooth.src_str              = sublabel;
      line_ticker_smooth.dst_str              = entry_sublabel;
      line_ticker_smooth.dst_str_len          = sizeof(xmb->sublabel_ticker);
      line_ticker_smooth.y_offset             = &ticker_y_offset;

      line_ticker_smooth.top_fade_str         = entry_sublabel_top_fade;
      line_ticker_smooth.top_fade_str_len     = sizeof(entry_sublabel_top_fade);
      line_ticker_smooth.top_fade_y_offset    = &ticker_top_fade_y_offset;
      line_ticker_smooth.top_fade_alpha       = &ticker_top_fade_alpha;

      line_ticker_smooth.bottom_fade_str      = entry_sublabel_bottom_fade;
      line_ticker_smooth.bottom_fade_str_len  = sizeof(entry_sublabel_bottom_fade);
      line_ticker_smooth.bottom_fade_y_offset = &ticker_bottom_fade_y_offset;
      line_ticker_smooth.bottom_fade_alpha    = &ticker_bottom_fade_alpha;

      gfx_animation_line_ticker_smooth(ctx->p_anim, &line_ticker_smooth);
   }
   else
   {
      float line_height = roundf(xmb->font2 && xmb->font2->metrics.height > 0
            ? xmb->font2->metrics.height : xmb->font2_size * 1.7f);
      line_ticker.type_enum = menu_ticker_type;
      line_ticker.idx       = ctx->p_anim->ticker_idx;

      line_ticker.line_len  = (size_t)(line_ticker_width);
      /* Match the smooth ticker's budget using the cached font metrics. */
      line_ticker.max_lines = line_height > 0
         ? (size_t)(sublabel_height / line_height) : 4;

      line_ticker.s         = entry_sublabel;
      line_ticker.len       = sizeof(xmb->sublabel_ticker);
      line_ticker.str       = sublabel;
      line_ticker.wrap_scratch     = &xmb->wrap_scratch;
      line_ticker.wrap_scratch_cap = &xmb->wrap_scratch_cap;

      gfx_animation_line_ticker(ctx->p_anim, &line_ticker);
   }

   /* Draw sublabel */
   xmb_draw_text(shadows_enable, xmb, video_info,
         entry_sublabel,
         sublabel_x,
         ticker_y_offset + sublabel_y,
         1, label_alpha * xmb->alpha_list, TEXT_ALIGN_LEFT,
         ctx->video_dims, xmb->font2);

   /* Draw top/bottom line fade effect, if required */
   if (use_smooth_ticker)
   {
      if (     *entry_sublabel_top_fade
            && ticker_top_fade_alpha > 0.0f)
         xmb_draw_text(shadows_enable, xmb, video_info,
               entry_sublabel_top_fade,
               sublabel_x, ticker_top_fade_y_offset + sublabel_y,
               1, ticker_top_fade_alpha * label_alpha * xmb->alpha_list, TEXT_ALIGN_LEFT,
               ctx->video_dims, xmb->font2);

      if (     *entry_sublabel_bottom_fade
            && ticker_bottom_fade_alpha > 0.0f)
         xmb_draw_text(shadows_enable, xmb, video_info,
               entry_sublabel_bottom_fade,
               sublabel_x, ticker_bottom_fade_y_offset + sublabel_y,
               1, ticker_bottom_fade_alpha * label_alpha * xmb->alpha_list, TEXT_ALIGN_LEFT,
               ctx->video_dims, xmb->font2);
   }

   entry_sublabel[0] = '\0';
}

/* The caller owns entry's scratch path until this row finishes drawing. */
static const char *xmb_content_entry_path(struct menu_row_view *entry)
{
   char *base = (char*)path_basename(entry->path_buffer);
   char *extension = strrchr(base, '.');
   if (*base && extension != base)
   {
      if (extension)
         *extension = '\0';
      return base;
   }
   return entry->path;
}

/* Text and artwork must agree on whether a panel occupies the row.
 * Keep its space during a transition, release it on a confirmed miss. */
static bool xmb_thumbnail_visible(unsigned status, unsigned previous)
{
   return status == GFX_THUMBNAIL_STATUS_AVAILABLE
      || (status < GFX_THUMBNAIL_STATUS_AVAILABLE
            && previous <= GFX_THUMBNAIL_STATUS_AVAILABLE
            && previous != GFX_THUMBNAIL_STATUS_UNKNOWN);
}

static bool xmb_right_thumbnail_visible(const xmb_handle_t *xmb, gfx_thumbnail_path_data_t *path)
{
   return xmb->show_thumbnails && xmb_thumbnail_visible(xmb->thumbnails.right.status,
         xmb->thumbnails_right_status_prev) && gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_RIGHT);
}

static bool xmb_left_thumbnail_visible(const xmb_handle_t *xmb, gfx_thumbnail_path_data_t *path)
{
   return xmb_thumbnail_visible(xmb->thumbnails.left.status, xmb->thumbnails_left_status_prev)
      && (xmb->thumbnails.left.http_movie || gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_LEFT));
}

/* Resolve the panel once for the whole list. A stale thumbnail can
 * still be available after the selection has left the preview pane. */
static float xmb_playlist_artwork_inset(const xmb_handle_t *xmb,
      gfx_thumbnail_path_data_t *path, float width, unsigned scale, bool stacked)
{
   float box;
   if (!(xmb->is_playlist || xmb->is_explore_list)
         || xmb->is_playlist_information || !xmb->use_ps3_layout
         || !xmb->show_thumbnails || !xmb->fullscreen_thumbnails_available
         || (!xmb_right_thumbnail_visible(xmb, path)
            && !(stacked && xmb_left_thumbnail_visible(xmb, path))))
      return 0;

   /* The panel is centred in its box with a quarter-icon outer margin
    * and a half-icon gutter between the artwork and the text. */
   box = width - xmb->icon_size * 0.25f - xmb->margins_screen_left * xmb->scale_mod[5]
         - xmb->icon_spacing_horizontal * 5;
   return box > 0 && scale ? xmb->icon_size * 0.75f + box * (100 + scale) / 200.0f : 0;
}

static void xmb_draw_fitted_label(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      const char *text, float left, float y, float width,
      float scale, float alpha, bool centered, bool selected,
      const xmb_ticker_origin_t *origin);

/* Borrow from the cached playlist only for the current draw. The row
 * index may differ from the source index after filtering or sorting. */
static const char *xmb_playlist_core_caption(size_t index)
{
   const struct playlist_entry *item = NULL;
   playlist_get_index(playlist_get_cached(), index, &item);
   if (!item || string_is_empty(item->core_name)
         || string_is_equal(item->core_name, FILE_PATH_DETECT))
      return NULL;
   return item->core_name;
}

XMB_NOINLINE static int xmb_draw_item(
      xmb_draw_ctx_t *ctx,
      size_t i,
      size_t current)
{
   /* Only the heavily-used members are hoisted into locals.  The
    * pointees are not const-qualified and the body makes over a
    * hundred calls, so reading e.g. xmb through ctx at each of its 154
    * use sites would force a reload after every one of them.  The
    * members used a handful of times are left as ctx-> so the register
    * allocator is not handed sixteen values live across the whole
    * function; measured, hoisting all of them costs more than it
    * saves. */
   const video_frame_info_t *video_info     = ctx->video_info;
   xmb_handle_t             *xmb            = ctx->xmb;
   menu_rows_t              *list           = ctx->list;
   float                    *color          = ctx->color;
   unsigned                  video_dims     = ctx->video_dims;
   unsigned                  width          = VIDEO_SCALE_W(video_dims);
   unsigned                  height         = VIDEO_SCALE_H(video_dims);
   bool                      shadows_enable = ctx->shadows_enable;

   struct menu_row_view *entry = &xmb->draw_entry;
   const char *entry_path;
   const char *entry_label;
   float icon_x, icon_y, label_offset, value_offset, gfx_icon_x, gfx_icon_y, gfx_icon_height, gfx_icon_width;
   gfx_animation_ctx_ticker_t ticker;
   gfx_animation_ctx_ticker_smooth_t ticker_smooth;
   char tmp[NAME_MAX_LENGTH];
   const char *draw_text = tmp;
   unsigned ticker_x_offset            = 0;
   const char *ticker_str              = NULL;
   unsigned entry_type                 = 0;
   const float half_size               = xmb->icon_size / 2.0f;
   uintptr_t texture_switch            = 0;
   bool draw_text_value                = false;
   bool settings_link                  = false;
   int extra_margins_setting_left      = 0;
   unsigned ticker_limit               = 0;
   unsigned line_ticker_width          = 0;
   float label_x, value_x, text_right, label_width, value_width;
   float theme_width = 0.0f;
   float glyph_width, sublabel_width;
   xmb_node_t *node                    = (xmb_node_t*)list->list[i].userdata;
   bool use_smooth_ticker              = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
   enum gfx_animation_ticker_type menu_ticker_type
                                       = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   bool vertical_thumbnails            = ((video_info->menu.flags & VIDEO_MENU_FLAG_XMB_VERTICAL_THUMBNAILS) ? true : false);
   bool show_sublabels                 = ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS) ? true : false);
   bool show_entry_icons               = ((video_info->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS) ? true : false);
   bool show_switch_icons              = ((video_info->menu.flags & VIDEO_MENU_FLAG_XMB_SWITCH_ICONS) ? true : false);
   unsigned show_history_icons         = video_info->menu.playlist_show_history_icons;
   unsigned vertical_fade_factor       = video_info->menu.xmb_vertical_fade_factor;
   bool show_icon_thumbnail            = false;

   float draw_alpha, label_alpha;

   /* Initial ticker configuration */
   if (use_smooth_ticker)
   {
      ticker_smooth.idx           = ctx->p_anim->ticker_pixel_idx;
      ticker_smooth.font          = xmb->font;
      ticker_smooth.font_scale    = 1.0f;
      ticker_smooth.type_enum     = menu_ticker_type;
      ticker_smooth.spacer        = NULL;
      ticker_smooth.x_offset      = &ticker_x_offset;
      ticker_smooth.dst_str_width = NULL;
   }
   else
   {
      ticker.idx                  = ctx->p_anim->ticker_idx;
      ticker.type_enum            = menu_ticker_type;
      ticker.spacer               = NULL;
   }

   if (!node)
      return 0;

   draw_alpha  = node->alpha;
   label_alpha = node->label_alpha;
   /* Keep PSP labels legible throughout Settings. On PS3, lift only
    * the related rows. Preserve both endpoints of the fade. */
   if (i >= ctx->group_begin && i < ctx->group_end)
   {
      draw_alpha  += 0.8f * draw_alpha * (1.0f - draw_alpha);
      label_alpha += 0.8f * label_alpha * (1.0f - label_alpha);
   }
   else if (ctx->settings_page && !xmb->use_ps3_layout)
      label_alpha += 0.8f * label_alpha * (1.0f - label_alpha);

   tmp[0] = '\0';

   icon_y = xmb->margins_screen_top + node->y + half_size;

   if (icon_y < half_size)
      return 0;

   if (icon_y > height + xmb->icon_size)
      return -1;

   if (ctx->content_height)
   {
      float row_bottom = xmb->margins_screen_top + node->y
            + xmb->margins_label_top + xmb->font_size * 0.25f;
      if (show_entry_icons && !xmb->assets_missing)
         row_bottom = MAX(row_bottom, icon_y + half_size * node->zoom);
      if (row_bottom > ctx->content_height)
         return -1;
   }

   icon_x = node->x + xmb->margins_screen_left + xmb->icon_spacing_horizontal - half_size;

   if (icon_x < -half_size || icon_x > width)
      return 0;

   MENU_ENTRY_INITIALIZE((*entry));
   entry->rich_label = xmb->draw_title;
   entry->path_buffer = xmb->draw_fields.path;
   entry->value_buffer = xmb->draw_fields.value;
   entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                | MENU_ENTRY_FLAG_BASELINE_ENABLED;
   if (!menu_entry_has_browser_badge(list, i))
      entry->flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   if (list->list[i].type == FILE_TYPE_RPL_ENTRY && ctx->playlist_layout == XMB_PLAYLIST_DETAILS)
      show_sublabels = true;
   if (show_sublabels && i == current && width > 320 && height > 240)
      entry->sublabel_buffer = xmb->draw_sublabel;
   entry_path = menu_entry_get_draw(entry, i, list);
   entry_type               = entry->type;
   /* The list owns this identifier for the synchronous row draw. */
   entry_label = list->list[i].label ? list->list[i].label : "";

   if (entry_type == FILE_TYPE_CONTENTLIST_ENTRY)
      entry_path = xmb_content_entry_path(entry);

   /* Only show switch icons with bool type options */
   if (show_switch_icons && entry->setting_type == ST_BOOL)
   {
      if (     string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_DISABLED))
            || string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
      {
         if (GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SWITCH_OFF]))
            texture_switch  = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SWITCH_OFF]);
         else
            draw_text_value = true;
      }
      else if (string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_ENABLED))
            || string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)))
      {
         if (GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SWITCH_ON]))
            texture_switch  = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SWITCH_ON]);
         else
            draw_text_value = true;
      }
      else
         draw_text_value = true;
   }
   else
   {
      if (*entry->value)
      {
         bool found = false;
         if (string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE)))
         {
            settings_link = i == current && menu_entry_is_settings_link(entry);
            found = show_entry_icons && !settings_link;
         }
         else if (string_starts_with_size(entry->value, "(", STRLEN_CONST("("))
               && string_ends_with(entry->value, ")"))
         {
            if (
                     string_is_equal(entry->value, "(PRESET)")
                  || string_is_equal(entry->value, "(SHADER)")
                  || string_is_equal(entry->value, "(COMP)")
                  || string_is_equal(entry->value, "(CORE)")
                  || string_is_equal(entry->value, "(MOVIE)")
                  || string_is_equal(entry->value, "(MUSIC)")
                  || string_is_equal(entry->value, "(DIR)")
                  || string_is_equal(entry->value, "(RDB)")
                  || string_is_equal(entry->value, "(CURSOR)")
                  || string_is_equal(entry->value, "(CFILE)")
                  || string_is_equal(entry->value, "(FILE)")
                  || string_is_equal(entry->value, "(IMAGE)")
               )
               found = true;
         }

         if (!found)
            draw_text_value = true;
      }
      else
         draw_text_value = true;
   }

   switch (entry_type)
   {
      case FILE_TYPE_DOWNLOAD_CORE:
         /* Special margin for 'installed' tag value */
         extra_margins_setting_left = ((xmb->use_ps3_layout) ? 300 : 250) * xmb->last_scale_factor * xmb->scale_mod[2];
         break;
      default:
         if (!xmb->use_ps3_layout)
            break;
         if ((xmb->is_quick_menu && *xmb->savestate_thumbnail_file_path) || xmb->is_state_slot)
            extra_margins_setting_left = -(100 * xmb->last_scale_factor * xmb->scale_mod[2]);
         break;
   }

   label_x = node->x + xmb->margins_screen_left
         + xmb->icon_spacing_horizontal + xmb->margins_label_left
         - (!show_entry_icons ? xmb->icon_size : 0);
   value_x = node->x + xmb->margins_screen_left
         + xmb->icon_spacing_horizontal + xmb->margins_label_left
         + xmb->margins_setting_left + extra_margins_setting_left;
   text_right = width - MAX(8.0f, xmb->icon_size / 4.0f);
   if (menu_pad_column() || menu_setting_has_input_preview(ctx->menu_st->stick_preview.id))
   {
      text_right -= menu_pad_column() ? width / 3 : width / 5;
      value_x = MIN(value_x, label_x + MAX(0.0f, text_right - label_x) * 0.65f);
      if (texture_switch)
         value_x = MIN(value_x, text_right - xmb->icon_size);
   }
   text_right = MIN(text_right, width - ctx->artwork_inset);

   if (vertical_fade_factor && i != current)
   {
      float edge_alpha;
      float icon_space = xmb->icon_spacing_vertical;
      float scr_margin = xmb->margins_screen_top + height / 1600.0f;
      float factor     = vertical_fade_factor * height / 400.0f;

      if (!xmb->use_ps3_layout)
         scr_margin -= icon_space / 8.0f;

      edge_alpha = (i < current)
            ? (node->y + scr_margin) / factor
            : (height - node->y - scr_margin + icon_space) / factor;
      edge_alpha = MAX(0.01f, MIN(edge_alpha, 1.0f));
      draw_alpha  *= edge_alpha;
      label_alpha *= edge_alpha;
   }

   if (entry->dropdown_id != MSG_UNKNOWN
         || entry->enum_idx == MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME)
   {
      bool current = entry->enum_idx == MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME;
      float opacity = MIN(label_alpha * xmb->alpha_list, xmb->alpha);
      unsigned w = (unsigned)(xmb->font_size * 4.0f);
      int left = (int)MIN(value_x - w, text_right - xmb->icon_size - w);
      if (current)
         left -= (int)xmb->font_size;
      if (w >= 32 && left > label_x + 6 * xmb->font_size)
      {
         if (current || entry->dropdown_id == MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME)
         {
            unsigned h = w / 4;
            unsigned corner;
            float previous_alpha[4];
            float *gradient = xmb_gradient_ident(current
                  ? config_get_ptr()->uints.menu_xmb_color_theme
                  : entry->dropdown_value);
            /* Borrow the shared palette for this synchronous draw, then
             * restore its alpha before another row or background uses it. */
            for (corner = 0; corner < 4; corner++)
               previous_alpha[corner] = gradient[corner * 4 + 3];
            gfx_display_set_alpha(gradient, MAX(0.0f, MIN(1.0f, opacity)));
            gfx_display_draw_quad(ctx->p_disp, ctx->userdata, video_dims, left,
                  (int)(xmb->margins_screen_top + node->y + xmb->margins_label_top
                     - xmb->font_size * 0.4f) - (int)h / 2,
                  VIDEO_SCALE_PACK(w, h), video_dims,
                  gradient, NULL);
            for (corner = 0; corner < 4; corner++)
               gradient[corner * 4 + 3] = previous_alpha[corner];
         }
         else
            menu_dropdown_gpu_row(ctx->p_disp, ctx->userdata, video_dims, entry, left,
               (int)(xmb->margins_screen_top + node->y + xmb->margins_label_top
                  - xmb->font_size * 0.4f), w,
               FONT_COLOR_RGBA(video_info->menu.font_color_red,
                  video_info->menu.font_color_green, video_info->menu.font_color_blue,
                  (uint8_t)(255 * MAX(0.0f, MIN(1.0f, opacity)))), &ctx->dropdown_setting);
         if (current)
            theme_width = value_x - left;
         else
            text_right = left - xmb->font_size;
      }
   }

   value_width    = MAX(0.0f, text_right - value_x);
   sublabel_width = MAX(0.0f, text_right - label_x);
   if (entry->bind_key || (draw_text_value && *entry->value) || texture_switch)
      text_right = MIN(text_right, value_x - xmb->font_size);
   label_width = MAX(0.0f, text_right - label_x - theme_width);
   glyph_width = MAX(1.0f, xmb->font_glyph_width);
   ticker_limit = (unsigned)(label_width / glyph_width);
   glyph_width = MAX(1.0f, xmb->font2_glyph_width);
   line_ticker_width = (unsigned)(sublabel_width / glyph_width);

   if (*entry->rich_label)
      ticker_str                = entry->rich_label;
   else
      ticker_str                = entry_path;

   if (use_smooth_ticker)
   {
      ticker_smooth.selected    = (i == current);
      ticker_smooth.field_width = (unsigned)label_width;
      ticker_smooth.src_str     = ticker_str;
      ticker_smooth.dst_str     = tmp;
      ticker_smooth.dst_str_len = sizeof(tmp);

      if (ticker_smooth.src_str)
      {
         if (list->browser_sortable && menu_entry_is_filename(entry->type))
            gfx_animation_ticker_smooth_filename(&ticker_smooth, &draw_text);
         else
            gfx_animation_ticker_smooth_view(&ticker_smooth, &draw_text);
      }
   }
   else
   {
      ticker.selected           = (i == current);
      ticker.len                = ticker_limit;
      ticker.str                = ticker_str;
      ticker.s                  = tmp;
      ticker.s_len              = sizeof(tmp);

      if (ticker.str)
      {
         if (list->browser_sortable && menu_entry_is_filename(entry->type))
            gfx_animation_ticker_filename(&ticker, &draw_text);
         else
            gfx_animation_ticker_view(&ticker, &draw_text);
      }
   }

   label_offset = xmb->margins_label_top;

   if (ctx->playlist_layout == XMB_PLAYLIST_TWO_LINES && entry_type == FILE_TYPE_RPL_ENTRY)
   {
      const char *core = xmb_playlist_core_caption(entry->entry_idx);
      float baseline = xmb->margins_screen_top + node->y;
      float scale = MIN(0.68f, xmb->font2_size / MAX(1.0f, xmb->font_size));
      float gap = xmb->font_size * (scale + 0.25f);
      float bottom = ctx->content_height ? ctx->content_height : height;
      if (core && gap + xmb->font_size <= xmb->icon_spacing_vertical
            && baseline + label_offset + gap * 0.5f + xmb->font_size * 0.2f <= bottom)
      {
         label_offset -= gap * 0.5f;
         xmb_draw_fitted_label(xmb, video_info, shadows_enable, core, label_x,
               baseline + label_offset + gap, label_width, scale,
               label_alpha * xmb->alpha_list * 0.78f, false, i == current, NULL);
      }
   }
   else if (*entry->sublabel)
   {
      label_offset = -xmb->margins_label_top;
      xmb_draw_item_sublabel(ctx, node, entry->sublabel,
            menu_ticker_type, line_ticker_width,
            use_smooth_ticker, show_entry_icons, label_alpha, sublabel_width);
   }

   value_offset = xmb->use_ps3_layout ? label_offset : xmb->margins_label_top;

   /* Draw entry index of current selection */
   if (     i == current
         && *xmb->entry_index_str)
   {
      float entry_idx_margin = 12 * xmb->last_scale_factor;
      float x_position       = width - entry_idx_margin;
      float y_position       = height - entry_idx_margin;
      y_position -= xmb_action_bar_height(xmb, video_dims);

      xmb_draw_text(shadows_enable, xmb, video_info,
            xmb->entry_index_str, x_position, y_position,
            1, vertical_thumbnails ? label_alpha : 1,
            TEXT_ALIGN_RIGHT, video_dims, xmb->font);
   }

   /* Entry label */
   xmb_draw_text_internal(shadows_enable, xmb, video_info, draw_text,
         (float)ticker_x_offset
               + node->x
               + xmb->margins_screen_left
               + xmb->icon_spacing_horizontal
               - (!show_entry_icons ? xmb->icon_size : 0)
               + xmb->margins_label_left,
         xmb->margins_screen_top
               + node->y
               + label_offset,
         1, label_alpha * xmb->alpha_list, TEXT_ALIGN_LEFT,
         video_dims, xmb->font, false, i == current);

   /* Entry value */
   if (entry->bind_key)
   {
      float h = xmb->font_size * 1.15f;
      float advance = h * (menu_bind_key_width(entry->bind_key) * 0.1f + 0.3f);
      float opacity = MIN(label_alpha * xmb->alpha_list, xmb->alpha);
      uint32_t tint = FONT_COLOR_RGBA(video_info->menu.font_color_red,
            video_info->menu.font_color_green, video_info->menu.font_color_blue, 255);
      if (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
         tint = menu_value_changed_tint(&xmb->changed_tint, tint, xmb->changed_setting_color);
      menu_bind_key_draw(ctx->p_disp, ctx->userdata, video_dims, entry->bind_key,
            value_x, xmb->margins_screen_top + node->y + value_offset
            - xmb->font_size * 0.35f, h,
            (tint & 0xffffff00) | (uint8_t)(255 * MAX(0.0f, MIN(1.0f, opacity))));
      value_x += advance;
      value_width = MAX(0.0f, value_width - advance);
   }
   if (draw_text_value && *entry->value)
   {
      unsigned value_pixels = 0;
      bool use_chevron = settings_link && !xmb_bitmap_font(xmb);
      tmp[0]                       = '\0';
      draw_text = tmp;

      if (settings_link)
         draw_text = use_chevron ? "\xe2\x80\xba" : ">";
      else if (use_smooth_ticker)
      {
         ticker_smooth.selected    = (i == current);
         ticker_smooth.field_width = (unsigned)value_width;
         ticker_smooth.src_str     = entry->value;
         ticker_smooth.dst_str_width = &value_pixels;
         ticker_smooth.dst_str     = tmp;
         ticker_smooth.dst_str_len = sizeof(tmp);

         gfx_animation_ticker_smooth_view(&ticker_smooth, &draw_text);
      }
      else
      {
         ticker.s                  = tmp;
         ticker.s_len              = sizeof(tmp);
         ticker.len                = (unsigned)(value_width / MAX(1.0f, xmb->font_glyph_width));
         ticker.selected           = (i == current);
         ticker.str                = entry->value;

         gfx_animation_ticker_view(&ticker, &draw_text);
      }
      /* Keep the scale on the value baseline, clear of the full-width
       * description below. A scrolling value needs the entire field. */
      if ((i == current || menu_shader_slider(entry)) && draw_text == entry->value && *draw_text
            && menu_setting_has_scale(entry))
      {
         float opacity = MIN(label_alpha * xmb->alpha_list, xmb->alpha);
         float offset = (use_smooth_ticker ? (float)value_pixels :
               (float)font_driver_get_message_width(xmb->font, draw_text,
                     strlen(draw_text), 1.0f)) + xmb->font_size * 0.75f;
         unsigned w;
         uint32_t meter_color;
         /* Keep the meter fixed across changes in sign or digit count. */
         const char *meter_sample = menu_shader_slider(entry)
               ? "0000.00" : menu_setting_meter_sample(entry->enum_idx);
         if (meter_sample)
         {
            float reserve = font_driver_get_message_width(xmb->font, meter_sample,
                  strlen(meter_sample), 1.0f) + xmb->font_size * 0.75f;
            offset = MAX(offset, reserve);
         }
         else if (menu_setting_needs_five_chars(entry->enum_idx))
            offset = MAX(offset, xmb->font_size * 4.0f);
         else if (menu_setting_is_runahead_count(entry->enum_idx))
            offset = MAX(offset, xmb->font_size * 1.75f);
         else if (menu_setting_is_overlay_position(entry->enum_idx))
            offset = MAX(offset, xmb->font_size * 4.5f);
         else if (menu_setting_has_zero_center(entry->enum_idx)
               || entry->enum_idx == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN)
            offset = MAX(offset, xmb->font_size * 3.25f);
         else if (entry->enum_idx == MENU_ENUM_LABEL_XMB_ALPHA_FACTOR
               || entry->enum_idx == MENU_ENUM_LABEL_XMB_RIBBON_OPACITY
               || entry->enum_idx == MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR
               || entry->enum_idx == MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD
               || entry->enum_idx == MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED
               || entry->enum_idx == MENU_ENUM_LABEL_MENU_TICKER_SPEED)
            offset = MAX(offset, xmb->font_size * 4.0f);
         else if (entry->enum_idx == MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT)
            offset = MAX(offset, xmb->font_size * 8.0f);
         w = (unsigned)MAX(0.0f, MIN(value_width - offset, xmb->font_size * 4.0f));
         meter_color = FONT_COLOR_RGBA(video_info->menu.font_color_red,
               video_info->menu.font_color_green, video_info->menu.font_color_blue,
               (uint8_t)(255 * MAX(0.0f, MIN(1.0f, opacity))));
         menu_setting_meter_draw(ctx->p_disp, ctx->userdata, video_dims,
               entry, (int)(value_x + offset), (int)(xmb->margins_screen_top
                  + node->y + value_offset - xmb->font_size * 0.4f),
               w, meter_color, MENU_METER_SEGMENTS);
      }
      xmb_draw_text_internal(shadows_enable, xmb, video_info, draw_text,
            (float)ticker_x_offset + value_x,
            xmb->margins_screen_top
                  + node->y
                  + value_offset + (use_chevron ? xmb->font_size * 0.2f : 0.0f),
            use_chevron ? 1.6f : 1.0f, label_alpha * xmb->alpha_list, TEXT_ALIGN_LEFT,
            video_dims, xmb->font,
            (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS) != 0, false);
   }

   gfx_display_set_alpha(color, MIN(draw_alpha * xmb->alpha_list, xmb->alpha));

   /* Entry icon */
   if (     (!xmb->assets_missing)
         && (color[3] != 0)
         && show_entry_icons
         && (  (entry->flags & MENU_ENTRY_FLAG_CHECKED)
            || !( entry_type >= MENU_SETTING_DROPDOWN_ITEM
               && entry_type <= MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL))
      )
   {
      uintptr_t texture = entry->setting_type == ST_DIR && menu_directory_settings_active()
            ? GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FOLDER])
            : xmb_icon_get_id(xmb, ctx->core_node, node,
            entry->enum_idx, entry_path, entry_label,
            entry_type, (i == current), entry->flags & MENU_ENTRY_FLAG_CHECKED,
            video_info->menu.input_turbo_bind,
            video_info->menu.input_turbo_button);
      float scale_factor       = node->zoom;
      if (xmb->main_layout)
         scale_factor *= xmb->main_editor.history[xmb->main_editor.at].scale[0] * 0.01f;
      if (node->core_platform && !(entry->flags & MENU_ENTRY_FLAG_CHECKED))
      {
         unsigned id = node->core_platform;
         uintptr_t system = id >= MENU_PLATFORM_COUNT
               ? (id - MENU_PLATFORM_COUNT < xmb->mono_core_count
                  ? GFX_SURFACE_HANDLE(xmb->mono_core_icons[id - MENU_PLATFORM_COUNT].surface)
                  : 0)
               : GFX_SURFACE_HANDLE(xmb->core_art.icons[id]);
         if (system)
            texture = system;
      }

      if (i != current)
      {
         /* Differentiate the basic setting icon from the rest */
         if (texture == GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SUBSETTING]))
            gfx_display_set_alpha(color, MIN(draw_alpha / 2.0f, xmb->alpha));
         /* Highlight active icon more by dimming all passives */
         else
            gfx_display_set_alpha(color, MIN(draw_alpha / 1.25f, xmb->alpha));
      }

      /* Playlist manager icons */
      if (xmb->depth == 3 && entry->enum_idx == MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS)
      {
         if (string_is_equal(entry->rich_label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB)))
            texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_HISTORY]);
         else if (string_is_equal(entry->rich_label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB)))
            texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FAVORITES]);
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
         else if (string_is_equal(entry->rich_label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB)))
            texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGES]);
#endif
         else if (string_is_equal(entry->rich_label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB)))
            texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MUSICS]);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
         else if (string_is_equal(entry->rich_label, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB)))
            texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_MOVIES]);
#endif
         else if (i < xmb->horizontal_list.size)
         {
            xmb_node_t *sidebar_node = NULL;
            unsigned offset          = 0;

            /* Ignore Explore Views */
            for (offset = 0; offset < xmb->horizontal_list.size; offset++)
            {
               char playlist_file_noext[NAME_MAX_LENGTH];
               fill_pathname(playlist_file_noext, xmb->horizontal_list.list[offset].path, "",
                     sizeof(playlist_file_noext));
               if (string_is_equal(playlist_file_noext, entry->rich_label))
                  break;
            }

            /* Search loop misses leave offset == horizontal_list.size;
             * indexing the list with it reads out of bounds */
            sidebar_node = (offset < xmb->horizontal_list.size)
                  ? (xmb_node_t*)menu_rows_get_userdata_at_offset(&xmb->horizontal_list, offset)
                  : NULL;
            if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->icon))
               texture = GFX_SURFACE_HANDLE(sidebar_node->icon);
         }
      }
      /* "Main Menu" playlists */
      else if (xmb->depth == 2 && entry_type == FILE_TYPE_PLAYLIST_COLLECTION)
      {
         xmb_node_t *sidebar_node = NULL;
         size_t offset            = list->list[i].entry_idx;

         /* Search for sorted icon order */
         if (((video_info->menu.flags & VIDEO_MENU_FLAG_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME) ? true : false))
         {
            for (offset = 0; offset < xmb->horizontal_list.size; offset++)
            {
               char playlist_file_noext[NAME_MAX_LENGTH];
               fill_pathname(playlist_file_noext,
                     xmb->horizontal_list.list[offset].path, "",
                     sizeof(playlist_file_noext));
               if (string_is_equal(playlist_file_noext, entry->rich_label))
                  break;
            }
         }

         /* offset is either the entry's untrusted entry_idx or a
          * search-loop result that equals horizontal_list.size on a
          * miss - both can point past the end of the list, so it must
          * be bounds-checked, not merely the list checked as
          * non-empty */
         sidebar_node = (offset < xmb->horizontal_list.size)
               ? (xmb_node_t*)menu_rows_get_userdata_at_offset(&xmb->horizontal_list, offset)
               : NULL;

         if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->icon))
            texture = GFX_SURFACE_HANDLE(sidebar_node->icon);
      }
      /* History/Favorite console specific content icons */
      else if (entry_type == FILE_TYPE_RPL_ENTRY
            && show_history_icons != PLAYLIST_SHOW_HISTORY_ICONS_DEFAULT)
      {
         switch (xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr))
         {
            case XMB_SYSTEM_TAB_MAIN:
               {
                  /* Special fall-through for "Main Menu" > Playlists > History/Favorites */
                  char title[NAME_MAX_LENGTH];
                  bool is_history = false;

                  menu_entries_get_title(title, sizeof(title));
                  is_history =
                           string_is_equal(title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_HISTORY))
                        || string_is_equal(title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_GOTO_FAVORITES));

                  /* Reset unknown file icon */
                  if (is_history || xmb->is_quick_menu)
                     texture = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);

                  /* Force "Main Menu" playlists to use content icon
                   * inside the playlist regardless of the option,
                   * since playlists themselves use the main icon */
                  if (!is_history && (xmb->is_quick_menu || xmb->depth > 2))
                     show_history_icons = PLAYLIST_SHOW_HISTORY_ICONS_CONTENT;
               }
            case XMB_SYSTEM_TAB_HISTORY:
            case XMB_SYSTEM_TAB_FAVORITES:
               {
                  const struct playlist_entry *pl_entry = NULL;

                  playlist_get_index(playlist_get_cached(), entry->entry_idx, &pl_entry);

                  if (pl_entry)
                     texture = xmb_database_icon(xmb, pl_entry->db_name,
                           show_history_icons, texture);
               }
               break;
            default:
               break;
         }
      }

      gfx_icon_x      = icon_x;
      gfx_icon_y      = icon_y;
      gfx_icon_height = gfx_icon_width = xmb->icon_size;

      show_icon_thumbnail =
               xmb->is_playlist
            && node->thumbnail_icon
            && config_get_ptr()->uints.menu_icon_thumbnails
            && node->thumbnail_icon->status == GFX_THUMBNAIL_STATUS_AVAILABLE;

      if (show_icon_thumbnail)
      {
         float gfx_icon_width_draw, gfx_icon_height_draw, gfx_icon_aspect;
         float gfx_icon_x_end = icon_x + xmb->icon_size;
         float zoom_mp        = (xmb->use_ps3_layout) ? 2.0f : 1.0f;
         bool zoom            = (i == current);

         texture = node->thumbnail_icon->texture;

         /* Show selected item as "current menu" icon instead */
         if (zoom)
            gfx_display_set_alpha(color, 0);

         /* More active zoom */
         if (zoom)
            gfx_icon_height = (xmb->icon_size * zoom_mp);

         /* More width room for non-squares */
         gfx_icon_width  = (gfx_icon_height * 1.5f);
         gfx_icon_aspect = (gfx_icon_width / gfx_icon_height);

         gfx_thumbnail_get_draw_dimensions(
               node->thumbnail_icon,
               VIDEO_SCALE_PACK(gfx_icon_width, gfx_icon_height), 1.0f,
               &gfx_icon_width_draw, &gfx_icon_height_draw);

         gfx_icon_width_draw  = ceil(gfx_icon_width_draw);
         gfx_icon_height_draw = ceil(gfx_icon_height_draw);

         /* Match center with normal icons */
         icon_x -= (gfx_icon_width / 6.0f);

         if (xmb->use_ps3_layout)
         {
            /* Align current to right instead of center */
            if (zoom)
               icon_x -= (gfx_icon_width_draw / 2.0f) + (gfx_icon_width / 24.0f);

            /* Center alignments */
            gfx_icon_x = icon_x + (gfx_icon_width - gfx_icon_width_draw) / 2.0f;

            /* Limit current maximum right aligment */
            if (zoom && gfx_icon_x + gfx_icon_width_draw > gfx_icon_x_end)
               gfx_icon_x -= (gfx_icon_x_end - gfx_icon_width_draw - gfx_icon_x);

         }
         else
         {
            float icon_x_orig = gfx_icon_x;

            /* Center alignments */
            gfx_icon_x = icon_x + (gfx_icon_width - gfx_icon_width_draw) / 2.0f;

            /* Limit current maximum left alignment */
            if (zoom && gfx_icon_x < icon_x_orig)
               gfx_icon_x -= gfx_icon_x - icon_x_orig;

            /* Limit current maximum right aligment */
            if (zoom && gfx_icon_x + gfx_icon_width_draw > gfx_icon_x_end)
            {
               gfx_icon_width_draw  = gfx_icon_x_end - gfx_icon_x;
               gfx_icon_height_draw = gfx_icon_width_draw / gfx_icon_aspect;
            }
         }

         gfx_icon_y = icon_y - (gfx_icon_height - gfx_icon_height_draw) / 2.0f;
         if (zoom && xmb->use_ps3_layout)
            gfx_icon_y += (xmb->icon_size / 1.5f);

         gfx_icon_width  = gfx_icon_width_draw;
         gfx_icon_height = gfx_icon_height_draw;
      }
      xmb_draw_icon(
            ctx->userdata,
            ctx->p_disp,
            ctx->dispctx,
            video_dims,
            (show_icon_thumbnail) ? false : shadows_enable,
            /* Keep selection crisp, matching the contextual parent view. */
            i != current && (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
            gfx_icon_width,
            gfx_icon_height,
            texture,
            gfx_icon_x,
            gfx_icon_y,
            xmb->alpha,
            0,
            scale_factor,
            &color[0],
            xmb->shadow_offset,
            ctx->mymat);
   }

   /* Switch icon ON/OFF */
   if (     !xmb->assets_missing
         && texture_switch != 0
         && color[3] != 0)
   {
      float tinted_switch_color[16];
      float *switch_color = &color[0];
      float switch_x = node->x + xmb->margins_screen_left
            + xmb->icon_spacing_horizontal + xmb->icon_size * 0.5f
            + xmb->margins_setting_left;
      if (menu_pad_column() || menu_setting_has_input_preview(ctx->menu_st->stick_preview.id))
         switch_x = value_x;
      if (i == current && menu_setting_has_fixed_diagram(entry))
      {
         float left = switch_x + xmb->icon_size + xmb->font_size * 0.75f;
         unsigned w = (unsigned)MAX(0.0f, MIN(width - left, xmb->font_size * 4.0f));
         menu_setting_meter_draw(ctx->p_disp, ctx->userdata, video_dims, entry,
               (int)left, (int)(xmb->margins_screen_top + node->y
                  + value_offset - xmb->margins_label_top), w,
               FONT_COLOR_RGBA(video_info->menu.font_color_red, video_info->menu.font_color_green,
                  video_info->menu.font_color_blue, (uint8_t)(255 * MIN(draw_alpha, xmb->alpha))),
               MENU_METER_SEGMENTS);
      }
      if (texture_switch == GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_SWITCH_OFF]))
         gfx_display_set_alpha(color, MIN(draw_alpha * 0.8f, xmb->alpha));
      else
         gfx_display_set_alpha(color, MIN(draw_alpha, xmb->alpha));

      /* Tint directly into the switch vertices, preserving the shared row colour. */
      if (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
      {
         unsigned j;
         uint32_t tint = menu_value_changed_tint(&xmb->changed_tint,
               FONT_COLOR_RGBA(
                  video_info->menu.font_color_red,
                  video_info->menu.font_color_green,
                  video_info->menu.font_color_blue, 255),
               xmb->changed_setting_color);
         float red   = ((tint >> 24) & 0xff) * (1.0f / 255.0f);
         float green = ((tint >> 16) & 0xff) * (1.0f / 255.0f);
         float blue  = ((tint >>  8) & 0xff) * (1.0f / 255.0f);
         switch_color = tinted_switch_color;
         for (j = 0; j < 16; j += 4)
         {
            switch_color[j]     = color[j]     * red;
            switch_color[j + 1] = color[j + 1] * green;
            switch_color[j + 2] = color[j + 2] * blue;
            switch_color[j + 3] = color[j + 3];
         }
      }
      xmb_draw_icon(
            ctx->userdata,
            ctx->p_disp,
            ctx->dispctx,
            video_dims,
            shadows_enable,
            (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
            xmb->icon_size,
            xmb->icon_size,
            texture_switch,
            switch_x,
            xmb->margins_screen_top + node->y + xmb->icon_size / 2.0
               + value_offset - xmb->margins_label_top,
            draw_alpha,
            0,
            1,
            switch_color,
            xmb->shadow_offset,
            ctx->mymat);
   }

   /* Current selection indicator arrow for compact mode */
   if (!show_entry_icons)
   {
      uintptr_t tex = (
               !xmb->assets_missing
            && i == current
            && video_info->menu.xmb_current_menu_icon != XMB_CURRENT_MENU_ICON_NORMAL)
                  ? GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ARROW]) : 0;
      int icon_size = xmb->icon_size;
      int current_x = xmb->margins_screen_left + (icon_size / 3.0f);
      int current_y = xmb->margins_screen_top
            + (icon_size / 2.0f)
            + (xmb->icon_spacing_vertical * xmb->active_item_factor);

      gfx_display_set_alpha(color, MIN(xmb->items_passive_alpha, xmb->alpha));

      /* Checked dropdown indicator replaces arrow */
      if (!xmb->assets_missing && entry->flags & MENU_ENTRY_FLAG_CHECKED)
      {
         current_y = icon_y;
         tex = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
      }

      if (tex)
      {
         xmb_draw_icon(
               ctx->userdata,
               ctx->p_disp,
               ctx->dispctx,
               video_dims,
               shadows_enable,
               (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
               icon_size,
               icon_size,
               tex,
               current_x,
               current_y,
               draw_alpha,
               (entry->flags & MENU_ENTRY_FLAG_CHECKED) ? 0 : M_PI,
               0.5f,
               &color[0],
               xmb->shadow_offset,
               ctx->mymat);
      }
      else if (xmb->assets_missing)
      {
         /* RGUI-like missing assets fallback for current and checked items */
         if (i == current)
            xmb_draw_text(shadows_enable, xmb, video_info,
                  ">",
                  xmb->margins_screen_left + xmb->margins_label_left,
                  xmb->margins_screen_top + node->y + label_offset,
                  1,
                  label_alpha * xmb->alpha_list,
                  TEXT_ALIGN_LEFT,
                  video_dims,
                  xmb->font);

         if (entry->flags & MENU_ENTRY_FLAG_CHECKED)
            xmb_draw_text(shadows_enable, xmb, video_info,
                  "|",
                  xmb->margins_screen_left + (xmb->margins_label_left * 1.33f),
                  xmb->margins_screen_top + node->y + label_offset,
                  1,
                  label_alpha * xmb->alpha_list,
                  TEXT_ALIGN_LEFT,
                  video_dims,
                  xmb->font);
      }
   }

   return 0;
}

static void xmb_draw_items(
      void *userdata,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      gfx_animation_t *p_anim,
      struct menu_state *menu_st,
      const video_frame_info_t *video_info,
      unsigned video_dims,
      bool shadows_enable,
      xmb_handle_t *xmb,
      menu_rows_t *list,
      size_t current,
      size_t cat_selection_ptr,
      float *color,
      math_matrix_4x4 *mymat)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   xmb_draw_ctx_t ctx;
   bool bar_visible;
   int bar_y;
   size_t i;
   unsigned first, last;
   size_t end            = 0;

   if (!list)
      return;

   bar_visible = xmb_action_bar_visible(xmb);
   bar_y = (int)video_height;
   if (bar_visible)
      bar_y -= XMB_ACTION_BAR_HEIGHT(xmb->font_size, video_height);

   if (list->browser_status)
      xmb_draw_text(shadows_enable, xmb, video_info,
            msg_hash_to_str((enum msg_hash_enums)list->browser_status),
            VIDEO_SCALE_W(video_dims) * 0.5f,
            (xmb->margins_screen_top + bar_y) * 0.5f,
            1, xmb->alpha_list, TEXT_ALIGN_CENTER, video_dims, xmb->font);

   if (!list->size)
      return;

   end                   = list->size;
   xmb_calculate_visible_range(xmb, video_height, end, (unsigned)current, &first, &last);

   ctx.menu_st           = menu_st;
   ctx.userdata          = userdata;
   ctx.p_disp            = p_disp;
   ctx.p_anim            = p_anim;
   ctx.dispctx           = dispctx;
   ctx.video_info        = video_info;
   ctx.mymat             = mymat;
   ctx.xmb               = xmb;
   ctx.dropdown_setting  = NULL;
   ctx.core_node         = NULL;
   ctx.list              = list;
   ctx.color             = color;
   ctx.video_dims        = video_dims;
   ctx.content_height    = bar_visible ? (unsigned)bar_y : 0;
   ctx.playlist_layout   = config_get_ptr()->uints.xmb_playlist_layout;
   ctx.artwork_inset     = xmb_playlist_artwork_inset(xmb, menu_st->thumbnail_path_data,
         VIDEO_SCALE_W(video_dims), video_info->menu.xmb_thumbnail_scale_factor,
         (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_VERTICAL_THUMBNAILS) != 0);
   ctx.shadows_enable    = shadows_enable;
   ctx.settings_page     = menu_st->entries.list && menu_has_settings_groups(
         MENU_LIST_GET(menu_st->entries.list, 0), MENU_SETTINGS_TAB);
   ctx.group_begin = ctx.group_end = 0;
   if (ctx.settings_page && current < end && current >= first && current <= last)
   {
      menu_settings_span_t span = {0};
      menu_settings_group_span(list, first, last < end ? last + 1 : end,
            current, &span);
      ctx.group_begin = span.first;
      ctx.group_end   = span.end;
   }

   if (cat_selection_ptr > xmb->system_tab_end)
      ctx.core_node      = xmb_get_userdata_from_horizontal_list(
            xmb, (unsigned)(cat_selection_ptr - (xmb->system_tab_end + 1)));

   for (i = first; i <= last; i++)
   {
      if (xmb_draw_item(&ctx, i, current) == -1)
         break;
   }
}

static void xmb_draw_fitted_label(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      const char *text, float left, float y, float width,
      float scale, float alpha, bool centered, bool selected,
      const xmb_ticker_origin_t *origin)
{
   const char *view = text;
   unsigned offset = 0;
   char clipped[NAME_MAX_LENGTH];
   float text_width;
   if (string_is_empty(text) || width < 1.0f || alpha <= 0.0f)
      return;
   text_width = font_driver_get_message_width(xmb->font, text, strlen(text), scale);
   if (text_width > width)
   {
      if (video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH)
      {
         gfx_animation_ctx_ticker_smooth_t ticker;
         memset(&ticker, 0, sizeof(ticker));
         ticker.idx = anim_get_ptr()->ticker_pixel_idx;
         if (origin)
            ticker.idx = ticker.idx >= origin->pixel ? ticker.idx - origin->pixel : 0;
         ticker.font = xmb->font;
         ticker.font_scale = scale;
         ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
         ticker.selected = selected;
         ticker.field_width = (unsigned)width;
         ticker.src_str = text;
         ticker.dst_str = clipped;
         ticker.dst_str_len = sizeof(clipped);
         ticker.x_offset = &offset;
         gfx_animation_ticker_smooth_view(&ticker, &view);
      }
      else
      {
         gfx_animation_ctx_ticker_t ticker;
         memset(&ticker, 0, sizeof(ticker));
         ticker.idx = anim_get_ptr()->ticker_idx;
         if (origin)
            ticker.idx = ticker.idx >= origin->step ? ticker.idx - origin->step : 0;
         ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
         ticker.selected = selected;
         ticker.len = (unsigned)(width / MAX(1.0f, xmb->font_glyph_width * scale));
         ticker.str = text;
         ticker.s = clipped;
         ticker.s_len = sizeof(clipped);
         gfx_animation_ticker_view(&ticker, &view);
      }
   }
   else if (centered)
      left += (width - text_width) * 0.5f;
   xmb_draw_text_internal(shadows, xmb, video_info, view, left + offset, y,
         scale, alpha, TEXT_ALIGN_LEFT, video_info->dims, xmb->font,
         false, selected && origin != NULL);
}

/* Strings and texture handles are borrowed for this synchronous draw. */
static void xmb_status_layout(const xmb_handle_t *xmb, unsigned dims,
      const xmb_status_data_t *data, xmb_status_layout_t *layout)
{
   float width = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   float font = MAX(7.0f, xmb->font_size);
   float right_pad = MAX(8.0f, width * 0.055f);
   float padding = MAX(8.0f, font * 0.75f);
   float gap = MAX(4.0f, font * 0.35f);
   float date_units = data->timedate ? MAX(0, data->timedate_width) : 0;
   float battery_units = data->battery ? MAX(0, data->battery_width) : 0;
   float group_gap = data->timedate && data->battery ? font * 0.8f : 0;
   float units, available, date_available;
   bool clock = data->timedate && data->clock_icon;
   bool battery_icon = data->battery && data->battery_icon;
   if (clock)
      date_units += font * 1.25f + gap;
   if (battery_icon)
      battery_units += font * 1.25f + gap;
   units = date_units + battery_units + group_gap;
   layout->scale = width > 480 ? 0.8f : 1.0f;
   available = MAX(1.0f, width - MAX(4.0f, width * 0.02f) - right_pad - padding);
   if (units > 0)
      layout->scale = MAX(0.65f, MIN(layout->scale, available / units));
   layout->icon_size = font * layout->scale * 1.25f;
   layout->width = MIN(MAX(1.0f, width - MAX(4.0f, width * 0.02f)),
         units * layout->scale + right_pad + padding);
   layout->x = width - layout->width;
   layout->y = MAX(2.0f, height * 0.07f);
   layout->height = MAX(24.0f, MAX(height * 0.052f, font * layout->scale * 2.15f));
   layout->height = MAX(1.0f, MIN(layout->height, height - layout->y - 2.0f));
   layout->baseline = layout->y + (layout->height + font * layout->scale * 0.72f) * 0.5f;
   layout->clock_x = width - right_pad - layout->icon_size;
   layout->date_right = clock ? layout->clock_x - gap * layout->scale : width - right_pad;
   date_available = MAX(1.0f, layout->date_right - layout->x - padding
         - (battery_units + group_gap) * layout->scale);
   layout->date_width = data->timedate
         ? MIN(MAX(0, data->timedate_width) * layout->scale, date_available) : 0;
   layout->battery_right = data->timedate
         ? layout->date_right - layout->date_width - group_gap * layout->scale
         : width - right_pad;
   layout->battery_icon_x = layout->battery_right
         - MAX(0, data->battery_width) * layout->scale
         - gap * layout->scale - layout->icon_size;
}

static void xmb_status_rect(gfx_display_t *p_disp, void *userdata,
      unsigned dims, float x, float y, float width, float height,
      float tint, float alpha)
{
   float color[16];
   unsigned i;
   if (width < 1 || height < 1 || alpha <= 0)
      return;
   for (i = 0; i < 16; i += 4)
   {
      color[i] = color[i + 1] = color[i + 2] = tint;
      color[i + 3] = alpha;
   }
   gfx_display_draw_quad(p_disp, userdata, dims, (int)x, (int)y,
         VIDEO_SCALE_PACK((unsigned)width, (unsigned)height), dims, color, NULL);
}

/* The status strip runs off the right edge; only its left corners turn.
 * Four bounded bands keep the shape available on fixed-function drivers. */
static void xmb_status_round_rect(gfx_display_t *display, void *userdata,
      unsigned dims, float x, float y, float width, float height,
      float radius, float stroke, float tint, float alpha, bool outline)
{
   static const float inset[4] = {0.52f, 0.22f, 0.07f, 0.008f};
   unsigned i;
   radius = MIN(radius, MIN(width, height * 0.5f));
   if (radius < 1)
      return;
   for (i = 0; i < 4; i++)
   {
      float begin = floorf(i * radius * 0.25f);
      float end = floorf((i + 1) * radius * 0.25f);
      float left = floorf(radius * inset[i]);
      float previous = i ? floorf(radius * inset[i - 1]) : radius;
      float w = outline ? MAX(stroke, previous - left + stroke) : width - left;
      xmb_status_rect(display, userdata, dims, x + left, y + begin,
            w, end - begin, tint, alpha);
      xmb_status_rect(display, userdata, dims, x + left, y + height - end,
            w, end - begin, tint, alpha);
   }
   xmb_status_rect(display, userdata, dims, x, y + radius,
         outline ? stroke : width, height - 2 * radius, tint, alpha);
   if (outline)
   {
      xmb_status_rect(display, userdata, dims, x + radius, y,
            width - radius, stroke, tint, alpha);
      xmb_status_rect(display, userdata, dims, x + radius, y + height - stroke,
            width - radius, stroke, tint, alpha);
   }
}

static float xmb_context_visibility(const xmb_handle_t *xmb)
{
   return xmb->use_ps3_layout && (xmb->context_active || xmb->context_closing)
         ? 1.0f - MAX(0.0f, MIN(1.0f, xmb->context_progress)) : 1.0f;
}

static float xmb_status_alpha(const xmb_handle_t *xmb)
{
   return xmb->alpha * xmb_context_visibility(xmb);
}

static void xmb_status_icon(xmb_handle_t *xmb, const video_frame_info_t *video_info,
      bool shadows, gfx_display_t *p_disp, void *userdata,
      const xmb_status_layout_t *layout, uintptr_t texture, float x,
      math_matrix_4x4 *matrix)
{
   float color[16];
   float size = xmb->icon_size * layout->scale * 1.1f;
   float alpha = xmb_status_alpha(xmb);
   unsigned i;
   if (!texture || size < 1 || alpha <= 0)
      return;
   for (i = 0; i < 16; i += 4)
   {
      color[i] = video_info->menu.font_color_red / 255.0f;
      color[i + 1] = video_info->menu.font_color_green / 255.0f;
      color[i + 2] = video_info->menu.font_color_blue / 255.0f;
      color[i + 3] = alpha;
   }
   xmb_draw_icon(userdata, p_disp, p_disp->dispctx, video_info->dims,
         shadows, false, (int)size, (int)size, texture,
         x + (layout->icon_size - size) * 0.5f,
         layout->baseline + size * 0.5f - 7.0f * xmb->last_scale_factor * layout->scale,
         alpha, 0, 1, color, xmb->shadow_offset, matrix);
}

XMB_NOINLINE static size_t xmb_draw_status_strip(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      gfx_display_t *p_disp, void *userdata, const xmb_status_data_t *data,
      math_matrix_4x4 *matrix)
{
   xmb_status_layout_t layout;
   float stroke = MAX(1.0f, VIDEO_SCALE_H(video_info->dims) / 1080.0f);
   float tint = xmb_text_is_light(video_info->menu.font_color_red,
         video_info->menu.font_color_green, video_info->menu.font_color_blue) ? 1.0f : 0.0f;
   float alpha = xmb_status_alpha(xmb);
   if ((!data->timedate && !data->battery)
         || !VIDEO_SCALE_W(video_info->dims) || !VIDEO_SCALE_H(video_info->dims)
         || alpha <= 0)
      return 0;
   xmb_status_layout(xmb, video_info->dims, data, &layout);
   gfx_display_blend_begin(p_disp->dispctx, userdata);
   /* A low-fill glass strip with a rounded, feathered left edge. */
   xmb_status_round_rect(p_disp, userdata, video_info->dims,
         layout.x - 3 * stroke, layout.y - 3 * stroke,
         layout.width + 3 * stroke, layout.height + 6 * stroke,
         7 * stroke, stroke, tint, alpha * 0.012f, false);
   xmb_status_round_rect(p_disp, userdata, video_info->dims,
         layout.x - stroke, layout.y - stroke,
         layout.width + stroke, layout.height + 2 * stroke,
         5 * stroke, stroke, tint, alpha * 0.025f, false);
   xmb_status_round_rect(p_disp, userdata, video_info->dims,
         layout.x, layout.y, layout.width, layout.height,
         4 * stroke, stroke, tint, alpha * 0.025f, false);
   xmb_status_round_rect(p_disp, userdata, video_info->dims,
         layout.x, layout.y, layout.width, layout.height,
         4 * stroke, stroke, tint, alpha * 0.14f, true);
   if (data->timedate)
   {
      if (data->timedate_width * layout.scale <= layout.date_width)
         xmb_draw_text(shadows, xmb, video_info, data->timedate,
               layout.date_right, layout.baseline, layout.scale, alpha,
               TEXT_ALIGN_RIGHT, video_info->dims, xmb->font);
      else
         xmb_draw_fitted_label(xmb, video_info, shadows, data->timedate,
               layout.date_right - layout.date_width, layout.baseline,
               layout.date_width, layout.scale, alpha, false, false, NULL);
      xmb_status_icon(xmb, video_info, shadows, p_disp, userdata, &layout,
            data->clock_icon, layout.clock_x, matrix);
   }
   if (data->battery)
   {
      xmb_draw_text(shadows, xmb, video_info, data->battery,
            layout.battery_right, layout.baseline, layout.scale, alpha,
            TEXT_ALIGN_RIGHT, video_info->dims, xmb->font);
      xmb_status_icon(xmb, video_info, shadows, p_disp, userdata, &layout,
            data->battery_icon, layout.battery_icon_x, matrix);
   }
   gfx_display_blend_end(p_disp->dispctx, userdata);
   return (size_t)(layout.width + 3 * stroke);
}

XMB_NOINLINE static size_t xmb_draw_status(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows, gfx_display_t *p_disp,
      void *userdata, const xmb_status_icons_t *textures, math_matrix_4x4 *matrix)
{
   xmb_status_data_t data = {0};
   char battery[12];
   bool icons = !xmb->assets_missing
         && (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_TITLE_ICONS);
   if (video_info->timedate_enable)
   {
      size_t length = 0;
      unsigned gen = 0;
      data.timedate = menu_display_timedate(video_info->menu.timedate_style,
            video_info->menu.timedate_date_separator, &length, &gen);
      if (gen != xmb->timedate_gen || (const void*)xmb->font != xmb->timedate_font
            || xmb->font_size != xmb->timedate_font_size)
      {
         xmb->timedate_width = font_driver_get_message_width(xmb->font,
               data.timedate, length, 1.0f);
         xmb->timedate_gen = gen;
         xmb->timedate_font = xmb->font;
         xmb->timedate_font_size = xmb->font_size;
      }
      data.timedate_width = xmb->timedate_width;
      data.clock_icon = icons ? textures->clock_icon : 0;
   }
   if (video_info->battery_level_enable)
   {
      gfx_display_ctx_powerstate_t power;
      battery[0] = '\0';
      menu_display_powerstate(&power, battery, sizeof(battery));
      if (power.battery_enabled)
      {
         data.battery = battery;
         data.battery_width = font_driver_get_message_width(xmb->font,
               battery, strlen(battery), 1.0f);
         data.battery_icon = !icons ? 0 :
               power.charging ? textures->charging :
               power.percent > 80 ? textures->full :
               power.percent > 60 ? textures->level_80 :
               power.percent > 40 ? textures->level_60 :
               power.percent > 20 ? textures->level_40 : textures->level_20;
      }
   }
   return xmb_draw_status_strip(xmb, video_info, shadows, p_disp,
         userdata, &data, matrix);
}

static void xmb_draw_category_caption(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      unsigned index, float x, float y, float alpha)
{
   float field, left;
   if (!xmb->show_horizontal_list || index != xmb->categories_active_idx)
      return;
   alpha *= xmb_context_visibility(xmb);
   /* The Settings icon remains as an anchor; its caption leaves with
    * the root list. Use the visible slide so reversals stay continuous. */
   if (xmb->use_ps3_layout && xmb->icon_size > 0
         && xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               == XMB_SYSTEM_TAB_SETTINGS)
      alpha *= 1.0f - MAX(0.0f, MIN(1.0f,
            -xmb->x / (xmb->icon_size * 2.2f)));
   if (alpha <= 0.0f)
      return;
   field = MIN(xmb->icon_spacing_horizontal * 2.0f,
         VIDEO_SCALE_W(video_info->dims) - 16.0f);
   left = MAX(8.0f, MIN(x + xmb->icon_size * 0.5f - field * 0.5f,
         VIDEO_SCALE_W(video_info->dims) - field - 8.0f));
   xmb_draw_fitted_label(xmb, video_info, shadows, xmb_category_label(xmb),
         left, y + xmb->font_size * 0.8f,
         field, MAX(0.7f, MIN(1.0f, 9.0f / MAX(1.0f, xmb->font_size))),
         alpha, true, true, NULL);
}

static void xmb_context_layout(const xmb_handle_t *xmb, unsigned dims,
      size_t selection, xmb_context_layout_t *layout)
{
   int width = VIDEO_SCALE_W(dims);
   int height = VIDEO_SCALE_H(dims);
   int footer = height / 8;
   /* Keep rows and the lower paging target above touch controls even
    * while the bar is hidden, so inactivity does not reflow options. */
   if (xmb_controls_bar(xmb))
      footer = MAX(footer, XMB_ACTION_BAR_HEIGHT(xmb->font_size, height)
            + (int)MAX(24.0f, xmb->font_size * 1.5f));
   layout->width = MIN(width, MAX(1, (int)(width * (xmb->use_ps3_layout ? 0.3125f : 0.36f))));
   layout->x = width - (int)(layout->width * xmb->context_progress);
   layout->y = height / 4;
   layout->general_y = height / 4;
   layout->general_rows = 0;
   layout->font_scale = MAX(xmb->use_ps3_layout ? 0.75f : 0.9f,
         12.0f / MAX(1.0f, xmb->font_size));
   layout->row_height = xmb->use_ps3_layout
         ? MAX(20, (int)ceil(xmb->font_size * 1.25f))
         : MAX(1, (int)(MAX(12.0f, xmb->font_size) * 1.65f));
   /* Leave the horizontal category icons clear of the layout choices. */
   if (xmb->context_edit && layout->y + (XMB_PLAYLIST_LAYOUT_LAST + 2)
         * layout->row_height <= height - footer)
      layout->y += 2 * layout->row_height;
   if (xmb->use_ps3_layout && !xmb->context_choice
         && xmb->context_count && xmb->icon_spacing_vertical > 0)
   {
      int band = (int)MAX(24.0f, xmb->font_size * 1.5f);
      int bottom, preferred;
      footer = MAX(footer, band);
      bottom = MAX(0, height - footer - layout->row_height);
      /* Item actions begin one row below the retained selection's
       * normal caption baseline. Keep paging targets inside the view. */
      preferred = (int)(xmb->margins_screen_top + xmb_item_y(xmb, 0, 0)
            + xmb->margins_label_top
            + (layout->row_height - xmb->font_size * layout->font_scale) * 0.5f);
      layout->y = MIN(bottom, MAX(MIN(band, bottom), preferred));
   }
   if (xmb->use_ps3_layout && xmb->context_general_rows
         && layout->y >= layout->general_y
               + (int)(xmb->context_general_rows + 1) * layout->row_height)
      layout->general_rows = xmb->context_general_rows;
   else if (xmb->context_general_rows)
      layout->y = layout->general_y;
   layout->rows = MAX(1, (height - layout->y - footer) / layout->row_height);
   layout->first = MAX((size_t)layout->general_rows,
         MIN(xmb->context_first, MAX(selection, (size_t)layout->general_rows)));
   if (selection >= layout->first && selection - layout->first >= (size_t)layout->rows)
      layout->first = selection - layout->rows + 1;
}

static void xmb_context_focus_update(xmb_handle_t *xmb, unsigned dims,
      size_t selection, bool animate)
{
   xmb_context_layout_t layout;
   gfx_animation_t *animation = anim_get_ptr();
   uintptr_t tag = (uintptr_t)&xmb->context_focus;
   bool adjacent;
   float target;
   xmb_context_layout(xmb, dims, selection, &layout);
   if (xmb->context_option != selection || xmb->context_first != layout.first
         || animation->ticker_idx < xmb->context_ticker.step
         || animation->ticker_pixel_idx < xmb->context_ticker.pixel)
   {
      xmb->context_ticker.step = animation->ticker_idx;
      xmb->context_ticker.pixel = animation->ticker_pixel_idx;
   }
   if (xmb->context_option == selection && xmb->context_first == layout.first)
      return;
   adjacent = xmb->context_option != SIZE_MAX
         && (xmb->context_option + 1 == selection || selection + 1 == xmb->context_option);
   target = selection < layout.general_rows
         ? (layout.general_y - layout.y) / (float)layout.row_height + selection
         : (float)(selection - layout.first);
   gfx_animation_kill_by_tag(&tag);
   if (animate && adjacent && xmb->context_first == layout.first)
   {
      gfx_animation_ctx_entry_t entry = {0};
      entry.subject = &xmb->context_focus;
      entry.tag = tag;
      entry.target_value = target;
      entry.duration = XMB_DELAY * 0.6f;
      entry.easing_enum = EASING_OUT_QUAD;
      if (!gfx_animation_push(&entry))
         xmb->context_focus = target;
   }
   else
      xmb->context_focus = target;
   xmb->context_option = selection;
   xmb->context_first = layout.first;
}

static unsigned xmb_context_scroll_cues(const xmb_context_layout_t *layout,
      size_t count)
{
   if (count <= layout->general_rows)
      return 0;
   return (layout->first > layout->general_rows ? 1 : 0)
         | (count > layout->first + (size_t)layout->rows ? 2 : 0);
}

static size_t xmb_context_hit(const xmb_handle_t *xmb, unsigned dims,
      size_t selection, size_t count, int x, int y)
{
   xmb_context_layout_t layout;
   size_t row;
   xmb_context_layout(xmb, dims, selection, &layout);
   if (x < layout.x || x >= (int)VIDEO_SCALE_W(dims))
      return SIZE_MAX;
   if (layout.general_rows && y >= layout.general_y
         && y < layout.general_y + (int)layout.general_rows * layout.row_height)
      row = (y - layout.general_y) / layout.row_height;
   else if (y >= layout.y && y < layout.y + layout.rows * layout.row_height)
      row = layout.first + (y - layout.y) / layout.row_height;
   else
      return SIZE_MAX;
   return row < count ? row : SIZE_MAX;
}

static void xmb_context_hover(xmb_handle_t *xmb, unsigned dims,
      size_t count, int footer_y, menu_input_t *input, size_t *selection)
{
   size_t hit;
   uint32_t previous = xmb->context_pointer_pos;
   xmb->context_pointer_pos = xmb->pointer.pos;
   if (!xmb->context_active || xmb->context_closing || xmb->context_progress < 1
         || xmb->pointer.type != MENU_POINTER_MOUSE || previous == UINT32_MAX
         || previous == xmb->pointer.pos
         || (xmb->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         || VIDEO_POS_Y(xmb->pointer.pos) >= footer_y)
      return;
   hit = xmb_context_hit(xmb, dims, *selection, count,
         VIDEO_POS_X(xmb->pointer.pos), VIDEO_POS_Y(xmb->pointer.pos));
   if (hit != SIZE_MAX)
   {
      input->ptr = (unsigned)hit;
      *selection = hit;
   }
}

static int xmb_context_scroll_direction(const xmb_handle_t *xmb, unsigned dims,
      size_t selection, size_t count, int start_x, int start_y, int x, int y,
      enum menu_input_pointer_gesture gesture)
{
   xmb_context_layout_t layout;
   unsigned cues;
   int bottom, band;
   if (!count || xmb->context_closing || xmb->context_progress < 1)
      return 0;
   selection = MIN(selection, count - 1);
   xmb_context_layout(xmb, dims, selection, &layout);
   if (y < 0 || y >= (int)VIDEO_SCALE_H(dims)
         || start_x < layout.x || start_x >= (int)VIDEO_SCALE_W(dims)
         || x < layout.x || x >= (int)VIDEO_SCALE_W(dims))
      return 0;
   cues = xmb_context_scroll_cues(&layout, count);
   bottom = layout.y + (int)MIN((size_t)layout.rows, count - layout.first) * layout.row_height;
   if (start_y >= layout.y && start_y < bottom)
   {
      if (gesture == MENU_INPUT_GESTURE_SWIPE_UP && (cues & 2))
         return 1;
      if (gesture == MENU_INPUT_GESTURE_SWIPE_DOWN && (cues & 1))
         return -1;
   }
   if (gesture != MENU_INPUT_GESTURE_TAP && gesture != MENU_INPUT_GESTURE_SHORT_PRESS)
      return 0;
   band = (int)MAX(24.0f, xmb->font_size * 1.5f);
   if ((cues & 1) && start_y >= layout.y - band && start_y < layout.y
         && y >= layout.y - band && y < layout.y)
      return -1;
   if ((cues & 2) && start_y >= bottom && start_y < bottom + band
         && y >= bottom && y < bottom + band)
      return 1;
   return 0;
}

static bool xmb_context_scroll(xmb_handle_t *xmb, unsigned dims,
      size_t count, int direction, size_t *selection)
{
   xmb_context_layout_t layout;
   size_t first, max_first, offset;
   if (!count || !direction)
      return false;
   *selection = MIN(*selection, count - 1);
   xmb_context_layout(xmb, dims, *selection, &layout);
   if (count <= layout.general_rows)
      return false;
   max_first = MAX((size_t)layout.general_rows,
         count > (size_t)layout.rows ? count - layout.rows : 0);
   first = direction > 0 ? MIN(max_first, layout.first + layout.rows)
         : MAX((size_t)layout.general_rows,
               layout.first > (size_t)layout.rows ? layout.first - layout.rows : 0);
   if (first == layout.first)
      return false;
   offset = *selection >= layout.first ? *selection - layout.first : 0;
   xmb->context_first = first;
   *selection = MIN(count - 1, first + offset);
   xmb_context_focus_update(xmb, dims, *selection, false);
   return true;
}

static float xmb_context_offset(const xmb_handle_t *xmb, unsigned dims)
{
   float x = xmb->x + xmb->margins_screen_left + xmb->icon_spacing_horizontal;
   float available = MAX(0.0f, x - xmb->icon_size * 0.5f - 8.0f);
   return MIN(available, VIDEO_SCALE_W(dims) * 0.05f) * xmb->context_progress;
}

static float xmb_category_x(const xmb_handle_t *xmb, unsigned dims, unsigned index)
{
   float shift = xmb->context_active ? xmb_context_offset(xmb, dims) : 0;
   if (xmb->use_ps3_layout && !xmb->context_active
         && index != xmb->categories_active_idx && xmb->x < 0
         && xmb->categories_selection_ptr <= xmb->system_tab_end
         && xmb->tabs[xmb->categories_selection_ptr] == XMB_SYSTEM_TAB_SETTINGS)
      shift += xmb->x * 0.9f;
   return xmb->x + xmb->categories_x_pos + xmb->margins_screen_left
         + xmb->icon_spacing_horizontal * (index + 1) - xmb->icon_size * 0.5f - shift;
}

static float xmb_context_artwork_alpha(const xmb_handle_t *xmb, bool left)
{
   float progress;
   if (!xmb->context_active || !xmb->use_ps3_layout || xmb->show_fullscreen_thumbnails)
      return 1;
   progress = MAX(0.0f, MIN(1.0f, xmb->context_progress));
   return 1 - progress * (left ? 0.30f : 1.0f);
}

static void xmb_context_artwork_fit(const xmb_handle_t *xmb,
      const video_frame_info_t *video, float *x, float *y, float *width, float *height)
{
   float progress, inset, top, bottom, right, center, offset, scale, w, h, tx, ty;
   if (!xmb->context_active || !xmb->use_ps3_layout || xmb->show_fullscreen_thumbnails
         || *width <= 0 || *height <= 0)
      return;
   progress = MAX(0.0f, MIN(1.0f, xmb->context_progress));
   if (progress <= 0)
      return;
   inset = MAX(8.0f, xmb->icon_size * 0.25f);
   top = MAX(8.0f, xmb->margins_title_top + xmb->font_size);
   bottom = MAX(top, VIDEO_SCALE_H(video->dims) - MAX(xmb->margins_title_bottom,
            MIN(VIDEO_SCALE_H(video->dims) * 0.25f, MAX(28.0f, xmb->font_size * 1.6f))));
   center = xmb->x + xmb->margins_screen_left + xmb->icon_spacing_horizontal;
   offset = xmb_context_offset(xmb, video->dims) / xmb->context_progress;
   right = (video->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS)
         ? center - xmb->icon_size * 0.5f
         : center + xmb->margins_label_left - xmb->icon_size;
   right = MAX(inset, right - offset - MAX(8.0f, xmb->font_size * 0.75f));
   scale = MIN(1.0f, MIN(MAX(0.0f, right - inset) / *width,
            MAX(0.0f, bottom - top) / *height));
   w = *width * scale;
   h = *height * scale;
   tx = MAX(inset, MIN(*x, right - w));
   ty = MAX(top, MIN(*y, bottom - h));
   *x += (tx - *x) * progress;
   *y += (ty - *y) * progress;
   *width += (w - *width) * progress;
   *height += (h - *height) * progress;
}

static uintptr_t xmb_context_row_icon(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, const xmb_context_row_t *row,
      bool active)
{
   xmb_node_t *category = xmb_get_node(xmb, (unsigned)xmb->categories_selection_ptr);
   uintptr_t icon = xmb_icon_get_id(xmb,
         xmb->categories_selection_ptr > xmb->system_tab_end ? category : NULL,
         NULL, row->enum_idx, "", "", row->type, active, false,
         video_info->menu.input_turbo_bind, video_info->menu.input_turbo_button);
   unsigned mode = video_info->menu.playlist_show_history_icons;
   unsigned tab = xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr);
   if (row->type == FILE_TYPE_RPL_ENTRY
         && mode != PLAYLIST_SHOW_HISTORY_ICONS_DEFAULT
         && (tab == XMB_SYSTEM_TAB_MAIN || tab == XMB_SYSTEM_TAB_HISTORY
            || tab == XMB_SYSTEM_TAB_FAVORITES))
   {
      if (tab == XMB_SYSTEM_TAB_MAIN)
      {
         bool history = string_is_equal(xmb->context_title,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_HISTORY))
               || string_is_equal(xmb->context_title,
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_GOTO_FAVORITES));
         if (history)
            icon = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_FILE]);
         else if (xmb->context_depth > 2)
            mode = PLAYLIST_SHOW_HISTORY_ICONS_CONTENT;
      }
      icon = xmb_database_icon(xmb, row->db_name, mode, icon);
   }
   return icon;
}

/* Reuse the normal row's font, wrapping and line ticker. The snapshot owns
 * the text; this draw borrows it without rebuilding playlist metadata. */
XMB_NOINLINE static void xmb_draw_context_sublabel(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      const char *sublabel, float y, float width, float alpha, bool show_icons)
{
   xmb_draw_ctx_t ctx = {0};
   xmb_node_t node = {0};
   ctx.xmb = xmb;
   ctx.video_info = video_info;
   ctx.video_dims = video_info->dims;
   ctx.shadows_enable = shadows;
   ctx.p_anim = anim_get_ptr();
   node.x = xmb_category_x(xmb, video_info->dims, xmb->categories_active_idx)
         + xmb->icon_size * 0.5f - xmb->margins_screen_left - xmb->icon_spacing_horizontal;
   node.y = y - xmb->margins_screen_top;
   xmb_draw_item_sublabel(&ctx, &node, sublabel,
         (enum gfx_animation_ticker_type)video_info->menu.ticker_type,
         (unsigned)(width / MAX(1.0f, xmb->font2_glyph_width)),
         (video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) != 0,
         show_icons, alpha, width);
}

/* Preview only the highlighted game. No list rebuild, runtime log read
 * or settings write while moving through the layout choices. */
static bool xmb_preview_playlist_layout(xmb_handle_t *xmb,
      const video_frame_info_t *video, const xmb_context_row_t *row,
      bool shadows, float x, float y, float width, float alpha)
{
   struct menu_state *menu = menu_state_get_ptr();
   size_t mode = menu->selection_ptr;
   const char *core, *title = row->label;
   const char *second = NULL;
   size_t len, core_len;
   if (mode >= XMB_PLAYLIST_LAYOUT_LAST || mode == XMB_PLAYLIST_DEFAULT
         || string_is_empty(title))
      return false;
   core = xmb_playlist_core_caption(row->entry_idx);
   if (!core)
      return false;
   len = strlen(title);
   core_len = strlen(core);
   /* Only strip the exact core suffix added by the playlist builder. */
   if (len >= core_len + STRLEN_CONST("   |   ")
         && !memcmp(title + len - core_len, core, core_len)
         && !memcmp(title + len - core_len - STRLEN_CONST("   |   "),
               "   |   ", STRLEN_CONST("   |   ")))
      len -= core_len + STRLEN_CONST("   |   ");
   if (mode == XMB_PLAYLIST_INLINE || title[len])
   {
      snprintf(xmb->draw_title, sizeof(xmb->draw_title), "%.*s%s%s", (int)len, title,
            mode == XMB_PLAYLIST_INLINE ? "   |   " : "",
            mode == XMB_PLAYLIST_INLINE ? core : "");
      title = xmb->draw_title;
   }
   if (mode == XMB_PLAYLIST_TWO_LINES)
      second = core;
   else if (mode == XMB_PLAYLIST_DETAILS)
   {
      snprintf(xmb->draw_sublabel, sizeof(xmb->draw_sublabel), "%s %s",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_CORE), core);
      second = xmb->draw_sublabel;
   }
   xmb_draw_fitted_label(xmb, video, shadows, title, x,
         y + (second ? -xmb->margins_label_top : xmb->margins_label_top),
         width, 1.0f, alpha, false, false, NULL);
   if (second)
      xmb_draw_fitted_label(xmb, video, shadows, second, x, y + xmb->font_size * 0.7f,
            width, 0.68f, alpha * 0.8f, false, false, NULL);
   return true;
}

static void xmb_draw_context_parent(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows,
      void *userdata, gfx_display_t *p_disp, math_matrix_4x4 *matrix)
{
   unsigned i;
   xmb_context_layout_t layout;
   float x = xmb_category_x(xmb, video_info->dims, xmb->categories_active_idx)
         + xmb->icon_size * 0.5f;
   bool show_icons = (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS) != 0;
   float label_x = x + xmb->margins_label_left - (show_icons ? 0 : xmb->icon_size);
   float color[16];
   for (i = 0; i < 16; i += 4)
   {
      color[i] = xmb->item_color_base[i];
      color[i + 1] = xmb->item_color_base[i + 1];
      color[i + 2] = xmb->item_color_base[i + 2];
      color[i + 3] = 0;
   }
   xmb_context_layout(xmb, video_info->dims, 0, &layout);
   for (i = 0; i < xmb->context_count; i++)
   {
      const xmb_context_row_t *row = &xmb->context_rows[i];
      uintptr_t icon;
      float y = xmb_item_y(xmb, i, xmb->context_selection) + xmb->margins_screen_top;
      float alpha = xmb->alpha * (i == xmb->context_selection
            ? 1.0f : 0.75f - 0.30f * xmb->context_progress);
      /* Options owns text focus; retain the icon's anchor brightness. */
      float text_alpha = alpha * (xmb->use_ps3_layout
            ? 1.0f - (i == xmb->context_selection ? 0.55f : 1.0f)
               * MAX(0.0f, MIN(1.0f, xmb->context_progress)) : 1.0f);
      float width = MAX(0.0f, layout.x - label_x - xmb->font_size);
      bool show_sublabel = i == xmb->context_selection
            && ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS)
               || config_get_ptr()->uints.xmb_playlist_layout == XMB_PLAYLIST_DETAILS)
            && VIDEO_SCALE_W(video_info->dims) > 320
            && VIDEO_SCALE_H(video_info->dims) > 240
            && !string_is_empty(row->sublabel);
      if (i < xmb->context_selection && xmb->context_depth == 1 && xmb->show_horizontal_list)
         y += xmb->icon_spacing_vertical * (xmb->above_item_offset - xmb->above_subitem_offset);
      if (y < 0 || y > VIDEO_SCALE_H(video_info->dims))
         continue;
      icon = show_icons ? xmb_context_row_icon(xmb, video_info, row,
            i == xmb->context_selection) : 0;
      gfx_display_set_alpha(color, alpha);
      if (icon)
         xmb_draw_icon(userdata, p_disp, p_disp->dispctx, video_info->dims,
               shadows, false, xmb->icon_size, xmb->icon_size, icon,
               x - xmb->icon_size * 0.5f, y + xmb->icon_size * 0.5f,
               xmb->alpha, 0, i == xmb->context_selection ? 1.0f : 0.5f,
               color, xmb->shadow_offset, matrix);
      if (xmb->context_edit && i == xmb->context_selection
            && row->type == FILE_TYPE_RPL_ENTRY
            && xmb_preview_playlist_layout(xmb, video_info, row, shadows,
                  label_x, y, width, alpha))
         continue;
      xmb_draw_fitted_label(xmb, video_info, shadows, row->label,
            label_x, y + (show_sublabel ? -xmb->margins_label_top : xmb->margins_label_top),
            width, 1.0f, text_alpha, false, false, NULL);
      if (show_sublabel && width > 0)
         xmb_draw_context_sublabel(xmb, video_info, shadows, row->sublabel,
               y, width, text_alpha, show_icons);
   }
}

static void xmb_draw_context_surface(const xmb_handle_t *xmb,
      const video_frame_info_t *video, void *userdata, gfx_display_t *display,
      int x, int y, unsigned dims, float alpha, bool panel, float *color)
{
   unsigned i;
   bool plastic = (video->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0;
   if (alpha <= 0 || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return;
   if (xmb->use_ps3_layout)
   {
      static const float reflection[][2] = {
         {0.0f, 0.0f}, {0.10f, 0.24f}, {0.40f, 0.14f}, {0.625f, 0.0f}
      };
      unsigned edge = MIN(VIDEO_SCALE_W(dims),
            (unsigned)MAX(4.0f, xmb->font_size * 0.75f));
      if (!panel)
         return;
      gfx_display_set_alpha(color, alpha * 0.42f);
      color[11] = color[15] = alpha * 0.34f;
      if (VIDEO_SCALE_W(dims) > edge)
         gfx_display_draw_quad(display, userdata, video->dims, x + edge, y,
               VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims) - edge, VIDEO_SCALE_H(dims)),
               video->dims, color, NULL);
      color[3] = color[11] = 0;
      gfx_display_draw_quad(display, userdata, video->dims, x, y,
            VIDEO_SCALE_PACK(edge, VIDEO_SCALE_H(dims)), video->dims, color, NULL);
      for (i = 0; i < 16; i += 4)
      {
         color[i] = video->menu.font_color_red / 255.0f;
         color[i + 1] = video->menu.font_color_green / 255.0f;
         color[i + 2] = video->menu.font_color_blue / 255.0f;
      }
      /* A broad reflection rolls away from the narrow glass lip. Reuse
       * the caller's colors and ordinary quads on every video backend. */
      for (i = 0; i + 1 < ARRAY_SIZE(reflection); i++)
      {
         unsigned left = (unsigned)(VIDEO_SCALE_W(dims) * reflection[i][0]);
         unsigned right = (unsigned)(VIDEO_SCALE_W(dims) * reflection[i + 1][0]);
         if (right <= left)
            continue;
         gfx_display_set_alpha(color, alpha * reflection[i][1]);
         color[7] = color[15] = alpha * reflection[i + 1][1];
         gfx_display_draw_quad(display, userdata, video->dims, x + left, y,
               VIDEO_SCALE_PACK(right - left, VIDEO_SCALE_H(dims)),
               video->dims, color, NULL);
      }
      gfx_display_set_alpha(color, alpha * 0.10f);
      color[7] = color[15] = 0;
      gfx_display_draw_quad(display, userdata, video->dims, x, y,
            VIDEO_SCALE_PACK(edge, VIDEO_SCALE_H(dims)), video->dims, color, NULL);
      return;
   }
   gfx_display_set_alpha(color, alpha * (panel ? 0.82f : 0.08f));
   if (plastic)
   {
      /* Quad corners are bottom-left/right, then top-left/right. */
      color[3] = color[7] = alpha * (panel ? 0.82f : 0.06f);
      color[11] = color[15] = alpha * (panel ? 0.74f : 0.18f);
   }
   gfx_display_draw_quad(display, userdata, video->dims, x, y, dims,
         video->dims, color, NULL);
   if (!plastic)
      return;
   /* Reuse the caller's corner colors for the glass lip or row bevel.
    * No texture, offscreen pass or intermediate color buffer is needed. */
   for (i = 0; i < 16; i += 4)
   {
      color[i] = video->menu.font_color_red / 255.0f;
      color[i + 1] = video->menu.font_color_green / 255.0f;
      color[i + 2] = video->menu.font_color_blue / 255.0f;
   }
   gfx_display_set_alpha(color, alpha * (panel ? 0.12f : 0.20f));
   if (panel)
   {
      unsigned width = MIN(VIDEO_SCALE_W(dims), (unsigned)MAX(4.0f, xmb->font_size * 0.75f));
      color[7] = color[15] = 0;
      gfx_display_draw_quad(display, userdata, video->dims, x, y,
            VIDEO_SCALE_PACK(width, VIDEO_SCALE_H(dims)), video->dims, color, NULL);
   }
   else
   {
      unsigned height = MIN(VIDEO_SCALE_H(dims), (unsigned)MAX(1.0f, xmb->font_size / 24.0f));
      gfx_display_draw_quad(display, userdata, video->dims, x, y,
            VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims), height), video->dims, color, NULL);
   }
}

static void xmb_draw_context_blur(const xmb_handle_t *xmb,
      const video_frame_info_t *video, void *userdata, gfx_display_t *display,
      const xmb_context_layout_t *layout)
{
   /* A moving clipped rect would resize the backend's blur targets.
    * Keep the slide cheap and use the reusable targets once it settles. */
   if (!video->menu.backdrop_blur
         || !(video->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE)
         || xmb->context_progress < 1 || xmb->context_closing
         || video->menu.msgbox || menu_input_dialog_get_display_kb()
         || *MENU_STATE_TEXT(menu_state_get_ptr()->driver_data))
      return;
   gfx_display_draw_blur(display, userdata, video->dims, layout->x, 0,
         VIDEO_SCALE_PACK(layout->width, VIDEO_SCALE_H(video->dims)),
         xmb->alpha, 0);
}

static void xmb_draw_context_panel(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, bool shadows, void *userdata,
      gfx_display_t *p_disp, menu_rows_t *list, size_t selection,
      math_matrix_4x4 *matrix)
{
   xmb_context_layout_t layout;
   size_t i, end;
   unsigned j, cues;
   float color[16] = {0};
   float backdrop = xmb_text_is_light(video_info->menu.font_color_red,
         video_info->menu.font_color_green, video_info->menu.font_color_blue) ? 0.0f : 1.0f;
   float padding = MAX(8.0f, xmb->font_size * (xmb->use_ps3_layout ? 0.5f : 1.0f));
   struct menu_row_view *entry = &xmb->draw_entry;
   if (!xmb->context_active || !list || !list->size)
      return;
   selection = MIN(selection, list->size - 1);
   xmb_context_focus_update(xmb, video_info->dims, selection,
         config_get_ptr()->uints.menu_xmb_animation_move_up_down <= 1);
   xmb_context_layout(xmb, video_info->dims, selection, &layout);
   cues = xmb_context_scroll_cues(&layout, list->size);
   /* Blur before beginning the panel's blend group. */
   xmb_draw_context_blur(xmb, video_info, userdata, p_disp, &layout);
   for (j = 0; j < 16; j += 4)
      color[j] = color[j + 1] = color[j + 2] = backdrop;
   gfx_display_blend_begin(p_disp->dispctx, userdata);
   xmb_draw_context_surface(xmb, video_info, userdata, p_disp, layout.x, 0,
         VIDEO_SCALE_PACK(layout.width, VIDEO_SCALE_H(video_info->dims)),
         xmb->alpha * xmb->context_progress, true, color);
   end = MIN(list->size, layout.first + layout.rows);
   {
      float lower = layout.general_rows
            ? (layout.general_y - layout.y) / (float)layout.row_height : 0.0f;
      float upper = end > layout.first ? (float)(end - layout.first - 1) : lower;
      int y = layout.y + (int)(MAX(lower, MIN(xmb->context_focus, upper)) * layout.row_height);
      for (j = 0; j < 16; j += 4)
      {
         color[j] = video_info->menu.font_color_red / 255.0f;
         color[j + 1] = video_info->menu.font_color_green / 255.0f;
         color[j + 2] = video_info->menu.font_color_blue / 255.0f;
      }
      xmb_draw_context_surface(xmb, video_info, userdata, p_disp,
            layout.x + (int)(padding * 0.5f), y + layout.row_height / 10,
            VIDEO_SCALE_PACK(MAX(1, layout.width - (int)padding),
               MAX(1, layout.row_height * 4 / 5)),
            xmb->alpha * xmb->context_progress, false, color);
   }
   if (xmb->context_edit && layout.y >= layout.general_y + 2 * layout.row_height)
      xmb_draw_fitted_label(xmb, video_info, shadows, msg_hash_to_str(MSG_MEDIA_LAYOUT_EDIT),
            layout.x + padding, layout.y - layout.row_height * 0.35f,
            layout.width - padding * 2, layout.font_scale, xmb->alpha * xmb->context_progress,
            false, false, NULL);
   for (i = layout.general_rows ? 0 : layout.first; i < end; i++)
   {
      int y;
      /* Borrow content action captions for this draw; settings and
       * generated labels still need resolver scratch. */
      const char *caption;
      const menu_file_list_cbs_t *cbs;
      if (i == layout.general_rows && i < layout.first)
         i = layout.first;
      if (i >= end)
         break;
      y = i < layout.general_rows
            ? layout.general_y + (int)i * layout.row_height
            : layout.y + (int)(i - layout.first) * layout.row_height;
      caption = list->list[i].path;
      cbs = (const menu_file_list_cbs_t*)list->list[i].actiondata;
      MENU_ENTRY_INITIALIZE((*entry));
      entry->rich_label = xmb->draw_title;
      entry->path_buffer = xmb->draw_fields.path;
      if (string_is_empty(caption) || (cbs && cbs->setting))
         entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
      caption = menu_entry_get_caption(entry, i, list);
      xmb_draw_fitted_label(xmb, video_info, shadows,
            *entry->rich_label ? entry->rich_label : caption,
            layout.x + padding, y + (layout.row_height + xmb->font_size * layout.font_scale) * 0.5f,
            layout.width - padding * 2
                  - (cbs && (cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_SORT
                        || cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_GROUP
                        || cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_EDIT)
                        ? xmb->font_size * layout.font_scale : 0), layout.font_scale,
            xmb->alpha * xmb->context_progress * (i == selection ? 1.0f : 0.72f), false, i == selection, &xmb->context_ticker);
      if (cbs && (cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_SORT
               || cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_GROUP
               || cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_VIEW_EDIT))
         xmb_draw_text(shadows, xmb, video_info, xmb_bitmap_font(xmb) ? ">" : "\xe2\x96\xb6",
               layout.x + layout.width - padding,
               y + (layout.row_height + xmb->font_size * layout.font_scale * 0.6f) * 0.5f,
               layout.font_scale * 0.6f,
               xmb->alpha * xmb->context_progress * 0.72f,
               TEXT_ALIGN_RIGHT, video_info->dims, xmb->font);
   }
   if (cues)
   {
      uintptr_t arrow = xmb->assets_missing ? 0
            : GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ARROW]);
      float size = xmb->use_ps3_layout
            ? MAX(6.0f, xmb->font_size * layout.font_scale * 0.65f)
            : MAX(16.0f, xmb->font_size * 2.0f);
      float x = xmb->use_ps3_layout ? layout.x + padding
            : layout.x + (layout.width - size) * 0.5f;
      unsigned direction;
      gfx_display_set_alpha(color, xmb->alpha * xmb->context_progress * 0.55f);
      for (direction = 0; direction < 2; direction++)
         if (cues & (1U << direction))
         {
            float y = direction
                  ? layout.y + (end - layout.first) * layout.row_height + padding * 0.65f
                  : layout.y - padding * 0.65f;
            if (xmb->use_ps3_layout && !xmb_bitmap_font(xmb) && xmb->font
                  && xmb->font->renderer && xmb->font->renderer->get_glyph)
            {
               const struct font_glyph *glyph = xmb->font->renderer->get_glyph(
                     xmb->font->renderer_data, direction ? 0x25bc : 0x25b2);
               if (glyph && VIDEO_SCALE_W(glyph->dims) && VIDEO_SCALE_H(glyph->dims))
               {
                  float scale = size / MAX(VIDEO_SCALE_W(glyph->dims), VIDEO_SCALE_H(glyph->dims));
                  float gx = x + size * 0.5f
                        - (VIDEO_SCALE_W(glyph->dims) * 0.5f + glyph->draw_offset_x) * scale;
                  float gy = y
                        - (VIDEO_SCALE_H(glyph->dims) * 0.5f + glyph->draw_offset_y) * scale;
                  xmb_draw_text(shadows, xmb, video_info,
                        direction ? "\xe2\x96\xbc" : "\xe2\x96\xb2", gx, gy,
                        scale, xmb->alpha * xmb->context_progress * 0.55f,
                        TEXT_ALIGN_LEFT, video_info->dims, xmb->font);
                  continue;
               }
            }
            if (arrow)
               xmb_draw_icon(userdata, p_disp, p_disp->dispctx, video_info->dims,
                     shadows, false, (int)size, (int)size, arrow,
                     x, y + size * 0.5f, xmb->alpha,
                     direction ? M_PI * 0.5 : -M_PI * 0.5, 1, color, xmb->shadow_offset, matrix);
            else
               xmb_draw_text(shadows, xmb, video_info, direction ? "v" : "^",
                     xmb->use_ps3_layout ? x + size * 0.5f : layout.x + layout.width * 0.5f,
                     y + (xmb->use_ps3_layout ? size : xmb->font_size) * 0.3f,
                     xmb->use_ps3_layout ? size / MAX(1.0f, xmb->font_size) : 0.65f,
                     (xmb->use_ps3_layout ? xmb->alpha : 1.0f)
                        * xmb->context_progress * 0.55f, TEXT_ALIGN_CENTER,
                     video_info->dims, xmb->font);
         }
   }
   gfx_display_blend_end(p_disp->dispctx, userdata);
}

static INLINE bool xmb_use_ps3_layout(unsigned menu_xmb_layout,
      unsigned dims)
{
   switch (menu_xmb_layout)
   {
      case 1: /* PS3 */
         return true;
      case 2: /* PSP */
         return false;
      case 0:
      default:
         break;
   }
   /* Automatic
    * > Use PSP layout on tiny screens */
   return (VIDEO_SCALE_W(dims) > 320) && (VIDEO_SCALE_H(dims) > 240);
}

static INLINE float xmb_get_scale_factor(float menu_scale_factor,
      bool use_ps3_layout, unsigned width)
{
   float scale_factor;
   /* PS3 Layout */
   if (use_ps3_layout)
      scale_factor = ((menu_scale_factor * (float)width) / 1920.0f);
   /* PSP Layout */
   else
   {
#ifdef _3DS
      scale_factor = menu_scale_factor / 4.0f;
#else
      scale_factor = ((menu_scale_factor * (float)width) / 1920.0f) * 1.5f;
#endif
   }

   /* Apply safety limit */
   if (scale_factor < 0.1f)
      return 0.1f;
   return scale_factor;
}

static void xmb_set_thumbnail_delay(bool on)
{
   if (on)
   {
      gfx_thumbnail_set_stream_delay(-1.0f);
      gfx_thumbnail_set_fade_duration(-1.0f);
   }
   else
   {
      gfx_thumbnail_set_stream_delay(0);
      gfx_thumbnail_set_fade_duration(1);
   }
}

/* Disables the fullscreen thumbnail view, with
 * an optional fade out animation */
static void xmb_hide_fullscreen_thumbnails(
      xmb_handle_t *xmb, bool animate)
{
   uintptr_t alpha_tag                = (uintptr_t)&xmb->fullscreen_thumbnail_alpha;

#ifdef HAVE_AUDIOMIXER
   bool restore_cover = false;
   if (xmb->show_fullscreen_thumbnails && !menu_media_controls_settings_active(&xmb->media))
   {
      restore_cover = xmb->thumbnails.left.music_player
            || xmb->thumbnails.right.music_player;
      if (xmb->thumbnails.left.music_player) gfx_thumbnail_reset(&xmb->thumbnails.left);
      if (xmb->thumbnails.right.music_player) gfx_thumbnail_reset(&xmb->thumbnails.right);
   }
#endif

   gfx_thumbnail_reset(&xmb->thumbnails.previous_picture);

   /* Kill any existing fade in/out animations */
   gfx_animation_kill_by_tag(&alpha_tag);

   /* Restoring the browser bars would shrink the picture during fade-out. */
   if (animate && xmb->is_file_list && xmb->media.controls.statusbars_hidden
         && menu_media_selected_is_image(menu_state_get_ptr()))
      animate = false;

   /* Check whether animations are enabled */
   if (animate && (xmb->fullscreen_thumbnail_alpha > 0.0f))
   {
      gfx_animation_ctx_entry_t animation_entry;

      /* Configure fade out animation */
      animation_entry.easing_enum     = XMB_EASING_ALPHA;
      animation_entry.tag             = alpha_tag;
      animation_entry.duration        = gfx_thumb_get_ptr()->fade_duration;
      animation_entry.target_value    = 0.0f;
      animation_entry.subject         = &xmb->fullscreen_thumbnail_alpha;
      animation_entry.cb              = NULL;
      animation_entry.userdata        = NULL;

      /* Push animation */
      gfx_animation_push(&animation_entry);
   }
   /* No animation - just set thumbnail alpha to zero */
   else
      xmb->fullscreen_thumbnail_alpha = 0.0f;

   /* Disable fullscreen thumbnails */
   xmb->show_fullscreen_thumbnails = false;
   xmb->want_fullscreen_thumbnails = false;
   xmb_set_thumbnail_delay(true);
#ifdef HAVE_AUDIOMIXER
   /* The player replaces the browser thumbnail. Reload its cover
    * even when the selection has not changed. */
   if (restore_cover)
      xmb_update_thumbnail_image(xmb);
#endif
}

/* Enables (and triggers a fade in of) the fullscreen
 * thumbnail view */
static void xmb_show_fullscreen_thumbnails(xmb_handle_t *data,
      struct menu_state *menu_st, size_t selection);

static void xmb_media_settings_show(void *user)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   xmb_show_fullscreen_thumbnails((xmb_handle_t*)user,
         menu_st, menu_st->selection_ptr);
}

static void xmb_media_settings_hide(void *user)
{
   xmb_handle_t *xmb = (xmb_handle_t*)user;
   xmb_hide_fullscreen_thumbnails(xmb, false);
}

static void xmb_show_fullscreen_thumbnails(
      xmb_handle_t *xmb, struct menu_state *menu_st,
      size_t selection)
{
   gfx_animation_ctx_entry_t animation_entry;
   bool animate                       = !xmb->want_fullscreen_thumbnails;
   uintptr_t alpha_tag                = (uintptr_t)&xmb->fullscreen_thumbnail_alpha;

   /* Cache selected entry label
    * (used as title when fullscreen thumbnails
    * are shown) */
   if (menu_update_fullscreen_thumbnail_label(xmb->fullscreen_thumbnail_label,
         sizeof(xmb->fullscreen_thumbnail_label),
         xmb->is_quick_menu,
         xmb->title_name) == 0)
      xmb->fullscreen_thumbnail_label[0] = '\0';

   if (animate && !menu_driver_media_startup_token())
   {
      /* Configure fade in animation */
      animation_entry.easing_enum  = XMB_EASING_ALPHA;
      animation_entry.tag          = alpha_tag;
      animation_entry.duration     = gfx_thumb_get_ptr()->fade_duration;
      animation_entry.target_value = 1.0f;
      animation_entry.subject      = &xmb->fullscreen_thumbnail_alpha;
      animation_entry.cb           = NULL;
      animation_entry.userdata     = NULL;

      /* Push animation */
      gfx_animation_push(&animation_entry);
   }
   else
      xmb->fullscreen_thumbnail_alpha = 1.0f;

   /* Enable fullscreen thumbnails */
   xmb->fullscreen_thumbnail_selection = selection;
   xmb->show_fullscreen_thumbnails     = true;
   xmb->want_fullscreen_thumbnails     = true;
   xmb_set_thumbnail_delay(false);
}

static INLINE bool xmb_fullscreen_thumbnails_available(xmb_handle_t *xmb,
      struct menu_state *menu_st)
{
   bool ret = xmb->fullscreen_thumbnails_available
         && (  gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT));

   if (xmb->is_state_slot)
      ret = true;

   return ret;
}

static bool xmb_controls_bar(const xmb_handle_t *xmb)
{
   settings_t *settings = config_get_ptr();
   if (settings->bools.menu_xmb_controls_auto && xmb->controls_input)
      return xmb->controls_input == 2;
   return settings->uints.menu_xmb_controls == 1;
}

/* Mouse motion is a reveal request only in the controls' own edge band. */
static bool xmb_action_bar_pointer_intent(const xmb_handle_t *xmb,
      unsigned dims, int x, int y)
{
   int height = VIDEO_SCALE_H(dims);
   return xmb->pointer.type == MENU_POINTER_TOUCHSCREEN
         || (xmb->pointer.type == MENU_POINTER_MOUSE && x >= 0
            && x < (int)VIDEO_SCALE_W(dims)
            && y >= height - XMB_ACTION_BAR_HEIGHT(xmb->font_size, height)
            && y < height);
}

static void xmb_action_bar_activity(xmb_handle_t *xmb)
{
   if (xmb->pointer_action && xmb->pointer.type == MENU_POINTER_MOUSE
         && !xmb_action_bar_pointer_intent(xmb, xmb->last_dims,
            VIDEO_POS_X(xmb->pointer.pos), VIDEO_POS_Y(xmb->pointer.pos)))
      return;
   xmb->action_bar_last_activity = menu_driver_get_current_time();
   xmb->action_bar_active = xmb_controls_bar(xmb);
}

XMB_NOINLINE static enum menu_action xmb_context_dismiss(xmb_handle_t *xmb)
{
   uintptr_t tag = (uintptr_t)&xmb->context_progress;
   menu_input_t *input = &menu_state_get_ptr()->input_state;
   /* A held contact must not release onto the restored parent. */
   if (input->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
      input->select_inhibit = true;
   if (xmb->context_choice)
   {
      xmb->context_press_active = false;
      return MENU_ACTION_CANCEL;
   }
   if (!config_get_ptr()->bools.menu_horizontal_animation
         || !xmb->allow_horizontal_animation || xmb->context_progress <= 0)
      return MENU_ACTION_CANCEL;
   gfx_animation_kill_by_tag(&tag);
   {
      gfx_animation_ctx_entry_t entry = {0};
      entry.subject = &xmb->context_progress;
      entry.tag = tag;
      entry.target_value = 0;
      entry.duration = XMB_DELAY * 0.75f;
      entry.easing_enum = EASING_OUT_QUAD;
      if (!gfx_animation_push(&entry))
         return MENU_ACTION_CANCEL;
   }
   xmb->context_closing = true;
   xmb->context_press_active = false;
   return MENU_ACTION_NOOP;
}

static enum menu_action xmb_parse_menu_entry_action(
      xmb_handle_t *xmb, enum menu_action action)
{
   enum menu_action new_action  = action;
   struct menu_state   *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list       = menu_st->entries.list;

   if (action != MENU_ACTION_NOOP)
   {
      if (!xmb->pointer_action)
         xmb->controls_input = 1;
      xmb_action_bar_activity(xmb);
   }

   if (xmb->context_active)
   {
      if (xmb->context_closing)
      {
         if (!config_get_ptr()->bools.menu_horizontal_animation)
         {
            uintptr_t tag = (uintptr_t)&xmb->context_progress;
            gfx_animation_kill_by_tag(&tag);
            xmb->context_progress = 0;
         }
         if (xmb->context_progress > 0)
            return MENU_ACTION_NOOP;
         xmb->context_closing = false;
         return MENU_ACTION_CANCEL;
      }
      if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_SEARCH || action == MENU_ACTION_LEFT)
         return xmb_context_dismiss(xmb);
      if (action == MENU_ACTION_RIGHT || action == MENU_ACTION_SCAN)
         return MENU_ACTION_NOOP;
   }

   if (action == MENU_ACTION_SELECT && xmb->is_playlist && !xmb->show_fullscreen_thumbnails)
   {
      menu_rows_t *list = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
      if (xmb_playlist_options_row(list, menu_st->selection_ptr)
            && list->list[menu_st->selection_ptr].type != FILE_TYPE_RPL_ENTRY)
      {
         xmb_context_capture(xmb, list, menu_st->selection_ptr);
         menu_action_ok_playlist_view_options(menu_st->selection_ptr);
         return MENU_ACTION_NOOP;
      }
   }

   if ((xmb->is_file_list
            || (xmb->is_playlist && action == MENU_ACTION_OK
               && menu_media_selected_in_history(menu_st)))
         && !xmb->show_fullscreen_thumbnails
         && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT || action == MENU_ACTION_START)
         && menu_media_open_selected_file(menu_st, &xmb->thumbnails.left, &xmb->thumbnails.right,
               xmb->fullscreen_thumbnail_label,
               sizeof(xmb->fullscreen_thumbnail_label)))
   {
      xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
      xmb->fullscreen_thumbnails_available = true;
      xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);
      return MENU_ACTION_NOOP;
   }

   if (xmb->show_fullscreen_thumbnails
         && menu_media_controls_action(&xmb->media, action,
            menu_driver_get_current_time()))
      return MENU_ACTION_NOOP;
   if (xmb->show_fullscreen_thumbnails
         && (xmb->is_file_list || xmb->is_playlist)
         && menu_media_step_viewer(&xmb->media, menu_st, action,
               config_get_ptr()->bools.menu_navigation_wraparound_enable))
      return MENU_ACTION_NOOP;
   if (xmb->show_fullscreen_thumbnails && action == MENU_ACTION_OK
         && ((xmb->is_file_list && menu_media_selected_is_viewable(menu_st))
            || (xmb->is_playlist && menu_media_selected_in_history(menu_st))))
      return MENU_ACTION_NOOP;

   /* Scan user inputs */
   switch (action)
   {
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         if (xmb->show_fullscreen_thumbnails && (xmb->is_quick_menu && !menu_is_running_quick_menu()))
            return MENU_ACTION_NOOP;

         if (menu_settings_search_active())
            break;

         /* Check whether left/right action will
          * trigger a tab switch event */
         if (xmb->depth == 1)
         {
            retro_time_t current_time = menu_driver_get_current_time();
            /* Determine whether input repeat is
             * currently active
             * > This is always true when scroll
             *   acceleration is greater than zero */
            size_t scroll_accel       = menu_st->scroll.acceleration;

#ifdef HAVE_AUDIOMIXER
            settings_t *settings      = config_get_ptr();
            size_t category           = xmb->categories_selection_ptr;
            size_t list_size          = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL) + xmb->system_tab_end;
            /* We only want the scrolling sound to play if any of the following are true:
             * 1. Wraparound is enabled (since the category is guaranteed to change)
             * 2. We're scrolling right, but we aren't on the last category
             * 3. We're scrolling left, but we aren't on the first category */
            bool fail_condition       = ((action == MENU_ACTION_RIGHT)
                  ? (category == list_size)
                  : (category == 0)) && !(settings->bools.menu_navigation_wraparound_enable);

            if (     ((current_time - xmb->last_tab_switch_time) >= XMB_TAB_SWITCH_REPEAT_DELAY || scroll_accel <= 0)
                  && !fail_condition)
               audio_driver_mixer_play_scroll_sound(action == MENU_ACTION_RIGHT);
#endif

            if (scroll_accel > 0)
            {
               /* Ignore input action if tab switch period
                * is less than defined limit */
               if ((current_time - xmb->last_tab_switch_time) < XMB_TAB_SWITCH_REPEAT_DELAY)
               {
                  new_action = MENU_ACTION_NOOP;
                  break;
               }
            }
            xmb->last_tab_switch_time = current_time;
         }
         break;
      case MENU_ACTION_START:
         if (     (xmb->is_state_slot)
               || (xmb->is_quick_menu && menu_is_running_quick_menu()))
            break;

         /* If this is a menu with thumbnails, attempt
          * to show fullscreen thumbnail view */
         if (     xmb_fullscreen_thumbnails_available(xmb, menu_st)
               && !xmb->show_fullscreen_thumbnails)
         {
            xmb_hide_fullscreen_thumbnails(xmb, false);
            xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);
            new_action = MENU_ACTION_NOOP;
         }
         else if (xmb->show_fullscreen_thumbnails
               || xmb->want_fullscreen_thumbnails)
         {
            xmb_hide_fullscreen_thumbnails(xmb, true);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SCAN:
         if (xmb->is_playlist_tab)
         {
            size_t selection           = menu_st->selection_ptr;
            size_t new_selection       = menu_playlists_tab_random_selection(selection);

            if (new_selection != selection)
            {
               menu_st->selection_ptr = new_selection;
               if (menu_st->driver_ctx->navigation_set)
                  menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
            }

            new_action = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
         }
         else if ((xmb->is_playlist)
               || (xmb->is_explore_list))
         {
            size_t selection     = menu_st->selection_ptr;
            size_t new_selection = menu_playlist_random_selection(selection, xmb->is_explore_list);

            if (new_selection != selection)
            {
               menu_st->selection_ptr = new_selection;
               xmb_selection_pointer_changed(xmb, true);
            }

            new_action    = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }

         /* Save state delete */
         if (     (xmb->is_state_slot)
               || (xmb->is_quick_menu && *xmb->savestate_thumbnail_file_path))
         {
            action_delete_savestate(NULL, NULL, 0, 0);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SEARCH:
         if (!xmb_controls_bar(xmb)
               && xmb->is_playlist && !xmb->show_fullscreen_thumbnails)
         {
            menu_rows_t *list = menu_list
                  ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
            if (xmb_playlist_options_row(list, menu_st->selection_ptr))
            {
               xmb_context_capture(xmb, list, menu_st->selection_ptr);
               if (list->list[menu_st->selection_ptr].type == FILE_TYPE_RPL_ENTRY)
                  new_action = MENU_ACTION_SELECT;
               else
               {
                  menu_action_ok_playlist_view_options(menu_st->selection_ptr);
                  new_action = MENU_ACTION_NOOP;
               }
               break;
            }
         }
         /* Save state slot fullscreen toggle */
         if (     !xmb->show_fullscreen_thumbnails
               && (  (xmb->is_state_slot)
                  || (xmb->is_quick_menu && *xmb->savestate_thumbnail_file_path)))
         {
            xmb_hide_fullscreen_thumbnails(xmb, false);
            xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);
            new_action = MENU_ACTION_NOOP;
         }
         else if (xmb->show_fullscreen_thumbnails
               && (xmb->is_state_slot || (xmb->is_quick_menu && menu_is_running_quick_menu())))
         {
            xmb_hide_fullscreen_thumbnails(xmb, true);
            new_action = MENU_ACTION_NOOP;
         }
         /* Playlist thumbnail cycle */
         if (     (xmb->show_fullscreen_thumbnails)
               || ((xmb->is_quick_menu) && !menu_is_running_quick_menu()))
         {
            xmb->skip_thumbnail_reset = false;
            action_switch_thumbnail(NULL, NULL, 0, 0);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_OK:
         if (xmb->is_state_slot)
            xmb->skip_thumbnail_reset = true;

         /* Open fullscreen thumbnail with Ok when core is running
            to prevent accidental imageviewer core launch */
         if (     xmb->libretro_running
               && xmb->is_file_list
               && xmb_fullscreen_thumbnails_available(xmb, menu_st)
               && xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr) == XMB_SYSTEM_TAB_MAIN)
         {
            /* Allow launch if already using "imageviewer" core */
            if (string_is_equal(runloop_state_get_ptr()->system.info.library_name, "Image Viewer"))
               break;

            if (xmb->show_fullscreen_thumbnails)
               xmb_hide_fullscreen_thumbnails(xmb, true);
            else
               xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);
            return MENU_ACTION_NOOP;
         }

         if (xmb->show_fullscreen_thumbnails || xmb->want_fullscreen_thumbnails)
         {
            xmb_hide_fullscreen_thumbnails(xmb, true);
            if (!xmb->is_state_slot && !xmb->is_playlist && !xmb->is_explore_list)
               return MENU_ACTION_NOOP;
         }

         /* Make transition smoother for single-click playlist launching */
         if (     config_get_ptr()->bools.input_menu_singleclick_playlists
               && xmb->is_explore_list)
         {
            if (xmb->is_explore_list)
            {
#if defined(HAVE_LIBRETRODB)
               unsigned type = menu_entries_get_type(menu_st->selection_ptr);
               if (     type == FILE_TYPE_RDB
                     || type == FILE_TYPE_PLAIN
                     || !menu_explore_is_content_list())
                  break;
#endif
            }
            xmb->alpha_list = 0.0f;
            xmb->draw_entry_hold_until = menu_driver_get_current_time()
                  + MENU_DRAW_ENTRY_DELAY;
         }
         break;
      case MENU_ACTION_CANCEL:
         if (xmb->is_state_slot)
            xmb->skip_thumbnail_reset = true;

         if (xmb->show_fullscreen_thumbnails || xmb->want_fullscreen_thumbnails)
         {
            xmb->skip_thumbnail_reset = false;
            xmb_hide_fullscreen_thumbnails(xmb, true);
            return MENU_ACTION_NOOP;
         }

         /* Back up to Main Menu and first item */
         if (     !menu_entries_search_get_terms()
               &&  MENU_LIST_GET_STACK_SIZE(menu_list, 0) == 1)
         {
            if (xmb_get_system_tab(xmb,
                  (unsigned)xmb->categories_selection_ptr) == XMB_SYSTEM_TAB_MAIN)
            {
               /* Jump to first item on Main Menu */
               menu_st->selection_ptr = 0;
               xmb_selection_pointer_changed(xmb, true);
            }
            else if (!config_get_ptr()->bools.menu_xmb_show_horizontal_list)
            {
               /* Reset horizontal list to Main Menu */
               menu_rows_t *menu_stack    = menu_list ? MENU_LIST_GET(menu_list, 0) : NULL;
               menu_rows_t *selection_buf = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
               size_t stack_size          = menu_stack ? menu_stack->size : 0;

               /* Relabelling needs an entry to relabel: with an empty
                * stack, stack_size - 1 indexes SIZE_MAX and the free
                * releases whatever that read returns. */
               if (stack_size > 0)
               {
                  menu_rows_set_label_at_offset(menu_stack,
                        stack_size - 1, MENU_ENUM_LABEL_MAIN_MENU_STR);
                  menu_stack->list[stack_size - 1].type  = MENU_SETTINGS;
               }

               menu_driver_deferred_push_content_list(selection_buf);
            }
            else if (config_get_ptr()->bools.input_menu_allow_tabs_back)
            {
               /* Jump to Main Menu */
               size_t i           = 0;
               size_t current_tab = xmb->categories_selection_ptr;

               struct menu_row_view entry;
               MENU_ENTRY_INITIALIZE(entry);
               menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);

               /* Icon animations get stuck if they happen too fast,
                * therefore allow it only on the last action */
               xmb->allow_horizontal_animation = false;
               /* Prevent dynamic wallpaper flashing during jump */
               xmb->allow_dynamic_wallpaper    = false;

               for (i = 0; i < current_tab; i++)
               {
                  if (i == current_tab - 1)
                  {
                     xmb->allow_horizontal_animation = true;
                     xmb->allow_dynamic_wallpaper    = true;
                  }

                  xmb_menu_entry_action(xmb,
                        &entry, menu_st->selection_ptr, MENU_ACTION_LEFT);
               }
            }
            return MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_INFO:
         if (     (xmb->is_playlist || xmb->is_explore_list)
               && VIDEO_SCALE_W(xmb->last_dims) > 320
               && VIDEO_SCALE_H(xmb->last_dims) > 240)
         {
            xmb->show_thumbnails = !xmb->show_thumbnails;
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_UP:
      case MENU_ACTION_DOWN:
      case MENU_ACTION_SCROLL_UP:
      case MENU_ACTION_SCROLL_DOWN:
         if (xmb->show_fullscreen_thumbnails && xmb->is_quick_menu)
            return MENU_ACTION_NOOP;
         break;
      default:
         /* In all other cases, pass through input
          * menu action without intervention */
         break;
   }

   switch (new_action)
   {
      case MENU_ACTION_UP:
      case MENU_ACTION_DOWN:
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_CANCEL:
         if (     config_get_ptr()->bools.input_menu_singleclick_playlists
               && !xmb->context_active && xmb->alpha_list < 1.0f)
         {
            xmb_animation_list_alpha(xmb, true);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      default:
         break;
   }

   return new_action;
}

/* Menu entry action callback */
static int xmb_menu_entry_action(
      void *userdata, struct menu_row_view *entry,
      size_t i, enum menu_action action)
{
   xmb_handle_t *xmb           = (xmb_handle_t*)userdata;
   menu_main_editor_t *e = &xmb->main_editor;
   enum menu_action new_action;
   int ret;
   if (e->open)
   {
      menu_main_input(e, action);
      return 0;
   }
   if (xmb->main_layout && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT)
         && (int)i == menu_main_row(MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0),
               MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN))
   {
      e->open = true;
      e->advanced = false;
      e->selection = e->first = e->at = e->last = 0;
      e->press = -1;
      e->pointer = xmb->pointer.pos;
      menu_main_read(e->history, config_get_ptr(), true);
      menu_main_index(e);
      xmb->drag_mode = XMB_DRAG_NONE;
      return 0;
   }
   new_action = xmb_parse_menu_entry_action(xmb, action);
   ret = (new_action == MENU_ACTION_OK || new_action == MENU_ACTION_SELECT)
         && xmb->is_playlist && menu_entries_get_type(i) == FILE_TYPE_RPL_ENTRY
         ? menu_playlist_entry_action(userdata, i, new_action == MENU_ACTION_OK
               && !config_get_ptr()->uints.playlist_entry_action)
         : generic_menu_entry_action(userdata, entry, i, new_action);
   if (xmb->context_rows
         && xmb_list_get_size(xmb, MENU_LIST_PLAIN) <= xmb->context_depth)
      xmb_context_clear(xmb);
   return ret;
}

static int xmb_pointer_entry_action(xmb_handle_t *xmb, struct menu_row_view *entry,
      size_t selection, enum menu_action action)
{
   bool was_pointer = xmb->pointer_action;
   int ret;
   xmb->pointer_action = true;
   xmb->controls_input = 2;
   /* At root, pointer Left/Right comes from category navigation.
    * Search rows bind those actions to edits, unlike ordinary tabs. */
   if (xmb->depth == 1 && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         && menu_settings_search_active())
   {
      struct menu_state *menu = menu_state_get_ptr();
      size_t last = xmb->system_tab_end + (xmb->show_playlist_tabs
            ? xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL) : 0);
      bool edge = action == MENU_ACTION_LEFT
            ? !xmb->categories_selection_ptr : xmb->categories_selection_ptr >= last;
      ret = 0;
      if (xmb->show_horizontal_list && menu->driver_ctx->list_cache &&
            (!edge || config_get_ptr()->bools.menu_navigation_wraparound_enable))
      {
         menu->driver_ctx->list_cache(xmb, MENU_LIST_HORIZONTAL, action);
         ret = menu_driver_deferred_push_content_list(
               MENU_LIST_GET_SELECTION(menu->entries.list, 0));
      }
   }
   else
      ret = xmb_menu_entry_action(xmb, entry, selection, action);
   xmb->pointer_action = was_pointer;
   return ret;
}

static void xmb_layout_common(xmb_handle_t *xmb, float scale_factor, unsigned new_font_size)
{
   float margins_title           = xmb->margins_title;
   float margins_title_h_offset  = xmb->margins_title_horizontal_offset;

   xmb->categories_active_zoom   = 1.0f;
   xmb->categories_passive_zoom  = 0.5f;
   xmb->items_active_zoom        = 1.0f;
   xmb->items_passive_zoom       = 0.5f;

   xmb->categories_active_alpha  = 1.0f;
   xmb->categories_passive_alpha = 0.75f;
   xmb->items_active_alpha       = 1.0f;
   xmb->items_passive_alpha      = 0.75f;

   xmb->shadow_offset            = 4.0f           * scale_factor;
   if (xmb->shadow_offset < 2.0)
      xmb->shadow_offset         = 1.0f;
   if (xmb->shadow_offset > 2.0)
      xmb->shadow_offset         = 2.0f;

   xmb->margins_title_left       = (margins_title * scale_factor)
                                 + (4 * scale_factor)
                                 + (margins_title_h_offset * scale_factor);
   xmb->margins_title_top        = (margins_title * scale_factor)
                                 + (new_font_size - (new_font_size / 6) * scale_factor);
   xmb->margins_title_bottom     = (margins_title * scale_factor) + (4 * scale_factor);

   xmb->margins_dialog           = new_font_size * 2.0f;
   xmb->margins_slice            = new_font_size / 2.0f;

   xmb->cursor_size              = VIDEO_PX(64.0f  * scale_factor);
   xmb->icon_size                = VIDEO_PX(128.0f * scale_factor);

   /* Limit minimum font size */
   xmb->font_size                = (xmb->font_size  < 7) ? 7.0f : xmb->font_size;
   xmb->font2_size               = (xmb->font2_size < 6) ? 6.0f : xmb->font2_size;
}

static void xmb_layout_ps3(xmb_handle_t *xmb, settings_t *settings)
{
   float scale_factor            = xmb->last_scale_factor;
   float scale_cap               = xmb->scale_cap;
   unsigned new_font_size        = 32 * scale_factor;

   xmb->above_subitem_offset     =  1.5f / scale_cap;
   xmb->above_item_offset        = -1.0f / scale_cap;
   xmb->active_item_factor       =  3.0f / scale_cap;
   xmb->under_item_offset        =  5.0f / scale_cap;

   /* Scaling limits */
   if (xmb->active_item_factor < 2)
      xmb->active_item_factor    = 2.0f;

   if (xmb->above_subitem_offset < 1.5f)
      xmb->above_subitem_offset  = 1.5f;

   if (xmb->under_item_offset < 3)
      xmb->under_item_offset     = 3.0f;

   if (     !settings->bools.menu_show_sublabels
         && !settings->bools.menu_xmb_entry_icons)
   {
      xmb->active_item_factor    = 3.0f / scale_cap;
      xmb->above_subitem_offset  = 3.0f / scale_cap;
      xmb->under_item_offset     = 3.0f / scale_cap;
   }

   xmb->font_size                = new_font_size;
   xmb->font2_size               = 22.0f          * scale_factor;

   xmb->icon_spacing_horizontal  = 192.0f         * scale_factor / scale_cap;
   xmb->icon_spacing_vertical    = 64.0f          * scale_factor;

   xmb->margins_screen_top       = (256 + 16)     * scale_factor / scale_cap;
   xmb->margins_screen_left      = 336.0f         * scale_factor / scale_cap;

   xmb->margins_label_left       = 85.0f          * scale_factor / scale_cap;
   xmb->margins_label_top        = new_font_size / 3.0f;

   xmb->margins_setting_left     = 660.0f         * scale_factor / scale_cap * xmb->scale_mod[6];

   xmb_layout_common(xmb, scale_factor, new_font_size);
   xmb->icon_size /= scale_cap;
}

static void xmb_layout_psp(xmb_handle_t *xmb, settings_t *settings)
{
   float scale_factor            = xmb->last_scale_factor;
   float scale_cap               = xmb->scale_cap;
   unsigned new_font_size        = 26 * scale_factor;

   xmb->above_subitem_offset     =  1.5f / scale_cap;
   xmb->above_item_offset        = -0.5f / scale_cap;
   xmb->active_item_factor       =  2.0f / scale_cap;
   xmb->under_item_offset        =  3.0f / scale_cap;

   /* Scaling limits */
   if (xmb->active_item_factor < 1)
      xmb->active_item_factor    = 1.0f;

   if (xmb->above_subitem_offset < 1)
      xmb->above_subitem_offset  = 1.0f;

   if (xmb->under_item_offset < 1)
      xmb->under_item_offset     = 1.0f;

   if (     !settings->bools.menu_show_sublabels
         && !settings->bools.menu_xmb_entry_icons)
   {
      xmb->active_item_factor    = 2.0f / scale_cap;
      xmb->above_subitem_offset  = 2.0f / scale_cap;
      xmb->under_item_offset     = 2.0f / scale_cap;
   }

   xmb->font_size                = new_font_size;
   xmb->font2_size               = 18.0f          * scale_factor;

   xmb->icon_spacing_horizontal  = 192.0f         * scale_factor / scale_cap;
   xmb->icon_spacing_vertical    = 82.0f          * scale_factor;

   xmb->margins_screen_top       = 192.0f         * scale_factor / scale_cap;
   xmb->margins_screen_left      = 136.0f         * scale_factor / scale_cap;

   xmb->margins_label_left       = 85.0f          * scale_factor / scale_cap;
   xmb->margins_label_top        = new_font_size / 3.0f;

   xmb->margins_setting_left     = 520.0f         * scale_factor / scale_cap * xmb->scale_mod[6];

   xmb_layout_common(xmb, scale_factor, new_font_size);
   xmb->icon_size /= scale_cap;
}

static void xmb_init_scale_mod(float *scale_mod, float scale_value)
{
   uint8_t i;

   /* scaling multiplier formulas made from these values:     */
   /* xmb_scale 50 = {2.5, 2.5,   2, 1.7, 2.5,   4, 2.4, 2.5} */
   /* xmb_scale 75 = {  2, 1.6, 1.6, 1.4, 1.5, 2.3, 1.9, 1.3} */
   {
      /* text length & word wrap (base 35 apply to file browser, 1st column) */
      scale_mod[0] = -0.03 * scale_value + 4.083;
      /* playlist text length when thumbnail is ON (small, base 40) */
      scale_mod[1] = -0.03 * scale_value + 3.95;
      /* playlist text length when thumbnail is OFF (large, base 70) */
      scale_mod[2] = -0.02 * scale_value + 3.033;
      /* sub-label length & word wrap */
      scale_mod[3] = -0.014 * scale_value + 2.416;
      /* thumbnail size & vertical margin from top */
      scale_mod[4] = -0.03 * scale_value + 3.916;
      /* thumbnail horizontal left margin (horizontal positioning) */
      scale_mod[5] = -0.06 * scale_value + 6.933;
      /* margin before 2nd column start (shaders parameters, cheats...) */
      scale_mod[6] = -0.024 * scale_value + 3.400;
      /* text length & word wrap (base 35 apply to 2nd column in cheats, shaders, etc) */
      scale_mod[7] = 134.179 * pow(scale_value, -1.0778);

      for (i = 0; i < 8; i++)
         if (scale_mod[i] < 1)
            scale_mod[i] = 1;
   }
}

/* Resettle the two horizontal offsets that are cached rather than
 * recomputed per frame.
 *
 * Both are derived from values xmb_layout() has just changed —
 * xmb->x from icon_size, xmb->categories_x_pos from
 * icon_spacing_horizontal — but they are otherwise only written on a
 * depth or category change. Left alone across a scale change they keep
 * the offsets from the old scale, which slides the category icon and
 * the entry column sideways until the user navigates out and back.
 *
 * Any tween in flight on either has a target computed at the old
 * scale, so it has to be killed rather than allowed to finish; this
 * mirrors what xmb_context_reset_horizontal_list() already does when
 * it assigns these directly. */
static void xmb_refresh_horizontal_offsets(xmb_handle_t *xmb)
{
   uintptr_t tag     = (uintptr_t)&xmb->x;
   uintptr_t cat_tag = (uintptr_t)&xmb->categories_x_pos;
   int depth         = ((xmb->context_active ? (int)xmb->context_depth : xmb->depth) > 1) ? 2 : 1;

   gfx_animation_kill_by_tag(&tag);
   gfx_animation_kill_by_tag(&cat_tag);
   tag = (uintptr_t)&xmb->submenu_progress;
   gfx_animation_kill_by_tag(&tag);
   xmb->submenu_progress = 1;
   xmb->submenu_reversing = false;

   xmb->categories_x_pos = xmb->icon_spacing_horizontal
         * -(float)xmb->categories_selection_ptr;

   /* Clamped the same way the settled value is elsewhere: the opening
    * animation is only pushed for depth <= 2, so deeper stacks keep
    * the depth-2 offset. */
   xmb->x                = xmb->icon_size
         * (xmb->use_ps3_layout ? 1.1f : 0.7f) * -(depth * 2 - 2);
}

static void xmb_layout(xmb_handle_t *xmb)
{
   unsigned i;
   settings_t *settings         = config_get_ptr();
   struct menu_state   *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list       = menu_st->entries.list;
   menu_rows_t *selection_buf   = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t selection             = menu_st->selection_ptr;
   unsigned current             = (unsigned)selection;
   unsigned end                 = (unsigned)MENU_LIST_GET_SELECTION(menu_list, 0)->size;

   xmb_init_scale_mod(xmb->scale_mod, settings->floats.menu_scale_factor * 100.0f);
   xmb->scale_cap = (settings->floats.menu_scale_factor > 1.0f)
         ? settings->floats.menu_scale_factor
         : 1.0f;

   if (xmb->use_ps3_layout)
      xmb_layout_ps3(xmb, settings);
   else
      xmb_layout_psp(xmb, settings);
   menu_icon_layout(xmb->icon_size);

   for (i = 0; i < end; i++)
   {
      float ia         = xmb->items_passive_alpha;
      float iz         = xmb->items_passive_zoom;
      xmb_node_t *node = (xmb_node_t*)selection_buf->list[i].userdata;

      if (!node)
         continue;

      if (i == current)
      {
         ia             = xmb->items_active_alpha;
         iz             = xmb->items_active_alpha;
      }

      node->alpha       = ia;
      node->label_alpha = ia;
      node->zoom        = iz;
      node->y           = xmb_item_y(xmb, i, current);
   }

   /* node->y above is resettled from the new spacing; the horizontal
    * offsets are cached rather than per-frame and need the same. */
   xmb_refresh_horizontal_offsets(xmb);
}

static const char *xmb_texture_path(unsigned id)
{
   switch (id)
   {
      case XMB_TEXTURE_MAIN_MENU:
#if defined(HAVE_LAKKA)
         return "lakka.png";
#else
         return "retroarch.png";
#endif
      case XMB_TEXTURE_SETTINGS:
         return "settings.png";
      case XMB_TEXTURE_HISTORY:
         return "history.png";
      case XMB_TEXTURE_FAVORITES:
         return "favorites.png";
      case XMB_TEXTURE_ADD_FAVORITE:
         return "add-favorite.png";
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case XMB_TEXTURE_IMAGES:
         return "images.png";
#endif
      case XMB_TEXTURE_MUSICS:
         return "musics.png";
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case XMB_TEXTURE_MOVIES:
         return "movies.png";
#endif
      case XMB_TEXTURE_SETTING:
         return "setting.png";
      case XMB_TEXTURE_SUBSETTING:
         return "subsetting.png";
      case XMB_TEXTURE_ARROW:
         return "arrow.png";
      case XMB_TEXTURE_RUN:
         return "run.png";
      case XMB_TEXTURE_CLOSE:
         return "close.png";
      case XMB_TEXTURE_RESUME:
         return "resume.png";
      case XMB_TEXTURE_CLOCK:
         return "clock.png";
      case XMB_TEXTURE_BATTERY_FULL:
         return "battery-full.png";
      case XMB_TEXTURE_BATTERY_CHARGING:
         return "battery-charging.png";
      case XMB_TEXTURE_BATTERY_80:
         return "battery-80.png";
      case XMB_TEXTURE_BATTERY_60:
         return "battery-60.png";
      case XMB_TEXTURE_BATTERY_40:
         return "battery-40.png";
      case XMB_TEXTURE_BATTERY_20:
         return "battery-20.png";
      case XMB_TEXTURE_POINTER:
         return "pointer.png";
      case XMB_TEXTURE_SAVESTATE:
         return "savestate.png";
      case XMB_TEXTURE_LOADSTATE:
         return "loadstate.png";
      case XMB_TEXTURE_UNDO:
         return "undo.png";
      case XMB_TEXTURE_CORE_INFO:
         return "core-infos.png";
      case XMB_TEXTURE_BLUETOOTH:
         return "bluetooth.png";
      case XMB_TEXTURE_WIFI:
         return "wifi.png";
      case XMB_TEXTURE_CORE_OPTIONS:
         return "core-options.png";
      case XMB_TEXTURE_INPUT_REMAPPING_OPTIONS:
         return "core-input-remapping-options.png";
      case XMB_TEXTURE_CHEAT_OPTIONS:
         return "core-cheat-options.png";
      case XMB_TEXTURE_DISK_OPTIONS:
         return "core-disk-options.png";
      case XMB_TEXTURE_SHADER_OPTIONS:
         return "core-shader-options.png";
      case XMB_TEXTURE_ACHIEVEMENT_LIST:
         return "achievement-list.png";
      case XMB_TEXTURE_SCREENSHOT:
         return "screenshot.png";
      case XMB_TEXTURE_RELOAD:
         return "reload.png";
      case XMB_TEXTURE_RENAME:
         return "rename.png";
      case XMB_TEXTURE_FILE:
         return "file.png";
      case XMB_TEXTURE_FOLDER:
         return "folder.png";
      case XMB_TEXTURE_ZIP:
         return "zip.png";
      case XMB_TEXTURE_FAVORITE:
         return "favorites-content.png";
      case XMB_TEXTURE_IMAGE:
         return "image.png";
      case XMB_TEXTURE_MUSIC:
         return "music.png";
      case XMB_TEXTURE_MOVIE:
         return "movie.png";
      case XMB_TEXTURE_CORE:
         return "core.png";
      case XMB_TEXTURE_RDB:
         return "database.png";
      case XMB_TEXTURE_CURSOR:
         return "cursor.png";
      case XMB_TEXTURE_SWITCH_ON:
         return "on.png";
      case XMB_TEXTURE_SWITCH_OFF:
         return "off.png";
      case XMB_TEXTURE_ADD:
         return "add.png";
#ifdef HAVE_NETWORKING
      case XMB_TEXTURE_NETPLAY:
         return "netplay.png";
      case XMB_TEXTURE_ROOM:
         return "menu_room.png";
      case XMB_TEXTURE_ROOM_LAN:
         return "menu_room_lan.png";
      case XMB_TEXTURE_ROOM_RELAY:
         return "menu_room_relay.png";
#endif
      case XMB_TEXTURE_KEY:
         return "key.png";
      case XMB_TEXTURE_KEY_HOVER:
         return "key-hover.png";
      case XMB_TEXTURE_DIALOG_SLICE:
         return "dialog-slice.png";
      case XMB_TEXTURE_ACHIEVEMENTS:
         return "menu_achievements.png";
      case XMB_TEXTURE_AUDIO:
         return "menu_audio.png";
      case XMB_TEXTURE_DRIVERS:
         return "menu_drivers.png";
      case XMB_TEXTURE_EXIT:
         return "menu_exit.png";
      case XMB_TEXTURE_FRAMESKIP:
         return "menu_frameskip.png";
      case XMB_TEXTURE_INFO:
         return "menu_info.png";
      case XMB_TEXTURE_INPUT_SETTINGS:
         return "Libretro - Pad.png";
      case XMB_TEXTURE_LATENCY:
         return "menu_latency.png";
      case XMB_TEXTURE_NETWORK:
         return "menu_network.png";
      case XMB_TEXTURE_POWER:
         return "menu_power.png";
      case XMB_TEXTURE_RECORD:
         return "menu_record.png";
      case XMB_TEXTURE_SAVING:
         return "menu_saving.png";
      case XMB_TEXTURE_UPDATER:
         return "menu_updater.png";
      case XMB_TEXTURE_VIDEO:
         return "menu_video.png";
      case XMB_TEXTURE_MIXER:
         return "menu_mixer.png";
      case XMB_TEXTURE_LOG:
         return "menu_log.png";
      case XMB_TEXTURE_OSD:
         return "menu_osd.png";
      case XMB_TEXTURE_UI:
         return "menu_ui.png";
      case XMB_TEXTURE_USER:
         return "menu_user.png";
      case XMB_TEXTURE_PRIVACY:
         return "menu_privacy.png";
      case XMB_TEXTURE_PLAYLIST:
         return "menu_playlist.png";
      case XMB_TEXTURE_MONO_ACCESSIBILITY:
         return "menu_accessibility.png";
      case XMB_TEXTURE_MONO_AI_SERVICE:
         return "menu_ai.png";
      case XMB_TEXTURE_MONO_AI_ENABLE:
         return "ai.png";
      case XMB_TEXTURE_MONO_HELP:
         return "menu_help.png";
      case XMB_TEXTURE_MONO_WIFI_SETTINGS:
         return "signal-3.png";
      case XMB_TEXTURE_MONO_WIFI_SCAN:
         return "signal-transfer.png";
      case XMB_TEXTURE_MONO_WIFI_DISCONNECT:
         return "signal-0.png";
      case XMB_TEXTURE_DISC:
         return "disc.png";
      case XMB_TEXTURE_QUICKMENU:
         return "menu_quickmenu.png";
      case XMB_TEXTURE_REWIND:
         return "menu_rewind.png";
      case XMB_TEXTURE_OVERLAY:
         return "menu_overlay.png";
      case XMB_TEXTURE_OVERRIDE:
         return "menu_override.png";
      case XMB_TEXTURE_NOTIFICATIONS:
         return "menu_notifications.png";
      case XMB_TEXTURE_STREAM:
         return "menu_stream.png";
      case XMB_TEXTURE_SHUTDOWN:
         return "menu_shutdown.png";
      case XMB_TEXTURE_INPUT_DPAD_U:
         return "input_DPAD-U.png";
      case XMB_TEXTURE_INPUT_DPAD_D:
         return "input_DPAD-D.png";
      case XMB_TEXTURE_INPUT_DPAD_L:
         return "input_DPAD-L.png";
      case XMB_TEXTURE_INPUT_DPAD_R:
         return "input_DPAD-R.png";
      case XMB_TEXTURE_INPUT_STCK_U:
         return "input_STCK-U.png";
      case XMB_TEXTURE_INPUT_STCK_D:
         return "input_STCK-D.png";
      case XMB_TEXTURE_INPUT_STCK_L:
         return "input_STCK-L.png";
      case XMB_TEXTURE_INPUT_STCK_R:
         return "input_STCK-R.png";
      case XMB_TEXTURE_INPUT_STCK_P:
         return "input_STCK-P.png";
      case XMB_TEXTURE_INPUT_BTN_U:
         return "input_BTN-U.png";
      case XMB_TEXTURE_INPUT_BTN_D:
         return "input_BTN-D.png";
      case XMB_TEXTURE_INPUT_BTN_L:
         return "input_BTN-L.png";
      case XMB_TEXTURE_INPUT_BTN_R:
         return "input_BTN-R.png";
      case XMB_TEXTURE_INPUT_LB:
         return "input_LB.png";
      case XMB_TEXTURE_INPUT_RB:
         return "input_RB.png";
      case XMB_TEXTURE_INPUT_LT:
         return "input_LT.png";
      case XMB_TEXTURE_INPUT_RT:
         return "input_RT.png";
      case XMB_TEXTURE_INPUT_SELECT:
         return "input_SELECT.png";
      case XMB_TEXTURE_INPUT_START:
         return "input_START.png";
      case XMB_TEXTURE_INPUT_ADC:
         return "input_ADC.png";
      case XMB_TEXTURE_INPUT_BIND_ALL:
         return "input_BIND_ALL.png";
      case XMB_TEXTURE_INPUT_MOUSE:
         return "input_MOUSE.png";
      case XMB_TEXTURE_INPUT_LGUN:
         return "input_LGUN.png";
      case XMB_TEXTURE_INPUT_TURBO:
         return "input_TURBO.png";
      case XMB_TEXTURE_CHECKMARK:
         return "menu_check.png";
      case XMB_TEXTURE_MENU_ADD:
         return "menu_add.png";
      case XMB_TEXTURE_BRIGHTNESS:
         return "menu_brightness.png";
      case XMB_TEXTURE_PAUSE:
         return "menu_pause.png";
      case XMB_TEXTURE_DEFAULT:
         return "default.png";
      case XMB_TEXTURE_DEFAULT_CONTENT:
         return "default-content.png";
      case XMB_TEXTURE_MENU_APPLY_TOGGLE:
         return "menu_apply_toggle.png";
      case XMB_TEXTURE_MENU_APPLY_COG:
         return "menu_apply_cog.png";
   }
   return NULL;
}


/* xmb keeps no font_data_impl_t, so it does not get the refresh
 * font_flush() gives ozone and materialui. Refresh the cached wrapping
 * and basic ticker metrics when the face changes. */
static void xmb_compute_wideglyph(xmb_handle_t *xmb)
{
   if (!xmb || !xmb->font)
      return;

   xmb->wideglyph_generation = font_driver_get_generation();
   xmb->wideglyph_width      = 100;
   xmb->font_glyph_width = MAX(1, font_driver_get_message_width(
         xmb->font, "W", 1, 1.0f));
   xmb->font2_glyph_width = MAX(1, font_driver_get_message_width(
         xmb->font2, "W", 1, 1.0f));

   if (xmb->wideglyph_str)
   {
      int char_width      = font_driver_get_message_width(
            xmb->font, "a", 1, 1.0f);
      int wideglyph_width = font_driver_get_message_width(
            xmb->font, xmb->wideglyph_str,
            strlen(xmb->wideglyph_str), 1.0f);

      if (wideglyph_width > 0 && char_width > 0)
         xmb->wideglyph_width = wideglyph_width * 100 / char_width;
      if (*xmb->wideglyph_str)
      {
         size_t glyphs = utf8len(xmb->wideglyph_str);
         int secondary_width = font_driver_get_message_width(xmb->font2,
               xmb->wideglyph_str, strlen(xmb->wideglyph_str), 1.0f);
         if (glyphs)
         {
            xmb->font_glyph_width = MAX(xmb->font_glyph_width,
                  (float)wideglyph_width / glyphs);
            xmb->font2_glyph_width = MAX(xmb->font2_glyph_width,
                  (float)secondary_width / glyphs);
         }
      }
   }
}

/* Unconditional above, guarded here. A fresh xmb_handle_t and a fresh
 * font_driver both start at generation 0, so a caller that knows the
 * font is new has to bypass the check or the width is never worked
 * out at all. */
static void xmb_sync_wideglyph(xmb_handle_t *xmb)
{
   if (!xmb || !xmb->font)
      return;
   if (xmb->wideglyph_generation == font_driver_get_generation())
      return;

   xmb_compute_wideglyph(xmb);
}

/* Different filenames in external packs, identical built-in masks.
 * Each owner precedes its borrower in the fixed texture list. */
static const uint8_t xmb_mono_shared[][2] = {
   { XMB_TEXTURE_ADD_FAVORITE, XMB_TEXTURE_FAVORITE },
   { XMB_TEXTURE_ACHIEVEMENTS, XMB_TEXTURE_ACHIEVEMENT_LIST },
   { XMB_TEXTURE_EXIT, XMB_TEXTURE_CLOSE },
   { XMB_TEXTURE_INFO, XMB_TEXTURE_CORE_INFO },
   { XMB_TEXTURE_NETWORK, XMB_TEXTURE_WIFI },
#ifdef HAVE_NETWORKING
   { XMB_TEXTURE_UPDATER, XMB_TEXTURE_ROOM },
#endif
   { XMB_TEXTURE_VIDEO, XMB_TEXTURE_MOVIE },
   { XMB_TEXTURE_INPUT_SETTINGS, XMB_TEXTURE_INPUT_REMAPPING_OPTIONS }
};

static MENU_ICON_GCC_SIZE void xmb_detach_mono_icons(xmb_handle_t *xmb)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(xmb_mono_shared); i++)
   {
      gfx_surface_t **slot = &xmb->textures.list[xmb_mono_shared[i][0]];
      if (*slot == xmb->textures.list[xmb_mono_shared[i][1]])
         *slot = NULL;
   }
}

static void xmb_settings_mask(struct texture_image *image,
      unsigned glyph, unsigned limit)
{
   image->width = image->height =
         menu_settings_icon_render(image->pixels, glyph, limit);
}

#ifdef HAVE_THREADS
struct xmb_settings_job
{
   struct texture_image images[MENU_GLYPH_COUNT];
   unsigned limit;
};

static void xmb_settings_render_owned(unsigned i, void *data)
{
   struct xmb_settings_job *job = (struct xmb_settings_job*)data;
   struct texture_image *image = &job->images[i];
   image->pixels = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE
         * sizeof(*image->pixels));
   if (image->pixels)
      xmb_settings_mask(image, i, job->limit);
}
#endif

static void xmb_mono_mask(struct texture_image *image,
      unsigned icon, unsigned limit)
{
   struct gfx_mono_work *work = (struct gfx_mono_work*)image->pixels;
   image->width = image->height = xmb_mono_draw_icon(work, icon, limit);
}

/* Resolve owners before binding aliases. Leave existing surfaces, coloured
 * artwork and failed uploads to the normal replacement and file paths. */
static void xmb_load_mono_masks(xmb_handle_t *xmb, bool *built,
      enum texture_filter_type filter, bool rgba)
{
   unsigned i, j;
   unsigned limit = menu_icon_limit(0);
   unsigned canvas = sizeof(struct gfx_mono_work) / sizeof(uint32_t);
   menu_icon_batch_t *batch = menu_icon_batch_begin(canvas, true, true);
   menu_icon_batch_t *spare = NULL;
   if (!batch)
      return;
   if (video_driver_thread_wrapper_active())
      spare = menu_icon_batch_begin(canvas, true, true);
   for (i = 0; i < XMB_TEXTURE_GLYPH_FIRST; i++)
   {
      const char *name = xmb_texture_path(i);
      size_t icon;
      gfx_surface_t *surface;
      if (!name || xmb->textures.list[i] || i == XMB_TEXTURE_POINTER
            || i == XMB_TEXTURE_KEY || i == XMB_TEXTURE_KEY_HOVER)
         continue;
      for (j = 0; j < ARRAY_SIZE(xmb_mono_shared); j++)
         if (i == xmb_mono_shared[j][0])
            break;
      if (j < ARRAY_SIZE(xmb_mono_shared))
         continue;
      icon = xmb_mono_find_len(name, 0);
      if (icon == ARRAY_SIZE(xmb_mono_icons)
            || menu_mono_detail_for(xmb_mono_name(icon)) != MENU_MONO_PLAIN)
         continue;
      surface = gfx_surface_still(&xmb->textures.list[i], filter);
      if (!surface)
         continue;
      menu_icon_batch_advance(&batch, &spare);
      if (!menu_icon_batch_mask(batch, surface,
               xmb_mono_mask, (unsigned)icon, limit, rgba))
      {
         struct texture_image image = {0};
         image.pixels = menu_icon_batch_pixels(batch, NULL);
         image.supports_rgba = rgba;
         xmb_mono_mask(&image, (unsigned)icon, limit);
         if (!image.width)
            continue;
         menu_icon_batch_submit(batch, surface, &image, limit);
      }
      built[i] = true;
   }
   menu_icon_batch_end(batch);
   menu_icon_batch_end(spare);
}

static MENU_ICON_GCC_SIZE void xmb_load_monochrome(xmb_handle_t *xmb, const char *iconpath)
{
   struct gfx_mono_work *work = (struct gfx_mono_work*)malloc(sizeof(*work));
   enum texture_filter_type filter = gfx_display_texture_filter();
   bool rgba = gfx_surface_wants_rgba();
   unsigned i, j;
   bool built[XMB_TEXTURE_GLYPH_FIRST] = {false};
   /* Share only successful built-in uploads, never file fallbacks. */
   gfx_surface_t *shared[ARRAY_SIZE(xmb_mono_shared)] = {0};
   if (work)
      xmb_load_mono_masks(xmb, built, filter, rgba);
   for (i = 0; i < XMB_TEXTURE_GLYPH_FIRST; i++)
   {
      const char *name = xmb_texture_path(i);
      if (!name)
         continue;
      for (j = 0; j < ARRAY_SIZE(xmb_mono_shared); j++)
         if (i == xmb_mono_shared[j][0] && shared[j] && !xmb->textures.list[i])
         {
            xmb->textures.list[i] = shared[j];
            break;
         }
      if (j < ARRAY_SIZE(xmb_mono_shared))
         continue;
      if ((built[i] && GFX_SURFACE_HANDLE(xmb->textures.list[i]))
            || xmb_mono_upload(work, &xmb->textures.list[i], name, 0, rgba, 0))
      {
         for (j = 0; j < ARRAY_SIZE(xmb_mono_shared); j++)
            if (i == xmb_mono_shared[j][1])
               shared[j] = xmb->textures.list[i];
      }
      else
      {
         char path[PATH_MAX_LENGTH];
         fill_pathname_join_special(path, iconpath, name, sizeof(path));
         gfx_surface_submit_path(gfx_surface_still(&xmb->textures.list[i],
               filter), path, rgba);
      }
   }
   if (work)
   {
      unsigned limit = menu_icon_limit(0);
      menu_icon_batch_t *batch = NULL;
#ifdef HAVE_THREADS
      struct xmb_settings_job job = {0};
      bool queued = video_driver_thread_wrapper_active();
      /* Settings look up the handle at draw time. Give each upload its
       * own canvas so the video thread can finish after this loop. */
      if (queued)
      {
         job.limit = limit;
         image_texture_set_run_pooled(MENU_GLYPH_COUNT,
               xmb_settings_render_owned, &job);
      }
      else
#endif
         batch = menu_icon_batch_begin(MENU_ART_SIZE * MENU_ART_SIZE, true, true);
      for (i = 0; i < MENU_GLYPH_COUNT; i++)
      {
         struct texture_image image = {0};
         gfx_surface_t *surface = gfx_surface_still(
               &xmb->textures.list[XMB_TEXTURE_GLYPH_FIRST + i], filter);
#ifdef HAVE_THREADS
         if (queued && job.images[i].pixels)
         {
            struct texture_image *owned = &job.images[i];
            owned->supports_rgba = rgba;
            if (surface && !surface->handle && !surface->inflight)
            {
               surface->menu_mask = 1;
               if (gfx_surface_submit_image_borrowed(surface, owned,
                        owned->pixels, free))
                  continue;
            }
            menu_icon_submit(surface, owned, 0);
            free(owned->pixels);
            continue;
         }
#endif
         if (menu_icon_batch_mask(batch, surface, xmb_settings_mask, i, limit, rgba))
            continue;
         image.pixels = menu_icon_batch_pixels(batch, work->pixels);
         image.supports_rgba = rgba;
         xmb_settings_mask(&image, i, limit);
         menu_icon_batch_submit(batch, surface, &image, limit);
      }
      menu_icon_batch_end(batch);
   }
   free(work);
}

static void xmb_texture_file_path(unsigned i, void *ud, char *buf,
      size_t len)
{
   fill_pathname_join_special(buf, (const char*)ud, xmb_texture_path(i), len);
}

static void xmb_bind_tab_textures(xmb_handle_t *xmb, unsigned menu_xmb_theme)
{
   /* The tabs draw the list's stills */
   xmb->main_menu_node.icon              = xmb->textures.list[XMB_TEXTURE_MAIN_MENU];
   xmb->settings_tab_node.icon           = xmb->textures.list[XMB_TEXTURE_SETTINGS];
   xmb->history_tab_node.icon            = xmb->textures.list[XMB_TEXTURE_HISTORY];
   xmb->favorites_tab_node.icon          = xmb->textures.list[XMB_TEXTURE_FAVORITES];
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   xmb->images_tab_node.icon             = xmb->textures.list[XMB_TEXTURE_IMAGES];
#endif
   xmb->music_tab_node.icon              = xmb->textures.list[XMB_TEXTURE_MUSICS];
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   xmb->video_tab_node.icon              = xmb->textures.list[XMB_TEXTURE_MOVIES];
#endif
   xmb->add_tab_node.icon                = xmb->textures.list[XMB_TEXTURE_ADD];
   xmb->contentless_cores_tab_node.icon  = xmb->textures.list[XMB_TEXTURE_CORE];
#if defined(HAVE_LIBRETRODB)
   xmb->explore_tab_node.icon            = xmb->textures.list[XMB_TEXTURE_RDB];
#endif
#ifdef HAVE_NETWORKING
   xmb->netplay_tab_node.icon            = xmb->textures.list[XMB_TEXTURE_NETPLAY];
#endif

   xmb->main_menu_node.alpha             = xmb->categories_active_alpha;
   xmb->main_menu_node.zoom              = xmb->categories_active_zoom;
   xmb->settings_tab_node.alpha          = xmb->categories_active_alpha;
   xmb->settings_tab_node.zoom           = xmb->categories_active_zoom;
   xmb->history_tab_node.alpha           = xmb->categories_active_alpha;
   xmb->history_tab_node.zoom            = xmb->categories_active_zoom;
   xmb->favorites_tab_node.alpha         = xmb->categories_active_alpha;
   xmb->favorites_tab_node.zoom          = xmb->categories_active_zoom;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   xmb->images_tab_node.alpha            = xmb->categories_active_alpha;
   xmb->images_tab_node.zoom             = xmb->categories_active_zoom;
#endif
   xmb->music_tab_node.alpha             = xmb->categories_active_alpha;
   xmb->music_tab_node.zoom              = xmb->categories_active_zoom;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   xmb->video_tab_node.alpha             = xmb->categories_active_alpha;
   xmb->video_tab_node.zoom              = xmb->categories_active_zoom;
#endif
   xmb->add_tab_node.alpha               = xmb->categories_active_alpha;
   xmb->add_tab_node.zoom                = xmb->categories_active_zoom;
   xmb->contentless_cores_tab_node.alpha  = xmb->categories_active_alpha;
   xmb->contentless_cores_tab_node.zoom   = xmb->categories_active_zoom;
#if defined(HAVE_LIBRETRODB)
   xmb->explore_tab_node.alpha           = xmb->categories_active_alpha;
   xmb->explore_tab_node.zoom            = xmb->categories_active_zoom;
#endif
#ifdef HAVE_NETWORKING
   xmb->netplay_tab_node.alpha           = xmb->categories_active_alpha;
   xmb->netplay_tab_node.zoom            = xmb->categories_active_zoom;
#endif

   xmb->current_menu_icon                = 0;

   /* Recolor */
   if (     menu_xmb_theme == XMB_ICON_THEME_MONOCHROME_INVERTED
         || menu_xmb_theme == XMB_ICON_THEME_AUTOMATIC_INVERTED)
      memcpy(xmb->item_color_base, xmb_color_black, sizeof(xmb->item_color_base));
   else
      memcpy(xmb->item_color_base, xmb_color_white, sizeof(xmb->item_color_base));
}


/* Build xmb->font / xmb->font2 at the sizes xmb_layout() just set.
 *
 * With defer_free set the previous handles are retired rather than
 * freed, so this is safe to call from xmb_render(); the caller gets
 * correctly sized fonts on the very next draw either way. Path
 * resolution lives here rather than at the call sites so that a
 * context reset and an in-place rebuild cannot disagree on what is
 * loaded. */
static bool xmb_rebuild_fonts(xmb_handle_t *xmb, bool is_threaded,
      bool defer_free)
{
   char fontpath[PATH_MAX_LENGTH];
   char default_fontpath[PATH_MAX_LENGTH];
   char pkg_dir[DIR_MAX_LENGTH];
   gfx_display_t *p_disp  = disp_get_ptr();
   settings_t *settings   = config_get_ptr();
   const char *lang_font  = font_driver_language_font_file();
   const char *menu_font  = settings->paths.path_menu_xmb_font;
   font_data_t *old_font  = xmb->font;
   font_data_t *old_font2 = xmb->font2;
   font_data_t *old_bloom = xmb->font_bloom;

   fontpath[0]            = '\0';

   /* The theme's font, then the language override on top of it. Both
    * are kept: the first is what to fall back to when the language
    * wants nothing special, and telling the font driver both is what
    * lets a language change rebuild these in place. */
   fill_pathname_application_special(
         default_fontpath, sizeof(default_fontpath),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_FONT);

   fill_pathname_join_special(pkg_dir,
         settings->paths.directory_assets, "pkg", sizeof(pkg_dir));

   /* An explicit menu font wins, and there is nothing to
    * re-resolve in that case. */
   if (lang_font && !(menu_font && *menu_font))
      fill_pathname_join_special(fontpath, pkg_dir, lang_font,
            sizeof(fontpath));
   else
      strlcpy(fontpath, default_fontpath, sizeof(fontpath));

   /* Recorded before the match test, not after it: the setting can
    * change to a path that resolves to the file already loaded, and
    * leaving it stale would have xmb_render() detect a change every
    * frame and call back in here forever. */
   strlcpy(xmb->last_font_path, menu_font ? menu_font : "",
         sizeof(xmb->last_font_path));

   /* Both already the fonts that were asked for. Most steps of the
    * scale slider land here, since the setting moves in hundredths
    * and font_size is an integer, and a title-margin change never
    * moves either size. */
   if (     font_driver_matches(xmb->font,  fontpath, xmb->font_size)
         && font_driver_matches(xmb->font2, fontpath, xmb->font2_size)
         && xmb->font_bloom_layout == xmb->use_ps3_layout)
      return false;

   /* Build before releasing, so the old atlas stays valid for any
    * frame still in flight and there is no window with no font at
    * all. */
   xmb->font  = gfx_display_font_file(p_disp,
         fontpath, xmb->font_size, is_threaded);
   xmb->font2 = gfx_display_font_file(p_disp,
         fontpath, xmb->font2_size, is_threaded);
   xmb->font_bloom_layout = xmb->use_ps3_layout;
   xmb->font_bloom = xmb->use_ps3_layout && p_disp->dispctx
      ? font_driver_init_first_bloom(video_driver_get_ptr(), fontpath,
            xmb->font_size, true, is_threaded, p_disp->dispctx->font_backend) : NULL;

   if (!(menu_font && *menu_font))
   {
      font_driver_set_language_font(xmb->font, pkg_dir, default_fontpath);
      font_driver_set_language_font(xmb->font2, pkg_dir, default_fontpath);
      font_driver_set_language_font(xmb->font_bloom, pkg_dir, default_fontpath);
   }

   if (defer_free)
   {
      font_driver_free_deferred(old_font);
      font_driver_free_deferred(old_font2);
      font_driver_free_deferred(old_bloom);
   }
   else
   {
      if (old_font)
         font_driver_free(old_font);
      if (old_font2)
         font_driver_free(old_font2);
      if (old_bloom)
         font_driver_free(old_bloom);
   }

   return true;
}

/* Apply a scale factor / layout change in place.
 *
 * This is the XMB counterpart to ozone_set_layout(): a scale change
 * needs the geometry recomputed and the fonts rebuilt at the new
 * sizes, and nothing else. The thumbnail, wallpaper, horizontal-list
 * and screensaver work in xmb_context_reset_internal() exists for an
 * actual graphics context reset and is scale-independent, so it is not
 * run here — which also keeps the texture-freeing calls out of
 * xmb_render(), where they are exactly what is unsafe. */
static void xmb_set_layout(xmb_handle_t *xmb, bool is_threaded)
{
   const char *wideglyph_str = msg_hash_get_wideglyph_str();
   bool wideglyph_changed    = (xmb->wideglyph_str != wideglyph_str);
   bool rebuilt;

   /* The geometry is cheap and always applied. Rasterising the two
    * atlases is not, so xmb_rebuild_fonts() decides for itself
    * whether anything it would build differs from what is loaded. */
   xmb_layout(xmb);
   rebuilt = xmb_rebuild_fonts(xmb, is_threaded, true);

   /* The wide-glyph sample follows the menu language and can move
    * without the face doing so, in which case the widths derived from
    * it still need recomputing against the font already loaded. */
   if (rebuilt || wideglyph_changed)
   {
      xmb->wideglyph_str = wideglyph_str;
      xmb_compute_wideglyph(xmb);
   }

   /* Title metrics are measured against the font. */
   if (rebuilt)
      xmb_set_title(xmb);
}

struct xmb_reset_work
{
   xmb_handle_t *xmb;
   bool is_threaded;
};

static void xmb_reset_fonts(void *data)
{
   struct xmb_reset_work *work = (struct xmb_reset_work*)data;
   xmb_handle_t *xmb           = work->xmb;

   xmb_rebuild_fonts(xmb, work->is_threaded, false);
   xmb->wideglyph_str = msg_hash_get_wideglyph_str();
   xmb_compute_wideglyph(xmb);
}

static void xmb_context_reset_internal(xmb_handle_t *xmb,
      bool is_threaded, unsigned menu_xmb_theme)
{
   char iconpath[PATH_MAX_LENGTH];
   struct menu_state *menu_st = menu_state_get_ptr();
   struct xmb_reset_work work;

   work.xmb         = xmb;
   work.is_threaded = is_threaded;
   iconpath[0] = '\0';
   fill_pathname_application_special(iconpath, sizeof(iconpath),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_ICONS);

   xmb_layout(xmb);
   xmb_detach_mono_icons(xmb);
   xmb->assets_missing = false;
   /* Keep the configured theme so a reset can pick up newly installed
    * artwork. Use the same fallback for tabs, playlists and cores. */
   xmb->use_monochrome = menu_xmb_theme == XMB_ICON_THEME_MONOCHROME
         || menu_xmb_theme == XMB_ICON_THEME_MONOCHROME_INVERTED
         || !path_is_directory(iconpath);
   if (xmb->use_monochrome)
   {
      xmb_reset_fonts(&work);
      xmb_load_monochrome(xmb, iconpath);
      xmb->assets_missing = !xmb->textures.list[XMB_TEXTURE_MAIN_MENU];
   }
   else
   {
      /* Build both fonts on the caller while workers decode the first
       * icon batch. Uploads still go through the normal deferred path. */
      gfx_surface_submit_named_with_work(xmb->textures.list, XMB_TEXTURE_MONO_FIRST,
            gfx_display_texture_filter(), xmb_texture_file_path, iconpath,
            gfx_surface_wants_rgba(), xmb_reset_fonts, &work);
   }
#ifdef HAVE_RQR
   menu_qr_icons_load(xmb->textures.list + XMB_TEXTURE_QR_FIRST);
#endif
   xmb_bind_tab_textures(xmb, menu_xmb_theme);

   xmb->allow_horizontal_animation = true;
   xmb->allow_dynamic_wallpaper    = true;

   xmb_context_reset_horizontal_list(xmb);
   xmb_bind_core_art(xmb, MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0));
   xmb_set_title(xmb);
   /* Must run after xmb_set_title(): xmb_path_dynamic_wallpaper()
    * reads xmb->title_name to build the wallpaper filename.  The
    * previous order invoked this with a stale title_name from the
    * prior stack position (or empty-string on cold boot, since
    * xmb_handle_t is calloc-initialized), so the wallpaper loaded
    * here could briefly be the wrong one until the next
    * xmb_populate_entries -> xmb_update_dynamic_wallpaper chain
    * corrected it.  xmb_populate_entries already uses the correct
    * set_title -> update_dynamic_wallpaper order. */
   xmb_update_dynamic_wallpaper(xmb, true);

   menu_screensaver_context_destroy(xmb->screensaver);

   /* Only reload thumbnails if:
    * > Thumbnails are enabled
    * > This is a playlist, a database list, a file list
    *   or the quick menu */
   if (     gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
         || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON))
   {
      if (     xmb->is_playlist
            || xmb->is_db_manager_list
            || xmb->is_explore_list
            || xmb->is_file_list
            || xmb->is_quick_menu)
         xmb_update_thumbnail_image(xmb);

      if (xmb->is_playlist)
      {
         /* Synchronous populate — clear any pending deferred flag so
          * xmb_render does not redundantly repeat this work once input
          * settles. */
         xmb->pending_dynamic_icons_repopulate = false;
         xmb_populate_dynamic_icons(xmb);
      }
   }

   if (xmb->show_fullscreen_thumbnails
         && (xmb->is_file_list
            || (xmb->is_playlist && menu_media_selected_in_history(menu_st)))
         && menu_media_open_selected_file(menu_st,
               &xmb->thumbnails.left, &xmb->thumbnails.right,
               xmb->fullscreen_thumbnail_label,
               sizeof(xmb->fullscreen_thumbnail_label)))
      xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;

   /* Have to reset this, otherwise savestate
    * thumbnail won't update after fullscreen toggle */
   gfx_thumbnail_reset(&xmb->thumbnails.savestate);
   xmb_update_savestate_thumbnail_image(xmb);
}


/* Back and Search are always present when the bar is visible.
 * Its bounds do not depend on the selected entry's extra actions. */
static bool xmb_action_bar_check_visible(const xmb_handle_t *xmb,
      bool controls_bar_known)
{
   retro_time_t now;
   if (xmb->main_editor.open || !xmb->action_bar_active || xmb->show_fullscreen_thumbnails
         || xmb->show_screensaver || (!controls_bar_known && !xmb_controls_bar(xmb)))
      return false;
   now = menu_driver_get_current_time();
   return now >= xmb->action_bar_last_activity
         && now - xmb->action_bar_last_activity < XMB_ACTION_BAR_TIMEOUT
         && !menu_input_dialog_get_display_kb()
         && !*MENU_STATE_TEXT(menu_state_get_ptr()->driver_data);
}

static bool xmb_action_bar_visible(const xmb_handle_t *xmb)
{
   return xmb_action_bar_check_visible(xmb, false);
}

static int xmb_action_bar_height(const xmb_handle_t *xmb, unsigned dims)
{
   return xmb_action_bar_visible(xmb)
         ? XMB_ACTION_BAR_HEIGHT(xmb->font_size, VIDEO_SCALE_H(dims)) : 0;
}

static int xmb_action_bar_top(const xmb_handle_t *xmb, unsigned dims)
{
   return (int)VIDEO_SCALE_H(dims) - xmb_action_bar_height(xmb, dims);
}

static void xmb_action_bar_layout(xmb_handle_t *xmb, unsigned dims,
      xmb_action_bar_t *bar)
{
   struct menu_state *menu_st;
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs;

   bar->count = 0;
   bar->height = 0;
   bar->y = VIDEO_SCALE_H(dims);
   bar->controller_hint = xmb->pointer.type == MENU_POINTER_DISABLED;
   if (!xmb_action_bar_visible(xmb))
      return;

   menu_st = menu_state_get_ptr();
   list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   cbs = list && menu_st->selection_ptr < list->size
         ? (menu_file_list_cbs_t*)list->list[menu_st->selection_ptr].actiondata : NULL;

   bar->actions[bar->count] = MENU_ACTION_CANCEL;
   bar->labels[bar->count++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK;
   bar->actions[bar->count] = MENU_ACTION_SEARCH;
   bar->labels[bar->count++] = MENU_ENUM_LABEL_VALUE_SEARCH;
   if (cbs && cbs->action_info && !config_get_ptr()->bools.menu_disable_info_button)
   {
      bar->actions[bar->count] = MENU_ACTION_INFO;
      bar->labels[bar->count++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_INFO;
   }
   if (cbs)
   {
      if (cbs->setting && cbs->action_start && !xmb->is_quick_menu
            && !xmb->is_state_slot
            && (cbs->setting->type == ST_BOOL || cbs->setting->type == ST_INT
               || cbs->setting->type == ST_UINT || cbs->setting->type == ST_FLOAT
               || cbs->setting->type == ST_SIZE
               || cbs->setting->type == ST_STRING_OPTIONS))
      {
         bar->actions[bar->count] = MENU_ACTION_START;
         bar->labels[bar->count++] = MENU_ENUM_LABEL_VALUE_RESET_TO_DEFAULT_CONFIG;
      }
      else if (xmb->is_playlist && xmb_playlist_options_row(list, menu_st->selection_ptr)
            && (list->list[menu_st->selection_ptr].type != FILE_TYPE_RPL_ENTRY || cbs->action_select))
      {
         bar->actions[bar->count] = MENU_ACTION_SELECT;
         bar->labels[bar->count++] = list->list[menu_st->selection_ptr].type == FILE_TYPE_RPL_ENTRY
               ? MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS : MSG_OZONE_CONFIRM_OPTIONS;
      }
   }
   bar->height = XMB_ACTION_BAR_HEIGHT(xmb->font_size, VIDEO_SCALE_H(dims));
   bar->y = VIDEO_SCALE_H(dims) - bar->height;
}

static void xmb_action_bar_update(xmb_handle_t *xmb, unsigned dims)
{
   bool visible = xmb_action_bar_check_visible(xmb, true);
   bool active = (xmb->pointer.flags
         & (MENU_INP_PTR_FLG_ACTIVE | MENU_INP_PTR_FLG_PRESSED)) != 0;
   bool intent = xmb_action_bar_pointer_intent(xmb, dims,
         VIDEO_POS_X(xmb->pointer.pos), VIDEO_POS_Y(xmb->pointer.pos));
   bool wake = intent && (active
         || (visible && xmb->pointer.type == MENU_POINTER_MOUSE));
   if (wake)
      xmb->controls_input = 2;
   if (xmb_controls_bar(xmb))
   {
      if (wake || (!xmb->action_bar_active
               && xmb->pointer.type == MENU_POINTER_DISABLED))
      {
         xmb->action_bar_last_activity = menu_driver_get_current_time();
         xmb->action_bar_active = true;
      }
   }
   else
   {
      xmb->action_bar_active = false;
      xmb->pointer_bar_action = MENU_ACTION_NOOP;
   }
}

static void xmb_draw_action_bar(xmb_handle_t *xmb,
      const video_frame_info_t *video_info, void *userdata,
      gfx_display_t *p_disp)
{
   unsigned i;
   xmb_action_bar_t bar;
   int left = 0;
   int width = VIDEO_SCALE_W(video_info->dims);
   float bg[16] = {0};
   float alpha;
   retro_time_t remaining;
   float backdrop = xmb_text_is_light(video_info->menu.font_color_red,
         video_info->menu.font_color_green, video_info->menu.font_color_blue) ? 0.0f : 1.0f;

   xmb_action_bar_layout(xmb, video_info->dims, &bar);
   if (!bar.count)
      return;
   remaining = XMB_ACTION_BAR_TIMEOUT - (menu_driver_get_current_time()
         - xmb->action_bar_last_activity);
   alpha = xmb->alpha * MIN(1.0f, MAX(0.0f, remaining / 500000.0f));
   for (i = 0; i < 16; i += 4)
      bg[i] = bg[i + 1] = bg[i + 2] = backdrop;
   gfx_display_blend_begin(p_disp->dispctx, userdata);
   gfx_display_set_alpha(bg, alpha * (xmb->use_ps3_layout ? 0.15f : 0.35f));
   gfx_display_draw_quad(p_disp, userdata, video_info->dims,
         0, bar.y, VIDEO_SCALE_PACK(width, bar.height), video_info->dims, bg, NULL);
   for (i = 0; i < bar.count; i++)
   {
      char text[NAME_MAX_LENGTH];
      const char *draw_text = text;
      gfx_animation_ctx_ticker_smooth_t ticker;
      unsigned offset = 0;
      int right = width * (i + 1) / bar.count;
      float scale = MAX(1.0f, xmb->font_size) < 12.0f
            ? 12.0f / MAX(1.0f, xmb->font_size) : 1.0f;
      bool hovered = !bar.controller_hint
            && VIDEO_POS_Y(xmb->pointer.pos) >= bar.y
            && VIDEO_POS_X(xmb->pointer.pos) >= left
            && VIDEO_POS_X(xmb->pointer.pos) < right;

      if (hovered)
      {
         float frame[16];
         unsigned j;
         for (j = 0; j < 16; j += 4)
         {
            frame[j] = video_info->menu.font_color_red / 255.0f;
            frame[j + 1] = video_info->menu.font_color_green / 255.0f;
            frame[j + 2] = video_info->menu.font_color_blue / 255.0f;
            frame[j + 3] = alpha * 0.75f;
         }
         gfx_display_draw_quad(p_disp, userdata, video_info->dims,
               left + 1, bar.y + 1, VIDEO_SCALE_PACK(right - left - 2, 1),
               video_info->dims, frame, NULL);
         gfx_display_draw_quad(p_disp, userdata, video_info->dims,
               left + 1, bar.y + bar.height - 2, VIDEO_SCALE_PACK(right - left - 2, 1),
               video_info->dims, frame, NULL);
         gfx_display_draw_quad(p_disp, userdata, video_info->dims,
               left + 1, bar.y + 1, VIDEO_SCALE_PACK(1, bar.height - 2),
               video_info->dims, frame, NULL);
         gfx_display_draw_quad(p_disp, userdata, video_info->dims,
               right - 2, bar.y + 1, VIDEO_SCALE_PACK(1, bar.height - 2),
               video_info->dims, frame, NULL);
      }
      memset(&ticker, 0, sizeof(ticker));
      ticker.idx = anim_get_ptr()->ticker_pixel_idx;
      ticker.font = xmb->font;
      ticker.font_scale = scale;
      ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
      ticker.spacer = NULL;
      ticker.x_offset = &offset;
      ticker.field_width = MAX(0, right - left - 12);
      ticker.selected = hovered || bar.controller_hint;
      ticker.src_str = msg_hash_to_str(bar.labels[i]);
      ticker.dst_str = text;
      ticker.dst_str_len = sizeof(text);
      gfx_animation_ticker_smooth_view(&ticker, &draw_text);
      xmb_draw_text(video_info->xmb_shadows_enable, xmb, video_info,
            draw_text, left + 6 + offset,
            bar.y + (bar.height + xmb->font_size * scale) / 2.0f,
            scale, alpha, TEXT_ALIGN_LEFT, video_info->dims, xmb->font);
      left = right;
   }
   gfx_display_blend_end(p_disp->dispctx, userdata);
}

static float xmb_options_hint_alpha(const xmb_handle_t *xmb,
      const menu_rows_t *list, size_t selection)
{
   retro_time_t now, elapsed;
   if (!xmb->use_ps3_layout || !xmb->is_playlist
         || xmb->context_active || xmb->show_fullscreen_thumbnails
         || xmb->show_screensaver || menu_media_view(&xmb->media)->statusbars_hidden
         || !xmb_playlist_options_row(list, selection)
         || xmb_controls_bar(xmb))
      return 0;
   now = menu_driver_get_current_time();
   if (menu_input_dialog_get_display_kb()
         || now < xmb->action_bar_last_activity)
      return 0;
   elapsed = now - xmb->action_bar_last_activity;
   if (elapsed >= XMB_ACTION_BAR_TIMEOUT)
      return 0;
   return MIN(1.0f, (XMB_ACTION_BAR_TIMEOUT - elapsed) / 500000.0f);
}

typedef struct
{
   menu_button_glyph_t glyph;
   float left, top, right, bottom;
} xmb_options_hint_mesh_t;

static unsigned xmb_options_hint_mesh_write(void *data,
      gfx_display_mesh_vertex_t *vertices)
{
   xmb_options_hint_mesh_t *hint = (xmb_options_hint_mesh_t*)data;
   gfx_display_mesh_vertex_t v;
   /* Preserve the original interpolation rounding at the far edges. */
   float left = hint->left * 2 / hint->glyph.width - 1;
   float right = (hint->left + (hint->right - hint->left))
         * 2 / hint->glyph.width - 1;
   float top = 1 - hint->top * 2 / hint->glyph.height;
   float bottom = 1 - (hint->top + (hint->bottom - hint->top))
         * 2 / hint->glyph.height;

   v.z = 0;
   v.u = v.v = 0;
   v.rgba[0] = v.rgba[1] = v.rgba[2] = xmb_text_is_light(hint->glyph.rgba[0],
         hint->glyph.rgba[1], hint->glyph.rgba[2]) ? 0 : 255;
   v.rgba[3] = hint->glyph.rgba[3] * 0.45f;
   v.x = left;
   v.y = top;
   vertices[0] = v;
   v.y = bottom;
   vertices[1] = v;
   v.x = right;
   v.y = top;
   vertices[2] = v;
   vertices[3] = v;
   v.x = left;
   v.y = bottom;
   vertices[4] = v;
   v.x = right;
   vertices[5] = v;

   if (!hint->glyph.strokes)
      return 6;
   return 6 + menu_button_glyph_write(&hint->glyph, vertices + 6);
}

XMB_NOINLINE static void xmb_draw_options_hint(xmb_handle_t *xmb,
      const video_frame_info_t *video, void *userdata, gfx_display_t *display,
      const menu_rows_t *list, size_t selection)
{
   float alpha = xmb_options_hint_alpha(xmb, list, selection);
   const char *label;
   float scale = 0.75f;
   const char *button;
   enum menu_button_symbol symbol;
   float width, right, baseline, padding, span, total;
   float limit = VIDEO_SCALE_W(video->dims) * 0.4f;
   xmb_options_hint_mesh_t hint;
   uintptr_t texture;
   if (alpha <= 0 || !xmb->font || !VIDEO_SCALE_W(video->dims)
         || !VIDEO_SCALE_H(video->dims) || video->menu.msgbox
         || *MENU_STATE_TEXT(menu_state_get_ptr()->driver_data))
      return;
   label = msg_hash_to_str(MSG_OZONE_CONFIRM_OPTIONS);
   button = menu_button_label(MENU_ACTION_SEARCH);
   symbol = menu_button_uses_keyboard(menu_state_get_ptr())
         ? menu_key_symbol_id(button) : menu_button_symbol_id(button);
   hint.glyph.size = MAX(8.0f, xmb->font_size * scale * 0.72f);
   span = symbol != MENU_SYMBOL_NONE ? hint.glyph.size : string_is_empty(button) ? 0
         : font_driver_get_message_width(xmb->font, button, strlen(button), scale);
   width = font_driver_get_message_width(xmb->font, label, strlen(label), scale);
   right = VIDEO_SCALE_W(video->dims) - MAX(12.0f, xmb->margins_title_left);
   total = width + span + hint.glyph.size * 0.5f;
   /* Keep a longer profile name with its translated action when both
    * fit one size smaller. The strings stay in their owners' storage. */
   if (span > 0 && total > limit && total * 0.75f <= limit
         && hint.glyph.size * limit >= 8.0f * total)
   {
      float fit = limit / total;
      scale *= fit;
      width *= fit;
      span *= fit;
      hint.glyph.size *= fit;
   }
   else if (span <= 0 || total > limit)
   {
      span = 0;
      button = NULL;
      symbol = MENU_SYMBOL_NONE;
   }
   if (width <= 0 || width > limit)
      return;
   baseline = VIDEO_SCALE_H(video->dims)
         - MAX(xmb->font_size * 2.2f, xmb->margins_title_bottom + xmb->font_size);
   hint.glyph.width = VIDEO_SCALE_W(video->dims);
   hint.glyph.height = VIDEO_SCALE_H(video->dims);
   hint.glyph.x = right - width - (span ? span + hint.glyph.size * 0.5f : 0);
   hint.glyph.y = baseline - hint.glyph.size * 0.5f
         - (xmb->font->metrics.ascender > 0
            ? (xmb->font->metrics.ascender - xmb->font->metrics.descender) * scale * 0.5f
            : xmb->font_size * scale * 0.35f);
   padding = MAX(2.0f, xmb->font_size * 0.18f);
   hint.left = MAX(0.0f, hint.glyph.x - padding);
   hint.top = MAX(0.0f, hint.glyph.y - padding);
   hint.right = MIN(hint.glyph.width, right + padding);
   hint.bottom = MIN(hint.glyph.height, baseline + xmb->font_size * 0.2f + padding);
   hint.glyph.rgba[0] = video->menu.font_color_red;
   hint.glyph.rgba[1] = video->menu.font_color_green;
   hint.glyph.rgba[2] = video->menu.font_color_blue;
   hint.glyph.rgba[3] = 255 * MIN(xmb->alpha, alpha);
   texture = symbol != MENU_SYMBOL_NONE && display && display->dispctx
         && display->dispctx->draw ? menu_button_texture(symbol, hint.glyph.size) : 0;
   if (texture || menu_button_quads_only(display))
   {
      float color[16];
      float shade = xmb_text_is_light(hint.glyph.rgba[0],
            hint.glyph.rgba[1], hint.glyph.rgba[2]) ? 0.0f : 1.0f;
      unsigned i;
      for (i = 0; i < 16; i += 4)
      {
         color[i] = color[i + 1] = color[i + 2] = shade;
         color[i + 3] = hint.glyph.rgba[3] * (0.45f / 255.0f);
      }
      gfx_display_draw_quad(display, userdata, video->dims, (int)hint.left,
            (int)hint.top, VIDEO_SCALE_PACK((int)hint.right - (int)hint.left,
            (int)hint.bottom - (int)hint.top), video->dims, color, NULL);
      /* The backdrop quad handles its own blending. */
      if (symbol != MENU_SYMBOL_NONE)
      {
         hint.glyph.id = (uint8_t)symbol;
         gfx_display_blend_begin(display->dispctx, userdata);
         menu_button_glyph_quads(&hint.glyph, display, userdata, video->dims, texture);
         gfx_display_blend_end(display->dispctx, userdata);
      }
   }
   else
   {
      gfx_display_mesh_stream_t stream;
      gfx_display_mesh_draw_t draw = {0};
      /* Only a visible mesh symbol needs stroke geometry. Text
       * legends still submit the six backdrop vertices. */
      if (symbol != MENU_SYMBOL_NONE)
         menu_button_glyph_set_id(&hint.glyph, symbol);
      else
         hint.glyph.strokes = 0;
      stream.write = xmb_options_hint_mesh_write;
      stream.user = &hint;
      stream.vertex_count = 6 + hint.glyph.strokes * MENU_BUTTON_STROKE_VERTICES;
      draw.program = GFX_MESH_PROGRAM_COLORED;
      gfx_display_blend_begin(display->dispctx, userdata);
      gfx_display_mesh_stream_draw(display, userdata, video->dims, &stream, &draw);
      gfx_display_blend_end(display->dispctx, userdata);
   }
   if (button && symbol == MENU_SYMBOL_NONE)
      xmb_draw_text(video->xmb_shadows_enable, xmb, video, button,
            hint.glyph.x, baseline, scale, alpha, TEXT_ALIGN_LEFT, video->dims, xmb->font);
   xmb_draw_text(video->xmb_shadows_enable, xmb, video, label,
         right, baseline, scale, alpha, TEXT_ALIGN_RIGHT, video->dims, xmb->font);
}

static void xmb_main_update(xmb_handle_t *xmb, struct menu_state *menu,
      settings_t *settings, menu_rows_t *rows)
{
   menu_main_editor_t *e = &xmb->main_editor;
   menu_rows_t *stack = MENU_LIST_GET(menu->entries.list, 0);
   bool root = !xmb->categories_selection_ptr && stack && stack->size == 1
         && !menu_entries_search_get_terms() && !menu_settings_search_active()
         && string_is_equal(stack->list[0].label, MENU_ENUM_LABEL_MAIN_MENU_STR);
   bool marked = root && menu_main_row(rows, MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN) >= 0;
   bool active = root && !settings->bools.kiosk_mode_enable;
   bool layout = false;
   if (!active || !marked)
      e->open = false;
   if (marked && (!active || e->refresh))
   {
      menu_displaylist_info_t info;
      menu_displaylist_info_init(&info);
      info.list = rows;
      info.enum_idx = MENU_ENUM_LABEL_MAIN_MENU;
      info.type_default = FILE_TYPE_PLAIN;
      menu_displaylist_ctl(DISPLAYLIST_MAIN_MENU, &info, settings);
      menu_displaylist_info_free(&info);
      marked = false;
      layout = true;
   }
   if (active && !marked && rows->size && menu_entries_append_action(rows,
            MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN, "xmb_edit_main", MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN))
   {
      e->xmb = true;
      e->at = e->last = 0;
      menu_main_read(e->history, settings, true);
      menu_main_arrange(e, rows);
      menu_main_index(e);
      if (e->refresh)
         menu->selection_ptr = menu_main_row(rows, MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN);
      marked = layout = true;
   }
   e->refresh = false;
   xmb->main_layout = active && marked;
   if (xmb->main_layout && memcmp(xmb->main_scale, e->history[e->at].scale,
            sizeof(xmb->main_scale)))
   {
      layout = true;
      memcpy(xmb->main_scale, e->history[e->at].scale, sizeof(xmb->main_scale));
   }
   if (layout && rows->size)
   {
      if (menu->selection_ptr >= rows->size)
         menu->selection_ptr = 0;
      menu_entries_build_scroll_indices(menu, rows);
      xmb_list_open_new(xmb, false, false, rows, 0, menu->selection_ptr);
   }
}

static void xmb_render(void *data,
      unsigned dims, bool is_idle)
{
   int startup_token = menu_driver_media_startup_token();
   size_t i;
   /* c.f. https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323
    * On some platforms (e.g. 32-bit x86 without SSE),
    * gcc can produce inconsistent floating point results
    * depending upon optimisation level. This can break
    * floating point variable comparisons. A workaround is
    * to declare the affected variable as 'volatile', which
    * disables optimisations and removes excess precision
    * (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323#c87) */
   volatile float scale_factor;
   bool use_ps3_layout;
   xmb_handle_t *xmb              = (xmb_handle_t*)data;
   settings_t *settings           = config_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_input_t *menu_input       = &menu_st->input_state;
   menu_list_t *menu_list         = menu_st->entries.list;
   menu_rows_t *selection_buf     = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t end                     = selection_buf->size;
   gfx_display_t *p_disp          = disp_get_ptr();
   gfx_animation_t *p_anim        = anim_get_ptr();
   size_t selection               = menu_st->selection_ptr;
   playlist_t *playlist           = playlist_get_cached();
   unsigned first                 = 0;
   unsigned last                  = (unsigned)end;

   if (!xmb)
      return;

   if (menu_tiles_update(&xmb->media, dims, xmb->show_fullscreen_thumbnails, xmb->show_screensaver,
            &xmb->thumbnails.left, &xmb->thumbnails.right))
      return;
   menu_media_controls_settings_iterate(&xmb->media);
   xmb_main_update(xmb, menu_st, settings, selection_buf);
   selection = menu_st->selection_ptr;
   end = selection_buf->size;
   last = (unsigned)end;

   if (startup_token && xmb->thumbnails.pending == XMB_PENDING_THUMBNAIL_NONE
         && (xmb->thumbnails.left.status == GFX_THUMBNAIL_STATUS_MISSING
            || xmb->thumbnails.right.status == GFX_THUMBNAIL_STATUS_MISSING)
         && xmb->thumbnails.left.status != GFX_THUMBNAIL_STATUS_PENDING
         && xmb->thumbnails.right.status != GFX_THUMBNAIL_STATUS_PENDING
         && xmb->thumbnails.left.status != GFX_THUMBNAIL_STATUS_AVAILABLE
         && xmb->thumbnails.right.status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      menu_driver_media_startup_ready(startup_token);

   if (xmb->thumbnails.left.http_movie && !xmb->show_fullscreen_thumbnails
         && !menu_media_controls_settings_active(&xmb->media))
   {
      if (menu_driver_http_movie_selected(&xmb->thumbnails.left)
            && (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
               || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
      {
         xmb->fullscreen_thumbnails_available = true;
      }
      else
      {
         gfx_thumbnail_reset(&xmb->thumbnails.left);
         xmb->fullscreen_thumbnails_available = false;
      }
   }

   if (!menu_media_controls_settings_active(&xmb->media)
         && xmb->is_file_list && !xmb->show_fullscreen_thumbnails
         && !gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         && !gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
         && (xmb->thumbnails.left.anim_player || xmb->thumbnails.right.anim_player))
   {
      gfx_thumbnail_reset(&xmb->thumbnails.left);
      gfx_thumbnail_reset(&xmb->thumbnails.right);
   }

   /* Retire the old picture on the main thread once the replacement
    * has finished fading in or the request has failed. */
   if (xmb->thumbnails.previous_picture.texture)
   {
      const gfx_thumbnail_t *left  = &xmb->thumbnails.left;
      const gfx_thumbnail_t *right = &xmb->thumbnails.right;
      if ((right->status == GFX_THUMBNAIL_STATUS_AVAILABLE && right->alpha >= 0.9999f)
            || (left->status == GFX_THUMBNAIL_STATUS_AVAILABLE && left->alpha >= 0.9999f)
            || (left->status != GFX_THUMBNAIL_STATUS_PENDING
               && right->status != GFX_THUMBNAIL_STATUS_PENDING
               && (left->status == GFX_THUMBNAIL_STATUS_MISSING
                  || right->status == GFX_THUMBNAIL_STATUS_MISSING)))
         gfx_thumbnail_reset(&xmb->thumbnails.previous_picture);
   }

   /* Advance animated thumbnails (animated WebP) once per frame on the
    * main thread. No-op for still images. */
   gfx_thumbnail_animate_group(&xmb->thumbnails.right,
         &xmb->thumbnails.left, &xmb->thumbnails.icon,
         menu_driver_get_current_time());

   /* Fire deferred dynamic-icon repopulate once input has settled.
    * Set by xmb_populate_entries when it wanted to run the work but
    * the user was mid-mash (menu_st->scroll.acceleration > 0) — the
    * intermediate tabs blown through during held-repeat don't get
    * the populate, only whichever tab the user actually stops on.
    * Re-checks is_playlist and menu_icon_thumbnails at fire time:
    * the list that was pushed when the flag was set may no longer
    * be the list being looked at now, and the gate uses the
    * *current* state. If the final list is not a playlist, the
    * pending-icons unload branch from populate_entries runs here
    * instead. */
   if (      xmb->pending_dynamic_icons_repopulate
         && (menu_st->scroll.acceleration == 0))
   {
      xmb->pending_dynamic_icons_repopulate = false;

      if (xmb->is_playlist)
      {
         if (settings->uints.menu_icon_thumbnails)
            xmb_populate_dynamic_icons(xmb);
      }
      else if (xmb->thumbnails.pending_icons != XMB_PENDING_THUMBNAIL_NONE)
         xmb_unload_icon_thumbnail_textures(xmb);
   }

   /* Retry current-menu-icon resolution if a previous xmb_set_title()
    * (typically the one invoked from xmb_context_reset_internal() after
    * a fullscreen toggle) could not resolve the icon because an
    * async-loaded sidebar or db-node icon handle was still 0.
    * xmb_set_title() clears the deadline on success and lets it
    * lapse via xmb_icon_retry_next() otherwise, so the loop
    * terminates either way. */
   if (xmb->current_menu_icon_retry_until && !xmb->context_active)
      xmb_set_title(xmb);

   use_ps3_layout                 = xmb_use_ps3_layout(settings->uints.menu_xmb_layout, dims);
   scale_factor                   = xmb_get_scale_factor(settings->floats.menu_scale_factor,
         use_ps3_layout, VIDEO_SCALE_W(dims));
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   if (xmb->last_scale_factor > 0.0f && win32_message_modal_active())
   {
      scale_factor = xmb->last_scale_factor;
      use_ps3_layout = xmb->last_use_ps3_layout;
   }
#endif


   if (     (use_ps3_layout                       != xmb->last_use_ps3_layout)
         || (xmb->margins_title                   != xmb->last_margins_title)
         || (xmb->margins_title_horizontal_offset != xmb->last_margins_title_horizontal_offset)
         || (scale_factor                         != xmb->last_scale_factor)
         || !string_is_equal(xmb->last_font_path,
               settings->paths.path_menu_xmb_font))
   {
      /* Applied here and now, in full. The next frame drawn is the
       * first one at the new scale, so moving the setting moves the
       * menu: geometry and fonts change together and there is no
       * window in which they disagree.
       *
       * Deferring this was what made the two disagree, and the frame
       * skip that hid the disagreement was the flash. The GPU hazard
       * that motivated the deferral is narrower than the rebuild:
       * only releasing the superseded font handles has to wait, and
       * xmb_rebuild_fonts() handles that by building the replacements
       * first and retiring the old ones. */
      xmb->use_ps3_layout                       = use_ps3_layout;
      xmb->last_use_ps3_layout                  = use_ps3_layout;
      xmb->last_scale_factor                    = scale_factor;
      xmb->last_margins_title                   = xmb->margins_title;
      xmb->last_margins_title_horizontal_offset = xmb->margins_title_horizontal_offset;

      xmb_set_layout(xmb, video_driver_is_threaded());
   }

   /* This must be set every frame when using a pointer,
    * otherwise touchscreen input breaks when changing
    * orientation */
   p_disp->framebuf_dims       = dims;

   /* Read pointer state */
   menu_input_get_pointer_state(&xmb->pointer);
   if (xmb->main_editor.open)
   {
      menu_main_pointer(&xmb->main_editor, &xmb->pointer);
      return;
   }
   xmb_action_bar_update(xmb, dims);
   xmb->media.settings_user = xmb;
   xmb->media.settings_hide = xmb_media_settings_hide;
   xmb->media.settings_show = xmb_media_settings_show;
   menu_media_controls_thumbnail(&xmb->media, &xmb->thumbnails.left,
         &xmb->thumbnails.right,
         xmb->show_fullscreen_thumbnails && !xmb->show_screensaver
            && !menu_input_dialog_get_display_kb(),
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims),
         &xmb->pointer, menu_driver_get_current_time());

   /* Direction locking for horizontal category dragging */
   if (xmb->pointer.type != MENU_POINTER_DISABLED && !xmb->context_active
         && !menu_grid_captures_pointer() && !xmb->media.controls.target.user)
   {
      if (     xmb->pointer.flags & MENU_INP_PTR_FLG_PRESSED
            && !*menu_st->driver_data->menu_state_msg)
      {
         if (xmb->drag_mode == XMB_DRAG_DETECTING)
         {
            /* Wait for movement threshold before locking direction */
            float dx        = fabs((float)VIDEO_POS_X(xmb->pointer.pos) - xmb->drag_start_x);
            float dy        = fabs((float)VIDEO_POS_Y(xmb->pointer.pos) - xmb->drag_start_y);
            float threshold = 10.0f;

            if (dx > threshold || dy > threshold)
            {
               /* Lock to dominant direction */
               if (dx > dy)
                  xmb->drag_mode = XMB_DRAG_HORIZONTAL;
               else
                  xmb->drag_mode = XMB_DRAG_VERTICAL;
            }
         }

         if (xmb->drag_mode == XMB_DRAG_HORIZONTAL)
         {
            /* Only allow horizontal category switching at the top level (depth == 1)
             * When in submenus (depth > 1), horizontal drag is disabled */
            if (xmb->depth == 1 && xmb->show_horizontal_list)
            {
               /* Apply horizontal drag to categories */
               size_t list_size = xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL) + xmb->system_tab_end + 1;
               float current_dx = (float)VIDEO_POS_X(xmb->pointer.pos) - xmb->drag_start_x;
               float min_x      = -xmb->icon_spacing_horizontal * (float)(list_size > 0 ? list_size - 1 : 0);
               float max_x      = 0.0f;

               xmb->categories_x_pos = xmb->categories_drag_start_pos + current_dx;

               /* Bounds checking */
               if (xmb->categories_x_pos > max_x)
                  xmb->categories_x_pos = max_x;
               if (xmb->categories_x_pos < min_x)
                  xmb->categories_x_pos = min_x;

               /* Update selection and switch categories during drag */
               {
                  float normalized = -xmb->categories_x_pos / xmb->icon_spacing_horizontal;
                  size_t nearest   = (size_t)(normalized + 0.5f);

                  /* Clamp to valid range */
                  if (nearest >= list_size)
                     nearest = list_size > 0 ? list_size - 1 : 0;

                  /* If category changed, do full switch */
                  if (nearest != xmb->categories_selection_ptr)
                  {
                     menu_list_t *menu_list     = menu_st->entries.list;
                     menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);

                     /* Determine direction */
                     enum menu_action action = (nearest > xmb->categories_selection_ptr)
                                              ? MENU_ACTION_RIGHT
                                              : MENU_ACTION_LEFT;

                     /* Call list_cache to update state (increments/decrements by 1) */
                     if (menu_st->driver_ctx && menu_st->driver_ctx->list_cache)
                        menu_st->driver_ctx->list_cache(menu_st->userdata, MENU_LIST_HORIZONTAL, action);

                     /* Repopulate vertical list with new category content */
                     menu_driver_deferred_push_content_list(selection_buf);

                     /* Visual update without animation during drag */
                     xmb_list_switch_horizontal_list(xmb, false, 0);
                  }
               }
            }
         }
         else if (xmb->drag_mode == XMB_DRAG_VERTICAL)
         {
            /* Apply vertical drag to list selection */
            menu_list_t *menu_list     = menu_st->entries.list;
            size_t list_size           = MENU_LIST_GET_SELECTION(menu_list, 0)->size;

            /* Calculate how many items to move based on drag distance */
            float dy          = (float)VIDEO_POS_Y(xmb->pointer.pos) - xmb->drag_start_y;
            float item_height = xmb->icon_spacing_vertical * xmb_row_scale(xmb);

            /* Convert drag distance to item steps with threshold */
            int steps = (int)((dy + (dy > 0 ? item_height * 0.5f : -item_height * 0.5f)) / item_height);

            /* Calculate new selection (negative because dragging down = scroll up) */
            int new_selection = (int)xmb->drag_start_selection - steps;

            /* Clamp to valid range */
            if (new_selection < 0)
               new_selection = 0;
            if (new_selection >= (int)list_size)
               new_selection = list_size > 0 ? (int)list_size - 1 : 0;

            /* Update selection if changed */
            if ((size_t)new_selection != menu_st->selection_ptr)
            {
               menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
               uintptr_t tag              = (uintptr_t)selection_buf;

               menu_st->selection_ptr = (size_t)new_selection;

               /* Kill existing animations to prevent stacking during continuous drag */
               gfx_animation_kill_by_tag(&tag);

               /* Enable animations for smooth scrolling */
               xmb_navigation_set(xmb, true);
            }
         }
      }
   }

   /* If menu screensaver is active, update
    * screensaver and return */
   if (xmb->show_screensaver)
   {
      menu_screensaver_iterate(
            xmb->screensaver,
            p_disp, p_anim,
            (enum menu_screensaver_effect)settings->uints.menu_screensaver_animation,
            settings->floats.menu_screensaver_animation_speed,
            XMB_SCREENSAVER_TINT,
            dims);
      GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
      return;
   }

   if (xmb->context_active)
   {
      if (!menu_grid_captures_pointer() && !xmb->media.controls.target.user
            && !menu_input_dialog_get_display_kb()
            && !*menu_st->driver_data->menu_state_msg)
      {
         int bar_y = xmb_action_bar_top(xmb, dims);
         xmb_context_hover(xmb, dims, end, bar_y, menu_input, &menu_st->selection_ptr);
      }
      else
         xmb->context_pointer_pos = UINT32_MAX;
   }

   if (xmb->pointer.type != MENU_POINTER_DISABLED && !xmb->context_active
         && !menu_grid_captures_pointer() && !xmb->media.controls.target.user)
   {
      int bar_y;
      size_t selection     = menu_st->selection_ptr;
      int16_t margin_top   = (int16_t)xmb->margins_screen_top;
      int16_t margin_left  = (int16_t)xmb->margins_screen_left;
      int16_t margin_right = (int16_t)((float)VIDEO_SCALE_W(dims) - xmb->margins_screen_left);
      int16_t pointer_x    = VIDEO_POS_X(xmb->pointer.pos);
      int16_t pointer_y    = VIDEO_POS_Y(xmb->pointer.pos);

      /* When determining current pointer selection, we
       * only track pointer movements between the left
       * and right screen margins */
      bar_y = xmb_action_bar_top(xmb, dims);
      if (     pointer_y < bar_y
            && (pointer_x > margin_left)
            && (pointer_x < margin_right))
      {
         unsigned first    = 0;
         unsigned last     = (unsigned)end;

         if (VIDEO_SCALE_H(dims))
            xmb_calculate_visible_range(xmb, VIDEO_SCALE_H(dims),
                  end, (unsigned)selection, &first, &last);

         for (i = (size_t)first; i <= (size_t)last; i++)
         {
            if (xmb_row_contains_y(xmb, i, selection, pointer_y))
            {
               menu_input->ptr = (unsigned)i;
               break;
            }
         }
      }

      /* Areas beyond the top/right margins are used
       * as a sort of virtual dpad:
       * - Above top margin: navigate left/right
       * - Beyond right margin: navigate up/down
       * Skip during drag operations to avoid fighting with drag scrolling */
      if (     pointer_y < bar_y
            && (xmb->drag_mode == XMB_DRAG_NONE)
            && ((pointer_y < margin_top)
            || (pointer_x > margin_right)))
      {
         struct menu_row_view *entry = &xmb->render_entry;
         bool get_entry = false;

         switch (xmb->pointer.press_direction)
         {
            case MENU_INPUT_PRESS_DIRECTION_UP:
               if (pointer_x > margin_right)
                  get_entry = true;
               break;
            case MENU_INPUT_PRESS_DIRECTION_DOWN:
               /* Note: Direction is inverted, since 'down' should
                * move list downwards */
               if (pointer_x > margin_right)
                  get_entry = true;
               break;
            case MENU_INPUT_PRESS_DIRECTION_LEFT:
               /* Navigate left
                * Note: At the top level, navigating left
                * means switching to the 'next' horizontal list,
                * which is actually a movement to the *right* */
               if (pointer_y < margin_top)
                  get_entry = true;
               break;
            case MENU_INPUT_PRESS_DIRECTION_RIGHT:
               /* Navigate right
                * Note: At the top level, navigating right
                * means switching to the 'previous' horizontal list,
                * which is actually a movement to the *left* */
               if (pointer_y < margin_top)
                  get_entry = true;
               break;
            case MENU_INPUT_PRESS_DIRECTION_NONE:
            default:
               break;
         }

         if (get_entry)
         {
            MENU_ENTRY_INITIALIZE((*entry));
            menu_entry_get(entry, 0, selection, NULL, true);
         }

         switch (xmb->pointer.press_direction)
         {
            case MENU_INPUT_PRESS_DIRECTION_UP:
               /* Note: Direction is inverted, since 'up' should
                * move list upwards */
               if (pointer_x > margin_right)
                  xmb_pointer_entry_action(xmb, entry, selection, MENU_ACTION_DOWN);
               break;
            case MENU_INPUT_PRESS_DIRECTION_DOWN:
               /* Note: Direction is inverted, since 'down' should
                * move list downwards */
               if (pointer_x > margin_right)
                  xmb_pointer_entry_action(xmb, entry, selection, MENU_ACTION_UP);
               break;
            case MENU_INPUT_PRESS_DIRECTION_LEFT:
               /* Navigate left
                * Note: At the top level, navigating left
                * means switching to the 'next' horizontal list,
                * which is actually a movement to the *right* */
               if (pointer_y < margin_top)
                  xmb_pointer_entry_action(xmb,
                        entry, selection,
                          (xmb->depth == 1)
                        ? MENU_ACTION_RIGHT
                        : MENU_ACTION_LEFT);
               break;
            case MENU_INPUT_PRESS_DIRECTION_RIGHT:
               /* Navigate right
                * Note: At the top level, navigating right
                * means switching to the 'previous' horizontal list,
                * which is actually a movement to the *left* */
               if (pointer_y < margin_top)
                  xmb_pointer_entry_action(xmb,
                        entry, selection,
                          (xmb->depth == 1)
                        ? MENU_ACTION_LEFT
                        : MENU_ACTION_RIGHT);
               break;
            default:
               /* Do nothing */
               break;
         }
      }
   }

   /* Handle any pending icon thumbnail load requests */
   if (xmb->thumbnails.pending_icons != XMB_PENDING_THUMBNAIL_NONE)
   {
      if (end && VIDEO_SCALE_H(dims))
         xmb_calculate_visible_range(xmb, VIDEO_SCALE_H(dims), end, (unsigned)selection, &first, &last);

      xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_NONE;
      for (i = first; i < end && i <= last; i++)
      {
         const struct menu_row *row = &selection_buf->list[i];
         xmb_node_t *node = (xmb_node_t*)row->userdata;
         gfx_thumbnail_t *icon;
         if (!node || !(icon = xmb_node_icons_get(node)))
            continue;
         xmb_request_icon(xmb, row, playlist, i, icon, p_anim->delta_time, settings);
         if (icon->status == GFX_THUMBNAIL_STATUS_UNKNOWN)
            xmb->thumbnails.pending_icons = XMB_PENDING_THUMBNAIL_ICONS;
      }
   }
   else if (xmb->thumbnails.icon.status == GFX_THUMBNAIL_STATUS_UNKNOWN
         && xmb->thumbnails.pending == XMB_PENDING_THUMBNAIL_NONE
         && selection < end && selection_buf->list[selection].userdata)
   {
      const struct menu_row *row = &selection_buf->list[selection];
      const xmb_node_t *node = (const xmb_node_t*)row->userdata;
      if (node->thumbnail_icon)
         xmb_request_icon(xmb, row, playlist, selection,
               &xmb->thumbnails.icon, p_anim->delta_time, settings);
      else
         gfx_thumbnail_request_stream(NULL, p_anim, GFX_THUMBNAIL_ICON,
               playlist, selection, &xmb->thumbnails.icon, 0, false);
      if (xmb->thumbnails.icon.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
         xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_ICONS;
   }

   /* Handle any pending thumbnail load requests */
   if (xmb->thumbnails.pending != XMB_PENDING_THUMBNAIL_NONE)
   {
      size_t selection                         = menu_st->selection_ptr;
      playlist_t *playlist                     = playlist_get_cached();
      unsigned gfx_thumbnail_upscale_threshold = settings->uints.gfx_thumbnail_upscale_threshold;
      bool network_on_demand_thumbnails        = settings->bools.network_on_demand_thumbnails;

      /* Explore list needs cached selection index */
      if (xmb->is_explore_list)
         selection = menu_st->thumbnail_path_data ? menu_st->thumbnail_path_data->playlist_index : 0;

      switch (xmb->thumbnails.pending)
      {
         case XMB_PENDING_THUMBNAIL_BOTH:
            gfx_thumbnail_request_streams(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  playlist, selection,
                  &xmb->thumbnails.right,
                  &xmb->thumbnails.left,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (     xmb->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN
                  && xmb->thumbnails.left.status  != GFX_THUMBNAIL_STATUS_UNKNOWN)
               xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
            break;
         case XMB_PENDING_THUMBNAIL_RIGHT:
            gfx_thumbnail_request_stream(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  GFX_THUMBNAIL_RIGHT,
                  playlist, selection,
                  &xmb->thumbnails.right,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (xmb->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
               xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
            break;
         case XMB_PENDING_THUMBNAIL_LEFT:
            gfx_thumbnail_request_stream(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  GFX_THUMBNAIL_LEFT,
                  playlist, selection,
                  &xmb->thumbnails.left,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (xmb->thumbnails.left.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
               xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
            break;
         case XMB_PENDING_THUMBNAIL_ICONS:
            gfx_thumbnail_request_stream(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  GFX_THUMBNAIL_ICON,
                  playlist, selection,
                  &xmb->thumbnails.icon,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (xmb->thumbnails.icon.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
               xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
            break;
         default:
            break;
      }

      if (xmb->thumbnails.left.status  != GFX_THUMBNAIL_STATUS_UNKNOWN)
         xmb->thumbnails_left_status_prev  = xmb->thumbnails.left.status;
      if (xmb->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
         xmb->thumbnails_right_status_prev = xmb->thumbnails.right.status;
   }

   i = menu_st->entries.begin;

   if (i >= end)
      menu_st->entries.begin = 0;

   GFX_ANIMATION_CLEAR_ACTIVE(p_anim);

   /* The frame's thumbnail requests go out together */
   gfx_thumbnail_flush_requests();
}

static gfx_display_mesh_t *xmb_create_ribbon(void);

/* The two ribbon effects share one immutable grid. Other backgrounds
 * only need the display's fullscreen quad. */
static INLINE const gfx_display_mesh_t *xmb_background_mesh(xmb_handle_t *xmb,
      unsigned pipeline, float ribbon_opacity)
{
   if (pipeline == XMB_SHADER_PIPELINE_RIBBON && ribbon_opacity <= 0.0f)
      return NULL;
   if (pipeline != XMB_SHADER_PIPELINE_RIBBON
         && pipeline != XMB_SHADER_PIPELINE_SIMPLE_RIBBON)
      return gfx_display_mesh_fullscreen();
   if (!xmb->ribbon_mesh_attempted)
   {
      xmb->ribbon_mesh_attempted = true;
      xmb->ribbon_mesh = xmb_create_ribbon();
   }
   return xmb->ribbon_mesh;
}

XMB_NOINLINE static void xmb_draw_bg(
      void *userdata,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      xmb_handle_t *xmb,
      retro_time_t frame_time,
      unsigned video_dims,
      unsigned menu_shader_pipeline,
      unsigned xmb_color_theme,
      float menu_wallpaper_opacity,
      float ribbon_opacity,
      bool libretro_running,
      bool bloom,
      bool particles,
      float alpha,
      uintptr_t texture_id,
      bool has_wallpaper,
      float *coord_black,
      float *coord_white)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;

   draw.pos                  = VIDEO_POS_PACK(0, 0);
   draw.texture              = texture_id;
   draw.dims                 = video_dims;
   draw.color                = &coord_black[0];
   draw.vertex               = NULL;
   draw.tex_coord            = NULL;
   draw.vertex_count         = 4;
   draw.pipeline_id          = 0;
   draw.effect               = NULL;

   if (!video_width || !video_height)
      return;

   gfx_display_blend_begin(dispctx, userdata);

   /* Draw background wallpaper */
   if (     draw.texture
         && (xmb_color_theme == XMB_THEME_WALLPAPER || has_wallpaper))
   {
      draw.color = &coord_white[0];

      gfx_display_set_alpha(draw.color, coord_white[3]);
      gfx_display_draw_bg(p_disp, &draw, &coords, userdata, true, menu_wallpaper_opacity);

      gfx_display_draw(dispctx, &draw, userdata,
            video_dims);
   }
   /* Draw empty color theme gradient */
   else
   {
      draw.color   = xmb_gradient_ident(xmb_color_theme);
      draw.texture = 0;

      gfx_display_set_alpha(draw.color, coord_white[3]);
      gfx_display_draw_bg(p_disp, &draw, &coords, userdata, true, alpha);

      gfx_display_draw(dispctx, &draw, userdata,
            video_dims);
   }

#ifdef HAVE_SHADERPIPELINE
   /* Draw pipeline */
   if (dispctx->effect_install && menu_shader_pipeline > XMB_SHADER_PIPELINE_WALLPAPER)
   {
      gfx_display_mesh_draw_t md;
      const gfx_display_mesh_t *mesh = xmb_background_mesh(xmb,
            menu_shader_pipeline, ribbon_opacity);
      float effect_alpha = draw.color[3];

      md.vertex_count = 0;
      md.program      = GFX_MESH_PROGRAM_EFFECT;
      md.effect       = NULL;
      md.time         = frame_time;
      switch (menu_shader_pipeline)
      {
         case XMB_SHADER_PIPELINE_RIBBON:
            md.effect  = xmb->effects[XMB_EFFECT_RIBBON];
            /* The dust follows the sheet in the mesh */
            if (!particles)
               md.vertex_count = XMB_RIBBON_VERTICES;
            break;
         case XMB_SHADER_PIPELINE_SIMPLE_RIBBON:
            /* The sheet alone: the grid comes before the dust */
            md.effect       = xmb->effects[XMB_EFFECT_RIBBON_SIMPLE];
            md.vertex_count = XMB_RIBBON_VERTICES;
            break;
         case XMB_SHADER_PIPELINE_SIMPLE_SNOW:
            md.effect = xmb->effects[XMB_EFFECT_SNOW_SIMPLE];
            break;
         case XMB_SHADER_PIPELINE_SNOW:
            md.effect = xmb->effects[XMB_EFFECT_SNOW];
            break;
         case XMB_SHADER_PIPELINE_BOKEH:
            md.effect = xmb->effects[XMB_EFFECT_BOKEH];
            break;
         case XMB_SHADER_PIPELINE_SNOWFLAKE:
            md.effect = xmb->effects[XMB_EFFECT_SNOWFLAKE];
            break;
         default:
            break;
      }

      md.mvp     = NULL;
      md.color   = draw.color;
      md.texture = draw.texture;
      md.bloom   = bloom;
      if (menu_shader_pipeline == XMB_SHADER_PIPELINE_RIBBON)
         gfx_display_set_alpha(md.color, effect_alpha * ribbon_opacity);
      gfx_display_mesh_draw(p_disp, userdata, video_dims, mesh, &md);
      gfx_display_set_alpha(md.color, effect_alpha);
   }
#endif

   gfx_display_blend_end(dispctx, userdata);
}

XMB_NOINLINE static void xmb_draw_dark_layer(
      xmb_handle_t *xmb,
      gfx_display_t *p_disp,
      gfx_display_ctx_driver_t *dispctx,
      void *userdata,
      unsigned video_dims,
      float alpha)
{
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   float black[16]      = {
         0, 0, 0, 1,
         0, 0, 0, 1,
         0, 0, 0, 1,
         0, 0, 0, 1,
   };

   draw.pos             = VIDEO_POS_PACK(0, 0);
   draw.dims            = video_dims;
   draw.color           = &black[0];
   draw.vertex          = NULL;
   draw.matrix_data     = NULL;
   draw.tex_coord       = NULL;
   draw.vertex_count    = 4;
   draw.texture         = 0;
   draw.pipeline_id     = 0;
   draw.effect          = NULL;

   gfx_display_blend_begin(dispctx, userdata);
   gfx_display_draw_bg(p_disp, &draw, &coords, userdata, true, MIN(xmb->alpha, alpha));
   if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
      gfx_display_draw(dispctx, &draw, userdata, video_dims);
   gfx_display_blend_end(dispctx, userdata);
}

static void xmb_draw_no_thumbnail_available(
      xmb_handle_t *xmb,
      const video_frame_info_t *video_info,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      unsigned x_position,
      unsigned y_position,
      unsigned view_width,
      unsigned view_height,
      bool shadows_enable,
      bool draw_text,
      float *color,
      math_matrix_4x4 *mymat)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   unsigned icon_size                = (unsigned)xmb->icon_size;

   if (icon_size < 64)
      icon_size = 64;

   if (icon_size > view_width || icon_size > view_height)
      icon_size = MIN(view_width, view_height);

   if (draw_text)
      y_position -= (icon_size / 5.0f);

   if (dispctx)
   {
      gfx_display_set_alpha(color, xmb->alpha * 0.20f);

      gfx_display_blend_begin(dispctx, userdata);
      if (dispctx->draw)
         xmb_draw_icon(
               userdata,
               p_disp,
               dispctx,
               video_dims,
               false,
               (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
               icon_size,
               icon_size,
               GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_IMAGE]),
               x_position + ((view_width - icon_size) / 2),
               y_position + ((view_height - icon_size) / 2) + icon_size,
               xmb->alpha,
               0,
               1,
               &color[0],
               xmb->shadow_offset,
               mymat);
      gfx_display_blend_end(dispctx, userdata);
   }

   if (!draw_text)
      return;

   xmb_draw_text(shadows_enable, xmb, video_info,
         msg_hash_to_str(xmb->is_file_list
               && menu_media_selected_is_image(menu_state_get_ptr())
               ? MSG_UNABLE_TO_DISPLAY_IMAGE : MSG_NO_THUMBNAIL_AVAILABLE),
         x_position + (view_width / 2),
         video_height - y_position - ((view_height - icon_size) / 2),
         1, 1, TEXT_ALIGN_CENTER,
         video_dims,
         xmb->font2);
}

XMB_NOINLINE static void xmb_draw_fullscreen_thumbnails(
      xmb_handle_t *xmb,
      gfx_animation_t *p_anim,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      bool shadows_enable,
      unsigned xmb_color_theme,
      float *color,
      const video_frame_info_t *video_info, size_t selection)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   static float right_thumbnail_draw_width_prev  = 0.0f;
   static float right_thumbnail_draw_height_prev = 0.0f;
   static float left_thumbnail_draw_width_prev   = 0.0f;
   static float left_thumbnail_draw_height_prev  = 0.0f;

   int startup_token = menu_driver_media_startup_token();

   if (startup_token
         && xmb->fullscreen_thumbnail_alpha >= 0.9999f
         && xmb->show_fullscreen_thumbnails
         && ((xmb->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && xmb->thumbnails.left.alpha >= 0.9999f)
            || (xmb->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && xmb->thumbnails.right.alpha >= 0.9999f)))
      menu_driver_media_startup_ready(startup_token);

   /* Check whether fullscreen thumbnails are visible */
   if (xmb->fullscreen_thumbnail_alpha > 0.0f || xmb->want_fullscreen_thumbnails)
   {
      int header_height;
      int header_margin;
      int thumbnail_box_width;
      int thumbnail_box_height;
      int right_thumbnail_x;
      int left_thumbnail_x;
      int thumbnail_y;
      gfx_thumbnail_shadow_t thumbnail_shadow;
      gfx_thumbnail_t *right_thumbnail  = &xmb->thumbnails.left;
      gfx_thumbnail_t *left_thumbnail   = &xmb->thumbnails.right;
      int view_width                    = (int)video_width;
      int view_height                   = (int)video_height;
      const gfx_media_view_t *media_view = menu_media_view(&xmb->media);
      int thumbnail_margin              = media_view->statusbars_hidden ? 0 : (int)xmb->icon_size / 2;
      int frame_width                   = media_view->statusbars_hidden ? 0 : (int)xmb->shadow_offset * 2;
      uint32_t title_color              = 0xFFFFFF00;
      uint8_t num_thumbnails            = 0;
      float right_thumbnail_draw_width  = 0.0f;
      float right_thumbnail_draw_height = 0.0f;
      float left_thumbnail_draw_width   = 0.0f;
      float left_thumbnail_draw_height  = 0.0f;
      float background_alpha            = (xmb->is_file_list || xmb->thumbnails.left.http_movie) ? 1.0f : 0.95f;
      float background_color[16]        = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
      };
      float header_alpha                = 1.0f;
      float header_color[16]            = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
      };
      float frame_color[16]             = {
            0.05f, 0.05f, 0.05f, 1.0f,
            0.05f, 0.05f, 0.05f, 1.0f,
            0.05f, 0.05f, 0.05f, 1.0f,
            0.05f, 0.05f, 0.05f, 1.0f,
      };
      bool menu_ticker_smooth           = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
      enum gfx_animation_ticker_type menu_ticker_type
                                        = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
      const char *title = media_view->external_image
         ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE) : xmb->fullscreen_thumbnail_label;
      bool show_header                  = !media_view->statusbars_hidden && *title;
      bool show_right_thumbnail         = false;
      bool show_left_thumbnail          = false;

      header_height                     = show_header ? (int)((float)xmb->font_size * 1.5f) + (frame_width * 4) : 0;

      /* Sanity check: Return immediately if the view
       * width/height is < 1 */
      if ((view_width < 1) || (view_height < 1))
         goto error;

      /* Get thumbnail pointers */

      /* Get number of 'active' thumbnails */
      show_right_thumbnail =
            (  right_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE
            || right_thumbnail->status == GFX_THUMBNAIL_STATUS_PENDING);
      show_left_thumbnail  =
            (  left_thumbnail->status  == GFX_THUMBNAIL_STATUS_AVAILABLE
            || left_thumbnail->status  == GFX_THUMBNAIL_STATUS_PENDING);

      if (xmb->thumbnails.previous_picture.texture)
      {
         right_thumbnail = &xmb->thumbnails.previous_picture;
         show_right_thumbnail = true;
         show_left_thumbnail = false;
      }

      /* A browser picture may still be decoding after the overlay fade
       * starts. Bring its backdrop in with the picture itself. */
      if (xmb->is_file_list && xmb->show_fullscreen_thumbnails
            && (show_right_thumbnail || show_left_thumbnail)
            && menu_media_selected_is_image(menu_state_get_ptr()))
      {
         gfx_thumbnail_t *picture = show_right_thumbnail
               ? right_thumbnail : left_thumbnail;
         if (picture->status == GFX_THUMBNAIL_STATUS_PENDING)
            return;
         background_alpha *= picture->alpha;
      }

      if (     (xmb->is_quick_menu && *xmb->savestate_thumbnail_file_path)
            || (xmb->is_state_slot))
      {
         left_thumbnail       = &xmb->thumbnails.savestate;
         show_left_thumbnail  = (left_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE);
         show_right_thumbnail = false;
      }

      if (show_right_thumbnail)
         num_thumbnails++;

      if (show_left_thumbnail)
         num_thumbnails++;

      /* Get base thumbnail dimensions + draw positions */

      /* > Thumbnail bounding box height + y position
       *   are fixed */
      header_margin        = (header_height > thumbnail_margin) ? header_height : thumbnail_margin;
      thumbnail_box_height = view_height - header_margin - thumbnail_margin;
      thumbnail_y          = header_margin;

      /* Thumbnail bounding box width and x position
       * depend upon number of active thumbnails */
      if (num_thumbnails == 2)
      {
         thumbnail_box_width = (view_width - (thumbnail_margin * 3) - frame_width) >> 1;
         left_thumbnail_x    = thumbnail_margin;
         right_thumbnail_x   = left_thumbnail_x + thumbnail_box_width + frame_width + thumbnail_margin;
      }
      else
      {
         thumbnail_box_width = view_width - (thumbnail_margin * 2);
         left_thumbnail_x    = thumbnail_margin;
         right_thumbnail_x   = left_thumbnail_x;
      }

      /* Sanity check */
      if (     thumbnail_box_width  < 1
            || thumbnail_box_height < 1)
         goto error;

      /* Get thumbnail draw dimensions
       * > Note: The following code is a bit awkward, since
       *   we have to do things in a very specific order
       *   - i.e. we cannot determine proper thumbnail
       *     layout until we have thumbnail draw dimensions.
       *     and we cannot get draw dimensions until we have
       *     the bounding box dimensions...  */
      if (     show_right_thumbnail
            && right_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         gfx_thumbnail_get_draw_dimensions(right_thumbnail,
               VIDEO_SCALE_PACK(thumbnail_box_width,
                     thumbnail_box_height), 1.0f,
               &right_thumbnail_draw_width, &right_thumbnail_draw_height);

         right_thumbnail_draw_width_prev  = right_thumbnail_draw_width;
         right_thumbnail_draw_height_prev = right_thumbnail_draw_height;

         /* Sanity check */
         if (   (right_thumbnail_draw_width  <= 0.0f)
             || (right_thumbnail_draw_height <= 0.0f))
            show_right_thumbnail = false;
      }
      else if (right_thumbnail->status == GFX_THUMBNAIL_STATUS_PENDING)
      {
         right_thumbnail_draw_width  = right_thumbnail_draw_width_prev;
         right_thumbnail_draw_height = right_thumbnail_draw_height_prev;
      }

      if (     show_left_thumbnail
            && left_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         gfx_thumbnail_get_draw_dimensions(
               left_thumbnail,
               VIDEO_SCALE_PACK(thumbnail_box_width,
                     thumbnail_box_height), 1.0f,
               &left_thumbnail_draw_width, &left_thumbnail_draw_height);

         left_thumbnail_draw_width_prev  = left_thumbnail_draw_width;
         left_thumbnail_draw_height_prev = left_thumbnail_draw_height;

         /* Sanity check */
         if (   (left_thumbnail_draw_width  <= 0.0f)
             || (left_thumbnail_draw_height <= 0.0f))
            show_left_thumbnail = false;
      }
      else if (left_thumbnail->status == GFX_THUMBNAIL_STATUS_PENDING)
      {
         left_thumbnail_draw_width  = left_thumbnail_draw_width_prev;
         left_thumbnail_draw_height = left_thumbnail_draw_height_prev;
      }

      /* Adjust thumbnail draw positions to achieve
       * uniform appearance (accounting for actual
       * draw dimensions...) */
      if (num_thumbnails == 2)
      {
         int left_padding  = (thumbnail_box_width - (int)left_thumbnail_draw_width)  >> 1;
         int right_padding = (thumbnail_box_width - (int)right_thumbnail_draw_width) >> 1;

         /* Move thumbnails as close together as possible,
          * and horizontally centre the resultant 'block'
          * of images */
         left_thumbnail_x  += right_padding;
         right_thumbnail_x -= left_padding;
      }

      /* Set colour values */

      /* > Background */
      gfx_display_set_alpha(
            background_color, background_alpha * xmb->fullscreen_thumbnail_alpha);

      /* > Header background */
      header_color[11] = header_alpha * xmb->fullscreen_thumbnail_alpha;
      header_color[15] = header_color[11];

      /* > Title text */
      title_color |= (unsigned)((255.0f * xmb->fullscreen_thumbnail_alpha) + 0.5f);

      /* > Thumbnail frame */
      gfx_display_set_alpha(frame_color, xmb->fullscreen_thumbnail_alpha);

      /* Darken background */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            0,
            0,
            VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)view_height),
            VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)view_height),
            background_color,
            NULL);

      /* Draw header */
      if (show_header && !media_view->statusbars_hidden)
      {
         /* Background */
         if (!media_view->statusbars_hidden)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  0,
                  0,
                  VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)header_height),
                  VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)view_height),
                  header_color,
                  NULL);

         /* Title text */
         if (menu_ticker_smooth)
         {
            char title_buf[NAME_MAX_LENGTH];
            const char *draw_title = title_buf;
            gfx_animation_ctx_ticker_smooth_t ticker_smooth;
            int title_x                 = 0;
            unsigned ticker_x_offset    = 0;
            unsigned ticker_str_width   = 0;

            title_buf[0]                = '\0';

            ticker_smooth.idx           = p_anim->ticker_pixel_idx;
            ticker_smooth.font          = xmb->font;
            ticker_smooth.font_scale    = 1.0f;
            ticker_smooth.type_enum     = menu_ticker_type;
            ticker_smooth.spacer        = NULL;
            ticker_smooth.x_offset      = &ticker_x_offset;
            ticker_smooth.dst_str_width = &ticker_str_width;
            ticker_smooth.selected      = true;
            ticker_smooth.field_width   = (unsigned)view_width;
            ticker_smooth.src_str       = title;
            ticker_smooth.dst_str       = title_buf;
            ticker_smooth.dst_str_len   = sizeof(title_buf);

            /* If ticker is not active, centre the title text */
            if (!gfx_animation_ticker_smooth_view(&ticker_smooth, &draw_title))
               title_x = (view_width - (int)ticker_str_width) >> 1;

            title_x += (int)ticker_x_offset;

            gfx_display_draw_text(
                  xmb->font,
                  draw_title,
                  title_x,
                  xmb->font_size * 1.33f,
                  VIDEO_SCALE_PACK(view_width, view_height),
                  title_color,
                  TEXT_ALIGN_LEFT,
                  1.0f, false, 0.0f, false);
         }
         /* Note: The non-smooth ticker is a complete failure
          * here, since actual text width is unknown. This
          * causes the text to be horizontally offset - we
          * cannot fix this.
          * All we can do in this case is just draw the text
          * as-is, horizontally centred, and if the ends get
          * clipped than so be it... */
         else
            gfx_display_draw_text(
                  xmb->font,
                  title,
                  view_width >> 1,
                  xmb->font_size * 1.33f,
                  VIDEO_SCALE_PACK(view_width, view_height),
                  title_color,
                  TEXT_ALIGN_CENTER,
                  1.0f, false, 0.0f, false);
      }

      /* Draw thumbnails */

      /* > No shadow effect: the thumbnails already have a background
       *   border, so a drop shadow behind one only muddies its edge */
      thumbnail_shadow.type             = GFX_THUMBNAIL_SHADOW_NONE;

      /* > Right */
      if (show_right_thumbnail)
      {
         /* Background */
         if (!media_view->statusbars_hidden)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                    right_thumbnail_x
                  - frame_width
                  + ((thumbnail_box_width - (int)right_thumbnail_draw_width) >> 1),
                    thumbnail_y
                  - frame_width
                  + ((thumbnail_box_height - (int)right_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)right_thumbnail_draw_width + (frame_width << 1),
                     (unsigned)right_thumbnail_draw_height + (frame_width << 1)),
                  VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)view_height),
                  frame_color,
                  NULL);

         /* Thumbnail */
         menu_media_draw_thumbnail(media_view, false, userdata,
               video_dims,
               right_thumbnail,
               right_thumbnail_x,
               thumbnail_y,
               VIDEO_SCALE_PACK((unsigned)thumbnail_box_width,
                     (unsigned)thumbnail_box_height),
               xmb->fullscreen_thumbnail_alpha,
               &thumbnail_shadow);
      }

      /* > Left */
      if (show_left_thumbnail)
      {
         /* Background */
         if (!media_view->statusbars_hidden)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                    left_thumbnail_x
                  - frame_width
                  + ((thumbnail_box_width - (int)left_thumbnail_draw_width) >> 1),
                    thumbnail_y
                  - frame_width
                  + ((thumbnail_box_height - (int)left_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)left_thumbnail_draw_width + (frame_width << 1),
                     (unsigned)left_thumbnail_draw_height + (frame_width << 1)),
                  VIDEO_SCALE_PACK((unsigned)view_width, (unsigned)view_height),
                  frame_color,
                  NULL);

         /* Thumbnail */
         menu_media_draw_thumbnail(media_view, false, userdata,
               video_dims,
               left_thumbnail,
               left_thumbnail_x,
               thumbnail_y,
               VIDEO_SCALE_PACK((unsigned)thumbnail_box_width,
                     (unsigned)thumbnail_box_height),
               xmb->fullscreen_thumbnail_alpha,
               &thumbnail_shadow);
      }

      /* Show "No thumbnail available" */
      if (     !show_right_thumbnail
            && !show_left_thumbnail)
         xmb_draw_no_thumbnail_available(
               xmb,
               video_info,
               p_disp,
               userdata,
               video_dims,
               0,
               0,
               video_width,
               video_height,
               shadows_enable,
               true,
               color,
               NULL);
   }
   return;

error:
   /* If fullscreen thumbnails are enabled at
    * this point, must disable them immediately... */
   if (xmb->show_fullscreen_thumbnails)
      xmb_hide_fullscreen_thumbnails(xmb, false);
}

static bool xmb_draw_settings_parent(xmb_handle_t *xmb,
      const video_frame_info_t *video, gfx_display_t *display,
      void *userdata, math_matrix_4x4 *matrix, bool backdrop)
{
   float color[16];
   float progress = MAX(0.0f, MIN(1.0f, xmb->submenu_progress));
   float distance = xmb->icon_size * 2.2f;
   float centre = xmb->margins_screen_left + xmb->icon_spacing_horizontal;
   float y = xmb->margins_screen_top
         + xmb->icon_spacing_vertical * xmb->active_item_factor;
   float alpha, bloom;
   unsigned current, slot, pass, count, i;
   int content_bottom = xmb_action_bar_height(xmb, video->dims)
         ? xmb_action_bar_top(xmb, video->dims) : 0;
   bool show_icons = (video->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS) != 0;
   uintptr_t icon;
   if (!xmb->use_ps3_layout || xmb->context_active
         || xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               != XMB_SYSTEM_TAB_SETTINGS)
      return false;
   if (xmb->depth <= 1 && (xmb->submenu_from_depth <= 1 || progress >= 1))
      return true;
   current = xmb->depth > 1 ? (unsigned)xmb->depth - 2 : 0;
   if (current >= ARRAY_SIZE(xmb->parent_icons))
      return false;
   if (!xmb->parent_icons[current].count
         || xmb->parent_icons[current].selected >= xmb->parent_icons[current].count)
      return false;
   /* The root slide survives a rapid reversal, but its tween clock restarts.
    * Keep the back-arrow fade tied to the visible slide in either direction. */
   if (xmb->depth <= 2 && xmb->submenu_from_depth <= 2 && distance > 0)
      alpha = xmb->alpha * MAX(0.0f, MIN(1.0f, -xmb->x / distance));
   else if (xmb->depth > 1 && xmb->submenu_from_depth > 1)
      alpha = xmb->alpha; /* Nested Settings retains the same back cue. */
   else
      alpha = xmb->alpha * (xmb->depth > 1 ? progress : 1 - progress);
   for (i = 0; i < 4; i++)
   {
      color[i * 4] = xmb->item_color_base[i * 4];
      color[i * 4 + 1] = xmb->item_color_base[i * 4 + 1];
      color[i * 4 + 2] = xmb->item_color_base[i * 4 + 2];
   }
   count = xmb->submenu_reversing ? xmb->submenu_order_count : 2;
   for (pass = 0; show_icons && pass < count; pass++)
   {
      const xmb_parent_icons_t *parent;
      xmb_parent_motion_t motion;
      slot = xmb->submenu_reversing ? xmb->submenu_order[pass]
            : (pass && xmb->submenu_from_depth > 1
               ? (unsigned)xmb->submenu_from_depth - 2 : current);
      if (slot >= ARRAY_SIZE(xmb->parent_icons)
            || (!xmb->submenu_reversing && pass && slot == current))
         continue;
      parent = &xmb->parent_icons[slot];
      if (!parent->count || parent->selected >= parent->count
            || !xmb_submenu_parent_motion(xmb, slot, &motion))
         continue;
      for (i = 0; i < parent->count; i++)
      {
         const xmb_parent_icon_t *row = &parent->icons[i];
         bool selected = i == parent->selected;
         float opacity = selected ? motion.selected_alpha : motion.passive_alpha;
         float x = centre + distance * motion.shift * (selected ? 1 : 0.5f);
         float row_y = xmb->margins_screen_top
               + xmb_parent_item_y(xmb, parent, i, slot + 1);
         if (selected == backdrop || opacity <= 0
               || (!selected && video->menu.xmb_hide_submenu_background_icons))
            continue;
         /* Cached ancestor rows obey the same lower edge as live rows. */
         if (!selected && content_bottom
               && row_y + xmb->icon_size * 0.75f > content_bottom)
            continue;
         icon = xmb_icon_get_id(xmb, NULL, NULL, row->enum_idx, "", "",
               row->type, selected, false, video->menu.input_turbo_bind,
               video->menu.input_turbo_button);
         gfx_display_set_alpha(color, xmb->alpha * opacity);
         xmb_draw_icon(userdata, display, display->dispctx, video->dims,
               false, false, xmb->icon_size, xmb->icon_size, icon,
               x - xmb->icon_size * 0.5f, row_y + xmb->icon_size * 0.5f,
               xmb->alpha, 0, selected ? 1 : 0.5f, color, xmb->shadow_offset, matrix);
      }
   }

   if (backdrop || alpha <= 0)
      return true;
   if (!xmb_bitmap_font(xmb) && xmb->font && xmb->font->renderer
         && xmb->font->renderer->get_glyph)
   {
      const struct font_glyph *glyph = xmb->font->renderer->get_glyph(
            xmb->font->renderer_data, 0x25c0);
      if (glyph && VIDEO_SCALE_W(glyph->dims) && VIDEO_SCALE_H(glyph->dims))
      {
         float size = xmb->font_size * 0.65f;
         float scale = size / MAX(VIDEO_SCALE_W(glyph->dims), VIDEO_SCALE_H(glyph->dims));
         float arrow_x = centre - distance * 0.5f
               - (VIDEO_SCALE_W(glyph->dims) * 0.5f + glyph->draw_offset_x) * scale;
         float arrow_y = y
               - (VIDEO_SCALE_H(glyph->dims) * 0.5f + glyph->draw_offset_y) * scale;
         xmb_draw_text_internal(false, xmb, video, "\xe2\x97\x80", arrow_x, arrow_y,
               scale, alpha, TEXT_ALIGN_LEFT, video->dims, xmb->font, false, true);
         return true;
      }
   }
   icon = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_ARROW]);
   bloom = video->menu.xmb_hide_selection_glow ? 0 : xmb_focus_pulse(video->frame_time);
   for (i = 0; i < 4; i++)
   {
      color[i * 4] = video->menu.font_color_red / 255.0f;
      color[i * 4 + 1] = video->menu.font_color_green / 255.0f;
      color[i * 4 + 2] = video->menu.font_color_blue / 255.0f;
   }
   for (i = bloom ? 0 : ARRAY_SIZE(xmb_selection_halo);
         i <= ARRAY_SIZE(xmb_selection_halo); i++)
   {
      float radius = MAX(1.0f, xmb->last_scale_factor);
      float dx = i < ARRAY_SIZE(xmb_selection_halo) ? xmb_selection_halo[i][0] * radius : 0;
      float dy = i < ARRAY_SIZE(xmb_selection_halo) ? xmb_selection_halo[i][1] * radius : 0;
      float weight = i < ARRAY_SIZE(xmb_selection_halo)
            ? xmb_selection_halo[i][2] * bloom : 1;
      gfx_display_set_alpha(color, alpha * weight);
      xmb_draw_icon(userdata, display, display->dispctx, video->dims,
            false, false, xmb->icon_size, xmb->icon_size, icon,
            centre - distance * 0.5f - xmb->icon_size * 0.5f + dx,
            y + xmb->icon_size * 0.5f + dy, xmb->alpha, 0, 0.5f,
            color, xmb->shadow_offset, matrix);
   }
   return true;
}

static void xmb_draw_settings_backdrop(xmb_handle_t *xmb,
      const video_frame_info_t *video, void *userdata, gfx_display_t *display)
{
   float distance;
   float alpha;
   if (!video->menu.backdrop_blur || xmb->context_active
         || xmb->context_closing || menu_media_view(&xmb->media)->settings_preview
         || video->menu.msgbox || menu_input_dialog_get_display_kb()
         || *MENU_STATE_TEXT(menu_state_get_ptr()->driver_data)
         || xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               != XMB_SYSTEM_TAB_SETTINGS || xmb->icon_size <= 0)
      return;

   /* Follow the existing submenu slide, including its return to the root. */
   distance = xmb->icon_size * (xmb->use_ps3_layout ? 2.2f : 1.4f);
   alpha = MIN(1.0f, MAX(0.0f, -xmb->x / distance)) * xmb->alpha;
   gfx_display_draw_blur(display, userdata, video->dims, 0, 0,
         video->dims, alpha, 0);
}

static void xmb_draw_main_editor(xmb_handle_t *xmb, video_frame_info_t *video,
      void *userdata, gfx_display_t *disp)
{
   static const enum msg_hash_enums fields[] = {
      MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_ICON_SIZE,
      MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_ROW_HEIGHT,
      MENU_ENUM_LABEL_VALUE_OZONE_GRID_SPACING
   };
   static const enum msg_hash_enums actions[] = {
      MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT, MSG_OVERLAY_EDIT_UNDO,
      MSG_OVERLAY_EDIT_REDO, MSG_RESET, MSG_WIDGET_APPLY,
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL
   };
   menu_main_editor_t *e = &xmb->main_editor;
   const menu_main_state_t *s = &e->history[e->at];
   unsigned dims = video->dims, i, n = menu_main_fields(e);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int row = MAX(1, MIN(h / 9, MAX(h / 18, (int)xmb->font_size * 3 / 2)));
   int pad = MAX(1, row / 3);
   float scale = row * 0.53f / MAX(1, xmb->font_size);
   float bg[16] = COLOR_HEX_TO_FLOAT(0x101419, 0.97f);
   float cursor[16] = COLOR_HEX_TO_FLOAT(0xffffff, 0.18f);
   e->width = MIN(w, MAX(2 * w / 5, row * 11));
   e->x = w - e->width;
   e->top = 0;
   e->row = row;
   e->visible = MIN((int)n, MAX(1, h / row - 5));
   if (e->selection < n)
   {
      e->first = MIN(e->first, e->selection);
      if (e->selection >= e->first + e->visible)
         e->first = e->selection + 1 - e->visible;
   }
   e->first = MIN(e->first, n - e->visible);
   gfx_display_draw_quad(disp, userdata, dims, e->x, 0,
         VIDEO_SCALE_PACK(e->width, h), dims, bg, NULL);
   xmb_draw_fitted_label(xmb, video, false, msg_hash_to_str(e->advanced
            ? MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT : MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN),
         e->x + pad, row * 0.72f, e->width - 2 * row - pad, scale * 1.15f, 1, false, false, NULL);
   if (e->first)
      xmb_draw_fitted_label(xmb, video, false, "<", w - 2 * row,
            row * 0.7f, row, scale, 1, true, false, NULL);
   if (e->first + e->visible < n)
      xmb_draw_fitted_label(xmb, video, false, ">", w - row,
            row * 0.7f, row, scale, 1, true, false, NULL);
   xmb_draw_fitted_label(xmb, video, false, msg_hash_to_str(e->advanced
            ? MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN : MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_HINT),
         e->x + pad, row * 1.65f, e->width - 2 * pad, scale * 0.77f, 0.8f, false, false, NULL);
   for (i = 0; i < n + MENU_MAIN_ACTIONS; i++)
   {
      bool selected = i == e->selection;
      int x = e->x, width = e->width, y;
      float alpha = 1;
      const char *label;
      if (i < n)
      {
         if (i < e->first || i >= e->first + e->visible)
            continue;
         y = (2 + i - e->first) * row;
      }
      else
      {
         width /= 2;
         x += ((i - n) % 2) * width;
         y = (2 + e->visible + (i - n) / 2) * row;
      }
      if (selected)
         gfx_display_draw_quad(disp, userdata, dims, x, y,
               VIDEO_SCALE_PACK(width, row), dims, cursor, NULL);
      y += row * 0.69f;
      if (i >= n)
      {
         if ((i - n == MENU_MAIN_UNDO && !e->at) ||
             (i - n == MENU_MAIN_REDO && e->at == e->last))
            alpha = 0.5f;
         label = msg_hash_to_str(i == n && e->advanced
               ? MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN : actions[i - n]);
         xmb_draw_fitted_label(xmb, video, false, label, x + pad, y,
               width - 2 * pad, scale, alpha, true, selected, NULL);
         continue;
      }
      if (e->advanced)
      {
         char value[16];
         label = msg_hash_to_str(fields[i]);
         snprintf(value, sizeof(value), "%u%%", s->scale[i]);
         xmb_draw_fitted_label(xmb, video, false, value, w - 4 * row, y,
               2 * row, scale, 1, true, false, NULL);
         x += pad;
         width -= 4 * row + pad;
      }
      else
      {
         unsigned key = s->order[e->slots[i]];
         bool hidden = (s->hidden & (1u << key)) != 0;
         label = e->labels[key];
         alpha = hidden ? 0.55f : 1;
         xmb_draw_fitted_label(xmb, video, false, hidden ? "-" : "+",
               x, y, row, scale, alpha, true, false, NULL);
         x += row;
         width -= 3 * row;
      }
      xmb_draw_fitted_label(xmb, video, false, label, x, y, width, scale, alpha, false, selected, NULL);
      if (e->advanced || i)
         xmb_draw_fitted_label(xmb, video, false, e->advanced ? "-" : "<",
               w - 2 * row, y, row, scale, 1, true, false, NULL);
      if (e->advanced || i + 1 < n)
         xmb_draw_fitted_label(xmb, video, false, e->advanced ? "+" : ">",
               w - row, y, row, scale, 1, true, false, NULL);
   }
}

static void xmb_frame(void *data, video_frame_info_t *video_info)
{
   math_matrix_4x4 *mymat;
   unsigned i;
   char title_msg[128];
   char msg[1024];
   const char *box                     = msg;
   gfx_thumbnail_shadow_t thumbnail_shadow;
   size_t selection                    = 0;
   size_t title_header_max_width       = 0;
   float left_thumbnail_margin_width   = 0.0f;
   float right_thumbnail_margin_width  = 0.0f;
   float thumbnail_margin_height_under = 0.0f;
   float thumbnail_margin_height_full  = 0.0f;
   float left_thumbnail_margin_x       = 0.0f;
   float right_thumbnail_margin_x      = 0.0f;
   float pseudo_font_length            = 0.0f;
   xmb_handle_t *xmb                   = (xmb_handle_t*)data;
   float thumbnail_scale_factor        = (float)video_info->menu.xmb_thumbnail_scale_factor / 100.0f;
   bool menu_core_enable               = ((video_info->menu.flags & VIDEO_MENU_FLAG_CORE_ENABLE) ? true : false);
   bool show_title_header              = ((video_info->menu.flags & VIDEO_MENU_FLAG_XMB_SHOW_TITLE_HEADER) ? true : false);
   bool vertical_thumbnails            = ((video_info->menu.flags & VIDEO_MENU_FLAG_XMB_VERTICAL_THUMBNAILS) ? true : false);
   unsigned current_menu_icon          = video_info->menu.xmb_current_menu_icon;
   void *userdata                      = video_info->userdata;
   unsigned video_width                = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height               = VIDEO_SCALE_H(video_info->dims);
   bool shadows_enable                 = video_info->xmb_shadows_enable;
   float alpha_factor                  = video_info->xmb_alpha_factor;
   bool cursor_visible                 = video_info->menu_mouse_enable &&
         (video_info->fullscreen || video_info->input_driver_grab_mouse_state);
   unsigned color_theme                = video_info->xmb_color_theme;
   bool libretro_running               = video_info->libretro_running;
   unsigned menu_shader_pipeline       = video_info->menu_shader_pipeline;
   float menu_wallpaper_opacity        = video_info->menu_wallpaper_opacity;
   gfx_display_t *p_disp               = (gfx_display_t*)video_info->disp_userdata;
   gfx_animation_t *p_anim             = anim_get_ptr();
   gfx_display_ctx_driver_t *dispctx   = p_disp->dispctx;
   video_driver_state_t *video_st      = video_state_get_ptr();
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_list_t *menu_list              = menu_st->entries.list;
   menu_rows_t *selection_buf          = MENU_LIST_GET_SELECTION(menu_list, 0);
   bool input_dialog_display_kb        = menu_input_dialog_get_display_kb();
   bool render_background              = false;
   bool draw_caret                     = false;
   bool icon_thumbnail_drawn           = false;
   bool quick_dialog                   = false;

   if (!xmb)
      return;

   if (menu_tiles_begin_frame())
   {
      const menu_tiles_theme_t *theme = menu_tile_icons_theme(&xmb->browser_icons);
      bool quick = menu_quick_active() || menu_quick_backdrop();
      if (quick)
      {
         static menu_tiles_theme_t panel;
         const float *gradient = xmb_gradient_ident(color_theme);
         panel = *theme;
         panel.background = menu_grid_rgb(gradient + 8) & 0xffffff;
         panel.header = panel.selection = menu_grid_rgb(gradient) & 0xffffff;
         panel.text = panel.header_text = panel.hint =
               FONT_COLOR_RGBA(video_info->menu.font_color_red,
                     video_info->menu.font_color_green, video_info->menu.font_color_blue, 255);
         panel.selected_text = (gradient[0]*299 + gradient[1]*587 + gradient[2]*114 > 500)
               ? 0x000000ff : 0xffffffff;
         panel.accent = panel.scrollbar = panel.text >> 8;
         theme = &panel;
      }
      if (menu_tiles_draw_frame(video_info, xmb->font2 && !quick ? xmb->font2 : xmb->font,
               GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_POINTER]), xmb->cursor_size, theme))
      {
         if (!quick || !video_info->menu.msgbox || menu_quick_dialog_drawn())
            return;
         quick_dialog = true;
      }
   }
   xmb->changed_setting_color = video_info->menu.changed_setting_color;

   /* Cache the per-frame size on the handle so non-render paths
    * can read it without locking video_st. */
   xmb->last_dims   = video_info->dims;

   /* If menu screensaver is active, draw
    * screensaver and return */
   if (xmb->show_screensaver)
   {
      menu_screensaver_frame(xmb->screensaver, video_info, p_disp);
      return;
   }

   /* Snapshot context generation — if xmb_context_destroy()
    * runs on the main thread while we are mid-render on the
    * video thread, the generation will change and we must
    * abandon the frame to avoid use-after-free on freed
    * textures and fonts. */
   {
      uint32_t ctx_gen = xmb->context_generation;

   /* Per-frame scratch color arrays — local to this stack frame
    * to avoid data races with the GPU driver thread.
    * coord_black: zero RGB, alpha set per use
    * coord_white: one RGB, alpha set per use
    * xmb_item_color: base color from theme (black or white), alpha set per use */
   {
      float coord_black[16]    = {0};
      float coord_white[16];
      float xmb_item_color[16];
      memcpy(coord_white,    xmb_color_white,      sizeof(coord_white));
      memcpy(xmb_item_color, xmb->item_color_base, sizeof(xmb_item_color));

   /* Borrow only the handles consumed by this frame's snapshot.
    * Keep them together across the context generation checks. */
   {
      gfx_surface_t *const *slots = xmb->textures.list;
      uintptr_t tex_bg = GFX_SURFACE_HANDLE(xmb->textures.bg);
      uintptr_t tex_arrow = current_menu_icon == XMB_CURRENT_MENU_ICON_NORMAL
            ? GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_ARROW]) : 0;
      uintptr_t tex_cursor = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_CURSOR]);
      uintptr_t tex_pointer = cursor_visible
            ? GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_POINTER]) : 0;
      xmb_status_icons_t status;

      /* Match the frame settings used by xmb_draw_status(). */
      if (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_TITLE_ICONS)
      {
         if (video_info->timedate_enable)
            status.clock_icon = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_CLOCK]);
         if (video_info->battery_level_enable)
         {
            status.charging   = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_CHARGING]);
            status.full       = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_FULL]);
            status.level_80   = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_80]);
            status.level_60   = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_60]);
            status.level_40   = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_40]);
            status.level_20   = GFX_SURFACE_HANDLE(slots[XMB_TEXTURE_BATTERY_20]);
         }
      }

   msg[0]                              = '\0';
   title_msg[0]                        = '\0';

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, true, false);

   if (quick_dialog)
   {
      mymat = gfx_display_icon_mvp(p_disp, userdata);
      goto draw_confirmation;
   }
   pseudo_font_length                      = xmb->icon_spacing_horizontal * 4 - xmb->icon_size / 4.0f;
   left_thumbnail_margin_width             = floorf(xmb->icon_size * (xmb->use_ps3_layout ? 3.3f : 2.0f));
   right_thumbnail_margin_width            =
         (float)video_width - (xmb->icon_size / 2.0f) -
         (xmb->margins_screen_left * xmb->scale_mod[5]) -
         xmb->icon_spacing_horizontal - pseudo_font_length;
   thumbnail_margin_height_under           = (float)video_height
                                           - xmb->margins_screen_top - xmb->icon_size;
   thumbnail_margin_height_full            = (float)video_height - xmb->margins_title_top
                                           - ((xmb->icon_size / 4.0f) * 2.0f);
   left_thumbnail_margin_x                 = xmb->icon_size / 4.0f;
   right_thumbnail_margin_x                = (float)video_width - left_thumbnail_margin_x
                                           - right_thumbnail_margin_width;
   xmb->margins_title                      = (float)video_info->menu.xmb_title_margin * 10.0f;
   xmb->margins_title_horizontal_offset    = (float)video_info->menu.xmb_title_margin_horizontal_offset * 10.0f;

   /* Configure shadow effect */
   if (shadows_enable)
   {
      thumbnail_shadow.type                = GFX_THUMBNAIL_SHADOW_OUTLINE;
      thumbnail_shadow.alpha               = 0.2f;
      thumbnail_shadow.outline.width       = xmb->last_scale_factor;
      if (thumbnail_shadow.outline.width < 1)
         thumbnail_shadow.outline.width    = 1;
   }
   else
      thumbnail_shadow.type                = GFX_THUMBNAIL_SHADOW_NONE;

   menu_media_controls_frame(&xmb->media, xmb->thumbnails.previous_picture.texture != 0);

   /* Guard: bail if context was destroyed after we started */
   if (ctx_gen != xmb->context_generation)
      goto ctx_destroyed;

   /* The plastic font shader fades dark material. Keep dark lettering
    * opaque so it stays readable on the light context surface. */
   xmb->raster_block.xmb_plastic  =
         (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0
         && xmb_text_is_light(video_info->menu.font_color_red,
               video_info->menu.font_color_green, video_info->menu.font_color_blue);
   xmb->raster_block2.xmb_plastic = xmb->raster_block.xmb_plastic;
   font_driver_bind_block(xmb->font,  &xmb->raster_block);
   font_driver_bind_block(xmb->font2, &xmb->raster_block2);
   font_driver_bind_block(xmb->font_bloom, &xmb->raster_block_bloom);

   xmb->raster_block.carr.coords.vertices  = 0;
   xmb->raster_block2.carr.coords.vertices = 0;
   xmb->raster_block_bloom.carr.coords.vertices = 0;

   /* Single-click playlist button hold delay */
   if (     xmb->alpha_list == 0.0f
         && xmb->draw_entry_hold_until
         && menu_driver_get_current_time() >= xmb->draw_entry_hold_until)
   {
      xmb->draw_entry_hold_until = 0;
      xmb_animation_list_alpha(xmb, true);
   }

   /* Blank dummy core output */
   if (!libretro_running)
   {
      gfx_display_set_alpha(coord_black, 1.0f);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            0,
            0,
            video_info->dims,
            video_info->dims,
            coord_black,
            NULL);
   }

   gfx_display_set_alpha(coord_black, MIN((float)alpha_factor / 100, xmb->alpha));
   gfx_display_set_alpha(coord_white, xmb->alpha);

   if (dispctx)
      xmb_draw_bg(
            userdata,
            p_disp,
            dispctx,
            xmb,
            video_info->frame_time,
            video_info->dims,
            menu_shader_pipeline,
            color_theme,
            MIN(xmb->alpha, menu_wallpaper_opacity),
            video_info->xmb_ribbon_opacity,
            libretro_running,
            (video_info->menu.flags
             & VIDEO_MENU_FLAG_XMB_RIBBON_BLOOM_ENABLE) != 0,
            (video_info->menu.flags
             & VIDEO_MENU_FLAG_XMB_RIBBON_PARTICLES_ENABLE) != 0,
            MIN(xmb->alpha, alpha_factor / 100),
            tex_bg,
            xmb->bg_file_path != NULL,
            coord_black,
            coord_white);

   xmb_draw_settings_backdrop(xmb, video_info, userdata, p_disp);

   /* Parent rows, list icons and tabs share the same blend state. */
   gfx_display_blend_begin(dispctx, userdata);
   /* A choice list has a checkmark column of its own. Keep the
    * selected parent and back cue, without the unrelated sibling rows. */
   if (!xmb->assets_missing && current_menu_icon == XMB_CURRENT_MENU_ICON_NORMAL
         && (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS)
         && !(selection_buf && selection_buf->size
            && selection_buf->list[0].type >= MENU_SETTING_DROPDOWN_ITEM
            && selection_buf->list[0].type <= MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL))
      xmb_draw_settings_parent(xmb, video_info, p_disp, userdata, NULL, true);

   selection = menu_st->selection_ptr;

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* List icons */
   if (xmb->context_active)
      xmb_draw_context_parent(xmb, video_info, shadows_enable, userdata, p_disp, mymat);
   else
      xmb_draw_items(
         userdata,
         p_disp,
         dispctx,
         p_anim,
         menu_st,
         video_info,
         video_info->dims,
         shadows_enable,
         xmb,
         selection_buf,
         selection,
         xmb->categories_selection_ptr,
         &xmb_item_color[0],
         mymat);

   /* Show icon thumbnail instead if enabled */
   if (     (xmb->is_quick_menu || xmb->is_playlist)
         && video_info->menu.icon_thumbnails)
   {
      gfx_thumbnail_t *icon_thumbnail = &xmb->thumbnails.icon;
      bool show_icon_thumbnail        =
               gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_ICON)
            && icon_thumbnail->status != GFX_THUMBNAIL_STATUS_MISSING;

      icon_thumbnail_drawn            = show_icon_thumbnail;

      if (show_icon_thumbnail)
      {
         size_t selection             = menu_st->selection_ptr;
         xmb_node_t *node             = NULL;
         float gfx_icon_x_margin      = left_thumbnail_margin_x * (xmb->use_ps3_layout ? 1 : 0);
         float gfx_icon_x             = gfx_icon_x_margin;
         float gfx_icon_y             = xmb->margins_screen_top + (xmb->icon_size / 1.5f);
         float gfx_icon_width         = left_thumbnail_margin_width;
         float gfx_icon_height        = xmb->icon_size * (xmb->use_ps3_layout ? 2 : 1.2f);
         float gfx_icon_width_draw    = 0;
         float gfx_icon_height_draw   = 0;
         float playlist_extra_x       = 0;

         /* The selection can be stale against a list that was just
          * rebuilt smaller, and freshly inserted entries may not
          * carry a node yet; without one the thumbnail simply keeps
          * the margin position. */
         if (selection_buf && selection < selection_buf->size)
            node = (xmb_node_t*)selection_buf->list[selection].userdata;

         gfx_thumbnail_get_draw_dimensions(
               icon_thumbnail,
               VIDEO_SCALE_PACK(gfx_icon_width, gfx_icon_height), 1.0f,
               &gfx_icon_width_draw, &gfx_icon_height_draw);

         playlist_extra_x = xmb->icon_size + fabs(gfx_icon_width - gfx_icon_width_draw) / 2;

         if (xmb->is_playlist)
            gfx_icon_x += playlist_extra_x;

         if (node)
            gfx_icon_x += node->x;

         if (gfx_icon_x < gfx_icon_x_margin)
            gfx_icon_x = gfx_icon_x_margin;
         else if (gfx_icon_x > gfx_icon_x_margin + playlist_extra_x)
            gfx_icon_x = gfx_icon_x_margin + playlist_extra_x;

         gfx_thumbnail_draw(
               userdata,
               video_info->dims,
               icon_thumbnail,
               gfx_icon_x,
               gfx_icon_y,
               VIDEO_SCALE_PACK(gfx_icon_width, gfx_icon_height),
               GFX_THUMBNAIL_ALIGN_CENTRE,
               1.0f,
               1.0f,
               &thumbnail_shadow);
      }
   }

   /* Current menu icon + arrow */
   gfx_display_set_alpha(xmb_item_color, xmb->alpha * xmb->alpha_list);

   if (current_menu_icon == XMB_CURRENT_MENU_ICON_NONE)
      xmb->current_menu_icon = 0;

   if (     !xmb->assets_missing && !xmb->context_active
         && !(icon_thumbnail_drawn && current_menu_icon == XMB_CURRENT_MENU_ICON_NORMAL)
         && xmb->current_menu_icon
         && current_menu_icon)
   {
      bool settings_parent = false;
      int icon_size = xmb->icon_size;
      int current_x = xmb->x
                    + xmb->margins_screen_left
                    + xmb->icon_spacing_horizontal
                    - (icon_size / 2.0f);
      int current_y = xmb->margins_screen_top
                    + (icon_size / 2.0f)
                    + (xmb->icon_spacing_vertical * xmb->active_item_factor);

      if (current_menu_icon == XMB_CURRENT_MENU_ICON_TITLE)
      {
         float scale_factor = xmb->scale_cap;

         icon_size /= 3.5f;

         if (scale_factor > 1)
            icon_size *= scale_factor;

         current_x  = xmb->margins_title_left - (icon_size / 0.75f);
         current_x += (xmb->icon_size - icon_size) / 2.0f;
         if (current_x < icon_size / 2)
            current_x = icon_size / 2;

         current_y  = xmb->margins_title_top + (icon_size / 6.0f);
      }

      if (current_menu_icon == XMB_CURRENT_MENU_ICON_NORMAL
            && (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_ENTRY_ICONS))
         settings_parent = xmb_draw_settings_parent(xmb, video_info, p_disp,
               userdata, mymat, false);
      if (!settings_parent
            && (xmb->depth > 1 || current_menu_icon == XMB_CURRENT_MENU_ICON_TITLE))
         xmb_draw_icon(
               userdata,
               p_disp,
               dispctx,
               video_info->dims,
               shadows_enable,
               (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
               icon_size,
               icon_size,
               xmb->current_menu_icon,
               current_x,
               current_y,
               xmb->alpha,
               0,
               1,
               &xmb_item_color[0],
               xmb->shadow_offset,
               mymat);

      gfx_display_set_alpha(xmb_item_color, MIN(xmb->items_passive_alpha, xmb->alpha));

      if (!settings_parent && xmb->depth > 1
            && current_menu_icon == XMB_CURRENT_MENU_ICON_NORMAL)
      {
         xmb_draw_icon(
               userdata,
               p_disp,
               dispctx,
               video_info->dims,
               shadows_enable,
               (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
               xmb->icon_size,
               xmb->icon_size,
               tex_arrow,
               current_x + (xmb->use_ps3_layout ? (icon_size * 1.1f) : (icon_size * 0.70f)),
               current_y,
               xmb->alpha,
               0,
               0.5f,
               &xmb_item_color[0],
               xmb->shadow_offset,
               mymat);
      }
   }

   /* Horizontal tab icons */
   if (!xmb->assets_missing && xmb->show_horizontal_list)
   {
      unsigned horizontal_list_size = (xmb->show_playlist_tabs)
            ? (unsigned)xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL)
            : 0;
      bool hide_background = video_info->menu.xmb_hide_submenu_background_icons
            && xmb->use_ps3_layout && xmb->depth > 1
            && xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               == XMB_SYSTEM_TAB_SETTINGS;

      for (i = 0; i <= xmb->system_tab_end + horizontal_list_size; i++)
      {
         xmb_node_t *node = xmb_get_node(xmb, i);

         if (!node || (hide_background && i != xmb->categories_active_idx))
            continue;

         gfx_display_set_alpha(xmb_item_color, MIN(node->alpha, xmb->alpha));

         if (xmb_item_color[3] != 0)
         {
            uintptr_t texture        = GFX_SURFACE_HANDLE(node->icon);
            float x;
            float y;
            float scale_factor;

            /* A tab draws the list's still, a playlist its own; one
             * not landed, or an explore view, draws the cursor */
            if (!texture)
               texture = tex_cursor;

            x                        = xmb_category_x(xmb, video_info->dims, i);
            y                        = xmb->margins_screen_top
                  + xmb->icon_size / 2.0;
            scale_factor             = node->zoom;

            xmb_draw_icon(
                  userdata,
                  p_disp,
                  dispctx,
                  video_info->dims,
                  shadows_enable,
                  (video_info->menu.flags & VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE) != 0,
                  xmb->icon_size,
                  xmb->icon_size,
                  texture,
                  x,
                  y,
                  xmb->alpha,
                  0,
                  scale_factor,
                  &xmb_item_color[0],
                  xmb->shadow_offset,
                  mymat);
            xmb_draw_category_caption(xmb, video_info, shadows_enable,
                  i, x, y, xmb_item_color[3]);
         }
      }
   }

   /**************************/
   /* Draw thumbnails: START */
   /**************************/

   /* Reset thumbnails when starting/closing content */
   if (xmb->libretro_running != libretro_running)
   {
      xmb->libretro_running = libretro_running;

      if (xmb->is_quick_menu && libretro_running)
         xmb->fullscreen_thumbnails_available = false;
      else if (xmb->is_quick_menu && !libretro_running)
         xmb->fullscreen_thumbnails_available = true;
   }

   /* Allow browsing playlist in fullscreen thumbnail mode */
   if (     (xmb->is_playlist || xmb->is_explore_list || xmb->is_state_slot)
         && (xmb->show_fullscreen_thumbnails)
         && (menu_st->selection_ptr != xmb->fullscreen_thumbnail_selection))
      xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);
   else if (!xmb->show_fullscreen_thumbnails
         &&  xmb->want_fullscreen_thumbnails)
      xmb_show_fullscreen_thumbnails(xmb, menu_st, menu_st->selection_ptr);

   /* The camera preview, where a save state thumbnail would be */
   if (     !xmb->show_fullscreen_thumbnails
         && menu_camera_preview_update(&xmb->thumbnails.camera))
   {
      float thumb_width         = right_thumbnail_margin_width;
      float thumb_height        = thumb_width - (thumb_width / 4);
      float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
      float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
      menu_camera_preview_draw(&xmb->thumbnails.camera, userdata,
            video_info->dims,
            right_thumbnail_margin_x + ((thumb_width - scaled_thumb_width) / 2.0f),
            (video_height - scaled_thumb_height) / 2.0f,
            VIDEO_SCALE_PACK(scaled_thumb_width  > 0.0f ? (unsigned)scaled_thumb_width  : 0,
                             scaled_thumb_height > 0.0f ? (unsigned)scaled_thumb_height : 0));
   }

   /* Save state thumbnail, right side in PS3 layout, left in PSP layout */
   if (     (xmb->is_quick_menu || xmb->is_state_slot)
         && *xmb->savestate_thumbnail_file_path
         && (!xmb->show_fullscreen_thumbnails)
      )
   {
      float background_color[16] = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
      };
      float artwork_alpha       = xmb_context_artwork_alpha(xmb, false);
      float thumb_width         = right_thumbnail_margin_width;
      float thumb_height        = thumb_width - (thumb_width / 4);
      float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
      float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
      float thumb_x             = right_thumbnail_margin_x + ((thumb_width - scaled_thumb_width) / 2.0f);
      float thumb_y             = (video_height - thumb_height) / 2.0f;

      /* Make sure thumbnail stays visible with extra wide screens */
      if (thumb_height > video_height)
         thumb_y -= (thumb_height - video_height) / 2.0f;

      if (!xmb->use_ps3_layout)
      {
         float height_offset = xmb->icon_size * 0.35f;

         thumb_width         = left_thumbnail_margin_width;
         thumb_height        = thumb_width - (thumb_width / 4);
         scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
         scaled_thumb_height = thumb_height * thumbnail_scale_factor;
         thumb_x             = (thumb_width - scaled_thumb_width) / 2.0f;
         thumb_y             = video_height - thumbnail_margin_height_under - height_offset;
      }

      gfx_display_set_alpha(background_color, artwork_alpha);
      if (artwork_alpha > 0 &&
            ((xmb->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_AVAILABLE)
            || (xmb->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_PENDING)))
      {
         if (((video_info->menu.flags & VIDEO_MENU_FLAG_THUMBNAIL_BACKGROUND_ENABLE) ? true : false))
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_info->dims,
                  thumb_x,
                  thumb_y,
                  VIDEO_SCALE_PACK(scaled_thumb_width, scaled_thumb_height),
                  video_info->dims,
                  background_color,
                  NULL);

         gfx_thumbnail_draw(
               userdata,
               video_info->dims,
               &xmb->thumbnails.savestate,
               thumb_x,
               thumb_y,
               VIDEO_SCALE_PACK(scaled_thumb_width  > 0.0f ? (unsigned)scaled_thumb_width  : 0, scaled_thumb_height > 0.0f ? (unsigned)scaled_thumb_height : 0),
               GFX_THUMBNAIL_ALIGN_CENTRE,
               artwork_alpha, 1.0f, &thumbnail_shadow);
      }
      else if (artwork_alpha > 0)
      {
         /* Darken background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_info->dims,
               thumb_x,
               thumb_y,
               VIDEO_SCALE_PACK(scaled_thumb_width, scaled_thumb_height),
               video_info->dims,
               background_color,
               NULL);

         if (!(xmb->thumbnails.savestate.flags & GFX_THUMB_FLAG_BG_ONLY))
         {
            float saved_alpha = xmb_item_color[3];
            gfx_display_set_alpha(xmb_item_color, saved_alpha * artwork_alpha);
            xmb_draw_no_thumbnail_available(
                  xmb,
                  video_info,
                  p_disp,
                  userdata,
                  video_info->dims,
                  thumb_x,
                  thumb_y,
                  scaled_thumb_width,
                  scaled_thumb_height,
                  shadows_enable,
                  false,
                  xmb_item_color,
                  NULL);
            gfx_display_set_alpha(xmb_item_color, saved_alpha);
         }
      }
   }
   else if (xmb->fullscreen_thumbnails_available && !xmb->show_fullscreen_thumbnails
         && !menu_media_view(&xmb->media)->settings_preview)
   {
      float background_color[16] = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
      };
      float right_artwork_alpha = xmb_context_artwork_alpha(xmb, false);
      bool thumbnail_background = ((video_info->menu.flags & VIDEO_MENU_FLAG_THUMBNAIL_BACKGROUND_ENABLE) ? true : false);
      bool show_right_thumbnail = xmb_right_thumbnail_visible(xmb, menu_st->thumbnail_path_data);
      bool show_left_thumbnail = xmb_left_thumbnail_visible(xmb, menu_st->thumbnail_path_data);

      gfx_display_set_alpha(background_color, right_artwork_alpha);

      /* Check if we are using the proper PS3 layout,
       * or the aborted PSP layout */
      if (xmb->use_ps3_layout)
      {
         /* Check if user has selected vertically
          * stacked thumbnails */
         if (vertical_thumbnails)
         {
            if (!xmb->show_thumbnails || right_artwork_alpha <= 0)
               show_right_thumbnail = show_left_thumbnail = false;

            /* Right + left thumbnails, right side */
            if (show_right_thumbnail && show_left_thumbnail)
            {
               float thumb_width         = right_thumbnail_margin_width;
               float thumb_height        = (thumbnail_margin_height_full
                                         - (xmb->icon_size / 4.0f)) / 2.0f;
               float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
               float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
               float thumb_x             = right_thumbnail_margin_x
                                         + ((thumb_width - scaled_thumb_width) / 2.0f);
               float thumb_y_base        = xmb->margins_title_top
                                         + (xmb->icon_size / 4.0f);
               float thumb_y_offset      = (thumb_height - scaled_thumb_height) / 2.0f;
               float right_thumb_y       = thumb_y_base + thumb_y_offset;
               float left_thumb_y        = thumb_y_base + thumb_height + (xmb->icon_size / 8) + thumb_y_offset;

               /* Darken background */
               if (thumbnail_background)
               {
                  gfx_display_draw_quad(
                        p_disp,
                        userdata,
                        video_info->dims,
                        thumb_x,
                        right_thumb_y,
                        VIDEO_SCALE_PACK(scaled_thumb_width,
                              scaled_thumb_height),
                        video_info->dims,
                        background_color,
                        NULL);

                  gfx_display_draw_quad(
                        p_disp,
                        userdata,
                        video_info->dims,
                        thumb_x,
                        left_thumb_y,
                        VIDEO_SCALE_PACK(scaled_thumb_width,
                              scaled_thumb_height),
                        video_info->dims,
                        background_color,
                        NULL);
               }

               gfx_thumbnail_draw(
                     userdata,
                     video_info->dims,
                     &xmb->thumbnails.right,
                     thumb_x,
                     right_thumb_y,
                     VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                     GFX_THUMBNAIL_ALIGN_CENTRE,
                     right_artwork_alpha, 1.0f, &thumbnail_shadow);

               gfx_thumbnail_draw(
                     userdata,
                     video_info->dims,
                     &xmb->thumbnails.left,
                     thumb_x,
                     left_thumb_y,
                     VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                     GFX_THUMBNAIL_ALIGN_CENTRE,
                     right_artwork_alpha, 1.0f, &thumbnail_shadow);
            }
            /* Right *or* left, right side */
            else if (show_right_thumbnail || show_left_thumbnail)
            {
               float thumb_width         = right_thumbnail_margin_width;
               float thumb_height        = thumbnail_margin_height_under;
               float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
               float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
               float thumb_x             = right_thumbnail_margin_x
                                         + ((thumb_width - scaled_thumb_width) / 2.0f);
               float thumb_y             = xmb->margins_screen_top + (xmb->icon_size / 1.5f);

               if (thumbnail_background)
                  gfx_display_draw_quad(
                        p_disp,
                        userdata,
                        video_info->dims,
                        thumb_x,
                        thumb_y,
                        VIDEO_SCALE_PACK(scaled_thumb_width,
                              scaled_thumb_height),
                        video_info->dims,
                        background_color,
                        NULL);

               gfx_thumbnail_draw(
                     userdata,
                     video_info->dims,
                     (show_right_thumbnail) ? &xmb->thumbnails.right : &xmb->thumbnails.left,
                     thumb_x,
                     thumb_y,
                     VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                     (thumbnail_background) ? GFX_THUMBNAIL_ALIGN_CENTRE : GFX_THUMBNAIL_ALIGN_TOP,
                     right_artwork_alpha, 1.0f, &thumbnail_shadow);
            }
         }
         else
         {
            /* Right thumbnail, right side */
            if (show_right_thumbnail && right_artwork_alpha > 0)
            {
               float thumb_width         = right_thumbnail_margin_width;
               float thumb_height        = thumbnail_margin_height_under;
               float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
               float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
               float thumb_x             = right_thumbnail_margin_x
                                         + ((thumb_width - scaled_thumb_width) / 2.0f);
               float thumb_y             = xmb->margins_screen_top + (xmb->icon_size / 1.5f);

               if (thumbnail_background)
                  gfx_display_draw_quad(
                        p_disp,
                        userdata,
                        video_info->dims,
                        thumb_x,
                        thumb_y,
                        VIDEO_SCALE_PACK(scaled_thumb_width,
                              scaled_thumb_height),
                        video_info->dims,
                        background_color,
                        NULL);

               gfx_thumbnail_draw(
                     userdata,
                     video_info->dims,
                     &xmb->thumbnails.right,
                     thumb_x,
                     thumb_y,
                     VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                     (thumbnail_background) ? GFX_THUMBNAIL_ALIGN_CENTRE : GFX_THUMBNAIL_ALIGN_TOP,
                     right_artwork_alpha, 1.0f, &thumbnail_shadow);
            }

            /* Left thumbnail, left side */
            if (show_left_thumbnail)
            {
               bool icon_thumbnails      = video_info->menu.icon_thumbnails;
               uint8_t current_menu_icon = video_info->menu.xmb_current_menu_icon;
               float margins_title_min   = -(xmb->icon_size / 5.0f);
               float margins_title       = (xmb->margins_title_bottom < margins_title_min)
                     ? margins_title_min : xmb->margins_title_bottom;
               float height_offset       = (current_menu_icon != XMB_CURRENT_MENU_ICON_NORMAL && !icon_thumbnails)
                     ? 0 : xmb->icon_size * (icon_thumbnails ? 2.05f : 1.5f);
               float thumb_width         = left_thumbnail_margin_width;
               float thumb_height        = thumbnail_margin_height_under - margins_title - height_offset;
               float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
               float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
               float thumb_x             = left_thumbnail_margin_x
                                         + ((thumb_width - scaled_thumb_width) / 2.0f);
               float thumb_y             = xmb->margins_screen_top + height_offset + (xmb->icon_size / 1.5f);
               float artwork_alpha       = xmb_context_artwork_alpha(xmb, true);

               xmb_context_artwork_fit(xmb, video_info, &thumb_x, &thumb_y,
                     &scaled_thumb_width, &scaled_thumb_height);
               gfx_display_set_alpha(background_color, artwork_alpha);
               if (thumb_height > xmb->icon_size && scaled_thumb_width > 0 && scaled_thumb_height > 0)
               {
                  if (thumbnail_background)
                     gfx_display_draw_quad(
                           p_disp,
                           userdata,
                           video_info->dims,
                           thumb_x,
                           thumb_y,
                           VIDEO_SCALE_PACK(scaled_thumb_width,
                                 scaled_thumb_height),
                           video_info->dims,
                           background_color,
                           NULL);

                  gfx_thumbnail_draw(
                        userdata,
                        video_info->dims,
                        &xmb->thumbnails.left,
                        thumb_x,
                        thumb_y,
                        VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                        (thumbnail_background) ? GFX_THUMBNAIL_ALIGN_CENTRE : GFX_THUMBNAIL_ALIGN_TOP,
                        artwork_alpha, 1.0f, &thumbnail_shadow);
               }
            }
         }
      }
      /* This is the PSP layout - thumbnails are only
       * drawn on the left hand side
       * > If left thumbnail is available, show it
       * > If not, show right thumbnail instead
       *   (if available) */
      else if (show_right_thumbnail || show_left_thumbnail)
      {
         bool icon_thumbnails      = video_info->menu.icon_thumbnails;
         uint8_t current_menu_icon = video_info->menu.xmb_current_menu_icon;
         float margins_title_min   = -(xmb->icon_size / 5.0f);
         float margins_title       = (xmb->margins_title_bottom < margins_title_min)
               ? margins_title_min : xmb->margins_title_bottom;
         float height_offset       = (current_menu_icon != XMB_CURRENT_MENU_ICON_NORMAL && !icon_thumbnails)
               ? 0 : xmb->icon_size * (icon_thumbnails ? 1.25f : 1.25f);
         float thumb_width         = left_thumbnail_margin_width;
         float thumb_height        = thumbnail_margin_height_under - margins_title - height_offset;
         float scaled_thumb_width  = thumb_width * thumbnail_scale_factor;
         float scaled_thumb_height = thumb_height * thumbnail_scale_factor;
         float thumb_x             = (thumb_width - scaled_thumb_width) / 2.0f;
         float thumb_y             = xmb->margins_screen_top + height_offset + (xmb->icon_size / 1.5f);

         /* Very small thumbnails look ridiculous
          * > Impose a minimum size limit */
         if (thumb_height > xmb->icon_size)
         {
            if (thumbnail_background)
               gfx_display_draw_quad(
                     p_disp,
                     userdata,
                     video_info->dims,
                     thumb_x,
                     thumb_y,
                     VIDEO_SCALE_PACK(scaled_thumb_width, scaled_thumb_height),
                     video_info->dims,
                     background_color,
                     NULL);

            gfx_thumbnail_draw(
                  userdata,
                  video_info->dims,
                  (show_left_thumbnail) ? &xmb->thumbnails.left : &xmb->thumbnails.right,
                  thumb_x,
                  thumb_y,
                  VIDEO_SCALE_PACK((scaled_thumb_width  > 0.0f) ? (unsigned)scaled_thumb_width  : 0, (scaled_thumb_height > 0.0f) ? (unsigned)scaled_thumb_height : 0),
                  (thumbnail_background) ? GFX_THUMBNAIL_ALIGN_CENTRE : GFX_THUMBNAIL_ALIGN_TOP,
                  1.0f, 1.0f, &thumbnail_shadow);
         }
      }
   }

   gfx_display_blend_end(dispctx, userdata);

   /**************************/
   /* Draw thumbnails: END   */
   /**************************/
   xmb_draw_context_panel(xmb, video_info, shadows_enable, userdata,
         p_disp, selection_buf, selection, mymat);

   if (!menu_media_view(&xmb->media)->statusbars_hidden)
   {
      title_header_max_width = xmb_draw_status(xmb, video_info, shadows_enable,
            p_disp, userdata, &status, mymat);

      /* Title text */
      if (show_title_header)
      {
         gfx_animation_ctx_ticker_t ticker;
         gfx_animation_ctx_ticker_smooth_t ticker_smooth;
         char tmp[NAME_MAX_LENGTH];
         const char *title = *xmb->title_name_alt
               ? xmb->title_name_alt : xmb->title_name;
         size_t icon_len                =
               (  !xmb->assets_missing
               && video_info->menu.xmb_current_menu_icon == XMB_CURRENT_MENU_ICON_TITLE)
                     ? xmb->icon_size / 2.5f : 0;
         unsigned tmp_len               = (unsigned)MAX(0.0f, (float)video_width
                                        - xmb->margins_title_left
                                        - xmb->icon_size
                                        - icon_len
                                         - title_header_max_width);
         const char *draw_title = tmp;
         unsigned ticker_x_offset       = 0;
         bool use_smooth_ticker         = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
         enum gfx_animation_ticker_type menu_ticker_type
                                        = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;

         tmp[0] = '\0';

         /* Initial ticker configuration */
         if (use_smooth_ticker)
         {
            ticker_smooth.idx           = p_anim->ticker_pixel_idx;
            ticker_smooth.font          = xmb->font;
            ticker_smooth.font_scale    = 1.0f;
            ticker_smooth.type_enum     = menu_ticker_type;
            ticker_smooth.spacer        = NULL;
            ticker_smooth.selected      = true;
            ticker_smooth.x_offset      = &ticker_x_offset;
            ticker_smooth.dst_str_width = NULL;
         }
         else
         {
            ticker.idx                  = p_anim->ticker_idx;
            ticker.type_enum            = menu_ticker_type;
            ticker.spacer               = NULL;
            ticker.selected             = true;
         }

         if (use_smooth_ticker)
         {
            ticker_smooth.field_width = (unsigned)tmp_len;
            ticker_smooth.src_str     = title;
            ticker_smooth.dst_str     = tmp;
            ticker_smooth.dst_str_len = sizeof(tmp);

            if (ticker_smooth.src_str)
               gfx_animation_ticker_smooth_view(&ticker_smooth, &draw_title);
         }
         else
         {
            ticker.str                = title;
            ticker.s                  = tmp;
            ticker.s_len              = sizeof(tmp);
            ticker.len                = (unsigned)(tmp_len / MAX(1.0f, xmb->font_glyph_width));

            if (ticker.str)
               gfx_animation_ticker_view(&ticker, &draw_title);
         }

         xmb_draw_text(shadows_enable, xmb, video_info,
               draw_title,
               (float)ticker_x_offset + xmb->margins_title_left + icon_len,
               xmb->margins_title_top,
               1, 1, TEXT_ALIGN_LEFT,
               video_info->dims, xmb->font);
      }

      if (menu_core_enable)
      {
         int bar_height = xmb_action_bar_height(xmb, video_info->dims);
         menu_entries_get_core_title(title_msg, sizeof(title_msg));
         xmb_draw_text(shadows_enable, xmb, video_info,
               title_msg,
               xmb->margins_title_left,
               video_height - xmb->margins_title_bottom - bar_height,
               1, 1, TEXT_ALIGN_LEFT,
               video_info->dims, xmb->font);
      }
   }

   xmb_draw_action_bar(xmb, video_info, userdata, p_disp);
   xmb_draw_options_hint(xmb, video_info, userdata, p_disp, selection_buf, selection);

   /* Guard: bail if context was destroyed during the draw pass */
   if (ctx_gen != xmb->context_generation)
      goto ctx_destroyed;

   /* Restore horizontal animation ability after first toggle */
   if (xmb->is_first_frame)
      xmb->allow_horizontal_animation = true;

   /* First-frame init done — subsequent frames are normal.
    * Cleared after the last ctx-destroyed guard so that a context
    * death mid-frame leaves the flag set for the retry. */
   xmb->is_first_frame = false;

   /* Pick up a font rebuilt since the last frame before the next one
    * lays out with a stale width. */
   xmb_sync_wideglyph(xmb);

   if (xmb->font_bloom && xmb->font_bloom->renderer && xmb->font_bloom->renderer->flush)
      xmb->font_bloom->renderer->flush(video_info->dims, xmb->font_bloom->renderer_data);
   if (xmb->font && xmb->font->renderer && xmb->font->renderer->flush)
      xmb->font->renderer->flush(video_info->dims,
            xmb->font->renderer_data);
   if (xmb->font2 && xmb->font2->renderer && xmb->font2->renderer->flush)
      xmb->font2->renderer->flush(video_info->dims,
            xmb->font2->renderer_data);
   font_driver_bind_block(xmb->font, NULL);
   font_driver_bind_block(xmb->font2, NULL);
   font_driver_bind_block(xmb->font_bloom, NULL);

   if (xmb->main_editor.open)
      xmb_draw_main_editor(xmb, video_info, userdata, p_disp);

   /* Draw fullscreen thumbnails, if required */
   xmb_draw_fullscreen_thumbnails(
         xmb,
         p_anim,
         p_disp,
         userdata,
         video_info->dims,
         shadows_enable,
         color_theme,
         xmb_item_color,
         video_info, selection);
   xmb->media.animate_buttons = true;
   menu_media_controls_draw(&xmb->media, p_disp, userdata,
         video_info->dims, xmb->font2 ? xmb->font2 : xmb->font);
   if (menu_media_view(&xmb->media)->settings_preview)
   {
      unsigned preview_width = video_width / 4;
      unsigned preview_height = video_height / 2;
      gfx_thumbnail_t *preview = xmb->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         ? &xmb->thumbnails.right : &xmb->thumbnails.left;
      gfx_thumbnail_draw_shader(userdata, video_info->dims, preview,
            (float)(video_width - preview_width), (float)(video_height / 4),
            VIDEO_SCALE_PACK(preview_width, preview_height),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
   }

   if (!input_dialog_display_kb)
      menu_stick_preview_draw(p_disp, userdata, video_info->dims,
            video_width, video_height / 6, video_height * 5 / 6,
            video_height / 2, video_width / 5, NULL);
#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_visible() && !menu_pad_binding())
   {
      int w = VIDEO_SCALE_W(video_info->dims);
      int h = VIDEO_SCALE_H(video_info->dims);
      bool full = menu_pad_testing();
      if (full)
      {
         float bg[16] = COLOR_HEX_TO_FLOAT(0x22262C, 1.0f);
         gfx_display_draw_quad(p_disp, userdata, video_info->dims,
               0, 0, video_info->dims, video_info->dims, bg, NULL);
      }
      menu_pad_draw(p_disp, userdata, video_info->dims, xmb->font2 ? xmb->font2 : xmb->font,
            full ? 0 : w * 2 / 3, w, full ? 0 : h / 5, full ? h : h * 4 / 5);
   }
#endif
   if (input_dialog_display_kb)
   {
      const char *str             = menu_input_dialog_get_buffer();
      const char *label           = input_driver_text_entry_label();
      /* Unchanged since it was last wrapped: drawn from there */
      if (     xmb->box_wrap.len
            && menu_input_dialog_text_is(xmb->box_wrap.text,
               xmb->box_wrap.len, label, str))
         box                      = xmb->box_wrap.text;
      else
      {
         size_t _len              = strlcpy(msg, label, sizeof(msg) - 2);
         msg[  _len]              = '\n';
         msg[++_len]              = '\0';
         strlcpy(msg       + _len,
               (str && *str) ? str : " ",
               sizeof(msg) - _len);
      }
      render_background           = true;
      draw_caret                  = true;
   }

draw_confirmation:
   if (video_info->menu.msgbox)
   {
      box               = video_info->menu.msgbox;
      render_background = true;
      draw_caret        = false;
   }

   if (render_background)
   {
      float dark = MIN(xmb->alpha,
            (input_dialog_display_kb) ? 0.95f : 0.75f);
      /* Blurred, the dark layer is lighter and the driver lays it on
       * with the blur, so the screen is not drawn over twice */
      if (     dispctx
            && !(   video_info->menu.backdrop_blur
                 && gfx_display_draw_blur(p_disp, userdata,
                    video_info->dims, 0, 0, video_info->dims,
                    dark / 0.75f, dark * (xmb->use_ps3_layout
                       && !input_dialog_display_kb ? 0.85f : 0.6f))))
         xmb_draw_dark_layer(xmb, p_disp, dispctx,
               userdata, video_info->dims, dark);
#ifdef HAVE_REMOTE_RETROPAD
      if (menu_pad_binding())
         menu_pad_prompt(p_disp, userdata, video_info->dims, xmb->font);
      else
#endif
      if (xmb->font && *box)
         xmb_render_messagebox_internal(userdata, video_info, p_disp,
               dispctx,
               video_info->dims,
               xmb, box, draw_caret, mymat);
   }

   {
      menu_grid_palette_t palette;
      const float *gradient = xmb_gradient_ident(color_theme);
      palette.background = menu_grid_rgb(gradient + 8);
      palette.text       = FONT_COLOR_RGBA(video_info->menu.font_color_red,
            video_info->menu.font_color_green, video_info->menu.font_color_blue, 255) >> 8;
      palette.accent     = menu_grid_rgb(gradient);
      palette.check      = GFX_SURFACE_HANDLE(xmb->textures.list[XMB_TEXTURE_CHECKMARK]);
      menu_grid_gpu(p_disp, userdata, video_info->dims, MENU_GRID_XMB, xmb->font, &palette);
   }

   /* Cursor image */
   if (cursor_visible && xmb->show_mouse)
   {
      gfx_display_set_alpha(coord_white, MIN(xmb->alpha, 1.00f));
      gfx_display_draw_cursor(
            p_disp,
            userdata,
            video_info->dims,
            cursor_visible,
            &coord_white[0],
            xmb->cursor_size,
            tex_pointer,
            VIDEO_POS_X(xmb->pointer.pos),
            VIDEO_POS_Y(xmb->pointer.pos));
   }

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, false, true);

ctx_destroyed:
   ; /* no-op — reached if context was destroyed mid-frame */

   } /* end of texture snapshot scope */
   } /* end of local color array scope */
   } /* end of context generation scope */
}

static gfx_display_mesh_t *xmb_create_ribbon(void)
{
   gfx_display_mesh_desc_t desc;
   gfx_display_mesh_t *mesh;
   static const float rays[8][2] = {
      {0.0f, -1.0f}, {0.28f, -0.28f}, {1.0f, 0.0f}, {0.28f, 0.28f},
      {0.0f, 1.0f}, {-0.28f, 0.28f}, {-1.0f, 0.0f}, {-0.28f, -0.28f}
   };
   unsigned r, c, col, i = 0;
   desc.vertices     = NULL;
   desc.indices      = NULL;
   desc.vertex_count = XMB_RIBBON_VERTICES + GFX_DISPLAY_RIBBON_STAR_VERTICES;
   desc.index_count  = 0;
   desc.topology     = GFX_MESH_TRIANGLE_STRIP;
   desc.flags        = GFX_MESH_FLAG_POSITIONS;
   if (!(mesh = gfx_display_mesh_create(&desc)))
      return NULL;
   for (r = 0; r < XMB_RIBBON_ROWS - 1; r++)
      for (c = 0; c < XMB_RIBBON_COLS; c++)
      {
         col = r % 2 ? XMB_RIBBON_COLS - c - 1 : c;
         mesh->vertices[i].x = (float)col / (XMB_RIBBON_COLS - 1) * 2.0f - 1.0f;
         mesh->vertices[i].y = (float)r / (XMB_RIBBON_ROWS - 1) * 2.0f - 1.0f;
         mesh->vertices[i + 1].x = mesh->vertices[i].x;
         mesh->vertices[i + 1].y = (float)(r + 1) / (XMB_RIBBON_ROWS - 1) * 2.0f - 1.0f;
         i += 2;
      }
   for (r = 0; r < 48; r++)
   {
      if (!(r % 4))
      {
         for (c = 0; c < 8; c++)
         {
            unsigned next = (c + 1) % 8;
            /* Disconnect the fan triangles in the one shared strip. */
            mesh->vertices[i] = mesh->vertices[i - 1];
            mesh->vertices[i + 1].x = 0.0f;
            mesh->vertices[i + 1].y = 2.5f + 4.0f * r;
            mesh->vertices[i + 2] = mesh->vertices[i + 1];
            mesh->vertices[i + 3].x = rays[c][0];
            mesh->vertices[i + 3].y = 2.5f + 4.0f * r + rays[c][1] * 0.5f;
            mesh->vertices[i + 4].x = rays[next][0];
            mesh->vertices[i + 4].y = 2.5f + 4.0f * r + rays[next][1] * 0.5f;
            i += 5;
         }
         continue;
      }
      /* Repeated endpoints disconnect each billboard's strip. */
      mesh->vertices[i] = mesh->vertices[i - 1];
      mesh->vertices[i + 1].x = -1.0f;
      mesh->vertices[i + 1].y = 2.0f + 4.0f * r;
      mesh->vertices[i + 2] = mesh->vertices[i + 1];
      mesh->vertices[i + 3].x = -1.0f;
      mesh->vertices[i + 3].y = 3.0f + 4.0f * r;
      mesh->vertices[i + 4].x = 1.0f;
      mesh->vertices[i + 4].y = 2.0f + 4.0f * r;
      mesh->vertices[i + 5].x = 1.0f;
      mesh->vertices[i + 5].y = 3.0f + 4.0f * r;
      i += 6;
   }
   for (i = 0; i < mesh->vertex_count; i++)
   {
      mesh->positions[2 * i] = mesh->vertices[i].x;
      mesh->positions[2 * i + 1] = mesh->vertices[i].y;
   }
   return mesh;
}

static void xmb_menu_animation_update_time(
      float *ticker_pixel_increment,
      unsigned video_dims)
{
   xmb_handle_t *xmb   = NULL;
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;
   if (menu)
      if ((xmb = (xmb_handle_t*)menu->userdata))
         *(ticker_pixel_increment) *= xmb->last_scale_factor;
}

static float xmb_widget_base(unsigned dims)
{
   static unsigned last_dims;
   static float scale;

   if (dims != last_dims)
   {
      unsigned width  = VIDEO_SCALE_W(dims);
      unsigned height = VIDEO_SCALE_H(dims);
      scale = (float)(sqrt((double)(width * width + height * height))
            / DIAGONAL_PIXELS_1080P);
      last_dims = dims;
   }
   return scale;
}

static void *xmb_init(void **userdata, bool video_is_threaded)
{
   static const gfx_display_scale_policy_t policy = {
      NULL, xmb_widget_base, false
   };
   unsigned out_dims;
   int i;
   xmb_handle_t *xmb          = NULL;
   settings_t *settings       = config_get_ptr();
   gfx_animation_t *p_anim    = anim_get_ptr();
   gfx_display_t *p_disp      = disp_get_ptr();
   menu_handle_t *menu        = (menu_handle_t*)calloc(1, sizeof(*menu));
   struct menu_state *menu_st = menu_state_get_ptr();
   if (!menu)
      return NULL;

   out_dims = video_driver_get_output_dims();

   if (!(xmb = (xmb_handle_t*)calloc(1, sizeof(xmb_handle_t))))
   {
      free(menu);
      return NULL;
   }

   gfx_thumbnail_init_blank(&xmb->thumbnails.previous_picture);
   p_disp->scale_policy = &policy;

   /* Initialise last_{width,height} from the snapshot taken
    * above; xmb_frame will refresh these every render. */
   xmb->last_dims   = out_dims;

   xmb_init_scale_mod(xmb->scale_mod, settings->floats.menu_scale_factor * 100.0f);
   xmb->scale_cap = (settings->floats.menu_scale_factor > 1.0f)
         ? settings->floats.menu_scale_factor
         : 1.0f;

   *userdata                          = xmb;

   xmb->categories_active_idx         = 0;
   xmb->categories_active_idx_old     = 0;
   xmb->x                             = 0;
   xmb->categories_x_pos              = 0;
   xmb->depth                         = 1;
   xmb->old_depth                     = 1;
   xmb->alpha                         = 0.0f;
   xmb->alpha_list                    = 1.0f;
   xmb->is_first_frame                = true;

   xmb_refresh_system_tabs_list(xmb);

   for (i = 0; i < XMB_TAB_MAX_LENGTH; i++)
      xmb->tab_selection[i]           = NULL;

   menu_st->flags         &= ~MENU_ST_FLAG_PREVENT_POPULATE;

   /* TODO/FIXME - we don't use framebuffer at all
    * for XMB, we should refactor this dependency
    * away. */
   p_disp->framebuf_dims   = out_dims;

   xmb->horizontal_list.list        = NULL;
   xmb->horizontal_list.capacity    = 0;
   xmb->horizontal_list.size        = 0;

   xmb_init_horizontal_list(xmb);

#ifdef HAVE_SHADERPIPELINE
   xmb_effects_describe();
   {
      unsigned i;
      for (i = 0; i < XMB_EFFECT_COUNT; i++)
         xmb->effects[i] = gfx_display_effect_install(&xmb_effect_descs[i]);
   }
#endif

   /* Initialise screensaver */
   if (!(xmb->screensaver = menu_screensaver_init()))
      goto error;

   xmb->fullscreen_thumbnails_available       = false;
   xmb->show_fullscreen_thumbnails            = false;
   xmb->skip_thumbnail_reset                  = false;
   xmb->show_thumbnails                       = true;
   xmb->fullscreen_thumbnail_alpha            = 0.0f;
   xmb->fullscreen_thumbnail_selection        = 0;
   xmb->fullscreen_thumbnail_label[0]         = '\0';
   xmb->savestate_thumbnail_file_path[0]      = '\0';
   xmb->savestate_thumbnail_key = 0;

   xmb->thumbnails.pending                    = XMB_PENDING_THUMBNAIL_NONE;
   gfx_thumbnail_set_stream_delay(-1.0f);
   gfx_thumbnail_set_fade_duration(-1.0f);
   gfx_thumbnail_set_fade_missing(false);

   xmb->use_ps3_layout                        =
         xmb_use_ps3_layout(settings->uints.menu_xmb_layout, out_dims);
   xmb->last_use_ps3_layout                   = xmb->use_ps3_layout;
   xmb->last_scale_factor                     = xmb_get_scale_factor(
         settings->floats.menu_scale_factor,
         xmb->use_ps3_layout, VIDEO_SCALE_W(out_dims));
   xmb->margins_title                          = (float)settings->ints.menu_xmb_title_margin * 10.0f;
   xmb->last_margins_title                     = xmb->margins_title;
   xmb->margins_title_horizontal_offset        = (float)settings->ints.menu_xmb_title_margin_horizontal_offset * 10.0f;
   xmb->last_margins_title_horizontal_offset   = xmb->margins_title_horizontal_offset;

   p_anim->updatetime_cb                      = xmb_menu_animation_update_time;

   /* set word_wrap function pointer */
   xmb->word_wrap                             =
         msg_hash_get_wideglyph_str() ? word_wrap_wideglyph : word_wrap;

   return menu;

error:
   free(menu);

   menu_playlist_index_free(&xmb->playlist_node_index);
   xmb_free_list_nodes(&xmb->horizontal_list, false);
   menu_rows_deinitialize(&xmb->horizontal_list);
   return NULL;
}

/* The list's stills, and the tabs that draw them */
static void xmb_free_textures(xmb_handle_t *xmb)
{
   unsigned i;
   xmb_detach_mono_icons(xmb);
   xmb_free_playlist_art(xmb);
   menu_core_art_free(&xmb->core_art);
   while (xmb->mono_core_count)
      gfx_surface_free(xmb->mono_core_icons[--xmb->mono_core_count].surface);
   free(xmb->mono_core_icons);
   xmb->mono_core_icons = NULL;
   for (i = 0; i < XMB_TEXTURE_LAST; i++)
   {
      gfx_surface_free(xmb->textures.list[i]);
      xmb->textures.list[i] = NULL;
   }
   xmb->main_menu_node.icon              = NULL;
   xmb->settings_tab_node.icon           = NULL;
   xmb->history_tab_node.icon            = NULL;
   xmb->favorites_tab_node.icon          = NULL;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   xmb->images_tab_node.icon             = NULL;
#endif
   xmb->music_tab_node.icon              = NULL;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   xmb->video_tab_node.icon              = NULL;
#endif
   xmb->add_tab_node.icon                = NULL;
   xmb->contentless_cores_tab_node.icon  = NULL;
#if defined(HAVE_LIBRETRODB)
   xmb->explore_tab_node.icon            = NULL;
#endif
#ifdef HAVE_NETWORKING
   xmb->netplay_tab_node.icon            = NULL;
#endif
}

static void xmb_free(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (xmb)
   {
      uintptr_t tag = (uintptr_t)&xmb->submenu_progress;
      gfx_animation_kill_by_tag(&tag);
      xmb_context_clear(xmb);
      menu_media_controls_cancel(&xmb->media);
      menu_media_controls_free_extras(&xmb->media);
      xmb_free_textures(xmb);
      free(xmb->icon_paths);
      xmb_context_bg_destroy(xmb);

      menu_playlist_index_free(&xmb->playlist_node_index);
      xmb_free_list_nodes(&xmb->horizontal_list, false);
      menu_rows_deinitialize(&xmb->horizontal_list);

      video_coord_array_free(&xmb->raster_block.carr);
      video_coord_array_free(&xmb->raster_block2.carr);
      video_coord_array_free(&xmb->raster_block_bloom.carr);

      gfx_display_mesh_free(xmb->ribbon_mesh);
      xmb->ribbon_mesh = NULL;

      if (xmb->bg_file_path)
         free(xmb->bg_file_path);
      free(xmb->wrap_scratch);
      {
         unsigned i;
         for (i = 0; i < XMB_TAB_MAX_LENGTH; i++)
            free(xmb->tab_selection[i]);
      }

      menu_screensaver_free(xmb->screensaver);
   }

   /* Lists still holding nodes give them back later; the last one
    * back releases the pool */
   xmb_node_pool_release = true;
   xmb_node_pool_release_if_idle();
}

static void xmb_context_bg_destroy(xmb_handle_t *xmb)
{
   if (!xmb)
      return;

   gfx_surface_free(xmb->textures.bg);
   xmb->textures.bg = NULL;
}

static bool xmb_load_image(void *userdata, void *data,
      enum menu_image_type type)
{
   xmb_handle_t *xmb = (xmb_handle_t*)userdata;

   if (!xmb)
      return false;

   switch (type)
   {
      case MENU_IMAGE_WALLPAPER:
         /* Replaces the one up, once it is loaded */
         gfx_surface_take_image(gfx_surface_still(&xmb->textures.bg,
               gfx_display_texture_filter()),
               (struct texture_image*)data);
         break;
      case MENU_IMAGE_NONE:
      default:
         xmb_context_bg_destroy(xmb);
         break;
   }

   return true;
}

static void xmb_context_reset(void *data, bool is_threaded)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (xmb)
   {
      menu_button_textures_init();
      xmb_context_reset_internal(xmb, is_threaded,
            config_get_ptr()->uints.menu_xmb_theme);
      menu_media_icons_init(&xmb->media);
      menu_tile_icons_defer(&xmb->browser_icons, &xmb->media);
   }

   video_driver_monitor_reset();
}

static void xmb_navigation_clear(void *data, bool pending_push)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (!pending_push)
      xmb_selection_pointer_changed(xmb, true);
}

static void xmb_navigation_pointer_changed(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   xmb_selection_pointer_changed(xmb, true);
}

static void xmb_navigation_set(void *data, bool scroll)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   if (xmb->show_fullscreen_thumbnails && xmb->is_file_list
         && menu_media_selected_is_image(menu_state_get_ptr()))
   {
      gfx_thumbnail_t *picture = xmb->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE
            ? &xmb->thumbnails.left : &xmb->thumbnails.right;
      gfx_thumbnail_take_still(&xmb->thumbnails.previous_picture, picture);
   }
   else if (xmb->thumbnails.previous_picture.texture)
      gfx_thumbnail_reset(&xmb->thumbnails.previous_picture);
   xmb_selection_pointer_changed(xmb, scroll);
   if (xmb->show_fullscreen_thumbnails
         && (xmb->is_file_list || (xmb->is_playlist
               && menu_media_selected_in_history(menu_state_get_ptr())))
         && menu_media_open_selected_file(menu_state_get_ptr(),
               &xmb->thumbnails.left, &xmb->thumbnails.right,
               xmb->fullscreen_thumbnail_label,
               sizeof(xmb->fullscreen_thumbnail_label)))
      xmb->thumbnails.pending = XMB_PENDING_THUMBNAIL_NONE;
}

static void xmb_navigation_alphabet(void *data, size_t *unused)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;
   xmb_selection_pointer_changed(xmb, true);
}

static void xmb_list_insert(void *userdata,
      menu_rows_t *list,
      const char *path,
      const char *fullpath,
      const char *unused,
      size_t list_size,
      unsigned entry_type)
{
   int current                = 0;
   int i                      = (int)list_size;
   xmb_node_t *node           = NULL;
   xmb_handle_t *xmb          = (xmb_handle_t*)userdata;
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;

   if (!xmb || !list)
      return;

   if (!(node = (xmb_node_t*)list->list[i].userdata))
   {
      if (!(node = xmb_alloc_node()))
         return;
   }

   node->core_platform = 0;
   if (menu_core_art_row(entry_type))
      xmb->core_art.pending = true;
   current           = (int)selection;

   if (fullpath && *fullpath)
   {
      if (node->fullpath)
         menu_str_unref(node->fullpath);

      node->fullpath = menu_str_ref(fullpath);
   }

   node->alpha       = xmb->items_passive_alpha;
   node->zoom        = xmb->items_passive_zoom;
   node->label_alpha = node->alpha;
   node->y           = xmb_item_y(xmb, i, current);
   node->x           = 0;

   if (i == current)
   {
      node->alpha       = xmb->items_active_alpha;
      node->label_alpha = xmb->items_active_alpha;
      node->zoom        = xmb->items_active_alpha;
   }

   list->userdata_free    = xmb_free_node_cb;
   list->list[i].userdata = node;
}

static void xmb_list_clear(menu_rows_t *list)
{
   uintptr_t tag = (uintptr_t)list;

   gfx_animation_kill_by_tag(&tag);

   xmb_free_list_nodes(list, false);
}

static void xmb_list_free(menu_rows_t *list, size_t a, size_t b)
{
   xmb_list_clear(list);
}

static void xmb_cache_parent_icons(xmb_handle_t *xmb, const menu_rows_t *list,
      size_t selection, size_t depth)
{
   xmb_parent_icons_t *parent;
   size_t first, end, i;
   if (!xmb->use_ps3_layout || !depth || depth > ARRAY_SIZE(xmb->parent_icons)
         || xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr)
               != XMB_SYSTEM_TAB_SETTINGS)
      return;
   parent = &xmb->parent_icons[depth - 1];
   parent->count = 0;
   if (!list || selection >= list->size)
      return;
   first = selection > 4 ? selection - 4 : 0;
   end = MIN(list->size, first + ARRAY_SIZE(parent->icons));
   parent->selected = (unsigned)(selection - first);
   for (i = first; i < end; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)list->list[i].actiondata;
      xmb_parent_icon_t *icon = &parent->icons[parent->count++];
      icon->enum_idx = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      icon->type = list->list[i].type;
   }
}

static void xmb_list_cache(void *data, enum menu_list_type type,
      unsigned action)
{
   size_t stack_size, list_size;
   xmb_handle_t *xmb          = (xmb_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_list, 0);
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t selection           = menu_st->selection_ptr;
   unsigned horizontal_list_size = (xmb->show_playlist_tabs)
         ? (unsigned)xmb_list_get_size(xmb, MENU_LIST_HORIZONTAL)
         : 0;

   if (!xmb)
      return;

   /* Check whether to enable the horizontal animation. */
   if (xmb->allow_horizontal_animation)
   {
      unsigned first;

      /* FIXME: this shouldn't be happening at all */
      if (selection >= selection_buf->size)
         selection = selection_buf->size ? selection_buf->size - 1 : 0;

      xmb_calculate_visible_range(xmb, 0, selection_buf->size,
            (unsigned)selection, &first, NULL);
      xmb->selection_ptr_old = selection - first;
   }
   else
      xmb->selection_ptr_old = selection;

   list_size = xmb->system_tab_end + horizontal_list_size;

   switch (type)
   {
      case MENU_LIST_PLAIN:
         xmb_cache_parent_icons(xmb, selection_buf, selection,
               MENU_LIST_GET_STACK_SIZE(menu_list, 0));
         break;
      case MENU_LIST_HORIZONTAL:
         {
            uintptr_t tag = (uintptr_t)&xmb->submenu_progress;
            unsigned i;
            gfx_animation_kill_by_tag(&tag);
            xmb->submenu_progress = 1;
            xmb->submenu_from_depth = 0;
            xmb->submenu_reversing = false;
            for (i = 0; i < ARRAY_SIZE(xmb->parent_icons); i++)
               xmb->parent_icons[i].count = 0;
         }
         xmb->categories_selection_ptr_old = xmb->categories_selection_ptr;

         xmb_tab_remember_selection(xmb, selection_buf, selection);

         switch (action)
         {
            case MENU_ACTION_LEFT:
               if (xmb->categories_selection_ptr == 0)
               {
                  xmb->categories_selection_ptr = list_size;
                  xmb->categories_active_idx    = (unsigned)(list_size - 1);
               }
               else
                  xmb->categories_selection_ptr--;
               break;
            default:
               if (xmb->categories_selection_ptr == list_size)
               {
                  xmb->categories_selection_ptr = 0;
                  xmb->categories_active_idx    = 1;
               }
               else
                  xmb->categories_selection_ptr++;
               break;
         }

         stack_size = menu_stack ? menu_stack->size : 0;

         /* Relabelling needs an entry to relabel: with an empty stack,
          * stack_size - 1 indexes SIZE_MAX and the free below releases
          * whatever that read returns. Nothing else in this case
          * depends on the relabel, so leave the switch. */
         if (stack_size < 1)
            break;

         switch (xmb_get_system_tab(xmb, (unsigned)xmb->categories_selection_ptr))
         {
            case XMB_SYSTEM_TAB_MAIN:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_MAIN_MENU_STR);
               menu_stack->list[stack_size - 1].type  = MENU_SETTINGS;
               break;
            case XMB_SYSTEM_TAB_SETTINGS:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_SETTINGS_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_SETTINGS_TAB;
               break;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
            case XMB_SYSTEM_TAB_IMAGES:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_IMAGES_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_IMAGES_TAB;
               break;
#endif
            case XMB_SYSTEM_TAB_MUSIC:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_MUSIC_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_MUSIC_TAB;
               break;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            case XMB_SYSTEM_TAB_VIDEO:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_VIDEO_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_VIDEO_TAB;
               break;
#endif
            case XMB_SYSTEM_TAB_HISTORY:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_HISTORY_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_HISTORY_TAB;
               break;
            case XMB_SYSTEM_TAB_FAVORITES:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_FAVORITES_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_FAVORITES_TAB;
               break;
#ifdef HAVE_NETWORKING
            case XMB_SYSTEM_TAB_NETPLAY:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_NETPLAY_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_NETPLAY_TAB;
               break;
#endif
            case XMB_SYSTEM_TAB_ADD:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_ADD_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_ADD_TAB;
               break;
#if defined(HAVE_LIBRETRODB)
            case XMB_SYSTEM_TAB_EXPLORE:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_EXPLORE_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_EXPLORE_TAB;
               break;
#endif
            case XMB_SYSTEM_TAB_CONTENTLESS_CORES:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR);
               menu_stack->list[stack_size - 1].type  = MENU_CONTENTLESS_CORES_TAB;
               break;
            default:
               menu_rows_set_label_at_offset(menu_stack, stack_size - 1, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR);
               menu_stack->list[stack_size - 1].type  = MENU_SETTING_HORIZONTAL_MENU;
               break;
         }
         break;
      default:
         break;
   }
}

static void xmb_context_destroy(void *data)
{
   xmb_handle_t *xmb = (xmb_handle_t*)data;

   if (!xmb)
      return;

   /* Signal the render path to stop using textures/fonts.
    * Under threaded video, xmb_frame() may be mid-render on
    * the video thread when this runs on the main thread. */
   menu_tile_icons_free(&xmb->browser_icons);
   menu_media_icons_free(&xmb->media);
   menu_media_controls_context_reset(&xmb->media, true);
   xmb->context_generation++;
   menu_button_textures_free();

   xmb_free_textures(xmb);

   xmb_unload_thumbnail_textures(xmb);
   xmb_unload_icon_thumbnail_textures(xmb);

   /* The matching xmb_context_reset_internal will synchronously repopulate
    * dynamic icons on a playlist. Clear any pending deferred flag so
    * xmb_render does not fire between destroy and reset, which would walk
    * the selection list with already-reset thumbnail state only to have
    * it wiped and redone by the reset. */
   xmb->pending_dynamic_icons_repopulate = false;

   xmb_context_destroy_horizontal_list(xmb);
   xmb_context_bg_destroy(xmb);

   font_driver_free(xmb->font);
   xmb->font  = NULL;
   font_driver_free(xmb->font2);
   xmb->font2 = NULL;
   font_driver_free(xmb->font_bloom);
   xmb->font_bloom = NULL;

   menu_screensaver_context_destroy(xmb->screensaver);
}

static void xmb_toggle(void *userdata, bool menu_on)
{
   xmb_handle_t *xmb          = (xmb_handle_t*)userdata;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!xmb)
      return;

   /* Reset */
   xmb->alpha_list = 1.0f;

   if (!menu_on)
   {
      xmb->alpha = 0;
      return;
   }

   xmb_action_bar_activity(xmb);

   /* Have to reset this, otherwise savestate
    * thumbnail won't update after selecting
    * 'save state' option */
   if (xmb->is_quick_menu)
   {
      gfx_thumbnail_reset(&xmb->thumbnails.savestate);
      xmb_update_savestate_thumbnail_path(xmb, (unsigned)menu_st->selection_ptr);
      xmb_update_savestate_thumbnail_image(xmb);

      if (xmb->libretro_running)
         xmb->fullscreen_thumbnails_available = false;
   }

   if (MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      menu_st->flags         &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   else
      menu_st->flags         |=  MENU_ST_FLAG_PREVENT_POPULATE;

   /* Prevent initial jumping with startup page and CLI launch */
   if (xmb->is_first_frame)
      xmb->allow_horizontal_animation = false;

   xmb_toggle_horizontal_list(xmb);

   xmb->alpha = xmb->items_active_alpha;
}

static int xmb_deferred_push_content_actions(menu_displaylist_info_t *info)
{
   settings_t *settings = config_get_ptr();

   if (!menu_displaylist_ctl(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS, info, settings))
      return -1;

   menu_displaylist_process(info);
   menu_displaylist_info_free(info);

   return 0;
}

static int xmb_list_bind_init_compare_label(menu_file_list_cbs_t *cbs)
{
   if (cbs && cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_CONTENT_ACTIONS:
            cbs->action_deferred_push = xmb_deferred_push_content_actions;
            break;
         default:
            return -1;
      }
   }

   return 0;
}

static int xmb_list_bind_init(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (xmb_list_bind_init_compare_label(cbs) == 0)
      return 0;

   return -1;
}

static int xmb_list_push(void *data, void *userdata,
      menu_displaylist_info_t *info, unsigned type)
{
   switch (type)
   {
      case DISPLAYLIST_MENU_SETTINGS_LIST:
      {
         xmb_handle_t *xmb    = (xmb_handle_t*)userdata;
         xmb_update_dynamic_wallpaper(xmb, false);
         break;
      }
   }

   /* Use common lists for all drivers */
   return -1;
}

static bool xmb_menu_init_list(void *data)
{
   menu_displaylist_info_t info;

   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_list, 0);
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);

   menu_displaylist_info_init(&info);

   info.label                 = strdup(MENU_ENUM_LABEL_MAIN_MENU_STR);
   info.type_default          = FILE_TYPE_PLAIN;
   info.enum_idx              = MENU_ENUM_LABEL_MAIN_MENU;

   menu_entries_append(menu_stack, info.path,
         info.label,
         MENU_ENUM_LABEL_MAIN_MENU,
         info.type, info.flags, 0, NULL);

   info.list                  = selection_buf;

   if (!menu_displaylist_ctl(DISPLAYLIST_MAIN_MENU, &info, settings))
      goto error;

   info.flags                |= MD_FLAG_NEED_PUSH;

   if (!menu_displaylist_process(&info))
      goto error;

   menu_displaylist_info_free(&info);
   return true;

error:
   menu_displaylist_info_free(&info);
   return false;
}

static int xmb_pointer_down(void *userdata,
      unsigned x, unsigned y,
      unsigned ptr, menu_file_list_cbs_t *cbs,
      struct menu_row_view *entry, unsigned action)
{
   xmb_handle_t *xmb = (xmb_handle_t*)userdata;

   if (!xmb)
      return -1;

   xmb->pointer_bar_action = MENU_ACTION_NOOP;
   xmb->context_press_active = false;
   if (xmb->main_editor.open)
   {
      menu_main_editor_t *e = &xmb->main_editor;
      e->press = menu_main_hit(e, x, y);
      e->arrow = menu_main_arrow(e, x);
      e->dragged = false;
      return 0;
   }

   if (xmb->show_fullscreen_thumbnails && xmb->media.controls.target.user)
   {
      menu_media_controls_press(&xmb->media, (int)x, (int)y,
            menu_driver_get_current_time());
      return 0;
   }

   {
      xmb_action_bar_t bar;
      bool visible = xmb_action_bar_visible(xmb);
      xmb->controls_input = 2;
      if (xmb_action_bar_pointer_intent(xmb, xmb->last_dims, x, y))
         xmb_action_bar_activity(xmb);
      xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
      if (bar.count && (int)y >= bar.y)
      {
         xmb->drag_mode = XMB_DRAG_NONE;
         if (visible && x < VIDEO_SCALE_W(xmb->last_dims))
            xmb->pointer_bar_action = bar.actions[
                  x * bar.count / VIDEO_SCALE_W(xmb->last_dims)];
         return 0;
      }
   }

   if (xmb->context_active)
   {
      if (xmb->context_closing)
      {
         menu_state_get_ptr()->input_state.select_inhibit = true;
         return 0;
      }
      xmb->context_press_active = true;
      xmb->drag_start_selection = menu_state_get_ptr()->selection_ptr;
      xmb->drag_start_x = (float)x;
      xmb->drag_start_y = (float)y;
      xmb->drag_mode = XMB_DRAG_NONE;
      return 0;
   }

   /* Initialize drag detection */
   xmb->drag_mode = XMB_DRAG_DETECTING;
   xmb->drag_start_x = (float)x;
   xmb->drag_start_y = (float)y;
   xmb->categories_drag_start_pos = xmb->categories_x_pos;
   xmb->drag_start_selection = menu_state_get_ptr()->selection_ptr;

   return 0;
}

static int xmb_pointer_up(void *userdata,
      unsigned x, unsigned y, unsigned ptr,
      enum menu_input_pointer_gesture gesture,
      menu_file_list_cbs_t *cbs,
      struct menu_row_view *entry, unsigned action)
{
   unsigned width;
   unsigned height;
   int16_t margin_top;
   int16_t margin_left;
   int16_t margin_right;
   xmb_handle_t *xmb          = (xmb_handle_t*)userdata;
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;
   menu_list_t *menu_list     = menu_st->entries.list;
   unsigned end               = (unsigned)MENU_LIST_GET_SELECTION(menu_list, 0)->size;
   bool browser               = MENU_LIST_GET_SELECTION(menu_list, 0)->browser_sortable;
   bool missed_press          = false;
   bool context_press;

   if (!xmb)
      return -1;

   if (xmb->main_editor.open)
   {
      menu_main_release(&xmb->main_editor, x, y);
      menu_st->input_state.pointer.y_accel = 0;
      return 0;
   }
   context_press = xmb->context_press_active;
   xmb->context_press_active = false;

   if (xmb->show_fullscreen_thumbnails
         && menu_media_controls_release(&xmb->media, x, y,
            menu_driver_get_current_time()))
   {
      menu_st->input_state.pointer.y_accel = 0.0f;
      return 0;
   }

   /* If fullscreen thumbnail view is enabled,
    * all input will disable it and otherwise
    * be ignored */
   if (xmb->show_fullscreen_thumbnails)
   {
      xmb_hide_fullscreen_thumbnails(xmb, true);
      return 0;
   }

   /* Handle snap animation if we were dragging */
   if (xmb->drag_mode == XMB_DRAG_HORIZONTAL || xmb->drag_mode == XMB_DRAG_VERTICAL)
   {
      /* Snap horizontal scrolling to final category position */
      if (xmb->drag_mode == XMB_DRAG_HORIZONTAL && xmb->show_horizontal_list)
      {
         settings_t *settings      = config_get_ptr();
         bool horizontal_animation = settings->bools.menu_horizontal_animation;
         float target_x            = xmb->icon_spacing_horizontal * -(float)xmb->categories_selection_ptr;

         /* Animate to exact category position */
         if (horizontal_animation)
         {
            gfx_animation_ctx_entry_t anim_entry;
            uintptr_t cat_tag       = (uintptr_t)&xmb->categories_x_pos;

            anim_entry.duration     = XMB_DELAY;
            anim_entry.target_value = target_x;
            anim_entry.subject      = &xmb->categories_x_pos;
            anim_entry.easing_enum  = EASING_OUT_QUAD;
            anim_entry.tag          = cat_tag;
            anim_entry.cb           = NULL;

            /* See xmb_list_switch for the rationale — same unique-tag
             * kill-before-push pattern so drag-release doesn't stack
             * a tween on top of an in-flight tab-switch tween. */
            gfx_animation_kill_by_tag(&cat_tag);

            if (anim_entry.subject)
               gfx_animation_push(&anim_entry);
         }
         else
         {
            uintptr_t cat_tag       = (uintptr_t)&xmb->categories_x_pos;
            gfx_animation_kill_by_tag(&cat_tag);
            xmb->categories_x_pos = target_x;
         }
      }

      xmb->drag_mode = XMB_DRAG_NONE;
      return 0;
   }

   width        = VIDEO_SCALE_W(xmb->last_dims);
   height       = VIDEO_SCALE_H(xmb->last_dims);
   margin_top   = (int16_t)xmb->margins_screen_top;
   margin_left  = (int16_t)xmb->margins_screen_left;
   margin_right = (int16_t)((float)width - xmb->margins_screen_left);

   {
      xmb_action_bar_t bar;
      enum menu_action pressed = xmb->pointer_bar_action;
      xmb->pointer_bar_action = MENU_ACTION_NOOP;
      xmb->controls_input = 2;
      if (xmb_action_bar_pointer_intent(xmb, xmb->last_dims, x, y))
         xmb_action_bar_activity(xmb);
      xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
      if (bar.count && (int)y >= bar.y)
      {
         if ((gesture == MENU_INPUT_GESTURE_TAP
                  || gesture == MENU_INPUT_GESTURE_SHORT_PRESS) && x < width)
         {
            unsigned button = x * bar.count / width;
            if (pressed == bar.actions[button])
            {
               if (pressed == MENU_ACTION_INFO)
                  return generic_menu_entry_action(xmb, entry, selection, pressed);
               return xmb_pointer_entry_action(xmb, entry, selection, pressed);
            }
         }
         return 0;
      }
      if (pressed != MENU_ACTION_NOOP)
         return 0;
   }

   if (xmb->context_active)
   {
      int direction = context_press ? xmb_context_scroll_direction(xmb,
            xmb->last_dims, selection, end, (int)xmb->drag_start_x,
            (int)xmb->drag_start_y, (int)x, (int)y, gesture) : 0;
      if (xmb->context_closing)
         return 0;
      if (direction)
      {
         if (xmb_context_scroll(xmb, xmb->last_dims, end, direction,
                  &menu_st->selection_ptr))
         {
            menu_st->input_state.ptr = (unsigned)menu_st->selection_ptr;
            xmb->context_pointer_pos = VIDEO_POS_PACK(x, y);
         }
         return 0;
      }
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
      {
         xmb_context_layout_t layout;
         size_t hit = xmb_context_hit(xmb, xmb->last_dims, selection, end, (int)x, (int)y);
         xmb_context_layout(xmb, xmb->last_dims, selection, &layout);
         if ((int)x < layout.x)
            return xmb_pointer_entry_action(xmb, entry, selection, MENU_ACTION_CANCEL);
         if (context_press && selection == xmb->drag_start_selection && hit != SIZE_MAX
               && hit == xmb_context_hit(xmb, xmb->last_dims, selection, end,
                  (int)xmb->drag_start_x, (int)xmb->drag_start_y))
         {
            struct menu_row_view *target = &xmb->render_entry;
            menu_st->selection_ptr = hit;
            MENU_ENTRY_INITIALIZE((*target));
            menu_entry_get(target, 0, hit, NULL, true);
            return xmb_pointer_entry_action(xmb, target, hit, MENU_ACTION_OK);
         }
      }
      return 0;
   }

   /* A short movement can cross a row edge before drag detection
    * locks. Match the press against the same row as the release. */
   if (xmb->drag_mode == XMB_DRAG_DETECTING && (browser || menu_settings_search_active()))
   {
      xmb->drag_mode = XMB_DRAG_NONE;
      missed_press = ptr >= end || selection != xmb->drag_start_selection ||
            xmb->drag_start_x <= margin_left || xmb->drag_start_x >= margin_right ||
            !xmb_row_contains_y(xmb, ptr, selection, (int)xmb->drag_start_y);
      /* Hover testing scans in list order. Where neighbouring hit
       * boxes overlap, the earlier row owns the press. */
      if (!missed_press && ptr > 0 &&
          xmb_row_contains_y(xmb, ptr - 1, selection, (int)xmb->drag_start_y))
         missed_press = true;
   }

   /* A horizontal swipe in a submenu edits the focused setting.
    * Do not apply a swipe over another row to that setting. */
   if (xmb->depth > 1 && (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT ||
            gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT)
         && menu_settings_search_active()
         && (missed_press || ptr >= end || ptr != selection || (int)x <= margin_left ||
            (int)x >= margin_right || !xmb_row_contains_y(xmb, ptr, selection, (int)y)))
      return 0;

   switch (gesture)
   {
      case MENU_INPUT_GESTURE_TAP:
      case MENU_INPUT_GESTURE_SHORT_PRESS:
         /* Switch tabs */
         if (xmb->depth == 1)
         {
            if (     (int)y >= margin_top - (xmb->icon_size + xmb->icon_spacing_vertical) / 2
                  && (int)y <= margin_top + (xmb->icon_size + xmb->icon_spacing_vertical) / 2)
            {
               int current_tab_x = margin_left + xmb->icon_spacing_horizontal;
               int tab_delta     = floor(((int)x - current_tab_x + (xmb->icon_spacing_horizontal / 2)) / xmb->icon_spacing_horizontal);

               if (tab_delta)
               {
                  int i          = 0;
                  struct menu_row_view *tab_entry = &xmb->render_entry;
                  MENU_ENTRY_INITIALIZE((*tab_entry));
                  menu_entry_get(tab_entry, 0, menu_st->selection_ptr, NULL, true);

                  /* Icon animations get stuck if they happen too fast,
                   * therefore allow it only on the last action */
                  xmb->allow_horizontal_animation = false;
                  /* Prevent dynamic wallpaper flashing during jump */
                  xmb->allow_dynamic_wallpaper    = false;

                  if (tab_delta < 0)
                  {
                     for (i = tab_delta; i < 0; i++)
                        xmb_pointer_entry_action(xmb,
                              tab_entry, menu_st->selection_ptr, MENU_ACTION_LEFT);
                  }
                  else
                  {
                     for (i = 0; i < tab_delta; i++)
                        xmb_pointer_entry_action(xmb,
                              tab_entry, menu_st->selection_ptr, MENU_ACTION_RIGHT);
                  }

                  xmb->allow_horizontal_animation = true;
                  xmb->allow_dynamic_wallpaper    = true;
               }

               return MENU_ACTION_NOOP;
            }
         }

         if ((int)x >= margin_left && (int)x <= margin_right && ptr < end)
         {
            /* The last hovered index survives a miss between rows. */
            if (browser || menu_settings_search_active())
            {
               if (missed_press || !xmb_row_contains_y(xmb, ptr, selection, (int)y))
                  break;
               entry = &xmb->render_entry;
               MENU_ENTRY_INITIALIZE((*entry));
               menu_entry_get(entry, 0, ptr, NULL, true);
            }
            menu_st->selection_ptr = ptr;
            xmb_navigation_set(xmb, false);
            return xmb_pointer_entry_action(xmb, entry, ptr,
                  xmb->is_playlist && menu_entries_get_type(ptr) == FILE_TYPE_RPL_ENTRY
                  ? MENU_ACTION_OK : MENU_ACTION_SELECT);
         }
         break;
      case MENU_INPUT_GESTURE_LONG_PRESS:
         if (ptr < end && ptr == selection)
         {
            if (xmb->is_playlist && entry->type == FILE_TYPE_RPL_ENTRY)
               return xmb_pointer_entry_action(xmb, entry, selection, MENU_ACTION_SELECT);
            return generic_menu_entry_action(xmb, entry, selection, MENU_ACTION_INFO);
         }
         break;
      case MENU_INPUT_GESTURE_SWIPE_LEFT:
         /* Navigate left
          * Note: At the top level, navigating left
          * means switching to the 'next' horizontal list,
          * which is actually a movement to the *right* */
         if ((int)y > margin_top)
            xmb_pointer_entry_action(xmb, entry, selection,
                  (xmb->depth == 1) ? MENU_ACTION_RIGHT : MENU_ACTION_LEFT);
         break;
      case MENU_INPUT_GESTURE_SWIPE_RIGHT:
         /* Navigate right
          * Note: At the top level, navigating right
          * means switching to the 'previous' horizontal list,
          * which is actually a movement to the *left* */
         if ((int)y > margin_top)
            xmb_pointer_entry_action(xmb, entry, selection,
                  (xmb->depth == 1) ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
         break;
      case MENU_INPUT_GESTURE_SWIPE_UP:
         /* Swipe up in left margin: ascend alphabet */
         if ((int)x < margin_left)
            xmb_pointer_entry_action(xmb, entry, selection, MENU_ACTION_SCROLL_DOWN);
         else if ((int)x < margin_right)
         {
            /* Swipe up between left and right margins:
             * move selection pointer down by 1 'page' */
            unsigned last = (unsigned)end;
            if (height)
               xmb_calculate_visible_range(xmb, height, end,
                     (unsigned)selection, NULL, &last);

            if (last < end)
            {
               menu_st->selection_ptr = (size_t)last;
               xmb_navigation_set(xmb, true);
            }
            else
            {
               size_t menu_list_size  = menu_st->entries.list
                  ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size : 0;
               size_t new_selection   = menu_list_size - 1;
               menu_st->selection_ptr = new_selection;

               if (menu_st->driver_ctx->navigation_set_last)
                  menu_st->driver_ctx->navigation_set_last(menu_st->userdata);
            }
         }
         break;
      case MENU_INPUT_GESTURE_SWIPE_DOWN:
         /* Swipe down in left margin: descend alphabet */
         if ((int)x < margin_left)
            xmb_pointer_entry_action(xmb,
                  entry, selection, MENU_ACTION_SCROLL_UP);
         else if ((int)x < margin_right)
         {
            /* Swipe down between left and right margins:
             * move selection pointer up by 1 'page' */
            unsigned bottom_idx = (unsigned)selection + 1;
            size_t new_idx      = 0;
            size_t step         = 0;

            /* Determine index of entry at bottom of screen
             * Note: cannot use xmb_calculate_visible_range()
             * here because there may not be sufficient entries
             * to reach the bottom of the screen - i.e. we just
             * want an index offset to subtract from the current
             * selection... */
            for (;;)
            {
               float top = xmb_item_y(xmb, bottom_idx, selection) + xmb->margins_screen_top;

               if (top > height)
               {
                  /* Since this checks the top position, the
                   * final index is always 1 greater than it
                   * should be... */
                  bottom_idx--;
                  break;
               }

               bottom_idx++;
            }

            if (bottom_idx >= selection)
               step     = bottom_idx - selection;
            if (selection > step)
               new_idx  = selection - step;

            if (new_idx > 0)
            {
               menu_st->selection_ptr = new_idx;
               xmb_navigation_set(xmb, true);
            }
            else
            {
               bool pending_push = false;
               menu_driver_ctl(MENU_NAVIGATION_CTL_CLEAR, &pending_push);
            }
         }
         break;
      default:
         /* Ignore input */
         break;
   }

   return 0;
}

menu_ctx_driver_t menu_ctx_xmb = {
   NULL,
   NULL,                         /* render_messagebox */
   xmb_render,
   xmb_frame,
   xmb_init,
   xmb_free,
   xmb_context_reset,
   xmb_context_destroy,
   xmb_populate_entries,
   xmb_toggle,
   xmb_navigation_clear,
   NULL, /*xmb_navigation_pointer_changed,*/ /* Note:
                                                navigation_set() is called each time
                                                navigation_increment/decrement() */
   NULL, /*xmb_navigation_pointer_changed,*/ /* is called, so linking these just duplicates work... */
   xmb_navigation_set,
   xmb_navigation_pointer_changed,
   xmb_navigation_alphabet,
   xmb_navigation_alphabet,
   xmb_menu_init_list,
   xmb_list_insert,
   NULL,
   xmb_list_free,
   xmb_list_clear,
   xmb_list_cache,
   xmb_list_push,
   xmb_list_get_selection,
   xmb_list_get_size,
   xmb_list_get_entry,
   NULL,
   xmb_list_bind_init,
   xmb_load_image,
   "xmb",
   xmb_environ,
   NULL,
   xmb_update_thumbnail_image,
   xmb_refresh_thumbnail_image,
   xmb_set_thumbnail_content,
   gfx_display_osk_ptr_at_pos,
   xmb_osk_pointer_over_textbox,
   xmb_update_savestate_thumbnail_path,
   xmb_update_savestate_thumbnail_image,
   xmb_pointer_down,
   xmb_pointer_up,
   xmb_menu_entry_action
};
