/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2018      - Alfredo Monclús
 *  Copyright (C) 2018-2020 - natinusala
 *  Copyright (C) 2019      - Patrick Scheurenbrand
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

#include <limits.h>
#include <memory/mempool.h>
#include <retro_miscellaneous.h>
#include <retro_inline.h>
#include <retro_atomic.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <file/file_path.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <formats/image.h>
#include <math/float_minmax.h>
#include "../menu_playlist_index.h"
#include <queues/task_queue.h>
#include <retro_math.h>
#include <math.h>

#include "../../gfx/gfx_surface.h"
#include "../../gfx/video_thread_wrapper.h"
#include "../menu_cbs.h"
#include "../menu_driver.h"
#include "../menu_value_color.h"
#include "../../gfx/gfx_media_title.h"
#include "../menu_media_controls.h"
#include "../../frontend/clipboard.h"
#include "../menu_media_browser.h"
#include "../menu_str.h"
#include "../menu_screensaver.h"
#include "ozone_color_themes.h"

#include "../../msg_hash_lbl_str.h"
#include "../../gfx/gfx_animation.h"
#include "../../gfx/gfx_display.h"
#include "../../gfx/gfx_thumbnail.h"
#ifdef HAVE_GFX_WIDGETS
#include "../../gfx/gfx_widgets.h"
#endif
#include "../../gfx/gfx_thumbnail_results.h"
#include <streams/file_stream.h>
#include <streams/image_texture_file.h>

#include "../../config.def.h"
#include "../../configuration.h"

#ifdef HAVE_ACCESSIBILITY
#include "../../accessibility.h"
#endif
#include "../../paths.h"
#include <file/config_file.h>
#include "../../content.h"
#include "../../core_info.h"
#include "../../defaults.h"
#include "../../file_path_special.h"
#include "../../runtime_file.h"
#include "../../input/input_osk.h"

#ifdef HAVE_AUDIOMIXER
#include "../../audio/audio_driver.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../../cheevos/cheevos_menu.h"
#endif

#include <compat/strl.h>
#include <compat/strcasestr.h>

/* Without threads the theme producer and consumer run serially. */
#if !defined(RETRO_ATOMIC_HAS_PTR) && !defined(HAVE_THREADS)
typedef void *ozone_ptr_t;
#define ozone_ptr_init(p, v) (*(p) = (v))
#define ozone_store_release_ptr(p, v) (*(p) = (v))
#define ozone_load_acquire_ptr(p) (*(p))
static void *ozone_exchange_ptr(ozone_ptr_t *p, void *value)
{
   void *old = *p;
   *p = value;
   return old;
}
#else
typedef retro_atomic_ptr_t ozone_ptr_t;
#define ozone_ptr_init retro_atomic_ptr_init
#define ozone_store_release_ptr retro_atomic_store_release_ptr
#define ozone_load_acquire_ptr retro_atomic_load_acquire_ptr
#define ozone_exchange_ptr retro_atomic_exchange_ptr
#endif

/* Force a render phase out of line even though it has a single call
 * site.  Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.
 *
 * ozone_frame() is already factored into named phases, but at -O3 the
 * ones called exactly once are inlined straight back into it, so
 * branches that are not taken on a given frame still occupy the
 * fall-through path in L1i.  Under -Os the compiler already optimises
 * for size and the forced outlining only adds call overhead, so it is
 * disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define OZONE_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define OZONE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define OZONE_NOINLINE __declspec(noinline)
#else
#define OZONE_NOINLINE
#endif

#define ANIMATION_PUSH_ENTRY_DURATION (166.66667f)
#define ANIMATION_CURSOR_DURATION     (ANIMATION_PUSH_ENTRY_DURATION)
#define ANIMATION_CURSOR_PULSE        (ANIMATION_PUSH_ENTRY_DURATION * 3)

#define OZONE_THUMBNAIL_STREAM_DELAY  (50.0f) /* ms */

#define OZONE_EASING_ALPHA            EASING_OUT_CIRC
#define OZONE_EASING_ALPHA_IN         EASING_IN_QUAD
#define OZONE_EASING_XY               EASING_OUT_QUAD

#define FONT_SIZE_FOOTER              18
#define FONT_SIZE_TITLE               36
#define FONT_SIZE_TIME                22
#define FONT_SIZE_ENTRIES_LABEL       24
#define FONT_SIZE_ENTRIES_SUBLABEL    18
#define FONT_SIZE_SIDEBAR             24

#define HEADER_HEIGHT                 87
#define FOOTER_HEIGHT                 78

#define ENTRY_PADDING_HORIZONTAL_HALF 40
#define ENTRY_PADDING_HORIZONTAL_FULL 130
#define ENTRY_PADDING_VERTICAL        20
#define ENTRY_HEIGHT                  50
#define ENTRY_SPACING                 8
#define ENTRY_ICON_SIZE               46
#define ENTRY_ICON_PADDING            15

#define SIDEBAR_WIDTH                 408
#define SIDEBAR_X_PADDING             40
#define SIDEBAR_Y_PADDING             20
#define SIDEBAR_ENTRY_HEIGHT          50
#define SIDEBAR_ENTRY_Y_PADDING       10
#define SIDEBAR_ENTRY_ICON_SIZE       46
#define SIDEBAR_ENTRY_ICON_PADDING    15
#define SIDEBAR_GRADIENT_HEIGHT       28

#define FULLSCREEN_THUMBNAIL_PADDING  20

#define CURSOR_SIZE                   64
/* Cursor becomes active when it moves more
 * than CURSOR_ACTIVE_DELTA pixels (adjusted
 * by current scale factor) within
 * CURSOR_ACTIVE_WINDOW microseconds */
#define CURSOR_ACTIVE_DELTA           3
#define CURSOR_ACTIVE_WINDOW          100000

#define INTERVAL_OSK_CURSOR           (0.5f * 1000000)

#if defined(__APPLE__)
/* UTF-8 support is currently broken on Apple devices... */
#define OZONE_TICKER_SPACER           TICKER_SPACER_DEFAULT
#else
/* <EM SPACE><BULLET><EM SPACE>
 * UCN equivalent: "\u2003\u2022\u2003" */
#define OZONE_TICKER_SPACER           "\xE2\x80\x83\xE2\x80\xA2\xE2\x80\x83"
#endif

#define OZONE_WIGGLE_DURATION         15
#define OZONE_TAB_MAX_LENGTH          255

/* Returns true if specified entry is currently
 * displayed on screen */
/* Check whether selected item is already on screen */
#define OZONE_ENTRY_ONSCREEN(ozone, idx) (((idx) >= (ozone)->first_onscreen_entry) && ((idx) <= (ozone)->last_onscreen_entry))

/* No entry is under the pointer */
#define OZONE_ENTRY_NONE              ((size_t)-1)

enum ozone_onscreen_entry_position_type
{
   OZONE_ONSCREEN_ENTRY_FIRST = 0,
   OZONE_ONSCREEN_ENTRY_LAST,
   OZONE_ONSCREEN_ENTRY_CENTRE
};

enum
{
   OZONE_SYSTEM_TAB_MAIN = 0,
   OZONE_SYSTEM_TAB_SETTINGS,
   OZONE_SYSTEM_TAB_HISTORY,
   OZONE_SYSTEM_TAB_FAVORITES,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   OZONE_SYSTEM_TAB_IMAGES,
#endif
   OZONE_SYSTEM_TAB_MUSIC,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   OZONE_SYSTEM_TAB_VIDEO,
#endif
#ifdef HAVE_NETWORKING
   OZONE_SYSTEM_TAB_NETPLAY,
#endif
   OZONE_SYSTEM_TAB_ADD,
   OZONE_SYSTEM_TAB_CONTENTLESS_CORES,
#if defined(HAVE_LIBRETRODB)
   OZONE_SYSTEM_TAB_EXPLORE,
#endif

   /* End of this enum - use the last one to determine num of possible tabs */
   OZONE_SYSTEM_TAB_LAST
};

enum OZONE_TEXTURE
{
   OZONE_TEXTURE_RETROARCH = 0,
   OZONE_TEXTURE_CURSOR_BORDER,
#ifdef HAVE_LIBNX
   OZONE_TEXTURE_SWITCH,
#endif
   OZONE_TEXTURE_LAST
};

enum OZONE_THEME_TEXTURES
{
   OZONE_THEME_TEXTURE_CHECK,

   OZONE_THEME_TEXTURE_CURSOR_NO_BORDER,
   OZONE_THEME_TEXTURE_CURSOR_STATIC,
#ifdef HAVE_LIBNX
   OZONE_THEME_TEXTURE_SWITCH,
#endif

   OZONE_THEME_TEXTURE_LAST
};

enum OZONE_TAB_TEXTURES
{
   OZONE_TAB_TEXTURE_MAIN_MENU = 0,
   OZONE_TAB_TEXTURE_SETTINGS,
   OZONE_TAB_TEXTURE_HISTORY,
   OZONE_TAB_TEXTURE_FAVORITES,
   OZONE_TAB_TEXTURE_IMAGE,
   OZONE_TAB_TEXTURE_MUSIC,
   OZONE_TAB_TEXTURE_VIDEO,
   OZONE_TAB_TEXTURE_NETWORK,
   OZONE_TAB_TEXTURE_SCAN_CONTENT,
   OZONE_TAB_TEXTURE_CONTENTLESS_CORES,
   OZONE_TAB_TEXTURE_EXPLORE,

   OZONE_TAB_TEXTURE_LAST
};

enum
{
   OZONE_ENTRIES_ICONS_TEXTURE_MAIN_MENU = 0,
   OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS,
   OZONE_ENTRIES_ICONS_TEXTURE_HISTORY,
   OZONE_ENTRIES_ICONS_TEXTURE_FAVORITES,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   OZONE_ENTRIES_ICONS_TEXTURE_IMAGES,
#endif
   OZONE_ENTRIES_ICONS_TEXTURE_MUSICS,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   OZONE_ENTRIES_ICONS_TEXTURE_MOVIES,
#endif
#ifdef HAVE_NETWORKING
   OZONE_ENTRIES_ICONS_TEXTURE_NETPLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_ROOM,
   OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN,
   OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY,
#endif
   OZONE_ENTRIES_ICONS_TEXTURE_SETTING,
   OZONE_ENTRIES_ICONS_TEXTURE_SUBSETTING,
   OZONE_ENTRIES_ICONS_TEXTURE_ARROW,
   OZONE_ENTRIES_ICONS_TEXTURE_RUN,
   OZONE_ENTRIES_ICONS_TEXTURE_CLOSE,
   OZONE_ENTRIES_ICONS_TEXTURE_RESUME,
   OZONE_ENTRIES_ICONS_TEXTURE_SAVESTATE,
   OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE,
   OZONE_ENTRIES_ICONS_TEXTURE_RECORDREPLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_PLAYREPLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_HALTREPLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_UNDO,
   OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO,
   OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH,
   OZONE_ENTRIES_ICONS_TEXTURE_WIFI,
   OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_DISK_OPTIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENT_LIST,
   OZONE_ENTRIES_ICONS_TEXTURE_SCREENSHOT,
   OZONE_ENTRIES_ICONS_TEXTURE_RELOAD,
   OZONE_ENTRIES_ICONS_TEXTURE_RENAME,
   OZONE_ENTRIES_ICONS_TEXTURE_FILE,
   OZONE_ENTRIES_ICONS_TEXTURE_FOLDER,
   OZONE_ENTRIES_ICONS_TEXTURE_ZIP,
   OZONE_ENTRIES_ICONS_TEXTURE_FAVORITE,
   OZONE_ENTRIES_ICONS_TEXTURE_ADD_FAVORITE,
   OZONE_ENTRIES_ICONS_TEXTURE_IMAGE,
   OZONE_ENTRIES_ICONS_TEXTURE_MUSIC,
   OZONE_ENTRIES_ICONS_TEXTURE_MOVIE,
   OZONE_ENTRIES_ICONS_TEXTURE_CORE,
   OZONE_ENTRIES_ICONS_TEXTURE_RDB,
   OZONE_ENTRIES_ICONS_TEXTURE_CURSOR,
   OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_ON,
   OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_OFF,
   OZONE_ENTRIES_ICONS_TEXTURE_CLOCK,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_CHARGING,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_80,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_60,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_40,
   OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_20,
   OZONE_ENTRIES_ICONS_TEXTURE_POINTER,
   OZONE_ENTRIES_ICONS_TEXTURE_ADD,
   OZONE_ENTRIES_ICONS_TEXTURE_DISC,
   OZONE_ENTRIES_ICONS_TEXTURE_DIALOG_SLICE,
   OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENTS,
   OZONE_ENTRIES_ICONS_TEXTURE_AUDIO,
   OZONE_ENTRIES_ICONS_TEXTURE_EXIT,
   OZONE_ENTRIES_ICONS_TEXTURE_FRAMESKIP,
   OZONE_ENTRIES_ICONS_TEXTURE_INFO,
   OZONE_ENTRIES_ICONS_TEXTURE_NETWORK,
   OZONE_ENTRIES_ICONS_TEXTURE_POWER,
   OZONE_ENTRIES_ICONS_TEXTURE_SAVING,
   OZONE_ENTRIES_ICONS_TEXTURE_UPDATER,
   OZONE_ENTRIES_ICONS_TEXTURE_VIDEO,
   OZONE_ENTRIES_ICONS_TEXTURE_RECORD,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS,
   OZONE_ENTRIES_ICONS_TEXTURE_MIXER,
   OZONE_ENTRIES_ICONS_TEXTURE_LOG,
   OZONE_ENTRIES_ICONS_TEXTURE_OSD,
   OZONE_ENTRIES_ICONS_TEXTURE_UI,
   OZONE_ENTRIES_ICONS_TEXTURE_USER,
   OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY,
   OZONE_ENTRIES_ICONS_TEXTURE_LATENCY,
   OZONE_ENTRIES_ICONS_TEXTURE_DRIVERS,
   OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST,
   OZONE_ENTRIES_ICONS_TEXTURE_QUICKMENU,
   OZONE_ENTRIES_ICONS_TEXTURE_REWIND,
   OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE,
   OZONE_ENTRIES_ICONS_TEXTURE_NOTIFICATIONS,
   OZONE_ENTRIES_ICONS_TEXTURE_STREAM,
   OZONE_ENTRIES_ICONS_TEXTURE_SHUTDOWN,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_U,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_D,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_L,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_R,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_P,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SELECT,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_START,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_D,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_R,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LB,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RB,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LT,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RT,
   OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK,
   OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD,
   OZONE_ENTRIES_ICONS_TEXTURE_BRIGHTNESS,
   OZONE_ENTRIES_ICONS_TEXTURE_PAUSE,
   OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_TOGGLE,
   OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_COG,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_ADC,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BIND_ALL,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_MOUSE,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LGUN,
   OZONE_ENTRIES_ICONS_TEXTURE_INPUT_TURBO,
   OZONE_ENTRIES_ICONS_TEXTURE_SPEAKER,
   OZONE_ENTRIES_ICONS_TEXTURE_MIC,
   OZONE_ENTRIES_ICONS_TEXTURE_RESIZE,
   OZONE_ENTRIES_ICONS_TEXTURE_HAPTIC,
   OZONE_ENTRIES_ICONS_TEXTURE_STEREO,
   OZONE_ENTRIES_ICONS_TEXTURE_PALETTE,
   OZONE_ENTRIES_ICONS_TEXTURE_VISIBILITY,
   OZONE_ENTRIES_ICONS_TEXTURE_STATE_STACK,
   OZONE_ENTRIES_ICONS_TEXTURE_REPLAY,
   OZONE_ENTRIES_ICONS_TEXTURE_FILE_BROWSER,
   OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST,
   OZONE_ENTRIES_ICONS_TEXTURE_LAST = OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST + MENU_QR_ICON_COUNT
};

enum ozone_pending_thumbnail_type
{
   OZONE_PENDING_THUMBNAIL_NONE = 0,
   OZONE_PENDING_THUMBNAIL_RIGHT,
   OZONE_PENDING_THUMBNAIL_LEFT,
   OZONE_PENDING_THUMBNAIL_BOTH
};

#include "ozone_sidebar_icons.h"

static const enum msg_hash_enums ozone_system_tabs_value[OZONE_SYSTEM_TAB_LAST] = {
   MENU_ENUM_LABEL_VALUE_MAIN_MENU,
   MENU_ENUM_LABEL_VALUE_SETTINGS_TAB,
   MENU_ENUM_LABEL_VALUE_HISTORY_TAB,
   MENU_ENUM_LABEL_VALUE_FAVORITES_TAB,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   MENU_ENUM_LABEL_VALUE_IMAGES_TAB,
#endif
   MENU_ENUM_LABEL_VALUE_MUSIC_TAB,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   MENU_ENUM_LABEL_VALUE_VIDEO_TAB,
#endif
#ifdef HAVE_NETWORKING
#if defined(HAVE_PYROWAVE) || defined(HAVE_FFMPEG) || defined(HAVE_RECORD_MEDIACODEC)
   MSG_OZONE_NETPLAY_STREAMING,
#else
   MENU_ENUM_LABEL_VALUE_NETPLAY_TAB,
#endif
#endif
   MENU_ENUM_LABEL_VALUE_ADD_TAB,
   MENU_ENUM_LABEL_VALUE_CONTENTLESS_CORES_TAB,
#ifdef HAVE_LIBRETRODB
   MENU_ENUM_LABEL_VALUE_EXPLORE_TAB
#endif
};

enum ozone_confirm_action
{
   OZONE_CONFIRM_OK = 0,
   OZONE_CONFIRM_OPEN,
   OZONE_CONFIRM_OPTIONS,
   OZONE_CONFIRM_RUN,
   OZONE_CONFIRM_RESUME,
   OZONE_CONFIRM_LAST
};

/* Container for a footer text label */
typedef struct
{
   const char *str;
   float x;
   int width; /* -1 on error */
   bool show;
   uint8_t action;
} ozone_footer_label_t;

typedef struct ozone_theme
{
   /* Background color */
   float background[16];
   const float *background_libretro_running;

   /* Float colors for quads and icons */
   float header_footer_separator[16];
   float text[16];
   float selection[16];
   float selection_border[16];
   float entries_border[16];
   float entries_icon[16];
   float text_selected[16];
   float message_background[16];

   /* RGBA colors for text */
   uint32_t text_rgba;
   uint32_t text_sidebar_rgba;
   uint32_t text_selected_rgba;
   uint32_t text_sublabel_rgba;

   /* Screensaver 'tint' (RGB24) */
   uint32_t screensaver_tint;

   /* Sidebar color (const templates — mutable copies live in ozone_handle) */
   const float *sidebar_background;
   const float *sidebar_top_gradient;
   const float *sidebar_bottom_gradient;

   /* Fancy cursor colors (read-only, used as memcpy source) */
   const float *cursor_border_0;
   const float *cursor_border_1;

   gfx_surface_t *textures[OZONE_THEME_TEXTURE_LAST];

   const char *name;
   /* Main thread: the textures were sent */
   bool loaded;
} ozone_theme_t;

typedef struct ozone_cover
{
   gfx_thumbnail_t image;
   uint64_t ticker_start;
   uint64_t ticker_pixel_start;
   unsigned ticker_width;
   unsigned ticker_glyph_width;
   /* Owned with the image, so playlist edits cannot invalidate a frame. */
   char sublabel[NAME_MAX_LENGTH];
   bool current_content;
   bool ticker_selected;
   bool requested;
} ozone_cover_t;

/* If you change this struct, also change ozone_alloc_node.
   ozone_snapshot_visible() additionally takes a bitwise copy of one
   and clears owned pointers, so anything
   heap-owned added here needs the same treatment there. */
typedef struct ozone_node
{
   char *fullpath;            /* Entry fullpath */
   char *console_name;        /* Owned, or BORROWED_NAME from the sidebar list */
   gfx_surface_t *icon;            /* Owned or SHARED_ICON context borrow */
   gfx_surface_t *content_icon;    /* Owned or SHARED_CONTENT context borrow */
   ozone_cover_t *cover;      /* Lazy, owned by this live node */
   unsigned position_y;       /* Entry position Y */
   /* Entry height, its sublabel line count and its wrap flag share one
    * word: an entry taller than 65535 pixels is not an entry, and a
    * line count past 255 is not a sublabel.  A list holds one node per
    * entry, so the eight bytes this takes off the struct are eight
    * bytes times the length of a playlist. */
   unsigned attr;
} ozone_node_t;

#define OZONE_NODE_HEIGHT_MASK         0x0000ffffu
#define OZONE_NODE_SUBLABEL_SHIFT      16
#define OZONE_NODE_SUBLABEL_MASK       0x00ff0000u
#define OZONE_NODE_WRAP_BIT            0x01000000u
#define OZONE_NODE_SHARED_ICON_BIT     0x02000000u
#define OZONE_NODE_SHARED_CONTENT_BIT  0x04000000u
#define OZONE_NODE_BORROWED_NAME_BIT   0x08000000u

#define OZONE_NODE_HEIGHT(n)           ((n)->attr & OZONE_NODE_HEIGHT_MASK)
#define OZONE_NODE_SUBLABEL_LINES(n) \
   (((n)->attr & OZONE_NODE_SUBLABEL_MASK) >> OZONE_NODE_SUBLABEL_SHIFT)
#define OZONE_NODE_WRAP(n)             (((n)->attr & OZONE_NODE_WRAP_BIT) != 0)

#define OZONE_NODE_SET_HEIGHT(n, v) \
   ((n)->attr = ((n)->attr & ~OZONE_NODE_HEIGHT_MASK) \
              | ((unsigned)(v) & OZONE_NODE_HEIGHT_MASK))
#define OZONE_NODE_ADD_HEIGHT(n, v) \
   OZONE_NODE_SET_HEIGHT((n), OZONE_NODE_HEIGHT(n) + (unsigned)(v))
#define OZONE_NODE_SET_SUBLABEL_LINES(n, v) \
   ((n)->attr = ((n)->attr & ~OZONE_NODE_SUBLABEL_MASK) \
              | ((((unsigned)(v)) << OZONE_NODE_SUBLABEL_SHIFT) \
                 & OZONE_NODE_SUBLABEL_MASK))
#define OZONE_NODE_SET_WRAP(n, v) \
   ((n)->attr = (v) ? ((n)->attr |  OZONE_NODE_WRAP_BIT) \
                    : ((n)->attr & ~OZONE_NODE_WRAP_BIT))

/* One visible entry of the outgoing list, captured when the list is
 * cached rather than re-derived every frame of the transition.
 *
 * This replaces the menu_rows_t + deep copy that used to stand in for
 * the old list.  That copy had to carry a shallow memcpy of the
 * entry's menu_file_list_cbs_t so that menu_entry_get() could keep
 * running action_label/action_get_value/action_sublabel against it
 * while the animation played -- against a cbs whose ->setting pointer
 * had by then been freed with the real list, and whose value handlers
 * index global state (playlist_get_cached() and friends) that has
 * already moved on to the new list.  Resolving the strings once, at
 * the moment the list is still live, is both correct and cheaper. */
typedef struct
{
   struct menu_row_view entry;
   ozone_node_t node;
   size_t       entry_idx;
   /* The source entry may have had no node at all, which the draw
    * path distinguishes from a zeroed one: a NULL node makes it skip
    * the entry, a zero-height node would draw it. */
   bool         has_node;
} ozone_old_entry_t;


enum ozone_handle_flags
{
   OZONE_FLAG_IS_DB_MANAGER_LIST              = (1 << 0),
   OZONE_FLAG_IS_EXPLORE_LIST                 = (1 << 1),
   OZONE_FLAG_IS_CONTENTLESS_CORES            = (1 << 2),
   OZONE_FLAG_IS_FILE_LIST                    = (1 << 3),
   OZONE_FLAG_IS_STATE_SLOT                   = (1 << 4),
   OZONE_FLAG_WAS_QUICK_MENU                  = (1 << 5),
   OZONE_FLAG_LIBRETRO_RUNNING                = (1 << 6),
   OZONE_FLAG_FIRST_FRAME                     = (1 << 7),
   OZONE_FLAG_NEED_COMPUTE                    = (1 << 8),
   OZONE_FLAG_DRAW_OLD_LIST                   = (1 << 9),
   OZONE_FLAG_HAS_ALL_ASSETS                  = (1 << 10),
   OZONE_FLAG_IS_PLAYLIST                     = (1 << 11),
   OZONE_FLAG_IS_PLAYLIST_OLD                 = (1 << 12),
   OZONE_FLAG_CURSOR_IN_SIDEBAR               = (1 << 13),
   OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD           = (1 << 14),
   /* false = left to right, true = right to left */
   OZONE_FLAG_FADE_DIRECTION                  = (1 << 15),
   OZONE_FLAG_DRAW_SIDEBAR                    = (1 << 16),
   OZONE_FLAG_EMPTY_PLAYLIST                  = (1 << 17),
   /* true = display it, false = don't */
   OZONE_FLAG_OSK_CURSOR                      = (1 << 18),
   OZONE_FLAG_WANT_THUMBNAIL_BAR              = (1 << 22),
   OZONE_FLAG_SKIP_THUMBNAIL_RESET            = (1 << 23),
   OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE = (1 << 24),
   OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR      = (1 << 25),
   OZONE_FLAG_CURSOR_MODE                     = (1 << 26),
   OZONE_FLAG_SHOW_CURSOR                     = (1 << 27),
   OZONE_FLAG_SHOW_SCREENSAVER                = (1 << 28),
   OZONE_FLAG_NO_THUMBNAIL_AVAILABLE          = (1 << 29),
   OZONE_FLAG_FORCE_METADATA_DISPLAY          = (1 << 30)
};

enum ozone_handle_flags2
{
   OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS            = (1 <<  0),
   OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS            = (1 <<  1),
   OZONE_FLAG2_SELECTION_CORE_IS_VIEWER              = (1 <<  2),
   OZONE_FLAG2_SELECTION_CORE_IS_VIEWER_REAL         = (1 <<  3),
   OZONE_FLAG2_POINTER_IN_SIDEBAR                    = (1 <<  4),
   OZONE_FLAG2_LAST_POINTER_IN_SIDEBAR               = (1 <<  5),
   OZONE_FLAG2_CURSOR_WIGGLING                       = (1 <<  6),
   OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME = (1 <<  7),
   OZONE_FLAG2_RESET_DEPTH                           = (1 <<  8),
   OZONE_FLAG2_PENDING_CURSOR_IN_SIDEBAR             = (1 <<  9),
   OZONE_FLAG2_IS_QUICK_MENU                         = (1 << 10),
   OZONE_FLAG2_IS_PLAYLISTS_TAB                      = (1 << 11),
   OZONE_FLAG2_IGNORE_MISSING_ASSETS                 = (1 << 12),
   OZONE_FLAG2_BLOCK_ANIMATION                       = (1 << 13),
   OZONE_FLAG2_POINTER_ON_CATEGORY                   = (1 << 14),
   /* The frame path detected a system color-theme change and wants
    * menu_ozone_color_theme persisted; the write itself happens on
    * the main thread (ozone_render), which owns the settings. */
   OZONE_FLAG2_COLOR_THEME_WRITE_PENDING             = (1 << 15)
};

#include "ozone_home_types.h"

#include "menu_main_editor.h"

#ifdef HAVE_OVERLAY
struct ozone_pad_button
{
   uint8_t x, y, w, h;
   bool round;
};

typedef struct ozone_pad_preview
{
   unsigned key, count;
   float aspect;
   bool portrait, rendered, enlarged;
   gfx_surface_t *surface;
   struct ozone_pad_button buttons[48];
} ozone_pad_preview_t;
#endif

typedef struct ozone_dropdown
{
   size_t depth, first, visible, pressed;
   int x, y, width, row, anchor, drag_y;
   uint32_t pos;
   retro_time_t opened;
   bool captured, dragged, scrollbar;
} ozone_dropdown_t;

#define OZONE_QUEUE_ROWS 7
typedef struct ozone_queue_page
{
   unsigned dims, first, count, playing, focus;
   int x, top, row;
   bool picture;
   char names[OZONE_QUEUE_ROWS][192];
} ozone_queue_page_t;

typedef struct ozone_player_view
{
   gfx_thumbnail_playback_state_t state;
   char title[NAME_MAX_LENGTH];
   unsigned focus, directions, volume;
   ozone_queue_page_t queue;
   bool active, ready;
} ozone_player_view_t;

/* The widget can finish a frame after the menu handle goes away.
 * Keep its texture descriptor alive like the camera preview's. */
static gfx_thumbnail_t ozone_side_media;

static unsigned ozone_game_share(const settings_t *settings)
{
   unsigned share = settings->uints.media_player_game_share;
   return share >= 30 && share <= 70 ? share : 60;
}

#ifdef HAVE_GFX_WIDGETS
static retro_atomic_int_t ozone_side_visible;
static retro_atomic_int_t ozone_side_controls;

/* No menu handle or decoder pointers cross into the gameplay widget. */
typedef struct ozone_music_info
{
   char above[192], below[192];
   unsigned selected, count, playing;
   char title[NAME_MAX_LENGTH];
   int64_t position_us, duration_us;
   unsigned volume;
   bool paused, focused, has_queue;
} ozone_music_info_t;

static gfx_media_slots_t ozone_music_slots;
static ozone_music_info_t ozone_music_pages[3];

static void ozone_music_publish(const ozone_player_view_t *view)
{
   static bool showing;
   unsigned slot;
   ozone_music_info_t *info;
   bool browsing = view && view->focus == 3 && view->queue.first
         && view->queue.focus >= view->queue.first && view->queue.focus <= view->queue.count
         && view->queue.focus - view->queue.first < OZONE_QUEUE_ROWS
         && retro_atomic_load_acquire_int(&ozone_side_controls);
   bool music = view && (view->ready || browsing);
   if (!music && !showing)
      return;
   slot = gfx_media_write_slot(&ozone_music_slots);
   info = &ozone_music_pages[slot];
   showing = music;
   info->selected = 0;
   info->focused = retro_atomic_load_acquire_int(&ozone_side_controls) != 0;
   info->has_queue = view && view->directions != 0;
   if (browsing)
   {
      const ozone_queue_page_t *page = &view->queue;
      unsigned row = page->focus - page->first;
      info->selected = page->focus;
      info->count = page->count;
      info->playing = page->playing;
      info->position_us = info->duration_us = 0;
      info->paused = view->ready && view->state.paused;
      utf8cpy(info->title, sizeof(info->title), page->names[row], sizeof(page->names[0]));
      utf8cpy(info->above, sizeof(info->above), row ? page->names[row - 1] : "",
            sizeof(info->above));
      utf8cpy(info->below, sizeof(info->below), row + 1 < OZONE_QUEUE_ROWS && page->focus < page->count
            ? page->names[row + 1] : "", sizeof(info->below));
   }
   else if (music)
   {
#ifdef HAVE_AUDIOMIXER
      info->volume = view->volume;
#endif
      utf8cpy(info->title, sizeof(info->title), view->title, sizeof(info->title) - 1);
      info->position_us = view->state.seeking
            ? view->state.seek_target_us : view->state.position_us;
      info->duration_us = view->state.duration_us;
      info->paused = view->state.paused;
   }
   else
      info->title[0] = 0;
   gfx_media_publish_slot(&ozone_music_slots, slot);
}

enum { OZONE_PIP_FIRST = 1, OZONE_PIP_LAST = 12, OZONE_MEDIA_FIRST = 0x100 };

static unsigned ozone_pip_corner(const settings_t *settings)
{
   unsigned corner = settings->uints.media_player_pip_corner;
   return corner < 4 ? corner : 0;
}

static unsigned ozone_pip_divisor(const settings_t *settings)
{
   unsigned divisor = settings->uints.media_player_pip_divisor;
   return divisor >= 2 && divisor <= 4 ? divisor : 3;
}

static unsigned ozone_pip_layout(const settings_t *settings)
{
   return OZONE_PIP_FIRST + 4 * (ozone_pip_divisor(settings) - 2)
         + ozone_pip_corner(settings);
}

static int ozone_game_layout(const settings_t *settings)
{
   if (!settings->bools.media_player_split_game)
      return (int)ozone_pip_layout(settings);
   return (int)ozone_game_share(settings)
         | (settings->bools.media_player_swap_panes ? OZONE_MEDIA_FIRST : 0);
}

/* Clockwise from bottom right. The card and player use the same bounds. */
static unsigned ozone_pip_bounds(unsigned layout, unsigned w, unsigned h,
      unsigned *x, unsigned *y)
{
   unsigned corner = (layout - OZONE_PIP_FIRST) % 4;
   unsigned divisor = 2 + (layout - OZONE_PIP_FIRST) / 4;
   unsigned pw = MAX(1U, w / divisor), ph = MAX(1U, h / divisor);
   *x = corner == 1 || corner == 2 ? w / 60 : w - pw - w / 60;
   *y = corner >= 2 ? h / 60 : h - ph - h / 60;
   return VIDEO_SCALE_PACK(pw, ph);
}

/* 0 hidden, 1..12 inset sizes and corners, 30..70 game percentage with optional order bit.
 * Publish both in one atomic operation. Only a split changes the
 * cached game viewport. Publish before asking drivers to resize. */
static void ozone_side_set_layout(int layout)
{
   int old = retro_atomic_exchange_int(&ozone_side_visible, layout);
   if (!layout)
      retro_atomic_store_release_int(&ozone_side_controls, 0);
   if (old != layout && (old > OZONE_PIP_LAST || layout > OZONE_PIP_LAST))
      video_driver_apply_state_changes();
}

static unsigned ozone_side_area(unsigned dims, unsigned share, bool *media_first)
{
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   *media_first = (share & OZONE_MEDIA_FIRST) != 0;
   share &= ~OZONE_MEDIA_FIRST;
   if (share <= OZONE_PIP_LAST || w < 2 || h < 2)
      return dims;
   return w >= h ? VIDEO_SCALE_PACK(MAX(1U, w * share / 100), h)
                 : VIDEO_SCALE_PACK(w, MAX(1U, h * share / 100));
}

unsigned ozone_game_media_area(unsigned dims, bool *media_first)
{
   return ozone_side_area(dims, retro_atomic_load_acquire_int(&ozone_side_visible),
         media_first);
}
#endif

typedef struct ozone_player
{
   ozone_player_view_t pages[3];
   menu_media_queue_t *queue;
   gfx_media_slots_t slots;
   char title[NAME_MAX_LENGTH];
   unsigned focus, cursor, unmute, queue_return_focus;
#ifdef HAVE_GFX_WIDGETS
   retro_time_t game_repeat_at;
   unsigned game_buttons, game_repeat_button;
   bool game_toggle;
#endif
   unsigned pressed;
   bool active;
   bool queue_follow, picture;
} ozone_player_t;

struct ozone_handle
{
   menu_input_pointer_t pointer; /* retro_time_t alignment */
   uintptr_t search_press_node;
   menu_media_controls_t media;
   ozone_player_t player;
   ozone_queue_page_t queue_pages[3];
   gfx_media_slots_t queue_slots;
   unsigned queue_focus, queue_first, queue_dims;
   int queue_x, queue_top, queue_row;
   menu_tile_icon_set_t browser_icons;
   retro_time_t cursor_old_time;
   retro_time_t draw_entry_hold_until;

   ozone_theme_t *theme;
   ozone_theme_t *default_theme;
   const char *pending_color_theme;
   unsigned changed_setting_color;
   struct menu_value_tint_cache changed_tint;
   ozone_old_entry_t *entries_old;                 /* ptr alignment */
   ozone_dropdown_t dropdown;
   size_t entries_old_size;
   menu_rows_t horizontal_list; /* console tabs */ /* ptr alignment */
   /* Maps console tabs to playlist database names */
   struct menu_playlist_index playlist_node_index;
   menu_screensaver_t *screensaver;

   struct
   {
      font_data_impl_t footer;
      font_data_impl_t title;
      font_data_impl_t time;
      font_data_impl_t entries_label;
      font_data_impl_t entries_sublabel;
      font_data_impl_t sidebar;
   } fonts;

   size_t (*word_wrap)(
         char *s, size_t len,
         const char *src, size_t src_len,
         int line_width, int wideglyph_width, unsigned max_lines);

   struct
   {
      ozone_footer_label_t more;
      ozone_footer_label_t ok;
      ozone_footer_label_t confirm[OZONE_CONFIRM_LAST];
      ozone_footer_label_t back, home;
      ozone_footer_label_t cancel;
      ozone_footer_label_t scan, scan_default;
      ozone_footer_label_t clear_setting;
      ozone_footer_label_t random_select;
      ozone_footer_label_t random_generic;
      ozone_footer_label_t random_playlist;
      ozone_footer_label_t random_game;
      ozone_footer_label_t sort_by_title;
      ozone_footer_label_t restore_playlist_order;
      ozone_footer_label_t search;
      ozone_footer_label_t delete_state;
      ozone_footer_label_t cycle_thumbnails;
      ozone_footer_label_t fullscreen_thumbnails;
      ozone_footer_label_t reset_to_default;
      ozone_footer_label_t reset_short;
      bool compact_reset;
      ozone_footer_label_t combo_left;   /* a combination row: Left chooses what it does */
      ozone_footer_label_t combo_right;  /* ... Right sets its buttons */
      ozone_footer_label_t pad_find;     /* two controllers of one name: a press finds one */
      ozone_footer_label_t manage, manage_default;
      ozone_footer_label_t metadata_override;
      ozone_footer_label_t toggle_metadata;
      ozone_footer_label_t show_details;
      ozone_footer_label_t hide_details;
      ozone_footer_label_t help;
      ozone_footer_label_t resume;
      ozone_footer_label_t page_navigation;
      int primary_width;
      int key_width;
      float text_offset; /* Last drawn legend and gap, for pointer hits. */
   } footer_labels;

   struct
   {
      gfx_thumbnail_t right;  /* uintptr_t alignment */
      gfx_thumbnail_t left;   /* uintptr_t alignment */
      gfx_thumbnail_t previous_picture;
      gfx_thumbnail_t savestate;
      gfx_thumbnail_t camera;  /* Settings > Camera > Preview */
      float stream_delay;
      enum ozone_pending_thumbnail_type pending;
#ifdef HAVE_NETWORKING
      retro_time_t preview_after;
      bool preview_waiting;
#endif
   } thumbnails;
   gfx_surface_t *textures[OZONE_TEXTURE_LAST];
   gfx_surface_t *icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
   bool borrowed_icon[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
   bool borrowed_home[OZ_HOME_COUNT];
   gfx_surface_t *tab_textures[OZONE_TAB_TEXTURE_LAST];
   /* Context-owned fallbacks, borrowed by nodes with SHARED attr bits. */
   gfx_surface_t *system_icons[OZONE_SHAPE_LAST - OZ_SYS_CPC];
   bool core_icons_pending;
   gfx_surface_t *playlist_default_icon;
   gfx_surface_t *playlist_default_content_icon;
   uintptr_t header_icon;
   unsigned header_retired; /* gfx_surface_retired() it was taken at */

   size_t categories_selection_ptr; /* active tab id  */
   size_t categories_active_idx_old;
   size_t playlist_index;
   size_t tab_selection[OZONE_TAB_MAX_LENGTH];
   size_t sidebar_index_list[SCROLL_INDEX_SIZE];

   size_t selection; /* currently selected entry */
   size_t selection_old; /* previously selected entry (for fancy animation) */
   size_t selection_old_list;
   size_t fullscreen_thumbnail_selection;
   size_t num_search_terms_old;
   size_t pointer_categories_selection;
   size_t pointer_entries_selection; /* entry under the pointer, or OZONE_ENTRY_NONE */
   size_t first_onscreen_entry;
   size_t last_onscreen_entry;
   size_t first_onscreen_category;
   size_t last_onscreen_category;

   int depth;

   struct
   {
      int header_height;
      int footer_height;

      int entry_padding_horizontal_half;
      int entry_padding_horizontal_full;
      int entry_padding_vertical;
      int entry_height;
      int entry_spacing;
      int entry_icon_size;
      int entry_icon_padding;

      int sidebar_width_normal;
      int sidebar_width_collapsed;

      int sidebar_padding_horizontal;
      int sidebar_padding_vertical;
      int sidebar_entry_padding_vertical;
      int sidebar_entry_height;
      int sidebar_entry_icon_size;
      int sidebar_entry_icon_padding;
      int sidebar_gradient_height;

      int cursor_size;

      int thumbnail_bar_width;
      int fullscreen_thumbnail_padding;

      int spacer_1px;
      int spacer_2px;
      int spacer_3px;
      int spacer_5px;
   } dimensions;

   unsigned footer_labels_language;
   uint32_t footer_labels_font_generation;
   /* The video size this was last laid out for, one word,
    * VIDEO_SCALE_PACK's layout. */
   unsigned last_dims;
   unsigned entries_height;

   unsigned entry_search_size; /* Zero for incomplete layouts */
   unsigned theme_dynamic_cursor_state; /* 0 -> 1 -> 0 -> 1 [...] */
   unsigned selection_core_name_lines;
   unsigned old_list_offset_y;

   uint32_t flags;

   float dimensions_sidebar_width; /* animated field */
   float sidebar_offset;
   float last_scale_factor;
   float last_thumbnail_scale_factor;
   float last_padding_factor;
   float last_font_scale_factor_global;
   float last_font_scale_factor_title;
   float last_font_scale_factor_sidebar;
   float last_font_scale_factor_label;
   float last_font_scale_factor_sublabel;
   float last_font_scale_factor_time;
   float last_font_scale_factor_footer;
   float pure_white[16];

   struct
   {
      float cursor_alpha;
      float scroll_y;
      float scroll_y_sidebar;

      float alpha;
      float list_alpha;
      float messagebox_alpha;
      float sidebar_text_alpha;
      float thumbnail_bar_position;

      float fullscreen_thumbnail_alpha;
      float left_thumbnail_alpha;
   } animations;

   struct
   {
      float selection_border[16];
      float selection[16];
      float entries_border[16];
      float entries_icon[16];
      float entries_checkmark[16];
      float cursor_alpha[16];

      float cursor_border[16];
      float message_background[16];
   } theme_dynamic;

   float scroll_old;
   /* Enable runtime configuration of framebuffer opacity */
   float last_framebuffer_opacity;

   int16_t pointer_active_delta;
   /* Wheel notches waiting to be turned into list movement, so
    * that the clamping already done for drag scrolling applies
    * to them too. */
   int16_t wheel_notches;
   uint32_t cursor_pos_old;   /* VIDEO_POS_PACK */

   uint16_t flags2;
   ozone_ptr_t pending_theme;

   uint8_t selection_lastplayed_lines;
   uint8_t system_tab_end;
   uint8_t tabs[OZONE_SYSTEM_TAB_LAST];
   uint8_t sidebar_index_size;

   char last_color_theme[32];
   char title[NAME_MAX_LENGTH];
   char selection_core_name[NAME_MAX_LENGTH];
   char selection_playtime[NAME_MAX_LENGTH];
   char selection_lastplayed[NAME_MAX_LENGTH];
   char selection_entry_enumeration[NAME_MAX_LENGTH];
   char fullscreen_thumbnail_label[NAME_MAX_LENGTH];

   /* The box's button labels as last measured */
   menu_dialog_label_widths_t label_widths;

   /* The message box's text as last wrapped and measured, by the
    * thread that draws it: a box whose text and font are unchanged
    * draws from here. len is 0 when it holds nothing. */
   struct
   {
      char *lines[256];
      size_t line_lengths[256];
      font_data_t *font;
      size_t len;
      uint32_t font_generation;
      unsigned columns;
      unsigned wideglyph_width;
      unsigned line_count;
      unsigned rule_line; /* where the heading's rule goes; 0 for none */
      int longest_width;
      bool heading;
      char text[MENU_LABEL_MAX_LENGTH];
      char wrapped[MENU_LABEL_MAX_LENGTH];
   } box_wrap;

   /* The keyboard's text cut at the caret, or at what is shown of it */
   char osk_head[2048];

   /* The menu font path the fonts are built from. ozone_render()
    * watches it alongside the scale factors and rebuilds them in
    * place when it moves. */
   char last_font_path[PATH_MAX_LENGTH];
   char assets_path[PATH_MAX_LENGTH];
   char png_path[PATH_MAX_LENGTH];
   char icons_path[PATH_MAX_LENGTH];
   char icons_path_default[PATH_MAX_LENGTH];
   char tab_path[PATH_MAX_LENGTH];
   char savestate_thumbnail_file_path[PATH_MAX_LENGTH];
   /* Slot and state name the path above was built for: see
    * menu_savestate_thumbnail_path_update() */
   uint64_t savestate_thumbnail_key;

   char thumbnails_left_status_prev;
   char thumbnails_right_status_prev;

   bool show_thumbnail_bar;
   bool show_sidebar;
   bool show_playlist_tabs;
   bool sidebar_collapsed;
   bool compact_sidebar;
   bool hide_thumbnail_bar;
   bool shader_parameters;
   bool game_preview;
   struct
   {
      retro_time_t start, last;
      unsigned type;
      float from, target;
   } shader_thumb;

   bool reduce_motion;
   bool entries_coasting;
   bool touch_stopped_scroll;
   struct
   {
      uint64_t start;
      uint64_t pixel_start;
      size_t selection;
      unsigned dims;
      unsigned glyph_width;
      bool focused;
      bool valid;
   } sidebar_ticker;
   struct
   {
      uint64_t start;
      uint64_t pixel_start;
      unsigned width;
      unsigned glyph_width;
      unsigned context_generation;
      /* Identity snapshot of title buffers rewritten between frames. */
      char text[NAME_MAX_LENGTH];
      bool valid;
   } header_ticker;
   uint64_t more_ticker_start;
   uint64_t more_ticker_pixel_start;
   struct
   {
      const char *label;
      enum menu_action action;
   } more_items[16];
#ifdef HAVE_OVERLAY
   enum msg_hash_enums layout_actions[16];
   enum msg_hash_enums layout_menu;
   char layout_path[PATH_MAX_LENGTH];
   bool layout_template;
   bool layout_direct;
   int detail_x, detail_y, detail_width, detail_height;
   unsigned detail_scale[3];
   unsigned detail_scopes;
   unsigned layout_assign;
   unsigned char layout_scope[2 * OVERLAY_ASSIGN_COUNT];
   char layout_rule_text[2 * OVERLAY_ASSIGN_COUNT][544];
   char layout_prompt[384];
   char overlay_home_name[NAME_MAX_LENGTH];
#endif
   size_t more_count;
   size_t more_selection;
   size_t more_ticker_selection;
   size_t more_first;
   size_t more_target_selection;
   size_t more_target_category;
   menu_rows_t *more_target_list;
   int more_target_depth;
   int more_x, more_y, more_width, more_height;
   int more_label_width;
   int more_row_height, more_header_height;
   size_t more_rows;
   uint32_t more_pointer_pos;
   bool more_open;
   bool more_dispatching;

   enum ozone_confirm_action confirm_action;
   bool cover_sublabels;
   bool cover_list_enabled;
   bool cover_load_visible;
   int stick_column_width;
   bool cover_list;
   bool old_cover_list;
   bool old_grouped;
   bool cover_details_open;
   unsigned cover_row_height;
   unsigned cover_thumbnail_type;
   size_t cover_first;
   size_t cover_end;
#ifdef HAVE_NETWORKING
   retro_time_t cover_settled, cover_download_after;
   float cover_scroll_y;
#endif
   ozone_home_t home;
   int net_press;
   int views_column, views_columns, views_focus;
#ifdef HAVE_GFX_WIDGETS
   struct
   {
      unsigned mode, share, corner, divisor;
      bool swap;
   } views_edit;
#endif
   unsigned net_scale[3];
#ifdef HAVE_OVERLAY
   ozone_pad_preview_t pad_previews[12];
#endif
   menu_main_editor_t classic_editor;
   gfx_thumbnail_path_data_t *cover_path;
   bool font_unicode;
   /* frame() drew a message box or the keyboard last time: frame()'s
    * own, so the main thread never writes it */
   bool msgbox_shown;
   /* Set when a pending NEED_COMPUTE was raised by something that
    * changed entry geometry without touching the list. The compute
    * pass then keeps the view where it is, rather than re-deriving
    * it from the selection. */
   bool preserve_scroll_on_compute;
   /* A cursor fade began this iteration; the compute pass may
    * animate the scroll along with it. */
   bool cursor_fade_started;
   /* Main thread: the Omarchy theme is the one shown */
   bool omarchy_active;

   struct
   {
      retro_time_t start_time;
      float amplitude;
      enum menu_action direction;
   } cursor_wiggle_state;

   /* Per-instance mutable copies of theme sidebar/background colors.
    * The file-scope theme arrays are now const; these are copied on
    * theme change and mutated per-frame for alpha.  Avoids data races
    * with threaded video backends (was file-scope mutable statics). */
   float sidebar_top_gradient[16];
   float sidebar_background[16];
   float sidebar_bottom_gradient[16];
   float background_running[16];

   /* Incremented on context destroy; the render path snapshots
    * this at frame start and bails if it changes mid-frame.
    * Prevents use-after-free on textures/fonts during driver
    * reinit under threaded video. */
   uint32_t context_generation;

   /* Reuse these buffers for live rows. Outgoing rows own their text. */
   struct
   {
      struct menu_row_view entry;
      char rich_label[NAME_MAX_LENGTH];
      char entry_value_ticker[NAME_MAX_LENGTH];
      char title[MENU_LABEL_MAX_LENGTH];
      char sublabel[MENU_LABEL_MAX_LENGTH];
      struct menu_row_text fields;
      char wrapped_sublabel_str[MENU_LABEL_MAX_LENGTH];
   } draw_entry;
};

typedef struct ozone_handle ozone_handle_t;

static const float ozone_sidebar_gradient_top_light[16]                     = {
   0.94f,  0.94f,  0.94f,  1.00f,
   0.94f,  0.94f,  0.94f,  1.00f,
   0.922f, 0.922f, 0.922f, 1.00f,
   0.922f, 0.922f, 0.922f, 1.00f,
};

static const float ozone_sidebar_gradient_bottom_light[16]                  = {
   0.922f, 0.922f, 0.922f, 1.00f,
   0.922f, 0.922f, 0.922f, 1.00f,
   0.94f,  0.94f,  0.94f,  1.00f,
   0.94f,  0.94f,  0.94f,  1.00f,
};

static const float ozone_sidebar_gradient_top_dark[16]                      = {
   0.2f,  0.2f,  0.2f,  1.00f,
   0.2f,  0.2f,  0.2f,  1.00f,
   0.18f, 0.18f, 0.18f, 1.00f,
   0.18f, 0.18f, 0.18f, 1.00f,
};

static const float ozone_sidebar_gradient_bottom_dark[16]                   = {
   0.18f, 0.18f, 0.18f, 1.00f,
   0.18f, 0.18f, 0.18f, 1.00f,
   0.2f,  0.2f,  0.2f,  1.00f,
   0.2f,  0.2f,  0.2f,  1.00f,
};

static const float ozone_sidebar_gradient_top_nord[16]                      = {
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.1921569f, 0.2196078f, 0.2705882f, 0.9f,
   0.1921569f, 0.2196078f, 0.2705882f, 0.9f,
};

static const float ozone_sidebar_gradient_bottom_nord[16]                   = {
   0.1921569f, 0.2196078f, 0.2705882f, 0.9f,
   0.1921569f, 0.2196078f, 0.2705882f, 0.9f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
};

static const float ozone_sidebar_gradient_top_gruvbox_dark[16]              = {
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1686275f, 0.1686275f, 0.1686275f, 0.9f,
   0.1686275f, 0.1686275f, 0.1686275f, 0.9f,
};

static const float ozone_sidebar_gradient_bottom_gruvbox_dark[16]           = {
   0.1686275f, 0.1686275f, 0.1686275f, 0.9f,
   0.1686275f, 0.1686275f, 0.1686275f, 0.9f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
};

static const float ozone_sidebar_gradient_top_boysenberry[16]               = {
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.19215686274f, 0.0f,           0.04705882352f, 1.00f,
   0.19215686274f, 0.0f,           0.04705882352f, 1.00f,
};

static const float ozone_sidebar_gradient_bottom_boysenberry[16]            = {
   0.19215686274f, 0.0f,           0.04705882352f, 1.00f,
   0.19215686274f, 0.0f,           0.04705882352f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
};

static const float ozone_sidebar_gradient_top_hacking_the_kernel[16]        = {
   0.0f, 0.13333333f, 0.0f, 1.0f,
   0.0f, 0.13333333f, 0.0f, 1.0f,
   0.0f, 0.13333333f, 0.0f, 1.0f,
   0.0f, 0.13333333f, 0.0f, 1.0f,
};

static const float ozone_sidebar_gradient_bottom_hacking_the_kernel[16]     = {
   0.0f, 0.0666666f,  0.0f, 1.0f,
   0.0f, 0.0666666f,  0.0f, 1.0f,
   0.0f, 0.13333333f, 0.0f, 1.0f,
   0.0f, 0.13333333f, 0.0f, 1.0f,
};

static const float ozone_sidebar_background_gray_dark[16]                   =
   COLOR_HEX_TO_FLOAT(0x101010, 0.0f);

static const float ozone_sidebar_background_gray_light[16]                  =
   COLOR_HEX_TO_FLOAT(0x202020, 0.0f);

static const float ozone_sidebar_background_light[16]                       = {
   0.94f, 0.94f, 0.94f, 1.00f,
   0.94f, 0.94f, 0.94f, 1.00f,
   0.94f, 0.94f, 0.94f, 1.00f,
   0.94f, 0.94f, 0.94f, 1.00f,
};

static const float ozone_sidebar_background_dark[16]                        = {
   0.2f, 0.2f, 0.2f, 1.00f,
   0.2f, 0.2f, 0.2f, 1.00f,
   0.2f, 0.2f, 0.2f, 1.00f,
   0.2f, 0.2f, 0.2f, 1.00f,
};

static const float ozone_sidebar_background_nord[16]                        = {
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
   0.2078431f, 0.2352941f, 0.2901961f, 1.0f,
};

static const float ozone_sidebar_background_gruvbox_dark[16]                = {
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
   0.1960784f, 0.1882353f, 0.1843137f, 1.0f,
};

static const float ozone_sidebar_background_boysenberry[16]                 = {
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 1.00f,
};

static const float ozone_sidebar_background_hacking_the_kernel[16]          = {
   0.0f, 0.1333333f, 0.0f, 1.0f,
   0.0f, 0.1333333f, 0.0f, 1.0f,
   0.0f, 0.1333333f, 0.0f, 1.0f,
   0.0f, 0.1333333f, 0.0f, 1.0f,
};

static const float ozone_sidebar_background_twilight_zone[16]               = {
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
};

static const float ozone_sidebar_background_dracula[16]                     = {
   0.2666666f, 0.2784314f, 0.3529412f, 1.0f,
   0.2666666f, 0.2784314f, 0.3529412f, 1.0f,
   0.2666666f, 0.2784314f, 0.3529412f, 1.0f,
   0.2666666f, 0.2784314f, 0.3529412f, 1.0f,
};

static const float ozone_sidebar_background_evergarden[16]                  =
   COLOR_HEX_TO_FLOAT(0x1C2225, 1.0f);

static const float ozone_sidebar_background_selenium[16]              = {
   0.1019608f, 0.1019608f, 0.1019608f, 1.0f,
   0.1019608f, 0.1019608f, 0.1019608f, 1.0f,
   0.1019608f, 0.1019608f, 0.1019608f, 1.0f,
   0.1019608f, 0.1019608f, 0.1019608f, 1.0f,
};
static const float ozone_sidebar_background_solarized_dark[16]              = {
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
};

static const float ozone_sidebar_background_solarized_light[16]             = {
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
};

static const float ozone_sidebar_background_purple_rain[16] = {
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
};

static const float ozone_background_libretro_running_gray_dark[16]          =
   COLOR_HEX_TO_FLOAT(0x101010, 1.0f);

static const float ozone_background_libretro_running_gray_light[16]         =
   COLOR_HEX_TO_FLOAT(0x202020, 1.0f);

static const float ozone_background_libretro_running_light[16]              = {
   0.690f, 0.690f, 0.690f, 0.75f,
   0.690f, 0.690f, 0.690f, 0.75f,
   0.922f, 0.922f, 0.922f, 1.0f,
   0.922f, 0.922f, 0.922f, 1.0f
};

static const float ozone_background_libretro_running_dark[16]               = {
   0.176f, 0.176f, 0.176f, 0.75f,
   0.176f, 0.176f, 0.176f, 0.75f,
   0.178f, 0.178f, 0.178f, 1.0f,
   0.178f, 0.178f, 0.178f, 1.0f,
};

static const float ozone_background_libretro_running_nord[16]               = {
   0.1803922f, 0.2039216f, 0.2509804f, 0.75f,
   0.1803922f, 0.2039216f, 0.2509804f, 0.75f,
   0.1803922f, 0.2039216f, 0.2509804f, 1.0f,
   0.1803922f, 0.2039216f, 0.2509804f, 1.0f,
};

static const float ozone_background_libretro_running_gruvbox_dark[16]       = {
   0.1568627f, 0.1568627f, 0.1568627f, 0.75f,
   0.1568627f, 0.1568627f, 0.1568627f, 0.75f,
   0.1568627f, 0.1568627f, 0.1568627f, 1.0f,
   0.1568627f, 0.1568627f, 0.1568627f, 1.0f,
};

static const float ozone_background_libretro_running_boysenberry[16]        = {
   0.27058823529f, 0.09803921568f, 0.14117647058f, 0.75f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 0.75f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 0.75f,
   0.27058823529f, 0.09803921568f, 0.14117647058f, 0.75f,
};

static const float ozone_background_libretro_running_hacking_the_kernel[16] = {
   0.0f, 0.0666666f, 0.0f, 0.75f,
   0.0f, 0.0666666f, 0.0f, 0.75f,
   0.0f, 0.0666666f, 0.0f, 1.0f,
   0.0f, 0.0666666f, 0.0f, 1.0f,
};

static const float ozone_background_libretro_running_twilight_zone[16]      = {
   0.0078431f, 0.0f, 0.0156862f, 0.75f,
   0.0078431f, 0.0f, 0.0156862f, 0.75f,
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
   0.0078431f, 0.0f, 0.0156862f, 1.0f,
};

static const float ozone_background_libretro_running_dracula[16]            = {
   0.1568627f, 0.1647058f, 0.2117647f, 0.75f,
   0.1568627f, 0.1647058f, 0.2117647f, 0.75f,
   0.1568627f, 0.1647058f, 0.2117647f, 1.0f,
   0.1568627f, 0.1647058f, 0.2117647f, 1.0f,
};

static const float ozone_background_libretro_running_evergarden[16]            = {
   0.1568627f, 0.1647058f, 0.2117647f, 0.75f,
   0.1568627f, 0.1647058f, 0.2117647f, 0.75f,
   0.1568627f, 0.1647058f, 0.2117647f, 1.0f,
   0.1568627f, 0.1647058f, 0.2117647f, 1.0f,
};

static const float ozone_background_libretro_running_selenium[16]     = {
   0.1647059f, 0.1647059f, 0.1647059f, 1.0f,
   0.1647059f, 0.1647059f, 0.1647059f, 1.0f,
   0.1647059f, 0.1647059f, 0.1647059f, 1.0f,
   0.1647059f, 0.1647059f, 0.1647059f, 1.0f,
};
static const float ozone_background_libretro_running_solarized_dark[16]     = {
   0.0000000f, 0.1294118f, 0.1725490f, .85f,
   0.0000000f, 0.1294118f, 0.1725490f, .85f,
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
   0.0000000f, 0.1294118f, 0.1725490f, 1.0f,
};

static const float ozone_background_libretro_running_solarized_light[16]    = {
   1.0000000f, 1.0000000f, 0.9294118f, 0.85f,
   1.0000000f, 1.0000000f, 0.9294118f, 0.85f,
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
   1.0000000f, 1.0000000f, 0.9294118f, 1.0f,
};

static const float ozone_background_libretro_running_purple_rain[16] = {
   0.0862745f, 0.0f, 0.1294117f, 0.75f,
   0.0862745f, 0.0f, 0.1294117f, 0.75f,
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
   0.0862745f, 0.0f, 0.1294117f, 1.0f,
};

static const float ozone_border_gray[16]                 = COLOR_HEX_TO_FLOAT(0x303030, 1.0f);

static const float ozone_border_0_light[16]              = COLOR_HEX_TO_FLOAT(0x50EFD9, 1.00);
static const float ozone_border_1_light[16]              = COLOR_HEX_TO_FLOAT(0x0DB6D5, 1.00);

static const float ozone_border_0_dark[16]               = COLOR_HEX_TO_FLOAT(0x198AC6, 1.00);
static const float ozone_border_1_dark[16]               = COLOR_HEX_TO_FLOAT(0x89F1F2, 1.00);

static const float ozone_border_0_nord[16]               = COLOR_HEX_TO_FLOAT(0x5E81AC, 1.0f);
static const float ozone_border_1_nord[16]               = COLOR_HEX_TO_FLOAT(0x88C0D0, 1.0f);

static const float ozone_border_0_gruvbox_dark[16]       = COLOR_HEX_TO_FLOAT(0xAF3A03, 1.0f);
static const float ozone_border_1_gruvbox_dark[16]       = COLOR_HEX_TO_FLOAT(0xFE8019, 1.0f);

static const float ozone_border_0_boysenberry[16]        = COLOR_HEX_TO_FLOAT(0x50EFD9, 1.00);
static const float ozone_border_1_boysenberry[16]        = COLOR_HEX_TO_FLOAT(0x0DB6D5, 1.00);

static const float ozone_border_0_hacking_the_kernel[16] = COLOR_HEX_TO_FLOAT(0x008C00, 1.0f);
static const float ozone_border_1_hacking_the_kernel[16] = COLOR_HEX_TO_FLOAT(0x00E000, 1.0f);

static const float ozone_border_0_twilight_zone[16]      = COLOR_HEX_TO_FLOAT(0xC3A0E0, 1.0f);
static const float ozone_border_1_twilight_zone[16]      = COLOR_HEX_TO_FLOAT(0x9B61CC, 1.0f);

static const float ozone_border_0_dracula[16]            = COLOR_HEX_TO_FLOAT(0xBD93F9, 1.0f);
static const float ozone_border_1_dracula[16]            = COLOR_HEX_TO_FLOAT(0xFF79C6, 1.0f);

static const float ozone_border_0_evergarden[16]         = COLOR_HEX_TO_FLOAT(0xCBE3B3, 1.0f);
static const float ozone_border_1_evergarden[16]         = COLOR_HEX_TO_FLOAT(0xB3E6DB, 1.0f);

static const float ozone_border_0_selenium[16]           = COLOR_HEX_TO_FLOAT(0x91a666, 1.0f);
static const float ozone_border_1_selenium[16]           = COLOR_HEX_TO_FLOAT(0x566646, 1.0f);

static const float ozone_border_0_solarized_dark[16]     = COLOR_HEX_TO_FLOAT(0x67ECE2, 1.0f);
static const float ozone_border_1_solarized_dark[16]     = COLOR_HEX_TO_FLOAT(0x2AA198, 1.0f);

static const float ozone_border_0_solarized_light[16]    = COLOR_HEX_TO_FLOAT(0x8F120F, 1.0f);
static const float ozone_border_1_solarized_light[16]    = COLOR_HEX_TO_FLOAT(0xDC322F, 1.0f);

static const float ozone_border_0_purple_rain[16]        = COLOR_HEX_TO_FLOAT(0xC3A0E0, 1.0f);
static const float ozone_border_1_purple_rain[16]        = COLOR_HEX_TO_FLOAT(0x8C3DCC, 1.0f);

static ozone_theme_t ozone_theme_light = {
   COLOR_HEX_TO_FLOAT(0xEBEBEB, 1.00f),                  /* background */
   ozone_background_libretro_running_light,              /* background_libretro_running */

   COLOR_HEX_TO_FLOAT(0x2B2B2B, 1.00f),                  /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0x333333, 1.00f),                  /* text */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* selection */
   COLOR_HEX_TO_FLOAT(0x10BEC5, 1.00f),                  /* selection_border */
   COLOR_HEX_TO_FLOAT(0xCDCDCD, 1.00f),                  /* entries_border */
   COLOR_HEX_TO_FLOAT(0x333333, 1.00f),                  /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x374CFF, 1.00f),                  /* text_selected */
   COLOR_HEX_TO_FLOAT(0xF0F0F0, 1.00f),                  /* message_background */

   0x333333FF,                                           /* text_rgba */
   0x333333FF,                                           /* text_sidebar_rgba */
   0x374CFFFF,                                           /* text_selected_rgba */
   0x404040FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xEBEBEB,                                             /* screensaver_tint */

   ozone_sidebar_background_light,                       /* sidebar_background */
   ozone_sidebar_gradient_top_light,                     /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_light,                  /* sidebar_bottom_gradient */

   ozone_border_0_light,                                 /* cursor_border_0 */
   ozone_border_1_light,                                 /* cursor_border_1 */

   {0},                                                  /* textures */

   "light"                                               /* name */
};

static ozone_theme_t ozone_theme_dark = {
   COLOR_HEX_TO_FLOAT(0x2D2D2D, 1.00f),                  /* background */
   ozone_background_libretro_running_dark,               /* background_libretro_running */

   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* text */
   COLOR_HEX_TO_FLOAT(0x212227, 1.00f),                  /* selection */
   COLOR_HEX_TO_FLOAT(0x2DA3CB, 1.00f),                  /* selection_border */
   COLOR_HEX_TO_FLOAT(0x51514F, 1.00f),                  /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x00D9AE, 1.00f),                  /* text_selected */
   COLOR_HEX_TO_FLOAT(0x464646, 1.00f),                  /* message_background */

   0xFFFFFFFF,                                           /* text_rgba */
   0xFFFFFFFF,                                           /* text_sidebar_rgba */
   0x00FFC5FF,                                           /* text_selected_rgba */
   0x9F9FA1FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFFFFFF,                                             /* screensaver_tint */

   ozone_sidebar_background_dark,                        /* sidebar_background */
   ozone_sidebar_gradient_top_dark,                      /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_dark,                   /* sidebar_bottom_gradient */

   ozone_border_0_dark,                                  /* cursor_border_0 */
   ozone_border_1_dark,                                  /* cursor_border_1 */

   {0},                                                  /* textures */

   "dark"                                                /* name */
};

static ozone_theme_t ozone_theme_nord = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x2E3440, 1.0f),                   /* background */
   ozone_background_libretro_running_nord,               /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0xD8DEE9, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xECEFF4, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x232730, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x73A1BE, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x4C566A, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xE5E9F0, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xA9C791, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x434C5E, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xECEFF4FF,                                           /* text_rgba */
   0xECEFF4FF,                                           /* text_sidebar_rgba */
   0xA9C791FF,                                           /* text_selected_rgba */
   0x8FBCBBFF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xECEFF4,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_nord,                        /* sidebar_background */
   ozone_sidebar_gradient_top_nord,                      /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_nord,                   /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_nord,                                  /* cursor_border_0 */
   ozone_border_1_nord,                                  /* cursor_border_1 */

   {0},                                                  /* textures */

   "nord"                                                /* name */
};

static ozone_theme_t ozone_theme_gruvbox_dark = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x282828, 1.0f),                   /* background */
   ozone_background_libretro_running_gruvbox_dark,       /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0xD5C4A1, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xEBDBB2, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x1D2021, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0xD75D0E, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x665C54, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xEBDBB2, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x8EC07C, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x32302F, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xEBDBB2FF,                                           /* text_rgba */
   0xEBDBB2FF,                                           /* text_sidebar_rgba */
   0x8EC07CFF,                                           /* text_selected_rgba */
   0xD79921FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xEBDBB2,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_gruvbox_dark,                /* sidebar_background */
   ozone_sidebar_gradient_top_gruvbox_dark,              /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_gruvbox_dark,           /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_gruvbox_dark,                          /* cursor_border_0 */
   ozone_border_1_gruvbox_dark,                          /* cursor_border_1 */

   {0},                                                  /* textures */

   "gruvbox_dark"                                        /* name */
};

static ozone_theme_t ozone_theme_boysenberry = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x31000C, 1.0f),                   /* background */
   ozone_background_libretro_running_boysenberry,        /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x85535F, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xEBDBB2, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x4E2A35, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0xD599FF, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x73434C, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFEBCFF, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xD599FF, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x32302F, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xFEBCFFFF,                                           /* text_rgba */
   0xFEBCFFFF,                                           /* text_sidebar_rgba */
   0xFEBCFFFF,                                           /* text_selected_rgba */
   0xD599FFFF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFEBCFF,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_boysenberry,                 /* sidebar_background */
   ozone_sidebar_gradient_top_boysenberry,               /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_boysenberry,            /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_boysenberry,                           /* cursor_border_0 */
   ozone_border_1_boysenberry,                           /* cursor_border_1 */

   {0},                                                  /* textures */

   "boysenberry"                                         /* name */
};

static ozone_theme_t ozone_theme_hacking_the_kernel = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x001100, 1.0f),                   /* background */
   ozone_background_libretro_running_hacking_the_kernel, /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x17C936, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0x00FF29, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x003400, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x1BDA3C, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x008C00, 0.1f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0x00FF00, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x8EC07C, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x0D0E0F, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0x00E528FF,                                           /* text_rgba */
   0x00E528FF,                                           /* text_sidebar_rgba */
   0x83FF83FF,                                           /* text_selected_rgba */
   0x53E63DFF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0x00E528,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_hacking_the_kernel,          /* sidebar_background */
   ozone_sidebar_gradient_top_hacking_the_kernel,        /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_hacking_the_kernel,     /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_hacking_the_kernel,                    /* cursor_border_0 */
   ozone_border_1_hacking_the_kernel,                    /* cursor_border_1 */

   {0},                                                  /* textures */

   "hacking_the_kernel"                                  /* name */
};

static ozone_theme_t ozone_theme_twilight_zone = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x020004, 1.0f),                   /* background */
   ozone_background_libretro_running_twilight_zone,      /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x5B5069, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xF7F0FA, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x232038, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x9B61CC, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0xC27AFF, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xB78CC8, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0xB78CC8, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xFDFCFEFF,                                           /* text_rgba */
   0xFDFCFEFF,                                           /* text_sidebar_rgba */
   0xB78CC8FF,                                           /* text_selected_rgba */
   0x9A6C99FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFDFCFE,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_twilight_zone,               /* sidebar_background */
   ozone_sidebar_background_twilight_zone,               /* sidebar_top_gradient */
   ozone_sidebar_background_twilight_zone,               /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_twilight_zone,                         /* cursor_border_0 */
   ozone_border_1_twilight_zone,                         /* cursor_border_1 */

   {0},                                                  /* textures */

   "twilight_zone"                                       /* name */
};

static ozone_theme_t ozone_theme_dracula = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x282A36, 1.0f),                   /* background */
   ozone_background_libretro_running_dracula,            /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x282A36, 0.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xF8F8F2, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x44475A, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x44475A, 0.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x282A36, 0.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xF8F8F2, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xFF79C6, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x6272A4, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xF8F8F2FF,                                           /* text_rgba */
   0xF8F8F2FF,                                           /* text_sidebar_rgba */
   0xFF79C6FF,                                           /* text_selected_rgba */
   0x6272A4FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xF8F8F2,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_dracula,                     /* sidebar_background */
   ozone_sidebar_background_dracula,                     /* sidebar_top_gradient */
   ozone_sidebar_background_dracula,                     /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_dracula,                               /* cursor_border_0 */
   ozone_border_1_dracula,                               /* cursor_border_1 */

   {0},                                                  /* textures */

   "dracula"                                             /* name */
};

static ozone_theme_t ozone_theme_evergarden = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x232A2E, 1.0f),                   /* background */
   ozone_background_libretro_running_evergarden,         /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x374145, 0.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xF8F9E8, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x3D494D, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x3D494D, 0.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x374145, 0.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xF8F9E8, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xCBE3B3, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x96B4AA, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xF8F9E8FF,                                           /* text_rgba */
   0xF8F9E8FF,                                           /* text_sidebar_rgba */
   0xCBE3B3FF,                                           /* text_selected_rgba */
   0x96B4AAFF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xF8F9E8,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_evergarden,                  /* sidebar_background */
   ozone_sidebar_background_evergarden,                  /* sidebar_top_gradient */
   ozone_sidebar_background_evergarden,                  /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_evergarden,                            /* cursor_border_0 */
   ozone_border_1_evergarden,                            /* cursor_border_1 */

   {0},                                                  /* textures */

   "evergarden"                                          /* name */
};

static ozone_theme_t ozone_theme_solarized_dark = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x002B36, 1.0f),                   /* background */
   ozone_background_libretro_running_solarized_dark,     /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x839496, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0x93A1A1, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x073642, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x2AA198, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x073642, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0x268BD2, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x93A1A1, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x002B36, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0x93A1A1FF,                                           /* text_rgba */
   0x93A1A1FF,                                           /* text_sidebar_rgba */
   0x2AA198FF,                                           /* text_selected_rgba */
   0x657B83FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0x073642,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_solarized_dark,              /* sidebar_background */
   ozone_sidebar_background_solarized_dark,              /* sidebar_top_gradient */
   ozone_sidebar_background_solarized_dark,              /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_solarized_dark,                        /* cursor_border_0 */
   ozone_border_1_solarized_dark,                        /* cursor_border_1 */

   {0},                                                  /* textures */

   "solarized_dark"                                      /* name */
};

static ozone_theme_t ozone_theme_solarized_light = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0xFDF6E3, 1.0f),                   /* background */
   ozone_background_libretro_running_solarized_light,    /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x657B83, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0x586E75, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0xEEE8D5, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0xDC322F, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0xEEE8D5, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xCB4B16, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x586E75, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0xFDF6E3, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0x586E75FF,                                           /* text_rgba */
   0x586E75FF,                                           /* text_sidebar_rgba */
   0xDC322FFF,                                           /* text_selected_rgba */
   0x839496FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xEEE8D5,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_solarized_light,             /* sidebar_background */
   ozone_sidebar_background_solarized_light,             /* sidebar_top_gradient */
   ozone_sidebar_background_solarized_light,             /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_solarized_light,                       /* cursor_border_0 */
   ozone_border_1_solarized_light,                       /* cursor_border_1 */

   {0},                                                  /* textures */

   "solarized_light"                                     /* name */
};

static ozone_theme_t ozone_theme_gray_dark = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x101010, 1.0f),                   /* background */
   ozone_background_libretro_running_gray_dark,          /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x303030, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x303030, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x101010, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x202020, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xC0C0C0FF,                                           /* text_rgba */
   0x808080FF,                                           /* text_sidebar_rgba */
   0xFFFFFFFF,                                           /* text_selected_rgba */
   0x606060FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFFFFFF,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_gray_dark,                   /* sidebar_background */
   ozone_sidebar_background_gray_dark,                   /* sidebar_top_gradient */
   ozone_sidebar_background_gray_dark,                   /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_gray,                                    /* cursor_border_0 */
   ozone_border_gray,                                    /* cursor_border_1 */

   {0},                                                  /* textures */

   /* No theme assets */
   NULL,                                                 /* name */
};

static ozone_theme_t ozone_theme_gray_light = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x202020, 1.0f),                   /* background */
   ozone_background_libretro_running_gray_light,         /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x101010, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x101010, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x202020, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x202020, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xC0C0C0FF,                                           /* text_rgba */
   0x808080FF,                                           /* text_sidebar_rgba */
   0xFFFFFFFF,                                           /* text_selected_rgba */
   0x606060FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFFFFFF,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_gray_light,                  /* sidebar_background */
   ozone_sidebar_background_gray_light,                  /* sidebar_top_gradient */
   ozone_sidebar_background_gray_light,                  /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_gray,                                    /* cursor_border_0 */
   ozone_border_gray,                                    /* cursor_border_1 */

   {0},                                                  /* textures */

   /* No theme assets */
   NULL,                                                 /* name */
};

static ozone_theme_t ozone_theme_purple_rain = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x160021, 1.0f),                   /* background */
   ozone_background_libretro_running_purple_rain,        /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0xAA00CC, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x660099, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x660099, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0xAA00CC, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x660099, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xFFFFFFFF,                                           /* text_rgba */
   0xFFFFFFFF,                                           /* text_sidebar_rgba */
   0xFFFFFFFF,                                           /* text_selected_rgba */
   0xFFFFFFFF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0xFFFFFF,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_purple_rain,                 /* sidebar_background */
   ozone_sidebar_background_purple_rain,                 /* sidebar_top_gradient */
   ozone_sidebar_background_purple_rain,                 /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_purple_rain,                           /* cursor_border_0 */
   ozone_border_1_purple_rain,                           /* cursor_border_1 */

   {0},                                                  /* textures */

   "purple_rain"                                         /* name */
};

static ozone_theme_t ozone_theme_selenium = {
   /* Background color */
   COLOR_HEX_TO_FLOAT(0x2a2a2a, 1.0f),                   /* background */
   ozone_background_libretro_running_selenium,     /* background_libretro_running */

   /* Float colors for quads and icons */
   COLOR_HEX_TO_FLOAT(0x6c6c6c, 1.0f),                   /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xa6a6a6, 1.0f),                   /* text */
   COLOR_HEX_TO_FLOAT(0x566646, 1.0f),                   /* selection */
   COLOR_HEX_TO_FLOAT(0x91a666, 1.0f),                   /* selection_border */
   COLOR_HEX_TO_FLOAT(0x666666, 1.0f),                   /* entries_border */
   COLOR_HEX_TO_FLOAT(0xa6a6a6, 1.0f),                   /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x91a666, 1.0f),                   /* text_selected */
   COLOR_HEX_TO_FLOAT(0x1a1a1a, 1.0f),                   /* message_background */

   /* RGBA colors for text */
   0xA6A6A6FF,                                           /* text_rgba */
   0xA6A6A6FF,                                           /* text_sidebar_rgba */
   0x91a666FF,                                           /* text_selected_rgba */
   0x666666FF,                                           /* text_sublabel_rgba */

   /* Screensaver 'tint' (RGB24) */
   0x1a1a1a,                                             /* screensaver_tint */

   /* Sidebar color */
   ozone_sidebar_background_selenium,              /* sidebar_background */
   ozone_sidebar_background_selenium,              /* sidebar_top_gradient */
   ozone_sidebar_background_selenium,              /* sidebar_bottom_gradient */

   /* Fancy cursor colors */
   ozone_border_0_selenium,                        /* cursor_border_0 */
   ozone_border_1_selenium,                        /* cursor_border_1 */

   {0},                                                  /* textures */

   /* No theme assets */
   NULL,                                            /* name */
};

/* Omarchy: colours read from "ozone_omarchy.cfg" next to retroarch.cfg
 * (keys 0xRRGGBB), so an external program can keep the menu in sync
 * with the desktop palette. A key left out keeps its default. */
static float ozone_sidebar_background_omarchy[16]      = COLOR_HEX_TO_FLOAT(0x333333, 1.00f);
static float ozone_sidebar_gradient_top_omarchy[16]    = COLOR_HEX_TO_FLOAT(0x333333, 1.00f);
static float ozone_sidebar_gradient_bottom_omarchy[16] = COLOR_HEX_TO_FLOAT(0x2D2D2D, 1.00f);
static float ozone_border_0_omarchy[16]                = COLOR_HEX_TO_FLOAT(0x2DA3CB, 1.00f);
static float ozone_border_1_omarchy[16]                = COLOR_HEX_TO_FLOAT(0x2DA3CB, 1.00f);

/* RGB follows ozone_background; the alpha gradient is kept */
static float ozone_background_libretro_running_omarchy[16]  = {
   0.176f, 0.176f, 0.176f, 0.75f,
   0.176f, 0.176f, 0.176f, 0.75f,
   0.176f, 0.176f, 0.176f, 1.0f,
   0.176f, 0.176f, 0.176f, 1.0f,
};

/* No name: there is no icon set for a palette chosen at runtime, so
 * the cursor and checkmark are drawn in the theme's own colours */
static ozone_theme_t ozone_theme_omarchy = {
   COLOR_HEX_TO_FLOAT(0x2D2D2D, 1.00f),                  /* background */
   ozone_background_libretro_running_omarchy,            /* background_libretro_running */

   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* header_footer_separator */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* text */
   COLOR_HEX_TO_FLOAT(0x212227, 1.00f),                  /* selection */
   COLOR_HEX_TO_FLOAT(0x2DA3CB, 1.00f),                  /* selection_border */
   COLOR_HEX_TO_FLOAT(0x51514F, 1.00f),                  /* entries_border */
   COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.00f),                  /* entries_icon */
   COLOR_HEX_TO_FLOAT(0x00D9AE, 1.00f),                  /* text_selected */
   COLOR_HEX_TO_FLOAT(0x464646, 1.00f),                  /* message_background */

   0xFFFFFFFF,                                           /* text_rgba */
   0xFFFFFFFF,                                           /* text_sidebar_rgba */
   0x00FFC5FF,                                           /* text_selected_rgba */
   0x9F9FA1FF,                                           /* text_sublabel_rgba */

   0xFFFFFF,                                             /* screensaver_tint */

   ozone_sidebar_background_omarchy,                     /* sidebar_background */
   ozone_sidebar_gradient_top_omarchy,                   /* sidebar_top_gradient */
   ozone_sidebar_gradient_bottom_omarchy,                /* sidebar_bottom_gradient */

   ozone_border_0_omarchy,                               /* cursor_border_0 */
   ozone_border_1_omarchy,                               /* cursor_border_1 */

   {0},                                                  /* textures */

   NULL                                                  /* name */
};

enum ozone_omarchy_key
{
   OZONE_OMARCHY_BACKGROUND = 0,
   OZONE_OMARCHY_SIDEBAR,
   OZONE_OMARCHY_ACCENT,
   OZONE_OMARCHY_TEXT,
   OZONE_OMARCHY_TEXT_SUBLABEL,
   OZONE_OMARCHY_SELECTION,
   OZONE_OMARCHY_ENTRIES_BORDER,
   OZONE_OMARCHY_MESSAGE_BACKGROUND,
   OZONE_OMARCHY_KEY_LAST
};

static const char *const ozone_omarchy_keys[OZONE_OMARCHY_KEY_LAST] = {
   "ozone_background",
   "ozone_sidebar",
   "ozone_accent",
   "ozone_text",
   "ozone_text_sublabel",
   "ozone_selection",
   "ozone_entries_border",
   "ozone_message_background"
};

typedef struct
{
   char path[PATH_MAX_LENGTH];
   unsigned rgb[OZONE_OMARCHY_KEY_LAST];
   unsigned set;  /* bit per enum ozone_omarchy_key */
} ozone_omarchy_palette_t;

/* A parsed palette waiting for the frame path, which owns the theme */
static ozone_ptr_t ozone_omarchy_pending;
/* Main thread */
static bool ozone_omarchy_loading;
static bool ozone_omarchy_alive;

static void ozone_omarchy_hex16(float *dst, unsigned hex)
{
   unsigned i;
   float r = HEX_R(hex);
   float g = HEX_G(hex);
   float b = HEX_B(hex);
   for (i = 0; i < 16; i += 4)
   {
      dst[i]     = r;
      dst[i + 1] = g;
      dst[i + 2] = b;
      dst[i + 3] = 1.0f;
   }
}

#define OZONE_OMARCHY_RGB(p, key, def) \
   (((p)->set & (1u << (key))) ? (p)->rgb[(key)] : (unsigned)(def))

/* Frame path: every colour is written, so a key dropped from the
 * file goes back to its default */
static void ozone_omarchy_apply(const ozone_omarchy_palette_t *p)
{
   unsigned i;
   unsigned bg     = OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_BACKGROUND, 0x2D2D2D);
   unsigned accent = OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_ACCENT,     0x2DA3CB);
   unsigned text   = OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_TEXT,       0xFFFFFF);

   ozone_omarchy_hex16(ozone_theme_omarchy.background, bg);
   for (i = 0; i < 16; i += 4)
   {
      ozone_background_libretro_running_omarchy[i]     = HEX_R(bg);
      ozone_background_libretro_running_omarchy[i + 1] = HEX_G(bg);
      ozone_background_libretro_running_omarchy[i + 2] = HEX_B(bg);
   }

   if (p->set & (1u << OZONE_OMARCHY_SIDEBAR))
   {
      ozone_omarchy_hex16(ozone_sidebar_background_omarchy,      p->rgb[OZONE_OMARCHY_SIDEBAR]);
      ozone_omarchy_hex16(ozone_sidebar_gradient_top_omarchy,    p->rgb[OZONE_OMARCHY_SIDEBAR]);
      ozone_omarchy_hex16(ozone_sidebar_gradient_bottom_omarchy, p->rgb[OZONE_OMARCHY_SIDEBAR]);
   }
   else
   {
      ozone_omarchy_hex16(ozone_sidebar_background_omarchy,      0x333333);
      ozone_omarchy_hex16(ozone_sidebar_gradient_top_omarchy,    0x333333);
      ozone_omarchy_hex16(ozone_sidebar_gradient_bottom_omarchy, 0x2D2D2D);
   }

   ozone_omarchy_hex16(ozone_theme_omarchy.selection_border, accent);
   ozone_omarchy_hex16(ozone_border_0_omarchy,               accent);
   ozone_omarchy_hex16(ozone_border_1_omarchy,               accent);
   if (p->set & (1u << OZONE_OMARCHY_ACCENT))
   {
      ozone_omarchy_hex16(ozone_theme_omarchy.text_selected, accent);
      ozone_theme_omarchy.text_selected_rgba = (accent << 8) | 0xFF;
   }
   else
   {
      ozone_omarchy_hex16(ozone_theme_omarchy.text_selected, 0x00D9AE);
      ozone_theme_omarchy.text_selected_rgba = 0x00FFC5FF;
   }

   ozone_omarchy_hex16(ozone_theme_omarchy.text,                    text);
   ozone_omarchy_hex16(ozone_theme_omarchy.entries_icon,            text);
   ozone_omarchy_hex16(ozone_theme_omarchy.header_footer_separator, text);
   ozone_theme_omarchy.text_rgba          = (text << 8) | 0xFF;
   ozone_theme_omarchy.text_sidebar_rgba  = (text << 8) | 0xFF;
   ozone_theme_omarchy.text_sublabel_rgba = (OZONE_OMARCHY_RGB(p,
            OZONE_OMARCHY_TEXT_SUBLABEL, 0x9F9FA1) << 8) | 0xFF;

   ozone_omarchy_hex16(ozone_theme_omarchy.selection,
         OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_SELECTION, 0x212227));
   ozone_omarchy_hex16(ozone_theme_omarchy.entries_border,
         OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_ENTRIES_BORDER, 0x51514F));
   ozone_omarchy_hex16(ozone_theme_omarchy.message_background,
         OZONE_OMARCHY_RGB(p, OZONE_OMARCHY_MESSAGE_BACKGROUND, 0x464646));
}

static void ozone_omarchy_parse(ozone_omarchy_palette_t *p)
{
   unsigned i;
   config_file_t *conf;

   p->set = 0;
   if (!path_is_valid(p->path))
      return;
   if (!(conf = config_file_new_from_path_to_string(p->path)))
      return;
   for (i = 0; i < OZONE_OMARCHY_KEY_LAST; i++)
      if (config_get_hex(conf, ozone_omarchy_keys[i], &p->rgb[i]))
         p->set |= 1u << i;
   config_file_free(conf);
}

/* Main thread: hands @p to the frame path, dropping one it has not
 * taken yet */
static void ozone_omarchy_publish(ozone_omarchy_palette_t *p)
{
   ozone_omarchy_palette_t *old = (ozone_omarchy_palette_t*)
      ozone_exchange_ptr(&ozone_omarchy_pending, p);
   if (old)
      free(old);
}

/* Main thread */
static ozone_omarchy_palette_t *ozone_omarchy_palette_new(void)
{
   ozone_omarchy_palette_t *p = NULL;
   const char *cfg            = path_get(RARCH_PATH_CONFIG);

   if (!cfg || !*cfg)
      return NULL;
   if (!(p = (ozone_omarchy_palette_t*)calloc(1, sizeof(*p))))
      return NULL;
   fill_pathname_basedir(p->path, cfg, sizeof(p->path));
   strlcat(p->path, "ozone_omarchy.cfg", sizeof(p->path));
   return p;
}

static void ozone_omarchy_task_handler(retro_task_t *task)
{
   ozone_omarchy_palette_t *p = (ozone_omarchy_palette_t*)task->state;
   if (p && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      ozone_omarchy_parse(p);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void ozone_omarchy_task_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   (void)task_data;
   (void)user_data;
   (void)err;
   ozone_omarchy_loading = false;
   if (ozone_omarchy_alive && task && task->state)
   {
      ozone_omarchy_publish((ozone_omarchy_palette_t*)task->state);
      task->state = NULL;
   }
}

static void ozone_omarchy_task_free(retro_task_t *task)
{
   if (task && task->state)
      free(task->state);
}

/* Main thread: re-reads the file off the frame loop */
static void ozone_omarchy_reload(void)
{
   retro_task_t *task;
   ozone_omarchy_palette_t *p;

   if (ozone_omarchy_loading)
      return;
   if (!(p = ozone_omarchy_palette_new()))
      return;
   if (!(task = task_init()))
   {
      free(p);
      return;
   }
   task->handler         = ozone_omarchy_task_handler;
   task->state           = p;
   task->title           = NULL;
   task->callback        = ozone_omarchy_task_callback;
   task->cleanup         = ozone_omarchy_task_free;
   ozone_omarchy_loading = true;
   task_queue_push(task);
}

static ozone_theme_t *ozone_themes[] = {
   &ozone_theme_light,
   &ozone_theme_dark,
   &ozone_theme_nord,
   &ozone_theme_gruvbox_dark,
   &ozone_theme_boysenberry,
   &ozone_theme_hacking_the_kernel,
   &ozone_theme_twilight_zone,
   &ozone_theme_dracula,
   &ozone_theme_solarized_dark,
   &ozone_theme_solarized_light,
   &ozone_theme_gray_dark,
   &ozone_theme_gray_light,
   &ozone_theme_purple_rain,
   &ozone_theme_selenium,
   &ozone_theme_evergarden,
   &ozone_theme_omarchy,
};

/* Forward declarations */
static void ozone_set_header(ozone_handle_t *ozone);
static void ozone_set_header_icon(ozone_handle_t *ozone, uint8_t header_icon);
static void ozone_animation_list_alpha(ozone_handle_t *ozone, bool fade_in);
static void ozone_cursor_animation_cb(void *userdata);
static void ozone_selection_changed(ozone_handle_t *ozone, bool allow_animation);
static void ozone_unload_thumbnail_textures(void *data);
extern int action_switch_thumbnail(const char *path, const char *label, unsigned type, size_t idx);
extern int action_delete_savestate(const char *path, const char *label, unsigned type, size_t idx);

static INLINE uint8_t ozone_count_lines(const char *str)
{
   unsigned c     = 0;
   uint8_t lines  = 1;

   for (c = 0; str[c]; c++)
      lines += (str[c] == '\n');
   return lines;
}

static void ozone_animate_cursor(ozone_handle_t *ozone,
      float *dst,
      const float *target)
{
   int i;
   gfx_animation_ctx_entry_t entry;

   if (ozone->reduce_motion)
      return;

   entry.easing_enum = OZONE_EASING_XY;
   entry.tag         = (uintptr_t)&ozone->default_theme;
   entry.duration    = ANIMATION_CURSOR_PULSE;
   entry.userdata    = ozone;

   for (i = 0; i < 16; i++)
   {
      if (i == 3 || i == 7 || i == 11 || i == 15)
         continue;

      if (i == 14)
         entry.cb = ozone_cursor_animation_cb;
      else
         entry.cb = NULL;

      entry.subject        = &dst[i];
      entry.target_value   = target[i];

      gfx_animation_push(&entry);
   }
}

static void ozone_cursor_animation_cb(void *userdata)
{
   const float *target   = NULL;
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;

   switch (ozone->theme_dynamic_cursor_state)
   {
      case 0:
         target = ozone->theme->cursor_border_1;
         break;
      case 1:
         target = ozone->theme->cursor_border_0;
         break;
   }

   ozone->theme_dynamic_cursor_state = (ozone->theme_dynamic_cursor_state + 1) % 2;

   ozone_animate_cursor(ozone, ozone->theme_dynamic.cursor_border, target);
}

static void ozone_restart_cursor_animation(ozone_handle_t *ozone)
{
   uintptr_t tag = (uintptr_t)&ozone->default_theme;

   ozone->theme_dynamic_cursor_state = 1;
   memcpy(ozone->theme_dynamic.cursor_border,
         ozone->theme->cursor_border_0,
         sizeof(ozone->theme_dynamic.cursor_border));
   gfx_animation_kill_by_tag(&tag);

   ozone_animate_cursor(ozone,
         ozone->theme_dynamic.cursor_border,
         ozone->theme->cursor_border_1);
}

#define OZONE_COLOR_THEME_ROW(ident, theme, label) { ident, &theme },
static const struct
{
   const char *ident;
   ozone_theme_t *theme;
} ozone_color_themes[] = {
   OZONE_COLOR_THEME_LIST(OZONE_COLOR_THEME_ROW)
};
#undef OZONE_COLOR_THEME_ROW

static void ozone_set_color_theme(ozone_handle_t *ozone,
      const char *color_theme)
{
   unsigned i;
   ozone_theme_t *theme = ozone->default_theme;

   if (!color_theme)
      color_theme = DEFAULT_OZONE_COLOR_THEME;

   for (i = 0; i < ARRAY_SIZE(ozone_color_themes); i++)
      if (string_is_equal(color_theme, ozone_color_themes[i].ident))
      {
         theme = ozone_color_themes[i].theme;
         break;
      }

   ozone->theme = theme;

   memcpy(ozone->theme_dynamic.selection_border,
         ozone->theme->selection_border,
         sizeof(ozone->theme_dynamic.selection_border));
   memcpy(ozone->theme_dynamic.selection,
         ozone->theme->selection,
         sizeof(ozone->theme_dynamic.selection));
   memcpy(ozone->theme_dynamic.entries_border,
         ozone->theme->entries_border,
         sizeof(ozone->theme_dynamic.entries_border));
   memcpy(ozone->theme_dynamic.entries_icon,
         ozone->theme->entries_icon,
         sizeof(ozone->theme_dynamic.entries_icon));
   memcpy(ozone->theme_dynamic.entries_checkmark,
         ozone->pure_white,
         sizeof(ozone->theme_dynamic.entries_checkmark));
   memcpy(ozone->theme_dynamic.cursor_alpha,
         ozone->pure_white,
         sizeof(ozone->theme_dynamic.cursor_alpha));
   memcpy(ozone->theme_dynamic.message_background,
         ozone->theme->message_background,
         sizeof(ozone->theme_dynamic.message_background));

   /* Copy sidebar/background colors into per-instance mutable arrays.
    * The theme arrays are now const; these copies are what gets
    * alpha-mutated per-frame. */
   memcpy(ozone->sidebar_top_gradient,
         ozone->theme->sidebar_top_gradient,
         sizeof(ozone->sidebar_top_gradient));
   memcpy(ozone->sidebar_background,
         ozone->theme->sidebar_background,
         sizeof(ozone->sidebar_background));
   memcpy(ozone->sidebar_bottom_gradient,
         ozone->theme->sidebar_bottom_gradient,
         sizeof(ozone->sidebar_bottom_gradient));
   if (ozone->theme->background_libretro_running)
      memcpy(ozone->background_running,
            ozone->theme->background_libretro_running,
            sizeof(ozone->background_running));

   if (ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS || ozone->flags2 & OZONE_FLAG2_IGNORE_MISSING_ASSETS)
      ozone_restart_cursor_animation(ozone);

   strlcpy(ozone->last_color_theme, color_theme, sizeof(ozone->last_color_theme));
}

static const char *ozone_get_system_theme(void)
{
#ifdef HAVE_LIBNX
   if (R_SUCCEEDED(setsysInitialize()))
   {
      ColorSetId theme;
      setsysGetColorSetId(&theme);
      setsysExit();
      return (theme == ColorSetId_Dark) ? "basic_black" : "basic_white";
   }
   return "basic_white";
#else
   return DEFAULT_OZONE_COLOR_THEME;
#endif
}

/* Running background gradient disabled for now due to
 * rather jarring steps with certain themes because they
 * already have background gradient */
static void ozone_set_background_running_opacity(
      ozone_handle_t *ozone,
      float framebuffer_opacity)
{
#if USE_BG_GRADIENT
   float background_running_alpha_top;
   float background_running_alpha_bottom;
   float *background                            =
         ozone->background_running;

   /* When content is running, background is a
    * gradient that from top to bottom transitions
    * from maximum to minimum opacity
    * > RetroArch default 'framebuffer_opacity'
    *   is 0.900. At this setting:
    *   - Background top has an alpha of 1.0
    *   - Background bottom has an alpha of 0.75 */
   background_running_alpha_top                 = framebuffer_opacity / 0.9f;
   background_running_alpha_top                 = (background_running_alpha_top > 1.0f)
         ?  1.0f
         : (background_running_alpha_top < 0.0f)
               ?  0.0f
               : background_running_alpha_top;

   background_running_alpha_bottom              = (2.5f * framebuffer_opacity) - 1.5f;
   background_running_alpha_bottom              = (background_running_alpha_bottom > 1.0f)
         ?  1.0f
         : (background_running_alpha_bottom < 0.0f)
               ?  0.0f
               : background_running_alpha_bottom;

   background[11]                               = background_running_alpha_top;
   background[15]                               = background_running_alpha_top;
   background[3]                                = background_running_alpha_bottom;
   background[7]                                = background_running_alpha_bottom;
#else
   float *background                            =
         ozone->background_running;

   background[11]                               = framebuffer_opacity;
   background[15]                               = framebuffer_opacity;
   background[3]                                = framebuffer_opacity;
   background[7]                                = framebuffer_opacity;
#endif

   ozone->last_framebuffer_opacity              = framebuffer_opacity;

   /* Set sidebar background to half opacity if transparent —
    * now mutates instance copies, not the const theme arrays */
   if (ozone->sidebar_background[3] > 0)
   {
      gfx_display_set_alpha(ozone->sidebar_top_gradient, 0.5f);
      gfx_display_set_alpha(ozone->sidebar_background, 0.5f);
      gfx_display_set_alpha(ozone->sidebar_bottom_gradient, 0.5f);
   }
}

static unsigned ozone_selected_system_tab(const ozone_handle_t *ozone)
{
   size_t category = ozone->categories_selection_ptr;
   return category <= ozone->system_tab_end && category < ARRAY_SIZE(ozone->tabs)
         ? ozone->tabs[category] : OZONE_SYSTEM_TAB_LAST;
}

static bool ozone_uses_cover_details(const ozone_handle_t *ozone)
{
   if (!ozone->cover_list || ozone->depth != 1
         || !(ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         || ozone->media.settings_open
         || (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
      return false;

   switch (ozone_selected_system_tab(ozone))
   {
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case OZONE_SYSTEM_TAB_IMAGES:
#endif
      case OZONE_SYSTEM_TAB_MUSIC:
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case OZONE_SYSTEM_TAB_VIDEO:
#endif
         return false;
      default:
         return true;
   }
}

/* A game cover row already supplies its own primary artwork. */
static bool ozone_thumbnail_bar_wanted(const ozone_handle_t *ozone)
{
   if (ozone->hide_thumbnail_bar && !ozone->media.settings_open)
      return false;
   if (ozone->player.active)
      return true;
   if (ozone->shader_parameters && !ozone->media.settings_open)
      return ozone->game_preview;
   if (ozone_uses_cover_details(ozone))
      return ozone->cover_details_open;
   return (ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR) != 0;
}

static uintptr_t ozone_entries_icon_get_texture(
      ozone_handle_t *ozone,
      const uintptr_t *icons_tex,
      enum msg_hash_enums enum_idx,
      const char *enum_path,
      const char *enum_label,
      unsigned type,
      bool active)
{
#ifdef HAVE_RQR
   if (type >= MENU_SETTING_QR_SHARE && type <= MENU_SETTING_QR_UNDO)
      return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST + type - MENU_SETTING_QR_SHARE];
#endif
   switch (enum_idx)
   {
      case MENU_ENUM_LABEL_CONTENT_SHOW_ADD_ENTRY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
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
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DISC];
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS];
      case MENU_ENUM_LABEL_ADD_TO_FAVORITES:
      case MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_FAVORITES:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ADD_FAVORITE];
      case MENU_ENUM_LABEL_ADD_TO_PLAYLIST:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_PLAYLIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST];
      case MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
      case MENU_ENUM_LABEL_PARENT_DIRECTORY:
      case MENU_ENUM_LABEL_UNDO_LOAD_STATE:
      case MENU_ENUM_LABEL_UNDO_SAVE_STATE:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_RESET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RESET_CORES:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_UNDO];
      case MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS];
      case MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CHEATS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS];
      case MENU_ENUM_LABEL_DISK_OPTIONS:
      case MENU_ENUM_LABEL_DISK_INDEX:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DISK_OPTIONS];
      case MENU_ENUM_LABEL_DISK_TRAY_EJECT:
      case MENU_ENUM_LABEL_DISK_TRAY_INSERT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
      case MENU_ENUM_LABEL_DISK_IMAGE_APPEND:
      case MENU_ENUM_LABEL_INPUT_PLAYS_AS_ADD:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD];
      case MENU_ENUM_LABEL_SHADER_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SHADERS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
      case MENU_ENUM_LABEL_ACHIEVEMENT_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENT_LIST];
      case MENU_ENUM_LABEL_STATE_SLOT:
      case MENU_ENUM_LABEL_REPLAY_SLOT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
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
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SAVESTATE];
      case MENU_ENUM_LABEL_LOAD_STATE:
      case MENU_ENUM_LABEL_STATE_SLOT_RUN:
      case MENU_ENUM_LABEL_CORE_RESTORE_BACKUP_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE];
      case MENU_ENUM_LABEL_TAKE_SCREENSHOT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_TAKE_SCREENSHOT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SCREENSHOT];
      case MENU_ENUM_LABEL_CORE_LIST_UNLOAD:
      case MENU_ENUM_LABEL_DELETE_ENTRY:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CLOSE_CONTENT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
      case MENU_ENUM_LABEL_RESTART_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESTART_CONTENT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
      case MENU_ENUM_LABEL_VALUE_OZONE_EDIT_CLASSIC:
      case MENU_ENUM_LABEL_RENAME_ENTRY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RENAME];
      case MENU_ENUM_LABEL_RESUME_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESUME_CONTENT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RESUME];
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER:
      case MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE_BROWSER];
      case MENU_ENUM_LABEL_FAVORITES:
      case MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST:
      case MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS:
      case MENU_ENUM_LABEL_DEFERRED_CORE_CONTENT_DIRS_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER];
      case MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RDB];

      /* Menu collection submenus */
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLIST_TABS:
      case MENU_ENUM_LABEL_PLAYLISTS_TAB:
      case MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST:
      case MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST];
      case MENU_ENUM_LABEL_CONTENT_SHOW_HISTORY:
      case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
         return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_HISTORY]);
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES_FIRST:
      case MENU_ENUM_LABEL_GOTO_FAVORITES:
      case MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST:
         return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_FAVORITES]);
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case MENU_ENUM_LABEL_CONTENT_SHOW_IMAGES:
      case MENU_ENUM_LABEL_GOTO_IMAGES:
      case MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST:
         return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_IMAGE]);
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_MUSIC:
      case MENU_ENUM_LABEL_GOTO_MUSIC:
      case MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST:
         return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_MUSIC]);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case MENU_ENUM_LABEL_CONTENT_SHOW_VIDEO:
      case MENU_ENUM_LABEL_GOTO_VIDEO:
      case MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST:
         return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_VIDEO]);
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CURSOR];
      case MENU_ENUM_LABEL_GOTO_EXPLORE:
      case MENU_ENUM_LABEL_EXPLORE_TAB:
         if (!string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_GOTO_EXPLORE)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CURSOR];
      case MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RDB];
#if defined(HAVE_DYNAMIC)
      case MENU_ENUM_LABEL_CONTENT_SHOW_CONTENTLESS_CORES:
#endif
      case MENU_ENUM_LABEL_GOTO_CONTENTLESS_CORES:
      case MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];

      /* Menu icons */
      case MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SETTINGS:
      case MENU_ENUM_LABEL_UPDATE_ASSETS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_QUICKMENU];
      case MENU_ENUM_LABEL_START_CORE:
      case MENU_ENUM_LABEL_CHEAT_START_OR_CONT:
      case MENU_ENUM_LABEL_SESSION_START:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SESSION_START_WITH_CONTENT:
      case MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RUN];
      case MENU_ENUM_LABEL_CORE_ENABLE:
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CORE:
      case MENU_ENUM_LABEL_CORE_LIST:
      case MENU_ENUM_LABEL_DEFERRED_CORE_LIST_SET:
      case MENU_ENUM_LABEL_SIDELOAD_CORE_LIST:
      case MENU_ENUM_LABEL_CORE_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CORE:
      case MENU_ENUM_LABEL_CORE_UPDATER_LIST:
      case MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST:
      case MENU_ENUM_LABEL_UPDATE_INSTALLED_CORES:
      case MENU_ENUM_LABEL_SWITCH_INSTALLED_CORES_PFD:
      case MENU_ENUM_LABEL_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_SESSION_CORE:
      case MENU_ENUM_LABEL_DEFERRED_SESSION_CORE_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      case MENU_ENUM_LABEL_CORE_INFORMATION:
      case MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      case MENU_ENUM_LABEL_CORE_INFO_ENTRY:
            if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_REQUIRED)))
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
            else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_OPTIONAL)))
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INFO];
            else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_REQUIRED))
                  || strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_OPTIONAL)))
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK];
            return 0;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT:
      case MENU_ENUM_LABEL_MENU_SHOW_START_SESSION:
      case MENU_ENUM_LABEL_LOAD_CONTENT_LIST:
      case MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS:
      case MENU_ENUM_LABEL_SCAN_FILE:
      case MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES:
      case MENU_ENUM_LABEL_DEFERRED_CORE_SYSTEM_FILES_LIST:
      case MENU_ENUM_LABEL_SESSION_SETUP:
      case MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP:
      case MENU_ENUM_LABEL_SESSION_ADD_ROM:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_MENU_SHOW_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_MENU_SHOW_CORE_UPDATER:
#endif
      case MENU_ENUM_LABEL_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_UPDATER_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_UPDATER_SETTINGS_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_UPDATER];
      case MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS:
            return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_SETTINGS]);
      case MENU_ENUM_LABEL_UPDATE_LAKKA:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MAIN_MENU];
      case MENU_ENUM_LABEL_UPDATE_CHEATS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS];
      case MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST:
      case MENU_ENUM_LABEL_DEFERRED_PL_THUMBNAILS_UPDATER_LIST:
      case MENU_ENUM_LABEL_DOWNLOAD_PL_ENTRY_THUMBNAILS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_DOWNLOAD_THUMBNAILS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE];
      case MENU_ENUM_LABEL_UPDATE_OVERLAYS:
      case MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST:
      case MENU_ENUM_LABEL_OVERLAY_EDITOR:
      case MENU_ENUM_LABEL_CONTENT_SHOW_OVERLAYS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY];
      case MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS:
      case MENU_ENUM_LABEL_OVERLAY_PARAMETERS:
      case MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS:
      case MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
      case MENU_ENUM_LABEL_UPDATE_CG_SHADERS:
      case MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS:
      case MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS:
      case MENU_ENUM_LABEL_AUTO_SHADERS_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
      case MENU_ENUM_LABEL_INFORMATION:
      case MENU_ENUM_LABEL_RGUI_SHOW_START_SCREEN:
      case MENU_ENUM_LABEL_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_INFORMATION_LIST:
      case MENU_ENUM_LABEL_SYSTEM_INFORMATION:
      case MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_INFORMATION:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INFO];
      case MENU_ENUM_LABEL_UPDATE_DATABASES:
      case MENU_ENUM_LABEL_DATABASE_MANAGER_LIST:
      case MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST:
      case MENU_ENUM_LABEL_RDB_ENTRY_DETAIL:
      case MENU_ENUM_LABEL_DEFERRED_RDB_ENTRY_DETAIL:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RDB];
      case MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      case MENU_ENUM_LABEL_CURSOR_MANAGER_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CURSOR];
#if !TARGET_OS_IPHONE
      case MENU_ENUM_LABEL_MENU_SHOW_QUIT_RETROARCH:
#endif
      case MENU_ENUM_LABEL_QUIT_RETROARCH:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_EXIT];

      /* Settings icons */
      case MENU_ENUM_LABEL_MENU_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PALETTE];
      case MENU_ENUM_LABEL_MENU_VIEWS_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_VISIBILITY];
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SPEAKER];
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MIC];
#endif
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RESIZE];
      case MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_HAPTIC];
      case MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_STEREO];
      case MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_BRIGHTNESS];
      case MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
      case MENU_ENUM_LABEL_MIDI_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC];
      case MENU_ENUM_LABEL_MENU_SOUNDS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_NOTIFICATIONS];
      case MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BIND_ALL];
      case MENU_ENUM_LABEL_INPUT_MENU_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U];
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS:
#endif
      case MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS:
      case MENU_ENUM_LABEL_DRIVER_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_DRIVER_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DRIVERS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DRIVERS];
      case MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_DISPLAY_INFORMATION:
         {
            uintptr_t monitor = GFX_SURFACE_HANDLE(ozone->browser_icons.theme.quick[QUICK_ICON_DISPLAY]);
            return monitor ? monitor : icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_VIDEO];
         }
      case MENU_ENUM_LABEL_VIDEO_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_VIDEO:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SCALING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_HDR:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_SCREENS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_VIDEO];
      case MENU_ENUM_LABEL_AUDIO_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AUDIO:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_AUDIO];
      case MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MIXER];
      case MENU_ENUM_LABEL_CONFIGURATION_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CONFIGURATION:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
      case MENU_ENUM_LABEL_GLOBAL_CORE_OPTIONS:
      case MENU_ENUM_LABEL_CONFIG_SAVE_MINIMAL:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AI_SERVICE:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACCESSIBILITY:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SUBSETTING];
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SUBSETTING];
      case MENU_ENUM_LABEL_INPUT_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_INFORMATION:
      case MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_INPUT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CONTROLS:
      case MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES:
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
      case MSG_REMOTE_PAD_RECEIVE:
      case MENU_ENUM_LABEL_START_NET_RETROPAD:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
      case MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_TURBO];
      case MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS:
      case MENU_ENUM_LABEL_LATENCY_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST:
      case MENU_ENUM_LABEL_CONTENT_SHOW_LATENCY:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LATENCY:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LATENCY];
      case MENU_ENUM_LABEL_SAVING_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST:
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
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_LOAD_STATE:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SAVING];
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_STATE_STACK];
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_REPLAY];
      case MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS:
      case MENU_ENUM_LABEL_LOGGING_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LOGGING:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LOG];
      case MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FRAME_THROTTLE:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FRAMESKIP];
      case MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_RECORDING:
      case MENU_ENUM_LABEL_RECORDING_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_RECORDING:
      case MENU_ENUM_LABEL_CAMERA_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CAMERA:
      case MENU_ENUM_LABEL_CAMERA_PREVIEW:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RECORD];
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_PYROWAVE_ACCEPT:
      case MENU_ENUM_LABEL_PYROWAVE_DECLINE:
      case MENU_ENUM_LABEL_PYROWAVE_STOP:
      case MENU_ENUM_LABEL_PYROWAVE_SEND:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_STREAMING:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_STREAM];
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
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
      case MENU_ENUM_LABEL_RESET_TO_DEFAULT_CONFIG:
      case MENU_ENUM_LABEL_CORE_OPTIONS_RESET:
      case MENU_ENUM_LABEL_REMAP_FILE_RESET:
      case MENU_ENUM_LABEL_OVERRIDE_UNLOAD:
      case MENU_ENUM_LABEL_MENU_DISABLE_KIOSK_MODE:
      case MENU_ENUM_LABEL_XMB_MAIN_MENU_ENABLE_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_UNDO];
      case MENU_ENUM_LABEL_CORE_OPTIONS_FLUSH:
      case MENU_ENUM_LABEL_REMAP_FILE_FLUSH:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CORE_OPTIONS_FLUSH:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
      case MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK:
      case MENU_ENUM_LABEL_CORE_TRUST:
      case MENU_ENUM_LABEL_CORE_LOCK:
      case MENU_ENUM_LABEL_CORE_SET_STANDALONE_EXEMPT:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS:
      case MENU_ENUM_LABEL_ONSCREEN_DISPLAY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ONSCREEN_DISPLAY:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OSD];
      case MENU_ENUM_LABEL_SHOW_WIMP:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS:
      case MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER_INTERFACE:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_UI];
#if defined(HAVE_LIBNX)
      case MENU_ENUM_LABEL_SWITCH_CPU_PROFILE:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_POWER];
#endif
      case MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_POWER_MANAGEMENT_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_POWER_MANAGEMENT:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_POWER];
      case MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACHIEVEMENTS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENTS];
      case MENU_ENUM_LABEL_SETTINGS_SHOW_BLUETOOTH:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH];
      case MENU_ENUM_LABEL_NETWORK_INFORMATION:
      case MENU_ENUM_LABEL_NETWORK_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_NETWORK:
      case MENU_ENUM_LABEL_WIFI_SETTINGS:
      case MENU_ENUM_LABEL_NETWORK_INFO_ENTRY:
      case MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS:
      case MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS:
      case MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM:
      case MENU_ENUM_LABEL_DEFERRED_NETPLAY_LOBBY_FILTERS_LIST:
      case MENU_ENUM_LABEL_NETPLAY_KICK:
      case MENU_ENUM_LABEL_NETPLAY_BAN:
      case MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST:
      case MENU_ENUM_LABEL_DEFERRED_NETWORK_HOSTING_SETTINGS_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
      case MENU_ENUM_LABEL_BLUETOOTH_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH];
      case MENU_ENUM_LABEL_PLAYLIST_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_PLAYLISTS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST];
      case MENU_ENUM_LABEL_USER_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_USER_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_USER];
      case MENU_ENUM_LABEL_ADD_CONTENT_LIST:
            if (ozone->depth > 1)
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ADD];
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD];
      case MENU_ENUM_LABEL_DIRECTORY_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DIRECTORY:
      case MENU_ENUM_LABEL_SCAN_DIRECTORY:
      case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER];
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS_PASSWORD:
      case MENU_ENUM_LABEL_PRIVACY_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY];
      case MENU_ENUM_LABEL_REWIND_SETTINGS:
      case MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST:
      case MENU_ENUM_LABEL_CONTENT_SHOW_REWIND:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_REWIND];
      case MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS:
      case MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_OVERRIDE_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE];
      case MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_SETTINGS:
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_NOTIFICATIONS];
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_CONTENT_SHOW_NETPLAY:
      case MSG_LINK_PLAY:
      case MENU_ENUM_LABEL_NETPLAY_LINK:
      case MENU_ENUM_LABEL_NETPLAY:
            return GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_NETWORK]);
      case MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RUN];
      case MENU_ENUM_LABEL_NETPLAY_DISCONNECT:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
      case MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ROOM];
      case MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
#ifdef HAVE_NETPLAYDISCOVERY
      case MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
#endif
#endif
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
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
      case MENU_ENUM_LABEL_MENU_SHOW_SHUTDOWN:
      case MENU_ENUM_LABEL_SHUTDOWN:
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SHUTDOWN];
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
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE];
      case MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES:
      case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK];
      case MENU_ENUM_LABEL_CHEAT_COPY_MATCH:
      case MENU_ENUM_LABEL_CHEAT_ADD_MATCHES:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_AFTER:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_BEFORE:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_TOP:
      case MENU_ENUM_LABEL_CHEAT_ADD_NEW_BOTTOM:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD];
      case MENU_ENUM_LABEL_CHEAT_APPLY_AFTER_TOGGLE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_TOGGLE];
      case MENU_ENUM_LABEL_CHEAT_APPLY_AFTER_LOAD:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_COG];
      case MENU_ENUM_LABEL_START_VIDEO_PROCESSOR:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MOVIE];
#ifdef HAVE_LIBRETRODB
      case MENU_ENUM_LABEL_EXPLORE_ITEM:
      {
         uintptr_t icon = menu_explore_get_entry_icon(type);
         if (icon)
            return icon;
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_SAVE_VIEW)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SAVING];
         else if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_DELETE_VIEW)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
         else if (type != FILE_TYPE_RDB)
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CURSOR];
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
      /* No icon */
      case MENU_ENUM_LABEL_SCREEN_RESOLUTION:
         return 0;
      default:
         break;
   }

   switch (type)
   {
      case MENU_SET_CDROM_INFO:
      case MENU_SET_CDROM_LIST:
#ifdef HAVE_LAKKA
      case MENU_SET_EJECT_DISC:
#endif
      case MENU_SET_LOAD_CDROM_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DISC];
      case FILE_TYPE_DIRECTORY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER];
      case FILE_TYPE_USE_DIRECTORY:
      case FILE_TYPE_VULKAN_DRIVER_SYSTEM:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK];
      case FILE_TYPE_PLAIN:
      case FILE_TYPE_IN_CARCHIVE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
      case FILE_TYPE_RPL_ENTRY:
      case FILE_TYPE_PLAYLIST_COLLECTION:
         switch (ozone_selected_system_tab(ozone))
         {
            case OZONE_SYSTEM_TAB_MAIN:
               if (string_is_equal(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGES_TAB)))
                  return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE];
               else if (string_is_equal(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MUSIC_TAB)))
                  return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC];
               else if (string_is_equal(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_TAB)))
                  return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MOVIE];
               break;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
            case OZONE_SYSTEM_TAB_IMAGES:
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE];
#endif
            case OZONE_SYSTEM_TAB_MUSIC:
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC];
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            case OZONE_SYSTEM_TAB_VIDEO:
               return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MOVIE];
#endif
            default:
               break;
         }
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
      case FILE_TYPE_SHADER:
      case FILE_TYPE_SHADER_PRESET:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
      case FILE_TYPE_CARCHIVE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ZIP];
      case FILE_TYPE_IMAGE:
      case FILE_TYPE_IMAGEVIEWER:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE];
      case FILE_TYPE_MUSIC:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC];
      case FILE_TYPE_MOVIE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MOVIE];
      case FILE_TYPE_CORE:
      case FILE_TYPE_DIRECT_LOAD:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      case FILE_TYPE_RDB:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RDB];
      case FILE_TYPE_RDB_ENTRY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
      case FILE_TYPE_PLAYLIST_ENTRY:
      case MENU_SETTING_ACTION_RUN:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RUN];
      case MENU_SETTING_ACTION_RESUME_ACHIEVEMENTS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RESUME];
      case MENU_SETTING_ACTION_CLOSE:
      case MENU_SETTING_ACTION_CLOSE_HORIZONTAL:
      case MENU_SETTING_ACTION_DELETE_ENTRY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE];
      case MENU_SETTING_ACTION_SAVESTATE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SAVESTATE];
      case MENU_SETTING_ACTION_LOADSTATE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE];
      case MENU_SETTING_ACTION_PLAYREPLAY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PLAYREPLAY];
      case MENU_SETTING_ACTION_RECORDREPLAY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RECORDREPLAY];
      case MENU_SETTING_ACTION_HALTREPLAY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_HALTREPLAY];
      case MENU_SETTING_ACTION_CORE_OPTIONS:
         /* Exact matches first: an entry whose label *is* one of these
          * must not be captured by a shorter label that happens to be
          * its prefix (hu: VIDEO_SETTINGS is "Kép", and the OSD label
          * "Képernyőn megjelenő elemek (OSD)" starts with it). */
         if (string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ONSCREEN_DISPLAY_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OSD];
         else if (   string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LATENCY_SETTINGS))
                  || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TIMING_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LATENCY];
         else if (   string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MEDIA_SETTINGS))
                  || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STORAGE_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RDB];
         else if (   string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SYSTEM_SETTINGS))
                  || string_is_equal(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SPECS_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DRIVERS];
         /* then prefix matches, in their original relative order */
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_VIDEO];
         else if (   string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_SETTINGS))
                  || string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SOUND_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_AUDIO];
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
         else if (string_starts_with(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PERFORMANCE_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FRAMESKIP];
         /* then substring matches, last as before */
         else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HACKS_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_POWER];
         else if (strstr(enum_path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAPPING_SETTINGS)))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE];
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS];
      case MENU_SETTING_ACTION_CORE_OPTION_OVERRIDE_LIST:
      case MENU_SETTING_ACTION_REMAP_FILE_MANAGER_LIST:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
      case MENU_SETTING_ACTION_CORE_INPUT_REMAPPING_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS];
      case MENU_SETTING_ACTION_CORE_CHEAT_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS];
      case MENU_SETTING_ACTION_CORE_DISK_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_DISK_OPTIONS];
      case MENU_SETTING_ACTION_CORE_SHADER_OPTIONS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS];
      case MENU_SETTING_ACTION_SCREENSHOT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SCREENSHOT];
      case MENU_SETTING_ACTION_RESET:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
      case MENU_SETTING_ACTION_PAUSE_ACHIEVEMENTS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_PAUSE];
      case MENU_INFO_ACHIEVEMENTS_SERVER_UNREACHABLE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK];
      case MENU_SETTING_GROUP:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
      case MENU_SET_SCREEN_BRIGHTNESS:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_BRIGHTNESS];
      case MENU_INFO_MESSAGE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO];
      case MENU_BLUETOOTH:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH];
      case MENU_WIFI:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_WIFI];
#ifdef HAVE_NETWORKING
      case MENU_ROOM:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ROOM];
      case MENU_ROOM_LAN:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN];
      case MENU_ROOM_RELAY:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY];
#endif
      case MENU_SETTING_ACTION:
         if (enum_idx == MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES)
            break;
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SETTING];
      case MENU_SETTINGS_INPUT_LIBRETRO_DEVICE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
      case MENU_SETTINGS_INPUT_ANALOG_DPAD_MODE:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_ADC];
      case MENU_SETTINGS_INPUT_INPUT_REMAP_PORT:
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE];
   }

#ifdef HAVE_CHEEVOS
   if (     type >= MENU_SETTINGS_CHEEVOS_START
         && type <  MENU_SETTINGS_NETPLAY_ROOMS_START)
   {
      char buffer[64];
      int               index = type - MENU_SETTINGS_CHEEVOS_START;
      uintptr_t badge_texture = rcheevos_menu_get_badge_texture(index);
      if (badge_texture)
         return badge_texture;

      /* No state means it's a header, show info icon */
      if (!rcheevos_menu_get_state(index, buffer, sizeof(buffer)))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INFO];

      /* Placeholder badge image was not found, show generic menu icon */
      return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENTS];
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
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
         else if (string_ends_with_size(enum_label, "_mouse_index", enum_label_len, STRLEN_CONST("_mouse_index")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_MOUSE];
         else if (string_ends_with_size(enum_label, "_keyboard_index", enum_label_len, STRLEN_CONST("_keyboard_index")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
         else if (string_ends_with_size(enum_label, "_analog_dpad_mode", enum_label_len, STRLEN_CONST("_analog_dpad_mode")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_ADC];
         else if (string_ends_with_size(enum_label, "_bind_all", enum_label_len, STRLEN_CONST("_bind_all")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BIND_ALL];
         else if (string_ends_with_size(enum_label, "_bind_defaults", enum_label_len, STRLEN_CONST("_bind_defaults")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RELOAD];
         else if (string_ends_with_size(enum_label, "_save_autoconfig", enum_label_len, STRLEN_CONST("_save_autoconfig")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_SAVING];
         else if (string_ends_with_size(enum_label, "_turbo", enum_label_len, STRLEN_CONST("_turbo"))
               || string_ends_with_size(enum_label, "_hold", enum_label_len, STRLEN_CONST("_hold")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_TURBO];
         else if (strstr(enum_label, "_gun_")
               || strstr(enum_label, "_aim_"))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LGUN];
         else if (strstr(enum_label, "_touchpad"))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY];
         else if (string_starts_with_size(enum_label, "input_device_reserv", STRLEN_CONST("input_device_reserv")))
            return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE];
      }

      /* This is used for both Input Port Binds and Quickmenu controls */
      if (     string_ends_with_size(enum_label, "_up", enum_label_len, STRLEN_CONST("_up")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U];
      else if (string_ends_with_size(enum_label, "_down", enum_label_len, STRLEN_CONST("_down")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D];
      else if (string_ends_with_size(enum_label, "_left", enum_label_len, STRLEN_CONST("_left")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L];
      else if (string_ends_with_size(enum_label, "_right", enum_label_len, STRLEN_CONST("_right")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R];
      else if (string_ends_with_size(enum_label, "_b", enum_label_len, STRLEN_CONST("_b")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_D];
      else if (string_ends_with_size(enum_label, "_a", enum_label_len, STRLEN_CONST("_a")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_R];
      else if (string_ends_with_size(enum_label, "_y", enum_label_len, STRLEN_CONST("_y")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L];
      else if (string_ends_with_size(enum_label, "_x", enum_label_len, STRLEN_CONST("_x")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U];
      else if (string_ends_with_size(enum_label, "_select", enum_label_len, STRLEN_CONST("_select")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SELECT];
      else if (string_ends_with_size(enum_label, "_start", enum_label_len, STRLEN_CONST("_start")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_START];
      else if (string_ends_with_size(enum_label, "_l", enum_label_len, STRLEN_CONST("_l")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LB];
      else if (string_ends_with_size(enum_label, "_r", enum_label_len, STRLEN_CONST("_r")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RB];
      else if (string_ends_with_size(enum_label, "_l2", enum_label_len, STRLEN_CONST("_l2")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LT];
      else if (string_ends_with_size(enum_label, "_r2", enum_label_len, STRLEN_CONST("_r2")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RT];
      else if (string_ends_with_size(enum_label, "_l3", enum_label_len, STRLEN_CONST("_l3")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_P];
      else if (string_ends_with_size(enum_label, "_r3", enum_label_len, STRLEN_CONST("_r3")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_P];

      else if (string_ends_with_size(enum_label, "_y_minus", enum_label_len, STRLEN_CONST("_y_minus")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_U];
      else if (string_ends_with_size(enum_label, "_y_plus", enum_label_len, STRLEN_CONST("_y_plus")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_D];
      else if (string_ends_with_size(enum_label, "_x_minus", enum_label_len, STRLEN_CONST("_x_minus")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_L];
      else if (string_ends_with_size(enum_label, "_x_plus", enum_label_len, STRLEN_CONST("_x_plus")))
         return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_R];
   }

   if (     type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
         && type <= MENU_SETTINGS_REMAPPING_PORT_END)
      return icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];

   /* No icon by default */
   return 0;
}

static const char *ozone_entries_icon_texture_path(unsigned id)
{
   switch (id)
   {
      case OZONE_ENTRIES_ICONS_TEXTURE_MAIN_MENU:
#if defined(HAVE_LAKKA)
         return "lakka.png";
#else
         return "retroarch.png";
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS:
         return "settings.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_HISTORY:
         return "history.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FAVORITES:
         return "favorites.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ADD_FAVORITE:
         return "add-favorite.png";
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      case OZONE_ENTRIES_ICONS_TEXTURE_IMAGES:
         return "images.png";
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_MUSICS:
         return "musics.png";
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case OZONE_ENTRIES_ICONS_TEXTURE_MOVIES:
         return "movies.png";
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_SETTING:
         return "setting.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SUBSETTING:
         return "subsetting.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ARROW:
         return "arrow.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RUN:
         return "run.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CLOSE:
         return "close.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RESUME:
         return "resume.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CLOCK:
         return "clock.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL:
         return "battery-full.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_CHARGING:
         return "battery-charging.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_80:
         return "battery-80.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_60:
         return "battery-60.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_40:
         return "battery-40.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_20:
         return "battery-20.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_POINTER:
         return "pointer.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SAVESTATE:
         return "savestate.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE:
         return "loadstate.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RECORDREPLAY:
         return "savestate.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_PLAYREPLAY:
         return "loadstate.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_HALTREPLAY:
         return "close.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_UNDO:
         return "undo.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO:
         return "core-infos.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH:
         return "bluetooth.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_WIFI:
         return "wifi.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS:
         return "core-options.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS:
         return "core-input-remapping-options.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS:
         return "core-cheat-options.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_DISK_OPTIONS:
         return "core-disk-options.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS:
         return "core-shader-options.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENT_LIST:
         return "achievement-list.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SCREENSHOT:
         return "screenshot.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RELOAD:
         return "reload.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RENAME:
         return "rename.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FILE:
         return "file.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FOLDER:
         return "folder.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ZIP:
         return "zip.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FAVORITE:
         return "favorites-content.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_IMAGE:
         return "image.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MUSIC:
         return "music.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MOVIE:
         return "movie.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE:
         return "core.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RDB:
         return "database.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CURSOR:
         return "cursor.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_ON:
         return "on.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_OFF:
         return "off.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_DISC:
         return "disc.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ADD:
         return "add.png";
#ifdef HAVE_NETWORKING
      case OZONE_ENTRIES_ICONS_TEXTURE_NETPLAY:
         return "netplay.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM:
         return "menu_room.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN:
         return "menu_room_lan.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY:
         return "menu_room_relay.png";
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_DIALOG_SLICE:
         return "dialog-slice.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENTS:
         return "menu_achievements.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_AUDIO:
         return "menu_audio.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_DRIVERS:
         return "menu_drivers.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_EXIT:
         return "menu_exit.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FRAMESKIP:
         return "menu_frameskip.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INFO:
         return "menu_info.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS:
         return "Libretro - Pad.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_LATENCY:
         return "menu_latency.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_NETWORK:
         return "menu_network.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_POWER:
         return "menu_power.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RECORD:
         return "menu_record.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SAVING:
         return "menu_saving.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_UPDATER:
         return "menu_updater.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_VIDEO:
         return "menu_video.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MIXER:
         return "menu_mixer.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_LOG:
         return "menu_log.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_OSD:
         return "menu_osd.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_UI:
         return "menu_ui.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_USER:
         return "menu_user.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY:
         return "menu_privacy.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST:
         return "menu_playlist.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_QUICKMENU:
         return "menu_quickmenu.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_REWIND:
         return "menu_rewind.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY:
         return "menu_overlay.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE:
         return "menu_override.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_NOTIFICATIONS:
         return "menu_notifications.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_STREAM:
         return "menu_stream.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SHUTDOWN:
         return "menu_shutdown.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U:
         return "input_DPAD-U.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D:
         return "input_DPAD-D.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L:
         return "input_DPAD-L.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R:
         return "input_DPAD-R.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_U:
         return "input_STCK-U.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_D:
         return "input_STCK-D.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_L:
         return "input_STCK-L.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_R:
         return "input_STCK-R.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_P:
         return "input_STCK-P.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U:
         return "input_BTN-U.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_D:
         return "input_BTN-D.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L:
         return "input_BTN-L.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_R:
         return "input_BTN-R.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LB:
         return "input_LB.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RB:
         return "input_RB.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LT:
         return "input_LT.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RT:
         return "input_RT.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SELECT:
         return "input_SELECT.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_START:
         return "input_START.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK:
         return "menu_check.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD:
         return "menu_add.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_BRIGHTNESS:
         return "menu_brightness.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_PAUSE:
         return "menu_pause.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_TOGGLE:
         return "menu_apply_toggle.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_COG:
         return "menu_apply_cog.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_ADC:
         return "input_ADC.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BIND_ALL:
         return "input_BIND_ALL.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_MOUSE:
         return "input_MOUSE.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LGUN:
         return "input_LGUN.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_STATE_STACK:
         return "menu_state_stack.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_REPLAY:
         return "menu_replay.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_FILE_BROWSER:
         return "file_browser_settings.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_PALETTE:
         return "menu_palette.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_VISIBILITY:
         return "menu_visibility.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_SPEAKER:
         return "menu_speaker.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_MIC:
         return "menu_mic.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_RESIZE:
         return "menu_resize.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_HAPTIC:
         return "menu_haptic.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_STEREO:
         return "menu_stereo.png";
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_TURBO:
         return "input_TURBO.png";
   }
   return NULL;
}

/* The slots' textures as one array of handles, for a frame that reads
 * them as one set */
static void ozone_icons_snapshot(gfx_surface_t *const *slots,
      uintptr_t *out, unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
      out[i] = GFX_SURFACE_HANDLE(slots[i]);
}

/* The context's own stills, the header's borrowed handle with them */
/* Only built-in icons borrow surfaces. Detach before a new icon pack
 * can write through a shared slot, and before releasing the owners. */
static void ozone_detach_icons(ozone_handle_t *ozone)
{
   unsigned i;
   if (ozone->textures[OZONE_TEXTURE_RETROARCH] ==
         ozone->tab_textures[OZONE_TAB_TEXTURE_MAIN_MENU])
      ozone->textures[OZONE_TEXTURE_RETROARCH] = NULL;
   for (i = 0; i < OZ_HOME_COUNT; i++)
      if (ozone->borrowed_home[i])
      {
         ozone->home.icons[i] = NULL;
         ozone->borrowed_home[i] = false;
      }
   for (i = 0; i < OZONE_ENTRIES_ICONS_TEXTURE_LAST; i++)
      if (ozone->borrowed_icon[i])
      {
         ozone->icons_textures[i] = NULL;
         ozone->borrowed_icon[i] = false;
      }
}

static void ozone_home_free_scenes(ozone_home_t *h)
{
   unsigned i;
   h->scene_mask = 0;
   for (i = 0; i < ARRAY_SIZE(h->scenes); i++)
   {
      unsigned j;
      for (j = 0; j < ARRAY_SIZE(h->scenes[i]); j++)
      {
         gfx_surface_free(h->scenes[i][j]);
         h->scenes[i][j] = NULL;
      }
   }
}

static void ozone_free_context_textures(ozone_handle_t *ozone)
{
   unsigned i;
   ozone_detach_icons(ozone);
#ifdef HAVE_OVERLAY
   for (i = 0; i < ARRAY_SIZE(ozone->pad_previews); i++)
      gfx_surface_free(ozone->pad_previews[i].surface);
   memset(ozone->pad_previews, 0, sizeof(ozone->pad_previews));
#endif
   menu_tile_icons_free(&ozone->browser_icons);
   ozone->header_icon = 0;
   for (i = 0; i < ARRAY_SIZE(ozone->system_icons); i++)
   {
      gfx_surface_free(ozone->system_icons[i]);
      ozone->system_icons[i] = NULL;
   }
   for (i = 0; i < OZ_HOME_COUNT; i++)
   {
      gfx_surface_free(ozone->home.icons[i]);
      ozone->home.icons[i] = NULL;
   }
   ozone_home_free_scenes(&ozone->home);
   gfx_surface_free(ozone->playlist_default_icon);
   gfx_surface_free(ozone->playlist_default_content_icon);
   ozone->playlist_default_icon = NULL;
   ozone->playlist_default_content_icon = NULL;
   for (i = 0; i < OZONE_ENTRIES_ICONS_TEXTURE_LAST; i++)
   {
      gfx_surface_free(ozone->icons_textures[i]);
      ozone->icons_textures[i] = NULL;
   }
   for (i = 0; i < OZONE_TEXTURE_LAST; i++)
   {
      gfx_surface_free(ozone->textures[i]);
      ozone->textures[i] = NULL;
   }
   for (i = 0; i < OZONE_TAB_TEXTURE_LAST; i++)
   {
      gfx_surface_free(ozone->tab_textures[i]);
      ozone->tab_textures[i] = NULL;
   }
}

static void ozone_unload_theme_textures(ozone_handle_t *ozone)
{
   unsigned i, j;

   for (j = 0; j < ARRAY_SIZE(ozone_themes); j++)
   {
      ozone_theme_t *theme = ozone_themes[j];
      for (i = 0; i < OZONE_THEME_TEXTURE_LAST; i++)
      {
         gfx_surface_free(theme->textures[i]);
         theme->textures[i] = NULL;
      }
      theme->loaded = false;
   }
}

/* Every theme's surfaces, made before the frames that draw them: a
 * theme switch only sends them images, and the slots the video thread
 * reads never change under it */
static void ozone_make_theme_surfaces(void)
{
   unsigned i, j;
   enum texture_filter_type filter = gfx_display_texture_filter();

   for (j = 0; j < ARRAY_SIZE(ozone_themes); j++)
      for (i = 0; i < OZONE_THEME_TEXTURE_LAST; i++)
         gfx_surface_still(&ozone_themes[j]->textures[i], filter);
}

static const char *OZONE_THEME_TEXTURES_FILES[OZONE_THEME_TEXTURE_LAST] = {
   "check.png",
   "cursor_noborder.png",
   "cursor_static.png",
#ifdef HAVE_LIBNX
   "switch.png",
#endif
};

static const char *OZONE_TAB_TEXTURES_FILES[OZONE_TAB_TEXTURE_LAST] = {
   "retroarch.png", /* MAIN_MENU */
   "settings.png",  /* SETTINGS_TAB */
   "history.png",   /* HISTORY_TAB */
   "favorites.png", /* FAVORITES_TAB */
   "image.png",     /* IMAGES_TAB */
   "music.png",     /* MUSIC_TAB */
   "video.png",     /* VIDEO_TAB */
   "netplay.png",   /* NETPLAY_TAB */
   "add.png",       /* ADD_TAB */
   "core.png",      /* CONTENTLESS_CORES_TAB */
   "database.png"   /* EXPLORE_TAB */
};

static const char *OZONE_TEXTURES_FILES[] = {
   "retroarch.png",
   "cursor_border.png"
};

/* The icon sets at a context reset, each decoded across the cores:
 * where the file of slot @i is */
static void ozone_theme_texture_path(unsigned i, void *ud, char *buf,
      size_t len)
{
   fill_pathname_join_special(buf, (const char*)ud,
         OZONE_THEME_TEXTURES_FILES[i], len);
}

static void ozone_texture_path(unsigned i, void *ud, char *buf, size_t len)
{
   ozone_handle_t *ozone = (ozone_handle_t*)ud;
   fill_pathname_join_special(buf, ozone->png_path,
         OZONE_TEXTURES_FILES[i], len);
}

static void ozone_tab_texture_path(unsigned i, void *ud, char *buf,
      size_t len)
{
   ozone_handle_t *ozone = (ozone_handle_t*)ud;
   switch (i)
   {
      /* Exceptions for icons that don't exist in 'png/sidebar/' */
      case OZONE_TAB_TEXTURE_CONTENTLESS_CORES:
      case OZONE_TAB_TEXTURE_EXPLORE:
         fill_pathname_join_special(buf, ozone->icons_path,
               OZONE_TAB_TEXTURES_FILES[i], len);
         break;
      default:
         fill_pathname_join_special(buf, ozone->tab_path,
               OZONE_TAB_TEXTURES_FILES[i], len);
         break;
   }
}

#include "menu_pointer.h"

static void ozone_render_mask(struct texture_image *img, unsigned shape, unsigned limit)
{
   img->width = img->height = ozone_sidebar_mask(img->pixels, shape, limit);
}

/* Only fresh surfaces whose handles are read at draw time can defer
 * their upload. Give them private pixels until the video thread finishes. */
static uint32_t *ozone_queued_pixels(gfx_surface_t *surface, unsigned side)
{
   if (!surface || surface->handle || surface->inflight
         || !video_driver_thread_wrapper_active())
      return NULL;
   return (uint32_t*)malloc(side * side * sizeof(uint32_t));
}

static bool ozone_submit_owned(gfx_surface_t *surface,
      struct texture_image *image, size_t count)
{
   bool ok;
   menu_icon_reduce(image, menu_icon_limit(count));
   if (gfx_surface_submit_image_borrowed(surface, image, image->pixels, free))
      return true;
   ok = menu_icon_submit(surface, image, count);
   free(image->pixels);
   return ok;
}

static bool ozone_upload_mask(gfx_surface_t **slot, unsigned shape,
      bool supports_rgba, uint32_t **scratch, size_t count, menu_icon_batch_t *batch)
{
   struct texture_image img = {0};
   uint32_t *pixels;
   gfx_surface_t *surface;
   bool pointer = shape == OZONE_SHAPE_LAST; /* Pointer has its own rasterizer. */
   if (!batch && !*scratch)
   {
      unsigned size = MAX(OZONE_ICON_SIZE, MENU_POINTER_SIZE);
      *scratch = (uint32_t*)malloc(size * size * sizeof(**scratch));
      if (!*scratch)
         return false;
   }
   surface = gfx_surface_still(slot, gfx_display_texture_filter());
   if (!surface || surface->inflight)
      return false;
   if (!pointer && menu_icon_batch_mask(batch, surface, ozone_render_mask,
            shape, menu_icon_limit(count), supports_rgba))
      return true;
   img.supports_rgba = supports_rgba;
   /* Keep the full-colour pointer out of single-channel mask batches. */
   if (pointer)
   {
      uint32_t *owned = batch ? ozone_queued_pixels(surface, MENU_POINTER_SIZE) : NULL;
      img.pixels = owned ? owned : menu_icon_batch_pixels(batch, *scratch);
      menu_pointer_render(img.pixels);
      img.width = img.height = MENU_POINTER_SIZE;
      return owned ? ozone_submit_owned(surface, &img, count)
                   : menu_icon_submit(surface, &img, count);
   }
   pixels = menu_icon_batch_pixels(batch, *scratch);
   img.width = img.height = ozone_sidebar_mask(pixels, shape, menu_icon_limit(count));
   img.pixels = pixels;
   if (!batch && shape == OZONE_SHAPE_BORDER && !surface->handle
         && video_driver_thread_wrapper_active())
   {
      *scratch = NULL;
      return ozone_submit_owned(surface, &img, count);
   }
   if (!batch)
      return menu_icon_submit(surface, &img, count);
   menu_icon_batch_submit(batch, surface, &img, menu_icon_limit(count));
   return surface != NULL;
}

/* Playlist and core nodes borrow the same context-owned surface. */
static bool ozone_bind_system_icon(ozone_handle_t *ozone, ozone_node_t *node,
      unsigned shape, bool rgba, uint32_t **scratch, size_t count)
{
   gfx_surface_t **slot;
   /* Exact playlist variants belong to their node, not the platform cache. */
   if (shape > OZONE_SHAPE_LAST)
      return ozone_upload_mask(&node->icon, shape, rgba, scratch, count, NULL);
   if (shape < OZ_SYS_CPC || shape == OZONE_SHAPE_LAST)
      return false;
   slot = &ozone->system_icons[shape - OZ_SYS_CPC];
   if ((!*slot || !(*slot)->handle)
         && !ozone_upload_mask(slot, shape, rgba, scratch, count, NULL))
      return false;
   if (!(node->attr & OZONE_NODE_SHARED_ICON_BIT))
      gfx_surface_free(node->icon);
   node->icon = *slot;
   node->attr |= OZONE_NODE_SHARED_ICON_BIT;
   return true;
}

/* Bind after sorting and setting alt names. The updater cache may be
 * replaced while this list is visible, so only use the row's own text.
 * One surface per platform lives until context teardown, including
 * while a snapshot of the previous list fades out. */
static void ozone_bind_core_icons(ozone_handle_t *ozone, menu_rows_t *list,
      uint32_t **scratch)
{
   size_t i;
   bool rgba = gfx_surface_wants_rgba();
   if (!list)
      return;
   for (i = 0; i < list->size; i++)
   {
      ozone_node_t *node;
      if (!menu_core_art_row(list->list[i].type))
         continue;
      node = (ozone_node_t*)list->list[i].userdata;
      if (!node)
         continue;
      if (node->attr & OZONE_NODE_SHARED_ICON_BIT)
      {
         node->icon = NULL;
         node->attr &= ~OZONE_NODE_SHARED_ICON_BIT;
      }
      ozone_bind_system_icon(ozone, node, ozone_core_shape(list->list[i].alt),
            rgba, scratch, list->size + ozone->horizontal_list.size);
   }
}

static void ozone_entries_icon_path(unsigned i, void *ud, char *buf,
      size_t len)
{
   ozone_handle_t *ozone = (ozone_handle_t*)ud;
   fill_pathname_join_special(buf, ozone->icons_path,
         ozone_entries_icon_texture_path(i), len);
}

/* The cursor slices use an 80px canvas, with an 8px transparent margin
 * and a 3px rim. The list paints its animated rim separately, while
 * the keyboard uses one complete texture. */
static uint32_t ozone_theme_rgb(const float *color, bool rgba)
{
   unsigned r = (unsigned)(color[0] * 255 + 0.5f);
   unsigned g = (unsigned)(color[1] * 255 + 0.5f);
   unsigned b = (unsigned)(color[2] * 255 + 0.5f);
   return rgba ? r | (g << 8) | (b << 16) : (r << 16) | (g << 8) | b;
}

static void ozone_theme_icon(uint32_t *pixels, const ozone_theme_t *theme,
      unsigned icon, bool rgba)
{
   bool check = icon == OZONE_THEME_TEXTURE_CHECK;
   bool rim = icon == OZONE_THEME_TEXTURE_CURSOR_STATIC;
   int size = check ? 64 : 80;
   uint32_t fill = ozone_theme_rgb(check ? theme->text_selected
         : theme->selection, rgba);
   int x, y;
   for (y = 0; y < size; y++)
   {
      uint32_t border = 0;
      if (rim)
      {
         float rgb[3];
         float t = (float)y / (size - 1);
         unsigned c;
         for (c = 0; c < 3; c++)
            rgb[c] = theme->cursor_border_0[c] * (1 - t)
                  + theme->cursor_border_1[c] * t;
         border = ozone_theme_rgb(rgb, rgba);
      }
      for (x = 0; x < size; x++)
      {
         /* Four samples per axis in eighth-pixel units. */
         unsigned hits = 0;
         uint32_t color = fill;
         int i, j;
         for (j = 1; j < 8; j += 2)
            for (i = 1; i < 8; i += 2)
            {
               int u = x * 8 + i;
               int v = y * 8 + j;
               if (check)
               {
                  int dx = u - 32 * 8;
                  int dy = v - 32 * 8;
                  /* Cut the two square-ended strokes out of the disc. */
                  bool tick = u < 24 * 8
                        ? u + v >= 46 * 8 && v - u >= 20 * 8 && v - u <= 26 * 8
                        : u - v <= 34 * 8 && u + v >= 68 * 8 && u + v <= 74 * 8;
                  if (!tick && dx * dx + dy * dy <= 248 * 248)
                     hits++;
               }
               else
               {
                  int dx = MAX(0, abs(u - 40 * 8) - 28 * 8);
                  int dy = MAX(0, abs(v - 40 * 8) - 28 * 8);
                  int d = dx * dx + dy * dy;
                  if (d <= 8 * 8)
                     hits++;
                  else if (rim && d <= 32 * 32)
                  {
                     color = border;
                     hits++;
                  }
               }
            }
         *pixels++ = color | (((hits * 255 + 8) / 16) << 24);
      }
   }
}

static void ozone_load_theme_textures(ozone_handle_t *ozone,
      ozone_theme_t *theme)
{
   char theme_path[NAME_MAX_LENGTH];
   unsigned i;
   struct texture_image img = {0};
   bool supports_rgba;
#ifdef HAVE_THREADS
   ozone_theme_t *pending_theme = (ozone_theme_t*)ozone_exchange_ptr(
         &ozone->pending_theme, NULL);
   if (pending_theme)
      theme = pending_theme;
#endif

   if (!theme->name || theme->loaded)
      return;
   theme->loaded = true;
   supports_rgba = gfx_surface_wants_rgba();

   if (config_get_ptr()->bools.ozone_custom_icons)
   {
      fill_pathname_join_special(theme_path, ozone->png_path,
            theme->name, sizeof(theme_path));
      gfx_surface_submit_named_now(theme->textures, OZONE_THEME_TEXTURE_LAST,
            gfx_display_texture_filter(), ozone_theme_texture_path,
            theme_path, supports_rgba);
   }

   /* A partial custom pack can replace just one of the three. */
   img.supports_rgba = supports_rgba;
   for (i = 0; i <= OZONE_THEME_TEXTURE_CURSOR_STATIC; i++)
   {
      gfx_surface_t *surface = theme->textures[i];
      if (!surface || surface->handle || surface->inflight)
         continue;
      if (!img.pixels && !(img.pixels = (uint32_t*)malloc(80 * 80 * sizeof(uint32_t))))
         break;
      img.width = img.height = i == OZONE_THEME_TEXTURE_CHECK ? 64 : 80;
      ozone_theme_icon(img.pixels, theme, i, supports_rgba);
      menu_icon_submit(surface, &img, 0);
   }
   free(img.pixels);
}

static void ozone_sidebar_collapse_end(void *userdata)
{
   ozone_handle_t *ozone    = (ozone_handle_t*)userdata;

   ozone->sidebar_collapsed = true;
}

static unsigned ozone_get_sidebar_height(ozone_handle_t *ozone)
{
   unsigned horizontal_list_size = (ozone->show_playlist_tabs)
         ? (unsigned)ozone->horizontal_list.size
         : 0;
   int entries = (int)(ozone->system_tab_end + 1 + horizontal_list_size);
   return entries * ozone->dimensions.sidebar_entry_height
         + (entries - 1) * ozone->dimensions.sidebar_entry_padding_vertical
         + ozone->dimensions.sidebar_padding_vertical
         + (horizontal_list_size > 0
               ? ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px
               : 0);
}

static size_t ozone_get_selected_sidebar_y_position(ozone_handle_t *ozone)
{
   return ozone->categories_selection_ptr * ozone->dimensions.sidebar_entry_height
         + (ozone->categories_selection_ptr - 1) * ozone->dimensions.sidebar_entry_padding_vertical
         + ozone->dimensions.sidebar_padding_vertical
         + (ozone->categories_selection_ptr > ozone->system_tab_end
               ? ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px
               : 0);
}

static float ozone_sidebar_get_scroll_y(
      ozone_handle_t *ozone,
      unsigned video_height)
{
   float scroll_y                          = ozone->animations.scroll_y_sidebar;
   float selected_position_y               = ozone_get_selected_sidebar_y_position(ozone);
   float current_selection_middle_onscreen = ozone->dimensions.header_height
         + ozone->dimensions.spacer_1px
         + ozone->animations.scroll_y_sidebar
         + selected_position_y
         + ozone->dimensions.sidebar_entry_height / 2.0f;
   float bottom_boundary                   = (float)video_height
         - (ozone->dimensions.header_height + ozone->dimensions.spacer_1px)
         - ozone->dimensions.footer_height;
   float entries_middle                    = (float)video_height / 2.0f;
   float entries_height                    = ozone_get_sidebar_height(ozone);

   if (current_selection_middle_onscreen != entries_middle)
      scroll_y = ozone->animations.scroll_y_sidebar - (current_selection_middle_onscreen - entries_middle);

   if (scroll_y + entries_height < bottom_boundary)
      scroll_y = bottom_boundary - entries_height - ozone->dimensions.sidebar_padding_vertical;

   if (scroll_y > 0.0f)
      return 0.0f;
   return scroll_y;
}

static void ozone_draw_icon(
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      unsigned icon_width,
      unsigned icon_height,
      uintptr_t texture,
      float x, float y,
      float rotation, float scale_factor,
      float *color,
      math_matrix_4x4 *mymat)
{
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   gfx_display_ctx_driver_t
         *dispctx       = p_disp->dispctx;

   /* Skip drawing when the texture hasn't loaded yet
    * (async loads start at 0 and are written on completion) */
   if (!texture)
      return;

   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;
   coords.color         = (const float*)color;

   draw.pos             = VIDEO_POS_PACK(VIDEO_PX(x),
         VIDEO_PX(VIDEO_SCALE_H(video_dims) - y - icon_height));
   draw.dims            = VIDEO_SCALE_PACK(icon_width, icon_height);
   draw.scale_factor    = scale_factor;
   draw.rotation        = rotation;
   draw.coords          = &coords;
   draw.matrix_data     = mymat;
   draw.texture         = texture;
   draw.pipeline_id     = 0;
   draw.effect          = NULL;

   if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
   {
      gfx_display_draw(dispctx, &draw, userdata,
            video_dims);
   }
}

static int ozone_wiggle(ozone_handle_t* ozone, float t)
{
   float a = ozone->cursor_wiggle_state.amplitude;
   /* Damped sine wave */
   float w = 0.8f;   /* period */
   float c = 0.35f;  /* damp factor */
   return roundf(a * exp(-(c * t)) * sin(w * t));
}

/* Changes x and y to the current offset of the cursor wiggle animation */
static void ozone_apply_cursor_wiggle_offset(ozone_handle_t *ozone, int *x, int *y)
{
   retro_time_t cur_time, t;

   /* Don't do anything if we are not wiggling */
   if (!ozone || (!(ozone->flags2 & OZONE_FLAG2_CURSOR_WIGGLING)))
      return;

   cur_time = menu_driver_get_current_time() / 1000;
   t        = (cur_time - ozone->cursor_wiggle_state.start_time) / 10;

   /* Has the animation ended? */
   if (t >= OZONE_WIGGLE_DURATION)
   {
      ozone->flags2 &= ~OZONE_FLAG2_CURSOR_WIGGLING;
      return;
   }

   /* Change cursor position depending on wiggle direction */
   switch (ozone->cursor_wiggle_state.direction)
   {
      case MENU_ACTION_RIGHT:
         *x += ozone_wiggle(ozone, t);
         break;
      case MENU_ACTION_LEFT:
         *x -= ozone_wiggle(ozone, t);
         break;
      case MENU_ACTION_DOWN:
         *y += ozone_wiggle(ozone, t);
         break;
      case MENU_ACTION_UP:
         *y -= ozone_wiggle(ozone, t);
         break;
      default:
         break;
   }
}

static void ozone_draw_cursor_slice(
      ozone_handle_t *ozone,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      int x_offset,
      unsigned width,
      unsigned height,
      int y,
      float alpha,
      math_matrix_4x4 *mymat)
{
   gfx_display_ctx_driver_t
         *dispctx                  = p_disp->dispctx;
   float scale_factor              = ozone->last_scale_factor;
   int slice_x                     = x_offset - (12 + 1) * scale_factor;
   int slice_y                     = y + 8 * scale_factor;
   unsigned slice_new_w            = width + (24 + 1) * scale_factor;
   unsigned slice_new_h            = height + 20 * scale_factor;
   unsigned slice_w                = 80;
   unsigned slice_h                = 80;
   unsigned offset                 = 20;
   bool own_blend                  = !p_disp->blend_on;

   gfx_display_set_alpha(ozone->theme_dynamic.cursor_alpha, alpha);
   gfx_display_set_alpha(ozone->theme_dynamic.cursor_border, alpha);

   if (own_blend)
      gfx_display_blend_begin(dispctx, userdata);

   /* Cursor without border */
   gfx_display_draw_texture_slice(
         p_disp,
         userdata,
         video_dims,
         slice_x,
         slice_y,
         VIDEO_SCALE_PACK(slice_w, slice_h),
         VIDEO_SCALE_PACK(slice_new_w, slice_new_h),
         video_dims,
         ozone->theme_dynamic.cursor_alpha,
         offset,
         scale_factor,
         GFX_SURFACE_HANDLE(ozone->theme->textures[OZONE_THEME_TEXTURE_CURSOR_NO_BORDER]),
         mymat
         );

   /* Tainted border */
   gfx_display_draw_texture_slice(
         p_disp,
         userdata,
         video_dims,
         slice_x,
         slice_y,
         VIDEO_SCALE_PACK(slice_w, slice_h),
         VIDEO_SCALE_PACK(slice_new_w, slice_new_h),
         video_dims,
         ozone->theme_dynamic.cursor_border,
         offset,
         scale_factor,
         GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_CURSOR_BORDER]),
         mymat
         );

   if (own_blend)
      gfx_display_blend_end(dispctx, userdata);
}

static void ozone_draw_cursor_fallback(
      ozone_handle_t *ozone,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      int x_offset,
      unsigned width,
      unsigned height,
      int y,
      float alpha)
{
   gfx_display_set_alpha(ozone->theme_dynamic.selection_border, alpha);
   gfx_display_set_alpha(ozone->theme_dynamic.selection, alpha);

   /* Fill */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         x_offset - ozone->dimensions.spacer_3px,
         y,
         VIDEO_SCALE_PACK(width + ozone->dimensions.spacer_3px * 2, height),
         video_dims,
         ozone->theme_dynamic.selection,
         NULL);

   /* Borders (can't do one single quad because of alpha) */

   /* Top */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         x_offset - ozone->dimensions.spacer_5px,
         y - ozone->dimensions.spacer_3px,
         VIDEO_SCALE_PACK(width + 1 + ozone->dimensions.spacer_5px * 2,
               ozone->dimensions.spacer_3px),
         video_dims,
         ozone->theme_dynamic.selection_border,
         NULL);

   /* Bottom */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         x_offset - ozone->dimensions.spacer_5px,
         y + (int)height,
         VIDEO_SCALE_PACK(width + 1 + ozone->dimensions.spacer_5px * 2,
               ozone->dimensions.spacer_3px),
         video_dims,
         ozone->theme_dynamic.selection_border,
         NULL);

   /* Left */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         x_offset - ozone->dimensions.spacer_5px,
         y,
         VIDEO_SCALE_PACK(ozone->dimensions.spacer_3px, height),
         video_dims,
         ozone->theme_dynamic.selection_border,
         NULL);

   /* Right */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         x_offset + width + ozone->dimensions.spacer_3px,
         y,
         VIDEO_SCALE_PACK(ozone->dimensions.spacer_3px, height),
         video_dims,
         ozone->theme_dynamic.selection_border,
         NULL);
}

/* Fade the accent towards the value column. Keep the animated border
 * and theme colours untouched when drawing outgoing rows. */
static void ozone_draw_row_accent(gfx_display_t *p_disp, void *userdata,
      unsigned video_dims, int x, int y, unsigned width, unsigned height,
      const float *accent, float alpha)
{
   float color[16];
   if (alpha <= 0.0f || width > VIDEO_SCALE_W(video_dims))
      return;

   memcpy(color, accent, sizeof(color));
   color[3] = color[11] = alpha;
   color[7] = color[15] = 0.0f;
   gfx_display_draw_quad(p_disp, userdata, video_dims, x, y,
         VIDEO_SCALE_PACK(width, height), video_dims, color, NULL);
}

static void ozone_draw_cursor(
      ozone_handle_t *ozone,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      int x_offset,
      unsigned width,
      unsigned height,
      int y,
      float alpha,
      math_matrix_4x4 *mymat)
{
   int new_x = x_offset;
   int new_y = y;
   const float *accent = ozone->theme_dynamic.cursor_border;

   /* Apply wiggle animation if needed */
   if (ozone->flags2 & OZONE_FLAG2_CURSOR_WIGGLING)
      ozone_apply_cursor_wiggle_offset(ozone, &new_x, &new_y);

   /* Draw the cursor */
   /* The slice needs the theme's cursor texture: until it is up (a
    * theme just switched to, a decode in flight) draw the quads */
   if (     (ozone->theme->name)
         && GFX_SURFACE_HANDLE(ozone->theme->textures[OZONE_THEME_TEXTURE_CURSOR_NO_BORDER])
         && ((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) || (ozone->flags2 & OZONE_FLAG2_IGNORE_MISSING_ASSETS)))
      ozone_draw_cursor_slice(ozone,
            p_disp,
            userdata,
            video_dims,
            new_x,
            width,
            height,
            new_y,
            alpha,
            mymat);
   else
   {
      accent = ozone->theme_dynamic.selection_border;
      ozone_draw_cursor_fallback(ozone,
            p_disp,
            userdata,
            video_dims,
            new_x,
            width,
            height,
            new_y,
            alpha);
   }

   ozone_draw_row_accent(p_disp, userdata, video_dims,
         new_x - ozone->dimensions.spacer_3px, new_y,
         width + 2 * ozone->dimensions.spacer_3px, height,
         accent, 0.12f * alpha);
}

const enum msg_hash_enums ozone_system_tabs_label[OZONE_SYSTEM_TAB_LAST] = {
      MENU_ENUM_LABEL_MAIN_MENU,
      MENU_ENUM_LABEL_SETTINGS_TAB,
      MENU_ENUM_LABEL_HISTORY_TAB,
      MENU_ENUM_LABEL_FAVORITES_TAB,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      MENU_ENUM_LABEL_IMAGES_TAB,
#endif
      MENU_ENUM_LABEL_MUSIC_TAB,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      MENU_ENUM_LABEL_VIDEO_TAB,
#endif
#ifdef HAVE_NETWORKING
      MENU_ENUM_LABEL_NETPLAY_TAB,
#endif
      MENU_ENUM_LABEL_ADD_TAB,
      MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB,
#ifdef HAVE_LIBRETRODB
      MENU_ENUM_LABEL_EXPLORE_TAB
#endif
};

/* Fill a float[4] RGBA from a packed 0xRRGGBBAA theme colour (RGB taken at
 * 8-bit, which is how the theme authors it) and a full-precision float alpha
 * in 0..1. Used to drive animated-alpha text through the font high-precision
 * path so the fade is not quantised to 256 steps on a deep-colour
 * framebuffer. On an 8-bit framebuffer the result rounds to the same output. */
static INLINE void ozone_text_color_hp(uint32_t rgba, float alpha,
      float out[4])
{
   out[0] = FONT_COLOR_GET_RED(rgba)   * (1.0f / 255.0f);
   out[1] = FONT_COLOR_GET_GREEN(rgba) * (1.0f / 255.0f);
   out[2] = FONT_COLOR_GET_BLUE(rgba)  * (1.0f / 255.0f);
   out[3] = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
}

static uint64_t ozone_sidebar_ticker_index(ozone_handle_t *ozone,
      const gfx_animation_t *p_anim, unsigned dims, bool smooth)
{
   uint64_t index;
   unsigned glyph_width = ozone->fonts.sidebar.glyph_width;
   uint64_t delay = smooth ? (uint64_t)glyph_width * 2 : 2;
   bool focused = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR) && !ozone->more_open;
   if (!ozone->sidebar_ticker.valid
         || ozone->sidebar_ticker.selection != ozone->categories_selection_ptr
         || ozone->sidebar_ticker.focused != focused
         || ozone->sidebar_ticker.dims != dims
         || ozone->sidebar_ticker.glyph_width != glyph_width)
   {
      ozone->sidebar_ticker.valid = true;
      ozone->sidebar_ticker.selection = ozone->categories_selection_ptr;
      ozone->sidebar_ticker.focused = focused;
      ozone->sidebar_ticker.dims = dims;
      ozone->sidebar_ticker.glyph_width = glyph_width;
      ozone->sidebar_ticker.start = p_anim->ticker_idx;
      ozone->sidebar_ticker.pixel_start = p_anim->ticker_pixel_idx;
   }
   index = smooth ? p_anim->ticker_pixel_idx - ozone->sidebar_ticker.pixel_start
         : p_anim->ticker_idx - ozone->sidebar_ticker.start;
   /* Hold the beginning for two character steps at the configured speed. */
   return index > delay ? index - delay : 0;
}

/* Keep the end of a clipped playlist name when its visible beginning also
 * describes a neighbour. Once a selected ticker moves, show it normally. */
static void ozone_sidebar_distinguish_name(const menu_rows_t *list, size_t i,
      char *text, size_t capacity, font_data_t *font, unsigned width)
{
   const ozone_node_t *node = (const ozone_node_t*)list->list[i].userdata;
   const char *name = node->console_name;
   const char *suffix;
   size_t visible = strlen(text);
   size_t chars, tail_chars, head, tail, length;
   size_t j;

   if (!visible || !name || !(node->attr & OZONE_NODE_BORROWED_NAME_BIT)
         || string_is_equal(text, name))
      return;
   if (visible >= 3 && !strcmp(text + visible - 3, "..."))
      visible -= 3;
   while (visible && text[visible - 1] == ' ')
      visible--;
   if (!visible || strncmp(name, text, visible))
      return;
   for (j = i ? i - 1 : i; j < list->size && j <= i + 1; j++)
   {
      const ozone_node_t *other = (const ozone_node_t*)list->list[j].userdata;
      if (j != i && other && other->console_name
            && !strncmp(name, other->console_name, visible)
            && !string_is_equal(name, other->console_name))
         break;
   }
   if (j == list->size || j > i + 1)
      return;

   chars = utf8len(text);
   if (chars < 7)
      return;
   tail_chars = (chars - 3) / 2;
   length = strlen(name);
   suffix = name + length;
   for (j = 0; j < tail_chars && suffix > name; j++)
   {
      do
         suffix--;
      while (suffix > name && ((unsigned char)*suffix & 0xc0) == 0x80);
   }
   tail = (size_t)(name + length - suffix);
   head = utf8skip(text, chars - 3 - tail_chars) - text;
   /* In smooth mode glyphs can have different advances. Trim the head
    * until the replacement also fits the actual pixel budget. */
   if (tail + 3 >= capacity || (font &&
         font_driver_get_message_width(font, suffix, tail, 1.0f)
         + font_driver_get_message_width(font, "...", 3, 1.0f) > (int)width))
      return;
   for (;;)
   {
      if (head + 3 + tail < capacity)
      {
         memcpy(text + head, "...", 3);
         memcpy(text + head + 3, suffix, tail + 1);
         if (!head || !font || font_driver_get_message_width(font, text,
                  head + 3 + tail, 1.0f) <= (int)width)
            break;
      }
      do
         head--;
      while (head && ((unsigned char)text[head] & 0xc0) == 0x80);
   }
}

OZONE_NOINLINE static void ozone_draw_sidebar(
      ozone_handle_t *ozone,
      const uintptr_t *icons_tex,
      const uintptr_t *tab_tex,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      bool use_smooth_ticker,
      enum gfx_animation_ticker_type menu_ticker_type,
      void *userdata,
      unsigned video_dims,
      bool libretro_running,
      float menu_framebuffer_opacity,
      math_matrix_4x4 *mymat)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   static const unsigned ozone_system_tabs_icons[OZONE_SYSTEM_TAB_LAST]            = {
      OZONE_TAB_TEXTURE_MAIN_MENU,
      OZONE_TAB_TEXTURE_SETTINGS,
      OZONE_TAB_TEXTURE_HISTORY,
      OZONE_TAB_TEXTURE_FAVORITES,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      OZONE_TAB_TEXTURE_IMAGE,
#endif
      OZONE_TAB_TEXTURE_MUSIC,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      OZONE_TAB_TEXTURE_VIDEO,
#endif
#ifdef HAVE_NETWORKING
      OZONE_TAB_TEXTURE_NETWORK,
#endif
      OZONE_TAB_TEXTURE_SCAN_CONTENT,
      OZONE_TAB_TEXTURE_CONTENTLESS_CORES,
#ifdef HAVE_LIBRETRODB
      OZONE_TAB_TEXTURE_EXPLORE
#endif
   };
   size_t y;
   int entry_width;
   char console_title[NAME_MAX_LENGTH];
   const char *sidebar_text;
   unsigned ticker_field_width;
   unsigned i, sidebar_height;
   gfx_animation_ctx_ticker_t ticker;
   gfx_animation_ctx_ticker_smooth_t ticker_smooth;
   unsigned ticker_x_offset          = 0;
   uint32_t text_alpha               = ozone->animations.sidebar_text_alpha * 255.0f;
   /* Full-precision copy of the same fade alpha, kept as a float so the
    * animated sidebar text can be drawn through the font high-precision path
    * without the 256-step quantisation of the 8-bit text_alpha above. */
   float    text_alpha_f             = ozone->animations.sidebar_text_alpha;
   float scale_factor                = ozone->last_scale_factor;
   unsigned selection_y              = 0;
   unsigned selection_old_y          = 0;
   unsigned hover_y                  = 0;
   unsigned horizontal_list_size     = 0;
   bool sidebar_pointer              = false;
   bool pointer_hover                = false;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;

   if (!ozone->show_sidebar)
   {
      ozone->sidebar_ticker.valid = false;
      ozone->dimensions_sidebar_width = 0;
      return;
   }

   /* Initial ticker configuration */
   if (use_smooth_ticker)
   {
      ticker_smooth.idx           = ozone_sidebar_ticker_index(ozone, p_anim,
            video_dims, true);
      ticker_smooth.font          = ozone->fonts.sidebar.font;
      ticker_smooth.font_scale    = 1.0f;
      ticker_smooth.type_enum     = menu_ticker_type;
      ticker_smooth.spacer        = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
      ticker_smooth.x_offset      = &ticker_x_offset;
      ticker_smooth.dst_str_width = NULL;
   }
   else
   {
      ticker.idx                  = ozone_sidebar_ticker_index(ozone, p_anim,
            video_dims, false);
      ticker.type_enum            = menu_ticker_type;
      ticker.spacer               = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
   }

   horizontal_list_size           = (ozone->show_playlist_tabs)
         ? (unsigned)ozone->horizontal_list.size
         : 0;

   if (p_disp->dispctx && p_disp->dispctx->scissor_begin)
      gfx_display_scissor_begin(
            p_disp,
            userdata,
            video_dims,
            0,
            ozone->dimensions.header_height + ozone->dimensions.spacer_1px,
            VIDEO_SCALE_PACK((unsigned)ozone->dimensions_sidebar_width,
                  video_height
                  - ozone->dimensions.header_height
                  - ozone->dimensions.footer_height
                  - ozone->dimensions.spacer_1px));

   /* Background */
   sidebar_height = video_height
         - ozone->dimensions.header_height
         - ozone->dimensions.sidebar_gradient_height * 2
         - ozone->dimensions.footer_height;

   if (sidebar_height)
   {
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset,
            ozone->dimensions.header_height,
            VIDEO_SCALE_PACK((unsigned)ozone->dimensions_sidebar_width,
                  ozone->dimensions.sidebar_gradient_height),
            video_dims,
            ozone->sidebar_top_gradient,
            NULL);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset,
            ozone->dimensions.header_height
                  + ozone->dimensions.sidebar_gradient_height,
            VIDEO_SCALE_PACK((unsigned)ozone->dimensions_sidebar_width,
                  sidebar_height),
            video_dims,
            ozone->sidebar_background,
            NULL);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset,
            video_height
                  - ozone->dimensions.footer_height
                  - ozone->dimensions.sidebar_gradient_height,
            VIDEO_SCALE_PACK((unsigned)ozone->dimensions_sidebar_width,
                  ozone->dimensions.sidebar_gradient_height),
            video_dims,
            ozone->sidebar_bottom_gradient,
            NULL);
   }

   /* Tabs */
   /* y offset computation */
   y = ozone->dimensions.header_height + ozone->dimensions.spacer_1px + ozone->dimensions.sidebar_padding_vertical;
   for (i = 0; i < ozone->system_tab_end + horizontal_list_size + 1; i++)
   {
      if (i == ozone->categories_selection_ptr)
      {
         selection_y = (unsigned)y;
         if (ozone->categories_selection_ptr > ozone->system_tab_end)
            selection_y += ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px;
      }

      if (i == ozone->categories_active_idx_old)
      {
         selection_old_y = (unsigned)y;
         if (ozone->categories_active_idx_old > ozone->system_tab_end)
            selection_old_y += ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px;
      }

      if (i == ozone->pointer_categories_selection)
      {
         hover_y = (unsigned)y;
         if (ozone->pointer_categories_selection > ozone->system_tab_end)
            hover_y += ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px;
      }

      y += ozone->dimensions.sidebar_entry_height + ozone->dimensions.sidebar_entry_padding_vertical;
   }

   entry_width = (unsigned)ozone->dimensions_sidebar_width - ozone->dimensions.sidebar_padding_horizontal * 2;

   /* All sidebar rows share the field and scratch buffer. The width
    * can fall below the icon and padding during a sidebar transition. */
   {
      int available = entry_width - ozone->dimensions.sidebar_entry_icon_size
            - (int)(40.0f * scale_factor);
      ticker_field_width = available > 0 ? (unsigned)available : 0;
   }
   if (use_smooth_ticker)
   {
      ticker_smooth.field_width = ticker_field_width;
      ticker_smooth.dst_str     = console_title;
      ticker_smooth.dst_str_len = sizeof(console_title);
   }
   else
   {
      ticker.len   = !ozone->sidebar_collapsed && ozone->fonts.sidebar.glyph_width
            ? ticker_field_width / ozone->fonts.sidebar.glyph_width : 0;
      ticker.s     = console_title;
      ticker.s_len = sizeof(console_title);
   }

   /* A hovered category is only cached for the next click, unlike
    * an entry, which the pointer selects outright. Put the cursor
    * on the hovered row anyway, so the sidebar answers the mouse;
    * the active tab keeps its highlighted label meanwhile. */
   sidebar_pointer = (ozone->flags  & OZONE_FLAG_CURSOR_MODE)
                  && (ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
                  && (ozone->pointer.type == MENU_POINTER_MOUSE);
   pointer_hover   = (sidebar_pointer)
                  && (ozone->flags2 & OZONE_FLAG2_POINTER_ON_CATEGORY)
                  && (ozone->pointer_categories_selection
                        <= ozone->system_tab_end + horizontal_list_size);

   /* Cursor
    * > While the mouse is in the sidebar the box belongs under it,
    *   so draw nothing when it rests between rows. Anywhere else -
    *   the entry list, the header, the footer, the thumbnail bar -
    *   the box is the keyboard selection and has to stay put. */
   if (     (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && (pointer_hover || !sidebar_pointer))
      ozone_draw_cursor(
            ozone,
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset + ozone->dimensions.sidebar_padding_horizontal + ozone->dimensions.spacer_3px,
            entry_width - ozone->dimensions.spacer_5px,
            ozone->dimensions.sidebar_entry_height + ozone->dimensions.spacer_1px,
            (int)((float)(pointer_hover ? hover_y : selection_y)
                  + ozone->animations.scroll_y_sidebar),
            ozone->animations.cursor_alpha,
            mymat);

   if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD)
      ozone_draw_cursor(
            ozone,
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset + ozone->dimensions.sidebar_padding_horizontal + ozone->dimensions.spacer_3px,
            entry_width - ozone->dimensions.spacer_5px,
            ozone->dimensions.sidebar_entry_height + ozone->dimensions.spacer_1px,
            (int)((float)selection_old_y + ozone->animations.scroll_y_sidebar),
            1 - ozone->animations.cursor_alpha,
            mymat);

   /* Keep the owning category visible while the list has focus. */
   if (selection_y && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
   {
      int height = ozone->dimensions.sidebar_entry_icon_size;
      int top    = (int)((float)selection_y + ozone->animations.scroll_y_sidebar)
            + (ozone->dimensions.sidebar_entry_height - height) / 2;
      float color[16];
      ozone_draw_row_accent(p_disp, userdata, video_dims,
            ozone->sidebar_offset + ozone->dimensions.sidebar_padding_horizontal,
            (int)((float)selection_y + ozone->animations.scroll_y_sidebar),
            entry_width, ozone->dimensions.sidebar_entry_height,
            ozone->theme->text_selected, 0.08f * ozone->animations.alpha);
      memcpy(color, ozone->theme->text_selected, sizeof(color));
      gfx_display_set_alpha(color, 0.6f * ozone->animations.alpha);
      gfx_display_draw_quad(p_disp, userdata, video_dims,
            ozone->sidebar_offset + ozone->dimensions.sidebar_padding_horizontal,
            top, VIDEO_SCALE_PACK(ozone->dimensions.spacer_2px, height),
            video_dims, color, NULL);
   }

   /* Menu tabs */
   y = ozone->dimensions.header_height + ozone->dimensions.spacer_1px + ozone->dimensions.sidebar_padding_vertical;
   gfx_display_blend_begin(dispctx, userdata);

   text_alpha   *= ozone->animations.alpha;
   text_alpha_f *= ozone->animations.alpha;

   for (i = 0; i < (unsigned)(ozone->system_tab_end + 1); i++)
   {
      float *col                     = NULL;
      bool selected                  = (ozone->categories_selection_ptr == i);
      unsigned icon                  = ozone_system_tabs_icons[ozone->tabs[i]];

      if (!(col = selected ? ozone->theme->text_selected : ozone->theme->entries_icon))
         col = ozone->pure_white;

      gfx_display_set_alpha(col, ozone->animations.alpha);

      /* Icon */
      ozone_draw_icon(
            p_disp,
            userdata,
            video_dims,
            ozone->dimensions.sidebar_entry_icon_size,
            ozone->dimensions.sidebar_entry_icon_size,
            tab_tex[icon],
            ozone->sidebar_offset
                  + ozone->dimensions.sidebar_padding_horizontal
                  + ozone->dimensions.sidebar_entry_icon_padding,
            y
                  + ozone->dimensions.sidebar_entry_height / 2
                  - ozone->dimensions.sidebar_entry_icon_size / 2
                  + ozone->animations.scroll_y_sidebar,
            0.0f,
            1.0f,
            col,
            mymat);

      /* Text */
      if (!ozone->sidebar_collapsed)
      {
         enum msg_hash_enums value_idx  = ozone_system_tabs_value[ozone->tabs[i]];
         const char *title              = msg_hash_to_str(value_idx);
         uint32_t text_color            = 0;
         float    text_color_hp[4]      = {0.0f, 0.0f, 0.0f, 0.0f};
         if (ozone->theme)
         {
            uint32_t rgba               = selected
               ? ozone->theme->text_selected_rgba
               : ozone->theme->text_sidebar_rgba;
            text_color                  = COLOR_TEXT_ALPHA(rgba, text_alpha);
            ozone_text_color_hp(rgba, text_alpha_f, text_color_hp);
         }

         if (use_smooth_ticker)
         {
            ticker_smooth.selected    = selected;
            ticker_smooth.src_str     = title;

            gfx_animation_ticker_smooth_view(&ticker_smooth, &sidebar_text);
         }
         else
         {
            ticker.selected = selected;
            ticker.str      = title;

            gfx_animation_ticker_view(&ticker, &sidebar_text);
         }

         gfx_display_draw_text_hp(
               ozone->fonts.sidebar.font,
               sidebar_text,
               ticker_x_offset
                     + ozone->sidebar_offset
                     + ozone->dimensions.sidebar_padding_horizontal
                     + ozone->dimensions.sidebar_entry_icon_padding * 2
                     + ozone->dimensions.sidebar_entry_icon_size,
               y
                     + ozone->dimensions.sidebar_entry_height / 2
                     + ozone->fonts.sidebar.line_centre_offset
                     + ozone->animations.scroll_y_sidebar,
               video_dims,
               text_color,
               text_color_hp,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               true);
      }

      y += ozone->dimensions.sidebar_entry_height + ozone->dimensions.sidebar_entry_padding_vertical;
   }

   gfx_display_blend_end(dispctx, userdata);

   /* Console tabs */
   if (horizontal_list_size > 0)
   {
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ozone->sidebar_offset + ozone->dimensions.sidebar_padding_horizontal,
            y + ozone->animations.scroll_y_sidebar,
            VIDEO_SCALE_PACK(entry_width, ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme->entries_border,
            NULL);

      y += ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px;

      gfx_display_blend_begin(dispctx, userdata);

      for (i = 0; i < horizontal_list_size; i++)
      {
         float tab_y_screen;
         ozone_node_t *node   = (ozone_node_t*)ozone->horizontal_list.list[i].userdata;
         float *col           = NULL;
         bool selected        = (ozone->categories_selection_ptr == ozone->system_tab_end + 1 + i);
         uint32_t text_color  = 0;
         float    text_color_hp[4] = {0.0f, 0.0f, 0.0f, 0.0f};

         /* Cull off-screen sidebar entries */
         tab_y_screen = y + ozone->animations.scroll_y_sidebar;
         if (tab_y_screen + ozone->dimensions.sidebar_entry_height < ozone->dimensions.header_height)
            goto console_iterate;
         if (tab_y_screen > (int)video_height - (int)ozone->dimensions.footer_height)
         {
            /* All remaining entries are also below visible area */
            y += (horizontal_list_size - i) * (ozone->dimensions.sidebar_entry_height + ozone->dimensions.sidebar_entry_padding_vertical);
            break;
         }

         if (ozone->theme)
         {
            uint32_t rgba     = selected
               ? ozone->theme->text_selected_rgba
               : ozone->theme->text_sidebar_rgba;
            text_color        = COLOR_TEXT_ALPHA(rgba, text_alpha);
            ozone_text_color_hp(rgba, text_alpha_f, text_color_hp);
         }

         if (!node)
            goto console_iterate;

         if (!(col = (selected ? ozone->theme->text_selected : ozone->theme->entries_icon)))
            col = ozone->pure_white;

         gfx_display_set_alpha(col, ozone->animations.alpha);

         /* A playlist owns custom artwork or borrows the context's
          * fallback. Without either handle it draws the cursor,
          * which stays the icon set's. */
         {
            uintptr_t icon_tex = GFX_SURFACE_HANDLE(node->icon);
            if (!icon_tex)
               icon_tex = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CURSOR];
            ozone_draw_icon(
                  p_disp,
                  userdata,
                  video_dims,
                  ozone->dimensions.sidebar_entry_icon_size,
                  ozone->dimensions.sidebar_entry_icon_size,
                  icon_tex,
               ozone->sidebar_offset
                     + ozone->dimensions.sidebar_padding_horizontal
                     + ozone->dimensions.sidebar_entry_icon_padding,
               y
                     + ozone->dimensions.sidebar_entry_height / 2
                     - ozone->dimensions.sidebar_entry_icon_size / 2
                     + ozone->animations.scroll_y_sidebar,
               0.0f,
               1.0f,
               col,
               mymat);
         }

         /* Text */
         if (ozone->sidebar_collapsed)
            goto console_iterate;

         if (use_smooth_ticker)
         {
            ticker_smooth.selected    = selected;
            ticker_smooth.src_str     = node->console_name;

            gfx_animation_ticker_smooth_view(&ticker_smooth, &sidebar_text);
         }
         else
         {
            ticker.selected = selected;
            ticker.str      = node->console_name;

            gfx_animation_ticker_view(&ticker, &sidebar_text);
         }
         if (sidebar_text == console_title
               && (!selected || (use_smooth_ticker ? !ticker_smooth.idx : !ticker.idx)))
            ozone_sidebar_distinguish_name(&ozone->horizontal_list, i,
                  console_title, sizeof(console_title),
                  use_smooth_ticker ? ozone->fonts.sidebar.font : NULL,
                  ticker_field_width);

         gfx_display_draw_text_hp(
               ozone->fonts.sidebar.font,
               sidebar_text,
               ticker_x_offset
                     + ozone->sidebar_offset
                     + ozone->dimensions.sidebar_padding_horizontal
                     + ozone->dimensions.sidebar_entry_icon_padding * 2
                     + ozone->dimensions.sidebar_entry_icon_size,
               y
                     + ozone->dimensions.sidebar_entry_height / 2
                     + ozone->fonts.sidebar.line_centre_offset
                     + ozone->animations.scroll_y_sidebar,
               video_dims,
               text_color,
               text_color_hp,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               true);

console_iterate:
         y += ozone->dimensions.sidebar_entry_height + ozone->dimensions.sidebar_entry_padding_vertical;
      }

      gfx_display_blend_end(dispctx, userdata);
   }

   font_flush(video_dims, &ozone->fonts.sidebar);

   if (dispctx && dispctx->scissor_end)
      dispctx->scissor_end(userdata, video_dims);
}

static void ozone_thumbnail_bar_hide_end(void *userdata)
{
   ozone_handle_t *ozone      = (ozone_handle_t*)userdata;
   ozone->show_thumbnail_bar  = false;
   ozone->flags              &= ~(OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR);

   if (!((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && menu_is_running_quick_menu()))
      ozone->flags           |= OZONE_FLAG_NEED_COMPUTE;
}

static bool ozone_is_main_menu_playlist(void)
{
   return menu_entries_get_type(0) == FILE_TYPE_RPL_ENTRY;
}

#ifdef HAVE_LIBRETRODB
static bool ozone_is_main_menu_explore(void)
{
   return menu_entries_get_type(0) == FILE_TYPE_RDB;
}
#endif

static void ozone_update_savestate_thumbnail_path(void *data, unsigned i)
{
   /* Off the frame and off the heap: the path is built straight into
    * the one this driver keeps, and only when the slot or the
    * content's state name changed, not on every selection move.
    * The row's label is read in place. */
   settings_t *settings     = config_get_ptr();
   ozone_handle_t *ozone    = (ozone_handle_t*)data;
   bool force               = (i & MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD) ? true : false;
   const char *label;
   bool slot_dropdown;
   int state_slot;

   if (!ozone)
      return;

   i &= ~MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD;

   if (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER_REAL)
      ozone->flags2 |=  OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
   else
      ozone->flags2 &= ~OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;

   if ((ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET)
         || menu_media_controls_settings_active(&ozone->media))
      return;

   /* Savestate thumbnails are only relevant
    * when viewing the running quick menu or state slots */
   if (!(   ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && menu_is_running_quick_menu())
         || (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)))
   {
      ozone->savestate_thumbnail_file_path[0] = '\0';
      ozone->savestate_thumbnail_key = 0;
      return;
   }
   ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR
                   | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);

   if (force)
   {
      /* Only Ozone needs prevent populate removed because of the thumbnail bar */
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   }

   label = menu_entries_selection_label(i);
   if (     !settings->bools.savestate_thumbnail_enable
         || !label || !*label)
   {
      ozone->savestate_thumbnail_file_path[0] = '\0';
      ozone->savestate_thumbnail_key = 0;
      return;
   }

   if (     (state_slot = menu_savestate_row_slot(i,
               settings->ints.state_slot, &slot_dropdown))
               != MENU_SAVESTATE_ROW_NONE)
   {
      if (slot_dropdown)
         ozone->flags |= OZONE_FLAG_IS_STATE_SLOT;

      if (menu_savestate_thumbnail_path_update(
            ozone->savestate_thumbnail_file_path,
            sizeof(ozone->savestate_thumbnail_file_path),
            &ozone->savestate_thumbnail_key, state_slot, force))
      {
         gfx_thumbnail_reset(&ozone->thumbnails.savestate);
      }

      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR
                    | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;

      menu_update_fullscreen_thumbnail_label(
            ozone->fullscreen_thumbnail_label,
            sizeof(ozone->fullscreen_thumbnail_label),
            (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) ? true : false,
            NULL);
   }
   else
   {
      ozone->savestate_thumbnail_file_path[0] = '\0';
      ozone->savestate_thumbnail_key = 0;
   }

   if (     ((ozone->show_thumbnail_bar) != ((ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)
               && (!ozone->hide_thumbnail_bar || ozone->media.settings_open))
         && (!(ozone->flags & OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR))))
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
}

static void ozone_update_savestate_thumbnail_image(void *data)
{
   ozone_handle_t *ozone      = (ozone_handle_t*)data;
   unsigned upscale_threshold = config_get_ptr()->uints.gfx_thumbnail_upscale_threshold;

   if ((!ozone) || (ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET))
      return;

   /* If path is empty, just reset thumbnail */
   if (!*ozone->savestate_thumbnail_file_path)
      gfx_thumbnail_reset(&ozone->thumbnails.savestate);
   else if (ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
   {
      /* A slot the state folder's walk saw without a thumbnail is
       * missing without a stat */
      if (menu_savestate_thumbnail_known_missing(
               ozone->savestate_thumbnail_key))
         gfx_thumbnail_set_missing(&ozone->thumbnails.savestate);
      else
         gfx_thumbnail_request_file(
               ozone->savestate_thumbnail_file_path,
               &ozone->thumbnails.savestate,
               upscale_threshold);
   }

   ozone->thumbnails.savestate.flags |= GFX_THUMB_FLAG_CORE_ASPECT | GFX_THUMB_FLAG_BG_ONLY;
}

static void ozone_entries_update_thumbnail_bar(ozone_handle_t *ozone,
      bool savestate_thumbnail,
      bool is_playlist, bool allow_animation)
{
   struct gfx_animation_ctx_entry entry;
   uintptr_t tag     = (uintptr_t)&ozone->show_thumbnail_bar;

   allow_animation = allow_animation && !ozone->reduce_motion;

   if (ozone->media.settings_open)
      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;

   if (!savestate_thumbnail)
      ozone->flags  &= ~OZONE_FLAG_IS_STATE_SLOT;

   entry.duration    = ANIMATION_CURSOR_DURATION;
   entry.easing_enum = OZONE_EASING_XY;
   entry.tag         = tag;
   entry.subject     = &ozone->animations.thumbnail_bar_position;

   gfx_animation_kill_by_tag(&tag);

   if (ozone->player.active && !ozone->hide_thumbnail_bar)
   {
      ozone->animations.thumbnail_bar_position = ozone->dimensions.thumbnail_bar_width;
      ozone->show_thumbnail_bar = true;
      ozone->flags &= ~OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR;
      return;
   }

   /* Show it
    * > We only want to trigger a 'show' animation
    *   if 'show_thumbnail_bar' is currently false.
    *   However: 'show_thumbnail_bar' is only set
    *   to false by the 'ozone_thumbnail_bar_hide_end'
    *   callback. If the above 'gfx_animation_kill_by_tag()'
    *   kills an existing 'hide' animation, then the
    *   callback will not fire - so the sidebar will be
    *   off screen, but a subsequent attempt to show it
    *   here will fail, since 'show_thumbnail_bar' will
    *   be a false positive. We therefore require an
    *   additional OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR parameter
    *   to track mid-animation state changes... */
   if ( (!ozone->hide_thumbnail_bar || ozone->media.settings_open)
         && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         && ( (!(ozone->show_thumbnail_bar))
            ||  (ozone->flags & OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR))
         && (   ozone_thumbnail_bar_wanted(ozone)
            ||  (ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
      )
   {
      if (allow_animation)
      {
         entry.cb                  = NULL;
         entry.userdata            = NULL;
         entry.target_value        = ozone->dimensions.thumbnail_bar_width;

         gfx_animation_push(&entry);
      }
      else
      {
         ozone->animations.thumbnail_bar_position
                                   = ozone->dimensions.thumbnail_bar_width;
      }

      ozone->show_thumbnail_bar    = true;
      ozone->flags                &= ~OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR;

      /* Want thumbnails to load instantly when thumbnail
       * sidebar first opens */
      ozone->thumbnails.stream_delay = 0.0f;
      gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
   }
   /* Hide it */
   else if ((ozone->hide_thumbnail_bar && !ozone->media.settings_open)
         || (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         || ((ozone->show_thumbnail_bar)
            && !ozone_thumbnail_bar_wanted(ozone)
            && (!((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && !menu_is_running_quick_menu()))
            && (!(ozone->flags & OZONE_FLAG_IS_STATE_SLOT))))
   {
      if (allow_animation)
      {
         entry.cb                  = ozone_thumbnail_bar_hide_end;
         entry.userdata            = ozone;
         entry.target_value        = 0.0f;

         ozone->flags             |= OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR;
         gfx_animation_push(&entry);
      }
      else
      {
         ozone->animations.thumbnail_bar_position = 0.0f;
         ozone_thumbnail_bar_hide_end(ozone);
      }
   }
}

static unsigned ozone_get_horizontal_selection_type(ozone_handle_t *ozone)
{
   if (ozone->categories_selection_ptr > ozone->system_tab_end)
   {
      size_t i = ozone->categories_selection_ptr - ozone->system_tab_end - 1;
      return (ozone->horizontal_list.size) ? ozone->horizontal_list.list[i].type : 0;
   }
   return 0;
}

static bool ozone_is_playlist(ozone_handle_t *ozone, bool depth)
{
   bool is_playlist;

   if (ozone->categories_selection_ptr > ozone->system_tab_end)
   {
      unsigned type = ozone_get_horizontal_selection_type(ozone);
      is_playlist   = type == FILE_TYPE_PLAYLIST_COLLECTION;
   }
   else
   {
      switch (ozone_selected_system_tab(ozone))
      {
         case OZONE_SYSTEM_TAB_MAIN:
            if (ozone_is_main_menu_playlist())
               return true;
         case OZONE_SYSTEM_TAB_SETTINGS:
         case OZONE_SYSTEM_TAB_ADD:
#ifdef HAVE_NETWORKING
         case OZONE_SYSTEM_TAB_NETPLAY:
#endif
#ifdef HAVE_LIBRETRODB
         case OZONE_SYSTEM_TAB_EXPLORE:
#endif
         case OZONE_SYSTEM_TAB_CONTENTLESS_CORES:
            is_playlist = false;
            break;
         case OZONE_SYSTEM_TAB_HISTORY:
         case OZONE_SYSTEM_TAB_FAVORITES:
         case OZONE_SYSTEM_TAB_MUSIC:
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
         case OZONE_SYSTEM_TAB_VIDEO:
#endif
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
         case OZONE_SYSTEM_TAB_IMAGES:
#endif
         default:
            is_playlist = true;
            break;
      }
   }

   if (depth)
      return is_playlist && ozone->depth == 1;

   return is_playlist;
}

static bool ozone_want_collapse(ozone_handle_t *ozone,
      bool ozone_collapse_sidebar,
      bool is_playlist)
{
   return (ozone_collapse_sidebar)
         || (ozone->compact_sidebar
               && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         || (is_playlist && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)));
}

static void ozone_sidebar_update_collapse(ozone_handle_t *ozone,
      bool ozone_collapse_sidebar, bool allow_animation)
{
   /* Collapse sidebar if needed */
   struct gfx_animation_ctx_entry entry;
   bool is_playlist          = ozone_is_playlist(ozone, false);
   bool collapse             = false;
   uintptr_t tag             = (uintptr_t)&ozone->sidebar_collapsed;

   entry.easing_enum         = OZONE_EASING_XY;
   entry.tag                 = tag;
   entry.userdata            = ozone;
   entry.duration            = ANIMATION_CURSOR_DURATION;

   gfx_animation_kill_by_tag(&tag);

   /* Treat Explore lists as playlists */
   if (ozone_get_horizontal_selection_type(ozone) == MENU_EXPLORE_TAB)
      is_playlist = true;

   if (!ozone->show_sidebar)
      goto end;

   /* Do not animate sidebar above first depth level */
   if (ozone->depth > 1 || ozone->reduce_motion
         || !config_get_ptr()->bools.menu_horizontal_animation)
      allow_animation = false;

   /* To collapse or not to collapse */
   collapse = ozone_want_collapse(ozone, ozone_collapse_sidebar, is_playlist);

   /* Skip if already at wanted state */
   if (    ( collapse &&  ozone->sidebar_collapsed)
        || (!collapse && !ozone->sidebar_collapsed))
      goto end;

   /* Collapse it */
   if (collapse)
   {
      if (allow_animation)
      {
         entry.cb             = ozone_sidebar_collapse_end;

         /* Text alpha */
         entry.subject        = &ozone->animations.sidebar_text_alpha;
         entry.target_value   = 0.0f;

         gfx_animation_push(&entry);

         /* Collapse */
         entry.subject        = &ozone->dimensions_sidebar_width;
         entry.target_value   = ozone->dimensions.sidebar_width_collapsed;

         gfx_animation_push(&entry);
      }
      else
      {
         ozone->animations.sidebar_text_alpha = 0.0f;
         ozone->dimensions_sidebar_width      = ozone->dimensions.sidebar_width_collapsed;
         ozone->sidebar_collapsed             = true;
      }
   }
   /* Show it */
   else
   {
      if (allow_animation)
      {
         entry.cb             = NULL;

         /* Text alpha */
         entry.subject        = &ozone->animations.sidebar_text_alpha;
         entry.target_value   = 1.0f;

         gfx_animation_push(&entry);

         /* Collapse */
         entry.subject        = &ozone->dimensions_sidebar_width;
         entry.target_value   = ozone->dimensions.sidebar_width_normal;

         gfx_animation_push(&entry);

         ozone->sidebar_collapsed               = false;
      }
      else
      {
         ozone->animations.sidebar_text_alpha   = 1.0f;
         ozone->dimensions_sidebar_width        = ozone->dimensions.sidebar_width_normal;
         ozone->sidebar_collapsed               = false;
      }
   }

   if (allow_animation)
   {
      /* Cursor animation */
      ozone->animations.cursor_alpha = 0.0f;
      ozone->cursor_fade_started     = true;

      entry.cb                       = NULL;
      entry.duration                 = ANIMATION_CURSOR_DURATION;
      entry.easing_enum              = OZONE_EASING_ALPHA;
      entry.subject                  = &ozone->animations.cursor_alpha;
      entry.tag                      = tag;
      entry.target_value             = 1.0f;
      entry.userdata                 = NULL;

      gfx_animation_push(&entry);
   }
   else
   {
      ozone->animations.cursor_alpha = 1.0f;
      ozone->cursor_fade_started     = false;
   }

end:
   ozone_entries_update_thumbnail_bar(ozone, config_get_ptr()->bools.savestate_thumbnail_enable,
         is_playlist, allow_animation);
}

static void ozone_go_to_sidebar(ozone_handle_t *ozone,
      bool ozone_collapse_sidebar, uintptr_t tag)
{
   settings_t *settings           = config_get_ptr();
   bool menu_show_sublabels       = settings->bools.menu_show_sublabels;
   bool menu_current_sel_only     = settings->bools.menu_show_sublabels_current_selection_only;
   ozone->selection_old           = ozone->selection;

   if (!ozone->show_sidebar)
      return;

   if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
      ozone->flags               |=  OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
   else
      ozone->flags               &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
   ozone->flags                  |=  OZONE_FLAG_CURSOR_IN_SIDEBAR;

   /* If sublabels are enabled only for the currently selected entry,
    * recalculate geometry values to keep correct spacing and animation. */
   if (menu_show_sublabels && menu_current_sel_only)
      ozone->flags               |= OZONE_FLAG_NEED_COMPUTE;

   /* Remember last selection per tab, for as many tabs as the array
    * holds */
   if (ozone->categories_selection_ptr < ARRAY_SIZE(ozone->tab_selection))
      ozone->tab_selection[ozone->categories_selection_ptr] = ozone->selection;

   ozone_sidebar_update_collapse(ozone, ozone_collapse_sidebar, true);

#ifdef HAVE_AUDIOMIXER
   audio_driver_mixer_play_scroll_sound(false);
#endif
}

static void linebreak_after_colon(char (*str)[NAME_MAX_LENGTH])
{
   char *p;
   for (p = *str; *p; p++)
   {
      if (*p == ':')
      {
         *++p = '\n';
         break;
      }
   }
}

/* Returned strings are borrowed from the cached playlist for this call. */
static const char *ozone_playlist_core_name(const struct playlist_entry *entry,
      const char *default_core, const char *default_name)
{
   const char *core_path;
   const char *core_name;
   if (!entry)
      return NULL;
   core_path = entry->core_path;
   core_name = entry->core_name;
   if (string_is_equal(core_path, FILE_PATH_DETECT)
         && string_is_equal(core_name, FILE_PATH_DETECT))
   {
      core_path = default_core;
      core_name = default_name;
   }
   if (core_name && *core_name && core_path && *core_path
         && !string_is_equal(core_name, FILE_PATH_DETECT)
         && !string_is_equal(core_path, FILE_PATH_DETECT))
      return core_name;
   return NULL;
}

/* Dual-context: called from the main thread (sidebar navigation,
 * thumbnail refresh) and from the frame path via
 * ozone_compute_entries_position(); the values arrive as arguments
 * and each caller supplies them from its own context - the live
 * settings on the main paths, the snapshot on the frame path. */
static void ozone_update_content_metadata(ozone_handle_t *ozone,
      bool content_runtime_log, bool content_runtime_log_aggregate,
      bool scroll_content_metadata, bool show_entry_idx)
{
   struct menu_state *menu_st        = menu_state_get_ptr();
   menu_list_t *menu_list            = menu_st->entries.list;
   size_t selection                  = menu_st->selection_ptr;
   playlist_t *playlist              = playlist_get_cached();

   /* Must check whether core corresponds to 'viewer'
    * content even when not using a playlist, otherwise
    * file browser image updates are mishandled */

   if (*menu_st->thumbnail_path_data->content_core_name)
   {
      if (     !strcmp(
               menu_st->thumbnail_path_data->content_core_name,
               "imageviewer")
            || !strcmp(
               menu_st->thumbnail_path_data->content_core_name,
               "musicplayer")
            || !strcmp(
               menu_st->thumbnail_path_data->content_core_name,
               "movieplayer"))
         ozone->flags2 |=  OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
      else
         ozone->flags2 &= ~OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
   }
   else
      ozone->flags2 &= ~OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;

   if (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER)
      ozone->flags2 |=  OZONE_FLAG2_SELECTION_CORE_IS_VIEWER_REAL;
   else
      ozone->flags2 &= ~OZONE_FLAG2_SELECTION_CORE_IS_VIEWER_REAL;

   if ( (playlist
         && (   (ozone->flags   & OZONE_FLAG_IS_PLAYLIST)
            ||  (ozone->flags   & OZONE_FLAG_IS_EXPLORE_LIST)
            || ((ozone->flags2  & OZONE_FLAG2_IS_QUICK_MENU) && !menu_is_running_quick_menu())))
         || (   (ozone->flags   & OZONE_FLAG_IS_DB_MANAGER_LIST) && ozone->depth == 4))
   {
      size_t _len;
      const char *core_label             = NULL;
      const struct playlist_entry *entry = NULL;
      ssize_t playlist_index             = selection;
      size_t list_size                   = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
      menu_rows_t *list                  = MENU_LIST_GET_SELECTION(menu_list, 0);

      if (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
      {
         playlist_index        = ozone->playlist_index;
         list_size             = playlist_get_size(playlist);

         /* Fill play time if applicable */
         if (content_runtime_log || content_runtime_log_aggregate)
            playlist_get_index(playlist, playlist_index, &entry);
      }
#if defined(HAVE_LIBRETRODB)
      else if (list
            && (selection < list_size)
            && (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST))
      {
         playlist_index = menu_explore_get_entry_playlist_index(
               list->list[selection].type, &playlist, &entry, list, &selection, &list_size);

         /* Fill play time if applicable */
         if (content_runtime_log || content_runtime_log_aggregate)
            playlist_get_index(playlist, playlist_index, &entry);

         /* Remember playlist index for metadata */
         if (playlist_index >= 0)
            ozone->playlist_index = playlist_index;
      }
#endif
      /* Get playlist index corresponding
       * to the selected entry */
      else if (list
            && (selection < list_size)
            && (list->list[selection].type == FILE_TYPE_RPL_ENTRY))
      {
         playlist_index        = list->list[selection].entry_idx;

         /* Fill play time if applicable */
         if (content_runtime_log || content_runtime_log_aggregate)
            playlist_get_index(playlist, playlist_index, &entry);

         /* Remember playlist index for metadata */
         ozone->playlist_index = playlist_index;
      }

      /* Fill entry enumeration */
      if (show_entry_idx)
      {
         unsigned long _entry = menu_entries_search_get_terms()
               ? (unsigned long)(menu_st->selection_ptr + 1)
               : (unsigned long)(playlist_index + 1);

         if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
            _entry            = (unsigned long)(selection + 1);

         snprintf(ozone->selection_entry_enumeration,
               sizeof(ozone->selection_entry_enumeration),
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_INFO_ENTRY_IDX),
               _entry, (unsigned long)list_size);

         if (!scroll_content_metadata)
            linebreak_after_colon(&ozone->selection_entry_enumeration);
      }
      else
         ozone->selection_entry_enumeration[0] = '\0';

      /* Core metadata is independent of the runtime logging preference. */
      {
         const struct playlist_entry *metadata_entry = entry;
         if (!metadata_entry && playlist && playlist_index >= 0
               && (size_t)playlist_index < playlist_get_size(playlist)
               && ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
                     || (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
                     || (list && selection < list_size
                           && list->list[selection].type == FILE_TYPE_RPL_ENTRY)))
            playlist_get_index(playlist, playlist_index, &metadata_entry);
         if (metadata_entry)
            core_label = ozone_playlist_core_name(metadata_entry,
                  playlist ? playlist_get_default_core_path(playlist) : NULL,
                  playlist ? playlist_get_default_core_name(playlist) : NULL);
         else if (*menu_st->thumbnail_path_data->content_core_name
               && !string_is_equal(menu_st->thumbnail_path_data->content_core_name, FILE_PATH_DETECT))
            core_label = menu_st->thumbnail_path_data->content_core_name;
      }
      if (!core_label)
         core_label = msg_hash_to_str(MSG_AUTODETECT);

      _len  = strlcpy(ozone->selection_core_name,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_CORE),
            sizeof(ozone->selection_core_name));
      _len += strlcpy_lit(ozone->selection_core_name + _len, " ",
            sizeof(ozone->selection_core_name)   - _len);
      strlcpy(ozone->selection_core_name + _len, core_label,
            sizeof(ozone->selection_core_name) - _len);

      if (!scroll_content_metadata)
         linebreak_after_colon(&ozone->selection_core_name);

      /* Word wrap core name string, if required */
      if (!scroll_content_metadata)
      {
         char tmpstr[256];
         unsigned metadata_len =
               (ozone->dimensions.thumbnail_bar_width
                     - ((ozone->dimensions.sidebar_entry_icon_padding * 2) * 2))
                     / ozone->fonts.footer.glyph_width;
         size_t _len = strlcpy(tmpstr, ozone->selection_core_name, sizeof(tmpstr));
         (ozone->word_wrap)(ozone->selection_core_name,
               sizeof(ozone->selection_core_name),
               tmpstr, _len,
               metadata_len, ozone->fonts.footer.wideglyph_width, 0);
         ozone->selection_core_name_lines = ozone_count_lines(ozone->selection_core_name);
      }
      else
         ozone->selection_core_name_lines = 1;

      if (entry)
      {
         if (     (PLAYLIST_RUNTIME_STATUS(entry) == PLAYLIST_RUNTIME_UNKNOWN)
               || (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
            runtime_update_playlist(playlist, playlist_index);

         if (entry->runtime_str && *entry->runtime_str)
            strlcpy(ozone->selection_playtime, entry->runtime_str, sizeof(ozone->selection_playtime));
         if (entry->last_played_str && *entry->last_played_str)
            strlcpy(ozone->selection_lastplayed, entry->last_played_str, sizeof(ozone->selection_lastplayed));
      }
      else
      {
         const char *disabled_str = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED);
         size_t _len  = strlcpy(ozone->selection_playtime,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME),
               sizeof(ozone->selection_playtime));
         _len        += strlcpy_lit(ozone->selection_playtime  + _len, " ",
                  sizeof(ozone->selection_playtime) - _len);
         strlcpy(ozone->selection_playtime + _len, disabled_str, sizeof(ozone->selection_playtime) - _len);

         _len  = strlcpy(ozone->selection_lastplayed,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED),
               sizeof(ozone->selection_lastplayed));
         _len += strlcpy_lit(ozone->selection_lastplayed  + _len, " ",
                  sizeof(ozone->selection_lastplayed) - _len);
         strlcpy(ozone->selection_lastplayed + _len, disabled_str, sizeof(ozone->selection_lastplayed) - _len);
      }

      if (!scroll_content_metadata)
      {
         linebreak_after_colon(&ozone->selection_playtime);
         linebreak_after_colon(&ozone->selection_lastplayed);
      }

      /* Word wrap last played string, if required */
      if (!scroll_content_metadata)
      {
         /* Note: Have to use a fixed length of '30' here, to
          * avoid awkward wrapping for certain last played time
          * formats. Last played strings are well defined, however
          * (unlike core names), so this should never overflow the
          * side bar */
         char tmpstr[256];
         size_t _len = strlcpy(tmpstr, ozone->selection_lastplayed, sizeof(tmpstr));
         (ozone->word_wrap)(ozone->selection_lastplayed,
               sizeof(ozone->selection_lastplayed), tmpstr, _len, 30, 100, 0);
         ozone->selection_lastplayed_lines = ozone_count_lines(ozone->selection_lastplayed);
      }
      else
         ozone->selection_lastplayed_lines = 1;
   }
}

static void ozone_tab_set_selection(void *data)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;

   /* Do not set tab selection when using pointer */
   if (     ozone
         && !(ozone->flags2 & OZONE_FLAG2_LAST_POINTER_IN_SIDEBAR))
   {
      size_t tab_selection =
            (ozone->categories_selection_ptr < ARRAY_SIZE(ozone->tab_selection))
            ? ozone->tab_selection[ozone->categories_selection_ptr]
            : 0;
      if (tab_selection)
      {
         struct menu_state *menu_st = menu_state_get_ptr();
         menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
         /* a selection remembered from a longer list lands on its last
          * entry, but not on a placeholder the finished read replaces */
         if (!selection_buf || !selection_buf->size)
            return;
         tab_selection              = menu_entries_restorable_selection(
               selection_buf, tab_selection);
         menu_st->selection_ptr     = tab_selection;
         ozone_selection_changed(ozone, false);
      }
   }
}

static bool ozone_remembers_selection(const ozone_handle_t *ozone,
      unsigned mode)
{
   if (mode == MENU_REMEMBER_SELECTION_MAIN)
   {
      unsigned tab = ozone_selected_system_tab(ozone);
      return tab == OZONE_SYSTEM_TAB_MAIN || tab == OZONE_SYSTEM_TAB_SETTINGS;
   }
   return mode == MENU_REMEMBER_SELECTION_ALWAYS
         || (mode == MENU_REMEMBER_SELECTION_PLAYLISTS
               && (ozone->flags & OZONE_FLAG_IS_PLAYLIST));
}

static void ozone_leave_sidebar(ozone_handle_t *ozone,
      bool ozone_collapse_sidebar, uintptr_t tag,
      unsigned remember_selection_type)
{
   settings_t *settings             = config_get_ptr();
   bool menu_show_sublabels         = settings->bools.menu_show_sublabels;
   bool menu_current_sel_only       = settings->bools.menu_show_sublabels_current_selection_only;

   {
      /* Main-thread path: the live settings are this context's
       * source, exactly as the snapshot is the frame path's. */
      settings_t *ucm_settings = config_get_ptr();
      ozone_update_content_metadata(ozone,
            ucm_settings->bools.content_runtime_log,
            ucm_settings->bools.content_runtime_log_aggregate,
            ucm_settings->bools.ozone_scroll_content_metadata,
            ucm_settings->bools.playlist_show_entry_idx);
   }

   ozone->categories_active_idx_old = ozone->categories_selection_ptr;

   if (!ozone->show_sidebar)
      return;

   if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
      ozone->flags                 |=  OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
   else
      ozone->flags                 &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
   ozone->flags                    &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
   /* If sublabels are enabled only for the currently selected entry,
    * recalculate geometry values to keep correct spacing and animation. */
   if (menu_show_sublabels && menu_current_sel_only)
      ozone->flags                 |= OZONE_FLAG_NEED_COMPUTE;

   /* Restore last selection per tab */
   if (ozone_remembers_selection(ozone, remember_selection_type)
         && !menu_settings_search_active())
      ozone_tab_set_selection(ozone);

   ozone_sidebar_update_collapse(ozone, ozone_collapse_sidebar, true);

#ifdef HAVE_AUDIOMIXER
   audio_driver_mixer_play_scroll_sound(true);
#endif
}

/* Nodes come from a pool, not one malloc() per list entry: a list's
 * nodes are taken and given back as it is built and cleared, and a
 * large playlist reaches libc a few dozen times instead of once per
 * row. Every node goes back through ozone_free_node(), the
 * userdata_free hook of each list holding one. Lists can outlive the
 * driver, so once it is freed the pool is released by the last node
 * back. Main thread only. */
static mempool_t ozone_node_pool;
static mempool_t ozone_cover_pool;
static bool      ozone_node_pool_ready;
static bool      ozone_node_pool_release;

static void ozone_node_pool_release_if_idle(void)
{
   if (     ozone_node_pool_ready
         && ozone_node_pool_release
         && !ozone_node_pool.live && !ozone_cover_pool.live)
   {
      mempool_deinit(&ozone_cover_pool);
      mempool_deinit(&ozone_node_pool);
      ozone_node_pool_ready   = false;
      ozone_node_pool_release = false;
   }
}

/* Invalidate older loads once before a batch replaces or retires targets. */
static void ozone_cancel_cover_requests(bool *requests_cancelled)
{
   if (requests_cancelled && *requests_cancelled)
      return;
   gfx_thumbnail_cancel_pending_requests();
   if (requests_cancelled)
      *requests_cancelled = true;
}

/* Covers move from live nodes to transition snapshots. Keep their
 * addresses stable until the owner cancels requests and returns them. */
static ozone_cover_t *ozone_alloc_cover(void)
{
   ozone_cover_t *cover;
   if (!ozone_cover_pool.block_size)
      mempool_init(&ozone_cover_pool, sizeof(*cover), 16);
   if (!(cover = (ozone_cover_t*)mempool_alloc(&ozone_cover_pool)))
      return NULL;
   gfx_thumbnail_init_blank(&cover->image);
   /* The ticker establishes its starting position on first selection. */
   cover->ticker_selected = false;
   cover->current_content = false;
   cover->requested = false;
   cover->sublabel[0] = '\0';
   return cover;
}

static void ozone_free_cover(ozone_node_t *node, bool *requests_cancelled)
{
   if (!node || !node->cover)
      return;
   ozone_cancel_cover_requests(requests_cancelled);
   gfx_thumbnail_reset(&node->cover->image);
   mempool_free(&ozone_cover_pool, node->cover);
   node->cover = NULL;
   ozone_node_pool_release_if_idle();
}

static void ozone_free_node(ozone_node_t *node, bool *requests_cancelled)
{
   if (!node)
      return;

   ozone_free_cover(node, requests_cancelled);

   if (!(node->attr & OZONE_NODE_SHARED_ICON_BIT))
      gfx_surface_free(node->icon);
   if (!(node->attr & OZONE_NODE_SHARED_CONTENT_BIT))
      gfx_surface_free(node->content_icon);

   if (node->console_name && !(node->attr & OZONE_NODE_BORROWED_NAME_BIT))
      free(node->console_name);

   node->console_name = NULL;

   /* Shared with every other node of the same list; released by
    * reference, never with free(). */
   if (node->fullpath)
      menu_str_unref(node->fullpath);

   node->fullpath = NULL;

   mempool_free(&ozone_node_pool, node);
   ozone_node_pool_release_if_idle();
}

/* menu_rows_t::userdata_free hook; see the matching comment on
 * xmb_free_node_cb(). */
static void ozone_free_node_cb(void *userdata)
{
   ozone_free_node((ozone_node_t*)userdata, NULL);
}

static void ozone_free_list_nodes(menu_rows_t *list, bool actiondata)
{
   unsigned i, size = list ? (unsigned)list->size : 0;
   bool requests_cancelled = false;

   for (i = 0; i < size; ++i)
   {
      ozone_free_node((ozone_node_t*)menu_rows_get_userdata_at_offset(list, i),
            &requests_cancelled);

      list->list[i].userdata = NULL;

      if (actiondata)
         menu_rows_free_actiondata(list, i);
   }
}

static void ozone_release_old_covers(ozone_handle_t *ozone)
{
   size_t i;
   /* Requests were cancelled when the visible rows changed owners. */
   bool cancelled = true;
   if (!ozone->old_cover_list)
      return;
   for (i = 0; i < ozone->entries_old_size; i++)
      ozone_free_cover(&ozone->entries_old[i].node, &cancelled);
   ozone->old_cover_list = false;
}

/* Capture the visible range of the outgoing list.
 *
 * This used to be ozone_list_deep_copy(): a second menu_rows_t with
 * strdup()ed path/label/alt, a heap-copied ozone_node_t and a shallow
 * memcpy of each entry's menu_file_list_cbs_t, kept alive so that
 * ozone_draw_entries() could call menu_entry_get() against it on every
 * frame of the transition.
 *
 * Nothing about that held up.  The copied cbs carries a ->setting
 * pointer into a settings list that is freed with the real menu list,
 * and its action_get_value/action_sublabel handlers resolve against
 * global state -- playlist_get_cached() and friends -- that has
 * already moved on to the incoming list by the time the animation
 * runs.  So the "old" list was being re-derived every frame from a
 * mixture of dangling and current state to produce strings that, by
 * definition, should have been frozen when the list changed.
 *
 * Resolve them once here instead, while the source list is still
 * live.  The snapshot is then pure data: no callbacks, no borrowed
 * pointers, nothing to keep in sync and nothing to alias. */
static void ozone_snapshot_visible(ozone_handle_t *ozone,
      const menu_rows_t *src, size_t first, size_t last)
{
   size_t i, j     = 0;
   size_t count, bytes;
   char *labels;


   ozone_release_old_covers(ozone);
   free(ozone->entries_old);
   ozone->entries_old      = NULL;
   ozone->entries_old_size = 0;

   if (!src || first > last || last >= src->size)
      return;

   /* Icon lookup still needs the old identifiers after a list change.
    * Pack them behind the visible rows in the same allocation. */
   count = last - first + 1;
   if (count > (size_t)-1 / sizeof(*ozone->entries_old))
      return;
   bytes = count * sizeof(*ozone->entries_old);
   for (i = first; i <= last; i++)
   {
      const char *label = src->list[i].label;
      size_t extra = menu_entry_snapshot_text(&src->list[i], true, false, NULL, NULL);
      if (extra > (size_t)-1 - bytes)
         return;
      bytes += extra;
      if (label && *label)
      {
         size_t len = strlen(label) + 1;
         if (len > (size_t)-1 - bytes)
            return;
         bytes += len;
      }
   }
   if (!(ozone->entries_old = (ozone_old_entry_t*)calloc(1, bytes)))
      return;
   labels = (char*)(ozone->entries_old + count);

   for (i = first; i <= last; ++i, ++j)
   {
      ozone_old_entry_t *e     = &ozone->entries_old[j];
      const ozone_node_t *node = (const ozone_node_t*)src->list[i].userdata;

      e->entry_idx             = src->list[i].entry_idx;

      if ((e->has_node = (node != NULL)))
      {
         e->node               = *node;
         /* Never borrow owned pointers. Cover List transfers artwork
          * separately after the snapshot is complete. */
         e->node.cover         = NULL;
         e->node.fullpath      = NULL;
         e->node.console_name  = NULL;
      }

      MENU_ENTRY_INITIALIZE(e->entry);
      labels += menu_entry_snapshot_text(&src->list[i], true, false, &e->entry, labels);
      if (src->list[i].label && *src->list[i].label)
      {
         size_t len = strlen(src->list[i].label) + 1;
         memcpy(labels, src->list[i].label, len);
         e->entry.label = labels;
         labels += len;
      }
   }

   /* Finish laying out the tail before invoking any callbacks. */
   for (i = first; i <= last; ++i)
   {
      ozone_old_entry_t *e = &ozone->entries_old[i - first];
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)src->list[i].actiondata;

      e->entry.flags |= MENU_ENTRY_FLAG_BASELINE_ENABLED
                      | MENU_ENTRY_FLAG_VALUE_ENABLED;
      if (cbs && cbs->setting && cbs->setting->type == ST_BIND)
      {
         /* The transition outlives the source list and its borrowed text. */
         const char *path = menu_entry_get_draw(&e->entry, i, (menu_rows_t*)src);
         if (path != e->entry.path)
            strlcpy(e->entry.path_buffer, path, NAME_MAX_LENGTH);
      }
      else
      {
         menu_entry_get(&e->entry, 0, i, (void*)src, true);
         menu_entry_get_dropdown_preview(&e->entry, i, src);
      }
      /* Icon lookup needs the filename, independently of display-name
       * truncation. Preserve it while the outgoing list still owns it. */
      if ((e->entry.type == FILE_TYPE_PLAYLIST_COLLECTION
               || e->entry.enum_idx == MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS)
            && !string_is_empty(src->list[i].path))
         strlcpy(e->entry.path_buffer, path_basename_nocompression(src->list[i].path),
               NAME_MAX_LENGTH);
   }

   ozone->entries_old_size = j;
}

/* Sorting temporarily expands the cleanup range to the whole playlist.
 * Both loading and transition snapshots should stay viewport-sized. */
static void ozone_cover_range(const ozone_handle_t *ozone, size_t count,
      int height, size_t *first, size_t *end)
{
   float scroll = ozone->animations.scroll_y;
   *first = *end = 0;
   if (!ozone->cover_list || !ozone->cover_row_height || height <= 0)
      return;
   if (scroll < 0)
      *first = MIN(count, (size_t)(-scroll / ozone->cover_row_height));
   *end = MIN(count, *first + height / ozone->cover_row_height + 2);
}

static void ozone_list_cache(void *data,
      enum menu_list_type type, unsigned action)
{
   size_t y, entries_end;
   unsigned i;
   unsigned video_info_height;
   float bottom_boundary;
   ozone_node_t *first_node;
   float scale_factor;
   unsigned first             = 0;
   unsigned last              = 0;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = NULL;
   ozone_handle_t *ozone      = (ozone_handle_t*)data;

   if (!ozone || ozone->dropdown.depth)
      return;

   if (ozone->cover_list && type != MENU_LIST_PLAIN)
      ozone->flags2 |= OZONE_FLAG2_BLOCK_ANIMATION;

   scale_factor               = ozone->last_scale_factor;
   ozone->selection_old_list  = ozone->selection;
   ozone->old_grouped         = menu_has_settings_groups(
         MENU_LIST_GET(menu_list, 0), MENU_SETTINGS_TAB);
   ozone->scroll_old          = ozone->animations.scroll_y;

   ozone->flags              |=  OZONE_FLAG_NEED_COMPUTE;
   if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
      ozone->flags           |=  OZONE_FLAG_IS_PLAYLIST_OLD;
   else
      ozone->flags           &= ~OZONE_FLAG_IS_PLAYLIST_OLD;

   /* Deep copy visible elements */
   video_info_height          = VIDEO_SCALE_H(ozone->last_dims);
   y                          = ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical;
   entries_end                = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
   selection_buf              = MENU_LIST_GET_SELECTION(menu_list, 0);
   bottom_boundary            = video_info_height - ozone->dimensions.header_height - ozone->dimensions.footer_height;

   if (ozone->cover_list && type == MENU_LIST_PLAIN)
   {
      size_t start, end, j;
      bool cancelled = false;
      ozone_cover_range(ozone, selection_buf->size,
            (int)video_info_height - (int)y - ozone->dimensions.footer_height
            - ozone->dimensions.spacer_1px, &start, &end);
      ozone_snapshot_visible(ozone, end > start ? selection_buf : NULL,
            start, end > start ? end - 1 : start);
      ozone->old_cover_list = true;
      ozone->selection_old_list = ozone->selection >= start
            ? ozone->selection - start : OZONE_ENTRY_NONE;
      /* Transfer visible artwork before the playlist nodes are freed.
       * Keep the thumbnail addresses stable until the fade completes. */
      for (j = 0; j < ozone->entries_old_size; j++)
      {
         ozone_node_t *node = (ozone_node_t*)selection_buf->list[start + j].userdata;
         if (node && node->cover)
         {
            ozone_cancel_cover_requests(&cancelled);
            ozone->entries_old[j].node.cover = node->cover;
            node->cover = NULL;
         }
      }
      return;
   }

   if (!selection_buf->size)
      return;

   for (i = 0; i < entries_end; i++)
   {
      ozone_node_t *node = (ozone_node_t*)selection_buf->list[i].userdata;

      if (!node || !OZONE_NODE_HEIGHT(node))
         continue;

      if (y + ozone->animations.scroll_y + OZONE_NODE_HEIGHT(node) + 20 * scale_factor < ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical)
      {
         first++;
         goto text_iterate;
      }
      else if (y + ozone->animations.scroll_y - OZONE_NODE_HEIGHT(node) - 20 * scale_factor > bottom_boundary)
         goto text_iterate;

      last++;

text_iterate:
      y += OZONE_NODE_HEIGHT(node);
   }

   if (last)
   {
      last                 -= 1;
      last                 += first;
   }

   first_node               = (ozone_node_t*)selection_buf->list[first].userdata;
   ozone->old_list_offset_y = (first_node) ? first_node->position_y : 0;

   ozone_snapshot_visible(ozone, selection_buf, first, last);
}

static void ozone_change_tab(ozone_handle_t *ozone,
      enum msg_hash_enums tab, enum menu_settings_type type)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *menu_stack    = MENU_LIST_GET(menu_list, 0);
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t stack_size          = menu_stack ? menu_stack->size : 0;

   /* The tab label lives on the entry the stack is currently sitting
    * on. With no such entry, stack_size - 1 indexes SIZE_MAX and the
    * free below releases whatever that read returns. */
   if (stack_size < 1)
      return;

   menu_rows_set_label_at_offset(menu_stack, stack_size - 1,
         msg_hash_to_str(tab));
   menu_stack->list[stack_size - 1].type  = type;

   ozone_list_cache(ozone, MENU_LIST_HORIZONTAL, MENU_ACTION_LEFT);

   menu_driver_deferred_push_content_list(selection_buf);
}

static void ozone_sidebar_goto(ozone_handle_t *ozone, size_t new_selection)
{
   static const enum msg_hash_enums ozone_system_tabs_idx[OZONE_SYSTEM_TAB_LAST]      = {
      MENU_ENUM_LABEL_MAIN_MENU,
      MENU_ENUM_LABEL_SETTINGS_TAB,
      MENU_ENUM_LABEL_HISTORY_TAB,
      MENU_ENUM_LABEL_FAVORITES_TAB,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      MENU_ENUM_LABEL_IMAGES_TAB,
#endif
      MENU_ENUM_LABEL_MUSIC_TAB,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      MENU_ENUM_LABEL_VIDEO_TAB,
#endif
#ifdef HAVE_NETWORKING
      MENU_ENUM_LABEL_NETPLAY_TAB,
#endif
      MENU_ENUM_LABEL_ADD_TAB,
      MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB,
#ifdef HAVE_LIBRETRODB
      MENU_ENUM_LABEL_EXPLORE_TAB
#endif
   };
   static const enum menu_settings_type ozone_system_tabs_type[OZONE_SYSTEM_TAB_LAST] = {
      MENU_SETTINGS,
      MENU_SETTINGS_TAB,
      MENU_HISTORY_TAB,
      MENU_FAVORITES_TAB,
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
      MENU_IMAGES_TAB,
#endif
      MENU_MUSIC_TAB,
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      MENU_VIDEO_TAB,
#endif
#ifdef HAVE_NETWORKING
      MENU_NETPLAY_TAB,
#endif
      MENU_ADD_TAB,
      MENU_CONTENTLESS_CORES_TAB,
#ifdef HAVE_LIBRETRODB
      MENU_EXPLORE_TAB
#endif
   };

   unsigned video_info_height = VIDEO_SCALE_H(ozone->last_dims);
   struct gfx_animation_ctx_entry entry;
   uintptr_t tag = (uintptr_t)ozone;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_input_t *menu_input   = &menu_st->input_state;
   /* The pointer already put the box on this row, so restarting the
    * crossfade would blink it out and light up the outgoing tab,
    * which was never drawn under the pointer in the first place. */
   bool pointer_led           = (ozone->flags  & OZONE_FLAG_CURSOR_MODE)
                             && (ozone->flags2 & OZONE_FLAG2_POINTER_ON_CATEGORY)
                             && (ozone->pointer.type == MENU_POINTER_MOUSE)
                             && (ozone->pointer_categories_selection == new_selection);

   bool tab_changed = ozone->categories_selection_ptr != new_selection;
   menu_search_terms_t *search;

   if (tab_changed)
   {
      search = menu_entries_search_get_terms();
      if (search && ozone->categories_selection_ptr < ARRAY_SIZE(ozone->tab_selection))
         ozone->tab_selection[ozone->categories_selection_ptr] = search->selection[0];
      ozone->categories_active_idx_old = ozone->categories_selection_ptr;
      ozone->categories_selection_ptr  = new_selection;

      if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         ozone->flags                 |=  OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
      else
         ozone->flags                 &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;

      gfx_animation_kill_by_tag(&tag);
   }

   /* ozone->animations.scroll_y_sidebar will be modified
    * > Set scroll acceleration to zero to minimise
    *   potential conflicts */
   menu_input->pointer.y_accel    = 0.0f;

   /* Cursor animation */
   if (pointer_led || ozone->reduce_motion)
   {
      ozone->animations.cursor_alpha = 1.0f;
      ozone->cursor_fade_started     = false;
   }
   else
   {
      ozone->animations.cursor_alpha = 0.0f;
      ozone->cursor_fade_started     = true;

      entry.cb             = NULL;
      entry.duration       = ANIMATION_CURSOR_DURATION;
      entry.easing_enum    = OZONE_EASING_ALPHA;
      entry.subject        = &ozone->animations.cursor_alpha;
      entry.tag            = tag;
      entry.target_value   = 1.0f;
      entry.userdata       = NULL;

      gfx_animation_push(&entry);
   }

   /* Scroll animation */
   entry.cb           = NULL;
   entry.duration     = ANIMATION_CURSOR_DURATION;
   entry.easing_enum  = OZONE_EASING_XY;
   entry.subject      = &ozone->animations.scroll_y_sidebar;
   entry.tag          = tag;
   entry.target_value = ozone_sidebar_get_scroll_y(ozone, video_info_height);
   entry.userdata     = NULL;

   if (ozone->reduce_motion)
      ozone->animations.scroll_y_sidebar = entry.target_value;
   else
      gfx_animation_push(&entry);

   if (new_selection > ozone->system_tab_end)
      ozone_change_tab(ozone, MENU_ENUM_LABEL_HORIZONTAL_MENU, MENU_SETTING_HORIZONTAL_MENU);
   else
      ozone_change_tab(ozone, ozone_system_tabs_idx[ozone->tabs[new_selection]], ozone_system_tabs_type[ozone->tabs[new_selection]]);

   /* The terms follow the sidebar, but each saved row belongs to the
    * list in which the term was entered. Nested filters start at the
    * first match in a new tab; the last Back restores that tab's row. */
   if (tab_changed && (search = menu_entries_search_get_terms()) != NULL)
   {
      memset(search->selection, 0, search->size * sizeof(search->selection[0]));
      if (new_selection < ARRAY_SIZE(ozone->tab_selection)
            && ozone_remembers_selection(ozone,
                  config_get_ptr()->uints.menu_remember_selection))
         search->selection[0] = ozone->tab_selection[new_selection];
   }
}

static void ozone_sidebar_entries_build_scroll_indices(ozone_handle_t *ozone)
{
   size_t i                     = 0;
   const char *path             = ozone->horizontal_list.list[0].alt
                                ? ozone->horizontal_list.list[0].alt
                                : ozone->horizontal_list.list[0].path;
   int ret                      = path ? TOLOWER((int)*path) : 0;
   int current                  = ELEM_GET_FIRST_CHAR(ret);

   ozone->sidebar_index_list[0] = 0;
   ozone->sidebar_index_size    = 1;

   for (i = 1; i < ozone->horizontal_list.size; i++)
   {
      int first;
      path    = ozone->horizontal_list.list[i].alt
              ? ozone->horizontal_list.list[i].alt
              : ozone->horizontal_list.list[i].path;
      ret     = path ? TOLOWER((int)*path) : 0;
      first   = ELEM_GET_FIRST_CHAR(ret);

      if (first != current)
      {
         /* Add scroll index */
         ozone->sidebar_index_list[ozone->sidebar_index_size] = i + ozone->system_tab_end + 1;
         if (!((ozone->sidebar_index_size + 1) >= SCROLL_INDEX_SIZE))
            ozone->sidebar_index_size++;
      }

      current = first;
   }

   /* Add scroll index */
   ozone->sidebar_index_list[ozone->sidebar_index_size] =
         ozone->system_tab_end + ozone->horizontal_list.size;
   if (!((ozone->sidebar_index_size + 1) >= SCROLL_INDEX_SIZE))
      ozone->sidebar_index_size++;
}

static void ozone_refresh_sidebars(ozone_handle_t *ozone,
      bool ozone_collapse_sidebar, unsigned video_height)
{
   uintptr_t collapsed_tag              = (uintptr_t)&ozone->sidebar_collapsed;
   uintptr_t offset_tag                 = (uintptr_t)&ozone->sidebar_offset;
   uintptr_t thumbnail_tag              = (uintptr_t)&ozone->show_thumbnail_bar;
   uintptr_t scroll_tag                 = (uintptr_t)ozone;
   bool is_playlist                     = ozone_is_playlist(ozone, false);
   bool collapse                        = false;

   /* Kill any existing animations */
   gfx_animation_kill_by_tag(&collapsed_tag);
   gfx_animation_kill_by_tag(&offset_tag);
   gfx_animation_kill_by_tag(&thumbnail_tag);
   if (ozone->depth == 1)
      gfx_animation_kill_by_tag(&scroll_tag);

   /* Treat Explore lists as playlists */
   if (ozone_get_horizontal_selection_type(ozone) == MENU_EXPLORE_TAB)
      is_playlist = true;

   /* To collapse or not to collapse */
   collapse = ozone_want_collapse(ozone, ozone_collapse_sidebar, is_playlist);

   /* Set sidebar width */
   if (collapse)
   {
      ozone->animations.sidebar_text_alpha = 0.0f;
      ozone->dimensions_sidebar_width      = ozone->dimensions.sidebar_width_collapsed;
      ozone->sidebar_collapsed             = true;
   }
   else
   {
      ozone->animations.sidebar_text_alpha = 1.0f;
      ozone->dimensions_sidebar_width      = ozone->dimensions.sidebar_width_normal;
      ozone->sidebar_collapsed             = false;
   }

   /* Set sidebar offset */
   if (ozone->depth == 1)
   {
      ozone->sidebar_offset = 0.0f;
      ozone->flags         |= OZONE_FLAG_DRAW_SIDEBAR;
   }
   else if (ozone->depth > 1)
   {
      ozone->sidebar_offset = -ozone->dimensions_sidebar_width;
      ozone->flags         &= ~OZONE_FLAG_DRAW_SIDEBAR;
   }

   /* Set thumbnail bar position */
   if (     (ozone->player.active && !ozone->hide_thumbnail_bar)
         || ((!ozone->hide_thumbnail_bar || ozone->media.settings_open)
         && ( !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         && (ozone_uses_cover_details(ozone) ? ozone->cover_details_open
               : (!(ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)
                     || (ozone->flags & OZONE_FLAG_IS_STATE_SLOT))))
      )
   {
      ozone->animations.thumbnail_bar_position = ozone->dimensions.thumbnail_bar_width;
      ozone->show_thumbnail_bar                = true;

      /* Want thumbnails to load instantly when thumbnail
       * sidebar first opens */
      ozone->thumbnails.stream_delay = 0.0f;
      gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
   }
   else
   {
      ozone->animations.thumbnail_bar_position = 0.0f;
      ozone->show_thumbnail_bar                = false;
   }
   ozone->flags &= ~OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR;

   /* If sidebar is on-screen, update scroll position */
   if (ozone->depth == 1)
   {
      ozone->animations.cursor_alpha     = 1.0f;
      ozone->cursor_fade_started         = false;
      ozone->animations.scroll_y_sidebar = ozone_sidebar_get_scroll_y(ozone, video_height);
   }

   if (ozone->horizontal_list.size)
      ozone_sidebar_entries_build_scroll_indices(ozone);
}

static size_t ozone_list_get_size(void *data, enum menu_list_type type)
{
   ozone_handle_t *ozone = (ozone_handle_t*) data;

   if (ozone)
   {
      switch (type)
      {
         case MENU_LIST_PLAIN:
            {
               struct menu_state   *menu_st   = menu_state_get_ptr();
               menu_list_t *menu_list         = menu_st->entries.list;
               if (menu_list)
                  return MENU_LIST_GET_STACK_SIZE(menu_list, 0);
            }
            break;
         case MENU_LIST_HORIZONTAL:
            return ozone->horizontal_list.size;
         case MENU_LIST_TABS:
            return ozone->system_tab_end;
      }
   }

   return 0;
}

static void ozone_init_horizontal_list(ozone_handle_t *ozone, settings_t *settings)
{
   menu_rows_t *list = &ozone->horizontal_list;
   bool truncate     = settings->bools.ozone_truncate_playlist_name;
   size_t i;

   menu_displaylist_horizontal_playlists(list, settings, NULL, NULL);
   for (i = 0; i < list->size; i++)
      menu_displaylist_set_playlist_name(list, i, truncate, true);

   if (truncate && settings->bools.ozone_sort_after_truncate_playlist_name
         && list->size)
      menu_rows_sort_on_alt(list);
}

static void ozone_context_destroy_horizontal_list(ozone_handle_t *ozone)
{
   unsigned i;
   size_t list_size = ozone_list_get_size(ozone, MENU_LIST_HORIZONTAL);

   for (i = 0; i < list_size; i++)
   {
      const char *path   = NULL;
      ozone_node_t *node = (ozone_node_t*)ozone->horizontal_list.list[i].userdata;

      if (!node)
         continue;

      if (!(path = ozone->horizontal_list.list[i].path))
         continue;

      if (string_is_equal_noncase(path_get_extension(path), "lpl"))
      {
         if (!(node->attr & OZONE_NODE_SHARED_ICON_BIT))
            gfx_surface_free(node->icon);
         if (!(node->attr & OZONE_NODE_SHARED_CONTENT_BIT))
            gfx_surface_free(node->content_icon);
         node->icon         = NULL;
         node->content_icon = NULL;
         node->attr &= ~(OZONE_NODE_SHARED_ICON_BIT | OZONE_NODE_SHARED_CONTENT_BIT);
      }
   }
}

static ozone_node_t *ozone_alloc_node(void)
{
   ozone_node_t *node;
   if (!ozone_node_pool_ready)
   {
      mempool_init(&ozone_node_pool, sizeof(ozone_node_t), 256);
      ozone_node_pool_ready = true;
   }
   ozone_node_pool_release = false;
   /* Pool blocks keep their previous contents: every field is set
    * below, as it was after malloc() */
   node = (ozone_node_t*)mempool_alloc(&ozone_node_pool);
   if (!node)
      return NULL;
   node->cover          = NULL;
   node->position_y     = 0;
   node->console_name   = NULL;
   node->icon           = NULL;
   node->content_icon   = NULL;
   node->fullpath       = NULL;
   /* Height, sublabel line count and wrap flag all live in attr;
    * zero the whole word so no field reads indeterminate bits. */
   node->attr           = 0;
   return node;
}

static void ozone_context_reset_horizontal_list(ozone_handle_t *ozone,
      uint32_t **scratch)
{
   unsigned i;
   bool custom = config_get_ptr()->bools.ozone_custom_icons;
   bool supports_rgba = gfx_surface_wants_rgba();
   bool default_icon_submitted = false;
   bool default_content_submitted = false;
   size_t list_size = ozone_list_get_size(ozone, MENU_LIST_HORIZONTAL);

   menu_playlist_index_begin(&ozone->playlist_node_index, list_size);

   for (i = 0; i < list_size; i++)
   {
      const char *path         = NULL;
      ozone_node_t *node       = (ozone_node_t*)ozone->horizontal_list.list[i].userdata;

      if (!node)
      {
         if (!(node = ozone_alloc_node()))
            continue;
         /* The horizontal list owns the node and its artwork. */
         ozone->horizontal_list.userdata_free    = ozone_free_node_cb;
         ozone->horizontal_list.list[i].userdata = node;
      }

      if (!(path = ozone->horizontal_list.list[i].path))
         continue;

      if (string_is_equal_noncase(path_get_extension(path), "lpl"))
      {
         size_t syslen;
         unsigned shape;
         char sysname[NAME_MAX_LENGTH];
         char texturepath[PATH_MAX_LENGTH];

         /* Add current node to playlist database name map */
         menu_playlist_index_add(&ozone->playlist_node_index, &ozone->horizontal_list, i);

         /* Context rebuild may already have retired borrowed surfaces.
          * Drop the aliases before creating or replacing node artwork. */
         if (node->attr & OZONE_NODE_SHARED_ICON_BIT)
            node->icon = NULL;
         if (node->attr & OZONE_NODE_SHARED_CONTENT_BIT)
            node->content_icon = NULL;
         node->attr &= ~(OZONE_NODE_SHARED_ICON_BIT | OZONE_NODE_SHARED_CONTENT_BIT);

         syslen = fill_pathname(sysname, path_basename(path), "", sizeof(sysname));
         shape = custom ? OZONE_SHAPE_LAST : ozone_system_shape(sysname);
         if (!ozone_bind_system_icon(ozone, node, shape, supports_rgba, scratch,
                  ozone->horizontal_list.size))
         {
            size_t len = fill_pathname_join_special(texturepath, ozone->icons_path,
                  sysname, sizeof(texturepath));
            strlcpy_lit(texturepath + len, ".png", sizeof(texturepath) - len);
            if (!path_is_valid(texturepath))
            {
               gfx_surface_free(node->icon);
               node->icon = NULL;
               if (!default_icon_submitted)
               {
                  fill_pathname_join_special(
                        texturepath, ozone->icons_path, "default.png",
                        sizeof(texturepath));
                  gfx_surface_submit_file_now(gfx_surface_still(&ozone->playlist_default_icon,
                        gfx_display_texture_filter()), texturepath, supports_rgba);
                  default_icon_submitted = true;
               }
               node->icon = ozone->playlist_default_icon;
               node->attr |= OZONE_NODE_SHARED_ICON_BIT;
            }
            else
               gfx_surface_submit_file_now(gfx_surface_still(&node->icon,
                     gfx_display_texture_filter()), texturepath, supports_rgba);
         }

         strlcpy_lit(sysname + syslen, "-content.png", sizeof(sysname) - syslen);
         fill_pathname_join_special(
               texturepath, ozone->icons_path, sysname,
               sizeof(texturepath));

         if (!path_is_valid(texturepath))
         {
            gfx_surface_free(node->content_icon);
            node->content_icon = NULL;
            if (!default_content_submitted)
            {
               fill_pathname_join_delim(texturepath, ozone->icons_path_default,
                     "content.png", '-', sizeof(texturepath));
               gfx_surface_submit_file_now(gfx_surface_still(&ozone->playlist_default_content_icon,
                     gfx_display_texture_filter()), texturepath, supports_rgba);
               default_content_submitted = true;
            }
            node->content_icon = ozone->playlist_default_content_icon;
            node->attr |= OZONE_NODE_SHARED_CONTENT_BIT;
         }
         else
            gfx_surface_submit_file_now(gfx_surface_still(&node->content_icon,
                  gfx_display_texture_filter()), texturepath, supports_rgba);

         /* The list owns these strings until after its nodes are freed.
          * Context resets retain the list, so no additional copy is needed. */
         if (node->console_name && !(node->attr & OZONE_NODE_BORROWED_NAME_BIT))
            free(node->console_name);
         node->console_name = ozone->horizontal_list.list[i].alt
               ? ozone->horizontal_list.list[i].alt
               : ozone->horizontal_list.list[i].path;
         node->attr |= OZONE_NODE_BORROWED_NAME_BIT;
      }
      else if (string_is_equal_noncase(path_get_extension(
                  ozone->horizontal_list.list[i].label), "lvw"))
      {
         const char *view_file = path_basename_nocompression(
               ozone->horizontal_list.list[i].label);
         size_t view_len = strlen(view_file) - STRLEN_CONST(".lvw");
         /* Free any previously-set console_name before
          * overwriting; matches the .lpl branch above.
          * ozone_context_reset_horizontal_list is called on
          * every theme change / refresh, so without this free
          * the console_name from the previous reset leaks. */
         if (node->console_name && !(node->attr & OZONE_NODE_BORROWED_NAME_BIT))
            free(node->console_name);
         node->attr &= ~OZONE_NODE_BORROWED_NAME_BIT;
         node->console_name = strldup(view_file, view_len + 1);
      }
   }
}

static void ozone_refresh_horizontal_list(ozone_handle_t *ozone,
      settings_t *settings)
{
   uint32_t *scratch = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();

   ozone_context_destroy_horizontal_list(ozone);
   /* Invalidate row indices before replacing the horizontal list. */
   ozone->playlist_node_index.count = 0;
   ozone_free_list_nodes(&ozone->horizontal_list, false);
   menu_rows_deinitialize(&ozone->horizontal_list);

   menu_st->flags                 |=  MENU_ST_FLAG_PREVENT_POPULATE;

   ozone->horizontal_list.list     = NULL;
   ozone->horizontal_list.capacity = 0;
   ozone->horizontal_list.size     = 0;
   ozone_init_horizontal_list(ozone, settings);

   ozone_context_reset_horizontal_list(ozone, &scratch);
   free(scratch);
}

static void ozone_refresh_system_tabs_list(ozone_handle_t * ozone)
{
   settings_t *settings = config_get_ptr();

   ozone->system_tab_end              = 0;
   ozone->tabs[ozone->system_tab_end] = OZONE_SYSTEM_TAB_MAIN;

   if (      settings->bools.menu_content_show_settings
         && !settings->bools.kiosk_mode_enable)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_SETTINGS;

   if (settings->bools.menu_content_show_favorites_first)
   {
      if (settings->bools.menu_content_show_favorites)
         ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_FAVORITES;
      if (settings->bools.menu_content_show_history && settings->bools.history_list_enable)
         ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_HISTORY;
   }
   else
   {
      if (settings->bools.menu_content_show_history && settings->bools.history_list_enable)
         ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_HISTORY;
      if (settings->bools.menu_content_show_favorites)
         ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_FAVORITES;
   }

#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   if (settings->bools.menu_content_show_images && settings->bools.history_list_enable)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_IMAGES;
#endif

   if (settings->bools.menu_content_show_music && settings->bools.history_list_enable)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_MUSIC;

#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
   if (settings->bools.menu_content_show_video && settings->bools.history_list_enable)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_VIDEO;
#endif

#ifdef HAVE_NETWORKING
   if (settings->uints.menu_content_show_netplay == MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_NETPLAY;
#endif

   if (      settings->uints.menu_content_show_add_entry == MENU_ADD_CONTENT_ENTRY_DISPLAY_PLAYLISTS_TAB
         && !settings->bools.kiosk_mode_enable)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_ADD;

#if defined(HAVE_DYNAMIC)
   if (settings->uints.menu_content_show_contentless_cores !=
         MENU_CONTENTLESS_CORES_DISPLAY_NONE)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_CONTENTLESS_CORES;
#endif

#if defined(HAVE_LIBRETRODB)
   if (settings->bools.menu_content_show_explore)
      ozone->tabs[++ozone->system_tab_end] = OZONE_SYSTEM_TAB_EXPLORE;
#endif
}

static int ozone_get_entries_padding_old_list(ozone_handle_t* ozone)
{
   if (ozone->depth == 2) /* false = left to right */
      if (!(ozone->flags & OZONE_FLAG_FADE_DIRECTION))
         return ozone->dimensions.entry_padding_horizontal_half;
   return ozone->dimensions.entry_padding_horizontal_full;
}

static int ozone_get_entries_padding(ozone_handle_t* ozone)
{
   if ((ozone->depth == 1 && ozone->show_sidebar) || ozone->home.panes.width)
      return ozone->dimensions.entry_padding_horizontal_half;
   return ozone->dimensions.entry_padding_horizontal_full;
}

static void ozone_draw_checkmark(ozone_handle_t *ozone, gfx_display_t *p_disp,
      void *userdata, unsigned video_dims, unsigned x, unsigned y,
      math_matrix_4x4 *mymat)
{
   float scale_factor = ozone->last_scale_factor;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   uintptr_t check_texture = ozone->theme->name
         ? GFX_SURFACE_HANDLE(ozone->theme->textures[OZONE_THEME_TEXTURE_CHECK])
         : 0;
   float *col = ozone->theme_dynamic.entries_checkmark;
   bool own_blend = !p_disp->blend_on;
   if (!check_texture)
      check_texture = GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK]);
   if (own_blend)
      gfx_display_blend_begin(dispctx, userdata);
   ozone_draw_icon(
         p_disp,
         userdata,
         video_dims,
         30 * scale_factor,
         30 * scale_factor,
         check_texture,
         x - 20 * scale_factor,
         y - 22 * scale_factor,
         0.0f,
         1.0f,
         col,
         mymat);
   if (own_blend)
      gfx_display_blend_end(dispctx, userdata);
}

typedef struct ozone_value_labels
{
   const char *disabled, *off, *enabled, *on, *more;
} ozone_value_labels_t;

/* Quick Menu links may be appended directly without a settings descriptor. */
static bool ozone_is_quick_menu_link(enum msg_hash_enums id)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_SAVESTATE_LIST:
      case MENU_ENUM_LABEL_CORE_OPTIONS:
      case MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_DISK_OPTIONS:
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
#endif
      case MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS:
      case MENU_ENUM_LABEL_LATENCY_SETTINGS:
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_SETTINGS:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS:
      case MENU_ENUM_LABEL_ACHIEVEMENT_LIST:
      case MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS:
      case MENU_ENUM_LABEL_SHADER_OPTIONS:
      case MENU_ENUM_LABEL_INFORMATION:
      case MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT:
         return true;
      default:
         return false;
   }
}

OZONE_NOINLINE static void ozone_draw_entry_value(
      ozone_value_labels_t *labels,
      ozone_handle_t *ozone,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      const char *value,
      unsigned x, unsigned y,
      uint32_t alpha_uint32,
      bool focused,
      const struct menu_row_view *entry,
      math_matrix_4x4 *mymat)
{
   bool switch_is_on                 = true;
   bool do_draw_text                 = false;
   uint32_t value_color              = ozone->theme->text_selected_rgba;
   if (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
      value_color = menu_value_changed_tint(&ozone->changed_tint,
            value_color, ozone->changed_setting_color);

   /* Check icon */
   if (entry->flags & MENU_ENTRY_FLAG_CHECKED)
   {
      ozone_draw_checkmark(ozone, p_disp, userdata, video_dims, x, y, mymat);
      return;
   }
   if (entry->bind_key)
   {
      unsigned h = ozone->fonts.entries_label.line_height;
      unsigned w = menu_bind_key_width(entry->bind_key) * h / 10;
      menu_bind_key_draw(p_disp, userdata, video_dims, entry->bind_key,
            (float)x - w, (float)(int)y - ozone->fonts.entries_label.line_centre_offset,
            h, COLOR_TEXT_ALPHA(value_color, alpha_uint32));
      x -= MIN(x, w + ozone->dimensions.entry_icon_padding);
   }
   if ((!value || !*value) && *entry->value)
      return;

   /* Borrow the catalog strings for this draw pass. */
   if (!labels->disabled)
   {
      labels->disabled = msg_hash_to_str(MENU_ENUM_LABEL_DISABLED);
      labels->off = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
      labels->enabled = msg_hash_to_str(MENU_ENUM_LABEL_ENABLED);
      labels->on = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON);
      labels->more = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE);
   }

   if (!*entry->value || string_is_equal(entry->value, labels->more))
   {
      if (ozone_is_quick_menu_link(entry->enum_idx)
            || (*entry->value && menu_entry_is_settings_link(entry)))
      {
         float scale = ozone->font_unicode ? 1.6f : 1.0f;
         gfx_display_draw_text(ozone->fonts.entries_label.font,
               ozone->font_unicode ? "\xe2\x80\xba" : ">", x,
               (int)y + ozone->fonts.entries_label.line_centre_offset * (scale - 1.0f),
               video_dims, focused ? COLOR_TEXT_ALPHA(value_color, alpha_uint32)
                     : COLOR_TEXT_ALPHA(ozone->theme->text_rgba, alpha_uint32 * 2 / 3),
               TEXT_ALIGN_RIGHT, scale, false, 1.0f, false);
      }
      return;
   }

   /* Text value */
   if (     string_is_equal(value, labels->disabled)
         || string_is_equal(value, labels->off))
      switch_is_on = false;
   else if (string_is_equal(value, labels->enabled)
         || string_is_equal(value, labels->on)) { }
   else
   {
      if (*entry->value)
      {
         if (string_starts_with_size(entry->value, "(", STRLEN_CONST("("))
               && string_ends_with  (entry->value, ")"))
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
               return;
         }
      }

      do_draw_text = true;
   }

   if (do_draw_text)
   {
      gfx_display_draw_text(
            ozone->fonts.entries_label.font,
            value,
            x,
            y,
            video_dims,
            (!strcmp(value, "null"))
                  ? COLOR_TEXT_ALPHA(value_color, alpha_uint32 >> 1)
                  : COLOR_TEXT_ALPHA(value_color, alpha_uint32),
            TEXT_ALIGN_RIGHT,
            1.0f,
            false,
            1.0f,
            false);
   }
   else
      gfx_display_draw_text(
            ozone->fonts.entries_label.font,
            (switch_is_on
                  ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)
                  : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)),
            x,
            y,
            video_dims,
            switch_is_on ? COLOR_TEXT_ALPHA(value_color, alpha_uint32)
                  : COLOR_TEXT_ALPHA((entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS
                        ? value_color : ozone->theme->text_rgba), alpha_uint32 * 9 / 16),
            TEXT_ALIGN_RIGHT,
            1.0f,
            false,
            1.0f,
            false);
}

static void ozone_draw_no_thumbnail_available(
      ozone_handle_t *ozone,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      unsigned x_position,
      unsigned y_position,
      unsigned view_width,
      unsigned view_height,
      const char *message,
      math_matrix_4x4 *mymat)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   unsigned icon_size                = (unsigned)(ozone->dimensions.sidebar_entry_icon_size * 2.0f);
   float                        *col = ozone->theme_dynamic.entries_icon;

   ozone->flags                     |= OZONE_FLAG_NO_THUMBNAIL_AVAILABLE;

   if (message)
      icon_size *= 2;

   if (dispctx)
   {
      gfx_display_set_alpha(col, 0.20f);

      gfx_display_blend_begin(dispctx, userdata);
      if (dispctx->draw)
         ozone_draw_icon(
               p_disp,
               userdata,
               video_dims,
               icon_size,
               icon_size,
               GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE]),
               x_position + ((view_width - icon_size) / 2),
               video_height - y_position - icon_size - ((view_height - icon_size) / 2),
               0.0f,
               1.0f,
               col,
               mymat);
      gfx_display_blend_end(dispctx, userdata);
   }

   if (!message)
      return;

   gfx_display_draw_text(
         ozone->fonts.footer.font,
         message,
         x_position + (view_width / 2),
         video_height - y_position - ((view_height - icon_size) / 2),
         video_dims,
         ozone->theme->text_rgba,
         TEXT_ALIGN_CENTER,
         1.0f,
         false,
         1.0f,
         true);
}

static void ozone_content_metadata_line(
      unsigned video_dims,
      ozone_handle_t *ozone,
      unsigned *y,
      unsigned column_x,
      const char *text,
      uint32_t color,
      uint8_t lines_count)
{
   char visible_text[NAME_MAX_LENGTH];
   int bottom = (int)VIDEO_SCALE_H(video_dims) - ozone->dimensions.footer_height;
   unsigned line_height = ozone->fonts.footer.line_height;
   unsigned available;
   if (!text || !*text || !lines_count || !line_height
         || bottom <= 0 || *y >= (unsigned)bottom)
      return;
   available = ((unsigned)bottom - *y) / line_height;
   if (!available)
      return;
   if (lines_count > available)
   {
      unsigned i;
      const char *line_end = NULL;
      const char *line = text;
      lines_count = available;
      for (i = 0; i < available; i++)
      {
         line_end = strchr(line, '\n');
         if (!line_end)
            break;
         line = line_end + 1;
      }
      /* The text API needs a terminator; keep cached strings untouched. */
      if (line_end)
      {
         size_t len = line_end - text;
         utf8cpy(visible_text, MIN(sizeof(visible_text), len + 1), text, len);
         text = visible_text;
      }
   }

   gfx_display_draw_text(
         ozone->fonts.footer.font,
         text,
         column_x,
         *y + ozone->fonts.footer.line_ascender,
         video_dims,
         color,
         TEXT_ALIGN_LEFT,
         1.0f,
         false,
         1.0f,
         true);

   *y += line_height * (lines_count - 1) + (unsigned)(line_height * 1.5f);
}


/* Compute new scroll position
 * If the center of the currently selected entry is not in the middle
 * And if we can scroll so that it's in the middle
 * Then scroll
 */
static void ozone_update_scroll(ozone_handle_t *ozone,
      bool allow_animation, ozone_node_t *node)
{
   unsigned video_info_height = VIDEO_SCALE_H(ozone->last_dims);
   gfx_animation_ctx_entry_t entry;
   float new_scroll = 0, entries_middle;
   float bottom_boundary, current_selection_middle_onscreen;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_input_t *menu_input   = &menu_st->input_state;
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   uintptr_t tag              = (uintptr_t)selection_buf;

   allow_animation = allow_animation && !ozone->reduce_motion;

   if (!node)
      return;

   current_selection_middle_onscreen    = ozone->dimensions.header_height
         + ozone->dimensions.entry_padding_vertical
         + ozone->animations.scroll_y
         + node->position_y
         + OZONE_NODE_HEIGHT(node) / 2;

   bottom_boundary                      = video_info_height
         - ozone->dimensions.header_height
         - ozone->dimensions.spacer_1px
         - ozone->dimensions.footer_height;
   entries_middle                       = video_info_height / 2;

   new_scroll = ozone->animations.scroll_y - (current_selection_middle_onscreen - entries_middle);

   if (new_scroll + ozone->entries_height < bottom_boundary)
      new_scroll = bottom_boundary - ozone->entries_height - ozone->dimensions.entry_padding_vertical * 2;

   if (new_scroll > 0)
      new_scroll = 0;

   /* Kill any existing scroll animation */
   gfx_animation_kill_by_tag(&tag);

   /* ozone->animations.scroll_y will be modified
    * > Set scroll acceleration to zero to minimise
    *   potential conflicts */
   menu_input->pointer.y_accel    = 0.0f;

   if (allow_animation)
   {
      /* Cursor animation */
      ozone->animations.cursor_alpha = 0.0f;
      ozone->cursor_fade_started     = true;

      entry.cb             = NULL;
      entry.duration       = ANIMATION_CURSOR_DURATION;
      entry.easing_enum    = OZONE_EASING_ALPHA;
      entry.subject        = &ozone->animations.cursor_alpha;
      entry.tag            = tag;
      entry.target_value   = 1.0f;
      entry.userdata       = NULL;

      gfx_animation_push(&entry);

      /* Scroll animation */
      entry.cb             = NULL;
      entry.duration       = ANIMATION_CURSOR_DURATION;
      entry.easing_enum    = OZONE_EASING_ALPHA;
      entry.subject        = &ozone->animations.scroll_y;
      entry.tag            = tag;
      entry.target_value   = new_scroll;
      entry.userdata       = NULL;

      gfx_animation_push(&entry);
   }
   else
   {
      ozone->selection_old       = ozone->selection;
      ozone->animations.scroll_y = new_scroll;
      if (ozone->reduce_motion)
      {
         ozone->animations.cursor_alpha = 1.0f;
         ozone->cursor_fade_started = false;
      }
   }
}

static int ozone_get_sublabel_max_width(ozone_handle_t *ozone,
      unsigned video_info_width, unsigned entry_padding, int *indent)
{
   int gutter = ozone->dimensions.entry_icon_size + ozone->dimensions.entry_icon_padding;
   int sublabel_max_width = video_info_width - ozone->stick_column_width
         - (entry_padding * 2)
         - (ozone->dimensions.entry_icon_padding * 2);

   if (ozone->depth == 1)
      sublabel_max_width -= (int)ozone->dimensions_sidebar_width;
   else
      sublabel_max_width -= ozone->home.panes.width;
   if (ozone->show_thumbnail_bar)
      sublabel_max_width -= ozone->dimensions.thumbnail_bar_width;

   /* Only reserve the icon gutter if it costs at most 10% of the line.
    * Measurement and drawing must wrap at the same column. */
   if (gutter <= sublabel_max_width / 10)
      sublabel_max_width -= gutter;
   else
      gutter = 0;
   if (indent)
      *indent = gutter;
   return sublabel_max_width;
}

/* Dual-context: ozone_render() (main) and ozone_frame() both land
 * here; every setting it or its callee needs arrives as an argument
 * from the caller's own context. */
static void ozone_compute_entries_position(ozone_handle_t *ozone,
      bool savestate_thumbnail_enable,
      bool menu_show_sublabels,
      bool menu_show_sublabels_current_selection_only,
      bool content_runtime_log, bool content_runtime_log_aggregate,
      bool scroll_content_metadata, bool show_entry_idx,
      size_t entries_end)
{
   size_t i;
   /* Compute entries height and adjust scrolling if needed */
   size_t anchor_idx             = 0;
   float anchor_offset           = 0.0f;
   unsigned video_info_width     = VIDEO_SCALE_W(ozone->last_dims);
   struct menu_state *menu_st    = menu_state_get_ptr();
   menu_list_t *menu_list        = menu_st->entries.list;
   menu_rows_t *selection_buf    = NULL;
   int entry_padding             = ozone_get_entries_padding(ozone);
   int sublabel_max_width        = 0;
   bool menu_current_sel_only    = menu_show_sublabels_current_selection_only;
   bool cursor_in_sidebar        = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR);
   bool cursor_in_sidebar_old    = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD) ? true : false;
   bool draw_old_list            = (ozone->flags & OZONE_FLAG_DRAW_OLD_LIST);
   bool sidebar_at_target        = (ozone->sidebar_offset == (ozone->depth > 1 ? -ozone->dimensions_sidebar_width : 0.0f));
   bool selection_changed        = (ozone->selection != menu_st->selection_ptr);
   bool animate_scroll           = (!ozone->reduce_motion
         && menu_show_sublabels && menu_current_sel_only
         && !cursor_in_sidebar && !draw_old_list && sidebar_at_target
         && ozone->cursor_fade_started);
   selection_buf                 = MENU_LIST_GET_SELECTION(menu_list, 0);
   ozone->cover_list = ozone->cover_list_enabled
         && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         && ozone->depth == 1 && selection_buf->size
         && selection_buf->list[0].type == FILE_TYPE_RPL_ENTRY;

   if (ozone->show_thumbnail_bar != ozone_thumbnail_bar_wanted(ozone))
   {
      if (!(   (ozone->flags & OZONE_FLAG_PENDING_HIDE_THUMBNAIL_BAR)
            && (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)))
         ozone_entries_update_thumbnail_bar(ozone, savestate_thumbnail_enable,
               false, false);
   }

   if (ozone->show_thumbnail_bar)
      ozone_update_content_metadata(ozone,
            content_runtime_log, content_runtime_log_aggregate,
            scroll_content_metadata, show_entry_idx);

   if (ozone->cover_list)
   {
      ozone->flags &= ~OZONE_FLAG_EMPTY_PLAYLIST;
      ozone->cover_row_height = VIDEO_PX(160 * ozone->last_scale_factor);
      if (ozone->cover_row_height < (unsigned)ozone->dimensions.entry_height)
         ozone->cover_row_height = ozone->dimensions.entry_height;
      if (ozone->cover_sublabels)
      {
         unsigned text_height = ozone->fonts.entries_label.line_height
               + ozone->fonts.entries_sublabel.line_height * 2
               + ozone->dimensions.entry_icon_padding * 3
               + ozone->dimensions.entry_spacing;
         if (ozone->cover_row_height < text_height)
            ozone->cover_row_height = text_height;
      }
   }

   ozone->entry_search_size = (unsigned)selection_buf->size;
   if (!selection_buf->size)
      return;

   if (menu_show_sublabels)
      sublabel_max_width         = ozone_get_sublabel_max_width(ozone, video_info_width, entry_padding, NULL);

   /* Note which entry sits at the top of the view, and how far it
    * is clipped, while the layout that produced it is still
    * standing. Heights change across the recompute below - the
    * thumbnail bar coming and going rewraps every sublabel - so a
    * raw scroll_y would land somewhere else. */
   if (ozone->preserve_scroll_on_compute)
   {
      float view_top = -ozone->animations.scroll_y;

      for (i = 0; (i < entries_end) && (i < selection_buf->size); i++)
      {
         ozone_node_t *node = (ozone_node_t*)selection_buf->list[i].userdata;

         if (!node)
            continue;

         if ((float)(node->position_y + OZONE_NODE_HEIGHT(node)) > view_top)
         {
            anchor_idx    = i;
            anchor_offset = view_top - (float)node->position_y;
            break;
         }
      }
   }

   ozone->entries_height         = 0;

   for (i = 0; i < entries_end; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            selection_buf->list[i].actiondata;
      ozone_node_t *node       = NULL;
      bool entry_selected      = (menu_st->selection_ptr == i);

      /* Keep the search in the range where float positions retain whole pixels. */
      if (ozone->entries_height >= (1u << 24))
         ozone->entry_search_size = 0;

      /* Cache node first - if missing, skip without expensive menu_entry_get */
      if (!(node = (ozone_node_t*)selection_buf->list[i].userdata))
      {
         ozone->entry_search_size = 0;
         continue;
      }

      OZONE_NODE_SET_HEIGHT(node, ozone->dimensions.entry_height);
      OZONE_NODE_SET_WRAP(node, false);
      OZONE_NODE_SET_SUBLABEL_LINES(node, 0);
      if (ozone->cover_list)
      {
         OZONE_NODE_SET_HEIGHT(node, ozone->cover_row_height);
         node->position_y = ozone->entries_height;
         ozone->entries_height += ozone->cover_row_height;
         continue;
      }

      if ((ozone->flags & OZONE_FLAG_IS_PLAYLIST) && entries_end == 1
            && selection_buf->list[i].type != FILE_TYPE_RPL_ENTRY)
         ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST;
      else
         ozone->flags &= ~OZONE_FLAG_EMPTY_PLAYLIST;

      /* Settings search can supply a section without a callback. */
      if (menu_show_sublabels
            && (!menu_current_sel_only || (!cursor_in_sidebar && entry_selected))
            && cbs && (cbs->action_sublabel || cbs->setting))
      {
         /* Layout finishes before entry drawing starts. */
         struct menu_row_view *entry = &ozone->draw_entry.entry;
         MENU_ENTRY_INITIALIZE((*entry));
         entry->sublabel_buffer = ozone->draw_entry.sublabel;
         menu_entry_get(entry, 0, i, selection_buf, true);
         if (*entry->sublabel)
         {
            char *wrapped_sublabel_str = ozone->draw_entry.wrapped_sublabel_str;

            wrapped_sublabel_str[0] = '\0';

            (ozone->word_wrap)(wrapped_sublabel_str,
                  sizeof(ozone->draw_entry.wrapped_sublabel_str),
                  entry->sublabel,
                  strlen(entry->sublabel),
                  sublabel_max_width / ozone->fonts.entries_sublabel.glyph_width,
                  ozone->fonts.entries_sublabel.wideglyph_width,
                  0);

            OZONE_NODE_SET_SUBLABEL_LINES(node,
                  ozone_count_lines(wrapped_sublabel_str));
            OZONE_NODE_ADD_HEIGHT(node,
                  ozone->dimensions.entry_spacing
                  + (ozone->fonts.entries_sublabel.line_height * 2));

            if (OZONE_NODE_SUBLABEL_LINES(node) > 1)
            {
               OZONE_NODE_ADD_HEIGHT(node,
                     (OZONE_NODE_SUBLABEL_LINES(node) - 1)
                     * ozone->fonts.entries_sublabel.line_height);
               OZONE_NODE_SET_WRAP(node, true);
            }
         }
      }

      if (!OZONE_NODE_SUBLABEL_LINES(node) && ozone->classic_editor.base_height
            && ozone->dimensions.entry_spacing > ozone->classic_editor.base_spacing)
         OZONE_NODE_ADD_HEIGHT(node,
               ozone->dimensions.entry_spacing - ozone->classic_editor.base_spacing);
      node->position_y       = ozone->entries_height;
      ozone->entries_height += OZONE_NODE_HEIGHT(node);
   }

   /* Update scrolling */
   ozone->selection          = menu_st->selection_ptr;
   /* selection_ptr can momentarily exceed the entry-list size when the
    * list is rebuilt (e.g. a playlist refresh that shrinks it) before
    * the navigation pointer is re-clamped. Every other indexed access
    * in this file guards with (selection < size); do the same here
    * before reading list[].userdata to avoid an out-of-bounds read
    * (issue #18797). size >= 1 is guaranteed by the early return above. */
   if (ozone->selection >= selection_buf->size)
      ozone->selection       = selection_buf->size - 1;

   if (ozone->preserve_scroll_on_compute)
   {
      ozone_node_t *node = (anchor_idx < selection_buf->size)
            ? (ozone_node_t*)selection_buf->list[anchor_idx].userdata
            : NULL;

      ozone->preserve_scroll_on_compute = false;

      if (node)
      {
         uintptr_t tag         = (uintptr_t)selection_buf;
         /* Same boundary ozone_render clamps drag and wheel to. */
         float bottom_boundary = (float)VIDEO_SCALE_H(ozone->last_dims)
               - ozone->dimensions.header_height
               - ozone->dimensions.spacer_1px
               - ozone->dimensions.footer_height
               - ozone->dimensions.entry_padding_vertical * 2;
         float new_scroll      = -((float)node->position_y + anchor_offset);

         if (new_scroll + ozone->entries_height < bottom_boundary)
            new_scroll = bottom_boundary - ozone->entries_height;

         if (new_scroll > 0.0f)
            new_scroll = 0.0f;

         gfx_animation_kill_by_tag(&tag);
         ozone->animations.scroll_y = new_scroll;
         return;
      }
   }

   if (   !menu_show_sublabels || !menu_current_sel_only || !cursor_in_sidebar
       || selection_changed || cursor_in_sidebar_old)
   {
      ozone_update_scroll(ozone, animate_scroll, (ozone_node_t*)selection_buf->list[ozone->selection].userdata);
      if (   menu_show_sublabels && menu_current_sel_only && !cursor_in_sidebar
          && !cursor_in_sidebar_old && !animate_scroll)
      {
         ozone->animations.cursor_alpha = 1.0f;
         ozone->cursor_fade_started     = false;
      }
   }
}

static unsigned ozone_cover_wrap_sublabel(ozone_handle_t *ozone,
      const char *source, unsigned text_width)
{
   char *wrapped = ozone->draw_entry.wrapped_sublabel_str;
   char *line_end;
   unsigned glyph_width = ozone->fonts.entries_sublabel.glyph_width;
   wrapped[0] = '\0';
   if (!source || !*source || !glyph_width || text_width < glyph_width)
      return 0;
   /* Keep core and system on their own lines; the draw ticker fits each
    * field to its measured width. A single field can use both lines. */
   if (strchr(source, '\n'))
      strlcpy(wrapped, source, sizeof(ozone->draw_entry.wrapped_sublabel_str));
   else
      (ozone->word_wrap)(wrapped, sizeof(ozone->draw_entry.wrapped_sublabel_str),
            source, strlen(source), text_width / glyph_width,
            ozone->fonts.entries_sublabel.wideglyph_width, 0);
   line_end = strchr(wrapped, '\n');
   if (!line_end)
      return 1;
   line_end = strchr(line_end + 1, '\n');
   if (line_end)
   {
      *line_end = '\0';
      strlcat(wrapped, "...", sizeof(ozone->draw_entry.wrapped_sublabel_str));
   }
   return 2;
}

static uint64_t ozone_cover_ticker_index(ozone_cover_t *cover,
      const gfx_animation_t *p_anim, unsigned glyph_width,
      unsigned field_width, bool selected, bool smooth)
{
   uint64_t index;
   uint64_t delay = smooth ? (uint64_t)glyph_width * 2 : 2;
   if (!cover)
      return 0;
   if (!selected)
   {
      cover->ticker_selected = false;
      return 0;
   }
   if (!cover->ticker_selected || cover->ticker_width != field_width
         || cover->ticker_glyph_width != glyph_width)
   {
      cover->ticker_selected = true;
      cover->ticker_width = field_width;
      cover->ticker_glyph_width = glyph_width;
      cover->ticker_start = p_anim->ticker_idx;
      cover->ticker_pixel_start = p_anim->ticker_pixel_idx;
   }
   index = smooth ? p_anim->ticker_pixel_idx - cover->ticker_pixel_start
         : p_anim->ticker_idx - cover->ticker_start;
   /* Hold the beginning for two character steps at the configured speed. */
   return index > delay ? index - delay : 0;
}

static size_t ozone_cover_selection(const ozone_handle_t *ozone, const menu_rows_t *list)
{
   if ((ozone->flags & OZONE_FLAG_CURSOR_MODE)
         && ozone->pointer.type == MENU_POINTER_MOUSE
         && !(ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
         && ozone->pointer_entries_selection < list->size)
      return ozone->pointer_entries_selection;
   return ozone->selection;
}

/* Consume the live playlist caption in the ticker before the next row.
 * Transition snapshots keep their own strings. */
static const char *ozone_cover_title(struct menu_row_view *entry,
      menu_rows_t *list, size_t i, char title[MENU_LABEL_MAX_LENGTH],
      char fallback[NAME_MAX_LENGTH])
{
   const menu_file_list_cbs_t *cbs =
         (const menu_file_list_cbs_t*)list->list[i].actiondata;
   const char *caption;
   MENU_ENTRY_INITIALIZE((*entry));
   entry->rich_label = title;
   entry->path_buffer = fallback;
   if (list->list[i].type == FILE_TYPE_RPL_ENTRY
         && !string_is_empty(list->list[i].path) && !(cbs && cbs->setting))
      caption = menu_entry_get_caption(entry, i, list);
   else
   {
      menu_entry_get(entry, 0, (unsigned)i, list, true);
      caption = entry->path;
   }
   return *entry->rich_label ? entry->rich_label : caption;
}

static OZONE_NOINLINE void ozone_draw_cover_list(ozone_handle_t *ozone,
      const uintptr_t *icons_tex, gfx_display_t *p_disp,
      gfx_animation_t *p_anim, const video_frame_info_t *video_info,
      void *userdata, unsigned video_dims, menu_rows_t *list,
      float alpha, float scroll_y, bool old_list, int x_offset,
      int entry_padding, math_matrix_4x4 *mymat)
{
   size_t i;
   int padding = ozone->dimensions.entry_icon_padding;
   int x = ozone->dimensions_sidebar_width + x_offset + entry_padding;
   int width = (int)VIDEO_SCALE_W(video_dims) - (int)ozone->dimensions_sidebar_width
         - ozone->sidebar_offset - 2 * entry_padding
         - ozone->animations.thumbnail_bar_position;
   int top = ozone->dimensions.header_height
         + ozone->dimensions.entry_padding_vertical + ozone->dimensions.spacer_1px;
   int bottom = VIDEO_SCALE_H(video_dims) - ozone->dimensions.footer_height;
   int box_width = VIDEO_PX(120 * ozone->last_scale_factor);
   size_t selection = old_list ? ozone->selection_old_list : ozone_cover_selection(ozone, list);
   size_t first = old_list ? 0 : ozone->cover_first;
   size_t end = old_list ? ozone->entries_old_size : MIN(ozone->cover_end, list->size);
   bool in_sidebar = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR) != 0;
   bool list_focused = !in_sidebar && !ozone->more_open
         && !menu_input_dialog_get_display_kb() && !video_info->menu.msgbox
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS);
   uint32_t color;

   if (width <= padding * 3 || !ozone->cover_row_height)
      return;
   if (box_width > width / 3)
      box_width = width / 3;
   color = COLOR_TEXT_ALPHA(ozone->theme->text_rgba, (unsigned)(alpha * 255));

   for (i = first; i < end; i++)
   {
      ozone_node_t *node = old_list ? &ozone->entries_old[i].node
            : (ozone_node_t*)list->list[i].userdata;
      struct menu_row_view *entry = &ozone->draw_entry.entry;
      gfx_animation_ctx_ticker_smooth_t ticker;
      const char *label;
      unsigned text_offset = 0;
      int y;
      int height;
      int text_top;
      int text_height;
      int sublabel_lines = 0;
      int text_width = width - box_width - padding * 3;
      int marker_size = VIDEO_PX(30 * ozone->last_scale_factor);
      bool show_current = node && node->cover && node->cover->current_content;
      bool title_visible;
      bool title_selected = list_focused && i == selection;
      char *sublabel = ozone->draw_entry.wrapped_sublabel_str;
      if (!node || (old_list && !ozone->entries_old[i].has_node))
         continue;
      if (show_current)
      {
         if (text_width < marker_size + padding + (int)ozone->fonts.entries_label.glyph_width)
            show_current = false;
         else
            text_width -= marker_size + padding;
      }
      y = top + node->position_y + scroll_y;
      height = OZONE_NODE_HEIGHT(node) - ozone->dimensions.entry_spacing;
      if (node->cover && (!title_selected || y + height < top || y >= bottom))
         node->cover->ticker_selected = false;
      if (y + height < top || y >= bottom)
         continue;
      if (title_selected)
         ozone_draw_cursor(ozone, p_disp, userdata, video_dims,
               x + ozone->dimensions.spacer_3px,
               width - ozone->dimensions.spacer_5px, height, y,
               alpha, mymat);
      if (node->cover && node->cover->image.status == GFX_THUMBNAIL_STATUS_AVAILABLE)
         gfx_thumbnail_draw(userdata, video_dims, &node->cover->image,
               x + padding, y + padding,
               VIDEO_SCALE_PACK(box_width, height - padding * 2),
               GFX_THUMBNAIL_ALIGN_CENTRE, alpha, 1.0f, NULL);
      else
      {
         gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
         int icon_size = box_width < height - padding * 2
               ? box_width : height - padding * 2;
         float background[16];
         memcpy(background, ozone->sidebar_background, sizeof(background));
         gfx_display_set_alpha(background, background[3] * alpha);
         gfx_display_set_alpha(ozone->theme_dynamic.entries_icon, alpha);
         gfx_display_draw_quad(p_disp, userdata, video_dims,
               x + padding, y + padding,
               VIDEO_SCALE_PACK(box_width, height - padding * 2),
               video_dims, background, NULL);
         if (dispctx && dispctx->draw)
         {
            gfx_display_blend_begin(dispctx, userdata);
            ozone_draw_icon(p_disp, userdata, video_dims,
                  icon_size, icon_size,
                  icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE],
                  x + padding + (box_width - icon_size) / 2,
                  y + (height - icon_size) / 2, 0.0f, 1.0f,
                  ozone->theme_dynamic.entries_icon, mymat);
            gfx_display_blend_end(dispctx, userdata);
         }
         if (!icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE]
               && y + height / 2 - ozone->fonts.title.line_height / 2 >= top
               && y + height / 2 + ozone->fonts.title.line_height / 2 <= bottom)
            gfx_display_draw_text(ozone->fonts.title.font, "?",
                  x + padding + box_width / 2,
                  y + height / 2 + ozone->fonts.title.line_centre_offset,
                  video_dims, color, TEXT_ALIGN_CENTER,
                  1.0f, false, 1.0f, false);
      }
      if (node->cover && *node->cover->sublabel
            && (video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS)
            && (!(video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY)
                  || (!in_sidebar && i == selection))
            && ozone->fonts.entries_sublabel.glyph_width > 0
            && text_width >= (int)ozone->fonts.entries_sublabel.glyph_width)
      {
         sublabel_lines = ozone_cover_wrap_sublabel(ozone,
               node->cover->sublabel, text_width);
      }
      text_height = ozone->fonts.entries_label.line_height;
      if (sublabel_lines)
         text_height += padding
               + sublabel_lines * ozone->fonts.entries_sublabel.line_height;
      text_top = y + (height - text_height) / 2;
      title_visible = text_top >= top
            && text_top + ozone->fonts.entries_label.line_height <= bottom;
      /* Font batches outlive the scissor. Keep each complete line inside
       * the viewport without hiding other lines that still fit. */
      show_current = show_current && y + (height - marker_size) / 2 >= top
            && y + (height + marker_size) / 2 <= bottom;
      if (show_current)
      {
         gfx_display_set_alpha(ozone->theme_dynamic.entries_checkmark, alpha);
         ozone_draw_checkmark(ozone, p_disp, userdata, video_dims,
               (unsigned)(x + width - padding - 10 * ozone->last_scale_factor),
               (unsigned)(y + height / 2 + 7 * ozone->last_scale_factor), mymat);
      }
      /* Cover rows use the ordinary entry label buffer for scrolling
       * text. Each line is drawn before the next ticker reuses it. */
      ticker.font_scale = 1.0f;
      ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
      ticker.spacer = NULL;
      ticker.x_offset = &text_offset;
      ticker.dst_str_width = NULL;
      ticker.field_width = text_width;
      ticker.dst_str = ozone->draw_entry.rich_label;
      ticker.dst_str_len = sizeof(ozone->draw_entry.rich_label);
      if (!title_visible)
      {
         if (node->cover)
            node->cover->ticker_selected = false;
      }
      else
      {
         bool smooth = (video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) != 0;
         ticker.font = ozone->fonts.entries_label.font;
         ticker.idx = ozone_cover_ticker_index(node->cover, p_anim,
               ozone->fonts.entries_label.glyph_width, text_width,
               title_selected, smooth);
         /* Keep character-paced steps while fitting proportional glyphs. */
         if (!smooth)
            ticker.idx *= ozone->fonts.entries_label.glyph_width;
         ticker.selected = title_selected;
         if (old_list)
         {
            entry = &ozone->entries_old[i].entry;
            ticker.src_str = !string_is_empty(entry->rich_label) ? entry->rich_label : entry->path;
         }
         else
            ticker.src_str = ozone_cover_title(entry, list, i, ozone->draw_entry.title,
                  ozone->draw_entry.fields.path);
         gfx_animation_ticker_smooth_view(&ticker, &label);
         gfx_display_draw_text(ozone->fonts.entries_label.font, label,
               x + box_width + padding * 2 + text_offset,
               text_top + ozone->fonts.entries_label.line_height / 2
                     + ozone->fonts.entries_label.line_centre_offset,
               video_dims, color, TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
      }
      if (sublabel_lines)
      {
         char *line = sublabel;
         int line_idx;
         for (line_idx = 0; line_idx < sublabel_lines; line_idx++)
         {
            char *next = line_idx + 1 < sublabel_lines ? strchr(line, '\n') : NULL;
            int line_top = text_top + ozone->fonts.entries_label.line_height
                  + padding + line_idx * ozone->fonts.entries_sublabel.line_height;
            if (next)
               *next++ = '\0';
            if (line_top >= top
                  && line_top + ozone->fonts.entries_sublabel.line_height <= bottom)
            {
               text_offset = 0;
               ticker.font = ozone->fonts.entries_sublabel.font;
               ticker.idx = p_anim->ticker_pixel_idx;
               ticker.selected = false;
               ticker.src_str = line;
               gfx_animation_ticker_smooth_view(&ticker, &label);
               gfx_display_draw_text(ozone->fonts.entries_sublabel.font, label,
                     x + box_width + padding * 2,
                     line_top + ozone->fonts.entries_sublabel.line_height / 2
                           + ozone->fonts.entries_sublabel.line_centre_offset,
                     video_dims,
                     COLOR_TEXT_ALPHA(ozone->theme->text_sublabel_rgba,
                           (unsigned)(alpha * 255)),
                     TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
            }
            if (!next)
               break;
            line = next;
         }
      }
   }
}

static const char *ozone_resolve_draw_entry(struct menu_row_view *entry,
      size_t i, menu_rows_t *list, char title[MENU_LABEL_MAX_LENGTH],
      struct menu_row_text *fields, char *sublabel)
{
   MENU_ENTRY_INITIALIZE((*entry));
   entry->rich_label = title;
   entry->path_buffer = fields->path;
   entry->value_buffer = fields->value;
   entry->flags |= MENU_ENTRY_FLAG_BASELINE_ENABLED;
   entry->sublabel_buffer = sublabel;
   if (!menu_entry_has_browser_badge(list, i))
      entry->flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   return menu_entry_get_draw(entry, i, list);
}

static float ozone_entry_top(const ozone_handle_t *ozone, const ozone_node_t *node)
{
   return ozone->dimensions.header_height
         + ozone->dimensions.spacer_1px
         + ozone->dimensions.entry_padding_vertical
         + ozone->animations.scroll_y
         + node->position_y;
}

/* Skip rows wholly above the header using the positions from layout.
 * The pointer scan stops at a missing node, so sparse lists must still
 * walk from the beginning. */
static size_t ozone_entry_start(const ozone_handle_t *ozone,
      const menu_rows_t *list, size_t count, bool borders)
{
   size_t lo = 0, hi = count;
   size_t top = ozone->dimensions.header_height
         + ozone->dimensions.entry_padding_vertical;
   /* Scanning a short prefix costs less than probing a long list. */
   if (ozone->animations.scroll_y >= -32.0f * ozone->dimensions.entry_height
         || count < 32 || count != ozone->entry_search_size
         || (ozone->flags & OZONE_FLAG_NEED_COMPUTE))
      return 0;
   while (hi - lo > 8)
   {
      size_t mid = lo + (hi - lo) / 2;
      const ozone_node_t *node = (const ozone_node_t*)list->list[mid].userdata;
      if (!node)
         return 0;
      /* Match each pass's clipping margin and float addition order. */
      if (borders
            ? top + ozone->dimensions.spacer_1px + node->position_y
                  + ozone->animations.scroll_y + OZONE_NODE_HEIGHT(node)
                  + 20 * ozone->last_scale_factor < top
            : ozone_entry_top(ozone, node) + OZONE_NODE_HEIGHT(node)
                  <= ozone->dimensions.header_height)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

/* Use the cached row positions so the divider pass need not classify
 * every row. A clipped group can have just one visible member. */
static bool ozone_settings_rail(const ozone_handle_t *ozone,
      const menu_rows_t *list, size_t begin, size_t limit, size_t focus,
      float scroll_y, unsigned height, int *top, int *bottom)
{
   menu_settings_span_t span = {0};
   const ozone_node_t *first, *last;
   int gap = ozone->dimensions.spacer_5px;
   int origin = ozone->dimensions.header_height + ozone->dimensions.spacer_1px
         + ozone->dimensions.entry_padding_vertical;

   if (focus < begin || focus >= limit)
      return false;
   menu_settings_group_span(list, begin, limit, focus, &span);
   if (span.end - span.first == 1 && !span.above && !span.below)
      return false;
   first = (const ozone_node_t*)list->list[span.first].userdata;
   last  = (const ozone_node_t*)list->list[span.end - 1].userdata;
   if (!first || !last)
      return false;

   *top    = (int)(origin + first->position_y + scroll_y);
   *bottom = (int)(origin + last->position_y + scroll_y) + (int)OZONE_NODE_HEIGHT(last);
   *top    = MAX(*top + (span.above ? 0 : gap), (int)ozone->dimensions.header_height);
   *bottom = MIN(*bottom - (span.below ? 0 : gap),
         (int)height - (int)ozone->dimensions.footer_height);
   return *bottom > *top;
}

static bool ozone_slider_row(menu_rows_t *list, size_t i)
{
   const menu_file_list_cbs_t *cbs = list && i < list->size
         ? (const menu_file_list_cbs_t*)list->list[i].actiondata : NULL;
   if (cbs && menu_shader_parameter_type(list->list[i].type))
   {
      /* Fixed parameters have no thumb and still need the row cursor. */
      struct menu_row_view entry;
      char value[NAME_MAX_LENGTH];
      MENU_ENTRY_INITIALIZE(entry);
      entry.value_buffer = value;
      entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get_draw(&entry, i, list);
      return menu_shader_slider(&entry);
   }
   return cbs && cbs->setting && menu_setting_slider_id((enum msg_hash_enums)cbs->setting->enum_idx);
}

/* Keep Left in the settings pane when the row can adjust its value.
 * Sliders may also be backed by shader parameters without a setting. */
static bool ozone_row_handles_left(menu_rows_t *list, size_t i)
{
   const menu_file_list_cbs_t *cbs = list && i < list->size
         ? (const menu_file_list_cbs_t*)list->list[i].actiondata : NULL;
   return (cbs && cbs->setting && cbs->setting->actions
         && cbs->setting->actions->left) || ozone_slider_row(list, i);
}

/* Interpolate only the displayed position across a key repeat interval.
 * Sample the previous segment before retargeting on rapid reversals. */
static float ozone_shader_thumb(ozone_handle_t *ozone, unsigned type, float value)
{
   retro_time_t now = menu_driver_get_current_time();
   float position = value;

   if (ozone->shader_thumb.type == type && now >= ozone->shader_thumb.last
         && now - ozone->shader_thumb.last < 100000
         && !ozone->reduce_motion && !menu_slider_pointer_active())
   {
      float t = (now - ozone->shader_thumb.start) / 100000.0f;
      position = t >= 1.0f ? ozone->shader_thumb.target :
            ozone->shader_thumb.from + (ozone->shader_thumb.target -
               ozone->shader_thumb.from) * t;
   }

   if (value != ozone->shader_thumb.target || position == value)
   {
      ozone->shader_thumb.from   = position;
      ozone->shader_thumb.target = value;
      ozone->shader_thumb.start  = now;
   }
   ozone->shader_thumb.last = now;
   ozone->shader_thumb.type = type;
   return position;
}

static void ozone_draw_slider(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      const struct menu_row_view *entry, int x, int y, int width, int height,
      float fraction, float alpha, bool focused)
{
   int line = MAX(2, height / 14);
   int radius = MAX(3, height * 3 / 10);
   int thumb = 2 * radius;
   float position = focused && menu_shader_slider(entry)
         ? ozone_shader_thumb(ozone, entry->type, fraction) : fraction;
   int mark = (int)roundf(position * (width - thumb));
   int cx = x + radius + mark;
   float center = position == fraction ? (float)cx : x + radius + position * (width - thumb);
   int end = x + width - radius;
   int ring = focused ? line + 1 : MAX(1, line / 3);
   float idle[16] = COLOR_HEX_TO_FLOAT(0x929DA6, 0.42f);
   float fill[16] = COLOR_HEX_TO_FLOAT(0x43C9EC, 1.0f);
   float white[16] = COLOR_HEX_TO_FLOAT(0xFFFFFF, 1.0f);
   float halo[16] = COLOR_HEX_TO_FLOAT(0x13D8EC, 1.0f);
   uintptr_t circle = GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_CIRCLE]);

   gfx_display_set_alpha(idle, 0.42f * alpha);
   gfx_display_set_alpha(fill, alpha);
   gfx_display_set_alpha(white, alpha);
   gfx_display_set_alpha(halo, alpha);

   if (focused)
   {
      unsigned j;
      for (j = 0; j < 8; j += 4)
      {
         halo[j] = 0.97f;
         halo[j+1] = 0.45f;
      }
   }
   if (menu_hdr_luminance(entry->enum_idx))
      menu_hdr_ramp(disp,userdata,dims,x+radius,y,width-thumb,3*line,alpha);
   else if (cx < end)
      gfx_display_draw_quad(disp, userdata, dims, cx, y - line / 2,
            VIDEO_SCALE_PACK(end - cx, line), dims, idle, NULL);
   if (mark && !menu_hdr_luminance(entry->enum_idx))
      gfx_display_draw_quad(disp, userdata, dims, x + radius, y - line / 2,
            VIDEO_SCALE_PACK(mark, line), dims, fill, NULL);
   gfx_display_blend_begin(disp->dispctx, userdata);
   ozone_draw_icon(disp, userdata, dims, thumb + 2 * ring, thumb + 2 * ring,
         circle, center - radius - ring, y - radius - ring, 0, 1, focused ? halo : idle, matrix);
   ozone_draw_icon(disp, userdata, dims, thumb, thumb, circle,
         cx - radius, y - radius, 0, 1, white, matrix);
   gfx_display_blend_end(disp->dispctx, userdata);
   if (!ozone->dropdown.depth)
      menu_input_meter_track(entry, x, y, width, height / 2, mark, thumb);
}

static void ozone_draw_choice_preview(ozone_handle_t *ozone,
      gfx_display_t *p_disp, void *userdata, unsigned video_dims,
      const struct menu_row_view *e, int left, int mid, unsigned w,
      float alpha, math_matrix_4x4 *mymat, rarch_setting_t **dropdown_setting)
{
   bool current = e->dropdown_id == MSG_UNKNOWN;
   unsigned alpha_uint32 = (unsigned)(alpha * 255.0f);
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   if (e->enum_idx == MENU_ENUM_LABEL_OZONE_HEADER_ICON
         || e->dropdown_id == MENU_ENUM_LABEL_OZONE_HEADER_ICON)
   {
      unsigned mode = current ? config_get_ptr()->uints.menu_ozone_header_icon
            : e->dropdown_value;
      unsigned size = MIN(w, (unsigned)ozone->dimensions.entry_icon_size);
      uintptr_t texture = mode == OZONE_HEADER_ICON_FIXED
            ? GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_RETROARCH])
            : GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_UI]);
      if (mode != OZONE_HEADER_ICON_NONE && texture && dispctx && dispctx->draw)
      {
         float *tint = ozone->theme_dynamic.entries_icon;
         gfx_display_set_alpha(tint, alpha);
         ozone_draw_icon(p_disp, userdata, video_dims, size, size, texture,
               left + (int)(w - size) / 2, mid - (int)size / 2,
               0.0f, 1.0f, tint, mymat);
      }
   }
   else if (current || (e->dropdown_id == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
         && e->idx < ARRAY_SIZE(ozone_color_themes)))
   {
      const ozone_theme_t *t = current ? ozone->theme : ozone_color_themes[e->idx].theme;
      menu_dropdown_swatches(p_disp, userdata, video_dims,
            left, mid, w, alpha_uint32,
            FONT_COLOR_RGBA((unsigned)(t->background[0] * 255),
               (unsigned)(t->background[1] * 255),
               (unsigned)(t->background[2] * 255), 255) >> 8,
            t->text_sublabel_rgba >> 8, t->text_selected_rgba >> 8, t->text_rgba >> 8);
   }
   else
      menu_dropdown_gpu_row(p_disp, userdata, video_dims, e,
            left, mid, w,
            COLOR_TEXT_ALPHA(ozone->theme->text_selected_rgba, alpha_uint32),
            dropdown_setting);
}

static void ozone_draw_entries(
      ozone_handle_t *ozone,
      const uintptr_t *icons_tex,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      const video_frame_info_t *video_info,
      void *userdata,
      unsigned video_dims,
      unsigned selection,
      unsigned selection_old,
      menu_rows_t *selection_buf,
      float alpha,
      float scroll_y,
      bool is_playlist,
      bool old_list,
      math_matrix_4x4 *mymat)
{
   ozone_value_labels_t labels = { NULL };
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   size_t i;
   uint32_t alpha_uint32;
   rarch_setting_t *dropdown_setting = NULL;
   float bottom_boundary;
   unsigned video_info_height        = VIDEO_SCALE_H(ozone->last_dims);
   unsigned video_info_width         = VIDEO_SCALE_W(ozone->last_dims);
   float last_border_alpha           = -1.0f;
   bool menu_show_sublabels          = ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS) ? true : false);
   bool menu_current_sel_only        = ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY) ? true : false);
   bool cursor_in_sidebar            = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR);
   bool use_smooth_ticker            = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
   unsigned show_history_icons       = video_info->menu.playlist_show_history_icons;
   enum gfx_animation_ticker_type
         menu_ticker_type            =
         (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   int x_offset                      = 0;
   size_t selection_y                = 0; /* 0 means no selection (we assume that no entry has y = 0) */
   size_t old_selection_y            = 0;
   size_t hover_y                    = 0;
   bool pointer_hover                = false;
   bool own_blend;
   int entry_padding                 = old_list && !ozone->dropdown.depth
         ? ozone_get_entries_padding_old_list(ozone)
         : ozone_get_entries_padding(ozone);
   int sublabel_max_width            = 0;
   int sublabel_indent               = 0;
   float scale_factor                = ozone->last_scale_factor;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   size_t entries_end                = old_list
         ? ozone->entries_old_size
         : (selection_buf ? selection_buf->size : 0);
   size_t y                          = ozone->dimensions.header_height
         + ozone->dimensions.spacer_1px
         + ozone->dimensions.entry_padding_vertical;
   bool empty_search                 = entries_end == 1 && (old_list
         ? ozone->entries_old[0].entry.type : selection_buf->list[0].type) == FILE_TYPE_CORE_EMPTY;
   bool centered_message             = empty_search || (ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST);
   size_t first_entry                = old_list || centered_message
         ? 0 : entries_end;
   size_t first_y                    = y;
   float sidebar_offset              = ozone->sidebar_offset;
   unsigned entry_width              = video_width
         - (old_list ? 0 : ozone->stick_column_width)
         - (unsigned)ozone->dimensions_sidebar_width
         - ozone->sidebar_offset
         - entry_padding * 2
         - ozone->animations.thumbnail_bar_position;
   unsigned button_height            = ozone->dimensions.entry_height; /* height of the button (entry minus sublabel) */
   unsigned selection_height         = button_height;
   float invert                      = (ozone->flags & OZONE_FLAG_FADE_DIRECTION) ? -1 : 1;
   float alpha_anim                  = old_list ? alpha : 1.0f - alpha;
   menu_list_t *groups_list = menu_state_get_ptr()->entries.list;
   bool grouped = !old_list && groups_list
         && menu_has_settings_groups(MENU_LIST_GET(groups_list, 0), MENU_SETTINGS_TAB);
   unsigned previous_group = 0;
   float focus_icon[16];

   bottom_boundary                   = video_info_height
         - ozone->dimensions.header_height
         - ozone->dimensions.footer_height;

   /* The pointer selects an entry outright, but ozone->selection only
    * catches up on the next frame, and not at all while the accel
    * guard holds it back. Draw the box where the pointer is instead
    * of a frame behind it; with nothing under the pointer it stays on
    * the selection, which is still what a button press will act on. */
   pointer_hover                     = (!old_list)
         && (ozone->flags & OZONE_FLAG_CURSOR_MODE)
         && (ozone->pointer.type == MENU_POINTER_MOUSE)
         && (!(ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR))
         && (ozone->pointer_entries_selection != OZONE_ENTRY_NONE)
         && (ozone->pointer_entries_selection < entries_end);

   if (menu_show_sublabels || grouped || (old_list && ozone->old_grouped))
      sublabel_max_width             = ozone_get_sublabel_max_width(ozone,
            video_info_width, entry_padding, &sublabel_indent);

   if (old_list)
   {
      alpha = 1.0f - alpha;
      if (alpha != 1.0f)
         x_offset += invert * -(alpha_anim * 120 * scale_factor); /* left */
   }
   else
   {
      if (alpha != 1.0f)
         x_offset += invert *  (alpha_anim * 120 * scale_factor);  /* right */
   }

   x_offset       += (int)sidebar_offset;
   alpha          *= ozone->animations.alpha;
   alpha_uint32    = (uint32_t)(alpha * 255.0f);

   if (old_list ? ozone->old_cover_list : ozone->cover_list)
   {
      ozone_draw_cover_list(ozone, icons_tex, p_disp, p_anim, video_info,
            userdata, video_dims, selection_buf, alpha, scroll_y, old_list,
            x_offset, entry_padding, mymat);
      return;
   }

   if (!old_list && selection_buf && selection_buf->browser_status)
   {
      int icon = ozone->dimensions.entry_icon_size;
      int line = ozone->fonts.entries_label.line_height;
      int gap = ozone->dimensions.entry_icon_padding;
      int top = (int)y + (entries_end ? (int)ozone->entries_height + (int)scroll_y : 0);
      int bottom = (int)video_info_height - ozone->dimensions.footer_height;
      int center = (int)ozone->dimensions_sidebar_width + x_offset
            + entry_padding + (int)entry_width / 2;
      if (bottom - top >= icon + gap + line)
      {
         int icon_y = top + (bottom - top - icon - gap - line) / 2;
         gfx_display_set_alpha(ozone->theme_dynamic.entries_icon, alpha);
         gfx_display_blend_begin(dispctx, userdata);
         ozone_draw_icon(p_disp, userdata, video_dims, icon, icon,
               icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER], center - icon / 2,
               icon_y, 0.0f, 1.0f, ozone->theme_dynamic.entries_icon, mymat);
         gfx_display_blend_end(dispctx, userdata);
         gfx_display_draw_text(ozone->fonts.entries_label.font,
               msg_hash_to_str((enum msg_hash_enums)selection_buf->browser_status),
               center, icon_y + icon + gap + line / 2
                     + ozone->fonts.entries_label.line_centre_offset, video_dims,
               COLOR_TEXT_ALPHA(ozone->theme->text_sublabel_rgba, alpha_uint32),
               TEXT_ALIGN_CENTER, 1.0f, false, 1.0f, false);
      }
      if (!entries_end)
      {
         font_flush(video_dims, &ozone->fonts.entries_label);
         return;
      }
   }

   /* Borders layer. Keep rows needed for cursor positions even when
    * they are above the visible range. */
   i = first_entry ? ozone_entry_start(ozone, selection_buf, entries_end, true) : 0;
   if (i)
   {
      const ozone_node_t *start;
      i = MIN(i, selection);
      i = MIN(i, selection_old);
      if (pointer_hover)
         i = MIN(i, ozone->pointer_entries_selection);
      start = (const ozone_node_t*)selection_buf->list[i].userdata;
      if (start)
         y += start->position_y;
      else
         i = 0;
   }
   for (; i < entries_end; i++)
   {
      bool entry_selected     = selection == i;
      bool entry_old_selected = selection_old == i;

      int border_start_x, border_start_y;
      unsigned inset = 0;

      ozone_node_t *node      = NULL;

      if (entry_selected && selection_y == 0)
         selection_y = y;

      if (entry_old_selected && old_selection_y == 0)
         old_selection_y = y;

      if (pointer_hover && (hover_y == 0)
            && (i == ozone->pointer_entries_selection))
         hover_y = y;

      node                    = old_list
            ? (ozone->entries_old[i].has_node
                  ? &ozone->entries_old[i].node : NULL)
            : (ozone_node_t*)selection_buf->list[i].userdata;

      if (!node || centered_message)
         goto border_iterate;

      if (entry_selected)
         selection_height = OZONE_NODE_HEIGHT(node);

      if (y + scroll_y + OZONE_NODE_HEIGHT(node) + 20 * scale_factor < ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical)
         goto border_iterate;
      else if (y + scroll_y - OZONE_NODE_HEIGHT(node) - 20 * scale_factor > bottom_boundary)
      {
         /* All remaining entries are also below the boundary - stop iterating */
         if (node)
            y += OZONE_NODE_HEIGHT(node);
         break;
      }

      if (first_entry == entries_end)
      {
         first_entry = i;
         first_y     = y;
      }

      border_start_x = (unsigned)ozone->dimensions_sidebar_width + x_offset + entry_padding;
      border_start_y = y + scroll_y;

      if (alpha != last_border_alpha)
      {
         gfx_display_set_alpha(ozone->theme_dynamic.entries_border, alpha);
         gfx_display_set_alpha(ozone->theme_dynamic.entries_checkmark, alpha);
         last_border_alpha = alpha;
      }

      /* Keep full-width rules between groups, leaving the icon column
       * clear between related settings. */
      if (grouped)
      {
         unsigned group = menu_settings_group(selection_buf, i);
         unsigned gutter = ozone->dimensions.entry_icon_padding + sublabel_indent;
         if (i && i == first_entry)
            previous_group = menu_settings_group(selection_buf, i - 1);
         if (i && group == previous_group && gutter < entry_width / 4)
            inset = gutter;
         previous_group = group;
      }
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            border_start_x + (int)inset,
            border_start_y,
            VIDEO_SCALE_PACK(entry_width - inset, ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme_dynamic.entries_border,
            NULL);
      if (grouped)
         goto border_iterate;
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            border_start_x,
            border_start_y + button_height,
            VIDEO_SCALE_PACK(entry_width, ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme_dynamic.entries_border,
            NULL);

border_iterate:
      if (node)
         y += OZONE_NODE_HEIGHT(node);
   }

   if (menu_show_sublabels && menu_current_sel_only && !old_list && (selection < selection_old))
      old_selection_y -= selection_height - button_height;

   if (grouped && !cursor_in_sidebar
         && entry_padding >= 3 * ozone->dimensions.spacer_5px)
   {
      int top, bottom;
      size_t focus = pointer_hover ? ozone->pointer_entries_selection : selection;
      int gap = ozone->dimensions.spacer_5px;
      if (ozone_settings_rail(ozone, selection_buf, first_entry, i, focus,
               scroll_y, video_info_height, &top, &bottom))
      {
         float rail[16];
         memcpy(rail, ozone->theme->header_footer_separator, sizeof(rail));
         gfx_display_set_alpha(rail, alpha * 0.35f);
         gfx_display_draw_quad(p_disp, userdata, video_dims,
               (int)ozone->dimensions_sidebar_width + x_offset + entry_padding - 2 * gap,
               top, VIDEO_SCALE_PACK(ozone->dimensions.spacer_2px, bottom - top),
               video_dims, rail, NULL);
      }
   }

   /* Slider focus follows the thumb. */
   if (!empty_search && (old_list || !ozone_slider_row(selection_buf,
               hover_y ? ozone->pointer_entries_selection : selection)) &&
         !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->home.panes.width && ozone->home.panes.focus))
      ozone_draw_cursor(
            ozone,
            p_disp,
            userdata,
            video_dims,
            ozone->dimensions_sidebar_width + x_offset + entry_padding + ozone->dimensions.spacer_3px,
            entry_width - ozone->dimensions.spacer_5px,
            button_height + ozone->dimensions.spacer_1px,
            (int)((float)((hover_y > 0) ? hover_y : selection_y) + scroll_y),
            ozone->animations.cursor_alpha * alpha,
            mymat);

   /* Old */
   if (!empty_search && (old_list || !ozone_slider_row(selection_buf, selection_old))
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD)
         && !(ozone->home.panes.width && ozone->home.panes.focus))
      ozone_draw_cursor(
            ozone,
            p_disp,
            userdata,
            video_dims,
            (unsigned)ozone->dimensions_sidebar_width + x_offset + entry_padding + ozone->dimensions.spacer_3px,
            entry_width - ozone->dimensions.spacer_5px,
            button_height + ozone->dimensions.spacer_1px,
            (int)((float)old_selection_y + scroll_y),
            (1 - ozone->animations.cursor_alpha) * alpha,
            mymat);

   /* Reuse the border pass's first visible row. Outgoing lists have
    * a separate offset and empty playlists skip borders entirely. */
   y = first_y;
   if (old_list)
      y += ozone->old_list_offset_y;

   /* Keep one blend group for visible icons, including dropdown previews.
    * The queued labels are flushed after the icon pass. */
   own_blend = dispctx && !p_disp->blend_on && first_entry < entries_end;
   if (own_blend)
      gfx_display_blend_begin(dispctx, userdata);
   for (i = first_entry; i < entries_end; i++)
   {
      char *rich_label             = ozone->draw_entry.rich_label;
      char *entry_value_ticker     = ozone->draw_entry.entry_value_ticker;
      char *wrapped_sublabel_str   = ozone->draw_entry.wrapped_sublabel_str;
      uintptr_t texture;
      const struct menu_row_view *e;
      gfx_animation_ctx_ticker_t ticker;
      gfx_animation_ctx_ticker_smooth_t ticker_smooth;
      unsigned ticker_x_offset     = 0;
      unsigned ticker_str_width    = 0;
      int value_x_offset           = 0;
      const char *sublabel_str     = NULL;
      ozone_node_t *node           = NULL;
      unsigned measured_value_width = 0;
      unsigned diagram_width = 0;
      float slider = -1.0f;
      rarch_setting_t *choice_row = NULL;
      unsigned gutter = ozone->dimensions.entry_icon_padding * 6;
      unsigned label_width = entry_width > gutter ? entry_width - gutter : 0;
      unsigned value_field_width = 0;
      const char *draw_label;
      const char *entry_path;
      const char *entry_label;
      bool show_sublabel;
      const char *entry_rich_label = NULL;
      const char *entry_value      = NULL;
      bool entry_selected          = false;
      bool focused                 = !empty_search && !old_list && !cursor_in_sidebar
            && i == (hover_y ? ozone->pointer_entries_selection : selection);
      /* Keep iconless settings in the same column as their neighbours,
       * including when the previous page slides out. */
      int text_offset              = (old_list ? ozone->old_grouped : grouped)
            && sublabel_indent ? 0
            : -ozone->dimensions.entry_icon_padding - ozone->dimensions.entry_icon_size;
      float *icon_color            = NULL;

      node                           = old_list
            ? (ozone->entries_old[i].has_node
                  ? &ozone->entries_old[i].node : NULL)
            : (ozone_node_t*)selection_buf->list[i].userdata;

      if (!node)
         continue;

      if (y + scroll_y + OZONE_NODE_HEIGHT(node) + 20 * scale_factor < ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical)
      {
         y += OZONE_NODE_HEIGHT(node);
         continue;
      }
      else if (y + scroll_y - OZONE_NODE_HEIGHT(node) - 20 * scale_factor > bottom_boundary)
      {
         /* All remaining entries are also below the boundary - stop iterating */
         break;
      }

      /* Initial ticker configuration */
      if (use_smooth_ticker)
      {
         ticker_smooth.idx           = p_anim->ticker_pixel_idx;
         ticker_smooth.font          = ozone->fonts.entries_label.font;
         ticker_smooth.font_scale    = 1.0f;
         ticker_smooth.type_enum     = menu_ticker_type;
         ticker_smooth.spacer        = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
         ticker_smooth.x_offset      = &ticker_x_offset;
         ticker_smooth.dst_str_width = &ticker_str_width;
      }
      else
      {
         ticker.idx                  = p_anim->ticker_idx;
         ticker.type_enum            = menu_ticker_type;
         ticker.spacer               = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
      }

      entry_selected = !empty_search && selection == i;
      show_sublabel  = menu_show_sublabels && (!menu_current_sel_only
            || (!cursor_in_sidebar && entry_selected));

      /* The outgoing list's strings were resolved by
       * ozone_snapshot_visible() while its list was still live; the
       * live list resolves here as usual. */
      if (old_list)
      {
         e = &ozone->entries_old[i].entry;
         entry_path = e->path;
         entry_label = e->label;
      }
      else
      {
         entry_path = ozone_resolve_draw_entry(&ozone->draw_entry.entry, i, selection_buf,
               ozone->draw_entry.title, &ozone->draw_entry.fields,
               show_sublabel ? ozone->draw_entry.sublabel : NULL);
         /* Icon lookup only borrows the live identifier for this draw. */
         entry_label = selection_buf->list[i].label;
         e = &ozone->draw_entry.entry;
      }

      entry_value = e->value;

      if (e->bind_key)
      {
         unsigned reserve = menu_bind_key_width(e->bind_key)
               * ozone->fonts.entries_label.line_height / 10
               + ozone->dimensions.entry_icon_padding;
         label_width -= MIN(reserve, label_width);
      }

      /* Prepare text */
      if (!string_is_empty(e->rich_label))
         entry_rich_label  = e->rich_label;
      else
         entry_rich_label  = entry_path;

      /* Theme and header icon choices carry their preview in the
       * snapshot. Keep drawing it while the old list fades out. */
      if (e->dropdown_id == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
            || e->dropdown_id == MENU_ENUM_LABEL_OZONE_HEADER_ICON
            || (!old_list && (e->dropdown_id != MSG_UNKNOWN
                  || e->enum_idx == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
                  || e->enum_idx == MENU_ENUM_LABEL_OZONE_HEADER_ICON)))
      {
         bool current = e->dropdown_id == MSG_UNKNOWN;
         unsigned w = MIN(entry_width / 5, ozone->fonts.entries_label.glyph_width * 7);
         unsigned gap = ozone->dimensions.entry_icon_size + 2 * ozone->dimensions.entry_icon_padding;
         if (current)
            gap = 2 * ozone->dimensions.entry_icon_padding
                  + font_driver_get_message_width(ozone->fonts.entries_label.font,
                        entry_value, strlen(entry_value), 1.0f);
         if (w >= 32 && w + gap < label_width / 2)
         {
            int left = (int)(ozone->dimensions_sidebar_width + entry_padding + entry_width)
                  + (int)x_offset - (int)(w + gap);
            int mid = (int)((float)y + scroll_y + button_height * 0.5f);
            label_width -= w + gap;
            ozone_draw_choice_preview(ozone, p_disp, userdata, video_dims,
                  e, left, mid, w, alpha, mymat, &dropdown_setting);
         }
      }

      if ((!old_list || ozone->dropdown.depth)
            && (menu_shader_slider(e) || menu_setting_slider_id(e->enum_idx)))
         slider = menu_setting_meter_fraction(e);
      if (slider >= 0.0f && slider <= 1.0f && label_width > 2 * button_height)
      {
         unsigned gap = ozone->dimensions.entry_icon_padding;
         unsigned digits = font_driver_get_message_width(ozone->fonts.entries_label.font,
               entry_value, strlen(entry_value), 1.0f);
         /* Keep the endpoints fixed when a shader switches from two
          * decimals to seven significant digits (including exponents). */
         unsigned columns = menu_shader_slider(e) ? 13 : 8;
         digits = MAX(digits, MIN(label_width / 4,
               ozone->fonts.entries_label.glyph_width * columns));
         if (digits + 2 * gap < label_width / 2)
         {
            measured_value_width = digits;
            label_width -= digits + 2 * gap;
            diagram_width = label_width * 3 / 5;
            label_width -= diagram_width;
         }
      }
      else if ((entry_selected || menu_shader_slider(e)) && !old_list && !cursor_in_sidebar && menu_setting_has_diagram_row(e, &choice_row))
      {
         unsigned gap = ozone->dimensions.entry_icon_padding;
         unsigned columns = menu_setting_has_fixed_diagram(e) ? 6 : 9;
         unsigned w = MIN(entry_width / 5, ozone->fonts.entries_label.glyph_width * columns);
         const char *meter_sample = menu_setting_meter_sample(e->enum_idx);
         const char *measure = menu_shader_slider(e)
               ? (strlen(entry_value) > e->spacing ? entry_value : "0000.00")
               : meter_sample ? meter_sample : e->enum_idx == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN
               ? "100%" : menu_setting_is_overlay_position(e->enum_idx)
               ? "-0.000" : menu_setting_is_runahead_count(e->enum_idx)
               ? "12" : menu_setting_needs_five_chars(e->enum_idx)
               ? "32768" : entry_value;
         unsigned digits = font_driver_get_message_width(ozone->fonts.entries_label.font,
               measure, strlen(measure), 1.0f);
         if (w >= menu_setting_meter_min_width(e) && w + digits + 2 * gap < label_width - label_width / 3)
         {
            diagram_width = w;
            measured_value_width = digits;
            label_width -= w + digits + 2 * gap;
         }
      }

      /* Without its slider the row takes the cursor after all */
      if (     focused
            && !(diagram_width && slider >= 0.0f && slider <= 1.0f)
            && !(ozone->home.panes.width && ozone->home.panes.focus)
            && ozone_slider_row(selection_buf, i))
         ozone_draw_cursor(ozone, p_disp, userdata, video_dims,
               ozone->dimensions_sidebar_width + x_offset + entry_padding
                  + ozone->dimensions.spacer_3px,
               entry_width - ozone->dimensions.spacer_5px,
               button_height + ozone->dimensions.spacer_1px,
               (int)((float)y + scroll_y),
               ozone->animations.cursor_alpha * alpha, mymat);

      if (e->file_metadata)
      {
         unsigned gap = ozone->dimensions.entry_icon_padding;
         measured_value_width = font_driver_get_message_width(ozone->fonts.entries_label.font,
               entry_value, strlen(entry_value), 1.0f);
         if (measured_value_width + gap < label_width / 2)
            label_width -= measured_value_width + gap;
         else
         {
            entry_value = "";
            measured_value_width = 0;
         }
      }

      /* Give ordinary text values a column before fitting either ticker.
       * A long translated name must leave room for the current value. */
      if (!measured_value_width && *entry_value && *entry_value != '('
            && !(e->flags & MENU_ENTRY_FLAG_CHECKED)
            && !string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE))
            && e->enum_idx != MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
            && e->enum_idx != MENU_ENUM_LABEL_OZONE_HEADER_ICON)
      {
         unsigned gap = ozone->dimensions.entry_icon_padding;
         unsigned width = font_driver_get_message_width(ozone->fonts.entries_label.font,
               entry_value, strlen(entry_value), 1.0f);
         unsigned available = label_width > gap ? label_width - gap : 0;
         value_field_width = MIN(width, available / 2);
         if (width > value_field_width)
         {
            unsigned name_width = font_driver_get_message_width(ozone->fonts.entries_label.font,
                  entry_rich_label, strlen(entry_rich_label), 1.0f);
            value_field_width = MIN(width, available - MIN(name_width, available - value_field_width));
         }
         label_width = available - value_field_width;
         if (width == value_field_width)
            measured_value_width = width;
         else if (!value_field_width)
            entry_value = "";
      }

      if (use_smooth_ticker)
      {
         ticker_smooth.selected    = entry_selected && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR));
         ticker_smooth.field_width = label_width;
         ticker_smooth.src_str     = entry_rich_label;
         ticker_smooth.dst_str     = rich_label;
         ticker_smooth.dst_str_len = NAME_MAX_LENGTH;

         if (menu_entry_is_filename(e->type))
            gfx_animation_ticker_smooth_filename(&ticker_smooth, &draw_label);
         else
            gfx_animation_ticker_smooth_view(&ticker_smooth, &draw_label);
      }
      else
      {
         ticker.s        = rich_label;
         ticker.s_len    = NAME_MAX_LENGTH;
         ticker.str      = entry_rich_label;
         ticker.selected = entry_selected && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR));
         ticker.len      = label_width / ozone->fonts.entries_label.glyph_width;

         if (menu_entry_is_filename(e->type))
            gfx_animation_ticker_filename(&ticker, &draw_label);
         else
            gfx_animation_ticker_view(&ticker, &draw_label);
      }

      if (centered_message)
      {
         /* Note: This entry can never be selected, so ticker_x_offset
          * is irrelevant here (i.e. this text will never scroll) */
         unsigned text_width = font_driver_get_message_width(ozone->fonts.entries_label.font, draw_label, strlen(draw_label), 1.0f);
         x_offset            = (video_info_width - (unsigned)ozone->dimensions_sidebar_width - entry_padding * 2) / 2 - (text_width / 2) - (60 * scale_factor);
         if (empty_search)
            x_offset += (int)sidebar_offset / 2;
         y                   = (video_info_height / 2) - (60 * scale_factor);
      }

      sublabel_str = e->sublabel;

      if (show_sublabel)
      {
         if (OZONE_NODE_WRAP(node) && (sublabel_str && *sublabel_str))
         {
            wrapped_sublabel_str[0] = '\0';

            (ozone->word_wrap)(wrapped_sublabel_str,
                  MENU_LABEL_MAX_LENGTH,
                  sublabel_str,
                  strlen(sublabel_str),
                  sublabel_max_width / ozone->fonts.entries_sublabel.glyph_width,
                  ozone->fonts.entries_sublabel.wideglyph_width,
                  0);

            sublabel_str = wrapped_sublabel_str;
         }
      }

      /* Icon */
      texture = e->setting_type == ST_DIR && menu_directory_settings_active()
            ? icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER]
            : ozone_entries_icon_get_texture(ozone, icons_tex,
                  e->enum_idx, entry_path, entry_label ? entry_label : "",
                  e->type, entry_selected);

      if (empty_search)
         texture = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INFO];
      else if (menu_core_art_row(e->type))
      {
         uintptr_t system_icon = GFX_SURFACE_HANDLE(node->icon);
         texture = system_icon ? system_icon : icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CORE];
      }

      if (texture)
      {
         uintptr_t row_icon = texture;
         /* Console specific icons */
         if (     e->type == FILE_TYPE_RPL_ENTRY
               && ozone->categories_selection_ptr > ozone->system_tab_end)
         {
            /* The horizontal list is a snapshot; the selection can
             * outrun it while it is being rebuilt. */
            ozone_node_t *sidebar_node =
                  (ozone->categories_selection_ptr - ozone->system_tab_end - 1
                        < ozone->horizontal_list.size)
                  ? (ozone_node_t*)
                        menu_rows_get_userdata_at_offset(&ozone->horizontal_list,
                              ozone->categories_selection_ptr - ozone->system_tab_end - 1)
                  : NULL;

            if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->content_icon))
               texture = GFX_SURFACE_HANDLE(sidebar_node->content_icon);
         }
         /* Playlist manager icons */
         else if (ozone->depth == 3 && e->enum_idx == MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS)
         {
            const char *playlist_path = old_list
                  ? e->path : selection_buf->list[i].path;
            const char *playlist_file = !string_is_empty(playlist_path)
                  ? path_basename_nocompression(playlist_path) : NULL;

            if (string_is_equal(playlist_file, FILE_PATH_CONTENT_HISTORY))
               texture = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_HISTORY];
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_FAVORITES))
               texture = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_FAVORITES];
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_IMAGE_HISTORY))
               texture = icons_tex[OZONE_TAB_TEXTURE_IMAGE];
#endif
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_MUSIC_HISTORY))
               texture = icons_tex[OZONE_TAB_TEXTURE_MUSIC];
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            else if (string_is_equal(playlist_file, FILE_PATH_CONTENT_VIDEO_HISTORY))
               texture = icons_tex[OZONE_TAB_TEXTURE_VIDEO];
#endif
            else
            {
               ozone_node_t *sidebar_node = NULL;

               if (ozone->playlist_node_index.count && !string_is_empty(playlist_file))
                  sidebar_node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, playlist_file);

               if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->icon))
                  texture = GFX_SURFACE_HANDLE(sidebar_node->icon);
            }
         }
         /* "Main Menu" playlists */
         else if (ozone_selected_system_tab(ozone) == OZONE_SYSTEM_TAB_MAIN)
         {
            if (ozone_is_main_menu_playlist())
            {
               const struct playlist_entry *pl_entry = NULL;
               ozone_node_t *db_node                 = NULL;

               playlist_get_index(playlist_get_cached(),
                     e->entry_idx, &pl_entry);

               if (ozone->playlist_node_index.count && pl_entry
                     && (pl_entry->db_name && *pl_entry->db_name)
                     && (db_node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, pl_entry->db_name)))
               {
                  if (     string_is_equal(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB))
                        || string_is_equal(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB)))
                  {
                     switch (show_history_icons)
                     {
                        case PLAYLIST_SHOW_HISTORY_ICONS_MAIN:
                           if (GFX_SURFACE_HANDLE(db_node->icon))
                              texture = GFX_SURFACE_HANDLE(db_node->icon);
                           break;
                        case PLAYLIST_SHOW_HISTORY_ICONS_CONTENT:
                           if (GFX_SURFACE_HANDLE(db_node->content_icon))
                              texture = GFX_SURFACE_HANDLE(db_node->content_icon);
                           break;
                        default:
                           break;
                     }
                  }
                  else if (GFX_SURFACE_HANDLE(db_node->content_icon))
                     texture = GFX_SURFACE_HANDLE(db_node->content_icon);
               }
            }
            else if (ozone->depth == 2 && e->type == FILE_TYPE_PLAYLIST_COLLECTION)
            {
               ozone_node_t *sidebar_node = NULL;
               const char *playlist_path = old_list
                     ? e->path : selection_buf->list[i].path;

               if (ozone->playlist_node_index.count && !string_is_empty(playlist_path))
                  sidebar_node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, path_basename_nocompression(playlist_path));

               if (sidebar_node && GFX_SURFACE_HANDLE(sidebar_node->icon))
                  texture = GFX_SURFACE_HANDLE(sidebar_node->icon);
            }
         }
         /* History/Favorite console specific content icons */
         else if (   e->type == FILE_TYPE_RPL_ENTRY
                  && show_history_icons != PLAYLIST_SHOW_HISTORY_ICONS_DEFAULT)
         {
            switch (ozone_selected_system_tab(ozone))
            {
               case OZONE_SYSTEM_TAB_MAIN:
               case OZONE_SYSTEM_TAB_HISTORY:
               case OZONE_SYSTEM_TAB_FAVORITES:
                  {
                     const struct playlist_entry *pl_entry = NULL;
                     ozone_node_t *db_node                 = NULL;

                     playlist_get_index(playlist_get_cached(),
                           e->entry_idx, &pl_entry);

                     if (ozone->playlist_node_index.count && pl_entry
                           && (pl_entry->db_name && *pl_entry->db_name)
                           && (db_node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, pl_entry->db_name)))
                     {
                        switch (show_history_icons)
                        {
                           case PLAYLIST_SHOW_HISTORY_ICONS_MAIN:
                              if (GFX_SURFACE_HANDLE(db_node->icon))
                                 texture = GFX_SURFACE_HANDLE(db_node->icon);
                              break;
                           case PLAYLIST_SHOW_HISTORY_ICONS_CONTENT:
                              if (GFX_SURFACE_HANDLE(db_node->content_icon))
                                 texture = GFX_SURFACE_HANDLE(db_node->content_icon);
                              break;
                           default:
                              break;
                        }
                     }
                  }
                  break;
               default:
                  break;
            }
         }

         /* Match the active sidebar accent only on the focused settings
          * glyph. Leave badges and replacement artwork alone. */
         if (e->type >= MENU_SETTINGS_CHEEVOS_START && e->type < MENU_SETTINGS_NETPLAY_ROOMS_START)
            icon_color = ozone->pure_white;
         else if (focused && (grouped || ozone_is_quick_menu_link(e->enum_idx))
               && texture == row_icon && !menu_core_art_row(e->type))
         {
            memcpy(focus_icon, ozone->theme->text_selected, sizeof(focus_icon));
            icon_color = focus_icon;
         }
         else
            icon_color = ozone->theme_dynamic.entries_icon;

         gfx_display_set_alpha(icon_color, alpha);

         if (dispctx)
         {
            if (dispctx->draw)
               ozone_draw_icon(
                     p_disp,
                     userdata,
                     video_dims,
                     ozone->dimensions.entry_icon_size,
                     ozone->dimensions.entry_icon_size,
                     texture,
                     ozone->dimensions_sidebar_width
                           + x_offset
                           + entry_padding
                           + ozone->dimensions.entry_icon_padding,
                     y
                           + scroll_y
                           + ozone->dimensions.entry_height / 2
                           - ozone->dimensions.entry_icon_size / 2,
                     0.0f,
                     1.0f,
                     icon_color,
                     mymat);
         }

         if (icon_color == ozone->pure_white)
            gfx_display_set_alpha(icon_color, 1.0f);

         text_offset = 0;
      }

      /* Draw text */
      gfx_display_draw_text(
            ozone->fonts.entries_label.font,
            draw_label,
            ticker_x_offset
                  + text_offset
                  + (unsigned)ozone->dimensions_sidebar_width
                  + x_offset
                  + entry_padding
                  + ozone->dimensions.entry_icon_size
                  + ozone->dimensions.entry_icon_padding * 2,
            y
                  + ozone->dimensions.entry_height / 2.0f
                  + ozone->fonts.entries_label.line_centre_offset
                  + scroll_y,
            video_dims,
            COLOR_TEXT_ALPHA(ozone->theme->text_rgba, alpha_uint32),
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

      if (show_sublabel)
      {
         if (sublabel_str && *sublabel_str)
            gfx_display_draw_text(
                  ozone->fonts.entries_sublabel.font,
                  sublabel_str,
                  (unsigned)ozone->dimensions_sidebar_width
                        + x_offset
                        + entry_padding
                        + (text_offset ? 0 : sublabel_indent)
                        + ozone->dimensions.entry_icon_padding,
                  y
                        + ozone->dimensions.entry_height
                        - ozone->dimensions.spacer_1px
                        + (OZONE_NODE_HEIGHT(node)
                              - ozone->dimensions.entry_height
                              - (OZONE_NODE_SUBLABEL_LINES(node) * ozone->fonts.entries_sublabel.line_height)) / 2.0f
                        + ozone->fonts.entries_sublabel.line_ascender
                        + scroll_y,
                  video_dims,
                  COLOR_TEXT_ALPHA(ozone->theme->text_sublabel_rgba, alpha_uint32),
                  TEXT_ALIGN_LEFT,
                  1.0f,
                  false,
                  1.0f,
                  false);
      }

      /* Measured values already fit. Borrow other fitting values and
       * use the ticker buffer only for clipped or scrolling text. */
      if (!measured_value_width && (e->flags & MENU_ENTRY_FLAG_CHECKED))
         entry_value = "";
      else if (!measured_value_width && *entry_value)
      {
         unsigned field_width = value_field_width ? value_field_width : label_width;
         bool selected = entry_selected && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR);

         if (use_smooth_ticker)
         {
            ticker_smooth.selected    = selected;
            ticker_smooth.field_width = field_width;
            ticker_smooth.src_str     = entry_value;
            ticker_smooth.dst_str     = entry_value_ticker;
            ticker_smooth.dst_str_len = NAME_MAX_LENGTH;

            /* Account for trailing padding when aligning a scrolling value. */
            if (gfx_animation_ticker_smooth_view(&ticker_smooth, &entry_value))
               value_x_offset = (ticker_x_offset + ticker_str_width) - field_width;
         }
         else
         {
            ticker.s        = entry_value_ticker;
            ticker.s_len    = NAME_MAX_LENGTH;
            ticker.str      = entry_value;
            ticker.selected = selected;
            ticker.len      = field_width / ozone->fonts.entries_label.glyph_width;

            gfx_animation_ticker_view(&ticker, &entry_value);
         }
      }

      if (entry_selected && !old_list && !cursor_in_sidebar
            && menu_setting_has_input_preview(e->enum_idx))
      {
         /* Follow the same sidebar and transition offsets as the value. */
         int edge = (int)ozone->dimensions_sidebar_width + x_offset
               + entry_padding + (int)entry_width;
         int right = (int)video_width - (int)ozone->animations.thumbnail_bar_position;
         if (right > edge)
            menu_stick_preview_draw(p_disp, userdata, video_dims, right,
                  ozone->dimensions.header_height,
                  VIDEO_SCALE_H(video_dims) - ozone->dimensions.footer_height,
                  (int)((float)y + scroll_y + button_height * 0.5f),
                  right - edge, NULL);
      }
      if (diagram_width && slider >= 0.0f && slider <= 1.0f)
         ozone_draw_slider(ozone, p_disp, userdata, video_dims, mymat, e,
               (int)(ozone->dimensions_sidebar_width + entry_padding + entry_width)
                  + (int)x_offset - (int)(2 * ozone->dimensions.entry_icon_padding
                     + measured_value_width + diagram_width),
               (int)((float)y + scroll_y + button_height * 0.5f),
               diagram_width, button_height, slider, alpha,
               focused &&
               !(ozone->home.panes.width && ozone->home.panes.focus));
      else if (diagram_width)
         menu_setting_meter_draw_row(p_disp, userdata, video_dims, e,
               (int)(ozone->dimensions_sidebar_width + entry_padding + entry_width)
                  + (int)x_offset - (int)(2 * ozone->dimensions.entry_icon_padding
                     + measured_value_width + diagram_width),
               (int)((float)y + scroll_y + button_height * 0.5f),
               diagram_width, COLOR_TEXT_ALPHA(ozone->theme->text_selected_rgba, alpha_uint32),
               MENU_METER_LINE, choice_row);
      else if (!old_list && (entry_selected || menu_picker_channel(e) || menu_shader_slider(e))
            && !menu_setting_has_fixed_diagram(e) && menu_setting_has_scale(e)
            && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
      {
         bool channel = menu_picker_channel(e);
         bool centered = (e->enum_idx == MENU_ENUM_LABEL_VALUE_PICKER_PALETTE || channel)
               && entry_width >= ozone->fonts.entries_label.glyph_width * 36;
         unsigned w = channel && centered
               ? MIN(entry_width * 2 / 5, (unsigned)button_height * 15 / 4)
               : MIN(entry_width / 4, ozone->fonts.entries_label.glyph_width * 7);
         menu_setting_meter_draw_row(p_disp, userdata, video_dims, e,
               (int)ozone->dimensions_sidebar_width + (int)entry_padding
               + (int)x_offset + (centered ? (int)(entry_width - w) / 2 :
                  (int)entry_width - (int)w - (int)ozone->dimensions.entry_icon_padding),
               (int)((float)y + scroll_y + button_height * (centered ? 0.5f : 0.87f)),
               w, COLOR_TEXT_ALPHA(ozone->theme->text_selected_rgba, alpha_uint32),
               centered ? MENU_METER_PALETTE : MENU_METER_LINE, choice_row);
      }
      ozone_draw_entry_value(&labels, ozone,
            p_disp,
            userdata,
            video_dims,
            entry_value,
            value_x_offset
                  + (unsigned)ozone->dimensions_sidebar_width
                  + entry_padding
                  + x_offset
                  + entry_width
                  - ozone->dimensions.entry_icon_padding,
            /* The y arg is unsigned but the sum below evaluates to
             * a float because of scroll_y, which is clamped to <= 0
             * (see lines 10435-10436).  When the row's vertical
             * centre lands above the visible top -- reachable
             * during pointer/wheel scrolling whenever the topmost
             * partially-visible row's value text would draw above
             * the header -- the float value can be slightly
             * negative (UBSan reported -10.0781).  Implicit
             * float-to-unsigned conversion of a negative is UB
             * (C11 6.3.1.4 p1); silently wraps to ~UINT_MAX in
             * practice, which the renderer then implicit-converts
             * back to float as a huge off-screen coordinate, so
             * the text just fails to draw rather than corrupting
             * anything.  Cast through int -- well-defined for the
             * range these screen coords occupy -- so the negative
             * case wraps in a defined manner instead.  Matches the
             * (int)((float)y + scroll_y) idiom used at lines 5970,
             * 5985, 3581, 3595. */
            (int)((float)y
                  + ozone->dimensions.entry_height / 2.0f
                  + ozone->fonts.entries_label.line_centre_offset
                  + scroll_y),
            alpha_uint32,
            focused,
            e,
            mymat);

      y += OZONE_NODE_HEIGHT(node);
   }

   if (own_blend)
      gfx_display_blend_end(dispctx, userdata);

   /* Text layer */
   font_flush(video_dims, &ozone->fonts.entries_label);

   if (menu_show_sublabels)
      font_flush(video_dims, &ozone->fonts.entries_sublabel);
}

static void ozone_draw_thumbnail_bar(
      ozone_handle_t *ozone,
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      const video_frame_info_t *video_info,
      void *userdata,
      unsigned video_dims,
      bool libretro_running,
      float menu_framebuffer_opacity,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   enum gfx_thumbnail_alignment right_thumbnail_alignment;
   enum gfx_thumbnail_alignment left_thumbnail_alignment;
   gfx_thumbnail_t *top_thumbnail    = &ozone->thumbnails.right;
   unsigned sidebar_width            = ozone->dimensions.thumbnail_bar_width;
   unsigned thumbnail_width          = sidebar_width - (ozone->dimensions.sidebar_entry_icon_padding * 3);
   int right_thumbnail_y_position    = 0;
   int left_thumbnail_y_position     = 0;
   int bottom_row_y_position         = 0;
   bool show_right_thumbnail         = false;
   bool show_left_thumbnail          = false;
   bool show_bg_only                 = false;
   bool cover_details                = ozone_uses_cover_details(ozone);
   bool thumbnail_background         = ((video_info->menu.flags & VIDEO_MENU_FLAG_THUMBNAIL_BACKGROUND_ENABLE) ? true : false);
   unsigned sidebar_height           = video_height
         - ozone->dimensions.header_height
         - ozone->dimensions.sidebar_gradient_height * 2
         - ozone->dimensions.footer_height;
   unsigned x_position               = video_width
         - (unsigned)ozone->animations.thumbnail_bar_position;
   int thumbnail_x_position          = x_position
         + ozone->dimensions.sidebar_entry_icon_padding;
   unsigned thumbnail_height         = (video_height
         - ozone->dimensions.header_height
         - ozone->dimensions.spacer_2px
         - ozone->dimensions.footer_height
         - (ozone->dimensions.sidebar_entry_icon_padding * 3)) / 2;
   float scale_factor                = ozone->last_scale_factor;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;

   /* Background */
   if (thumbnail_height)
   {
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x_position,
            ozone->dimensions.header_height,
            VIDEO_SCALE_PACK((unsigned)ozone->animations.thumbnail_bar_position,
                  ozone->dimensions.sidebar_gradient_height),
            video_dims,
            ozone->sidebar_top_gradient,
            NULL);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x_position,
            ozone->dimensions.header_height
                  + ozone->dimensions.sidebar_gradient_height,
            VIDEO_SCALE_PACK((unsigned)ozone->animations.thumbnail_bar_position,
                  sidebar_height),
            video_dims,
            ozone->sidebar_background,
            NULL);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x_position,
            video_height
                  - ozone->dimensions.footer_height
                  - ozone->dimensions.sidebar_gradient_height,
            VIDEO_SCALE_PACK((unsigned)ozone->animations.thumbnail_bar_position,
                  ozone->dimensions.sidebar_gradient_height),
            video_dims,
            ozone->sidebar_bottom_gradient,
            NULL);
   }

   if (menu_media_view(&ozone->media)->settings_preview)
   {
      gfx_thumbnail_t *preview = ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         ? &ozone->thumbnails.right : &ozone->thumbnails.left;
      gfx_thumbnail_draw_shader(userdata, video_dims, preview,
            (float)thumbnail_x_position,
            (float)(ozone->dimensions.header_height + ozone->dimensions.sidebar_gradient_height),
            VIDEO_SCALE_PACK(thumbnail_width, sidebar_height),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
      return;
   }

   if (ozone->shader_parameters)
   {
      gfx_thumbnail_draw_game_preview(video_dims, thumbnail_x_position,
            ozone->dimensions.header_height + ozone->dimensions.sidebar_gradient_height,
            VIDEO_SCALE_PACK(thumbnail_width, sidebar_height));
      return;
   }

   /* Thumbnails */
   show_right_thumbnail =
         !cover_details
         && (ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_MISSING)
         && gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT);
   show_left_thumbnail  =
         (ozone->thumbnails.left.status != GFX_THUMBNAIL_STATUS_MISSING)
         && gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT);

   /* Special "viewer" mode for savestate thumbnails */
   if (     ((ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR) && *ozone->savestate_thumbnail_file_path)
         || (ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
   {
      ozone->flags2                  |= OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
      show_bg_only                    = ozone->thumbnails.savestate.flags & GFX_THUMB_FLAG_BG_ONLY;
      show_left_thumbnail             = false;
      show_right_thumbnail            =
               ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_AVAILABLE
            || ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_PENDING;
   }
   else if (!cover_details && !(ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR))
      return;
   else if (ozone->flags & OZONE_FLAG_NO_THUMBNAIL_AVAILABLE)
   {
      /* Remove useless re-blinking of "No thumbnail available" */
      if (show_right_thumbnail && ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
         show_right_thumbnail = false;
      if (show_left_thumbnail && ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
         show_left_thumbnail  = false;
   }

   /* Top row
    * > Displays one item, with the following order
    *   of preference:
    *   1) Right thumbnail, if available
    *   2) Left thumbnail, if available
    *   3) 'No thumbnail available' message */

   /* > If this entry is associated with the image viewer
    *   core, there can be only one thumbnail and no
    *   content metadata -> centre image vertically */
   if (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER)
   {
      right_thumbnail_y_position = ozone->dimensions.header_height
            + (thumbnail_height / 2)
            + (int)(1.5f * (float)ozone->dimensions.sidebar_entry_icon_padding);

      right_thumbnail_alignment  = GFX_THUMBNAIL_ALIGN_CENTRE;
      /* Direct launch opens the left slot before the browser has
       * populated the right one. Keep drawing that same player. */
      if (((ozone->flags & OZONE_FLAG_IS_FILE_LIST) || ozone->thumbnails.left.http_movie)
            && ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE
            && ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         top_thumbnail = &ozone->thumbnails.left;
         show_right_thumbnail = show_right_thumbnail || show_left_thumbnail;
      }
      show_left_thumbnail        = false;

      if (thumbnail_height > thumbnail_width)
      {
         thumbnail_height /= 2;
         right_thumbnail_y_position += thumbnail_height / 2;
      }
   }
   else
   {
      right_thumbnail_y_position = ozone->dimensions.header_height
            + ozone->dimensions.spacer_1px
            + ozone->dimensions.sidebar_entry_icon_padding;

      right_thumbnail_alignment  = GFX_THUMBNAIL_ALIGN_BOTTOM;
   }

   /* If this entry is associated with the image viewer
    * and no thumbnails are available, show a centred
    * message and return immediately */
   if (     (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER)
         && (!show_right_thumbnail && !show_left_thumbnail))
   {
      float background_color[16] = {
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
      };

      /* Darken background */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            thumbnail_x_position,
            right_thumbnail_y_position,
            VIDEO_SCALE_PACK(thumbnail_width, thumbnail_height),
            video_dims,
            background_color,
            NULL);

      if (show_bg_only)
         return;

      ozone_draw_no_thumbnail_available(
            ozone,
            p_disp,
            userdata,
            video_dims,
            thumbnail_x_position,
            right_thumbnail_y_position,
            thumbnail_width,
            thumbnail_height,
            NULL,
            mymat);
      return;
   }

   /* > If we have a right thumbnail, show it */
   if (show_right_thumbnail)
   {
      if (thumbnail_background)
      {
         float background_color[16] = {
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
         };

         right_thumbnail_alignment = GFX_THUMBNAIL_ALIGN_CENTRE;

         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               thumbnail_x_position,
               right_thumbnail_y_position,
               VIDEO_SCALE_PACK(thumbnail_width, thumbnail_height),
               video_dims,
               background_color,
               NULL);
      }

      gfx_thumbnail_draw(
            userdata,
            video_dims,
            (ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_AVAILABLE ||
             ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_PENDING)
                  ? &ozone->thumbnails.savestate
                  : top_thumbnail,
            (float)thumbnail_x_position,
            (float)right_thumbnail_y_position,
            VIDEO_SCALE_PACK(thumbnail_width, thumbnail_height),
            right_thumbnail_alignment,
            1.0f,
            1.0f,
            NULL);
      ozone->flags &= ~OZONE_FLAG_NO_THUMBNAIL_AVAILABLE;
   }
   /* > If we have neither a right thumbnail nor
    *   a left thumbnail to show in its place,
    *   display 'no thumbnail available' message */
   else if (!show_left_thumbnail && !cover_details)
   {
      ozone_draw_no_thumbnail_available(
            ozone,
            p_disp,
            userdata,
            video_dims,
            thumbnail_x_position,
            right_thumbnail_y_position + thumbnail_height,
            thumbnail_width,
            thumbnail_height,
            NULL,
            mymat);
   }

   /* Bottom row
    * > Displays one item, with the following order
    *   of preference:
    *   1) Left thumbnail, if available
    *      *and*
    *      right thumbnail has been placed in the top row
    *      *and*
    *      content metadata override is not enabled
    *   2) Content metadata */

   /* > Get baseline 'start' position of bottom row */
   bottom_row_y_position = ozone->dimensions.header_height
         + ozone->dimensions.spacer_1px
         + thumbnail_height
         + (ozone->dimensions.sidebar_entry_icon_padding * 2);
   if (cover_details && !show_left_thumbnail)
      bottom_row_y_position = right_thumbnail_y_position;

   /* > If we have a left thumbnail, show it */
   if (show_left_thumbnail)
   {
      float left_thumbnail_alpha;

      /* Normally a right thumbnail will be shown
       * in the top row - if so, left thumbnail
       * goes at the bottom */
      if (show_right_thumbnail)
      {
         left_thumbnail_y_position = bottom_row_y_position;
         left_thumbnail_alignment  = GFX_THUMBNAIL_ALIGN_TOP;
         /* In this case, thumbnail opacity is dependent
          * upon the content metadata override
          * > i.e. Need to handle fade in/out animations
          *   and set opacity to zero when override
          *   is fully active */
         left_thumbnail_alpha      = ozone->animations.left_thumbnail_alpha;
      }
      /* If right thumbnail is missing, shift left
       * thumbnail up to the top row */
      else
      {
         left_thumbnail_y_position = right_thumbnail_y_position;
         left_thumbnail_alignment  = right_thumbnail_alignment;
         /* In this case, there is no dependence on content
          * metadata - thumbnail is always shown at full
          * opacity */
         left_thumbnail_alpha      = 1.0f;
      }

      if (thumbnail_background)
      {
         float background_color[16] = {
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 1.0f,
         };

         background_color[3]  =
         background_color[7]  =
         background_color[11] =
         background_color[15] = left_thumbnail_alpha;

         left_thumbnail_alignment = GFX_THUMBNAIL_ALIGN_CENTRE;

         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               thumbnail_x_position,
               left_thumbnail_y_position,
               VIDEO_SCALE_PACK(thumbnail_width, thumbnail_height),
               video_dims,
               background_color,
               NULL);
      }

      /* Note: This is a NOOP when alpha is zero
       * (i.e. no performance impact when content
       * metadata override is fully active) */
      gfx_thumbnail_draw(
            userdata,
            video_dims,
            &ozone->thumbnails.left,
            (float)thumbnail_x_position,
            (float)left_thumbnail_y_position,
            VIDEO_SCALE_PACK(thumbnail_width, thumbnail_height),
            left_thumbnail_alignment,
            left_thumbnail_alpha,
            1.0f,
            NULL);
      ozone->flags &= ~OZONE_FLAG_NO_THUMBNAIL_AVAILABLE;
   }

   /* > Display content metadata in the bottom
    *   row if:
    *   - This is *not* image viewer content
    *     *and*
    *   - There is no left thumbnail
    *     *or*
    *     left thumbnail has been shifted to
    *     the top row
    *     *or*
    *     content metadata override is enabled
    *     (i.e. fade in, fade out, or fully
    *     active) */
   if (   (!(ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
       && (!show_left_thumbnail || !show_right_thumbnail || (ozone->animations.left_thumbnail_alpha < 1.0f)))
   {
      char ticker_buf[NAME_MAX_LENGTH];
      gfx_animation_ctx_ticker_t ticker;
      gfx_animation_ctx_ticker_smooth_t ticker_smooth;
      unsigned ticker_x_offset               = 0;
      bool scroll_content_metadata           = ((video_info->menu.flags & VIDEO_MENU_FLAG_OZONE_SCROLL_CONTENT_METADATA) ? true : false);
      bool use_smooth_ticker                 = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
      enum gfx_animation_ticker_type
            menu_ticker_type                 = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
      bool show_entry_idx                    = ((video_info->menu.flags & VIDEO_MENU_FLAG_PLAYLIST_SHOW_ENTRY_IDX) ? true : false);
      bool show_entry_core                   = (!(ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST));
      bool show_entry_playtime               = (!(ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST));
      bool show_entry_last_played            = (!(ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST));
      unsigned y                             = (unsigned)bottom_row_y_position;
      unsigned separator_padding             = ozone->dimensions.sidebar_entry_icon_padding * 2;
      unsigned column_x                      = x_position + separator_padding;
      bool metadata_override_enabled         =
            show_left_thumbnail && show_right_thumbnail && (ozone->animations.left_thumbnail_alpha < 1.0f);
      float metadata_alpha                   = metadata_override_enabled
            ? (1.0f - ozone->animations.left_thumbnail_alpha)
            : 1.0f;
      uint32_t text_color                    = COLOR_TEXT_ALPHA(
            ozone->theme->text_rgba, (uint32_t)(metadata_alpha * 255.0f));

      if (scroll_content_metadata)
      {
         /* Initial ticker configuration */
         if (use_smooth_ticker)
         {
            ticker_smooth.idx                = p_anim->ticker_pixel_idx;
            ticker_smooth.font_scale         = 1.0f;
            ticker_smooth.type_enum          = menu_ticker_type;
            ticker_smooth.spacer             = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
            ticker_smooth.x_offset           = &ticker_x_offset;
            ticker_smooth.dst_str_width      = NULL;

            ticker_smooth.font               = ozone->fonts.footer.font;
            ticker_smooth.selected           = true;
            ticker_smooth.field_width        = sidebar_width - (separator_padding * 2);
            ticker_smooth.dst_str            = ticker_buf;
            ticker_smooth.dst_str_len        = sizeof(ticker_buf);
         }
         else
         {
            ticker.idx                       = p_anim->ticker_idx;
            ticker.type_enum                 = menu_ticker_type;
            ticker.spacer                    = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;

            ticker.selected                  = true;
            ticker.len                       = (sidebar_width - (separator_padding * 2)) / ozone->fonts.footer.glyph_width;
            ticker.s                         = ticker_buf;
            ticker.s_len                     = sizeof(ticker_buf);
         }
      }

      /* Content metadata */

      /* Separator */
      gfx_display_set_alpha(ozone->theme_dynamic.entries_border, metadata_alpha);

      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x_position + separator_padding,
            y,
            VIDEO_SCALE_PACK(sidebar_width - separator_padding * 2,
                  ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme_dynamic.entries_border,
            NULL);

      y += 18 * scale_factor;

      if (scroll_content_metadata)
      {
         const char *fields[4];
         unsigned count = 0;
         unsigned field;
         if (show_entry_idx)
            fields[count++] = ozone->selection_entry_enumeration;
         if (show_entry_core)
            fields[count++] = ozone->selection_core_name;
         if (show_entry_playtime)
            fields[count++] = ozone->selection_playtime;
         if (show_entry_last_played)
            fields[count++] = ozone->selection_lastplayed;

         for (field = 0; field < count; field++)
         {
            const char *text;
            ticker_buf[0] = '\0';
            if (use_smooth_ticker)
            {
               ticker_smooth.src_str = fields[field];
               gfx_animation_ticker_smooth_view(&ticker_smooth, &text);
            }
            else
            {
               ticker.str = fields[field];
               gfx_animation_ticker_view(&ticker, &text);
            }

            ozone_content_metadata_line(video_dims, ozone, &y,
                  ticker_x_offset + column_x, text, text_color, 1);
         }
      }
      else
      {
         /* Entry enumeration */
         if (show_entry_idx)
            ozone_content_metadata_line(
                  video_dims,
                  ozone,
                  &y,
                  column_x,
                  ozone->selection_entry_enumeration,
                  text_color,
                  ozone_count_lines(ozone->selection_entry_enumeration));

         /* Core association */
         if (show_entry_core)
            ozone_content_metadata_line(
                  video_dims,
                  ozone,
                  &y,
                  column_x,
                  ozone->selection_core_name,
                  text_color,
                  ozone->selection_core_name_lines);

         /* Playtime */
         if (show_entry_playtime)
            ozone_content_metadata_line(
                  video_dims,
                  ozone,
                  &y,
                  column_x,
                  ozone->selection_playtime,
                  text_color,
                  ozone_count_lines(ozone->selection_playtime));

         /* Last played */
         if (show_entry_last_played)
            ozone_content_metadata_line(
                  video_dims,
                  ozone,
                  &y,
                  column_x,
                  ozone->selection_lastplayed,
                  text_color,
                  ozone->selection_lastplayed_lines);
      }

      /* If metadata override is active, display an
       * icon to notify that a left thumbnail image
       * is available */
      if (metadata_override_enabled)
      {
         float         *col = ozone->theme_dynamic.entries_icon;
         /* Icon should be small and unobtrusive
          * > Make it 80% of the normal entry icon size */
         unsigned icon_size = (unsigned)((float)ozone->dimensions.sidebar_entry_icon_size * 0.8f);

         /* > Set its opacity to a maximum of 80% */
         gfx_display_set_alpha(ozone->theme_dynamic.entries_icon, metadata_alpha * 0.8f);

         if (dispctx)
         {
            /* Draw icon in the bottom right corner of
             * the thumbnail bar */
            gfx_display_blend_begin(dispctx, userdata);
            if (dispctx->draw)
               ozone_draw_icon(
                     p_disp,
                     userdata,
                     video_dims,
                     icon_size,
                     icon_size,
                     GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE]),
                     x_position + sidebar_width - separator_padding - icon_size,
                     video_height - ozone->dimensions.footer_height - ozone->dimensions.sidebar_entry_icon_padding - icon_size,
                     0.0f,
                     1.0f,
                     col,
                     mymat);
            gfx_display_blend_end(dispctx, userdata);
         }
      }
   }
}

OZONE_NOINLINE static void ozone_draw_backdrop(
      void *userdata,
      void *disp_data,
      unsigned video_dims,
      float opacity)
{
   /* Dim the live menu directly, following the dialog fade. */
   float dim[16] = COLOR_HEX_TO_FLOAT(0x000000, 0.25f);
   gfx_display_set_alpha(dim, 0.25f * opacity);
   gfx_display_draw_quad((gfx_display_t*)disp_data, userdata, video_dims,
         0, 0, video_dims, video_dims, dim, NULL);
}

OZONE_NOINLINE static void ozone_draw_osk(
      ozone_handle_t *ozone,
      void *userdata,
      void *disp_userdata,
      unsigned video_dims,
      const char *label, const char *str)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   char message[2048];
   gfx_display_t *p_disp          = (gfx_display_t*)disp_userdata;
   size_t line_cursor             = 0;
   const char *line_text          = input_driver_keyboard_line_view(&line_cursor);
   struct menu_state *menu_st     = menu_state_get_ptr();
   const char *text               = str;
   unsigned text_color            = 0xffffffff;
   float ozone_osk_backdrop[16] = {
      0.10, 0.10, 0.10, 1.00,
      0.10, 0.10, 0.10, 1.00,
      0.10, 0.10, 0.10, 1.00,
      0.10, 0.10, 0.10, 1.00,
   };
   unsigned i                     = 0;
   static retro_time_t last_time  = 0;
   unsigned list_size             = 0;
   float scale_factor             = ozone->last_scale_factor;
   unsigned margin                = 100 * scale_factor;
   unsigned padding               = 20 * scale_factor;
   unsigned bottom_end            = video_height / 2;
   unsigned y_offset              = 0;
   bool draw_placeholder          = !str || !*str;
   unsigned kb_state              = input_driver_keyboard_line_state();
   bool text_selected             = (kb_state & INPUT_KEYBOARD_LINE_SELECTED) != 0;
   float selection_color[16];
   unsigned cursor_line           = 0;
   size_t cursor_col              = 0;
   size_t text_len;
   int cursor_x                   = -2;
   retro_time_t current_time      = menu_driver_get_current_time();
   char *line                     = NULL;
   char *next                     = NULL;

   if (current_time - last_time >= INTERVAL_OSK_CURSOR)
   {
      if (ozone->flags & OZONE_FLAG_OSK_CURSOR)
         ozone->flags            &= ~OZONE_FLAG_OSK_CURSOR;
      else
         ozone->flags            |=  OZONE_FLAG_OSK_CURSOR;
      last_time                   = current_time;
   }

   /* Border */
   /* Top */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         margin,
         margin,
         VIDEO_SCALE_PACK(video_width - (margin * 2),
               ozone->dimensions.spacer_1px),
         video_dims,
         ozone->theme->entries_border,
         NULL);

   /* Bottom */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         margin,
         bottom_end - margin,
         VIDEO_SCALE_PACK(video_width - (margin * 2),
               ozone->dimensions.spacer_1px),
         video_dims,
         ozone->theme->entries_border,
         NULL);

   /* Left */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         margin,
         margin,
         VIDEO_SCALE_PACK(ozone->dimensions.spacer_1px,
               bottom_end - (margin * 2)),
         video_dims,
         ozone->theme->entries_border,
         NULL);

   /* Right */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         video_width - margin,
         margin,
         VIDEO_SCALE_PACK(ozone->dimensions.spacer_1px,
               bottom_end - (margin * 2)),
         video_dims,
         ozone->theme->entries_border,
         NULL);

   /* Keyboard background */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         margin + ozone->dimensions.spacer_1px,
         margin + ozone->dimensions.spacer_1px,
         VIDEO_SCALE_PACK(
            video_width - (margin * 2) - ozone->dimensions.spacer_2px,
            bottom_end - (margin * 2) - ozone->dimensions.spacer_2px),
         video_dims,
         ozone_osk_backdrop,
         NULL);

   /* Placeholder & text */
   if (draw_placeholder)
   {
      text        = label;
      text_color  = ozone_theme_light.text_sublabel_rgba;
   }

   if (input_driver_keyboard_textbox_focus())
   {
      float cursor_color[16];
      int cursor_s = ozone->dimensions.spacer_5px;
      int cursor_x = margin;
      int cursor_y = margin;
      int cursor_w = video_width - (margin * 2);
      int cursor_h = bottom_end - (margin * 2);
      unsigned j;

      memcpy(cursor_color, ozone->theme_dynamic.cursor_border, sizeof(cursor_color));
      gfx_display_set_alpha(cursor_color, 1.0f);

      for (j = 0; j < 4; j++)
      {
         int rect_x = (j == 3) ? cursor_x + cursor_w - cursor_s : cursor_x;
         int rect_y = (j == 1) ? cursor_y + cursor_h - cursor_s : cursor_y;
         int rect_w = (j < 2) ? cursor_w : cursor_s;
         int rect_h = (j < 2) ? cursor_s : cursor_h;

         gfx_display_draw_quad(
            p_disp, 
            userdata, 
            video_dims,
            rect_x, 
            rect_y, 
            VIDEO_SCALE_PACK(rect_w, rect_h),
            video_dims, 
            cursor_color, 
            NULL);
      }
   }

   if (!draw_placeholder && line_text)
   {
      const char *head = line_text;
      char *nl;
      size_t ptr = line_cursor;
      size_t wrapped_len;

      if (ptr >= sizeof(ozone->osk_head))
         ptr = sizeof(ozone->osk_head) - 1;

      /* The wrap reads to a terminator: the line's own where the caret
       * is at its end, else a copy cut at the caret. Wrapped where the
       * whole text goes next. */
      if (line_text[ptr])
      {
         memcpy(ozone->osk_head, line_text, ptr);
         ozone->osk_head[ptr] = '\0';
         head = ozone->osk_head;
      }
      message[0]  = '\0';
      wrapped_len = (ozone->word_wrap)(message,
            sizeof(message),
            head,
            ptr,
            (video_width - (margin * 2) - (padding * 2)) / ozone->fonts.entries_label.glyph_width,
            ozone->fonts.entries_label.wideglyph_width,
            0);

      /* The caret's line and column in one walk of the wrap */
      line = message;
      while ((nl = (char*)memchr(line, '\n',
                  wrapped_len - (size_t)(line - message))))
      {
         cursor_line++;
         line = nl + 1;
      }
      cursor_col  = wrapped_len - (size_t)(line - message);
      cursor_x    = font_driver_get_message_width(ozone->fonts.entries_label.font, line, cursor_col, 1.0f);
   }

   /* The wrap takes only what fits: show that much of a longer text */
   text_len   = strlen(text);
   if (text_len >= sizeof(ozone->osk_head))
   {
      text_len = sizeof(ozone->osk_head) - 1;
      while (text_len && ((unsigned char)text[text_len] & 0xC0) == 0x80)
         text_len--;
      memcpy(ozone->osk_head, text, text_len);
      ozone->osk_head[text_len] = '\0';
      text     = ozone->osk_head;
   }
   message[0] = '\0';
   (ozone->word_wrap)(message,
         sizeof(message),
         text,
         text_len,
         (video_width - (margin * 2) - (padding * 2)) / ozone->fonts.entries_label.glyph_width,
         ozone->fonts.entries_label.wideglyph_width,
         0);

   list_size = string_count_occurrences_single_character(message, '\n');
   list_size = (list_size) ? list_size : 1;
   if (cursor_line >= list_size)
      cursor_line = list_size - 1;

   memcpy(selection_color, ozone->theme_dynamic.cursor_border, sizeof(selection_color));
   gfx_display_set_alpha(selection_color, 0.35f);

   for (line = message; line; line = next ? next + 1 : NULL)
   {
      size_t _len;

      next  = strchr(line, '\n');
      _len  = next ? (size_t)(next - line) : strlen(line);

      if (_len == 0 && !next)
         break;

      /* Drawn where it was wrapped */
      if (next)
         *next = '\0';

      if (text_selected && !draw_placeholder && _len)
         gfx_display_draw_quad(p_disp, userdata, video_dims,
               margin + (padding * 2),
               margin + padding + y_offset
                     + ozone->fonts.entries_label.line_height
                     - ozone->fonts.entries_label.line_ascender,
               VIDEO_SCALE_PACK(font_driver_get_message_width(
                     ozone->fonts.entries_label.font, line, _len, 1.0f),
                     ozone->fonts.entries_label.line_ascender),
               video_dims, selection_color, NULL);

      gfx_display_draw_text(
            ozone->fonts.entries_label.font,
            line,
            margin
                  + (padding * 2),
            margin
                  + padding
                  + y_offset
                  + ozone->fonts.entries_label.line_height,
            video_dims,
            text_color,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

      /* Cursor/caret: among Hebrew or Arabic, where it lands as drawn */
      if (!text_selected && (i == cursor_line)
            && (ozone->flags & OZONE_FLAG_OSK_CURSOR))
      {
         if (kb_state & INPUT_KEYBOARD_LINE_RTL)
            cursor_x = font_driver_get_caret_x(
                  ozone->fonts.entries_label.font, line, _len,
                  cursor_col, 1.0f);
         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               margin
                     + (padding * 2)
                     + cursor_x,
               margin
                     + padding
                     + y_offset
                     + ozone->fonts.entries_label.line_height
                     - ozone->fonts.entries_label.line_ascender
                     + ozone->dimensions.spacer_3px,
               VIDEO_SCALE_PACK(ozone->dimensions.spacer_1px,
                     ozone->fonts.entries_label.line_ascender),
               video_dims,
               ozone->pure_white,
               NULL);
      }

      if (i != list_size - 1)
         y_offset += (ozone->fonts.entries_label.line_height * 2) * scale_factor;

      i++;
   }

   /* Keyboard */
   {
      uintptr_t cursor_texture = ozone->theme->name
            ? GFX_SURFACE_HANDLE(ozone->theme->textures[OZONE_THEME_TEXTURE_CURSOR_STATIC])
            : 0;
      if (!cursor_texture)
         cursor_texture = GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_CURSOR_BORDER]);
      gfx_display_draw_keyboard(
            p_disp,
            userdata,
            video_dims,
            cursor_texture,
            ozone->fonts.entries_label.font,
            menu_st->osk_grid,
            input_driver_keyboard_textbox_focus() ? 44 : menu_st->osk_ptr,
            ozone->theme->text_rgba);
   }
}

static bool ozone_osk_pointer_over_textbox(
      void *data,
      int x,
      int y,
      unsigned dims)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;

   if (ozone && menu_input_dialog_get_display_kb())
   {
      unsigned margin     = 75 * ozone->last_scale_factor;
      unsigned bottom_end = VIDEO_SCALE_H(dims) / 2;

      if (     VIDEO_SCALE_W(dims) > (margin * 2)
            && bottom_end > (margin * 2)
            && (unsigned)x > margin
            && (unsigned)x < VIDEO_SCALE_W(dims) - margin
            && (unsigned)y > margin
            && (unsigned)y < bottom_end - margin)
         return true;
   }

   return false;
}

/* A confirm box's height with n lines of text and actions_h of
 * buttons; *text_h gets its height without the buttons */
static unsigned ozone_confirm_box_h(float line_height, float scale_factor,
      unsigned n, int actions_h, unsigned *text_h)
{
   unsigned h = line_height * (n + 2) + (unsigned)(25 * scale_factor);
   if (text_h)
      *text_h = h;
   h = MAX(h, (unsigned)(300 * scale_factor)) + actions_h;
   return h;
}

/* The heading's rule and the firmware box's path underlines, gathered
 * into one strip ahead of the text; left is the text's left edge */
static void ozone_draw_messagebox_rules(ozone_handle_t *ozone,
      struct menu_state *menu_st, gfx_display_t *p_disp, void *userdata,
      unsigned video_dims, const font_data_impl_t *font_data,
      char **lines, unsigned line_count, unsigned rule_line, bool add_row,
      int left, int y, int longest_width, float line_height)
{
   unsigned i;
   unsigned firmware_line_state = 0;
   uint32_t text_rgba           = COLOR_TEXT_ALPHA(ozone->theme->text_rgba,
         (uint32_t)(ozone->animations.messagebox_alpha * 255.0f));

   for (i = 0; i < line_count; i++)
   {
      unsigned row = (add_row && i >= rule_line) ? i + 1 : i;
      menu_dialog_draw_path_underline(menu_st, &firmware_line_state,
            lines[i], font_data->font, p_disp, userdata, video_dims,
            left, y + (row * line_height) + font_data->line_ascender,
            text_rgba);
   }

   if (rule_line)
   {
      float rule[16];
      memcpy(rule, ozone->theme->header_footer_separator, sizeof(rule));
      gfx_display_set_alpha(rule, ozone->animations.messagebox_alpha);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            left,
            y + (int)((rule_line + 0.5f) * line_height)
               - ozone->dimensions.spacer_1px / 2,
            VIDEO_SCALE_PACK((unsigned)longest_width,
               ozone->dimensions.spacer_1px),
            video_dims,
            rule,
            NULL);
   }
}

/* The profile text and its positional fallback come from one bind
 * resolution. A shortcut without a pad position keeps just the action
 * caption when its name cannot be drawn. */
static unsigned ozone_button_icon(ozone_handle_t *ozone, menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata, float top,
      enum menu_action action, unsigned dims, float size, float x, float y)
{
   static const uint16_t textures[] = MENU_BUTTON_TEXTURES(
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_, OZONE_ENTRIES_ICONS_TEXTURE_LAST);
   return menu_button_draw_legend(batch, display, userdata, ozone->fonts.footer.font, action, top,
         x, y, size, dims, ozone->theme->text_rgba, textures);
}

OZONE_NOINLINE static void ozone_draw_messagebox(
      ozone_handle_t *ozone,
      const video_frame_info_t *video_info,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      const char *message,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   int x, y;
   /* Wrapped where it is kept; a text too long to be kept with it only
    * borrows the room */
   char *wrapped_message      = ozone->box_wrap.wrapped;
   char **lines               = ozone->box_wrap.lines;
   size_t *line_lengths       = ozone->box_wrap.line_lengths;
   size_t msg_len;
   unsigned columns;
   bool keep_wrap             = false;
   int longest_width          = 0;
   int usable_width           = 0;
   float scale_factor         = 0.0f;
   float line_height          = 0;
   unsigned i                 = 0;
   unsigned line_count        = 0;
   unsigned y_position        = 0;
   unsigned width             = video_width;
   unsigned height            = video_height;
   const font_data_impl_t *font_data = &ozone->fonts.entries_label;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool landscape             = video_width >= video_height;
   menu_dialog_buttons_t buttons;
   int panel_w                = 0;
   int row_y                  = 0;
   int actions_h              = 0;
   int action_h               = 0;
   bool stacked               = false;
   unsigned rule_line         = 0;
   uint32_t text_rgba;
   size_t wrapped_len         = 0;
   bool add_row               = false;
   bool heading;
   gfx_display_ctx_driver_t
         *dispctx             = p_disp->dispctx;
   char *line;
   size_t remaining;

   menu_dialog_get_buttons(menu_st, &buttons);

   /* Sanity check */
   if ((!message || !*message) || !font_data->font)
      return;

   msg_len                  = strlen(message);
   heading                  = menu_st->dialog_st.heading;
   scale_factor             = ozone->last_scale_factor;
   line_height              = font_data->line_height * 1.20f;
   usable_width             = (int)width - ((landscape ? 200 : 100) * scale_factor);
   if (usable_width < 1)
      usable_width = width;

   columns                  = (unsigned)(usable_width
         / (int)font_data->glyph_width);

   /* The box's text is wrapped and measured again only when it or the
    * font changes */
   if (msg_len < sizeof(ozone->box_wrap.text))
   {
      keep_wrap       = true;
      if (     ozone->box_wrap.len             == msg_len
            && ozone->box_wrap.font            == font_data->font
            && ozone->box_wrap.font_generation
               == font_data->metrics_generation
            && ozone->box_wrap.columns         == columns
            && ozone->box_wrap.wideglyph_width == font_data->wideglyph_width
            && ozone->box_wrap.heading         == heading
            && !memcmp(ozone->box_wrap.text, message, msg_len))
      {
         line_count    = ozone->box_wrap.line_count;
         rule_line     = ozone->box_wrap.rule_line;
         longest_width = ozone->box_wrap.longest_width;
      }
   }

   if (!line_count)
   {
      ozone->box_wrap.len = 0;
      *wrapped_message    = '\0';
      /* Split message into lines */
      remaining = (ozone->word_wrap)(
            wrapped_message,
            MENU_LABEL_MAX_LENGTH,
            message,
            msg_len,
            columns,
            font_data->wideglyph_width,
            0);
      wrapped_len = remaining;

      line = wrapped_message;
      while (line && *line && line_count < 256)
      {
         char *next = (char*)memchr(line, '\n', remaining);
         if (next)
         {
            *next                    = '\0';
            line_lengths[line_count] = (size_t)(next - line);
            remaining               -= (size_t)(next - line + 1);
            next++;
         }
         else
            line_lengths[line_count] = remaining;
         lines[line_count++] = line;
         line = next;
      }

      if (line_count == 0)
         return;

      if (heading)
         rule_line = menu_dialog_rule_line(message, wrapped_message,
               wrapped_len, line_count);

      /* Find the longest line width */
      for (i = 0; i < line_count; i++)
      {
         const char *msg = lines[i];
         if (msg && *msg)
         {
            int msg_width = font_driver_get_message_width(font_data->font, msg, line_lengths[i], 1.0f);
            if (msg_width > longest_width)
               longest_width = msg_width;
         }
      }

      if (keep_wrap)
      {
         memcpy(ozone->box_wrap.text, message, msg_len);
         ozone->box_wrap.font            = font_data->font;
         ozone->box_wrap.font_generation = font_data->metrics_generation;
         ozone->box_wrap.columns         = columns;
         ozone->box_wrap.wideglyph_width = font_data->wideglyph_width;
         ozone->box_wrap.heading         = heading;
         ozone->box_wrap.line_count      = line_count;
         ozone->box_wrap.rule_line       = rule_line;
         ozone->box_wrap.longest_width   = longest_width;
         ozone->box_wrap.len             = msg_len;
      }
   }

   y_position       = height / 2;
   if (menu_input_dialog_get_display_kb())
      y_position    = height / 4;

   x                = width  / 2;

   if (buttons.count)
   {
      const int *labels = menu_dialog_label_widths(&ozone->label_widths,
            &buttons, font_data->font, (float)line_height);
      int margin        = 2 * (int)(50 * scale_factor);
      int widest        = 0;
      unsigned b;
      for (b = 0; b < buttons.count; b++)
         widest = MAX(widest, labels[b]);
      widest += (int)(40 * scale_factor);
      stacked = widest > (int)width / (int)buttons.count;
      panel_w = MAX((int)width * 9 / 16, longest_width + margin);
      panel_w = MAX(panel_w, widest * (stacked ? 1 : (int)buttons.count));
      panel_w = MIN(panel_w, (int)width);
      /* Centre the measured block, retaining left-aligned lines. */
      longest_width = MIN(longest_width, MAX(1, panel_w - margin));
      action_h = MIN((int)(110 * scale_factor),
            (int)height / (stacked ? (int)buttons.count + 2 : 3));
      action_h = MAX(1, action_h);
      actions_h = action_h * (stacked ? (int)buttons.count : 1);
   }

   /* The heading's rule, in the blank line under it or in a row added
    * there, only while the box fits the screen with it */
   if (rule_line)
   {
      bool blank = rule_line < line_count && !line_lengths[rule_line];
      if (     buttons.count
            && (     ozone->flags  & OZONE_FLAG_HAS_ALL_ASSETS
                  || ozone->flags2 & OZONE_FLAG2_IGNORE_MISSING_ASSETS)
            && ozone_confirm_box_h(line_height, scale_factor,
                  line_count + !blank, actions_h,
                  NULL) > height)
         rule_line = 0;
      add_row = rule_line && !blank;
   }

   y                = (int)(y_position
         - ((line_count + add_row) * line_height) / 2);

   gfx_display_set_alpha(ozone->theme_dynamic.message_background, ozone->animations.messagebox_alpha);

   /* Avoid drawing a black box if there's no assets */
   if (ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS || ozone->flags2 & OZONE_FLAG2_IGNORE_MISSING_ASSETS)
   {
      /* Note: The fact that we use a texture slice here
       * makes things very messy
       * > The actual size and offset of a texture slice
       *   is quite 'loose', and depends upon source image
       *   size, draw size and scale factor... */
      unsigned slice_margin = 50 * scale_factor;
      unsigned slice_new_w  = buttons.count ? (unsigned)panel_w
            : longest_width + (slice_margin * 2);
      unsigned slice_new_h;
      unsigned box_h        = ozone_confirm_box_h(line_height, scale_factor,
            line_count + add_row, actions_h,
            &slice_new_h);
      /* The edge of dialog-slice.png, which is square */
      unsigned slice_size   = 256;
      int slice_x           = (int)x - (int)slice_new_w / 2;
      int slice_y           = y - line_height - (slice_margin / 4)
            + ((slice_new_h >= slice_size)
                  ? (16.0f * scale_factor)
                  : (16.0f * ((float)slice_new_h / (float)slice_size)));

      if (buttons.count)
      {
         int body_h;
         int box_top;
         slice_new_h = MIN(box_h, height);
         box_top     = MAX(0, (int)y_position - (int)slice_new_h / 2);
         slice_y     = box_top + (int)(16 * scale_factor);
         body_h      = (int)slice_new_h - actions_h;
         row_y       = box_top + body_h;
         y           = box_top + MAX(0, (body_h -
               (int)((line_count + add_row) * line_height)) / 2);
         if (box_h > height)
         {
            unsigned all = line_count;
            while (line_count && y + line_count * line_height > row_y)
               line_count--;
            /* Only whole paragraphs: back to the blank line above the
             * cut, or the first paragraph cut short with "..." */
            if (line_count < all && line_lengths[line_count])
            {
               unsigned keep = line_count;
               while (keep && line_lengths[keep - 1])
                  keep--;
               if (keep > 1)
                  line_count = keep - 1;
               else if (line_count)
               {
                  char *s    = lines[line_count - 1];
                  size_t len = line_lengths[line_count - 1];
                  int dots_w = font_driver_get_message_width(
                        font_data->font, "...", 3, 1.0f);
                  /* The kept lines are cut: wrap again next frame */
                  ozone->box_wrap.len = 0;
                  while (len && font_driver_get_message_width(
                        font_data->font, s, len, 1.0f) + dots_w
                        > longest_width)
                  {
                     len--;
                     while (len && (s[len] & 0xC0) == 0x80)
                        len--;
                  }
                  while (len && s[len - 1] == ' ')
                     len--;
                  if ((size_t)(s - wrapped_message) + len + 4
                        <= MENU_LABEL_MAX_LENGTH)
                  {
                     memcpy(s + len, "...", 4);
                     line_lengths[line_count - 1] = len + 3;
                  }
               }
            }
         }
      }

      gfx_display_blend_begin(dispctx, userdata);

      gfx_display_draw_texture_slice(
            p_disp,
            userdata,
            video_dims,
            slice_x,
            slice_y,
            VIDEO_SCALE_PACK(slice_size, slice_size),
            VIDEO_SCALE_PACK((unsigned)slice_new_w,
                  (unsigned)slice_new_h),
            video_dims,
            ozone->theme_dynamic.message_background,
            16,
            scale_factor,
            GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_DIALOG_SLICE]),
            mymat
            );

      gfx_display_blend_end(dispctx, userdata);
   }

   if (heading)
      ozone_draw_messagebox_rules(ozone, menu_st, p_disp, userdata,
            video_dims, font_data, lines, line_count, rule_line,
            add_row, x - (longest_width / 2), y, longest_width,
            line_height);

   if (buttons.count && !row_y)
      row_y = MIN((int)(y + (line_count + add_row + 1) * line_height),
            (int)height - actions_h);

   text_rgba = COLOR_TEXT_ALPHA(ozone->theme->text_rgba,
         (uint32_t)(ozone->animations.messagebox_alpha * 255.0f));

   for (i = 0; i < line_count; i++)
   {
      const char *msg = lines[i];
      unsigned row    = (add_row && i >= rule_line) ? i + 1 : i;

      if (msg)
         gfx_display_draw_text(
               font_data->font,
               msg,
               x - (longest_width / 2),
               y + (row * line_height) + font_data->line_ascender,
               video_dims,
               text_rgba,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               false);
   }

   if (buttons.count)
   {
      int left       = (int)x - panel_w / 2;
      int cols       = stacked ? 1 : (int)buttons.count;
      int hover      = -1;
      int px         = VIDEO_POS_X(ozone->pointer.pos);
      int py         = VIDEO_POS_Y(ozone->pointer.pos);
      unsigned rule  = MAX(1, ozone->dimensions.spacer_1px);
      static float divider[16] = COLOR_HEX_TO_FLOAT(0x808080, 0.45f);
      bool own_blend = !p_disp->blend_on;
      unsigned b;

      if (own_blend)
         gfx_display_blend_begin(dispctx, userdata);

      gfx_display_draw_quad(p_disp, userdata, video_dims, left, row_y,
            VIDEO_SCALE_PACK(panel_w, rule), video_dims, divider, NULL);
      for (b = 1; b < buttons.count; b++)
         gfx_display_draw_quad(p_disp, userdata, video_dims,
               left + (stacked ? 0 : panel_w * (int)b / cols),
               row_y + (stacked ? (int)b * action_h : 0),
               stacked ? VIDEO_SCALE_PACK(panel_w, rule)
                       : VIDEO_SCALE_PACK(rule, action_h),
               video_dims, divider, NULL);

      /* Share edges between adjacent cells, including odd widths. */
      for (b = 0; b < buttons.count; b++)
      {
         int col = stacked ? 0 : (int)b;
         int bx  = left + panel_w * col / cols;
         int by  = row_y + (stacked ? (int)b * action_h : 0);
         int bw  = left + panel_w * (col + 1) / cols - bx;
         if (px >= bx && px < bx + bw && py >= by && py < by + action_h)
            hover = (int)b;
         if ((int)b == buttons.highlight || (int)b == hover)
            ozone_draw_cursor(ozone, p_disp, userdata, video_dims,
                  bx, bw, action_h, by, ozone->animations.cursor_alpha
                  * ((int)b == buttons.highlight ? 1.0f : 0.5f), mymat);
         gfx_display_draw_text(font_data->font, ozone->label_widths.str[b],
               bx + bw / 2, by + action_h / 2 + font_data->line_centre_offset,
               video_dims, ozone->theme->text_selected_rgba,
               TEXT_ALIGN_CENTER, 1.0f, false, 1.0f, false);
      }

      if (own_blend)
         gfx_display_blend_end(dispctx, userdata);
      menu_dialog_set_hover(menu_st, hover);
   }
}

static void ozone_set_thumbnail_delay(ozone_handle_t *ozone, bool on)
{
   if (on)
   {
      ozone->thumbnails.stream_delay = OZONE_THUMBNAIL_STREAM_DELAY;
      gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
      gfx_thumbnail_set_fade_duration(-1.0f);
   }
   else
   {
      ozone->thumbnails.stream_delay = 0.0f;
      gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
      gfx_thumbnail_set_fade_duration(1);
   }
}

static void ozone_update_thumbnail_image(void *data);

static void ozone_player_stop(ozone_handle_t *ozone)
{
   ozone_player_t *p = &ozone->player;
   unsigned slot;
   if (!p->active)
      return;
   p->active = false;
   p->pressed = 0;
   p->focus = 0;
   slot = gfx_media_write_slot(&p->slots);
   p->pages[slot].active = false;
   gfx_media_publish_slot(&p->slots, slot);
#ifdef HAVE_GFX_WIDGETS
   if (retro_atomic_load_acquire_int(&ozone_side_controls))
      input_driver_hold_held_input();
   ozone_side_set_layout(0);
   ozone_music_publish(NULL);
#endif
   gfx_thumbnail_reset(&ozone_side_media);
   menu_media_queue_free(p->queue);
   p->queue = NULL;
   ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
}

static void ozone_hide_fullscreen_thumbnails(ozone_handle_t *ozone, bool animate)
{
   uintptr_t alpha_tag                = (uintptr_t)
         &ozone->animations.fullscreen_thumbnail_alpha;

#ifdef HAVE_AUDIOMIXER
   bool restore_cover = false;
   if (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS && !menu_media_controls_settings_active(&ozone->media))
   {
      restore_cover = ozone->thumbnails.left.music_player
            || ozone->thumbnails.right.music_player;
      if (ozone->thumbnails.left.music_player) gfx_thumbnail_reset(&ozone->thumbnails.left);
      if (ozone->thumbnails.right.music_player) gfx_thumbnail_reset(&ozone->thumbnails.right);
   }
#endif

   /* Kill any existing fade in/out animations */
   gfx_animation_kill_by_tag(&alpha_tag);

   /* Never fade back through the two-thumbnail comparison layout. */
   if (ozone->media.artwork && !menu_media_controls_settings_active(&ozone->media))
   {
      ozone->media.artwork = NULL;
      animate = false;
   }

   /* Restoring the browser bars would shrink the picture during fade-out. */
   if (animate && (ozone->flags & OZONE_FLAG_IS_FILE_LIST) && ozone->media.controls.statusbars_hidden
         && menu_media_selected_is_image(menu_state_get_ptr()))
      animate = false;

   /* Check whether animations are enabled */
   if (animate && !ozone->reduce_motion
         && (ozone->animations.fullscreen_thumbnail_alpha > 0.0f))
   {
      gfx_animation_ctx_entry_t animation_entry;

      /* Configure fade out animation */
      animation_entry.easing_enum  = OZONE_EASING_ALPHA;
      animation_entry.duration     = gfx_thumb_get_ptr()->fade_duration;
      animation_entry.subject      = &ozone->animations.fullscreen_thumbnail_alpha;
      animation_entry.tag          = alpha_tag;
      animation_entry.target_value = 0.0f;
      animation_entry.cb           = NULL;
      animation_entry.userdata     = NULL;

      /* Push animation */
      gfx_animation_push(&animation_entry);
   }
   /* No animation - just set thumbnail alpha to zero */
   else
      ozone->animations.fullscreen_thumbnail_alpha = 0.0f;

   gfx_thumbnail_reset(&ozone->thumbnails.previous_picture);
   /* Disable fullscreen thumbnails */
   ozone->flags2 &= ~OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   ozone_set_thumbnail_delay(ozone, true);
#ifdef HAVE_AUDIOMIXER
   /* The player replaces the browser thumbnail. Reload its cover
    * even when the selection has not changed. */
   if (restore_cover)
      ozone_update_thumbnail_image(ozone);
#endif
}

static void ozone_show_fullscreen_thumbnails(ozone_handle_t *ozone);

static void ozone_media_settings_show(void *user)
{
   ozone_show_fullscreen_thumbnails((ozone_handle_t*)user);
}

static void ozone_media_settings_hide(void *user)
{
   ozone_handle_t *ozone = (ozone_handle_t*)user;
   ozone_hide_fullscreen_thumbnails(ozone, false);
}

static void ozone_show_fullscreen_thumbnails(ozone_handle_t *ozone)
{
   gfx_animation_ctx_entry_t animation_entry;
   struct menu_state *menu_st         = menu_state_get_ptr();
   menu_input_t *menu_input           = &menu_st->input_state;
   menu_list_t *menu_list             = menu_st->entries.list;
   menu_rows_t *selection_buf         = MENU_LIST_GET_SELECTION(menu_list, 0);
   uintptr_t alpha_tag                = (uintptr_t)&ozone->animations.fullscreen_thumbnail_alpha;
   uintptr_t scroll_tag               = (uintptr_t)selection_buf;

   ozone_player_stop(ozone);

   /* Before showing fullscreen thumbnails, must
    * ensure that any existing fullscreen thumbnail
    * view is disabled... */
   if (!(ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
      ozone_hide_fullscreen_thumbnails(ozone, false);

   /* Menu list must be stationary while fullscreen
    * thumbnails are shown
    * > Kill any existing scroll animations and
    *   reset scroll acceleration */
   gfx_animation_kill_by_tag(&scroll_tag);
   menu_input->pointer.y_accel    = 0.0f;

   /* Cache selected entry label
    * (used as title when fullscreen thumbnails
    * are shown) */
   if (menu_update_fullscreen_thumbnail_label(
         ozone->fullscreen_thumbnail_label,
         sizeof(ozone->fullscreen_thumbnail_label),
         (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) ? true : false,
         ozone->title) == 0)
      ozone->fullscreen_thumbnail_label[0] = '\0';

   /* Configure fade in animation */
   animation_entry.easing_enum  = OZONE_EASING_ALPHA;
   animation_entry.duration     = gfx_thumb_get_ptr()->fade_duration;
   animation_entry.subject      = &ozone->animations.fullscreen_thumbnail_alpha;
   animation_entry.tag          = alpha_tag;
   animation_entry.target_value = 1.0f;
   animation_entry.cb           = NULL;
   animation_entry.userdata     = NULL;

   /* Push animation */
   if (ozone->reduce_motion || menu_driver_media_startup_token())
   {
      gfx_animation_kill_by_tag(&alpha_tag);
      ozone->animations.fullscreen_thumbnail_alpha = 1.0f;
   }
   else
      gfx_animation_push(&animation_entry);

   /* Enable fullscreen thumbnails */
   ozone->fullscreen_thumbnail_selection = (size_t)ozone->selection;
   ozone->flags2 |=  OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   ozone_set_thumbnail_delay(ozone, false);
}

/* The cover row streams the same right-thumbnail source. Borrow its
 * ready image for this draw while the fullscreen copy is requested. */
static gfx_thumbnail_t *ozone_fullscreen_primary_thumbnail(ozone_handle_t *ozone,
      struct menu_state *menu_st, unsigned right_thumbnails)
{
   gfx_thumbnail_path_data_t *path = menu_st->thumbnail_path_data;
   menu_rows_t *list;
   ozone_node_t *node;
   size_t selection = menu_st->selection_ptr;
   if ((ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && ozone->thumbnails.right.alpha >= 1.0f)
         || !ozone_uses_cover_details(ozone) || !path
         || !ozone->cover_thumbnail_type
         || ozone->cover_thumbnail_type != gfx_thumbnail_resolve_type(
               path->playlist_right_mode, right_thumbnails))
      return &ozone->thumbnails.right;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!list || selection >= list->size
         || list->list[selection].type != FILE_TYPE_RPL_ENTRY
         || list->list[selection].entry_idx != path->playlist_index)
      return &ozone->thumbnails.right;
   node = (ozone_node_t*)list->list[selection].userdata;
   if (node && node->cover
         && node->cover->image.status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      return &node->cover->image;
   return &ozone->thumbnails.right;
}

/* A replacement can have a texture one frame before it becomes opaque. */
static bool ozone_picture_transition_pending(const gfx_thumbnail_t *thumbnail)
{
   int status = retro_atomic_load_acquire_int(&thumbnail->status);
   return status == GFX_THUMBNAIL_STATUS_PENDING
         || (status == GFX_THUMBNAIL_STATUS_AVAILABLE && thumbnail->alpha < 1.0f);
}

/* Keep the original fit box while zooming. Vertical pan moves the
 * centre by up to half the excess over the box (menu_media_draw_thumbnail). */
static bool ozone_image_overlaps_bars(const gfx_media_view_t *view,
      float fitted_height, int box_height, int view_height)
{
   float height = fitted_height * gfx_media_image_scale(view);
   if (height > box_height)
      height += fabsf(view->pan_y) * (height - box_height);
   return height > view_height;
}

/* Only the single artwork viewer covers the playlist completely.
 * Keep the underlying list if the viewer would reject its box on resize. */
enum ozone_artwork_coverage
{
   OZONE_COVERS_NONE,
   OZONE_COVERS_LIST,
   OZONE_COVERS_SCREEN
};

static enum ozone_artwork_coverage ozone_get_artwork_coverage(const ozone_handle_t *ozone,
      unsigned width, unsigned height)
{
   unsigned padding;
   if (!ozone->media.artwork
         || !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         || ozone->animations.fullscreen_thumbnail_alpha < 1.0f)
      return OZONE_COVERS_NONE;
   if (menu_media_view(&ozone->media)->statusbars_hidden)
      return width && height ? OZONE_COVERS_SCREEN : OZONE_COVERS_NONE;
   padding = 2 * ozone->dimensions.fullscreen_thumbnail_padding;
   return width > padding && height > padding + ozone->dimensions.header_height
         + ozone->dimensions.spacer_1px + ozone->dimensions.footer_height
         ? OZONE_COVERS_LIST : OZONE_COVERS_NONE;
}

OZONE_NOINLINE static void ozone_draw_fullscreen_thumbnails(
      ozone_handle_t *ozone,
      void *userdata,
      void *disp_userdata,
      unsigned video_dims, unsigned right_thumbnails)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   static float right_thumbnail_draw_width_prev  = 0.0f;
   static float right_thumbnail_draw_height_prev = 0.0f;
   static float left_thumbnail_draw_width_prev   = 0.0f;
   static float left_thumbnail_draw_height_prev  = 0.0f;

   int startup_token = menu_driver_media_startup_token();

   if (startup_token
         && ozone->animations.fullscreen_thumbnail_alpha >= 0.9999f
         && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && ((ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && ozone->thumbnails.left.alpha >= 0.9999f)
            || (ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && ozone->thumbnails.right.alpha >= 0.9999f)))
      menu_driver_media_startup_ready(startup_token);

   /* Check whether fullscreen thumbnails are visible */
   if (     (ozone->animations.fullscreen_thumbnail_alpha > 0.0f)
         || (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
   {
      gfx_display_t *p_disp             = (gfx_display_t*)disp_userdata;
      gfx_thumbnail_t *right_thumbnail  = &ozone->thumbnails.left;
      gfx_thumbnail_t *left_thumbnail   = ozone_fullscreen_primary_thumbnail(
            ozone, menu_state_get_ptr(), right_thumbnails);
      float right_thumbnail_draw_width  = 0.0f;
      float right_thumbnail_draw_height = 0.0f;
      float left_thumbnail_draw_width   = 0.0f;
      float left_thumbnail_draw_height  = 0.0f;
      float background_alpha            = ozone->animations.fullscreen_thumbnail_alpha
            * ((ozone->flags & OZONE_FLAG_IS_FILE_LIST) || ozone->thumbnails.left.http_movie ? 1.0f : 0.95f);
      float background_color[16] = {
         0.0f, 0.0f, 0.0f, 1.0f,
         0.0f, 0.0f, 0.0f, 1.0f,
         0.0f, 0.0f, 0.0f, 1.0f,
         0.0f, 0.0f, 0.0f, 1.0f,
      };
      float frame_color[16];
      float separator_color[16];
      int view_width                    = ozone->media.content_width
            ? (int)ozone->media.content_width : (int)video_width;
      const gfx_media_view_t *media_view = menu_media_view(&ozone->media);
      int view_top                      = (media_view->statusbars_hidden ||
            (media_view->image && (media_view->layout.image_hidden_bars & 1))) ? 0
            : ozone->dimensions.header_height + ozone->dimensions.spacer_1px;
      int view_height                   = (int)video_height - view_top
            - ((media_view->statusbars_hidden || (media_view->image &&
               (media_view->layout.image_hidden_bars & 2))) ? 0 : ozone->dimensions.footer_height);
      int thumbnail_padding             = media_view->statusbars_hidden ? 0
            : ozone->dimensions.fullscreen_thumbnail_padding;
      int frame_width                   = (int)((float)thumbnail_padding / 4.0f);
      int thumbnail_box_width           = 0;
      int thumbnail_box_height          = 0;
      int right_thumbnail_x             = 0;
      int left_thumbnail_x              = 0;
      int thumbnail_y                   = 0;
      uint8_t num_thumbnails            = 0;
      bool show_right_thumbnail         = false;
      bool show_left_thumbnail          = false;
      bool hide_bars                    = media_view->statusbars_hidden;

      /* Sanity check: Return immediately if the view
       * width/height is < 1 */
      if ((view_width < 1) || (view_height < 1))
         goto error;

      /* Get number of 'active' thumbnails */
      show_right_thumbnail =
            (  right_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE
            || right_thumbnail->status == GFX_THUMBNAIL_STATUS_PENDING);
      show_left_thumbnail  =
            (  left_thumbnail->status  == GFX_THUMBNAIL_STATUS_AVAILABLE
            || left_thumbnail->status  == GFX_THUMBNAIL_STATUS_PENDING);

      if (ozone->media.artwork)
      {
         /* The primary slot can still be loading after a cover-row tap.
          * Borrow its ready row image only for this draw. */
         if (ozone->media.artwork == &ozone->thumbnails.right)
            show_right_thumbnail = false;
         else
            show_left_thumbnail = false;
         background_alpha = ozone->animations.fullscreen_thumbnail_alpha;
      }
      else if (ozone->thumbnails.previous_picture.texture
            && (ozone_picture_transition_pending(right_thumbnail)
               || ozone_picture_transition_pending(left_thumbnail)))
      {
         right_thumbnail = &ozone->thumbnails.previous_picture;
         show_right_thumbnail = true;
         show_left_thumbnail = false;
      }

      if (((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && *ozone->savestate_thumbnail_file_path)
            || (ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
      {
         left_thumbnail       = &ozone->thumbnails.savestate;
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
      thumbnail_box_height = view_height - (thumbnail_padding * 2);
      thumbnail_y          = view_top + thumbnail_padding;

      /* Thumbnail bounding box width and x position
       * depend upon number of active thumbnails */
      if (num_thumbnails == 2)
      {
         thumbnail_box_width = (view_width - (thumbnail_padding * 3) - frame_width) >> 1;
         left_thumbnail_x    = thumbnail_padding;
         right_thumbnail_x   = left_thumbnail_x + thumbnail_box_width + frame_width
                             + thumbnail_padding;
      }
      else
      {
         thumbnail_box_width = view_width - (thumbnail_padding * 2);
         left_thumbnail_x    = thumbnail_padding;
         right_thumbnail_x   = left_thumbnail_x;
      }

      /* Sanity check */
      if (   (thumbnail_box_width  < 1)
          || (thumbnail_box_height < 1))
         goto error;

      /* With no frame or neighbour to position, let the renderer fit
       * the artwork. Keep pending and invalid images on the normal path. */
      if (hide_bars && ozone->media.artwork && num_thumbnails == 1)
      {
         const gfx_thumbnail_t *art = show_right_thumbnail
               ? right_thumbnail : left_thumbnail;
         if (art->status == GFX_THUMBNAIL_STATUS_AVAILABLE
               && VIDEO_SCALE_W(art->dims) && VIDEO_SCALE_H(art->dims))
            goto draw_background;
      }

      /* Measure the fitted images before positioning frames and pairs. */
      if (     show_right_thumbnail
            && right_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         gfx_thumbnail_get_draw_dimensions(
               right_thumbnail,
               VIDEO_SCALE_PACK(thumbnail_box_width, thumbnail_box_height),
               1.0f,
               &right_thumbnail_draw_width,
               &right_thumbnail_draw_height);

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
               VIDEO_SCALE_PACK(thumbnail_box_width, thumbnail_box_height),
               1.0f,
               &left_thumbnail_draw_width,
               &left_thumbnail_draw_height);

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

      /* Cover both bars in the same pass, including during fades.
       * Do not change the user's status bar setting or rescale the image. */
      if (!hide_bars && media_view->image_zoom
            && ozone_image_overlaps_bars(media_view,
               MAX(show_left_thumbnail ? left_thumbnail_draw_height : 0.0f,
                   show_right_thumbnail ? right_thumbnail_draw_height : 0.0f),
               thumbnail_box_height, view_height))
      {
         hide_bars = true;
         background_alpha = 1.0f;
      }

draw_background:
      gfx_display_set_alpha(background_color, background_alpha);

      /* Darken background */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            0,
            hide_bars ? 0 : view_top,
            hide_bars ? video_dims
               : VIDEO_SCALE_PACK(video_width, (unsigned)view_height),
            video_dims,
            background_color,
            NULL);

      /* Draw full-width separators */
      if (!hide_bars)
      {
         /* > Separators */
         memcpy(separator_color, ozone->theme->header_footer_separator, sizeof(separator_color));
         gfx_display_set_alpha(
               separator_color,
               ozone->animations.fullscreen_thumbnail_alpha);
         /* > Thumbnail frame */
         memcpy(frame_color, ozone->sidebar_background, sizeof(frame_color));
         gfx_display_set_alpha(
               frame_color,
               ozone->animations.fullscreen_thumbnail_alpha);

         if (!media_view->image || !(media_view->layout.image_hidden_bars & 1))
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  0,
                  ozone->dimensions.header_height,
                  VIDEO_SCALE_PACK(view_width, ozone->dimensions.spacer_1px),
                  video_dims,
                  separator_color,
                  NULL);

         if (!media_view->image || !(media_view->layout.image_hidden_bars & 2))
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  0,
                  video_height - ozone->dimensions.footer_height,
                  VIDEO_SCALE_PACK(view_width, ozone->dimensions.spacer_1px),
                  video_dims,
                  separator_color,
                  NULL);
      }

      /* Draw thumbnails */

      /* > Right */
      if (show_right_thumbnail)
      {
         /* Background */
         if (!hide_bars)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  right_thumbnail_x
                        - frame_width
                        + ((thumbnail_box_width  - (int)right_thumbnail_draw_width)  >> 1),
                  thumbnail_y
                        - frame_width
                        + ((thumbnail_box_height - (int)right_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)right_thumbnail_draw_width + (frame_width << 1),
                     (unsigned)right_thumbnail_draw_height + (frame_width << 1)),
                  video_dims,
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
               ozone->animations.fullscreen_thumbnail_alpha,
               NULL);
      }

      /* > Left */
      if (show_left_thumbnail)
      {
         /* Background */
         if (!hide_bars)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  left_thumbnail_x
                        - frame_width
                        + ((thumbnail_box_width  - (int)left_thumbnail_draw_width)  >> 1),
                  thumbnail_y
                        - frame_width
                        + ((thumbnail_box_height - (int)left_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)left_thumbnail_draw_width + (frame_width << 1),
                     (unsigned)left_thumbnail_draw_height + (frame_width << 1)),
                  video_dims,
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
               ozone->animations.fullscreen_thumbnail_alpha,
               NULL);
      }

      if (     !show_right_thumbnail
            && !show_left_thumbnail)
      {
         enum msg_hash_enums message = MSG_NO_THUMBNAIL_AVAILABLE;
         if ((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
               && menu_media_selected_is_image(menu_state_get_ptr()))
            message = MSG_UNABLE_TO_DISPLAY_IMAGE;
         ozone_draw_no_thumbnail_available(
            ozone,
            p_disp,
            userdata,
            video_dims,
            0,
            thumbnail_y,
            view_width,
            view_height,
            msg_hash_to_str(message),
            NULL);
      }
   }
   return;

error:
   /* If fullscreen thumbnails are enabled at
    * this point, must disable them immediately... */
   if (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
      ozone_hide_fullscreen_thumbnails(ozone, false);
}

static void ozone_set_thumbnail_content(void *data, const char *s)
{
   ozone_handle_t *ozone      = (ozone_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;

   if (!ozone || menu_media_controls_settings_active(&ozone->media))
      return;

   if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
   {
      /* Playlist content */
      if (!s || !*s)
      {
         size_t selection      = menu_st->selection_ptr;
         size_t list_size      = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
         menu_rows_t *list     = MENU_LIST_GET_SELECTION(menu_list, 0);
         playlist_t *pl        = NULL;

         /* Get playlist index corresponding
          * to the selected entry */
         if (      list
               && (selection < list_size)
               && (list->list[selection].type == FILE_TYPE_RPL_ENTRY))
         {
            selection = list->list[selection].entry_idx;
            pl        = playlist_get_cached();
         }

         gfx_thumbnail_set_content_playlist(menu_st->thumbnail_path_data,
               pl, selection);

         switch (ozone_selected_system_tab(ozone))
         {
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
            case OZONE_SYSTEM_TAB_VIDEO:
#endif
            case OZONE_SYSTEM_TAB_MUSIC:
               if (ozone->categories_selection_ptr <= ozone->system_tab_end)
                  ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
               break;

            default:
               if (     string_ends_with(playlist_get_conf_path(pl), FILE_PATH_CONTENT_MUSIC_HISTORY)
                     || string_ends_with(playlist_get_conf_path(pl), FILE_PATH_CONTENT_VIDEO_HISTORY))
                  ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
               else
                  ozone->flags |=  OZONE_FLAG_WANT_THUMBNAIL_BAR;
               break;
         }
      }
   }
   else if (ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST)
   {
      /* Database list content */
      if (!s || !*s)
      {
         struct menu_row_view entry;
         char path_text[NAME_MAX_LENGTH];

         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = path_text;
         entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
         menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
         if (*entry.path)
            gfx_thumbnail_set_content(menu_st->thumbnail_path_data, entry.path);
      }
   }
#if defined(HAVE_LIBRETRODB)
   else if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
   {
      /* Explore list */
      if (!s || !*s)
      {
         if (menu_explore_set_playlist_thumbnail(
                  menu_entries_get_type(menu_st->selection_ptr),
                  menu_st->thumbnail_path_data) >= 0)
            ozone->flags |=  OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
         else
            ozone->flags &= ~OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;

         if (ozone->flags & OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE)
            ozone->flags |=  OZONE_FLAG_WANT_THUMBNAIL_BAR;
         else
            ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
      }
   }
#endif
   else if (s && string_is_equal(s, "imageviewer"))
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_list, 0);
      size_t selection = menu_st->selection_ptr;
      const ozone_node_t *node = list && selection < list->size
            ? (const ozone_node_t*)list->list[selection].userdata : NULL;
      bool available = false;

      if (node && node->fullpath && *node->fullpath)
      {
         struct menu_row_view entry;
         char path_text[NAME_MAX_LENGTH];
         const char *path;
         MENU_ENTRY_INITIALIZE(entry);
         entry.path_buffer = path_text;
         entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
         /* Consume the borrowed filename while the row is live. */
         path = menu_entry_get_draw(&entry, selection, list);
         if (*path && (entry.type == FILE_TYPE_IMAGEVIEWER
                  || entry.type == FILE_TYPE_IMAGE
                  || image_type_is_movie(image_texture_get_type(path))
                  || menu_media_music_supported(path)))
            available = gfx_thumbnail_set_content_image(
                  menu_st->thumbnail_path_data, node->fullpath, path);
      }
      if (available)
         ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR
                       | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
      else
      {
         gfx_thumbnail_set_content(menu_st->thumbnail_path_data, NULL);
         ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR
                         | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);
      }
   }
   else if (s && *s)
   {
      /* Annoying leftovers...
       * This is required to ensure that thumbnails are
       * updated correctly when navigating deeply through
       * the sublevels of database manager lists.
       * Showing thumbnails on database entries is a
       * pointless nuisance and a waste of CPU cycles, IMHO... */
      gfx_thumbnail_set_content(menu_st->thumbnail_path_data, s);
   }

   {
      /* Main-thread path: the live settings are this context's
       * source, exactly as the snapshot is the frame path's. */
      settings_t *ucm_settings = config_get_ptr();
      ozone_update_content_metadata(ozone,
            ucm_settings->bools.content_runtime_log,
            ucm_settings->bools.content_runtime_log_aggregate,
            ucm_settings->bools.ozone_scroll_content_metadata,
            ucm_settings->bools.playlist_show_entry_idx);
   }
}

/* Returns true if specified category is currently
 * displayed on screen */
static INLINE bool ozone_category_onscreen(
      ozone_handle_t *ozone,
      size_t idx)
{
   return    (idx >= ozone->first_onscreen_category)
          && (idx <= ozone->last_onscreen_category);
}

/* If current category is on screen, returns its
 * index. If current category is off screen, returns
 * index of centremost on screen category. */
static size_t ozone_get_onscreen_category_selection(
      ozone_handle_t *ozone)
{
   /* Check whether selected category is already on screen */
   if (ozone_category_onscreen(ozone, ozone->categories_selection_ptr))
      return ozone->categories_selection_ptr;

   /* Return index of centremost category */
   return (ozone->first_onscreen_category >> 1) + (ozone->last_onscreen_category >> 1);
}

/* If currently selected entry is off screen,
 * moves selection to specified on screen target
 * > Does nothing if currently selected item is
 *   already on screen */
static void ozone_auto_select_onscreen_entry(
      ozone_handle_t *ozone,
      enum ozone_onscreen_entry_position_type target_entry)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   /* The list is covered by the viewer; its cached on-screen rows must
    * not replace the file currently being viewed before a wheel step. */
   if (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
      return;
   /* Update selection index */
   switch (target_entry)
   {
      case OZONE_ONSCREEN_ENTRY_FIRST:
         menu_st->selection_ptr = ozone->first_onscreen_entry;
         break;
      case OZONE_ONSCREEN_ENTRY_LAST:
         menu_st->selection_ptr = ozone->last_onscreen_entry;
         break;
      case OZONE_ONSCREEN_ENTRY_CENTRE:
      default:
         menu_st->selection_ptr = (ozone->first_onscreen_entry >> 1) + (ozone->last_onscreen_entry >> 1);
         break;
   }
}

static bool ozone_focused_game_cover(const ozone_handle_t *ozone)
{
   return !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         && ozone_uses_cover_details(ozone);
}

static bool ozone_cover_details_available(const ozone_handle_t *ozone)
{
   return !ozone->hide_thumbnail_bar && ozone_focused_game_cover(ozone);
}

static INLINE bool ozone_metadata_override_available(ozone_handle_t *ozone,
      unsigned menu_left_thumbnails)
{
   /* Ugly construct...
    * Content metadata display override may be
    * toggled if the following are true:
    * - We are viewing playlist thumbnails
    * - This is *not* an image viewer playlist
    * - Both right and left thumbnails are
    *   enabled/available
    * Short circuiting means that in most cases
    * only OZONE_FLAG_IS_PLAYLIST will be evaluated,
    * so this isn't too much of a performance hog... */
   return (
               (ozone->flags   & OZONE_FLAG_IS_PLAYLIST)
            || (ozone->flags   & OZONE_FLAG_IS_EXPLORE_LIST)
         )
         && (ozone->show_thumbnail_bar)
         && !ozone_uses_cover_details(ozone)
         && (menu_left_thumbnails)
         && (!(ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
         && (   ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE ||
               (ozone->thumbnails.left.status       < GFX_THUMBNAIL_STATUS_AVAILABLE &&
               (ozone->thumbnails_left_status_prev <= GFX_THUMBNAIL_STATUS_AVAILABLE)))
         && (   ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE ||
               (ozone->thumbnails.right.status       < GFX_THUMBNAIL_STATUS_AVAILABLE &&
               (ozone->thumbnails_right_status_prev <= GFX_THUMBNAIL_STATUS_AVAILABLE)));
}

static INLINE bool ozone_fullscreen_thumbnails_available(ozone_handle_t *ozone,
      struct menu_state *menu_st)
{
   bool ret;
   if (ozone->shader_parameters && !ozone->media.settings_open)
      return false;
   ret = (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         && (ozone_uses_cover_details(ozone) || ozone->show_thumbnail_bar
               || (ozone->hide_thumbnail_bar
                     && (ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)))
         && (   gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
            ||  gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT));

   if (    *ozone->savestate_thumbnail_file_path
         && ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      ret = true;

   return ret;
}

static OZONE_NOINLINE bool ozone_help_available(ozone_handle_t *ozone,
      const struct menu_row_view *last_entry)
{
   char help_msg[NAME_MAX_LENGTH];
   help_msg[0] = '\0';

   /* If sublabels are not visible, they can be displayed as help. */
   if (*last_entry->sublabel)
      return true;

   /* Otherwise check if actual help is available. */
   msg_hash_get_help_enum(last_entry->enum_idx, help_msg, sizeof(help_msg));
   if (string_is_equal(help_msg, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE)))
      return false;

   return !(
               (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            || (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
         );
}

static bool ozone_clear_available(const struct menu_row_view *last_entry)
{
   if (last_entry->setting_type == ST_BIND)
   {
      return true;
   }
   else if (last_entry->type >= MENU_SETTINGS_INPUT_DESC_BEGIN
         && last_entry->type <= MENU_SETTINGS_INPUT_DESC_END)
   {
      return true;
   }
   else if (last_entry->type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN
         && last_entry->type <= MENU_SETTINGS_INPUT_DESC_KBD_END)
   {
      return true;
   }
   return false;
}

static bool ozone_scan_available(const struct menu_row_view *last_entry)
{
   switch (last_entry->type)
   {
      case FILE_TYPE_DIRECTORY:
      case FILE_TYPE_CARCHIVE:
      case FILE_TYPE_PLAIN:
         return true;
      default:
         break;
   }
   switch (last_entry->enum_idx)
   {
      case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
      case MENU_ENUM_LABEL_SHADER_PARAMETERS_ENTRY:
         return true;
      default:
         break;
   }
   return false;
}

/* Dual-context: main-thread entry actions and the frame path's
 * footer both ask; the caller supplies the setting. */
static OZONE_NOINLINE bool ozone_manage_available(ozone_handle_t *ozone,
      size_t current_selection, bool kiosk_mode_enable)
{
   const struct menu_state *menu_st = menu_state_get_ptr();
   const menu_rows_t *list;
   const menu_file_list_cbs_t *cbs;

   if (kiosk_mode_enable)
      return false;

   if (     (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         && ozone->categories_selection_ptr > ozone->system_tab_end)
      return true;

   /* Manage only needs the row type and action identifier. */
   list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   if (!list || current_selection >= list->size)
      return false;

   switch (list->list[current_selection].type)
   {
      case FILE_TYPE_PLAYLIST_COLLECTION:
         return true;
      case FILE_TYPE_RPL_ENTRY:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
            return true;
         break;
      default:
         break;
   }
   cbs = (const menu_file_list_cbs_t*)list->list[current_selection].actiondata;
   if (!cbs)
      return false;

   switch (cbs->enum_idx)
   {
      case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
      case MENU_ENUM_LABEL_GOTO_FAVORITES:
      case MENU_ENUM_LABEL_GOTO_IMAGES:
      case MENU_ENUM_LABEL_GOTO_MUSIC:
      case MENU_ENUM_LABEL_GOTO_VIDEO:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
      case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES:
         return true;
      default:
         break;
   }
   return false;
}

/* A combination's row is selected (input_combo_1 and up): Left and
 * Right do something on it, and the footer says what. */
static bool ozone_combo_row_selected(size_t selection)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = menu_st->entries.list
      ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   const char *label;
   if (!list || selection >= list->size || !(label = list->list[selection].label))
      return false;
   return    !strncmp(label, "input_combo_", 12)
          && label[12] >= '1' && label[12] <= '9';
}

static bool ozone_entry_is_settings(const struct menu_row_view *last_entry)
{
   const char *entry_value;
   unsigned entry_type                = 0;
   enum msg_file_type entry_file_type = FILE_TYPE_NONE;

   switch (last_entry->enum_idx)
   {
   case MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR:
      /* Start renames a managed drive. */
      return false;
   case MENU_ENUM_LABEL_CHEEVOS_MENU_ENTRY:
   case MENU_ENUM_LABEL_CHEEVOS_MENU_SUBMENU:
      /* don't display Reset to Defaults for Locked/Unlocked achievement status messages */
      return false;

   default:
      entry_value = last_entry->value;
      break;
   }

   entry_file_type = msg_hash_to_file_type(entry_value);
   entry_type      = last_entry->type;

   /* Logic below taken from materialui_pointer_up_swipe_horz_default */
   if (entry_value && *entry_value)
   {
      /* Toggle switch off */
      if (   string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_DISABLED))
          || string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
      {
         return true;
      }
      /* Toggle switch on */
      else if (   string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_ENABLED))
               || string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)))
      {
         return true;
      }
      /* Normal value text */
      else
      {
         switch (entry_file_type)
         {
            case FILE_TYPE_IN_CARCHIVE:
            case FILE_TYPE_MORE:
            case FILE_TYPE_CORE:
            case FILE_TYPE_DIRECT_LOAD:
            case FILE_TYPE_RDB:
            case FILE_TYPE_PLAIN:
            case FILE_TYPE_DIRECTORY:
            case FILE_TYPE_MUSIC:
            case FILE_TYPE_IMAGE:
            case FILE_TYPE_MOVIE:
               break;
            case FILE_TYPE_COMPRESSED:
               /* Note that we have to perform a backup check here,
                * since the 'manual content scan - file extensions'
                * setting may have a value of 'zip' or '7z' etc, which
                * means it would otherwise get incorrectly identified as
                * an archive file... */
               if (entry_type != FILE_TYPE_CARCHIVE)
                  return true;
               break;
            default:
               return true;
         }
      }
   }

   return false;
}

/* File badges, dates and sizes describe the row. Formatting them
 * for the setting heuristic can make metadata look editable. */
static bool ozone_browser_value_is_readonly(const menu_rows_t *list, size_t i)
{
   const menu_file_list_cbs_t *cbs;
   if (!list || i >= list->size)
      return false;
   cbs = (const menu_file_list_cbs_t*)list->list[i].actiondata;
   return cbs && !cbs->setting
         && (cbs->file_unit || menu_entry_has_browser_badge(list, i));
}

static OZONE_NOINLINE bool ozone_is_current_entry_settings(size_t current_selection)
{
   const struct menu_state *menu_st = menu_state_get_ptr();
   const menu_rows_t *list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   struct menu_row_view entry;
   char value_text[NAME_MAX_LENGTH];
   if (ozone_browser_value_is_readonly(list, current_selection))
      return false;
   MENU_ENTRY_INITIALIZE(entry);
   entry.value_buffer = value_text;
   entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, current_selection, NULL, true);
   return ozone_entry_is_settings(&entry);
}

static void ozone_toggle_metadata_override(ozone_handle_t *ozone)
{
   gfx_animation_ctx_entry_t animation_entry;
   uintptr_t alpha_tag         = (uintptr_t)&ozone->animations.left_thumbnail_alpha;

   /* Kill any existing fade in/out animations */
   gfx_animation_kill_by_tag(&alpha_tag);

   /* Set common animation parameters */
   animation_entry.easing_enum = OZONE_EASING_ALPHA;
   animation_entry.duration    = gfx_thumb_get_ptr()->fade_duration;
   animation_entry.subject     = &ozone->animations.left_thumbnail_alpha;
   animation_entry.tag         = alpha_tag;
   animation_entry.cb          = NULL;
   animation_entry.userdata    = NULL;

   /* Check whether metadata override is
    * currently enabled */
   if (ozone->flags & OZONE_FLAG_FORCE_METADATA_DISPLAY)
   {
      /* Thumbnail will fade in */
      animation_entry.target_value  = 1.0f;
      ozone->flags                 &= ~OZONE_FLAG_FORCE_METADATA_DISPLAY;
   }
   else
   {
      /* Thumbnail will fade out */
      animation_entry.target_value  = 0.0f;
      ozone->flags                 |=  OZONE_FLAG_FORCE_METADATA_DISPLAY;
   }

   /* Push animation */
   gfx_animation_push(&animation_entry);
}

/**
 * Starts the cursor wiggle animation in the given direction
 * Use ozone_get_cursor_wiggle_offset to read the animation
 * once it has started
 */
static void ozone_start_cursor_wiggle(
      ozone_handle_t* ozone,
      enum menu_action direction)
{
   /* Don't start another wiggle animation on top of another */
   if (!ozone || ozone->reduce_motion
         || (ozone->flags2 & OZONE_FLAG2_CURSOR_WIGGLING))
      return;

   /* Don't allow wiggling in invalid directions */
   if (!(
            direction == MENU_ACTION_UP
         || direction == MENU_ACTION_DOWN
         || direction == MENU_ACTION_LEFT
         || direction == MENU_ACTION_RIGHT
        ))
      return;

   /* Start wiggling */
   ozone->cursor_wiggle_state.start_time = menu_driver_get_current_time() / 1000;
   ozone->cursor_wiggle_state.direction  = direction;
   ozone->cursor_wiggle_state.amplitude  = rand() % 15 + 10;
   ozone->flags2                        |= OZONE_FLAG2_CURSOR_WIGGLING;
}

#ifdef HAVE_OVERLAY
static bool ozone_overlay_picker(void);
#endif

static bool ozone_more_geometry(ozone_handle_t *ozone, unsigned dims)
{
   int margin = ozone->dimensions.entry_icon_padding;
   int top = ozone->dimensions.header_height + margin;
   int available = VIDEO_SCALE_H(dims) - ozone->dimensions.header_height
         - ozone->dimensions.footer_height - margin * 2;
   int maximum_width = (int)VIDEO_SCALE_W(dims) - margin * 2;
   ozone->more_row_height = ozone->fonts.footer.line_height + margin * 2;
   ozone->more_header_height = ozone->fonts.entries_label.line_height + margin * 2;
#ifdef HAVE_OVERLAY
   ozone->detail_width = 0;
   if (ozone->layout_menu == MSG_OZONE_LAYOUT_MANAGE && ozone_overlay_picker())
   {
      int row = ozone->more_row_height;
      bool split = maximum_width > available;
      ozone->more_row_height = MAX((int)ozone->fonts.footer.line_height + 2,
            row * (int)ozone->detail_scale[1] / 70 +
            margin * ((int)ozone->detail_scale[2] - 100) / 100);
      if (available >= 6 * row && maximum_width >= 6 * row)
      {
         ozone->detail_width = split ? maximum_width * 3 / 5 : maximum_width;
         ozone->detail_height = split ? available : available * 2 / 5;
         ozone->detail_x = margin;
         ozone->detail_y = top;
         if (split)
            maximum_width -= ozone->detail_width + margin;
         else
         {
            top += ozone->detail_height + margin;
            available -= ozone->detail_height + margin;
         }
      }
   }
#endif
   /* The modal can cover the header and footer when their reserved
    * space would otherwise make every overflow action unreachable. */
   if (available < ozone->more_header_height + ozone->more_row_height)
   {
      top = margin;
      available = (int)VIDEO_SCALE_H(dims) - margin * 2;
   }
   if (ozone->more_row_height < 1 || maximum_width <= margin * 2
         || available < ozone->more_header_height + ozone->more_row_height
         || !ozone->more_count)
      return false;
   ozone->more_rows = (available - ozone->more_header_height)
         / ozone->more_row_height;
   if (ozone->more_rows > ozone->more_count)
      ozone->more_rows = ozone->more_count;
   if (ozone->more_selection >= ozone->more_count)
      ozone->more_selection = ozone->more_count - 1;
   /* A larger viewport must not leave empty rows at the end. */
   if (ozone->more_first > ozone->more_count - ozone->more_rows)
      ozone->more_first = ozone->more_count - ozone->more_rows;
   if (ozone->more_selection < ozone->more_first)
      ozone->more_first = ozone->more_selection;
   if (ozone->more_selection >= ozone->more_first + ozone->more_rows)
      ozone->more_first = ozone->more_selection - ozone->more_rows + 1;
   ozone->more_width = VIDEO_PX(560 * ozone->last_scale_factor);
   if (ozone->more_width < ozone->more_label_width + margin * 2)
      ozone->more_width = ozone->more_label_width + margin * 2;
#ifdef HAVE_OVERLAY
   if (ozone->detail_width)
      ozone->more_width = maximum_width;
#endif
   if (ozone->more_width > maximum_width)
      ozone->more_width = maximum_width;
   if (ozone->more_width <= margin * 2 + ozone->more_header_height)
      return false;
   ozone->more_height = ozone->more_header_height
         + ozone->more_rows * ozone->more_row_height;
   ozone->more_x = ((int)VIDEO_SCALE_W(dims) - ozone->more_width) / 2;
#ifdef HAVE_OVERLAY
   if (ozone->detail_width && ozone->detail_y == top)
   {
      int h = MIN(available, MAX(ozone->more_height, ozone->detail_width * 9 / 16 + 4 * margin));
      ozone->detail_y += (available - h) / 2;
      ozone->detail_height = h;
      ozone->more_x = (int)VIDEO_SCALE_W(dims) - margin - (maximum_width + ozone->more_width) / 2;
   }
#endif
   ozone->more_y = top + (available - ozone->more_height) / 2;
#ifdef HAVE_OVERLAY
   if (ozone->detail_width && ozone->detail_y < top)
      ozone->detail_y += (available - ozone->more_height) / 2;
#endif
   return true;
}

/* Action labels are borrowed from the cached footer for the panel lifetime. */
static void ozone_more_speak(ozone_handle_t *ozone, bool opening)
{
#ifdef HAVE_ACCESSIBILITY
   settings_t *settings = config_get_ptr();
   const char *label;
   char text[512];
   if (!settings || !ozone->more_open || ozone->more_selection >= ozone->more_count
         || !is_accessibility_enabled(settings->bools.accessibility_enable,
               access_state_get_ptr()->enabled))
      return;
   label = ozone->more_items[ozone->more_selection].label;
   if (!label || !*label)
      return;
   if (opening)
   {
      const char *title = ozone->footer_labels.more.str;
#ifdef HAVE_OVERLAY
      if (ozone->layout_menu != MSG_UNKNOWN)
         title = msg_hash_to_str(ozone->layout_menu);
#endif
      snprintf(text, sizeof(text), "%s. %s", title, label);
      label = text;
   }
   accessibility_speak_priority(settings->bools.accessibility_enable,
         settings->uints.accessibility_narrator_speech_speed, label, 10);
#else
   (void)ozone;
   (void)opening;
#endif
}

static uint64_t ozone_more_ticker_index(ozone_handle_t *ozone,
      const gfx_animation_t *p_anim, bool smooth)
{
   uint64_t index;
   uint64_t delay = smooth ? (uint64_t)ozone->fonts.footer.glyph_width * 2 : 2;
   if (ozone->more_ticker_selection != ozone->more_selection)
   {
      ozone->more_ticker_selection = ozone->more_selection;
      ozone->more_ticker_start = p_anim->ticker_idx;
      ozone->more_ticker_pixel_start = p_anim->ticker_pixel_idx;
   }
   index = smooth ? p_anim->ticker_pixel_idx - ozone->more_ticker_pixel_start
         : p_anim->ticker_idx - ozone->more_ticker_start;
   /* Hold the beginning for two character steps at the configured speed. */
   return index > delay ? index - delay : 0;
}

static bool ozone_more_close_hit(const ozone_handle_t *ozone, int x, int y)
{
   return x >= ozone->more_x + ozone->more_width - ozone->more_header_height
         && x < ozone->more_x + ozone->more_width
         && y >= ozone->more_y && y < ozone->more_y + ozone->more_header_height;
}

static size_t ozone_more_pointer_index(ozone_handle_t *ozone, int x, int y)
{
   size_t index;
   if (!ozone_more_geometry(ozone, ozone->last_dims)
         || x < ozone->more_x || x >= ozone->more_x + ozone->more_width
         || y < ozone->more_y + ozone->more_header_height
         || y >= ozone->more_y + ozone->more_height)
      return OZONE_ENTRY_NONE;
   index = ozone->more_first
         + (y - ozone->more_y - ozone->more_header_height) / ozone->more_row_height;
   return index < ozone->more_count ? index : OZONE_ENTRY_NONE;
}

/* Keep hover independent of the covered list. Accumulating movement from
 * an anchor filters jitter without rejecting a slowly moving mouse. */
static void ozone_more_pointer(ozone_handle_t *ozone)
{
   int dx, dy;
   size_t idx;
   if (!ozone->more_open || ozone->pointer.type != MENU_POINTER_MOUSE
         || (ozone->pointer.flags & MENU_INP_PTR_FLG_RESET))
      return;
   dx = VIDEO_POS_X(ozone->pointer.pos) - VIDEO_POS_X(ozone->more_pointer_pos);
   dy = VIDEO_POS_Y(ozone->pointer.pos) - VIDEO_POS_Y(ozone->more_pointer_pos);
   if (dx <= ozone->pointer_active_delta && dx >= -ozone->pointer_active_delta
         && dy <= ozone->pointer_active_delta && dy >= -ozone->pointer_active_delta)
      return;
   ozone->more_pointer_pos = ozone->pointer.pos;
   idx = ozone_more_pointer_index(ozone,
         VIDEO_POS_X(ozone->pointer.pos), VIDEO_POS_Y(ozone->pointer.pos));
   if (idx != OZONE_ENTRY_NONE && idx != ozone->more_selection)
   {
      ozone->more_selection = idx;
      ozone_more_speak(ozone, false);
   }
}

static bool ozone_begin_more(ozone_handle_t *ozone, struct menu_state *menu_st)
{
   if (!ozone->more_count
         || menu_media_view(&ozone->media)->statusbars_hidden
         || menu_input_dialog_get_display_kb() || !menu_st->entries.list)
      return false;
   ozone->more_selection = 0;
   ozone->more_first = 0;
   if (!ozone_more_geometry(ozone, ozone->last_dims))
      return false;
   ozone->more_target_list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   ozone->more_target_selection = menu_st->selection_ptr;
   ozone->more_target_category = ozone->categories_selection_ptr;
   ozone->more_target_depth = ozone->depth;
   menu_media_controls_cancel(&ozone->media);
   ozone->more_open = true;
   ozone->more_dispatching = false;
   ozone->more_pointer_pos = ozone->pointer.pos;
   ozone->wheel_notches = 0;
   ozone->pointer.y_accel = 0;
   menu_st->input_state.pointer.y_accel = 0;
   ozone->flags2 &= ~OZONE_FLAG2_CURSOR_WIGGLING;
   ozone_more_speak(ozone, true);
   return true;
}

static bool ozone_open_more(ozone_handle_t *ozone, struct menu_state *menu_st)
{
#ifdef HAVE_OVERLAY
   ozone->layout_menu = MSG_UNKNOWN;
#endif
   return ozone->footer_labels.more.show && ozone_begin_more(ozone, menu_st);
}

#ifdef HAVE_OVERLAY
static void ozone_layout_choose(ozone_handle_t *ozone, struct menu_state *st);
#endif

static bool ozone_can_sort_playlist_view(const ozone_handle_t *ozone,
      const menu_rows_t *list)
{
   return ozone->depth == 1 && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         && !(ozone->flags & (OZONE_FLAG_CURSOR_IN_SIDEBAR | OZONE_FLAG_IS_EXPLORE_LIST))
         && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         && ozone->categories_selection_ptr > ozone->system_tab_end
         && !ozone->media.settings_open && list && list->size > 1
         && list->list[0].type == FILE_TYPE_RPL_ENTRY
         && list->list[list->size - 1].type == FILE_TYPE_RPL_ENTRY
         && !menu_displaylist_staged_pending();
}

static void ozone_sort_playlist_view(ozone_handle_t *ozone, struct menu_state *menu_st)
{
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   bool by_title;
   if (!ozone_can_sort_playlist_view(ozone, list) || menu_st->selection_ptr >= list->size)
      return;
   by_title = !menu_displaylist_playlist_view_title_order();
   menu_displaylist_playlist_view_set_title_order(by_title);
   if (by_title && !menu_displaylist_playlist_view_title_order())
      return;
   menu_st->selection_ptr = menu_displaylist_playlist_view_sort(list,
         menu_st->selection_ptr, by_title);
   menu_entries_build_scroll_indices(menu_st, list);
   /* Row nodes move with their games. Reconcile all previously visible
    * covers once, now that their old range no longer describes them. */
   if (ozone->cover_end > ozone->cover_first)
   {
      ozone->cover_first = 0;
      ozone->cover_end = list->size;
   }
   ozone->preserve_scroll_on_compute = false;
   ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   ozone_set_thumbnail_content(ozone, "");
   ozone_update_thumbnail_image(ozone);
}

static enum menu_action ozone_more_input(ozone_handle_t *ozone,
      struct menu_state *menu_st, enum menu_action action)
{
   size_t old_selection = ozone->more_selection;
   if (!ozone->more_open)
      return action;
   if (!menu_st->entries.list
         || MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) != ozone->more_target_list
         || menu_st->selection_ptr != ozone->more_target_selection
         || ozone->categories_selection_ptr != ozone->more_target_category
         || ozone->depth != ozone->more_target_depth || !ozone->more_count
         || ozone->more_selection >= ozone->more_count
         || !ozone_more_geometry(ozone, ozone->last_dims))
   {
      ozone->more_open = false;
      return MENU_ACTION_NOOP;
   }
   if (action != MENU_ACTION_NOOP)
      ozone->more_pointer_pos = ozone->pointer.pos;
   switch (action)
   {
      case MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE:
      case MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE_LABEL:
      case MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL:
         ozone_more_speak(ozone, action != MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL);
         return MENU_ACTION_NOOP;
      case MENU_ACTION_UP:
         if (ozone->more_selection)
            ozone->more_selection--;
         else if (config_get_ptr()->bools.menu_navigation_wraparound_enable)
            ozone->more_selection = ozone->more_count - 1;
         break;
      case MENU_ACTION_DOWN:
         if (ozone->more_selection + 1 < ozone->more_count)
            ozone->more_selection++;
         else if (config_get_ptr()->bools.menu_navigation_wraparound_enable)
            ozone->more_selection = 0;
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_SCROLL_UP:
         ozone->more_selection = ozone->more_selection > ozone->more_rows
               ? ozone->more_selection - ozone->more_rows : 0;
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_SCROLL_DOWN:
         ozone->more_selection += ozone->more_rows;
         if (ozone->more_selection >= ozone->more_count)
            ozone->more_selection = ozone->more_count - 1;
         break;
      case MENU_ACTION_SCROLL_HOME:
         ozone->more_selection = 0;
         break;
      case MENU_ACTION_SCROLL_END:
         ozone->more_selection = ozone->more_count - 1;
         break;
      case MENU_ACTION_OK:
      case MENU_ACTION_SELECT:
         ozone->more_open = false;
#ifdef HAVE_OVERLAY
         if (ozone->layout_menu != MSG_UNKNOWN)
         {
            ozone_layout_choose(ozone, menu_st);
            return MENU_ACTION_NOOP;
         }
#endif
         if (ozone->more_items[ozone->more_selection].action == MENU_ACTION_NOOP)
         {
            ozone_sort_playlist_view(ozone, menu_st);
            return MENU_ACTION_NOOP;
         }
         ozone->more_dispatching = true;
         return ozone->more_items[ozone->more_selection].action;
      case MENU_ACTION_CANCEL:
         ozone->more_open = false;
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         /* Restore spoken focus without applying Back to the covered menu. */
         return MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL;
      case MENU_ACTION_SEARCH:
      case MENU_ACTION_SCAN:
      case MENU_ACTION_INFO:
      case MENU_ACTION_START:
      case MENU_ACTION_RESUME:
         ozone->more_open = false;
         return action;
      default:
         return MENU_ACTION_NOOP;
   }
   if (ozone->more_selection != old_selection)
   {
#ifdef HAVE_AUDIOMIXER
      audio_driver_mixer_play_scroll_sound(action == MENU_ACTION_UP
            || action == MENU_ACTION_LEFT || action == MENU_ACTION_SCROLL_UP
            || action == MENU_ACTION_SCROLL_HOME);
#endif
      ozone_more_speak(ozone, false);
   }
   return MENU_ACTION_NOOP;
}

#ifdef HAVE_HOME_PLACEMENT
static bool ozone_media_edit_open(ozone_handle_t *ozone)
{
   gfx_media_controls_t *controls = &ozone->media.controls;
   if (!(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         || (!controls->target.image && !controls->target.user)
         || ozone->more_open || menu_media_controls_settings_active(&ozone->media)
         || config_get_ptr()->bools.kiosk_mode_enable)
      return false;
   gfx_media_controls_cancel(controls);
   if (controls->target.image)
      menu_image_placement_open();
   else
      return menu_media_placement_start(true) == 0;
   return true;
}
#endif

/* Only the main thread touches the queue. The renderer owns a bounded
 * page of names even if playback ends while a frame is in flight. */
static unsigned ozone_queue_first_row(unsigned cursor, unsigned count)
{
   unsigned first;
   first = cursor > OZONE_QUEUE_ROWS / 2 ? cursor - OZONE_QUEUE_ROWS / 2 : 1;
   if (count <= OZONE_QUEUE_ROWS)
      first = 1;
   else if (first > count - OZONE_QUEUE_ROWS + 1)
      first = count - OZONE_QUEUE_ROWS + 1;
   return first;
}

static unsigned ozone_queue_update(ozone_handle_t *ozone, unsigned dims, bool enabled)
{
   menu_media_queue_t *queue = ozone->media.queue;
   unsigned width = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   unsigned playing, count, first, i, slot, cursor;
   ozone_queue_page_t *page;
   if (!enabled && !ozone->queue_dims)
      return width;
   menu_media_queue_position(queue, &playing, &count);
   if (!enabled || !count || width < 640 || width <= height || height < 320)
   {
      if (ozone->queue_dims)
      {
         ozone->queue_dims = ozone->queue_focus = 0;
         slot = gfx_media_write_slot(&ozone->queue_slots);
         ozone->queue_pages[slot].dims = 0;
         gfx_media_publish_slot(&ozone->queue_slots, slot);
      }
      return width;
   }
   if (!ozone->queue_dims || ozone->queue_focus > count)
      ozone->queue_focus = 0;
   cursor = ozone->queue_focus ? ozone->queue_focus : playing;
   first = ozone_queue_first_row(cursor, count);
   slot = gfx_media_write_slot(&ozone->queue_slots);
   page = &ozone->queue_pages[slot];
   page->dims = ozone->queue_dims = dims;
   page->first = ozone->queue_first = first;
   page->count = count;
   page->playing = playing;
   page->picture = menu_media_selected_is_image(menu_state_get_ptr());
   page->focus = ozone->queue_focus;
   page->x = ozone->queue_x = width - width / 3;
   page->row = ozone->queue_row = height / (OZONE_QUEUE_ROWS + 3);
   page->top = ozone->queue_top = (height - page->row * (OZONE_QUEUE_ROWS + 1)) / 2;
   for (i = 0; i < OZONE_QUEUE_ROWS && i <= count - first; i++)
      {
         const char *name = menu_media_queue_name(queue, first + i);
         gfx_media_title_copy(page->names[i], sizeof(page->names[i]),
               name, strlen(name));
      }
   gfx_media_publish_slot(&ozone->queue_slots, slot);
   return (unsigned)ozone->queue_x;
}

static bool ozone_queue_action(ozone_handle_t *ozone, enum menu_action action)
{
   unsigned playing, count;
   if (!ozone->queue_dims || !ozone->media.queue || ozone->media.picker
         || ozone->media.settings_open || ozone->more_open)
      return false;
   menu_media_queue_position(ozone->media.queue, &playing, &count);
   if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
   {
      if (!ozone->queue_focus)
         ozone->queue_focus = playing;
      if (action == MENU_ACTION_UP && ozone->queue_focus > 1)
         ozone->queue_focus--;
      if (action == MENU_ACTION_DOWN && ozone->queue_focus < count)
         ozone->queue_focus++;
      gfx_media_controls_cancel(&ozone->media.controls);
      return true;
   }
   if (!ozone->queue_focus)
      return false;
   if (action == MENU_ACTION_OK)
   {
      menu_media_queue_select(ozone->media.queue, menu_state_get_ptr(), ozone->queue_focus);
      ozone->queue_focus = 0;
      return true;
   }
   if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_LEFT)
   {
      ozone->queue_focus = 0;
      gfx_media_controls_action(&ozone->media.controls, GFX_MEDIA_FOCUS,
            menu_driver_get_current_time());
      return true;
   }
   return action == MENU_ACTION_RIGHT;
}

/* The browser owns left/right. The side player survives selection changes
 * and list teardown, and closes with the menu or a fullscreen viewer. */
static bool ozone_player_open(ozone_handle_t *ozone, struct menu_state *menu,
      const settings_t *settings)
{
   ozone_player_t *p = &ozone->player;
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   const char *path;
   bool picture;
   if (!settings->bools.media_player_beside_menu || ozone->hide_thumbnail_bar
         || !rows || menu->selection_ptr >= rows->size
         || !menu_media_selected_is_viewable(menu))
      return false;
   path = rows->list[menu->selection_ptr].path;
   picture = menu_media_picture_supported(&rows->list[menu->selection_ptr]);
   if (string_is_empty(path) || strstr(path, "://"))
      return false;
   if (picture ? !settings->bools.multimedia_builtin_imageviewer_enable
         : (!settings->bools.multimedia_builtin_mediaplayer_enable
            || (!image_type_is_movie(image_texture_get_type(path))
               && !menu_media_music_supported(path))))
      return false;

   /* Do not let the viewer reuse a browser slot as the playback owner. */
   gfx_thumbnail_reset(&ozone->thumbnails.left);
   gfx_thumbnail_reset(&ozone->thumbnails.right);
   if (!menu_media_open_selected_file(menu, &ozone_side_media, &ozone->thumbnails.left,
            p->title, sizeof(p->title)))
   {
      ozone_player_stop(ozone);
      return false;
   }
   if (!p->title[0])
      utf8cpy(p->title, sizeof(p->title), path_basename(path), sizeof(p->title) - 1);
   menu_media_queue_free(p->queue);
   p->picture = picture;
   p->queue = picture ? menu_picture_queue_new(menu) : menu_media_queue_new(menu);
   p->pressed = 0;
   p->active = true;
   p->focus = 0;
   ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
   ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   ozone_entries_update_thumbnail_bar(ozone, true, false, false);
   return true;
}

static bool ozone_player_step(ozone_player_t *p, int direction)
{
   if (!menu_media_queue_play_adjacent(p->queue, direction,
            &ozone_side_media, p->title, sizeof(p->title)))
      return false;
   p->pressed = 0;
   return true;
}

static void ozone_player_update(ozone_handle_t *ozone, retro_time_t now)
{
   ozone_player_t *p = &ozone->player;
   unsigned slot = gfx_media_write_slot(&p->slots);
   ozone_player_view_t *view = &p->pages[slot];
   if (ozone_side_media.status == GFX_THUMBNAIL_STATUS_MISSING
         || (gfx_thumbnail_take_completed(&ozone_side_media)
            && (!config_get_ptr()->bools.media_player_continuous || !ozone_player_step(p, 1))))
   {
      ozone_player_stop(ozone);
      return;
   }
   gfx_thumbnail_set_repeat(&ozone_side_media, false);
   view->ready = gfx_thumbnail_get_playback_state(&ozone_side_media, now, &view->state);
   view->active = true;
   view->queue.picture = p->picture;
   view->focus = p->focus;
   view->directions = menu_media_queue_directions(p->queue);
#ifdef HAVE_AUDIOMIXER
   view->volume = MIN(100U, config_get_ptr()->uints.media_player_side_volume);
   gfx_thumbnail_set_audio_level(&ozone_side_media, view->volume);
#endif
   if (p->picture || p->focus == 3)
      menu_media_queue_position(p->queue, &view->queue.playing, &view->queue.count);
   if (p->focus == 3)
   {
      unsigned i;
      ozone_queue_page_t *page = &view->queue;
      if (p->queue_follow)
         p->cursor = page->playing;
      page->focus = p->cursor;
      page->first = ozone_queue_first_row(p->cursor, page->count);
      for (i = 0; i < OZONE_QUEUE_ROWS && page->first + i <= page->count; i++)
         {
            const char *name = menu_media_queue_name(p->queue, page->first + i);
            gfx_media_title_copy(page->names[i], sizeof(page->names[i]),
                  name, strlen(name));
         }
   }
   strlcpy(view->title, p->title, sizeof(view->title));
#ifdef HAVE_GFX_WIDGETS
   ozone_music_publish((ozone_side_media.music_player ||
         retro_atomic_load_acquire_int(&ozone_side_controls)) ? view : NULL);
#endif
   gfx_media_publish_slot(&p->slots, slot);
}

#ifdef HAVE_GFX_WIDGETS
bool ozone_game_media_showing(void)
{
   return retro_atomic_load_acquire_int(&ozone_side_visible) != 0;
}

void ozone_game_media_update(void *userdata, retro_time_t now)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   if (!ozone || !ozone->player.active)
      return;
   if (!runloop_content_loaded() || runloop_is_content_switching()
         || !config_get_ptr()->bools.media_player_beside_menu)
   {
      ozone_player_stop(ozone);
      return;
   }
   gfx_thumbnail_animate(&ozone_side_media, now);
   ozone_player_update(ozone, now);
}

void ozone_game_media_draw(video_frame_info_t *info, menu_music_caption_t *caption)
{
   unsigned w = VIDEO_SCALE_W(info->dims);
   unsigned h = VIDEO_SCALE_H(info->dims);
   unsigned layout = retro_atomic_load_acquire_int(&ozone_side_visible);
   unsigned area, x, y;
   bool media_first;
   if (!layout || (info->menu_st_flags & MENU_ST_FLAG_ALIVE))
      return;
   area = ozone_side_area(info->dims, layout, &media_first);
   if (area != info->dims)
   {
      x = w >= h ? VIDEO_SCALE_W(area) : 0;
      y = w >= h ? 0 : VIDEO_SCALE_H(area);
      area = VIDEO_SCALE_PACK(w - x, h - y);
      if (media_first)
         x = y = 0;
   }
   else
   {
      if (layout > OZONE_PIP_LAST || !w || !h)
         return;
      area = ozone_pip_bounds(layout, w, h, &x, &y);
   }
   if (caption)
   {
      const ozone_music_info_t *music;
      gfx_media_receive_slot(&ozone_music_slots);
      music = &ozone_music_pages[gfx_media_read_slot(&ozone_music_slots)];
      if (*music->title)
      {
         caption->title = music->title;
         caption->selected = music->selected;
         if (music->selected)
         {
            caption->above = music->above;
            caption->below = music->below;
            caption->count = music->count;
            caption->playing = music->playing;
         }
         caption->position_us = music->position_us;
         caption->duration_us = music->duration_us;
         caption->paused = music->paused;
         caption->focused = music->focused;
         caption->volume = music->volume;
         caption->has_queue = music->has_queue;
         caption->x = x;
         caption->y = y;
         caption->dims = area;
      }
   }
   gfx_thumbnail_draw(info->userdata, info->dims, &ozone_side_media, x, y,
         area, GFX_THUMBNAIL_ALIGN_CENTRE,
         1.0f, 1.0f, NULL);
   if (retro_atomic_load_acquire_int(&ozone_side_controls))
   {
      gfx_display_t *disp = (gfx_display_t*)info->disp_userdata;
      unsigned pw = VIDEO_SCALE_W(area), ph = VIDEO_SCALE_H(area);
      unsigned edge = MAX(1U, MIN(pw, ph) / 80);
      float ink[16];
      unsigned i;
      if (!pw || !ph || !disp)
         return;
      for (i = 0; i < 16; i += 4)
      {
         ink[i] = 0.1f;
         ink[i+1] = 0.95f;
         ink[i+2] = 0.86f;
         ink[i+3] = 1.0f;
      }
      for (i = 0; i < 2; i++)
      {
         gfx_display_draw_quad(disp, info->userdata, info->dims, x, y + i * (ph - edge),
               VIDEO_SCALE_PACK(pw, edge), info->dims, ink, NULL);
         gfx_display_draw_quad(disp, info->userdata, info->dims, x + i * (pw - edge), y,
               VIDEO_SCALE_PACK(edge, ph), info->dims, ink, NULL);
      }
   }
}
#endif

static void ozone_player_queue_open(ozone_player_t *p)
{
   unsigned count;
   menu_media_queue_position(p->queue, &p->cursor, &count);
   if (count > 1 || (p->picture && count))
   {
      p->queue_follow = true;
      p->queue_return_focus = p->focus;
      p->focus = 3;
   }
}

static void ozone_player_queue_action(ozone_player_t *p, enum menu_action action)
{
   unsigned playing, count;
   unsigned previous = p->cursor;
   menu_media_queue_position(p->queue, &playing, &count);
   switch (action)
   {
      case MENU_ACTION_CANCEL:
      case MENU_ACTION_SEARCH:
         p->focus = p->queue_return_focus;
         break;
      case MENU_ACTION_START:
         if (playing && playing <= count)
            p->cursor = playing;
         break;
      case MENU_ACTION_UP:
         if (p->cursor > 1)
            p->cursor--;
         break;
      case MENU_ACTION_DOWN:
         if (p->cursor < count)
            p->cursor++;
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_SCROLL_UP:
         p->cursor = p->cursor > OZONE_QUEUE_ROWS ? p->cursor - OZONE_QUEUE_ROWS : 1;
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_SCROLL_DOWN:
         p->cursor = MIN(count, p->cursor + OZONE_QUEUE_ROWS);
         break;
      case MENU_ACTION_OK:
         if (p->cursor == playing || menu_media_queue_play_at(p->queue, p->cursor,
                  &ozone_side_media, p->title, sizeof(p->title)))
            p->focus = 1;
         break;
      default:
         break;
   }
   /* A deliberate selection stays put even if playback catches up. */
   if (action == MENU_ACTION_START || p->cursor != previous)
      p->queue_follow = action == MENU_ACTION_START;
}

#ifdef HAVE_AUDIOMIXER
static void ozone_player_volume(ozone_player_t *p, unsigned level)
{
   settings_t *settings = config_get_ptr();
   if (!level && settings->uints.media_player_side_volume)
      p->unmute = MIN(100U, settings->uints.media_player_side_volume);
   settings->uints.media_player_side_volume = MIN(100U, level);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   gfx_thumbnail_set_audio_level(&ozone_side_media, settings->uints.media_player_side_volume);
}

static void ozone_player_volume_action(ozone_player_t *p, enum menu_action action)
{
   unsigned volume = MIN(100U, config_get_ptr()->uints.media_player_side_volume);
   if (action == MENU_ACTION_OK)
      volume = volume ? 0 : (p->unmute ? p->unmute : 100);
   else if (action == MENU_ACTION_LEFT)
      volume = volume > 5 ? volume - 5 : 0;
   else
      volume = MIN(100U, volume + 5);
   ozone_player_volume(p, volume);
}
#endif

bool ozone_player_has_focus(const void *userdata)
{
   const ozone_handle_t *ozone = (const ozone_handle_t*)userdata;
   return ozone && ozone->player.active && ozone->player.focus
         && !ozone->more_open && !ozone->home.context.count
         && !ozone->dropdown.depth && !ozone->classic_editor.open;
}

static void ozone_player_transport(enum menu_action action, retro_time_t now)
{
   gfx_thumbnail_playback_state_t state;
   if (gfx_thumbnail_get_playback_state(&ozone_side_media, now, &state))
   {
      if (action == MENU_ACTION_OK)
         gfx_thumbnail_set_paused(&ozone_side_media, !state.paused, now);
      else if (state.seekable && state.duration_us > 0)
      {
         int64_t step = (int64_t)config_get_ptr()->uints.media_player_seek_seconds * 1000000;
         int64_t pos = state.seeking ? state.seek_target_us : state.position_us;
         pos = MAX(0, MIN(pos, state.duration_us));
         gfx_thumbnail_seek(&ozone_side_media, action == MENU_ACTION_LEFT
               ? MAX(0, pos - step) : pos + MIN(step, state.duration_us - pos), now);
      }
   }
}

#ifdef HAVE_GFX_WIDGETS
bool ozone_game_media_input(void *userdata, unsigned buttons, bool toggle, retro_time_t now)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   ozone_player_t *p;
   unsigned pressed, ok, back;
   const unsigned previous = 1U << RETRO_DEVICE_ID_JOYPAD_L;
   const unsigned next = 1U << RETRO_DEVICE_ID_JOYPAD_R;
   const unsigned queue = 1U << RETRO_DEVICE_ID_JOYPAD_Y;
   const unsigned l2 = 1U << RETRO_DEVICE_ID_JOYPAD_L2;
   const unsigned r2 = 1U << RETRO_DEVICE_ID_JOYPAD_R2;
   const unsigned smaller = 1U << RETRO_DEVICE_ID_JOYPAD_L3;
   const unsigned larger = 1U << RETRO_DEVICE_ID_JOYPAD_R3;
   const unsigned mode = 1U << RETRO_DEVICE_ID_JOYPAD_SELECT;
   unsigned single = previous | next | queue | mode | l2 | r2 | smaller | larger;
   bool edge, focused, swap;
   if (!ozone || !ozone->player.active)
      return false;
   p = &ozone->player;
   edge = toggle && !p->game_toggle;
   p->game_toggle = toggle;
   pressed = buttons & ~p->game_buttons;
   p->game_buttons = buttons;
   focused = retro_atomic_load_acquire_int(&ozone_side_controls) != 0;
   if (!focused && !edge)
      return false;
   swap = config_get_ptr()->bools.input_menu_swap_ok_cancel_buttons;
   ok = 1U << (swap ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A);
   back = 1U << (swap ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
   /* Only a fresh direction can start repeating. A direction held
    * when focus changed belongs to the game until released. */
#ifdef HAVE_AUDIOMIXER
   single |= 1U << RETRO_DEVICE_ID_JOYPAD_X;
#endif
   if (edge || (pressed & (back | ok | single)))
      p->game_repeat_button = 0;
   else
   {
      unsigned horizontal = (1U << RETRO_DEVICE_ID_JOYPAD_LEFT)
            | (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT);
      unsigned directions = horizontal | (1U << RETRO_DEVICE_ID_JOYPAD_UP)
            | (1U << RETRO_DEVICE_ID_JOYPAD_DOWN);
      unsigned held = buttons & directions;
      if (!held)
         p->game_repeat_button = 0;
      else if (held & (held - 1))
         pressed &= ~directions;
      else if ((pressed & held) || (p->game_repeat_button && p->game_repeat_button != held))
      {
         /* A roll through a diagonal settles on the new direction. */
         pressed |= held;
         p->game_repeat_button = held;
         p->game_repeat_at = now + (retro_time_t)config_get_ptr()->uints.menu_scroll_delay * 1000;
      }
      else if (p->game_repeat_button == held && now >= p->game_repeat_at)
      {
         /* Seek in larger time steps than volume. Never replay a
          * backlog of commands after a slow frame. */
         pressed |= held;
         p->game_repeat_at = now + ((held & horizontal) ? 250000 : 125000);
      }
   }
   if (!edge && (pressed & mode) && !(pressed & (back | ok | queue)))
   {
      unsigned layout = retro_atomic_load_acquire_int(&ozone_side_visible);
      if (layout)
      {
         settings_t *settings = config_get_ptr();
         settings->bools.media_player_split_game = layout <= OZONE_PIP_LAST;
         ozone_side_set_layout(ozone_game_layout(settings));
      }
      return true;
   }
   /* A larger media pane means a smaller game share or PiP divisor. */
   if (!edge && (pressed & (smaller | larger))
         && !(pressed & (back | ok | queue | l2 | r2))
         && (buttons & (smaller | larger)) != (smaller | larger))
   {
      unsigned layout = retro_atomic_load_acquire_int(&ozone_side_visible);
      int step = (pressed & larger) ? -1 : 1;
      if (layout > OZONE_PIP_LAST)
      {
         int share = (int)(layout & ~OZONE_MEDIA_FIRST) + step * 10;
         share = MAX(30, MIN(70, share));
         config_get_ptr()->uints.media_player_game_share = share;
         ozone_side_set_layout(share | (layout & OZONE_MEDIA_FIRST));
      }
      else if (layout >= OZONE_PIP_FIRST)
      {
         unsigned offset = layout - OZONE_PIP_FIRST;
         int divisor = 2 + (int)(offset / 4) + step;
         divisor = MAX(2, MIN(4, divisor));
         config_get_ptr()->uints.media_player_pip_divisor = divisor;
         ozone_side_set_layout(OZONE_PIP_FIRST + 4 * (divisor - 2) + offset % 4);
      }
      return true;
   }
   /* Move the player and its queue together. Ignore held triggers and
    * opposing presses. */
   if (!edge && (pressed & (l2 | r2)) && !(pressed & (back | ok | queue))
         && (buttons & (l2 | r2)) != (l2 | r2))
   {
      unsigned layout = retro_atomic_load_acquire_int(&ozone_side_visible);
      if (layout > OZONE_PIP_LAST)
      {
         /* Choose a side directly, retaining the current game share. */
         bool first = (pressed & l2) != 0;
         config_get_ptr()->bools.media_player_swap_panes = first;
         ozone_side_set_layout((layout & ~OZONE_MEDIA_FIRST)
               | (first ? OZONE_MEDIA_FIRST : 0));
         return true;
      }
      if (layout >= OZONE_PIP_FIRST)
      {
         unsigned corner = (layout - OZONE_PIP_FIRST) % 4;
         unsigned target = (corner + ((pressed & r2) ? 1 : 3)) % 4;
         config_get_ptr()->uints.media_player_pip_corner = target;
         ozone_side_set_layout(layout - corner + target);
         return true;
      }
   }
   /* The queue is a temporary layer over gameplay controls. Only
    * open it when the widget renderer can display the selection. */
   if (p->focus == 3 && (edge || !dispwidget_get_ptr()->active))
      p->focus = 0;
   if (!edge && p->focus == 3)
   {
      enum menu_action action = MENU_ACTION_NOOP;
      if (pressed & (back | queue))
         action = MENU_ACTION_CANCEL;
      else if (pressed & ok)
         action = MENU_ACTION_OK;
      else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_START))
         action = MENU_ACTION_START;
      else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_UP))
         action = MENU_ACTION_UP;
      else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_DOWN))
         action = MENU_ACTION_DOWN;
      else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_LEFT))
         action = MENU_ACTION_LEFT;
      else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT))
         action = MENU_ACTION_RIGHT;
      if (action != MENU_ACTION_NOOP)
         ozone_player_queue_action(p, action);
      if (p->focus != 3)
         p->focus = 0;
      return true;
   }
   /* Consume the activating chord and the press that hands control back. */
   if (edge || (pressed & back))
   {
      retro_atomic_store_release_int(&ozone_side_controls, focused ? 0 : 1);
      if (focused)
         input_driver_hold_held_input();
   }
   else if (p->picture && (pressed & ok) && dispwidget_get_ptr()->active)
      ozone_player_queue_open(p);
   else if (pressed & ok)
      ozone_player_transport(MENU_ACTION_OK, now);
   else if ((pressed & queue) && dispwidget_get_ptr()->active)
      ozone_player_queue_open(p);
   else if (pressed & (previous | next))
   {
      /* One file per press, even if a shoulder is held through load. */
      if ((buttons & (previous | next)) != (previous | next))
         ozone_player_step(p, (pressed & previous) ? -1 : 1);
   }
   else if (p->picture)
   {
      unsigned left = 1U << RETRO_DEVICE_ID_JOYPAD_LEFT;
      unsigned right = 1U << RETRO_DEVICE_ID_JOYPAD_RIGHT;
      if ((pressed & (left | right)) && (buttons & (left | right)) != (left | right))
         ozone_player_step(p, (pressed & left) ? -1 : 1);
   }
#ifdef HAVE_AUDIOMIXER
   else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_X))
      ozone_player_volume_action(p, MENU_ACTION_OK);
#endif
   else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_LEFT))
      ozone_player_transport(MENU_ACTION_LEFT, now);
   else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT))
      ozone_player_transport(MENU_ACTION_RIGHT, now);
#ifdef HAVE_AUDIOMIXER
   else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_UP))
      ozone_player_volume_action(p, MENU_ACTION_RIGHT);
   else if (pressed & (1U << RETRO_DEVICE_ID_JOYPAD_DOWN))
      ozone_player_volume_action(p, MENU_ACTION_LEFT);
#endif
   return true;
}
#endif

static bool ozone_player_action(ozone_handle_t *ozone, enum menu_action action)
{
   ozone_player_t *p = &ozone->player;
   if (!p->active)
      return false;
   if (action == MENU_ACTION_SCAN)
   {
      p->focus = p->focus ? 0 : 1;
      return true;
   }
   if (!p->focus || action == MENU_ACTION_RESUME)
      return false;
   if (p->focus == 3)
      ozone_player_queue_action(p, action);
   else if (action == MENU_ACTION_SEARCH)
      ozone_player_queue_open(p);
   else if (action == MENU_ACTION_CANCEL)
      p->focus = 0;
   else if (p->picture && action == MENU_ACTION_OK && p->focus == 1)
      ozone_player_queue_open(p);
   else if (p->picture && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
      ozone_player_step(p, action == MENU_ACTION_LEFT ? -1 : 1);
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
   {
#ifdef HAVE_AUDIOMIXER
      if (p->picture)
         p->focus = 3 - p->focus;
      else if (action == MENU_ACTION_UP)
         p->focus = p->focus == 1 ? 4 : p->focus == 4 ? 2 : 1;
      else
         p->focus = p->focus == 1 ? 2 : p->focus == 2 ? 4 : 1;
#else
      p->focus = 3 - p->focus;
#endif
   }
#ifdef HAVE_AUDIOMIXER
   else if (p->focus == 4 && (action == MENU_ACTION_LEFT
            || action == MENU_ACTION_RIGHT || action == MENU_ACTION_OK))
      ozone_player_volume_action(p, action);
#endif
   else if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
      ozone_player_step(p, action == MENU_ACTION_SCROLL_UP ? -1 : 1);
   else if (action == MENU_ACTION_OK && p->focus == 2)
      ozone_player_stop(ozone);
   else if (p->focus == 1 && (action == MENU_ACTION_OK || action == MENU_ACTION_LEFT
         || action == MENU_ACTION_RIGHT))
      ozone_player_transport(action, menu_driver_get_current_time());
   return true;
}

static enum menu_action ozone_parse_menu_entry_action(
      ozone_handle_t *ozone,
      bool menu_navigation_wraparound_enable,
      bool ozone_collapse_sidebar,
      enum menu_action action)
{
   uintptr_t tag;
   size_t new_selection, selection;
   size_t selection_total;
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_list_t *menu_list         = menu_st->entries.list;
   size_t menu_stack_size         = MENU_LIST_GET_STACK_SIZE(menu_list, 0);
   settings_t *settings           = config_get_ptr();
   enum menu_action new_action    = action;
   menu_rows_t *selection_buf     = NULL;
   unsigned horizontal_list_size  = 0;

   if (action == MENU_ACTION_OK && (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && ozone_player_open(ozone, menu_st, settings))
      return MENU_ACTION_NOOP;

   if (((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
            || ((ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && action == MENU_ACTION_OK
               && menu_media_selected_in_history(menu_st)))
         && !(ozone->flags  & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT || action == MENU_ACTION_START)
         && menu_media_open_selected_file(menu_st, &ozone->thumbnails.left, &ozone->thumbnails.right,
               ozone->fullscreen_thumbnail_label,
               sizeof(ozone->fullscreen_thumbnail_label)))
   {
      ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
      ozone->flags |= OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
      ozone_show_fullscreen_thumbnails(ozone);
      return MENU_ACTION_NOOP;
   }

#ifdef HAVE_HOME_PLACEMENT
   if (action == MENU_ACTION_INFO && ozone->media.controls.target.image
         && ozone_media_edit_open(ozone))
      return MENU_ACTION_NOOP;
#endif
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && ozone_queue_action(ozone, action))
      return MENU_ACTION_NOOP;
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_media_controls_action(&ozone->media, action,
            menu_driver_get_current_time()))
      return MENU_ACTION_NOOP;
   if (ozone->media.artwork && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
   {
      /* A single cover has no adjacent files to browse. Keep zoom
       * accessible to the wheel and D-pad with the toolbar hidden. */
      if ((action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
            && ozone->media.controls.target.image
            && !menu_media_controls_settings_active(&ozone->media)
            && !menu_input_dialog_get_display_kb())
         gfx_media_image_zoom_step(&ozone->media.controls, action == MENU_ACTION_UP);
      if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK
            || action == MENU_ACTION_SELECT)
      {
         ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
         ozone_hide_fullscreen_thumbnails(ozone, true);
      }
      return MENU_ACTION_NOOP;
   }
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && action == MENU_ACTION_OK
         && (((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
               && menu_media_selected_is_viewable(menu_st))
            || ((ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && menu_media_selected_in_history(menu_st))))
      return MENU_ACTION_NOOP;

   /* We have to override the thumbnail stream
    * delay when opening the thumbnail sidebar;
    * ensure that the proper value is restored
    * whenever the user performs regular navigation */
   if (   (action != MENU_ACTION_NOOP)
       && (ozone->thumbnails.stream_delay != OZONE_THUMBNAIL_STREAM_DELAY)
       && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
   {
      ozone->thumbnails.stream_delay = OZONE_THUMBNAIL_STREAM_DELAY;
      gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
   }

   horizontal_list_size       = (ozone->show_playlist_tabs)
         ? (unsigned)ozone->horizontal_list.size
         : 0;

   selection_buf              = MENU_LIST_GET_SELECTION(menu_list, 0);
   tag                        = (uintptr_t)selection_buf;
   selection                  = menu_st->selection_ptr;
   selection_total            = MENU_LIST_GET_SELECTION(menu_list, 0)->size;

   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (ozone->flags & OZONE_FLAG_IS_FILE_LIST))
   {
      enum menu_action step = action;
      if ((action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
            && menu_media_selected_is_image(menu_st))
         step = action == MENU_ACTION_LEFT ? MENU_ACTION_UP : MENU_ACTION_DOWN;
      if (menu_media_step_viewer(&ozone->media, menu_st, step,
               menu_navigation_wraparound_enable))
      {
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         return MENU_ACTION_NOOP;
      }
   }

   /* A wheel or touch scroll can leave the selected setting off screen.
    * Give the first edit press to focus, without changing either row. */
   if (     (ozone->flags & OZONE_FLAG_CURSOR_MODE)
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT
            || action == MENU_ACTION_OK || action == MENU_ACTION_START)
         && !OZONE_ENTRY_ONSCREEN(ozone, selection)
         && (menu_settings_search_active() || ozone->home.panes.width))
   {
      size_t first = ozone->first_onscreen_entry;
      size_t last  = ozone->last_onscreen_entry;
      if (first > last || last >= selection_total)
         return MENU_ACTION_NOOP;
      menu_st->selection_ptr = first + (last - first) / 2;
      ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
      return MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL;
   }

   /* Only resolve the setting value when Left or Right reaches a
    * boundary where it affects the cursor wiggle or opening More. */
   switch (action)
   {
      case MENU_ACTION_START:
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         if (      (ozone->flags  & OZONE_FLAG_IS_STATE_SLOT)
               || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && menu_is_running_quick_menu()))
            break;

         /* The first result has a reset callback even before it has focus. */
         if ((ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               && menu_settings_search_active())
            return MENU_ACTION_NOOP;

         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            char joined_path[PATH_MAX_LENGTH];
            const char *playlist_path = NULL;
            ssize_t list_selection;
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection       = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            if (!ozone_manage_available(ozone, ozone->selection,
                  config_get_ptr()->bools.kiosk_mode_enable))
               break;

            list_selection = tab_selection - ozone->system_tab_end - 1;
            new_action     = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;

            if (list_selection < 0)
            {
               enum msg_hash_enums value_idx = ozone_system_tabs_label[ozone->tabs[tab_selection]];

               switch (value_idx)
               {
                  case MENU_ENUM_LABEL_HISTORY_TAB:
                     playlist_path = playlist_get_conf_path(g_defaults.content_history);
                     break;
                  case MENU_ENUM_LABEL_FAVORITES_TAB:
                     playlist_path = playlist_get_conf_path(g_defaults.content_favorites);
                     break;
                  case MENU_ENUM_LABEL_IMAGES_TAB:
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
                     playlist_path = playlist_get_conf_path(g_defaults.image_history);
#endif
                     break;
                  case MENU_ENUM_LABEL_MUSIC_TAB:
                     playlist_path = playlist_get_conf_path(g_defaults.music_history);
                     break;
                  case MENU_ENUM_LABEL_VIDEO_TAB:
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
                     playlist_path = playlist_get_conf_path(g_defaults.video_history);
#endif
                     break;
                  default:
                     break;
               }

               if (string_is_empty(playlist_path))
                  break;
            }
            else
            {
               fill_pathname_join(joined_path,
                     settings->paths.directory_playlist,
                     ozone->horizontal_list.list[list_selection].path,
                     sizeof(joined_path));
               playlist_path = joined_path;
            }

            generic_action_ok_displaylist_push(
                  playlist_path,
                  NULL,
                  MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS_STR,
                  MENU_SETTING_ACTION,
                  (ozone->categories_selection_ptr < ARRAY_SIZE(ozone->tab_selection))
                  ? ozone->tab_selection[ozone->categories_selection_ptr]
                  : 0,
                  0,
                  ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS);

            ozone->flags  &= ~(OZONE_FLAG_CURSOR_IN_SIDEBAR
                             | OZONE_FLAG_WANT_THUMBNAIL_BAR);
            ozone->flags2 |=  OZONE_FLAG2_PENDING_CURSOR_IN_SIDEBAR;

            ozone_refresh_sidebars(ozone, ozone_collapse_sidebar, VIDEO_SCALE_H(ozone->last_dims));
            ozone_leave_sidebar(ozone, ozone_collapse_sidebar, tag, settings->uints.menu_remember_selection);

            menu_st->selection_ptr = 0;
            ozone_selection_changed(ozone, false);
            break;
         }

         /* If this is a menu with thumbnails and cursor
          * is not in the sidebar, attempt to show
          * fullscreen thumbnail view */
         if (        ozone_fullscreen_thumbnails_available(ozone, menu_st)
               && (!(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
               && (!(ozone->flags  & OZONE_FLAG_CURSOR_IN_SIDEBAR)))
         {
            ozone->flags2 |= OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_show_fullscreen_thumbnails(ozone);
            new_action     = MENU_ACTION_NOOP;
         }
         else if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               || (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         {
            ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_hide_fullscreen_thumbnails(ozone, true);
            new_action     = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SCAN:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection  = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;
            size_t first_tab      = ozone->system_tab_end + 1;
            bool on_playlist_tab  = (tab_selection >= first_tab);
            size_t others         = horizontal_list_size;

            /* Jump to a playlist tab other than the current one, each
             * with equal chance; with none, do nothing */
            if (on_playlist_tab && others)
               others--;
            new_selection = tab_selection;
            if (others)
            {
               new_selection = first_tab
                     + random_range(0, (unsigned)(others - 1));
               if (on_playlist_tab && new_selection >= tab_selection)
                  new_selection++;
            }

            if (new_selection != tab_selection)
               ozone_sidebar_goto(ozone, new_selection);

            ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
            new_action    = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != tab_selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }
         else if (ozone->flags2 & OZONE_FLAG2_IS_PLAYLISTS_TAB)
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
         else if ((ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               || (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST))
         {
            size_t new_selection = menu_playlist_random_selection(selection, ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST);

            if (new_selection != selection)
            {
               menu_st->selection_ptr = new_selection;
               ozone_selection_changed(ozone, false);
            }

            ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
            new_action    = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }

         ozone->flags      &= ~(OZONE_FLAG_SKIP_THUMBNAIL_RESET
                              | OZONE_FLAG_CURSOR_MODE);

         /* Save state delete */
         if (     (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
               || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && *ozone->savestate_thumbnail_file_path))
         {
            action_delete_savestate(NULL, NULL, 0, 0);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SEARCH:
         /* Save state slot fullscreen toggle */
         if (     (!(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
               && (  (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
                  || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && *ozone->savestate_thumbnail_file_path)))
         {
            ozone->flags2 |= OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_show_fullscreen_thumbnails(ozone);
            new_action     = MENU_ACTION_NOOP;
         }
         else if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (  (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
                  || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && menu_is_running_quick_menu())))
         {
            ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_hide_fullscreen_thumbnails(ozone, true);
            new_action     = MENU_ACTION_NOOP;
         }
         /* Playlist thumbnail cycle */
         else if ( (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && !menu_is_running_quick_menu()))
         {
            ozone->flags      &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
            action_switch_thumbnail(NULL, NULL, 0, 0);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_DOWN:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t selection   = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            new_selection      = selection + 1;

            if (new_selection >= ozone->system_tab_end + horizontal_list_size + 1)
               new_selection   = 0;

            if (     !menu_navigation_wraparound_enable
                  && selection == ozone->system_tab_end + horizontal_list_size)
               new_selection   = selection;

            if (new_selection != selection)
            {
               ozone_sidebar_goto(ozone, new_selection);
               new_action      = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
            }
            else
            {
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_DOWN);
               new_action      = MENU_ACTION_NOOP;
            }
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != selection)
               audio_driver_mixer_play_scroll_sound(false);
#endif
            break;
         }
         else if (!menu_navigation_wraparound_enable && selection == selection_total - 1)
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_DOWN);

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
            return MENU_ACTION_NOOP;

         /* If pointer is active and current selection
          * is off screen, auto select *centre* item */
         if (     (ozone->flags & OZONE_FLAG_CURSOR_MODE)
               && (!OZONE_ENTRY_ONSCREEN(ozone, selection)))
            ozone_auto_select_onscreen_entry(ozone, OZONE_ONSCREEN_ENTRY_CENTRE);
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         break;
      case MENU_ACTION_UP:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t selection   = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            if (selection > 0)
               new_selection = selection - 1;
            else if (menu_navigation_wraparound_enable)
               new_selection = horizontal_list_size + ozone->system_tab_end;
            else
               new_selection = selection;

            if (new_selection != selection)
            {
               ozone_sidebar_goto(ozone, new_selection);
               new_action      = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
            }
            else
            {
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_UP);
               new_action      = MENU_ACTION_NOOP;
            }
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }
         else if (!menu_navigation_wraparound_enable && selection == 0)
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_UP);

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
            return MENU_ACTION_NOOP;

         /* If pointer is active and current selection
          * is off screen, auto select *centre* item */
         if (     (ozone->flags & OZONE_FLAG_CURSOR_MODE)
               && (!OZONE_ENTRY_ONSCREEN(ozone, selection)))
            ozone_auto_select_onscreen_entry(ozone, OZONE_ONSCREEN_ENTRY_CENTRE);
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         break;
      case MENU_ACTION_LEFT:
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;

         if (!ozone->show_sidebar || (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               && menu_settings_search_active()))
            break;

         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            new_action      = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
            ozone_start_cursor_wiggle(ozone, MENU_ACTION_LEFT);
            break;
         }
         else if (ozone->depth > 1)
         {
            /* Pressing left goes up but faster, so
               wiggle up to say that there is nothing more upwards
               even though the user pressed the left button */
            if (     !menu_navigation_wraparound_enable
                  && (selection == 0)
                  && !ozone_is_current_entry_settings(selection))
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_UP);

            if (      (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
                  && ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
                  && !menu_is_running_quick_menu()))
               return MENU_ACTION_NOOP;

            break;
         }
         else if ((ozone->depth == 1)
               && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (ozone->flags  & OZONE_FLAG_IS_PLAYLIST))
         {
            ozone_hide_fullscreen_thumbnails(ozone, true);
            ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
         }

         ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, tag);
         new_action    = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
         break;
      case MENU_ACTION_RIGHT:
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;

         /* Right enters results from the sidebar. Only a focused
          * result may consume Right as a value change. */
         if (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               && menu_settings_search_active())
            break;

         /* Without a sidebar, Right keeps its fast-scroll binding until
          * the final root entry, where another Right can reach More. */
         if (ozone->depth == 1 && !ozone->more_dispatching
               && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
                     | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
               && (ozone->show_sidebar || (selection_total
                     && selection == selection_total - 1
                     && !ozone_is_current_entry_settings(selection)))
               && ozone_open_more(ozone, menu_st))
            return MENU_ACTION_NOOP;

         if (!ozone->show_sidebar)
            break;

         if (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         {
            if (ozone->depth == 1)
            {
               new_action = MENU_ACTION_NOOP;
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_RIGHT);
            }
            /* Pressing right goes down but faster, so
               wiggle down to say that there is nothing more downwards
               even though the user pressed the right button */
            else if (!menu_navigation_wraparound_enable
                  && selection == (selection_total - 1)
                  && !ozone_is_current_entry_settings(selection))
               ozone_start_cursor_wiggle(ozone, MENU_ACTION_DOWN);

            if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
                  && (    (ozone->flags  & OZONE_FLAG_IS_PLAYLIST)
                      || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
                  && !menu_is_running_quick_menu())))
               return MENU_ACTION_NOOP;

            break;
         }

         if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
            ozone_leave_sidebar(ozone, ozone_collapse_sidebar, tag,
                  settings->uints.menu_remember_selection);

         new_action    = MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL;
         break;
      case MENU_ACTION_OK:
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;

         if (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
            ozone->flags |= OZONE_FLAG_SKIP_THUMBNAIL_RESET;

         /* Open fullscreen thumbnail with Ok when core is running
            to prevent accidental imageviewer core launch */
         if (     (ozone->flags & OZONE_FLAG_LIBRETRO_RUNNING)
               && (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
               && (ozone->flags & OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE)
               && (ozone->show_thumbnail_bar))
         {
            /* Allow launch if already using "imageviewer" core */
            if (string_is_equal(runloop_state_get_ptr()->system.info.library_name, "Image Viewer"))
               break;

            if (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               ozone_hide_fullscreen_thumbnails(ozone, true);
            else
               ozone_show_fullscreen_thumbnails(ozone);
            new_action     = MENU_ACTION_NOOP;
            break;
         }

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               || (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         {
            ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_hide_fullscreen_thumbnails(ozone, true);
            if (     (!(ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
                  && (!(ozone->flags & OZONE_FLAG_IS_PLAYLIST))
                  && (!(ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)))
               new_action = MENU_ACTION_NOOP;
            break;
         }

         /* Configuration load must reset depth according to new menu
          * location, otherwise sidebar gets stuck in wrong position */
         {
            const menu_rows_t *list = menu_st->entries.list ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
            if (list->size)
            {
               if (!strcmp(list->list[list->size - 1].label,
                   MENU_ENUM_LABEL_CONFIGURATIONS_STR))
                  ozone->flags2 |= OZONE_FLAG2_RESET_DEPTH;
            }
         }

         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            ozone_refresh_sidebars(ozone, ozone_collapse_sidebar, VIDEO_SCALE_H(ozone->last_dims));
            if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
               ozone_leave_sidebar(ozone, ozone_collapse_sidebar, tag,
                     settings->uints.menu_remember_selection);
            new_action = MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL;
            break;
         }

         /* Make transition smoother for single-click playlist launching */
         if (     settings->bools.input_menu_singleclick_playlists
               && (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST))
         {
            if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
            {
#if defined(HAVE_LIBRETRODB)
               unsigned type = menu_entries_get_type(menu_st->selection_ptr);
               if (     type == FILE_TYPE_RDB
                     || type == FILE_TYPE_PLAIN
                     || !menu_explore_is_content_list())
                  break;
#endif
            }
            ozone->animations.list_alpha = 0.0f;
            ozone->draw_entry_hold_until = menu_driver_get_current_time()
                  + MENU_DRAW_ENTRY_DELAY;
         }
         break;
      case MENU_ACTION_CANCEL:
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;

         if (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
            ozone->flags |= OZONE_FLAG_SKIP_THUMBNAIL_RESET;

         if (menu_settings_search_active())
            break;

         /* If this is a playlist, handle 'backing out'
          * of a search, if required */
         if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            if (menu_entries_search_get_terms())
               break;

         /* Limit previous sidebar selection if playlist is deleted */
         if (ozone->categories_selection_ptr > ozone->system_tab_end + ozone->horizontal_list.size)
            ozone->categories_selection_ptr = ozone->system_tab_end + ozone->horizontal_list.size;

         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* Go back to main menu tab */
            if (     ozone->categories_selection_ptr != 0
                  && settings->bools.input_menu_allow_tabs_back)
            {
               ozone_sidebar_goto(ozone, 0);
#ifdef HAVE_AUDIOMIXER
               audio_driver_mixer_play_scroll_sound(true);
#endif
            }
            else
            {
               /* Jump to first item on Main Menu */
               if (ozone->categories_selection_ptr < ARRAY_SIZE(ozone->tab_selection))
                  ozone->tab_selection[ozone->categories_selection_ptr] = 0;
               menu_st->selection_ptr = 0;
            }

            new_action = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
            break;
         }
         else if (ozone->depth == 1
               && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
                     | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS)))
         {
            /* Reset sidebar selection to Main Menu if stuck */
            if (!ozone->show_sidebar && ozone->categories_selection_ptr > 0)
               ozone_change_tab(ozone, MENU_ENUM_LABEL_MAIN_MENU, MENU_SETTINGS);

            /* Jump to first item on Main Menu */
            menu_st->selection_ptr = 0;
            ozone_selection_changed(ozone, false);
         }

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               || (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         {
            ozone->flags  &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
            ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
            ozone_hide_fullscreen_thumbnails(ozone, true);
            new_action     = MENU_ACTION_NOOP;
            break;
         }

         if (menu_stack_size == 1)
         {
            ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, tag);
            new_action = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE;
         }

         /* Return from manage playlist quick access back to sidebar */
         if (    (ozone->flags2 & OZONE_FLAG2_PENDING_CURSOR_IN_SIDEBAR)
               && ozone->depth == 2)
         {
            ozone->flags2 &= ~OZONE_FLAG2_PENDING_CURSOR_IN_SIDEBAR;
            ozone->flags  |=  OZONE_FLAG_CURSOR_IN_SIDEBAR;
            ozone_sidebar_goto(ozone, ozone->categories_selection_ptr);
         }
         break;
      case MENU_ACTION_SCROLL_UP:
         /* Descend 10 items or to previous alphabet (Z towards A) */

         /* Scroll sidebar tabs */
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection       = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            new_selection              = tab_selection;

            if (menu_st->scroll.mode == MENU_SCROLL_PAGE)
            {
               if (tab_selection >= (size_t)ozone->system_tab_end + 11)
                  new_selection        = tab_selection - 10;
               else
                  new_selection        = ozone->system_tab_end + 1;
            }
            else if (ozone->sidebar_index_size)
            {
               /* Alphabetical scroll */
               size_t l                = ozone->sidebar_index_size - 1;

               while (  l
                     && ozone->sidebar_index_list[l - 1] >= tab_selection)
                  l--;

               if (l > 0)
                  new_selection        = ozone->sidebar_index_list[l - 1];
            }

            if (tab_selection < (size_t)(ozone->system_tab_end + 1))
               new_selection           = 0;
            else if (tab_selection > ozone->system_tab_end - new_selection)
               new_selection           = ozone->system_tab_end + 1;

            if (new_selection != tab_selection)
               ozone_sidebar_goto(ozone, new_selection);

            new_action         = MENU_ACTION_NOOP;
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != tab_selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
            return MENU_ACTION_NOOP;

         /* If pointer is active and current selection
          * is off screen, auto select *last* item */
         if (ozone->flags & OZONE_FLAG_CURSOR_MODE)
            if (!OZONE_ENTRY_ONSCREEN(ozone, selection))
               ozone_auto_select_onscreen_entry(ozone,
                     OZONE_ONSCREEN_ENTRY_LAST);
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         break;
      case MENU_ACTION_SCROLL_DOWN:
         /* Ascend 10 items or to next alphabet (A towards Z) */

         /* Scroll sidebar tabs */
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection       = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            new_selection              = (int)tab_selection;

            if (menu_st->scroll.mode == MENU_SCROLL_PAGE)
               new_selection           = (int)(tab_selection + 10);
            else if (tab_selection < (size_t)(ozone->system_tab_end + 1))
               new_selection           = ozone->system_tab_end + 1;
            else if (ozone->sidebar_index_size)
            {
               /* Alphabetical scroll */
               size_t l                = 0;

               while (  (l < (size_t)(ozone->sidebar_index_size - 1))
                     && (ozone->sidebar_index_list[l + 1] <= tab_selection))
                  l++;

               if (l < (size_t)(ozone->sidebar_index_size - 1))
                  new_selection        = ozone->sidebar_index_list[l + 1];
               else if (l == (size_t)(ozone->sidebar_index_size - 1))
                  new_selection        = ozone->system_tab_end + horizontal_list_size;
            }

            if (new_selection > ozone->system_tab_end + horizontal_list_size)
               new_selection           = ozone->system_tab_end + horizontal_list_size;

            if (new_selection != tab_selection)
               ozone_sidebar_goto(ozone, new_selection);

            new_action         = MENU_ACTION_NOOP;
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != tab_selection)
               audio_driver_mixer_play_scroll_sound(false);
#endif
            break;
         }

         if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               && (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
            return MENU_ACTION_NOOP;

         /* If pointer is active and current selection
          * is off screen, auto select *first* item */
         if (     (ozone->flags & OZONE_FLAG_CURSOR_MODE)
               && (!OZONE_ENTRY_ONSCREEN(ozone, selection)))
            ozone_auto_select_onscreen_entry(ozone, OZONE_ONSCREEN_ENTRY_FIRST);
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         break;
      case MENU_ACTION_SCROLL_HOME:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection       = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            new_selection              = 0;

            if (tab_selection > ozone->system_tab_end)
               new_selection           = ozone->system_tab_end + 1;

            if (new_selection != tab_selection)
               ozone_sidebar_goto(ozone, new_selection);

            new_action         = MENU_ACTION_NOOP;
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != tab_selection)
               audio_driver_mixer_play_scroll_sound(true);
#endif
            break;
         }
         break;
      case MENU_ACTION_SCROLL_END:
         if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         {
            /* If cursor is active, ensure we target
             * an on screen category */
            size_t tab_selection       = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
                  ? ozone_get_onscreen_category_selection(ozone)
                  : ozone->categories_selection_ptr;

            new_selection              = ozone->system_tab_end + horizontal_list_size;

            if (new_selection != tab_selection)
               ozone_sidebar_goto(ozone, new_selection);

            new_action         = MENU_ACTION_NOOP;
            ozone->flags      &= ~OZONE_FLAG_CURSOR_MODE;

#ifdef HAVE_AUDIOMIXER
            if (new_selection != tab_selection)
               audio_driver_mixer_play_scroll_sound(false);
#endif
            break;
         }
         break;
      case MENU_ACTION_INFO:
         if (ozone_cover_details_available(ozone))
         {
            ozone->cover_details_open = !ozone->cover_details_open;
            ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
            new_action = MENU_ACTION_NOOP;
         }
         /* If we currently viewing a playlist with
          * dual thumbnails, toggle the content metadata
          * override */
         else if (ozone_metadata_override_available(ozone,
                  settings->uints.menu_left_thumbnails))
         {
            ozone_toggle_metadata_override(ozone);
            new_action = MENU_ACTION_NOOP;
         }
         /* ...and since the user is likely to trigger
          * 'INFO' actions on invalid playlist entries,
          * suppress this action entirely when viewing
          * playlists under all other conditions
          * > Playlists have no 'INFO' entries - the
          *   user is just greeted with a useless
          *   'no information available' message
          * > It is incredibly annoying to inadvertently
          *   trigger this message when you just want to
          *   toggle metadata... */
         else if ((ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && (ozone->show_thumbnail_bar || ozone_uses_cover_details(ozone)))
            new_action = MENU_ACTION_NOOP;

         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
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
         if (     settings->bools.input_menu_singleclick_playlists
               && ozone->animations.list_alpha < 1.0f)
         {
            ozone_animation_list_alpha(ozone, true);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      default:
         break;
   }

   return new_action;
}

/* Menu entry action callback */
#ifdef HAVE_NETWORKING
#include "../../tasks/tasks_internal.h"
#endif
#include "ozone_home.h"

static void ozone_queue_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, const ozone_queue_page_t *p,
      int x, int top, int row)
{
   int w = (int)VIDEO_SCALE_W(dims) - x;
   int pad = row / 4;
   unsigned i;
   char title[128];
   gfx_display_draw_quad(disp, userdata, dims, x, top,
         VIDEO_SCALE_PACK(w, row * (OZONE_QUEUE_ROWS + 1)), dims,
         ozone->theme->background, NULL);
   snprintf(title, sizeof(title), "%s   %u / %u",
         msg_hash_to_str(p->picture ? MENU_ENUM_LABEL_VALUE_IMAGES_TAB
            : MSG_OZONE_PLAYBACK_QUEUE), p->playing, p->count);
   ozone_home_text_aligned(ozone, dims, title, x + pad, top + row / 2,
         w - 2 * pad, ozone->theme->text_rgba, true, true);
   for (i = 0; i < OZONE_QUEUE_ROWS && i <= p->count - p->first; i++)
   {
      int y = top + (i + 1) * row;
      bool focused = p->first + i == p->focus;
      if (focused)
         gfx_display_draw_quad(disp, userdata, dims, x, y,
               VIDEO_SCALE_PACK(w, row), dims, ozone->theme->selection, NULL);
      if (p->first + i == p->playing)
         gfx_display_draw_quad(disp, userdata, dims, x, y + pad / 2,
               VIDEO_SCALE_PACK(MAX(2, pad / 3), row - pad), dims,
               ozone->theme->selection_border, NULL);
      ozone_home_text_aligned(ozone, dims, p->names[i], x + pad, y + row / 2,
            w - 2 * pad, focused ? ozone->theme->text_selected_rgba
            : ozone->theme->text_rgba, false, true);
   }
   font_flush(dims, &ozone->fonts.entries_label);
}

#include "ozone_netplay.h"
#include "ozone_views.h"
#ifdef HAVE_OVERLAY
#include "ozone_layouts.h"
#endif

/* Try local game artwork once when a playlist lookup misses. Prefer
 * ICON0 for the cover and PIC1 for a second Classic preview. */
static void ozone_playstation_fallback(playlist_t *playlist, size_t index,
      gfx_thumbnail_t *thumbnail, unsigned threshold, bool icon, bool alternate)
{
   char path[PATH_MAX_LENGTH];
   if (!ozone_home_playstation_art(playlist, index, icon, path))
      return;
   gfx_thumbnail_request_file(path, thumbnail, threshold);
   if (alternate && thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING
         && ozone_home_playstation_art(playlist, index, !icon, path))
      gfx_thumbnail_request_file(path, thumbnail, threshold);
}

#include "ozone_classic.h"

/* Keep the real dropdown list live for its setting callbacks. Only the
 * visible parent rows need to survive the list replacement. */
static void ozone_dropdown_layout(ozone_handle_t *ozone, size_t count,
      size_t focus)
{
   ozone_dropdown_t *d = &ozone->dropdown;
   int w = VIDEO_SCALE_W(ozone->last_dims);
   int top = ozone->dimensions.header_height + 3 * ozone->dimensions.spacer_5px;
   int bottom = VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height
         - 3 * ozone->dimensions.spacer_5px;
   int margin = MIN(w / 8, ozone_get_entries_padding(ozone));
   int available = MAX(1, bottom - top);
   int width = w < (int)VIDEO_SCALE_H(ozone->last_dims) ? w / 2 : w / 3;
   size_t previous = d->visible;

   d->row = MAX(1, MIN(available, ozone->dimensions.entry_height * 5 / 4));
   d->visible = MIN(count, (size_t)MAX(1, available / d->row));
   if (w < (int)VIDEO_SCALE_H(ozone->last_dims) && count <= d->visible
         && d->anchor + ((int)count + 1) * d->row <= bottom)
   {
      /* A compact portrait list fits below the label, leaving room for
       * longer choices such as audio device names. */
      width = w * 2 / 3;
      top = MAX(top, d->anchor + d->row);
   }
   d->width = MAX(1, MIN(w - 2 * margin, MAX(width, 5 * d->row)));
   d->x = MAX(0, w - margin - d->width);
   d->y = MAX(top, MIN(d->anchor, bottom - (int)d->visible * d->row));
   /* Centre the initial selection and keep its neighbours in view on resize. */
   if (previous != d->visible)
   {
      d->first = focus > d->visible / 2 ? focus - d->visible / 2 : 0;
      if (d->captured)
         d->dragged = true;
   }
   if (focus < d->first)
      d->first = focus;
   else if (d->visible && focus - d->first >= d->visible)
      d->first = focus - d->visible + 1;
   d->first = MIN(d->first, count - d->visible);
}

static size_t ozone_dropdown_hit(const ozone_dropdown_t *d, int x, int y)
{
   if (x < d->x || x >= d->x + d->width || y < d->y
         || y >= d->y + (int)d->visible * d->row)
      return OZONE_ENTRY_NONE;
   return d->first + (y - d->y) / d->row;
}

static void ozone_dropdown_move(ozone_handle_t *ozone, int delta)
{
   struct menu_state *st = menu_state_get_ptr();
   size_t count = MENU_LIST_GET_SELECTION(st->entries.list, 0)->size;
   int64_t next = (int64_t)st->selection_ptr + delta;
   if (!count)
      return;
   if (next < 0)
      next = 0;
   else if ((size_t)next >= count)
      next = count - 1;
   st->selection_ptr = (size_t)next;
   ozone_dropdown_layout(ozone, count, st->selection_ptr);
}

static int ozone_dropdown_action(ozone_handle_t *ozone, enum menu_action action)
{
   struct menu_state *st = menu_state_get_ptr();
   size_t count = MENU_LIST_GET_SELECTION(st->entries.list, 0)->size;
   int page = (int)ozone->dropdown.visible;
   switch (action)
   {
      case MENU_ACTION_SCROLL_UP:
      case MENU_ACTION_SCROLL_DOWN:
         ozone_dropdown_move(ozone, action == MENU_ACTION_SCROLL_UP ? -page : page);
         break;
      case MENU_ACTION_SCROLL_HOME:
      case MENU_ACTION_SCROLL_END:
         ozone_dropdown_move(ozone, action == MENU_ACTION_SCROLL_HOME ? -(int)count : (int)count);
         break;
      case MENU_ACTION_CANCEL:
      case MENU_ACTION_OK:
      case MENU_ACTION_SELECT:
         if (st->selection_ptr < count)
         {
            struct menu_row_view entry;
            char path[NAME_MAX_LENGTH], label[MENU_LABEL_MAX_LENGTH];
            MENU_ENTRY_INITIALIZE(entry);
            entry.path_buffer = path;
            entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
            menu_entry_get(&entry, 0, st->selection_ptr, NULL, false);
            menu_entry_keep_label(&entry, label);
            return generic_menu_entry_action(ozone, &entry, st->selection_ptr,
                  action == MENU_ACTION_CANCEL ? action : MENU_ACTION_OK);
         }
         break;
      default:
         break;
   }
   return 0;
}

static void ozone_dropdown_scroll(ozone_dropdown_t *d, int64_t first)
{
   struct menu_state *st = menu_state_get_ptr();
   size_t count = MENU_LIST_GET_SELECTION(st->entries.list, 0)->size;
   if (!d->visible || count < d->visible)
      return;
   d->first = MIN((size_t)MAX(0, first), count - d->visible);
   st->selection_ptr = MAX(d->first, MIN(st->selection_ptr, d->first + d->visible - 1));
}

static int ozone_dropdown_thumb(const ozone_dropdown_t *d, size_t count, int gap)
{
   return MAX(gap, (int)(d->row * d->visible * d->visible / count));
}

static void ozone_dropdown_track(ozone_handle_t *ozone, int y)
{
   ozone_dropdown_t *d = &ozone->dropdown;
   size_t count = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0)->size;
   if (count > d->visible)
   {
      int thumb = ozone_dropdown_thumb(d, count, MAX(1, ozone->dimensions.spacer_5px));
      int range = d->row * (int)d->visible - thumb;
      if (range > 0)
         ozone_dropdown_scroll(d, ((int64_t)(y - d->y - thumb / 2)
               * (int64_t)(count - d->visible) + range / 2) / range);
   }
}

static void ozone_dropdown_pointer(ozone_handle_t *ozone)
{
   ozone_dropdown_t *d = &ozone->dropdown;
   struct menu_state *st = menu_state_get_ptr();
   int x, y;
   menu_input_get_pointer_state(&ozone->pointer);
   x = VIDEO_POS_X(ozone->pointer.pos);
   y = VIDEO_POS_Y(ozone->pointer.pos);
   if (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
   {
      if (!d->captured)
         return;
      if (d->scrollbar)
         ozone_dropdown_track(ozone, y);
      else if (d->pressed != OZONE_ENTRY_NONE && (ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      {
         int rows = (d->drag_y - y) / d->row;
         d->dragged = true;
         if (rows)
         {
            d->drag_y -= rows * d->row;
            ozone_dropdown_scroll(d, (int64_t)d->first + rows);
         }
      }
   }
   else if (ozone->pointer.type == MENU_POINTER_MOUSE && d->pos != ozone->pointer.pos
         && !(ozone->pointer.flags & MENU_INP_PTR_FLG_RESET))
   {
      size_t hit = ozone_dropdown_hit(d, x, y);
      if (hit != OZONE_ENTRY_NONE)
         st->selection_ptr = hit;
   }
   d->pos = ozone->pointer.pos;
}

static int ozone_menu_entry_action(
      void *userdata,
      struct menu_row_view *entry,
      size_t i,
      enum menu_action action)
{
   struct menu_row_view new_entry;
   ozone_handle_t *ozone       = (ozone_handle_t*)userdata;
   struct menu_state *menu_st  = menu_state_get_ptr();
   settings_t *settings        = config_get_ptr();
   struct menu_row_view *entry_ptr     = entry;
   size_t selection            = i;
   /* Process input action */
   enum menu_action new_action;
   size_t new_selection;
   if (ozone->dropdown.depth)
   {
      if (action != MENU_ACTION_NOOP && ozone->dropdown.captured)
         ozone->dropdown.dragged = true;
      /* Keep repeat acceleration, sounds and narration for normal navigation. */
      switch (action)
      {
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
         case MENU_ACTION_OK:
         case MENU_ACTION_CANCEL:
            return generic_menu_entry_action(ozone, entry, i, action);
         default:
            return ozone_dropdown_action(ozone, action);
      }
   }
   if (ozone->classic_editor.open)
   {
      menu_main_input(&ozone->classic_editor, action);
      return 0;
   }
#ifdef HAVE_GFX_WIDGETS
   if (ozone->views_edit.mode && ozone_views_open(ozone)
         && !ozone->more_open && !menu_input_dialog_get_display_kb()
         && ozone_views_edit_action(ozone, action))
      return 0;
#endif
   if (ozone->player.active && !ozone->more_open && !ozone->home.context.count
         && !menu_input_dialog_get_display_kb() && ozone_player_action(ozone, action))
   {
      if (action != MENU_ACTION_NOOP)
      {
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         ozone->net_press = 0;
      }
      return 0;
   }
   /* Commit a dock press once, only while the same shortcut is selected. */
   if (ozone->home.dock_press_time)
   {
      ozone_home_t *h = &ozone->home;
      if (action == MENU_ACTION_CANCEL || !h->active || !h->lower
            || h->classic || !ozone_home_root(ozone) || h->button >= h->shortcuts
            || h->dock[h->button].id != h->pressed_shortcut
            || settings->uints.menu_ozone_main_menu_layout)
      {
         h->dock_press_time = h->settings_fade_time = 0;
         h->settings_fading_out = false;
         return 0;
      }
      if (!h->settings_fading_out)
      {
         if (!ozone->reduce_motion &&
               menu_driver_get_current_time() - h->dock_press_time < OZ_DOCK_PRESS)
            return 0;
         h->dock_press_time = 0;
         return ozone_home_activate_now(ozone, MENU_ENUM_LABEL_RUN);
      }
   }
   /* Switch lists at full opacity, before any row is used for input. */
   if (ozone->home.settings_fading_out)
   {
      ozone_home_t *h = &ozone->home;
      retro_time_t now = menu_driver_get_current_time();
      bool opening = h->active && ozone_home_root(ozone);
      if ((!opening && !h->panes.width) || settings->uints.menu_ozone_main_menu_layout
            || (opening && action == MENU_ACTION_CANCEL))
      {
         h->settings_fading_out = false;
         h->settings_fade_time = 0;
         return 0;
      }
      if (!ozone->reduce_motion && now - h->settings_fade_time < OZ_SETTINGS_OUT)
         return 0;
      h->settings_fading_out = false;
      /* Carry any partial frame past the switch into the fade-in. */
      h->settings_fade_time += OZ_SETTINGS_OUT;
      if (opening)
      {
         h->active = false;
         ozone_home_clear(h);
         return ozone_home_open_settings(ozone);
      }
      return ozone_home_close_settings(ozone, entry, i);
   }
   if (ozone->home.settings_fade_time &&
         menu_driver_get_current_time() - ozone->home.settings_fade_time >= OZ_SETTINGS_IN)
      ozone->home.settings_fade_time = 0;
   /* A large playlist can finish several frames after the tile press.
    * Only follow the original request while still idle on that tab. */
   if (ozone->home.pending_path)
   {
      if (ozone->home.pending_action == MENU_ENUM_LABEL_DELETE_PLAYLIST
            || ozone->home.pending_action == MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST)
      {
         if (action != MENU_ACTION_NOOP || settings->bools.kiosk_mode_enable
               || ozone->categories_selection_ptr || ozone->depth > 2
               || (ozone->depth == 1 && !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH)))
            ozone_home_cancel_pending(&ozone->home);
         else if (ozone->depth == 2 && !playlist_init_cached_pending())
            return ozone_home_manager_ready(ozone);
      }
      else if (ozone->home.return_depth && action != MENU_ACTION_NOOP
            && ozone->depth == 1 && !settings->uints.menu_ozone_main_menu_layout
            && ozone->categories_selection_ptr == ozone->home.pending_tab)
      {
         /* Consume the interruption before it reaches the hidden playlist. */
         ozone_home_restore_game(ozone);
         return 0;
      }
      else if (action != MENU_ACTION_NOOP || ozone->depth != 1
            || ozone->categories_selection_ptr != ozone->home.pending_tab
            || ozone->more_open || settings->uints.menu_ozone_main_menu_layout)
         ozone_home_cancel_pending(&ozone->home);
      else if (!ozone_home_playlist_pending())
      {
         char *path = ozone->home.pending_path;
         ozone->home.pending_path = NULL;
         return ozone_home_dispatch(ozone, OZ_HOME_RECENT, 0, path,
               ozone->home.pending_action);
      }
   }
   if (ozone->more_open)
   {
      action = ozone_more_input(ozone, menu_st, action);
      if (action == MENU_ACTION_NOOP)
         return 0;
   }
   if (!settings->uints.menu_ozone_main_menu_layout && !ozone->more_open)
   {
      if (ozone->home.context.count)
         return ozone_home_context_input(ozone, action);
      /* A pop can restore the Home root before the next render
       * rebuilds its tiles. Never pass a second Back to Classic. */
      if (action == MENU_ACTION_CANCEL && !ozone->home.active
            && !ozone->home.classic && ozone_home_root(ozone))
         return 0;
      if (action == MENU_ACTION_SEARCH && ozone->home.active
            && ozone->home.grid && !ozone->home.browser.lists && ozone_home_root(ozone))
      {
         if (!settings->bools.menu_disable_search_button && !ozone->home.browser.popup)
            ozone_grid_search(&ozone->home.browser);
         return 0;
      }
      if (ozone->home.active && ozone_home_root(ozone)
            && action != MENU_ACTION_NOOP && action != MENU_ACTION_SEARCH && action != MENU_ACTION_RESUME)
         return ozone_home_input(ozone, action, settings);
      if (action == MENU_ACTION_START && ozone_home_start_available(ozone))
      {
         ozone_home_return(ozone);
         return 0;
      }
   }
   if (ozone_views_open(ozone) && !ozone->more_open
         && !menu_input_dialog_get_display_kb() && ozone_views_action(ozone, action))
      return 0;
   if (ozone_net_root(ozone) && !ozone->more_open
         && !menu_input_dialog_get_display_kb())
   {
#ifdef HAVE_OVERLAY
      if (ozone_layout_input(ozone, menu_st, action))
         return 0;
#endif
      switch (action)
      {
         case MENU_ACTION_SCAN:
            ozone_net_edit(ozone, false);
            return 0;
         case MENU_ACTION_CANCEL:
            if (ozone->depth != 1)
               break;
            ozone_home_return(ozone);
            return 0;
         case MENU_ACTION_LEFT:
         case MENU_ACTION_RIGHT:
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
         case MENU_ACTION_SCROLL_UP:
         case MENU_ACTION_SCROLL_DOWN:
            ozone_net_move(ozone, action);
            return 0;
         default:
            break;
      }
   }
   if (ozone->home.panes.width && !ozone->more_dispatching
         && action != MENU_ACTION_NOOP
         && !menu_input_dialog_get_display_kb())
   {
      ozone_settings_panes_t *p = &ozone->home.panes;
      /* A navigation action takes ownership from a scroll or held tap. */
      p->reveal = true;
      if (p->pressed || p->controls_pressed)
      {
         p->pressed = p->controls_pressed = false;
         p->suppress_release = true;
      }
      menu_st->input_state.pointer.y_accel = 0.0f;
      ozone->pointer.y_accel = 0.0f;
      ozone->wheel_notches = 0;
      ozone->entries_coasting = p->coasting = false;
      if (action == MENU_ACTION_CANCEL || (action == MENU_ACTION_LEFT &&
               (p->focus || !ozone_row_handles_left(MENU_LIST_GET_SELECTION(menu_st->entries.list, 0), i))))
      {
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         if (action == MENU_ACTION_LEFT && p->focus)
         {
            ozone_start_cursor_wiggle(ozone, MENU_ACTION_LEFT);
            return 0;
         }
         if (!p->focus)
         {
            p->focus = true;
            return 0;
         }
         /* The category and Settings are one screen. */
         if (!ozone->reduce_motion)
         {
            ozone_home_fade_out(&ozone->home);
            return 0;
         }
         return ozone_home_close_settings(ozone, entry, i);
      }
      if (p->focus)
      {
         if (action == MENU_ACTION_OK || action == MENU_ACTION_RIGHT)
         {
            size_t first = ozone->first_onscreen_entry;
            size_t last  = ozone->last_onscreen_entry;
            if (first <= last && last < MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size
                  && !OZONE_ENTRY_ONSCREEN(ozone, menu_st->selection_ptr))
               menu_st->selection_ptr = first + (last - first) / 2;
            ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
            p->focus = false;
            return 0;
         }
         if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN
               || action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
         {
            int step = action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN
                  ? MAX(1, (int)p->visible) : 1;
            int next = (int)p->category + (action == MENU_ACTION_UP
                  || action == MENU_ACTION_SCROLL_UP ? -step : step);
            bool wrap = settings->bools.menu_navigation_wraparound_enable;
            if (next < 0)
               next = wrap && !p->category ? (int)p->count - 1 : 0;
            if (next >= (int)p->count)
               next = wrap && p->category + 1 == p->count ? 0 : (int)p->count - 1;
            return ozone_settings_select(ozone, entry, i, next);
         }
         if (action != MENU_ACTION_SEARCH && action != MENU_ACTION_RESUME)
            return 0;
      }
   }
   new_action = ozone_parse_menu_entry_action(ozone,
         settings->bools.menu_navigation_wraparound_enable,
         settings->bools.ozone_collapse_sidebar,
         action);
   /* Check whether current selection has changed
    * (due to automatic on screen entry selection...) */
   ozone->more_dispatching = false;
   new_selection = menu_st->selection_ptr;

   /* An explicit action is about the selection again; a compute it
    * raises must place the selection, not keep an old view. */
   ozone->preserve_scroll_on_compute = false;

   if (new_action == MENU_ACTION_OK && ozone_home_root(ozone)
         && !settings->bools.kiosk_mode_enable)
   {
      menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      if (new_selection < rows->size && (int)new_selection == menu_main_row(rows, OZ_CLASSIC_EDIT))
      {
         menu_main_editor_t *e = &ozone->classic_editor;
         e->open = true;
         e->advanced = false;
         e->at = e->last = e->selection = e->first = 0;
         e->press = -1;
         e->pointer = ozone->pointer.pos;
         menu_main_read(e->history, settings, false);
         menu_main_index(e);
         return 0;
      }
   }

   if (new_selection != selection)
   {
      /* Selection has changed - must update
       * entry pointer */
      MENU_ENTRY_INITIALIZE(new_entry);
      menu_entry_get(&new_entry, 0, new_selection, NULL, true);
      entry_ptr                = &new_entry;
   }

   /* Right may fast-scroll a submenu row. Only bounce when it stays
    * put, never when entering the pane or adjusting a setting. */
   {
      bool check_right = new_action == MENU_ACTION_RIGHT && ozone->home.panes.width
            && !ozone->home.panes.focus && !menu_settings_search_active()
            && !ozone_is_current_entry_settings(new_selection);
      int result = (new_action == MENU_ACTION_OK || new_action == MENU_ACTION_SELECT)
            && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            && menu_entries_get_type(new_selection) == FILE_TYPE_RPL_ENTRY
            ? menu_playlist_entry_action(userdata, new_selection, new_action == MENU_ACTION_OK
                  && !config_get_ptr()->uints.playlist_entry_action)
            : generic_menu_entry_action(userdata, entry_ptr,
            new_selection, new_action);
      if (ozone->home.return_depth && !ozone->home.pending_path)
         ozone_home_restore_game(ozone);
      if (check_right && menu_st->selection_ptr == new_selection && ozone->home.panes.width)
         ozone_start_cursor_wiggle(ozone, MENU_ACTION_RIGHT);
      return result;
   }
}

static void ozone_menu_animation_update_time(
      float *ticker_pixel_increment,
      unsigned video_dims)
{
   gfx_display_t *p_disp      = disp_get_ptr();
   settings_t *settings       = config_get_ptr();
   /* Ozone uses DPI scaling
    * > Smooth ticker scaling multiplier is
    *   gfx_display_get_dpi_scale() multiplied by
    *   a small correction factor to achieve a
    *   default scroll speed equal to that of the
    *   non-smooth ticker */
   *(ticker_pixel_increment) *= gfx_display_get_dpi_scale(p_disp,
         settings, video_dims, false, false) * 0.5f;
}

static float ozone_limit_scale(unsigned dims, float scale)
{
   /* Reserve at least two thirds of the width for content. */
   float max_width = (float)VIDEO_SCALE_W(dims) / 3.0f;
   return SIDEBAR_WIDTH * scale > max_width
         ? max_width / SIDEBAR_WIDTH : scale;
}

static void *ozone_init(void **userdata, bool video_is_threaded)
{
   static const gfx_display_scale_policy_t policy = {
      ozone_limit_scale, NULL, false
   };
   unsigned out_dims;
   unsigned i;
   bool fallback_color_theme           = false;
   ozone_handle_t *ozone               = NULL;
   settings_t *settings                = config_get_ptr();
   gfx_animation_t *p_anim             = anim_get_ptr();
   gfx_display_t *p_disp               = disp_get_ptr();
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = (menu_handle_t*)calloc(1, sizeof(*menu));
   const char *color_theme             = settings->arrays.menu_ozone_color_theme;
   const char *directory_assets        = settings->paths.directory_assets;

   if (!menu)
      return NULL;
   if (!(ozone = (ozone_handle_t*)calloc(1, sizeof(ozone_handle_t))))
      goto error;

   p_disp->scale_policy = &policy;

   gfx_thumbnail_init_blank(&ozone_side_media);
   gfx_thumbnail_init_blank(&ozone->thumbnails.previous_picture);
   ozone->reduce_motion = settings->bools.ozone_reduce_motion;
   ozone->more_ticker_selection = OZONE_ENTRY_NONE;
   ozone_ptr_init(&ozone->pending_theme, NULL);
   *userdata = ozone;

   for (i = 0; i < 16; i++)
      ozone->pure_white[i]                      = 1.00f;

   out_dims = video_driver_get_output_dims();

   /* Also used as a tag for cursor animation */
   ozone->default_theme                         = &ozone_theme_dark; 

   ozone->last_framebuffer_opacity              = -1.0f;
   ozone->last_dims                             = out_dims;
   ozone->last_scale_factor                     = gfx_display_get_dpi_scale(p_disp,
         settings, out_dims, false, false);
   ozone->last_thumbnail_scale_factor           = settings->floats.ozone_thumbnail_scale_factor;

   ozone->entries_old                           = NULL;
   ozone->entries_old_size                      = 0;

   ozone->flags                                |= OZONE_FLAG_DRAW_SIDEBAR;
   ozone->sidebar_offset                        = 0;
   ozone->categories_selection_ptr              = 0;

   ozone->flags                                |= OZONE_FLAG_FIRST_FRAME;

   ozone->animations.left_thumbnail_alpha       = 1.0f;
   ozone->animations.sidebar_text_alpha         = 1.0f;
   ozone->animations.thumbnail_bar_position     = 0.0f;
   ozone->dimensions_sidebar_width              = 0.0f;

   ozone->num_search_terms_old                  = 0;

   ozone->flags2                               &= ~OZONE_FLAG2_CURSOR_WIGGLING;
   ozone->flags2                               &= ~OZONE_FLAG2_BLOCK_ANIMATION;

   if (!(ozone->screensaver = menu_screensaver_init()))
      goto error;

   ozone->animations.fullscreen_thumbnail_alpha = 0.0f;
   ozone->fullscreen_thumbnail_selection        = 0;
   ozone->fullscreen_thumbnail_label[0]         = '\0';
   ozone->savestate_thumbnail_file_path[0]      = '\0';
   ozone->savestate_thumbnail_key = 0;

   ozone->thumbnails.pending                    = OZONE_PENDING_THUMBNAIL_NONE;
   ozone->thumbnails.stream_delay               = OZONE_THUMBNAIL_STREAM_DELAY;
   gfx_thumbnail_set_stream_delay(ozone->thumbnails.stream_delay);
   gfx_thumbnail_set_fade_duration(-1.0f);
   gfx_thumbnail_set_fade_missing(false);

   ozone_sidebar_update_collapse(ozone, settings->bools.ozone_collapse_sidebar, false);
   ozone_refresh_system_tabs_list(ozone);

   for (i = 0; i < OZONE_TAB_MAX_LENGTH; i++)
      ozone->tab_selection[i]                   = 0;

   menu_st->flags                 &=  ~MENU_ST_FLAG_PREVENT_POPULATE;

   /* TODO/FIXME - we don't use framebuffer at all
    * for Ozone, we should refactor this dependency
    * away. */
   p_disp->framebuf_dims   = out_dims;

   ozone->horizontal_list.list                  = NULL;
   ozone->horizontal_list.capacity              = 0;
   ozone->horizontal_list.size                  = 0;

   ozone_init_horizontal_list(ozone, settings);

   /* Theme */
   if (settings->bools.menu_use_preferred_system_color_theme)
   {
#ifdef HAVE_LIBNX
      if (R_SUCCEEDED(setsysInitialize()))
      {
         ColorSetId theme;
         setsysGetColorSetId(&theme);
         color_theme = (theme == ColorSetId_Dark) ? "basic_black" : "basic_white";
         ozone_set_color_theme(ozone, color_theme);
         configuration_set_string(settings,
               settings->arrays.menu_ozone_color_theme, color_theme);
         configuration_set_bool(settings,
               settings->bools.menu_preferred_system_color_theme_set, true);
         setsysExit();
      }
      else
#endif
         fallback_color_theme                   = true;
   }
   else
      fallback_color_theme                      = true;

   if (fallback_color_theme)
      ozone_set_color_theme(ozone, color_theme);

   ozone_omarchy_alive = true;
   if (ozone->theme == &ozone_theme_omarchy)
   {
      ozone_omarchy_palette_t *p = ozone_omarchy_palette_new();
      ozone->omarchy_active      = true;
      if (p)
      {
         ozone_omarchy_parse(p);
         ozone_omarchy_publish(p);
      }
   }

   ozone->flags                                &= ~OZONE_FLAG_NEED_COMPUTE;
   ozone->animations.scroll_y                   = 0.0f;
   ozone->animations.scroll_y_sidebar           = 0.0f;

   ozone->first_onscreen_entry                  = 0;
   ozone->last_onscreen_entry                   = 0;
   ozone->first_onscreen_category               = 0;
   ozone->last_onscreen_category                = 0;
   ozone->pointer_entries_selection             = OZONE_ENTRY_NONE;

   /* Assets path */
   fill_pathname_join_special(
         ozone->assets_path,
         directory_assets,
         "ozone",
         sizeof(ozone->assets_path));

   /* PNG path */
   fill_pathname_join_special(
         ozone->png_path,
         ozone->assets_path,
         "png",
         sizeof(ozone->png_path));

   /* Sidebar path */
   fill_pathname_join_special(
         ozone->tab_path,
         ozone->png_path,
         "sidebar",
         sizeof(ozone->tab_path));

   /* Icons path */
   fill_pathname_application_special(ozone->icons_path,
         sizeof(ozone->icons_path),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_OZONE_ICONS);
   fill_pathname_join_special(ozone->icons_path_default,
         ozone->icons_path,
         "default",
         sizeof(ozone->icons_path_default));

   if (settings->bools.menu_use_preferred_system_color_theme)
      ozone->flags2 |=  OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME;
   else
      ozone->flags2 &= ~OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME;

   p_anim->updatetime_cb                        = ozone_menu_animation_update_time;

   /* set word_wrap function pointer */
   ozone->word_wrap                             = msg_hash_get_wideglyph_str()
         ? word_wrap_wideglyph
         : word_wrap;

   return menu;

error:
   if (ozone)
   {

      menu_playlist_index_free(&ozone->playlist_node_index);
      ozone_free_list_nodes(&ozone->horizontal_list, false);
      menu_rows_deinitialize(&ozone->horizontal_list);
      ozone_release_old_covers(ozone);
      free(ozone->entries_old);
      ozone->entries_old      = NULL;
      ozone->entries_old_size = 0;
   }

   if (menu)
      free(menu);

   return NULL;
}

static void ozone_free(void *data)
{
   ozone_handle_t *ozone   = (ozone_handle_t*) data;

   if (ozone)
   {
      ozone_player_stop(ozone);
      gfx_thumbnail_reset(&ozone->thumbnails.previous_picture);
      menu_displaylist_playlist_view_set_title_order(false);
      ozone_home_cancel_pending(&ozone->home);
      ozone_home_clear(&ozone->home);
      free(ozone->cover_path);
      ozone->cover_path = NULL;
      menu_media_controls_cancel(&ozone->media);
      menu_media_controls_free_extras(&ozone->media);
      ozone_free_context_textures(ozone);

      video_coord_array_free(&ozone->fonts.footer.raster_block.carr);
      video_coord_array_free(&ozone->fonts.title.raster_block.carr);
      video_coord_array_free(&ozone->fonts.time.raster_block.carr);
      video_coord_array_free(&ozone->fonts.entries_label.raster_block.carr);
      video_coord_array_free(&ozone->fonts.entries_sublabel.raster_block.carr);
      video_coord_array_free(&ozone->fonts.sidebar.raster_block.carr);

      menu_playlist_index_free(&ozone->playlist_node_index);
      ozone_free_list_nodes(&ozone->horizontal_list, false);
      menu_rows_deinitialize(&ozone->horizontal_list);
      ozone_release_old_covers(ozone);
      free(ozone->entries_old);
      ozone->entries_old      = NULL;
      ozone->entries_old_size = 0;

      menu_screensaver_free(ozone->screensaver);
   }

   ozone_omarchy_alive = false;
   ozone_omarchy_publish(NULL);

   /* Lists still holding nodes give them back later; the last one
    * back releases the pool */
   ozone_node_pool_release = true;
   ozone_node_pool_release_if_idle();
}

static void ozone_update_thumbnail_image(void *data)
{
   bool show_thumbnail_bar, want_thumbnail_bar;
   ozone_handle_t *ozone      = (ozone_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();

   if (!ozone || menu_media_controls_settings_active(&ozone->media))
      return;

   /* Cache previous status to remove footer metadata indicator blinking */
   ozone->thumbnails_left_status_prev  = ozone->thumbnails.left.status;
   ozone->thumbnails_right_status_prev = ozone->thumbnails.right.status;
   ozone->thumbnails.pending           = OZONE_PENDING_THUMBNAIL_NONE;
#ifdef HAVE_NETWORKING
   ozone->thumbnails.preview_waiting = false;
   ozone->thumbnails.preview_after = menu_driver_get_current_time() + 250000;
#endif
   gfx_thumbnail_cancel_pending_requests();

   if (!(ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET))
   {
      gfx_thumbnail_reset(&ozone->thumbnails.right);
      gfx_thumbnail_reset(&ozone->thumbnails.left);

      /* The sidebar follows a single selection. Start local artwork on
       * its first frame even when key repeat beats the stream delay.
       * Network previews still wait for a settled selection. */
      if ((ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            && !(ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
      {
         ozone->thumbnails.right.delay_timer = ozone->thumbnails.stream_delay;
         ozone->thumbnails.left.delay_timer  = ozone->thumbnails.stream_delay;
      }
   }

   /* Right thumbnail */
   if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT))
      ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_RIGHT;

   /* Left thumbnail
    * > Disabled for image (and video/music) content */
   if (     (!(ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
         && (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
      ozone->thumbnails.pending = (ozone->thumbnails.pending == OZONE_PENDING_THUMBNAIL_RIGHT)
            ? OZONE_PENDING_THUMBNAIL_BOTH
            : OZONE_PENDING_THUMBNAIL_LEFT;

   /* Use left thumbnail as imageviewer failsafe if right is not enabled */
   if (     (ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER)
         && ( gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         && (!gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)))
      ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_LEFT;

   show_thumbnail_bar = ozone->show_thumbnail_bar;
   want_thumbnail_bar = ozone_thumbnail_bar_wanted(ozone);
   if (show_thumbnail_bar != want_thumbnail_bar)
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;

   if (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS)
      menu_update_fullscreen_thumbnail_label(
            ozone->fullscreen_thumbnail_label,
            sizeof(ozone->fullscreen_thumbnail_label),
            (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) ? true : false,
            ozone->title);
}

static void ozone_refresh_thumbnail_image(void *data, size_t i,
      enum menu_thumbnail_refresh_reason reason)
{
   ozone_handle_t *ozone        = (ozone_handle_t*)data;
   struct menu_state   *menu_st = menu_state_get_ptr();

   if (!ozone || menu_media_controls_settings_active(&ozone->media))
      return;

   /* A preview may finish after navigation. Do not clear the new
    * selection's textures or invalidate the entire cover list. */
   if (reason == MENU_THUMBNAIL_REFRESH_PREVIEW
         && (ozone->home.active || !menu_st->thumbnail_path_data
            || menu_st->thumbnail_path_data->playlist_index != i))
      return;

   if (reason == MENU_THUMBNAIL_REFRESH_COVER)
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      size_t j;
      for (j = ozone->cover_first; list && j < ozone->cover_end && j < list->size; j++)
         if (list->list[j].entry_idx == i)
         {
            ozone_node_t *node = (ozone_node_t*)list->list[j].userdata;
            if (node && node->cover && node->cover->image.status == GFX_THUMBNAIL_STATUS_MISSING)
               gfx_thumbnail_reset(&node->cover->image);
         }
      return;
   }

   if (reason == MENU_THUMBNAIL_REFRESH_GRID)
   {
      ozone_home_t *h = &ozone->home;
      unsigned j;
      if (h->active && h->grid && !h->browser.lists && h->covers)
         for (j = 0; j < h->count; j++)
            if (h->tiles[j].id == OZ_HOME_RECENT && h->tiles[j].index == i)
            {
               unsigned slot = ozone_cover_slot(h, j);
               if (h->covers[slot].status == GFX_THUMBNAIL_STATUS_MISSING)
               {
                  gfx_thumbnail_reset(&h->covers[slot]);
                  h->attempts[slot] = 0;
               }
               break;
            }
      return;
   }

   if (ozone->home.active && reason == MENU_THUMBNAIL_REFRESH_CONTENT)
   {
      ozone_home_clear_covers(&ozone->home);
      return;
   }

   /* Type changes are reconciled by ozone_update_covers(). */
   if (reason == MENU_THUMBNAIL_REFRESH_CONTENT)
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      size_t j;
      for (j = ozone->cover_first; j < ozone->cover_end && j < list->size; j++)
      {
         ozone_node_t *node = (ozone_node_t*)list->list[j].userdata;
         if (node && node->cover)
            gfx_thumbnail_reset(&node->cover->image);
      }
      ozone->cover_load_visible = true;
   }

   ozone->flags &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
   ozone_unload_thumbnail_textures(ozone);

   ozone->flags2 |= OZONE_FLAG2_BLOCK_ANIMATION;

   /* Refresh metadata */
   if (!i)
      {
      /* Main-thread path: the live settings are this context's
       * source, exactly as the snapshot is the frame path's. */
      settings_t *ucm_settings = config_get_ptr();
      ozone_update_content_metadata(ozone,
            ucm_settings->bools.content_runtime_log,
            ucm_settings->bools.content_runtime_log_aggregate,
            ucm_settings->bools.ozone_scroll_content_metadata,
            ucm_settings->bools.playlist_show_entry_idx);
   }

   /* Only refresh thumbnails if thumbnails are enabled */
   if (     (  gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
            || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         && ((ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR) || ozone_uses_cover_details(ozone))
         && (  (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
            || (ozone->flags  & OZONE_FLAG_IS_PLAYLIST)
            || (ozone->flags  & OZONE_FLAG_IS_EXPLORE_LIST)))
      ozone_update_thumbnail_image(ozone);
}

static bool ozone_init_font(
      font_data_impl_t *font_data,
      bool is_threaded,
      char *font_path,
      float font_size)
{
   int glyph_width               = 0;
   gfx_display_t *p_disp         = disp_get_ptr();
   const char *wideglyph_str     = msg_hash_get_wideglyph_str();
   font_data_t *old_font;

   /* Enforce minimum readable font size for small screens.
    * Before the match test below, so it compares the size that would
    * actually be built. */
   if (font_size < 9)
      font_size = 9;

   /* Nothing to do if this is already the font that was asked for.
    * ozone_set_layout() runs on padding and thumbnail-scale changes
    * too, and each of the six fonts has its own scale factor, so most
    * calls here are asking for a font that is already loaded.
    *
    * The wide-glyph sample follows the menu language and is not
    * refreshed by font_driver_sync_impl(), so a change there has to
    * fall through even when the face is unchanged. */
   if (     font_data->wideglyph_str == wideglyph_str
         && font_driver_matches(font_data->font, font_path, font_size))
      return true;

   old_font                      = font_data->font;

   /* Cache approximate dimensions */
   font_data->line_height        = (int)(font_size + 0.5f);
   font_data->glyph_width        = (int)((font_size * (3.0f / 4.0f)) + 0.5f);

   /* Create font.
    *
    * Built before the old one is released, and the old one retired
    * rather than freed: ozone_set_layout() reaches here from
    * ozone_render(), which runs before the video driver's frame
    * function, so freeing the atlas outright can pull it out from
    * under a command list that still references it. Building first
    * also means a failure below leaves the previous font in place
    * instead of leaving Ozone with none. */
   if (!(font_data->font = gfx_display_font_file(p_disp, font_path, font_size, is_threaded)))
   {
      font_data->font            = old_font;
      return false;
   }

   if (old_font)
      font_driver_free_deferred(old_font);

   /* Get font metadata */
   if ((glyph_width = font_driver_get_message_width(font_data->font, "a", 1, 1.0f)) > 0)
      font_data->glyph_width     = glyph_width;

   font_data->wideglyph_width    = 100;
   /* Kept so the derived metrics can be recomputed if the font is
    * rebuilt - a language switch picks a different face. */
   font_data->wideglyph_str      = wideglyph_str;
   font_data->metrics_generation = font_driver_get_generation();

   if (wideglyph_str)
   {
      int wideglyph_width        =
            font_driver_get_message_width(font_data->font,
                  wideglyph_str, strlen(wideglyph_str), 1.0f);
      if (wideglyph_width > 0 && glyph_width > 0)
         font_data->wideglyph_width = wideglyph_width * 100 / glyph_width;
   }

   font_data->line_height        = (int)roundf(font_data->font->metrics.height);
   font_data->line_ascender      = (int)roundf(font_data->font->metrics.ascender);
   font_data->line_centre_offset = (int)roundf((font_data->font->metrics.ascender
         - font_data->font->metrics.descender) * 0.5f);

   return true;
}

static void ozone_cache_footer_label(
      ozone_handle_t *ozone,
      ozone_footer_label_t *label,
      enum msg_hash_enums enum_idx)
{
   const char *str = msg_hash_to_str(enum_idx);
   /* Determine pixel width */
   size_t _len     = strlen(str);

   /* Assign string */
   label->str      = str;
   label->width    = font_driver_get_message_width(ozone->fonts.footer.font, label->str, _len, 1.0f);

   /* If font_driver_get_message_width() fails,
    * use predetermined glyph_width as a fallback */
   if (label->width < 0)
      label->width = (int)(_len * ozone->fonts.footer.glyph_width);
}

/* Assigns footer label strings (based on current
 * menu language) and calculates pixel widths */
static void ozone_cache_footer_labels(ozone_handle_t *ozone)
{
   static const enum msg_hash_enums confirm_labels[OZONE_CONFIRM_LAST] = {
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK,
      MSG_OZONE_CONFIRM_OPEN,
      MSG_OZONE_CONFIRM_OPTIONS,
      MENU_ENUM_LABEL_VALUE_RUN,
      MENU_ENUM_LABEL_VALUE_RESUME_CONTENT
   };
   size_t i;
   uint32_t font_generation = font_driver_get_generation();
   /* Keep the panel focused when a resize rebuilds the fonts.
    * The cached actions borrow strings from the current language. */
   if (ozone->more_open && ozone->footer_labels_language ==
         *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE))
   {
      ozone->more_label_width = 0;
      for (i = 0; i < ozone->more_count; i++)
      {
         const char *label = ozone->more_items[i].label;
         size_t len = strlen(label);
         int width = font_driver_get_message_width(
               ozone->fonts.footer.font, label, len, 1.0f);
         if (width < 0)
            width = (int)(len * ozone->fonts.footer.glyph_width);
         if (width > ozone->more_label_width)
            ozone->more_label_width = width;
      }
   }
   else
   {
      ozone->more_open = false;
      ozone->more_count = 0;
   }
   ozone_cache_footer_label(ozone, &ozone->footer_labels.more, MSG_OZONE_FOOTER_MORE);
   ozone_cache_footer_label(ozone, &ozone->footer_labels.reset_short, MSG_RESET);
   for (i = 0; i < ARRAY_SIZE(confirm_labels); i++)
      ozone_cache_footer_label(ozone, &ozone->footer_labels.confirm[i], confirm_labels[i]);
   ozone->footer_labels.resume = ozone->footer_labels.confirm[OZONE_CONFIRM_RESUME];

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.back,
         MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK);
   ozone_cache_footer_label(ozone, &ozone->footer_labels.home,
         MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_HOME);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.cancel,
         MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.search,
         MENU_ENUM_LABEL_VALUE_SEARCH);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.reset_to_default,
         MENU_ENUM_LABEL_VALUE_RESET_TO_DEFAULT_CONFIG);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.random_generic,
         MENU_ENUM_LABEL_VALUE_RANDOM_SELECT);
   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.random_playlist, MSG_OZONE_RANDOM_PLAYLIST);
   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.random_game, MSG_OZONE_RANDOM_GAME);
   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.sort_by_title, MSG_OZONE_SORT_BY_TITLE);
   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.restore_playlist_order, MSG_OZONE_RESTORE_PLAYLIST_ORDER);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.cycle_thumbnails,
         MENU_ENUM_LABEL_VALUE_CYCLE_THUMBNAILS);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.fullscreen_thumbnails,
         MSG_TOGGLE_FULLSCREEN_THUMBNAILS);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.toggle_metadata,
         MSG_TOGGLE_CONTENT_METADATA);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.show_details, MSG_OZONE_SHOW_DETAILS);
   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.hide_details, MSG_OZONE_HIDE_DETAILS);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.help,
         MENU_ENUM_LABEL_VALUE_HELP);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.clear_setting,
         MENU_ENUM_LABEL_VALUE_CLEAR_SETTING);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.delete_state,
         MENU_ENUM_LABEL_VALUE_DELETE);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.scan_default,
         MENU_ENUM_LABEL_VALUE_SCAN_ENTRY);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.manage_default,
         MENU_ENUM_LABEL_VALUE_MANAGE);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.combo_left,
         MSG_INPUT_COMBO_CHOOSE_ACTION);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.combo_right,
         MSG_INPUT_COMBO_SET_BUTTONS);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.pad_find,
         MSG_INPUT_PAD_PRESS_TO_FIND);

   ozone_cache_footer_label(ozone,
         &ozone->footer_labels.page_navigation,
         MSG_OZONE_PAGE_NAVIGATION);

   /* Size the keyboard column once per font, using a common five-letter
    * key. Longer bindings still use the legend renderer's scale limit. */
   ozone->footer_labels.key_width = font_driver_get_message_width(
         ozone->fonts.footer.font, "Right", 5, 1.0f);

   /* Record current language setting */
   ozone->footer_labels_language = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE);
   ozone->footer_labels_font_generation = font_generation;
}

static void ozone_refresh_footer_labels(ozone_handle_t *ozone)
{
   /* Video-owned fonts may rebuild after the new strings were cached. */
   if (ozone->footer_labels_language != *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)
         || ozone->footer_labels_font_generation != font_driver_get_generation())
      ozone_cache_footer_labels(ozone);
}

static void ozone_fit_columns(ozone_handle_t *ozone, unsigned width)
{
   int list_width = ozone->fonts.entries_label.glyph_width * 16
         + ozone->dimensions.entry_padding_horizontal_half * 2
         + ozone->dimensions.entry_icon_size
         + ozone->dimensions.entry_icon_padding;
   int row_height = ozone->fonts.entries_label.line_height
         + ozone->dimensions.spacer_5px * 2;
   int sidebar_row_height = ozone->fonts.sidebar.line_height
         + ozone->dimensions.spacer_5px * 2;
   int header_height = ozone->fonts.title.line_height
         + ozone->dimensions.spacer_5px * 2;
   int thumbnail_limit = (int)width - list_width
         - ozone->dimensions.sidebar_width_collapsed;
   int thumbnail_min = ozone->dimensions.sidebar_entry_icon_padding * 3
         + ozone->dimensions.entry_icon_size;

   if (ozone->dimensions.entry_height < row_height)
      ozone->dimensions.entry_height = row_height;
   if (ozone->dimensions.sidebar_entry_height < sidebar_row_height)
      ozone->dimensions.sidebar_entry_height = sidebar_row_height;
   if (ozone->dimensions.header_height < header_height)
      ozone->dimensions.header_height = header_height;

   if (thumbnail_limit > (int)width / 3)
      thumbnail_limit = (int)width / 3;
   ozone->hide_thumbnail_bar = thumbnail_limit < thumbnail_min;
   if (thumbnail_limit < thumbnail_min)
      thumbnail_limit = thumbnail_min;
   if (ozone->dimensions.thumbnail_bar_width > thumbnail_limit)
      ozone->dimensions.thumbnail_bar_width = thumbnail_limit;
   ozone->compact_sidebar = (int)width < list_width
         + ozone->dimensions.sidebar_width_normal
         + (ozone->hide_thumbnail_bar ? 0
               : ozone->dimensions.thumbnail_bar_width);
}

/* Determines the size of all menu elements */
static void ozone_set_layout(
      ozone_handle_t *ozone,
      const char *path_directory_assets,
      bool ozone_collapse_sidebar,
      bool is_threaded)
{
   settings_t *settings                             = config_get_ptr();
   const char *path_menu_font                       = settings->paths.path_menu_ozone_font;
   char tmp_dir[DIR_MAX_LENGTH];
   char font_path[PATH_MAX_LENGTH];
   char default_font_path[PATH_MAX_LENGTH];
   bool font_inited                                 = false;
   float scale_factor                               = ozone->last_scale_factor;
   float padding_factor                             = settings->floats.ozone_padding_factor;
   unsigned font_scale                              = settings->uints.menu_ozone_font_scale;
   float font_scale_factor_global                   = (font_scale == 1) ? (settings->floats.ozone_font_scale_factor_global) : 1.0f;
   float font_scale_factor_title                    = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_title) : 1.0f;
   float font_scale_factor_sidebar                  = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_sidebar) : 1.0f;
   float font_scale_factor_label                    = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_label) : 1.0f;
   float font_scale_factor_sublabel                 = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_sublabel) : 1.0f;
   float font_scale_factor_time                     = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_time) : 1.0f;
   float font_scale_factor_footer                   = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_footer) : 1.0f;

   /* Calculate dimensions. Every one of these is a constant times a
    * scale that is almost never whole, so every one of them has to
    * pick a pixel; VIDEO_PX picks the nearest. Truncating, which the
    * plain conversion does, took up to a pixel off each in the same
    * direction and stacked it down a list: at the 1.3333 scale a 50px
    * row became 66 rather than 67, thirteen pixels over twenty rows. */
   ozone->dimensions.header_height                  = VIDEO_PX(HEADER_HEIGHT * scale_factor);
   ozone->dimensions.footer_height                  = VIDEO_PX(FOOTER_HEIGHT * scale_factor);

   ozone->dimensions.entry_padding_horizontal_half  = VIDEO_PX(ENTRY_PADDING_HORIZONTAL_HALF * scale_factor * padding_factor);
   ozone->dimensions.entry_padding_horizontal_full  = VIDEO_PX(ENTRY_PADDING_HORIZONTAL_FULL * scale_factor * padding_factor);
   ozone->dimensions.entry_padding_vertical         = VIDEO_PX(ENTRY_PADDING_VERTICAL * scale_factor);
   ozone->dimensions.entry_height                   = VIDEO_PX(ENTRY_HEIGHT * scale_factor);
   ozone->dimensions.entry_spacing                  = VIDEO_PX(ENTRY_SPACING * scale_factor);
   ozone->dimensions.entry_icon_size                = VIDEO_PX(ENTRY_ICON_SIZE * scale_factor);
   ozone->dimensions.entry_icon_padding             = VIDEO_PX(ENTRY_ICON_PADDING * scale_factor);

   ozone->dimensions.sidebar_entry_height           = VIDEO_PX(SIDEBAR_ENTRY_HEIGHT * scale_factor);
   ozone->dimensions.sidebar_padding_horizontal     = VIDEO_PX(SIDEBAR_X_PADDING * scale_factor * padding_factor);
   ozone->dimensions.sidebar_padding_vertical       = VIDEO_PX(SIDEBAR_Y_PADDING * scale_factor);
   ozone->dimensions.sidebar_entry_padding_vertical = VIDEO_PX(SIDEBAR_ENTRY_Y_PADDING * scale_factor);
   ozone->dimensions.sidebar_entry_icon_size        = VIDEO_PX(SIDEBAR_ENTRY_ICON_SIZE * scale_factor);
   ozone->dimensions.sidebar_entry_icon_padding     = VIDEO_PX(SIDEBAR_ENTRY_ICON_PADDING * scale_factor);
   ozone->dimensions.sidebar_gradient_height        = VIDEO_PX(SIDEBAR_GRADIENT_HEIGHT * scale_factor);

   /* Allow for icons drawn at twice the sidebar entry size. */
   menu_icon_layout(2 * ozone->dimensions.sidebar_entry_icon_size);
   ozone->dimensions.sidebar_width_normal           = VIDEO_PX(SIDEBAR_WIDTH * scale_factor);
   ozone->dimensions.sidebar_width_collapsed        = ozone->dimensions.sidebar_entry_icon_size
         + ozone->dimensions.sidebar_entry_icon_padding * 2
         + ozone->dimensions.sidebar_padding_horizontal * 2;

   if (ozone->dimensions_sidebar_width == 0)
      ozone->dimensions_sidebar_width               = (float)ozone->dimensions.sidebar_width_normal;

   ozone->dimensions.thumbnail_bar_width            = VIDEO_PX(
         ozone->last_thumbnail_scale_factor *
         (ozone->dimensions.sidebar_width_normal -
          ozone->dimensions.sidebar_entry_icon_size +
          ozone->dimensions.sidebar_entry_icon_padding));

   /* Prevent thumbnail sidebar from growing too much and making the UI unusable. */
   if (ozone->dimensions.thumbnail_bar_width > VIDEO_SCALE_W(ozone->last_dims) / 3.0f)
      ozone->dimensions.thumbnail_bar_width         = VIDEO_PX(VIDEO_SCALE_W(ozone->last_dims) / 3.0f);

   ozone->dimensions.cursor_size                    = VIDEO_PX(CURSOR_SIZE * scale_factor);

   ozone->dimensions.fullscreen_thumbnail_padding   = VIDEO_PX(FULLSCREEN_THUMBNAIL_PADDING * scale_factor);

   /* Common spacers. These rounded by hand before there was somewhere
    * to do it; the 1px one keeps its floor of one, since a hairline
    * that rounds to nothing is not a hairline. */
   ozone->dimensions.spacer_1px = (scale_factor > 1.0f) ? VIDEO_PX(scale_factor) : 1;
   ozone->dimensions.spacer_2px = ozone->dimensions.spacer_1px * 2;
   ozone->dimensions.spacer_3px = VIDEO_PX(scale_factor * 3.0f);
   ozone->dimensions.spacer_5px = VIDEO_PX(scale_factor * 5.0f);

   /* Determine movement delta size for activating
    * pointer input (note: not a dimension as such,
    * so not included in the 'dimensions' struct) */
   ozone->pointer_active_delta = CURSOR_ACTIVE_DELTA * scale_factor;

   /* Initialise fonts */
   {
      const char *lang_font = font_driver_language_font_file();

      fill_pathname_join_special(tmp_dir, path_directory_assets, "pkg", sizeof(tmp_dir));
      fill_pathname_join_special(default_font_path, ozone->assets_path, "bold.ttf",
            sizeof(default_font_path));

      if (lang_font)
         fill_pathname_join_special(font_path, tmp_dir, lang_font, sizeof(font_path));
      else
         strlcpy(font_path, default_font_path, sizeof(font_path));
   }

   if (path_menu_font && *path_menu_font)
      strlcpy(font_path, path_menu_font, sizeof(font_path));

   /* Recorded here rather than at the call sites, so context reset
    * and the in-place rebuild cannot disagree on what is loaded. */
   strlcpy(ozone->last_font_path, path_menu_font ? path_menu_font : "",
         sizeof(ozone->last_font_path));

   font_inited = ozone_init_font(&ozone->fonts.title,
         is_threaded, font_path, FONT_SIZE_TITLE * scale_factor * font_scale_factor_global * font_scale_factor_title);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   {
      const char *lang_font = font_driver_language_font_file();

      fill_pathname_join_special(tmp_dir, path_directory_assets, "pkg", sizeof(tmp_dir));
      fill_pathname_join_special(default_font_path, ozone->assets_path, "regular.ttf",
            sizeof(default_font_path));

      if (lang_font)
         fill_pathname_join_special(font_path, tmp_dir, lang_font, sizeof(font_path));
      else
         strlcpy(font_path, default_font_path, sizeof(font_path));
   }

   if (path_menu_font && *path_menu_font)
      strlcpy(font_path, path_menu_font, sizeof(font_path));

   ozone->font_unicode = !strcmp(path_menu_font, FILE_PATH_UNKNOWN) ? false : true;

   /* Sidebar */
   font_inited = ozone_init_font(&ozone->fonts.sidebar,
         is_threaded, font_path, FONT_SIZE_SIDEBAR * scale_factor * font_scale_factor_global * font_scale_factor_sidebar);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   /* Entries */
   ozone->home.panes.label_width = 0;
   font_inited = ozone_init_font(&ozone->fonts.entries_label,
         is_threaded, font_path, FONT_SIZE_ENTRIES_LABEL * scale_factor * font_scale_factor_global * font_scale_factor_label);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   /* Sublabels */
   font_inited = ozone_init_font(&ozone->fonts.entries_sublabel,
         is_threaded, font_path, FONT_SIZE_ENTRIES_SUBLABEL * scale_factor * font_scale_factor_global * font_scale_factor_sublabel);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   /* Time */
   font_inited = ozone_init_font(&ozone->fonts.time,
         is_threaded, font_path, FONT_SIZE_TIME * scale_factor * font_scale_factor_global * font_scale_factor_time);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   /* Footer */
   font_inited = ozone_init_font(&ozone->fonts.footer,
         is_threaded, font_path, FONT_SIZE_FOOTER * scale_factor * font_scale_factor_global * font_scale_factor_footer);
   if (!(((ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS) > 0) && font_inited))
      ozone->flags &= ~OZONE_FLAG_HAS_ALL_ASSETS;

   /* Mark every font as following the menu language, so a language
    * change can rebuild them in place instead of asking for a
    * restart. The title takes the bold face, the rest the regular
    * one; both are overridden by an explicit menu font setting, in
    * which case there is nothing to re-resolve. */
   if (!(path_menu_font && *path_menu_font))
   {
      char bold_path[PATH_MAX_LENGTH];

      fill_pathname_join_special(bold_path, ozone->assets_path,
            "bold.ttf", sizeof(bold_path));

      font_driver_set_language_font(ozone->fonts.title.font,
            tmp_dir, bold_path);
      font_driver_set_language_font(ozone->fonts.sidebar.font,
            tmp_dir, default_font_path);
      font_driver_set_language_font(ozone->fonts.entries_label.font,
            tmp_dir, default_font_path);
      font_driver_set_language_font(ozone->fonts.entries_sublabel.font,
            tmp_dir, default_font_path);
      font_driver_set_language_font(ozone->fonts.time.font,
            tmp_dir, default_font_path);
      font_driver_set_language_font(ozone->fonts.footer.font,
            tmp_dir, default_font_path);
   }

   ozone_fit_columns(ozone, VIDEO_SCALE_W(ozone->last_dims));
   ozone->classic_editor.base_height = ozone->dimensions.entry_height;
   ozone->classic_editor.base_icon = ozone->dimensions.entry_icon_size;
   ozone->classic_editor.base_spacing = ozone->dimensions.entry_spacing;

   /* Cache footer text labels
    * > Fonts have been (re)initialised, so need
    *   to recalculate label widths */
   ozone_cache_footer_labels(ozone);

   /* Multiple sidebar parameters are set via animations
    * > ozone_refresh_sidebars() cancels any existing
    *   animations and 'force updates' the affected
    *   variables with newly scaled values */
   ozone_refresh_sidebars(ozone, ozone_collapse_sidebar, VIDEO_SCALE_H(ozone->last_dims));

   /* Entry dimensions must be recalculated after
    * updating menu layout */
   ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
}

/* Request again the thumbnails unloaded by the content switch. As
 * content starts they are decoded and parked: the bar is not shown
 * while it runs, so they upload when shown, or when it closes, from
 * the parked image. The pending bits stay set for that. */
static void ozone_thumbnails_reload(ozone_handle_t *ozone)
{
   settings_t *settings                 = config_get_ptr();
   unsigned upscale_threshold           =
         settings->uints.gfx_thumbnail_upscale_threshold;
   gfx_thumbnail_path_data_t *path_data =
         menu_state_get_ptr()->thumbnail_path_data;

   gfx_thumbnail_park_requests(runloop_content_loaded());
   if (ozone->thumbnails.pending & OZONE_PENDING_THUMBNAIL_RIGHT)
      gfx_thumbnail_request(path_data, GFX_THUMBNAIL_RIGHT, NULL, 0,
            &ozone->thumbnails.right, upscale_threshold, false);
   if (ozone->thumbnails.pending & OZONE_PENDING_THUMBNAIL_LEFT)
      gfx_thumbnail_request(path_data, GFX_THUMBNAIL_LEFT, NULL, 0,
            &ozone->thumbnails.left, upscale_threshold, false);
   gfx_thumbnail_flush_requests();
   gfx_thumbnail_park_requests(false);
}

static void ozone_generate_icons(gfx_surface_t **slots,
      unsigned count, bool sidebar, bool supports_rgba, uint32_t **scratch,
      ozone_handle_t *shared, menu_icon_batch_t *batch)
{
   /* One-based entry indices keep the lookup small on 64-bit targets.
    * Custom packs may assign distinct images to any two slots. */
   uint16_t owners[OZONE_SHAPE_LAST] = {0};
   menu_icon_batch_t *extra = NULL;
   menu_icon_batch_t *spare;
   unsigned i;
   if (shared && batch && video_driver_thread_wrapper_active())
   {
      unsigned size = MAX(OZONE_ICON_SIZE, MENU_POINTER_SIZE);
      extra = menu_icon_batch_begin(size * size, true, true);
   }
   spare = extra;
   for (i = 0; i < count; i++)
   {
      unsigned shape = sidebar ? i : ozone_entry_shape(i);
      if (shared && shape < OZONE_SHAPE_LAST)
      {
         gfx_surface_t *owner = NULL;
         if (shape < OZONE_TAB_TEXTURE_LAST)
            owner = shared->tab_textures[shape];
         else if (owners[shape])
            owner = slots[owners[shape] - 1];
         else
         {
            unsigned h;
            for (h = 0; h < OZ_HOME_COUNT; h++)
               if (ozone_home_style[h].shape == shape && shared->home.icons[h])
               {
                  owner = shared->home.icons[h];
                  break;
               }
            owners[shape] = i + 1;
         }
         /* The video thread may still be writing the owner's handle. */
         if (!slots[i] && owner && (batch || owner->handle || owner->inflight))
         {
            slots[i] = owner;
            shared->borrowed_icon[i] = true;
            continue;
         }
      }
      if (slots[i] && (slots[i]->handle || slots[i]->inflight))
         continue;
      if (shape != OZONE_SHAPE_LAST || i == OZONE_ENTRIES_ICONS_TEXTURE_POINTER)
      {
         if (spare)
            menu_icon_batch_advance(&batch, &spare);
         ozone_upload_mask(&slots[i], shape, supports_rgba, scratch, 0, batch);
      }
   }
   menu_icon_batch_flush(batch);
   if (extra)
   {
      /* Either batch may now hold the caller's original canvas. */
      menu_icon_batch_flush(spare);
      menu_icon_batch_end(extra);
   }
   /* A pending owner may have failed even at the smallest size. */
   if (shared)
      for (i = 0; i < count; i++)
         if (shared->borrowed_icon[i] && !slots[i]->handle && !slots[i]->inflight)
         {
            shared->borrowed_icon[i] = false;
            slots[i] = NULL;
            ozone_upload_mask(&slots[i], ozone_entry_shape(i), supports_rgba,
                  scratch, 0, NULL);
         }
}

struct ozone_reset_work
{
   ozone_handle_t *ozone;
   uint32_t *scratch;
   menu_icon_batch_t *batch;
   bool is_threaded;
   bool supports_rgba;
};

static void ozone_reset_layout_and_textures(void *data)
{
   struct ozone_reset_work *work = (struct ozone_reset_work*)data;
   ozone_handle_t *ozone         = work->ozone;
   settings_t *settings          = config_get_ptr();
   bool supports_rgba            = work->supports_rgba;
   unsigned size                 = MAX(OZONE_ICON_SIZE, MENU_POINTER_SIZE);

   ozone_set_layout(ozone, settings->paths.directory_assets,
         settings->bools.ozone_collapse_sidebar, work->is_threaded);

   /* Textures init */
   menu_media_icons_init(&ozone->media);
   menu_tile_icons_defer(&ozone->browser_icons, &ozone->media);
   if (settings->bools.ozone_custom_icons)
      gfx_surface_submit_named_now(ozone->textures, ARRAY_SIZE(OZONE_TEXTURES_FILES),
            gfx_display_texture_filter(), ozone_texture_path, ozone, supports_rgba);

#ifdef HAVE_LIBNX
   work->scratch = (uint32_t*)malloc(size * size * sizeof(*work->scratch));
   if (work->scratch)
   {
      struct texture_image img = {0};
      ozone_switch_mask(work->scratch);
      img.pixels = work->scratch;
      img.width = OZONE_ICON_SIZE;
      img.height = OZONE_ICON_SIZE * 28 / 64;
      img.supports_rgba = supports_rgba;
      menu_icon_submit(gfx_surface_still(&ozone->textures[OZONE_TEXTURE_SWITCH],
            gfx_display_texture_filter()), &img, 0);
   }
#endif

   /* Sidebar textures */
   if (settings->bools.ozone_custom_icons)
      gfx_surface_submit_named_now(ozone->tab_textures, OZONE_TAB_TEXTURE_LAST,
            gfx_display_texture_filter(), ozone_tab_texture_path, ozone, supports_rgba);
   work->batch = menu_icon_batch_begin(size * size, true, true);
   ozone_generate_icons(ozone->tab_textures, OZONE_TAB_TEXTURE_LAST,
         true, supports_rgba, &work->scratch, NULL, work->batch);

   /* The built-in header logo is the main tab's exact mask. Custom
    * packs supply their own logo and the sidebar owns its surface. */
   if (!settings->bools.ozone_custom_icons)
   {
      gfx_surface_t *main_tab = ozone->tab_textures[OZONE_TAB_TEXTURE_MAIN_MENU];
      if (!ozone->textures[OZONE_TEXTURE_RETROARCH] && GFX_SURFACE_HANDLE(main_tab))
         ozone->textures[OZONE_TEXTURE_RETROARCH] = main_tab;
      else
         ozone_upload_mask(&ozone->textures[OZONE_TEXTURE_RETROARCH],
               OZONE_TAB_TEXTURE_MAIN_MENU, supports_rgba, &work->scratch, 0, NULL);
   }

   {
      unsigned i;
      menu_icon_batch_t *batch = work->batch;
      for (i = 0; i < OZ_HOME_COUNT; i++)
      {
         unsigned shape = ozone_home_style[i].shape;
         if (ozone_home_icon_slot(i) != i)
            continue;
         if (!settings->bools.ozone_custom_icons && shape < OZONE_TAB_TEXTURE_LAST
               && !ozone->home.icons[i] && GFX_SURFACE_HANDLE(ozone->tab_textures[shape]))
         {
            ozone->home.icons[i] = ozone->tab_textures[shape];
            ozone->borrowed_home[i] = true;
         }
         else
            ozone_upload_mask(&ozone->home.icons[i], shape, supports_rgba,
                  &work->scratch, 0, batch);
      }
      menu_icon_batch_flush(batch);
   }

   /* Theme textures */
   ozone_unload_theme_textures(ozone);
   ozone_make_theme_surfaces();
   (void)ozone_exchange_ptr(&ozone->pending_theme, NULL);
   ozone_load_theme_textures(ozone, ozone->theme);
   ozone->omarchy_active = (ozone->theme == &ozone_theme_omarchy);
}

static void ozone_context_reset(void *data, bool is_threaded)
{
   ozone_handle_t *ozone      = (ozone_handle_t*) data;

   if (ozone)
   {
      settings_t *settings = config_get_ptr();
      struct ozone_reset_work work;

      menu_button_textures_init();
      work.ozone         = ozone;
      work.scratch       = NULL;
      work.batch         = NULL;
      work.is_threaded   = is_threaded;
      work.supports_rgba = gfx_surface_wants_rgba();
      ozone->flags |= OZONE_FLAG_HAS_ALL_ASSETS;

      if (settings->bools.menu_ignore_missing_assets)
         ozone->flags2 |= OZONE_FLAG2_IGNORE_MISSING_ASSETS;

      ozone_detach_icons(ozone);
      if (settings->bools.ozone_custom_icons)
         gfx_surface_submit_named_now_with_work(ozone->icons_textures,
               OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST, gfx_display_texture_filter(),
               ozone_entries_icon_path, ozone, work.supports_rgba,
               ozone_reset_layout_and_textures, &work);
      else
      {
         ozone_reset_layout_and_textures(&work);
#ifdef HAVE_LAKKA
         /* The first entry uses Lakka's own branding. */
         gfx_surface_submit_named_now(ozone->icons_textures, 1,
               gfx_display_texture_filter(), ozone_entries_icon_path, ozone,
               work.supports_rgba);
#endif
      }
      ozone_generate_icons(ozone->icons_textures,
            OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST, false, work.supports_rgba, &work.scratch,
            settings->bools.ozone_custom_icons ? NULL : ozone, work.batch);
      menu_icon_batch_end(work.batch);

#ifdef HAVE_RQR
      menu_qr_icons_load(ozone->icons_textures + OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST);
#endif
      /* Horizontal list */
      ozone_context_reset_horizontal_list(ozone, &work.scratch);
      ozone_bind_core_icons(ozone, MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0),
            &work.scratch);
      /* Rasterize the border last so the upload can take the scratch buffer. */
      if (!settings->bools.ozone_custom_icons)
         ozone_upload_mask(&ozone->textures[OZONE_TEXTURE_CURSOR_BORDER],
               OZONE_SHAPE_BORDER, work.supports_rgba, &work.scratch, 0, NULL);
      free(work.scratch);

      /* State reset */
      ozone->flags                       &= ~(OZONE_FLAG_DRAW_OLD_LIST
                                            | OZONE_FLAG_FADE_DIRECTION
                                            | OZONE_FLAG_CURSOR_IN_SIDEBAR
                                            | OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD
                                             );
      ozone->msgbox_shown                 = false;

      ozone->flags2                      &= ~OZONE_FLAG2_CURSOR_WIGGLING;

      /* Animations */
      ozone->animations.cursor_alpha      = 1.0f;
      ozone->cursor_fade_started          = false;
      ozone->animations.scroll_y          = 0.0f;
      ozone->animations.list_alpha        = 1.0f;
      ozone->animations.alpha             = 1.0f;

      /* Messagebox */
      ozone->animations.messagebox_alpha  = 0.0f;

      /* Thumbnails */
      if (!runloop_is_content_switching())
         ozone_update_thumbnail_image(ozone);
      else
         ozone_thumbnails_reload(ozone);
      if ((ozone->flags & (OZONE_FLAG_IS_FILE_LIST | OZONE_FLAG_IS_PLAYLIST))
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            && ((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
               || menu_media_selected_in_history(menu_state_get_ptr()))
            && menu_media_open_selected_file(menu_state_get_ptr(),
                  &ozone->thumbnails.left, &ozone->thumbnails.right,
               ozone->fullscreen_thumbnail_label,
               sizeof(ozone->fullscreen_thumbnail_label)))
         ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
      ozone_update_savestate_thumbnail_image(ozone);

      /* Header icon */
      ozone_set_header(ozone);

      if (ozone->flags & OZONE_FLAG_HAS_ALL_ASSETS || ozone->flags2 & OZONE_FLAG2_IGNORE_MISSING_ASSETS)
         ozone_restart_cursor_animation(ozone);

      /* Screensaver */
      menu_screensaver_context_destroy(ozone->screensaver);
   }

   video_driver_monitor_reset();
}

static void ozone_collapse_end(void *userdata)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   ozone->flags         &= ~OZONE_FLAG_DRAW_SIDEBAR;
}

static void ozone_unload_thumbnail_textures(void *data)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;
   if (!ozone)
      return;

   ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
   gfx_thumbnail_cancel_pending_requests();
   gfx_thumbnail_reset(&ozone->thumbnails.right);
   gfx_thumbnail_reset(&ozone->thumbnails.left);
   gfx_thumbnail_reset(&ozone->thumbnails.savestate);
   gfx_thumbnail_reset(&ozone->thumbnails.camera);
}

static INLINE void ozone_font_free(font_data_impl_t *font_data)
{
   if (font_data->font)
      font_driver_free(font_data->font);

   font_data->font = NULL;
}

/* The content switch unloads what is on the GPU and marks it pending
 * for ozone_thumbnails_reload. A still not yet landed is not
 * cancelled: the destroy and the reset run back to back in one
 * driver reinit on the main thread, where task callbacks also run,
 * so it lands after the reset, into the new context. */
static void ozone_thumbnails_unload(ozone_handle_t *ozone)
{
   gfx_thumbnail_t *right = &ozone->thumbnails.right;
   gfx_thumbnail_t *left  = &ozone->thumbnails.left;

   if (right->anim_surface || right->anim || right->anim_player)
   {
      gfx_thumbnail_reset(right);
      ozone->thumbnails.pending = (enum ozone_pending_thumbnail_type)
            (ozone->thumbnails.pending | OZONE_PENDING_THUMBNAIL_RIGHT);
   }
   if (left->anim_surface || left->anim || left->anim_player)
   {
      gfx_thumbnail_reset(left);
      ozone->thumbnails.pending = (enum ozone_pending_thumbnail_type)
            (ozone->thumbnails.pending | OZONE_PENDING_THUMBNAIL_LEFT);
   }
   gfx_thumbnail_reset(&ozone->thumbnails.savestate);
}

static void ozone_context_destroy(void *data)
{
   uintptr_t tag;
   ozone_handle_t *ozone = (ozone_handle_t*) data;

   if (!ozone)
      return;

   ozone->more_open = false;
   ozone->more_count = 0;

   ozone_home_cancel_pending(&ozone->home);
   ozone_home_suspend(&ozone->home);
   ozone->home.active = false;
   /* Signal the render path to stop using textures/fonts.
    * Under threaded video, ozone_frame() may be mid-render on
    * the video thread when this runs on the main thread. */
   menu_media_icons_free(&ozone->media);
   menu_media_controls_context_reset(&ozone->media, true);
   ozone_player_stop(ozone);
   gfx_thumbnail_reset(&ozone->thumbnails.previous_picture);
   ozone->context_generation++;
   menu_button_textures_free();
   ozone_release_old_covers(ozone);
   (void)ozone_exchange_ptr(&ozone->pending_theme, NULL);

   ozone_unload_theme_textures(ozone);
   ozone_free_context_textures(ozone);

   /* Thumbnails */
   if (runloop_is_content_switching())
      ozone_thumbnails_unload(ozone);
   else
      ozone_unload_thumbnail_textures(ozone);

   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_rows_t *list = menu_st->entries.list
            ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
      size_t i;
      for (i = ozone->cover_first; list && i < ozone->cover_end && i < list->size; i++)
      {
         ozone_node_t *node = (ozone_node_t*)list->list[i].userdata;
         if (node && node->cover)
            gfx_thumbnail_reset(&node->cover->image);
      }
   }

   /* Fonts */
   ozone_font_free(&ozone->fonts.footer);
   ozone_font_free(&ozone->fonts.title);
   ozone_font_free(&ozone->fonts.time);
   ozone_font_free(&ozone->fonts.entries_label);
   ozone_font_free(&ozone->fonts.entries_sublabel);
   ozone_font_free(&ozone->fonts.sidebar);

   tag = (uintptr_t)&ozone->default_theme;
   gfx_animation_kill_by_tag(&tag);

   /* Horizontal list */
   ozone_context_destroy_horizontal_list(ozone);

   /* Screensaver */
   menu_screensaver_context_destroy(ozone->screensaver);

   /* Forced depth reset due to menu position reset */
   if (ozone->flags2 & OZONE_FLAG2_RESET_DEPTH)
   {
      ozone->flags2 &= ~OZONE_FLAG2_RESET_DEPTH;
      ozone->depth = 1;
   }
}

static void *ozone_list_get_entry(void *data,
      enum menu_list_type type, unsigned i)
{
   ozone_handle_t* ozone   = (ozone_handle_t*) data;

   switch (type)
   {
      case MENU_LIST_PLAIN:
         {
            struct menu_state   *menu_st = menu_state_get_ptr();
            menu_list_t *menu_list       = menu_st->entries.list;
            menu_rows_t *menu_stack      = MENU_LIST_GET(menu_list, 0);
            size_t list_size             = MENU_LIST_GET_STACK_SIZE(menu_list, 0);
            if (i < list_size)
               return (void*)&menu_stack->list[i];
         }
         break;
      case MENU_LIST_HORIZONTAL:
         {
            size_t list_size = ozone->horizontal_list.size;
            if (i < list_size)
               return (void*)&ozone->horizontal_list.list[i];
         }
         break;
      default:
         break;
   }

   return NULL;
}

static int ozone_list_push(void *data, void *userdata,
      menu_displaylist_info_t *info, unsigned type)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *list = info->list;
   size_t first, last, focus;
   ozone_node_t *node;
   ozone_dropdown_t *d;

   /* The compact Quick Menu draws its own choices. A hidden dropdown
    * would consume the slot picker's preview and delete actions. */
   if (!ozone || !list || type < DISPLAYLIST_DROPDOWN_LIST
         || type >= DISPLAYLIST_CDROM_DETAIL_INFO || ozone->dropdown.depth
         || menu_quick_active()
         || list != MENU_LIST_GET_SELECTION(st->entries.list, 0)
         || ozone->cover_list || !ozone->last_dims)
      return -1;

   /* A direct tap can activate a row before hover updates selection. */
   {
      menu_rows_t *stack = MENU_LIST_GET(st->entries.list, 0);
      menu_rows_t parent = *stack;
      if (!parent.size)
         return -1;
      parent.size--;
      first = last = focus = stack->list[parent.size].directory_ptr;
      ozone->old_grouped = menu_has_settings_groups(&parent, MENU_SETTINGS_TAB);
   }
   if (focus >= list->size)
      return -1;
   node = (ozone_node_t*)list->list[focus].userdata;
   if (!node)
      return -1;
   while (first)
   {
      ozone_node_t *prev = (ozone_node_t*)list->list[first - 1].userdata;
      if (!prev || ozone_entry_top(ozone, prev) + OZONE_NODE_HEIGHT(prev)
            <= ozone->dimensions.header_height)
         break;
      first--;
   }
   while (last + 1 < list->size)
   {
      ozone_node_t *next = (ozone_node_t*)list->list[last + 1].userdata;
      if (!next || ozone_entry_top(ozone, next) >=
            VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height)
         break;
      last++;
   }
   ozone_snapshot_visible(ozone, list, first, last);
   if (!ozone->entries_old_size)
      return -1;
   ozone->old_cover_list = false;
   ozone->selection_old_list = focus - first;
   ozone->old_list_offset_y = 0;
   ozone->scroll_old = ozone->animations.scroll_y + ozone->entries_old[0].node.position_y;
   d = &ozone->dropdown;
   memset(d, 0, sizeof(*d));
   d->depth = MENU_LIST_GET(st->entries.list, 0)->size;
   d->opened = menu_driver_get_current_time();
   d->anchor = (int)ozone_entry_top(ozone, node);
   d->pos = ozone->pointer.pos;
   d->pressed = OZONE_ENTRY_NONE;
   /* Let the common builder supply the choices and checked state. */
   return -1;
}

static size_t ozone_list_get_selection(void *data)
{
   ozone_handle_t *ozone      = (ozone_handle_t*)data;
   if (ozone)
      return ozone->categories_selection_ptr;
   return 0;
}

static void ozone_list_clear(menu_rows_t *list)
{
   uintptr_t tag = (uintptr_t)list;
   gfx_animation_kill_by_tag(&tag);

   ozone_free_list_nodes(list, false);
}

static void ozone_list_free(menu_rows_t *list, size_t a, size_t b)
{
   ozone_list_clear(list);
}

/* Three row strides per notch. Cover cards can grow with their title
 * and metadata fonts, so use the measured card height in that mode. */
static float ozone_get_wheel_step(ozone_handle_t *ozone, bool sidebar)
{
   if (sidebar)
      return 3.0f * (float)(ozone->dimensions.sidebar_entry_height
            + ozone->dimensions.sidebar_entry_padding_vertical);
   if (ozone->cover_list && ozone->cover_row_height)
      return 3.0f * (float)ozone->cover_row_height;
   return 3.0f * (float)(ozone->dimensions.entry_height
         + ozone->dimensions.spacer_1px);
}

static bool ozone_wheel_scroll(void *data, int notches)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;

   if (!ozone)
      return false;

   if (ozone->dropdown.depth)
   {
      ozone_dropdown_t *d = &ozone->dropdown;
      size_t first = d->first;
      if (d->captured)
         d->dragged = true;
      ozone_dropdown_move(ozone, notches);
      ozone_dropdown_scroll(d, (int64_t)first + notches);
      return true;
   }
   if (ozone->classic_editor.open)
   {
      menu_main_input(&ozone->classic_editor, notches > 0 ? MENU_ACTION_DOWN : MENU_ACTION_UP);
      return true;
   }
   if (ozone_net_root(ozone))
   {
      ozone_net_move(ozone, notches > 0 ? MENU_ACTION_DOWN : MENU_ACTION_UP);
      return true;
   }
   if (ozone->home.active && ozone_home_root(ozone))
   {
      if (ozone->home.context.count)
      {
         ozone_home_context_input(ozone, notches > 0 ? MENU_ACTION_DOWN : MENU_ACTION_UP);
         return true;
      }
      if (ozone->home.dock_press_time)
         return true;
      if (ozone->home.grid && !ozone->home.browser.popup)
      {
         ozone_grid_t *b = &ozone->home.browser;
         if (VIDEO_POS_X(ozone->pointer.pos) < b->source_w
               && VIDEO_POS_Y(ozone->pointer.pos) >= b->source_y)
            ozone_grid_source_scroll(b, notches);
         else
            b->scroll_rows += notches;
      }
      else
         ozone_home_move(&ozone->home, notches, false);
      return true;
   }

   if (ozone->more_open)
   {
      size_t old_selection = ozone->more_selection;
      if (!ozone->more_count || ozone->more_selection >= ozone->more_count)
      {
         ozone->more_open = false;
         return true;
      }
      ozone->more_pointer_pos = ozone->pointer.pos;
      if (notches > 0 && (size_t)notches >= ozone->more_count - ozone->more_selection)
         ozone->more_selection = ozone->more_count - 1;
      else if (notches < 0 && notches <= -(int)ozone->more_selection)
         ozone->more_selection = 0;
      else
         ozone->more_selection = (size_t)((int)ozone->more_selection + notches);
      if (ozone->more_selection != old_selection)
         ozone_more_speak(ozone, false);
      return true;
   }

   /* With a fullscreen thumbnail up, the wheel flips between
    * entries behind it; that still wants MENU_ACTION_UP/DOWN. */
   if (     (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         || (ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
      return false;

   /* The sidebar is a list too, and drag scrolls it the same way,
    * but a collapsed one has nowhere to go. */
   if (     (ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
         && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)))
      return false;

   ozone->wheel_notches += notches;
   /* Turning a wheel moves no pointer, so cursor mode would stay
    * off and the block that reads wheel_notches would never run.
    * It is mouse input all the same. */
   ozone->flags         |= OZONE_FLAG_CURSOR_MODE;
   return true;
}

/* Compare the owned text with the live fields. Playlist strings can
 * change in place. Truncated labels fall through to the UTF-8 formatter. */
static bool ozone_cover_sublabel_matches(const char *text, const char *prefix,
      const char *core_name, const char *system, size_t system_len)
{
   if (core_name)
   {
      size_t len = strlen(prefix);
      if (strncmp(text, prefix, len) || text[len] != ' ')
         return false;
      text += len + 1;
      len = strlen(core_name);
      if (strncmp(text, core_name, len))
         return false;
      text += len;
      if (system_len && *text++ != '\n')
         return false;
   }
   if (system_len && strncmp(text, system, system_len))
      return false;
   return !text[system_len];
}

static void ozone_cover_sublabel(ozone_cover_t *cover,
      const struct playlist_entry *entry, bool enabled,
      const char *default_core, const char *default_name)
{
   size_t len = 0;
   size_t system_len = 0;
   size_t core_size = sizeof(cover->sublabel);
   const char *core_name;
   const char *system = NULL;
   const char *prefix = NULL;
   if (!enabled || !entry)
   {
      if (*cover->sublabel)
         cover->sublabel[0] = '\0';
      return;
   }
   if (entry->db_name && *entry->db_name)
   {
      const char *extension;
      system = path_basename_nocompression(entry->db_name);
      extension = strrchr(system, '.');
      system_len = extension ? (size_t)(extension - system) : strlen(system);
   }
   if (system_len)
      core_size -= MIN(system_len, sizeof(cover->sublabel) / 2) + 1;
   core_name = ozone_playlist_core_name(entry, default_core, default_name);
   if (core_name)
      prefix = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_CORE);
   if (ozone_cover_sublabel_matches(cover->sublabel, prefix, core_name,
            system, system_len))
      return;

   cover->sublabel[0] = '\0';
   if (core_name)
   {
      len = utf8cpy(cover->sublabel, core_size, prefix, core_size);
      if (len + 1 < core_size)
      {
         cover->sublabel[len++] = ' ';
         len += utf8cpy(cover->sublabel + len, core_size - len, core_name, core_size - len);
      }
   }
   if (system_len && len + 1 < sizeof(cover->sublabel))
   {
      if (len)
         cover->sublabel[len++] = '\n';
      utf8cpy(cover->sublabel + len,
            MIN(system_len + 1, sizeof(cover->sublabel) - len), system, system_len);
   }
}

/* Match borrowed playlist/runloop paths without filesystem resolution. */
static bool ozone_cover_is_current(const struct playlist_entry *entry,
      const char *content_path, const char *core_path, const char *default_core)
{
   const char *entry_core;
   if (!entry || !content_path || !*content_path || !core_path || !*core_path
         || !entry->path || !string_is_equal(entry->path, content_path))
      return false;
   entry_core = entry->core_path;
   if (!entry_core || !*entry_core || string_is_equal(entry_core, FILE_PATH_DETECT))
      entry_core = default_core;
   return entry_core && *entry_core && !string_is_equal(entry_core, FILE_PATH_DETECT)
         && string_is_equal(path_basename_nocompression(entry_core),
               path_basename_nocompression(core_path));
}

static void ozone_update_covers(ozone_handle_t *ozone,
      menu_rows_t *list, struct menu_state *menu_st, settings_t *settings)
{
   size_t i;
   size_t selection;
   unsigned thumbnail_type;
   gfx_thumbnail_cover_batch_t batch;
   struct image_png_batch png_batch;
   bool refresh;
#ifdef HAVE_NETWORKING
   size_t candidate = list->size;
   bool download = false;
#endif
   bool initial_range = ozone->cover_load_visible
         || ozone->cover_first == ozone->cover_end;
   bool requests_cancelled = false;
   size_t first = 0, end = 0;
   playlist_t *playlist = playlist_get_cached();
   const char *active_content, *active_core, *default_core, *default_name;
   int top = ozone->dimensions.header_height
         + ozone->dimensions.entry_padding_vertical
         + ozone->dimensions.spacer_1px;
   int bottom = VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height;

   if (playlist)
      ozone_cover_range(ozone, list->size, bottom - top, &first, &end);
   if (first != ozone->cover_first || end != ozone->cover_end)
      for (i = ozone->cover_first; i < ozone->cover_end && i < list->size; i++)
         if (i < first || i >= end)
            ozone_free_cover((ozone_node_t*)list->list[i].userdata, &requests_cancelled);
   ozone->cover_first = first;
   ozone->cover_end = end;
   if (first == end || !menu_st->thumbnail_path_data)
      return;
   if (!ozone->cover_path)
      ozone->cover_path = gfx_thumbnail_path_init();
   if (!ozone->cover_path)
      return;
   ozone->cover_load_visible = false;
   /* The stream API mutates content paths: keep selected-item metadata
    * on its own path container, borrowing only the system name here. */
   gfx_thumbnail_set_system(ozone->cover_path,
         menu_st->thumbnail_path_data->system, playlist);
   thumbnail_type = gfx_thumbnail_resolve_type(ozone->cover_path->playlist_right_mode,
         settings->uints.gfx_thumbnails);
   refresh = ozone->cover_thumbnail_type != thumbnail_type;
   /* Cancel before queuing any replacement, including newly visible rows. */
   if (refresh && !requests_cancelled)
      for (i = first; i < end; i++)
      {
         ozone_node_t *node = (ozone_node_t*)list->list[i].userdata;
         if (node && node->cover)
         {
            ozone_cancel_cover_requests(&requests_cancelled);
            break;
         }
      }
   ozone->cover_thumbnail_type = thumbnail_type;
   active_content = runloop_content_loaded() ? path_get(RARCH_PATH_CONTENT) : NULL;
   active_core    = active_content ? path_get(RARCH_PATH_CORE) : NULL;
   default_core   = playlist_get_default_core_path(playlist);
   default_name   = playlist_get_default_core_name(playlist);
   gfx_thumbnail_cover_batch_init(&batch, ozone->cover_path, playlist,
         menu_driver_get_current_time(), initial_range || refresh);
   if (batch.load_now)
   {
      memset(&png_batch, 0, sizeof(png_batch));
      batch.png_batch = &png_batch;
   }
#ifdef HAVE_NETWORKING
   /* Local streams include prefetch rows. Only schedule transfers once
    * the viewport has settled and a visible row has missed locally. */
   if (batch.network_on_demand)
   {
      if (initial_range || refresh || ozone->cover_scroll_y != ozone->animations.scroll_y)
         ozone->cover_settled = batch.frame_time + 250000;
      ozone->cover_scroll_y = ozone->animations.scroll_y;
      download = thumbnail_type && batch.frame_time >= ozone->cover_settled &&
            batch.frame_time >= ozone->cover_download_after;
      batch.network_on_demand = false;
      if (!batch.load_now)
         batch.initial = false;
   }
#endif
   selection      = ozone_cover_selection(ozone, list);
   for (i = first; i < end; i++)
   {
      ozone_node_t *node = (ozone_node_t*)list->list[i].userdata;
      const struct playlist_entry *entry = NULL;
      bool visible = false;
      bool was_unknown;
      bool show_sublabel = ozone->cover_sublabels
            && (!settings->bools.menu_show_sublabels_current_selection_only
                  || (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR) && i == selection));
      if (!node)
         continue;
      if (node->cover && refresh)
      {
         gfx_thumbnail_reset(&node->cover->image);
         node->cover->requested = false;
      }
      if (!node->cover && !(node->cover = ozone_alloc_cover()))
         continue;
      {
         float y = top + node->position_y + ozone->animations.scroll_y;
         visible = y < bottom
               && y + OZONE_NODE_HEIGHT(node) - ozone->dimensions.entry_spacing > top;
      }
      if (show_sublabel || active_content)
         playlist_get_index(playlist, list->list[i].entry_idx, &entry);
      ozone_cover_sublabel(node->cover, entry, show_sublabel,
            default_core, default_name);
      node->cover->current_content = ozone_cover_is_current(entry,
            active_content, active_core, default_core);
      was_unknown = node->cover->image.status == GFX_THUMBNAIL_STATUS_UNKNOWN;
      gfx_thumbnail_process_cover(&batch, list->list[i].entry_idx,
            &node->cover->image, visible);
      if (was_unknown && node->cover->image.status == GFX_THUMBNAIL_STATUS_MISSING)
         ozone_playstation_fallback(playlist, list->list[i].entry_idx,
               &node->cover->image, batch.upscale_threshold, true, true);
#ifdef HAVE_NETWORKING
      if (download && visible && !node->cover->requested
            && node->cover->image.status == GFX_THUMBNAIL_STATUS_MISSING
            && ((i == selection && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
               || (candidate == list->size && batch.frame_time - ozone->cover_settled >= 500000)))
         candidate = i;
#endif
   }
#ifdef HAVE_NETWORKING
   if (candidate < list->size)
   {
      ozone_node_t *node = (ozone_node_t*)list->list[candidate].userdata;
      node->cover->requested = task_try_cover_thumbnail_download(ozone->cover_path->system,
            playlist, list->list[candidate].entry_idx, thumbnail_type);
      ozone->cover_download_after = batch.frame_time + 100000;
   }
#endif
   if (batch.png_batch)
      image_png_batch_release(batch.png_batch);
}

/* Match the shared playlist actions: an already-loaded path opens its
 * Quick Menu, whose first action resumes only when Resume is enabled. */
static enum ozone_confirm_action ozone_playlist_confirm_action(
      const struct playlist_entry *entry, const char *active_content,
      bool resume_enabled)
{
   if (entry && entry->path && *entry->path && active_content && *active_content
         && string_is_equal(entry->path, active_content))
      return resume_enabled ? OZONE_CONFIRM_RESUME : OZONE_CONFIRM_OPTIONS;
   return OZONE_CONFIRM_RUN;
}

static enum ozone_confirm_action ozone_confirm_for_selection(
      const ozone_handle_t *ozone, const menu_rows_t *list,
      size_t selection, enum ozone_confirm_action playlist_action,
      bool media_preview)
{
   const struct menu_row *item;
   const menu_file_list_cbs_t *cbs;
   if (ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
         | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
      return OZONE_CONFIRM_OK;
   if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
      return (ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST)
            ? OZONE_CONFIRM_OK : OZONE_CONFIRM_OPEN;
   if (!list || selection >= list->size)
      return OZONE_CONFIRM_OK;
   item = &list->list[selection];
   if (media_preview)
      return OZONE_CONFIRM_OPEN;
   cbs = (const menu_file_list_cbs_t*)item->actiondata;
   if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_RUN)
      return OZONE_CONFIRM_RUN;
   if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_RESUME_CONTENT)
      return OZONE_CONFIRM_RESUME;
   switch (item->type)
   {
      case FILE_TYPE_DIRECTORY:
      case FILE_TYPE_PLAYLIST_COLLECTION:
      case FILE_TYPE_CARCHIVE:
      case FILE_TYPE_IMAGE:
      case FILE_TYPE_MOVIE:
      case FILE_TYPE_MUSIC:
         return OZONE_CONFIRM_OPEN;
      case FILE_TYPE_RPL_ENTRY:
         if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            return playlist_action;
         break;
      default:
         break;
   }
   return OZONE_CONFIRM_OK;
}

static void ozone_render(void *data,
      unsigned dims,
      bool is_idle)
{
   int startup_token = menu_driver_media_startup_token();
   size_t i;
   const struct playlist_entry *confirm_entry = NULL;
   /* c.f. https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323
    * On some platforms (e.g. 32-bit x86 without SSE),
    * gcc can produce inconsistent floating point results
    * depending upon optimisation level. This can break
    * floating point variable comparisons. A workaround is
    * to declare the affected variable as 'volatile', which
    * disables optimisations and removes excess precision
    * (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323#c87) */
   volatile float scale_factor;
   volatile float thumbnail_scale_factor;
   volatile float padding_factor;
   volatile float font_scale_factor_global;
   volatile float font_scale_factor_title;
   volatile float font_scale_factor_sidebar;
   volatile float font_scale_factor_label;
   volatile float font_scale_factor_sublabel;
   volatile float font_scale_factor_time;
   volatile float font_scale_factor_footer;
   float pointer_y_accel_norm         = 0.0f;
   struct menu_state *menu_st         = menu_state_get_ptr();
   menu_input_t *menu_input           = &menu_st->input_state;
   menu_list_t *menu_list             = menu_st->entries.list;
   unsigned entries_end               = (unsigned)MENU_LIST_GET_SELECTION(menu_list, 0)->size;
   bool pointer_enabled               = false;
   ozone_handle_t *ozone              = (ozone_handle_t*)data;
   gfx_display_t *p_disp              = disp_get_ptr();
   gfx_animation_t          *p_anim   = anim_get_ptr();
   settings_t             *settings   = config_get_ptr();
   bool ozone_collapse_sidebar        = settings->bools.ozone_collapse_sidebar;
   bool menu_show_sublabels           = settings->bools.menu_show_sublabels;
   bool menu_current_sel_only         = settings->bools.menu_show_sublabels_current_selection_only;
   unsigned font_scale                = settings->uints.menu_ozone_font_scale;


   if (!ozone)
      return;


   if (ozone->player.active && !settings->bools.media_player_beside_menu)
      ozone_player_stop(ozone);
   if (menu_tiles_update(&ozone->media, dims,
            (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS),
            (ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
            || ozone->more_open || ozone->player.active,
            &ozone->thumbnails.left, &ozone->thumbnails.right))
      return;
   if (ozone->reduce_motion != settings->bools.ozone_reduce_motion)
   {
      ozone->reduce_motion = settings->bools.ozone_reduce_motion;
      ozone_restart_cursor_animation(ozone);
      if (ozone->reduce_motion)
      {
         uintptr_t tags[7];
         tags[0] = (uintptr_t)ozone;
         tags[1] = (uintptr_t)MENU_LIST_GET_SELECTION(menu_list, 0);
         tags[2] = (uintptr_t)&ozone->sidebar_collapsed;
         tags[3] = (uintptr_t)&ozone->sidebar_offset;
         tags[4] = (uintptr_t)&ozone->show_thumbnail_bar;
         tags[6] = (uintptr_t)&ozone->animations.messagebox_alpha;
         tags[5] = (uintptr_t)&ozone->animations.list_alpha;
         for (i = 0; i < ARRAY_SIZE(tags); i++)
            gfx_animation_kill_by_tag(&tags[i]);
         if (ozone->msgbox_shown)
            ozone->animations.messagebox_alpha = 1.0f;
         ozone->flags2 &= ~OZONE_FLAG2_CURSOR_WIGGLING;
         ozone_release_old_covers(ozone);
         ozone->flags &= ~OZONE_FLAG_DRAW_OLD_LIST;
         ozone->animations.list_alpha = 1.0f;
         ozone_refresh_sidebars(ozone, ozone_collapse_sidebar,
               VIDEO_SCALE_H(dims));
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
      }
   }

   if (ozone->cover_sublabels != (settings->bools.menu_show_sublabels
         && settings->bools.playlist_show_sublabels))
   {
      ozone->cover_sublabels = settings->bools.menu_show_sublabels
            && settings->bools.playlist_show_sublabels;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }

   if (ozone->cover_list_enabled != settings->bools.ozone_playlist_cover_list)
   {
      ozone->cover_list_enabled = settings->bools.ozone_playlist_cover_list;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }

   if (ozone->more_open)
      ozone_more_input(ozone, menu_st, MENU_ACTION_NOOP);

   menu_media_controls_settings_iterate(&ozone->media);
   if (ozone->media.settings_open && !(ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR))
      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_NEED_COMPUTE;

   if (startup_token && ozone->thumbnails.pending == OZONE_PENDING_THUMBNAIL_NONE
         && (ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_MISSING
            || ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_MISSING)
         && ozone->thumbnails.left.status != GFX_THUMBNAIL_STATUS_PENDING
         && ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_PENDING
         && ozone->thumbnails.left.status != GFX_THUMBNAIL_STATUS_AVAILABLE
         && ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      menu_driver_media_startup_ready(startup_token);

   /* The frame path may have detected a system color-theme change;
    * it hands the value here because the main thread owns settings
    * writes. Do it before anything below reads the setting. */
   if (ozone->flags2 & OZONE_FLAG2_COLOR_THEME_WRITE_PENDING)
   {
      configuration_set_string(settings,
            settings->arrays.menu_ozone_color_theme,
            ozone->pending_color_theme);
      ozone->flags2 &= ~OZONE_FLAG2_COLOR_THEME_WRITE_PENDING;
   }

   if (ozone_load_acquire_ptr(&ozone->pending_theme))
   {
      ozone_theme_t *pending_theme = (ozone_theme_t*)ozone_exchange_ptr(
            &ozone->pending_theme, NULL);
      if (pending_theme)
      {
         ozone_load_theme_textures(ozone, pending_theme);
         ozone->omarchy_active = (pending_theme == &ozone_theme_omarchy);
         if (ozone->omarchy_active)
            ozone_omarchy_reload();
      }
   }

   /* The header icon's handle is a surface's, which a replacement or a
    * free retires: taken again then, before the frame can draw it */
   if (     ozone->header_icon
         && ozone->header_retired != gfx_surface_retired())
      ozone_set_header_icon(ozone, settings->uints.menu_ozone_header_icon);

   if (ozone->thumbnails.left.http_movie && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && !menu_media_controls_settings_active(&ozone->media))
   {
      if (menu_driver_http_movie_selected(&ozone->thumbnails.left)
            && (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
               || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
      {
         ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
         ozone->flags2 |= OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
      }
      else
      {
         gfx_thumbnail_reset(&ozone->thumbnails.left);
         ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);
         ozone->flags2 &= ~OZONE_FLAG2_SELECTION_CORE_IS_VIEWER;
      }
      /* HTTP rows skip ozone_update_thumbnail_image(). Recompute the
       * list geometry when returning to or leaving a live preview. */
      if (ozone->show_thumbnail_bar != ozone_thumbnail_bar_wanted(ozone))
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }

   if (!menu_media_controls_settings_active(&ozone->media)
         && (ozone->flags & OZONE_FLAG_IS_FILE_LIST) && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && !gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         && !gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)
         && (ozone->thumbnails.left.anim_player || ozone->thumbnails.right.anim_player))
   {
      gfx_thumbnail_reset(&ozone->thumbnails.left);
      gfx_thumbnail_reset(&ozone->thumbnails.right);
   }

   /* Advance animated thumbnails (animated WebP) once per frame on the
    * main thread. No-op for still images. */
   if (ozone->thumbnails.previous_picture.texture
         && !ozone_picture_transition_pending(&ozone->thumbnails.left)
         && !ozone_picture_transition_pending(&ozone->thumbnails.right))
      gfx_thumbnail_reset(&ozone->thumbnails.previous_picture);
   gfx_thumbnail_animate_group(&ozone->thumbnails.right,
         &ozone->thumbnails.left, ozone->player.active ? &ozone_side_media : NULL,
         menu_driver_get_current_time());
   if (ozone->player.active)
      ozone_player_update(ozone, menu_driver_get_current_time());

   /* Check whether screen dimensions or menu scale
    * factor have changed */
   scale_factor               = gfx_display_get_dpi_scale(p_disp, settings,
            dims, false, false);
   thumbnail_scale_factor     = settings->floats.ozone_thumbnail_scale_factor;
   padding_factor             = settings->floats.ozone_padding_factor;
   font_scale_factor_global   = (font_scale == 1) ? (settings->floats.ozone_font_scale_factor_global) : 1.0f;
   font_scale_factor_title    = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_title) : 1.0f;
   font_scale_factor_sidebar  = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_sidebar) : 1.0f;
   font_scale_factor_label    = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_label) : 1.0f;
   font_scale_factor_sublabel = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_sublabel) : 1.0f;
   font_scale_factor_time     = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_time) : 1.0f;
   font_scale_factor_footer   = (font_scale == 2) ? (settings->floats.ozone_font_scale_factor_footer) : 1.0f;

   if (     (scale_factor != ozone->last_scale_factor)
         || (thumbnail_scale_factor != ozone->last_thumbnail_scale_factor)
         || (padding_factor != ozone->last_padding_factor)
         || (font_scale_factor_global != ozone->last_font_scale_factor_global)
         || (font_scale_factor_title != ozone->last_font_scale_factor_title)
         || (font_scale_factor_sidebar != ozone->last_font_scale_factor_sidebar)
         || (font_scale_factor_label != ozone->last_font_scale_factor_label)
         || (font_scale_factor_sublabel != ozone->last_font_scale_factor_sublabel)
         || (font_scale_factor_time != ozone->last_font_scale_factor_time)
         || (font_scale_factor_footer != ozone->last_font_scale_factor_footer)
         || (dims != ozone->last_dims)
         || !string_is_equal(ozone->last_font_path,
               settings->paths.path_menu_ozone_font))
   {
      ozone->last_scale_factor               = scale_factor;
      ozone->last_thumbnail_scale_factor     = thumbnail_scale_factor;
      ozone->last_padding_factor             = padding_factor;
      ozone->last_font_scale_factor_global   = font_scale_factor_global;
      ozone->last_font_scale_factor_title    = font_scale_factor_title;
      ozone->last_font_scale_factor_sidebar  = font_scale_factor_sidebar;
      ozone->last_font_scale_factor_label    = font_scale_factor_label;
      ozone->last_font_scale_factor_sublabel = font_scale_factor_sublabel;
      ozone->last_font_scale_factor_time     = font_scale_factor_time;
      ozone->last_font_scale_factor_footer   = font_scale_factor_footer;
      ozone->last_dims                       = dims;

      /* Note: We don't need a full context reset here
       * > Just rescale layout, and reset frame time counter */
      ozone_set_layout(ozone, settings->paths.directory_assets,
            ozone_collapse_sidebar,
            video_driver_is_threaded());
      video_driver_monitor_reset();
   }

   if (ozone->dropdown.depth)
   {
      ozone_dropdown_layout(ozone, MENU_LIST_GET_SELECTION(menu_list, 0)->size,
            menu_st->selection_ptr);
      ozone_dropdown_pointer(ozone);
      return;
   }

#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
   if (ozone_net_root(ozone))
   {
      unsigned page = ozone_net_page_id(ozone);
      ozone_net_scale(page, ozone->net_scale);
#ifdef HAVE_NETWORKING
      if (page == OZ_NET_HOST && !ozone->classic_editor.open
            && ozone_net_host_changed(MENU_LIST_GET_SELECTION(menu_list, 0)))
      {
         menu_st->selection_ptr = 0;
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
#endif
   }
#endif
   if (ozone->classic_editor.save_layout &&
         (!ozone->classic_editor.open || !ozone_net_root(ozone)))
   {
      menu_main_editor_t *editor = &ozone->classic_editor;
#ifdef HAVE_OVERLAY
      /* Changing detail actions does not change library rows. */
      if (editor->page == OZ_OVERLAY_DETAILS && ozone_net_root(ozone)
            && ozone_overlay_picker() && !config_get_ptr()->bools.kiosk_mode_enable
            && ozone->more_target_list == MENU_LIST_GET_SELECTION(menu_list, 0)
            && ozone->more_target_selection == menu_st->selection_ptr
            && menu_st->selection_ptr < ozone->more_target_list->size
            && ozone->more_target_list->list[menu_st->selection_ptr].type == FILE_TYPE_OVERLAY_BUILTIN)
      {
         editor->refresh = false;
         ozone_layout_panel(ozone, menu_st, MSG_OZONE_LAYOUT_MANAGE);
      }
#endif
      if (editor->refresh)
      {
         menu_st->selection_ptr = 0;
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
      editor->refresh = editor->open = false;
      editor->save_layout = NULL;
   }
   /* The shared Quick Menu pops its stack without going through
    * ozone_menu_entry_action(). Restore a Home launch before drawing
    * the playlist that dispatched it. */
   if (ozone->home.return_depth && !ozone->home.pending_path &&
         ozone->depth == 1 && ozone->categories_selection_ptr == ozone->home.pending_tab &&
         !settings->uints.menu_ozone_main_menu_layout && !runloop_is_content_switching())
      ozone_home_restore_game(ozone);
   if (!ozone->classic_editor.save_layout)
      ozone_classic_update(ozone, menu_st, settings);
   entries_end = (unsigned)MENU_LIST_GET_SELECTION(menu_list, 0)->size;

   /* Reset thumbnail bar when starting/closing content */
   if (((ozone->flags & OZONE_FLAG_LIBRETRO_RUNNING) > 0) != runloop_content_loaded())
   {
      ozone->flags ^= OZONE_FLAG_LIBRETRO_RUNNING;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;

      if ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && !runloop_is_content_switching())
      {
         if (ozone->flags & OZONE_FLAG_LIBRETRO_RUNNING)
            ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);
         else
            ozone->flags |=  (OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);
      }
   }

   /* Closing content can replace Quick Menu with the hidden launch
    * list after the running flag changes. Wait for the switch to settle. */
   if (ozone->home.grid && ozone->home.return_depth && !ozone->home.return_count)
   {
      if (runloop_content_loaded())
         ozone->home.grid_game_running = true;
      else if (ozone->home.grid_game_running && !runloop_is_content_switching())
      {
         ozone->home.return_depth = 3;
         ozone_home_restore_game(ozone);
      }
   }

   /* Reserve a column before measuring rows. Keep the same width
    * across the analog settings so moving between them does not
    * repeatedly rewrap the list. */
   {
      int column = 0;
      if (menu_pad_column() || menu_setting_has_input_preview(menu_st->stick_preview.id))
      {
         int available = (int)VIDEO_SCALE_W(dims) - 2 * ozone_get_entries_padding(ozone)
               - (int)ozone->animations.thumbnail_bar_position;
         if (available > 0)
            column = menu_pad_column() ? available / 3 : MIN(available / 5, (int)VIDEO_SCALE_H(dims) / 4);
      }
      if (column != ozone->stick_column_width)
      {
         ozone->stick_column_width = column;
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
         if (ozone->flags & OZONE_FLAG_CURSOR_MODE)
            ozone->preserve_scroll_on_compute = true;
      }
   }

   if (menu_show_sublabels && menu_current_sel_only && (ozone->selection != menu_st->selection_ptr))
   {
      ozone->selection_old = ozone->selection;
      ozone->flags        |= OZONE_FLAG_NEED_COMPUTE;
      ozone->flags        &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
      /* A hover changed the selection. Only the hovered entry grows a
       * sublabel; re-deriving the scroll from it would move the list
       * under a pointer that did not move, and undo a wheel notch. */
      if (ozone->flags & OZONE_FLAG_CURSOR_MODE)
         ozone->preserve_scroll_on_compute = true;
   }

   if (ozone->flags & OZONE_FLAG_NEED_COMPUTE)
   {
      ozone_compute_entries_position(ozone,
            settings->bools.savestate_thumbnail_enable,
            settings->bools.menu_show_sublabels,
            settings->bools.menu_show_sublabels_current_selection_only,
            settings->bools.content_runtime_log,
            settings->bools.content_runtime_log_aggregate,
            settings->bools.ozone_scroll_content_metadata,
            settings->bools.playlist_show_entry_idx,
            entries_end);
      ozone->flags &= ~OZONE_FLAG_NEED_COMPUTE;
   }

   ozone_refresh_footer_labels(ozone);

   ozone->selection        = menu_st->selection_ptr;

   /* Need to update this each frame, otherwise touchscreen
    * input breaks when changing orientation */
   p_disp->framebuf_dims   = dims;

   ozone->entries_coasting = false;

   /* Read pointer state */
   menu_input_get_pointer_state(&ozone->pointer);
   ozone_more_pointer(ozone);
   ozone->media.settings_user = ozone;
   ozone->media.settings_hide = ozone_media_settings_hide;
   ozone->media.settings_show = ozone_media_settings_show;
#ifdef HAVE_HOME_PLACEMENT
   ozone->media.native_edit_button = true;
   ozone->media.image_layout = menu_image_placement_layout;
   ozone->media.image_editing = menu_image_placement_active();
   menu_grid_sidebar_capture(ozone->home.active && ozone->home.grid &&
         ozone->home.browser.source_w && !ozone->home.browser.popup);
#endif
   ozone->media.statusbar_height = ozone->dimensions.footer_height;
   if (settings->bools.media_player_split_queue && !ozone->media.queue
         && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         && menu_media_selected_is_image(menu_st))
      ozone->media.queue = menu_picture_queue_new(menu_st);
   menu_media_controls_thumbnail(&ozone->media, &ozone->thumbnails.left,
         &ozone->thumbnails.right,
         (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            && !(ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
            && !menu_input_dialog_get_display_kb(),
         ozone_queue_update(ozone, dims, settings->bools.media_player_split_queue
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            && (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
            && !ozone->media.settings_open && !ozone->media.artwork
            && !menu_input_dialog_get_display_kb()),
         VIDEO_SCALE_H(dims),
         ozone->more_open || menu_grid_captures_pointer() ? NULL : &ozone->pointer,
         menu_driver_get_current_time());

   /* y_accel is measured per frame; normalise it to px per
    * 16.667 ms with the measured frame delta so velocity
    * thresholds mean the same physical speed at every
    * refresh rate */
   pointer_y_accel_norm = (p_anim->delta_time > 0.01f)
         ? (ozone->pointer.y_accel * (16.667f / p_anim->delta_time))
         : ozone->pointer.y_accel;

   /* If menu screensaver is active, update
    * screensaver and return */
   if (ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
   {
      menu_screensaver_iterate(
            ozone->screensaver,
            p_disp, p_anim,
            (enum menu_screensaver_effect)settings->uints.menu_screensaver_animation,
            settings->floats.menu_screensaver_animation_speed,
            ozone->theme->screensaver_tint,
            dims);
      ozone->cursor_fade_started = false;
      GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
      return;
   }

   /* Keep drawing the cursor, but restart list hover from the position
    * where the grid was dismissed, without replaying its motion. */
   if (menu_grid_captures_pointer())
   {
      ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
      ozone->cursor_pos_old = ozone->pointer.pos;
   }
   else if (ozone->pointer.type != MENU_POINTER_DISABLED)
   {
      /* When using a mouse, entry under pointer is
       * automatically selected
       * > Must therefore filter out small movements,
       *   otherwise scrolling with the mouse wheel
       *   becomes impossible... */
      if (ozone->pointer.type == MENU_POINTER_MOUSE)
      {
         int16_t cursor_x_delta = VIDEO_POS_X(ozone->pointer.pos)
            - VIDEO_POS_X(ozone->cursor_pos_old);
         int16_t cursor_y_delta = VIDEO_POS_Y(ozone->pointer.pos)
            - VIDEO_POS_Y(ozone->cursor_pos_old);

         if (   (cursor_x_delta >  ozone->pointer_active_delta)
             || (cursor_x_delta < -ozone->pointer_active_delta)
             || (cursor_y_delta >  ozone->pointer_active_delta)
             || (cursor_y_delta < -ozone->pointer_active_delta)
             || (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
            ozone->flags |=  OZONE_FLAG_CURSOR_MODE;
      }
      /* On touchscreens, just check for any movement */
      else
      {
         if (ozone->pointer.pos != ozone->cursor_pos_old)
            ozone->flags |=  OZONE_FLAG_CURSOR_MODE;
      }
   }

   /* With cursor mode off, movement is measured over a window rather
    * than one frame: slow movement wakes the pointer at any refresh
    * rate, while drift and stray bumps do not add up. */
   if (     (ozone->flags & OZONE_FLAG_CURSOR_MODE)
         || (menu_driver_get_current_time() - ozone->cursor_old_time
            > CURSOR_ACTIVE_WINDOW))
   {
      ozone->cursor_pos_old  = ozone->pointer.pos;
      ozone->cursor_old_time = menu_driver_get_current_time();
   }

   /* Pointer is disabled when:
    * - Showing fullscreen thumbnails
    * - On-screen keyboard is active
    * - A message box is being displayed */
   pointer_enabled = !ozone->more_open && !ozone_player_has_focus(ozone)
         &&
              (ozone->flags  & OZONE_FLAG_CURSOR_MODE)
         && (!(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
         && !menu_input_dialog_get_display_kb()
         && !(     menu_st->driver_data
               && BIT64_GET(menu_st->driver_data->state,
                  MENU_STATE_RENDER_MESSAGEBOX)
               && *MENU_STATE_TEXT(menu_st->driver_data));

   ozone_home_update(ozone, MENU_LIST_GET_SELECTION(menu_list, 0), settings, dims, pointer_enabled);
   ozone_home_prepare_scenes(ozone, settings, VIDEO_SCALE_W(dims));
   if (ozone->home.panes.width)
   {
      ozone_settings_panes_t *p = &ozone->home.panes;
      int y = VIDEO_POS_Y(ozone->pointer.pos);
      bool over = VIDEO_POS_X(ozone->pointer.pos) < p->width
            && y > ozone->dimensions.header_height
            && y < (int)VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height;
      if (menu_slider_pointer_active())
      {
         p->focus = p->coasting = ozone->entries_coasting = false;
         ozone->wheel_notches = 0;
      }
      if (p->suppress_release)
      {
         menu_input->pointer.y_accel = 0.0f;
         ozone->pointer.y_accel = pointer_y_accel_norm = 0.0f;
      }
      if (pointer_enabled && over && ozone->wheel_notches)
      {
         p->focus = true;
         p->scroll += 3.0f * ozone->wheel_notches * p->row;
         ozone->wheel_notches = 0;
         p->reveal = false;
      }
      if (p->pressed && !(ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
         p->pressed = false;
      if (p->pressed || p->coasting)
      {
         if (p->pressed && (ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         {
            p->dragged = true;
            p->scroll += p->last_y - y;
            p->last_y = y;
         }
         else if (p->coasting)
         {
            if (fabsf(pointer_y_accel_norm) < ozone->last_scale_factor || ozone->reduce_motion)
            {
               menu_input->pointer.y_accel = 0.0f;
               p->coasting = false;
            }
            else
               p->scroll -= ozone->pointer.y_accel;
         }
         ozone->pointer.y_accel = pointer_y_accel_norm = 0.0f;
         p->reveal = false;
         pointer_enabled = false;
      }
      ozone->home.panes.width = ozone_settings_pane_width(ozone, dims);
      ozone->sidebar_offset = ozone->home.panes.width - ozone->dimensions_sidebar_width;
   }

   /* Process pointer input, if required */
   if (ozone->classic_editor.open)
   {
      menu_main_pointer(&ozone->classic_editor, &ozone->pointer);
      pointer_enabled = false;
   }
#ifdef HAVE_OVERLAY
   if (ozone_net_root(ozone))
   {
      if (ozone_overlay_home())
         ozone_overlay_home_preview(ozone, ozone->last_dims);
      else if (ozone_overlay_picker() || ozone_net_page_id(ozone) == OZ_NET_PICKER)
         ozone_pad_preview_prepare(ozone, ozone->last_dims);
   }
#endif
   if (pointer_enabled && ozone_views_open(ozone))
   {
#ifdef HAVE_GFX_WIDGETS
      if (!ozone->views_edit.mode)
#endif
      {
         ozone->views_columns = 0;
         ozone_net_focus(ozone, ozone_views_hit(ozone,
                  VIDEO_POS_X(ozone->pointer.pos), VIDEO_POS_Y(ozone->pointer.pos)));
      }
      pointer_enabled = false;
   }
   if (pointer_enabled && ozone_net_root(ozone))
   {
      ozone_net_focus(ozone, ozone_net_hit(ozone,
               VIDEO_POS_X(ozone->pointer.pos), VIDEO_POS_Y(ozone->pointer.pos)));
      pointer_enabled = false;
   }
   if (pointer_enabled && !ozone->home.active)
   {
      bool pointer_in_sidebar, last_pointer_in_sidebar;
      bool pointer_in_body = VIDEO_POS_Y(ozone->pointer.pos) > ozone->dimensions.header_height
            && VIDEO_POS_Y(ozone->pointer.pos) < (int)VIDEO_SCALE_H(dims)
                  - ozone->dimensions.footer_height;
      menu_rows_t *selection_buf    = MENU_LIST_GET_SELECTION(menu_list, 0);
      uintptr_t     animation_tag   = (uintptr_t)selection_buf;

      int entry_padding             = (ozone->depth == 1 || ozone->home.panes.width)
            ? ozone->dimensions.entry_padding_horizontal_half
            : ozone->dimensions.entry_padding_horizontal_full;
      float entry_x                 = ozone->dimensions_sidebar_width
            + ozone->sidebar_offset
            + entry_padding;
      float entry_width             = VIDEO_SCALE_W(dims)
            - ozone->stick_column_width
            - ozone->dimensions_sidebar_width
            - ozone->sidebar_offset
            - entry_padding * 2
            - ozone->animations.thumbnail_bar_position;
      bool first_entry_found        = false;
      bool last_entry_found         = false;

      unsigned horizontal_list_size = (ozone->show_playlist_tabs)
            ? (unsigned)ozone->horizontal_list.size
            : 0;
      float category_height         = ozone->dimensions.sidebar_entry_height
            + ozone->dimensions.sidebar_entry_padding_vertical;
      bool first_category_found     = false;
      bool last_category_found      = false;

      /* Check whether pointer is operating on entries
       * or sidebar
       * > Note 1: Since touchscreens effectively 'lose their
       *   place' when a touch is released, we can only perform
       *   this this check if the pointer is currently
       *   pressed - i.e. we must preserve the values set the
       *   last time the screen was touched.
       *   With mouse input we have a permanent cursor, so this
       *   is not an issue
       * > Note 2: Windows seems to report negative pointer
       *   coordinates when the cursor goes off the left hand
       *   side of the screen/window, so checking whether
       *   pointer.x is less than the effective sidebar width
       *   generates a false positive when ozone->depth > 1.
       *   We therefore must also check whether the sidebar
       *   is currently being drawn */
      /* Home categories handle their own input. Never hand their
       * pointer events to the Classic sidebar during transitions. */
      if (ozone->home.panes.width)
         ozone->flags2 &= ~OZONE_FLAG2_POINTER_IN_SIDEBAR;
      if (ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
         ozone->flags2 |=  OZONE_FLAG2_LAST_POINTER_IN_SIDEBAR;
      else
         ozone->flags2 &= ~OZONE_FLAG2_LAST_POINTER_IN_SIDEBAR;
      if (pointer_in_body && ((ozone->pointer.type == MENU_POINTER_MOUSE)
               || (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)))
      {
         if (!ozone->home.panes.width && (ozone->flags & OZONE_FLAG_DRAW_SIDEBAR)
               && (VIDEO_POS_X(ozone->pointer.pos) < ozone->dimensions_sidebar_width
                +  ozone->sidebar_offset))
            ozone->flags2 |=  OZONE_FLAG2_POINTER_IN_SIDEBAR;
         else
            ozone->flags2 &= ~OZONE_FLAG2_POINTER_IN_SIDEBAR;
      }

      pointer_in_sidebar      = ozone->flags2 &
         OZONE_FLAG2_POINTER_IN_SIDEBAR;
      last_pointer_in_sidebar = ozone->flags2 &
         OZONE_FLAG2_LAST_POINTER_IN_SIDEBAR;
      /* If pointer has switched from entries to sidebar
       * or vice versa, must reset pointer acceleration */
      if (     (     pointer_in_sidebar)
            != (last_pointer_in_sidebar))
      {
         menu_input->pointer.y_accel = 0.0f;
         ozone->pointer.y_accel      = 0.0f;
      }

      /* If pointer is a mouse, then automatically follow
       * mouse focus from entries to sidebar (and vice versa) */
      if (pointer_in_body && ozone->pointer.type == MENU_POINTER_MOUSE)
      {
         /* Following the pointer moves focus, not the list: the
          * thumbnail bar comes and goes and rewraps every entry, but
          * the selection is wherever the pointer left it, so the
          * compute keeps the view instead of re-deriving it from the
          * selection. Pad/keyboard transitions still re-derive. */
         if (       (pointer_in_sidebar)
               && (!(last_pointer_in_sidebar))
               && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)))
         {
            ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, animation_tag);
            ozone->preserve_scroll_on_compute = true;
         }
         else if (   (!pointer_in_sidebar)
                  && (last_pointer_in_sidebar)
                  && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         {
            if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
            {
               ozone_leave_sidebar(ozone, ozone_collapse_sidebar, animation_tag,
                     settings->uints.menu_remember_selection);
               ozone->preserve_scroll_on_compute = true;
            }
         }
      }
      else if (pointer_in_body && ozone->pointer.type == MENU_POINTER_TOUCHSCREEN)
      {
         if (       (pointer_in_sidebar)
               && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)))
            ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, animation_tag);
      }

      /* Assume the pointer sits between rows until one of the loops
       * below finds it inside a category or an entry. The gaps, the
       * header, the footer and the thumbnail bar are all places
       * where a mouse can rest with nothing under it. Each list
       * answers for itself; a pointer resting over one of them says
       * nothing about what the other should be drawing. */
      ozone->pointer_entries_selection = OZONE_ENTRY_NONE;
      ozone->flags2                   &= ~OZONE_FLAG2_POINTER_ON_CATEGORY;

      /* Update scrolling - must be done first, otherwise
       * cannot determine entry/category positions
       * > Entries */
      if (!(ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR))
      {
         float previous_scroll = ozone->animations.scroll_y;
         float entry_bottom_boundary = VIDEO_SCALE_H(dims)
               - ozone->dimensions.header_height
               - ozone->dimensions.spacer_1px
               - ozone->dimensions.footer_height
               - ozone->dimensions.entry_padding_vertical * 2;

         ozone->animations.scroll_y += ozone->pointer.y_accel;

         if (ozone->wheel_notches)
         {
            /* A selection made before the wheel was touched may
             * still be animating the list towards itself. */
            gfx_animation_kill_by_tag(&animation_tag);
            ozone->animations.scroll_y -= (float)ozone->wheel_notches
                  * ozone_get_wheel_step(ozone, false);
            ozone->wheel_notches        = 0;
         }

         if (ozone->animations.scroll_y + ozone->entries_height < entry_bottom_boundary)
            ozone->animations.scroll_y = entry_bottom_boundary - ozone->entries_height;

         if (ozone->animations.scroll_y > 0.0f)
            ozone->animations.scroll_y = 0.0f;
         ozone->entries_coasting = ozone->pointer.type == MENU_POINTER_TOUCHSCREEN
               && !(ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
               && fabsf(pointer_y_accel_norm) >= ozone->last_scale_factor
               && previous_scroll != ozone->animations.scroll_y;
      }
      /* > Sidebar
       * Only process sidebar input here if the
       * cursor is currently *in* the sidebar */
      else if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
      {
         float sidebar_bottom_boundary = VIDEO_SCALE_H(dims) -
               (ozone->dimensions.header_height + ozone->dimensions.spacer_1px) -
               ozone->dimensions.footer_height -
               ozone->dimensions.sidebar_padding_vertical;
         float sidebar_height          = ozone_get_sidebar_height(ozone);

         ozone->animations.scroll_y_sidebar += ozone->pointer.y_accel;

         if (ozone->wheel_notches)
         {
            ozone->animations.scroll_y_sidebar -=
                  (float)ozone->wheel_notches * ozone_get_wheel_step(ozone, true);
            ozone->wheel_notches                = 0;
         }

         if (ozone->animations.scroll_y_sidebar + sidebar_height < sidebar_bottom_boundary)
            ozone->animations.scroll_y_sidebar = sidebar_bottom_boundary - sidebar_height;

         if (ozone->animations.scroll_y_sidebar > 0.0f)
            ozone->animations.scroll_y_sidebar = 0.0f;
      }

      /* Keep visible ranges current when switching input devices. */
      ozone->first_onscreen_entry   = 0;
      ozone->last_onscreen_entry    = 0;
      if (entries_end > 0)
         ozone->last_onscreen_entry = entries_end - 1;

      for (i = ozone_entry_start(ozone, selection_buf, entries_end, false);
            i < entries_end; i++)
      {
         float entry_y;
         ozone_node_t *node = (ozone_node_t*)selection_buf->list[i].userdata;

         /* Sanity check */
         if (!node)
            break;

         /* Get current entry y position */
         entry_y = ozone_entry_top(ozone, node);

         /* Check whether this is the first on screen entry */
         if (!first_entry_found)
         {
            if ((entry_y + OZONE_NODE_HEIGHT(node)) > ozone->dimensions.header_height)
            {
               ozone->first_onscreen_entry = i;
               first_entry_found = true;
            }
         }
         /* Check whether this is the last on screen entry */
         else if (!last_entry_found)
         {
            if (entry_y > (VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height))
            {
               /* Current entry is off screen - get index
                * of previous entry */
               if (i > 0)
               {
                  ozone->last_onscreen_entry = i - 1;
                  last_entry_found = true;
               }
            }
         }

         /* Track pointer input, if required */
         if (     (!(ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR))
               && first_entry_found
               && !last_entry_found
               && pointer_in_body)
         {
            /* Check whether pointer is within the bounds
             * of the current entry */
            if (     (VIDEO_POS_X(ozone->pointer.pos) > entry_x)
                  && (VIDEO_POS_X(ozone->pointer.pos) < entry_x + entry_width)
                  && (VIDEO_POS_Y(ozone->pointer.pos) > entry_y)
                  && (VIDEO_POS_Y(ozone->pointer.pos) < entry_y + OZONE_NODE_HEIGHT(node)))
            {
               /* Pointer selection is always updated */
               menu_input->ptr = (unsigned)i;
               if (ozone->pointer.type == MENU_POINTER_MOUSE)
                  ozone->pointer_entries_selection = i;

               /* If pointer is a mouse, then automatically
                * select entry under cursor */
               if (ozone->pointer.type == MENU_POINTER_MOUSE)
               {
                  /* Note the fudge factor - cannot auto select
                   * items while drag-scrolling the entry list,
                   * so have to wait until pointer acceleration
                   * drops below a 'sensible' level... */
                  if (     (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
                        && !(ozone->home.panes.width && ozone->home.panes.focus)
                        && (i != ozone->selection)
                        && (pointer_y_accel_norm < ozone->last_scale_factor)
                        && (pointer_y_accel_norm > -ozone->last_scale_factor))
                  {
                     menu_st->selection_ptr = i;

                     /* If this is a playlist, must update thumbnails */
                     if (     (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
                           || (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST))
                     {
                        ozone->flags &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
                        ozone_set_thumbnail_content(ozone, "");
                        ozone_update_thumbnail_image(ozone);
                     }
                     /* Also savestate thumbnails need updating */
                     else if (((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
                           && ozone->depth >= 2)
                           || (ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
                     {
                        ozone_update_savestate_thumbnail_path(ozone, (unsigned)i);
                        ozone_update_savestate_thumbnail_image(ozone);
                     }
                  }
               }

               /* If pointer is pressed and stationary, and
                * if pointer has been held for at least
                * MENU_INPUT_PRESS_TIME_SHORT ms, automatically
                * select current entry */
               if (       (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
                     && (!(ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
                     && (ozone->pointer.press_duration >= MENU_INPUT_PRESS_TIME_SHORT)
                     && (i != ozone->selection))
               {
                  menu_st->selection_ptr = i;

                  /* If we are currently in the sidebar, leave it */
                  if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
                  {
                     if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
                     {
                        ozone_leave_sidebar(ozone, ozone_collapse_sidebar, animation_tag,
                              settings->uints.menu_remember_selection);
                        ozone->preserve_scroll_on_compute = true;
                     }
                  }
                  /* If this is a playlist, must update thumbnails */
                  else if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
                  {
                     ozone_set_thumbnail_content(ozone, "");
                     ozone_update_thumbnail_image(ozone);
                  }
               }
            }
         }

         if (last_entry_found)
            break;
      }

      /* >> Loop over all categories */
      ozone->first_onscreen_category = 0;
      ozone->last_onscreen_category  = ozone->system_tab_end + horizontal_list_size;

      for (i = 0; i < ozone->system_tab_end + horizontal_list_size + 1; i++)
      {
         /* Get current category y position */
         float category_y = ozone->dimensions.header_height
               + ozone->dimensions.spacer_1px
               + ozone->dimensions.sidebar_padding_vertical
               + (category_height * i)
               + ((i > ozone->system_tab_end)
                     ? (ozone->dimensions.sidebar_entry_padding_vertical + ozone->dimensions.spacer_1px)
                     : 0)
               + ozone->animations.scroll_y_sidebar;

         /* Check whether this is the first on screen category */
         if (!first_category_found)
         {
            if ((category_y + category_height) > ozone->dimensions.header_height)
            {
               ozone->first_onscreen_category = i;
               first_category_found = true;
            }
         }
         /* Check whether this is the last on screen category */
         else if (!last_category_found)
         {
            if (category_y > (VIDEO_SCALE_H(dims) - ozone->dimensions.footer_height))
            {
               /* Current category is off screen - get index
                * of previous category */
               if (i > 0)
               {
                  ozone->last_onscreen_category = i - 1;
                  last_category_found = true;
               }
            }
         }

         /* Track pointer input, if required */
         if (     (ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
               && (ozone->flags  & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               && first_category_found
               && !last_category_found
               && pointer_in_body)
         {
            /* If pointer is within the bounds of the
             * current category, cache category index
             * (for use in next 'pointer up' event) */
            if (     (VIDEO_POS_Y(ozone->pointer.pos) > category_y)
                  && (VIDEO_POS_Y(ozone->pointer.pos) < category_y + ozone->dimensions.sidebar_entry_height))
            {
               ozone->pointer_categories_selection = i;
               ozone->flags2 |= OZONE_FLAG2_POINTER_ON_CATEGORY;
            }
         }

         if (last_category_found)
            break;
      }
   }
   /* Pointer input is not being read, so it drives nothing either -
    * a keypress clears cursor mode and lands here. */
   else
   {
      ozone->pointer_entries_selection = OZONE_ENTRY_NONE;
      ozone->flags2                   &= ~OZONE_FLAG2_POINTER_ON_CATEGORY;
   }

   if (!settings->uints.playlist_entry_action
         && (ozone->flags & OZONE_FLAG_IS_PLAYLIST) && runloop_content_loaded()
         && menu_st->selection_ptr < MENU_LIST_GET_SELECTION(menu_list, 0)->size
         && MENU_LIST_GET_SELECTION(menu_list, 0)->list[menu_st->selection_ptr].type
               == FILE_TYPE_RPL_ENTRY)
      playlist_get_index(playlist_get_cached(),
            MENU_LIST_GET_SELECTION(menu_list, 0)->list[menu_st->selection_ptr].entry_idx,
            &confirm_entry);
   ozone->confirm_action = ozone_confirm_for_selection(ozone,
         MENU_LIST_GET_SELECTION(menu_list, 0), menu_st->selection_ptr,
         !settings->uints.playlist_entry_action
               ? ozone_playlist_confirm_action(confirm_entry,
                     confirm_entry ? path_get(RARCH_PATH_CONTENT) : NULL,
                     settings->bools.quick_menu_show_resume_content)
               : OZONE_CONFIRM_OPTIONS,
         (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && menu_media_selected_history_image(menu_st) != NULL);

   if (ozone->home.active && ozone->home.grid && (ozone->home.browser.focus
            || ozone->home.browser.popup || !ozone->home.count))
      ozone->confirm_action = OZONE_CONFIRM_OPEN;
   else if (ozone->home.active)
      ozone->confirm_action = !ozone->home.lower
            && ozone->home.tiles[ozone->home.tile].id == OZ_HOME_RESUME
            ? OZONE_CONFIRM_RESUME : !ozone->home.lower
            && ozone->home.tiles[ozone->home.tile].id == OZ_HOME_RECENT
            ? OZONE_CONFIRM_RUN : OZONE_CONFIRM_OPEN;

   /* Give the previous cover range one update to retire after leaving the list. */
   if (ozone->cover_list || ozone->cover_first < ozone->cover_end)
      ozone_update_covers(ozone, MENU_LIST_GET_SELECTION(menu_list, 0),
            menu_st, settings);

   /* Handle any pending thumbnail load requests */
   if (      !ozone->player.active
         && (ozone->show_thumbnail_bar
               || (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
         && (ozone->thumbnails.pending != OZONE_PENDING_THUMBNAIL_NONE))
   {
      size_t selection                         = menu_st->selection_ptr;
      playlist_t *playlist                     = playlist_get_cached();
      unsigned gfx_thumbnail_upscale_threshold = settings->uints.gfx_thumbnail_upscale_threshold;
      bool network_on_demand_thumbnails        = settings->bools.network_on_demand_thumbnails;

      enum ozone_pending_thumbnail_type pending = ozone->thumbnails.pending;
      bool try_right = (pending & OZONE_PENDING_THUMBNAIL_RIGHT)
            && ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_UNKNOWN;
      bool try_left = (pending & OZONE_PENDING_THUMBNAIL_LEFT)
            && ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_UNKNOWN;
#ifdef HAVE_NETWORKING
      bool defer = network_on_demand_thumbnails && playlist && menu_st->thumbnail_path_data
            && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            && !(ozone->flags2 & (OZONE_FLAG2_SELECTION_CORE_IS_VIEWER |
                  OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS));
      /* Only a settled selection
       * needs a network task, even when both previews are missing. */
      if (defer)
         network_on_demand_thumbnails = false;
#endif

      /* Search and temporary ordering can move a game to another row. */
      if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
         selection = menu_st->thumbnail_path_data
            ? menu_st->thumbnail_path_data->playlist_index
            : 0;
      else if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
      {
         const menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_list, 0);
         if (selection < list->size && list->list[selection].type == FILE_TYPE_RPL_ENTRY)
            selection = list->list[selection].entry_idx;
      }

      switch (ozone->thumbnails.pending)
      {
         case OZONE_PENDING_THUMBNAIL_BOTH:
            gfx_thumbnail_request_streams(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  playlist, selection,
                  &ozone->thumbnails.right,
                  &ozone->thumbnails.left,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (     (ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
                  && (ozone->thumbnails.left.status  != GFX_THUMBNAIL_STATUS_UNKNOWN))
               ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
            break;
         case OZONE_PENDING_THUMBNAIL_RIGHT:
            gfx_thumbnail_request_stream(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  GFX_THUMBNAIL_RIGHT,
                  playlist, selection,
                  &ozone->thumbnails.right,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
               ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
            break;
         case OZONE_PENDING_THUMBNAIL_LEFT:
            gfx_thumbnail_request_stream(
                  menu_st->thumbnail_path_data,
                  p_anim,
                  GFX_THUMBNAIL_LEFT,
                  playlist, selection,
                  &ozone->thumbnails.left,
                  gfx_thumbnail_upscale_threshold,
                  network_on_demand_thumbnails);

            if (ozone->thumbnails.left.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
               ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
            break;
         default:
            break;
      }

      if (playlist && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            && !(ozone->flags2 & OZONE_FLAG2_SELECTION_CORE_IS_VIEWER))
      {
         bool single = pending != OZONE_PENDING_THUMBNAIL_BOTH;
         if (try_right && ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_MISSING)
            ozone_playstation_fallback(playlist, selection, &ozone->thumbnails.right,
                  gfx_thumbnail_upscale_threshold, true, single);
         if (try_left && ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_MISSING)
            ozone_playstation_fallback(playlist, selection, &ozone->thumbnails.left,
                  gfx_thumbnail_upscale_threshold, single, single);
      }

#ifdef HAVE_NETWORKING
      if (defer && ozone->thumbnails.pending == OZONE_PENDING_THUMBNAIL_NONE)
      {
         const gfx_thumbnail_path_data_t *paths = menu_st->thumbnail_path_data;
         unsigned right = 0, left = 0;
         if ((pending & OZONE_PENDING_THUMBNAIL_RIGHT)
               && ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_MISSING)
            right = gfx_thumbnail_resolve_type(paths->playlist_right_mode,
                  settings->uints.gfx_thumbnails);
         if ((pending & OZONE_PENDING_THUMBNAIL_LEFT)
               && ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_MISSING)
            left = gfx_thumbnail_resolve_type(paths->playlist_left_mode,
                  settings->uints.menu_left_thumbnails);
         if (right || left)
         {
            retro_time_t now = menu_driver_get_current_time();
            if (now < ozone->thumbnails.preview_after)
               ozone->thumbnails.pending = pending;
            else if (task_visible_thumbnail_pending())
            {
               ozone->thumbnails.preview_waiting = true;
               ozone->thumbnails.preview_after = now + 100000;
               ozone->thumbnails.pending = pending;
            }
            else if (ozone->thumbnails.preview_waiting)
            {
               /* A different view or playlist may have saved this same
                * artwork. Recheck only missing panels once after it finishes. */
               ozone->thumbnails.preview_waiting = false;
               if (right)
                  gfx_thumbnail_reset(&ozone->thumbnails.right);
               if (left)
                  gfx_thumbnail_reset(&ozone->thumbnails.left);
               ozone->thumbnails.pending = pending;
            }
            else if (selection < playlist_size(playlist))
               task_push_missing_previews(paths->system, playlist,
                     (unsigned)selection, right, left);
         }
      }
#endif
      if (ozone->thumbnails.left.status  != GFX_THUMBNAIL_STATUS_UNKNOWN)
         ozone->thumbnails_left_status_prev  = ozone->thumbnails.left.status;
      if (ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_UNKNOWN)
         ozone->thumbnails_right_status_prev = ozone->thumbnails.right.status;
   }

   i = menu_st->entries.begin;

   if (i >= entries_end)
      menu_st->entries.begin = 0;

   ozone->cursor_fade_started = false;
   GFX_ANIMATION_CLEAR_ACTIVE(p_anim);

   /* The frame's thumbnail requests go out together */
   gfx_thumbnail_flush_requests();
}

static uint64_t ozone_header_ticker_index(ozone_handle_t *ozone,
      const gfx_animation_t *p_anim, const char *text, unsigned width, bool smooth)
{
   uint64_t index;
   unsigned glyph_width = ozone->fonts.title.glyph_width;
   uint64_t delay = smooth ? (uint64_t)glyph_width * 2 : 2;
   bool changed = !string_is_equal(ozone->header_ticker.text, text);
   if (changed)
      strlcpy(ozone->header_ticker.text, text, sizeof(ozone->header_ticker.text));
   if (changed || !ozone->header_ticker.valid
         || ozone->header_ticker.width != width
         || ozone->header_ticker.glyph_width != glyph_width
         || ozone->header_ticker.context_generation != ozone->context_generation)
   {
      ozone->header_ticker.valid = true;
      ozone->header_ticker.width = width;
      ozone->header_ticker.glyph_width = glyph_width;
      ozone->header_ticker.context_generation = ozone->context_generation;
      ozone->header_ticker.start = p_anim->ticker_idx;
      ozone->header_ticker.pixel_start = p_anim->ticker_pixel_idx;
   }
   index = smooth ? p_anim->ticker_pixel_idx - ozone->header_ticker.pixel_start
         : p_anim->ticker_idx - ozone->header_ticker.start;
   /* Hold the beginning for two character steps at the configured speed. */
   return index > delay ? index - delay : 0;
}

#ifdef HAVE_HOME_PLACEMENT
static int ozone_media_edit_top(const ozone_handle_t *ozone,
      const gfx_media_layout_t *layout)
{
   return (layout->image_hidden_bars & 1) ? 0
         : ozone->dimensions.header_height + ozone->dimensions.spacer_1px;
}

static bool ozone_media_edit_hit(const ozone_handle_t *ozone, int x, int y)
{
   int top = ozone_media_edit_top(ozone, &ozone->media.controls.layout);
   return x >= 0 && x < 120 * ozone->last_scale_factor
         && y >= top && y < top + (int)ozone->dimensions.header_height;
}

static bool ozone_media_edit_visible(const ozone_handle_t *ozone)
{
   const gfx_media_view_t *view = menu_media_view(&ozone->media);
   return (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (view->image || view->visible) && !view->statusbars_hidden
         && !view->settings_preview && !menu_grid_captures_pointer()
         && !menu_image_placement_active() && !ozone->more_open
         && !config_get_ptr()->bools.kiosk_mode_enable;
}
#endif

OZONE_NOINLINE static void ozone_draw_header(
      ozone_handle_t *ozone,
      const uintptr_t *icons_tex,
      uintptr_t fallback_logo,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      const video_frame_info_t *video_info,
      void *userdata,
      unsigned video_dims,
      bool battery_level_enable,
      bool timedate_enable,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   char title[NAME_MAX_LENGTH];
   const char *header_text;
   const char *title_source = (ozone->flags2 & (OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS
         | OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
         ? (menu_media_view(&ozone->media)->external_image ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE)
               : ozone->fullscreen_thumbnail_label) : ozone->title;
   gfx_animation_ctx_ticker_t ticker;
   gfx_animation_ctx_ticker_smooth_t ticker_smooth;
   unsigned ticker_x_offset                 = 0;
   unsigned timedate_offset                 = 0;
   uintptr_t header_icon                    = ozone->header_icon;
   bool use_smooth_ticker                   = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
   float *col                               = ozone->theme->entries_icon;
   float scale_factor                       = ozone->last_scale_factor;
   float header_margin                      = 40 * scale_factor;
   float header_margin_min                  = ozone->dimensions.sidebar_entry_icon_padding;
   unsigned logo_icon_size;
   unsigned status_icon_size                = 80 * scale_factor;
   unsigned status_row_size;
   int title_width;
   float title_x;
   bool clip_title;
   bool own_blend;
   unsigned separator_margin;
   unsigned separator;
   enum gfx_animation_ticker_type menu_ticker_type;
   gfx_display_ctx_driver_t *dispctx;

   /* Leave the cached browser icon intact for the return to the list. */
   if (video_info->menu.ozone_header_icon == OZONE_HEADER_ICON_DYNAMIC
         && (ozone->flags2 & (OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)))
   {
      if (menu_media_view(&ozone->media)->image && !menu_media_view(&ozone->media)->pages
            && icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE])
         header_icon = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE];
#ifdef HAVE_AUDIOMIXER
      else if ((ozone->thumbnails.left.music_player || ozone->thumbnails.right.music_player)
            && icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC])
         header_icon = icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC];
#endif
   }

   /* No header icon yet while the setting wants one: the RetroArch
    * logo of this frame's own textures. Not kept: under threaded video
    * this runs on the video thread, and a kept handle outlives the
    * textures a context reset frees after this frame. */
   if (  !header_icon
       && video_info->menu.ozone_header_icon != OZONE_HEADER_ICON_NONE)
      header_icon = fallback_logo;

   if (video_info->menu.ozone_header_icon != OZONE_HEADER_ICON_NONE
         && ((ozone->depth == 1 && ozone_net_root(ozone)) || ozone_home_link_visible(ozone)) && ozone->home.icons[OZ_HOME_BACK])
      header_icon = GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_BACK]);

   if (video_info->menu.ozone_header_icon != OZONE_HEADER_ICON_NONE && ozone_views_open(ozone))
      header_icon = GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_VIDEO_VIEWS]);

   logo_icon_size                           = (header_icon) ? 60 * scale_factor : 0;
   status_row_size                          = 160 * scale_factor;
   separator_margin                         = 30 * scale_factor;
   separator                                = video_info->menu.ozone_header_separator;
   menu_ticker_type                         = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   dispctx                                  = p_disp->dispctx;
   clip_title                               = dispctx && dispctx->scissor_begin
         && dispctx->scissor_end;

   header_margin *= ozone->last_padding_factor;
   if (header_margin < header_margin_min)
      header_margin = header_margin_min;

   gfx_display_set_alpha(col, ozone->animations.alpha);

   /* Initial ticker configuration */
   if (use_smooth_ticker)
   {
      ticker_smooth.idx           = p_anim->ticker_pixel_idx;
      ticker_smooth.font_scale    = 1.0f;
      ticker_smooth.type_enum     = menu_ticker_type;
      ticker_smooth.spacer        = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
      ticker_smooth.x_offset      = &ticker_x_offset;
      ticker_smooth.dst_str_width = NULL;
   }
   else
   {
      ticker.idx                  = p_anim->ticker_idx;
      ticker.type_enum            = menu_ticker_type;
      ticker.spacer               = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
   }

   /* Separator */
   if (ozone->home.active)
      title_source = msg_hash_to_str(ozone->home.grid
            ? MENU_ENUM_LABEL_VALUE_OZONE_ALL_GAMES : MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_HOME);
#ifdef HAVE_OVERLAY
   else if (ozone_overlay_home() && ozone_net_root(ozone))
      title_source = msg_hash_to_str(MSG_OZONE_OVERLAY_HOME);
   else if (ozone_overlay_picker() && ozone_net_root(ozone))
      title_source = msg_hash_to_str(MSG_OZONE_OVERLAY_LIBRARY);
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_PYROWAVE
   else if (ozone_net_root(ozone) && ozone_net_page_id(ozone) == OZ_NET_PYRO)
      title_source = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PYROWAVE_DEVICES);
#endif
   else if (ozone_net_root(ozone) && ozone_room_browser())
      title_source = msg_hash_to_str(MSG_OZONE_BROWSE_ROOMS);
   else if (ozone->depth == 1 && ozone_net_root(ozone))
      title_source = msg_hash_to_str(ozone_system_tabs_value[OZONE_SYSTEM_TAB_NETPLAY]);
#endif
   if (separator && !ozone->home.active && !ozone_net_root(ozone))
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ((separator == OZONE_HEADER_SEPARATOR_NORMAL) ? separator_margin : 0),
            ozone->dimensions.header_height,
            VIDEO_SCALE_PACK(video_width
                  - ((separator == OZONE_HEADER_SEPARATOR_NORMAL)
                     ? (separator_margin * 2) : 0),
                  ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme->header_footer_separator,
            NULL);

   /* The logo, battery and clock share the header viewport. */
   own_blend = dispctx && !p_disp->blend_on
         && (logo_icon_size || battery_level_enable || timedate_enable);
   if (own_blend)
      gfx_display_blend_begin(dispctx, userdata);

   /* Icon */
   if (dispctx && logo_icon_size)
   {
      if (dispctx->draw)
      {
         ozone_draw_icon(
               p_disp,
               userdata,
               video_dims,
               logo_icon_size,
               logo_icon_size,
               header_icon,
               header_margin - (logo_icon_size / 12),
               (ozone->dimensions.header_height - logo_icon_size) / 2,
               0.0f,
               1.0f,
               col,
               mymat);
      }
   }

   /* Battery */
   if (battery_level_enable)
   {
      gfx_display_ctx_powerstate_t powerstate;
      char msg[12];
      size_t msg_len;

      msg[0] = '\0';
      msg_len = menu_display_powerstate(&powerstate, msg, sizeof(msg));

      if (powerstate.battery_enabled)
      {
         float icon_width = 35 * scale_factor;
         float text_offset = ozone->classic_editor.base_spacing * 2.5f;
         int text_width = font_driver_get_message_width(ozone->fonts.time.font,
               msg, msg_len, 1.0f);
         timedate_offset  = header_margin + icon_width + text_offset + ozone->classic_editor.base_spacing * 3;
         status_row_size += timedate_offset;
         if (text_width > 0)
         {
            float text_span = header_margin + icon_width - text_offset + text_width;
            float icon_span = header_margin + status_icon_size - icon_width;
            status_row_size = ((text_span > icon_span) ? text_span : icon_span)
                  + ozone->dimensions.entry_icon_padding;
            /* The clock icon's right edge must clear the battery text. */
            if (timedate_offset < status_row_size + icon_width)
               timedate_offset = status_row_size + icon_width;
         }

         gfx_display_draw_text(
               ozone->fonts.time.font,
               msg,
               video_width - (header_margin + icon_width - text_offset),
               ozone->dimensions.header_height / 2 + ozone->fonts.time.line_centre_offset,
               video_dims,
               ozone->theme->text_rgba,
               TEXT_ALIGN_RIGHT,
               1.0f,
               false,
               1.0f,
               false);

         if (dispctx)
         {
            if (dispctx->draw)
               ozone_draw_icon(
                     p_disp,
                     userdata,
                     video_dims,
                     status_icon_size,
                     status_icon_size,
                     icons_tex[powerstate.charging
                           ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_CHARGING
                           : (powerstate.percent > 80) ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL
                           : (powerstate.percent > 60) ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_80
                           : (powerstate.percent > 40) ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_60
                           : (powerstate.percent > 20) ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_40
                           : OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_20],
                     video_width - (header_margin + status_icon_size - icon_width),
                     (6 * scale_factor),
                     0.0f,
                     1.0f,
                     col,
                     mymat);
         }
      }
   }

   /* An enabled battery setting may have no indicator on this device. */
   if (!timedate_enable && !timedate_offset)
      status_row_size = header_margin;

   /* Timedate */
   if (timedate_enable)
   {
      float icon_width     = 35 * scale_factor;
      float text_offset    = ozone->classic_editor.base_spacing * 3.0f;
      size_t timedate_len;
      const char *timedate = menu_display_timedate(
            video_info->menu.timedate_style,
            video_info->menu.timedate_date_separator, &timedate_len, NULL);
      int text_width = font_driver_get_message_width(ozone->fonts.time.font,
            timedate, timedate_len, 1.0f);

      if (!timedate_offset)
         timedate_offset = header_margin;

      gfx_display_draw_text(
            ozone->fonts.time.font,
            timedate,
            video_width - (timedate_offset + status_icon_size - icon_width - text_offset),
            ozone->dimensions.header_height / 2 + ozone->fonts.time.line_centre_offset,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_RIGHT,
            1.0f,
            false,
            1.0f,
            false);

      if (dispctx)
      {
         if (dispctx->draw)
            ozone_draw_icon(
                  p_disp,
                  userdata,
                  video_dims,
                  status_icon_size,
                  status_icon_size,
                  icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOCK],
                  video_width - (timedate_offset + status_icon_size - icon_width),
                  (6 * scale_factor),
                  0.0f,
                  1.0f,
                  col,
                  mymat);
      }

      /* Reserve the left edge of the clock text or icon, plus a gap. */
      if (text_width > 0)
         status_row_size = timedate_offset + status_icon_size - icon_width
               + ((text_width > text_offset) ? text_width - text_offset : 0)
               + ozone->dimensions.entry_icon_padding;
      else
         status_row_size += 240 * scale_factor;
   }

   if (own_blend)
      gfx_display_blend_end(dispctx, userdata);

   title_x = header_margin + (logo_icon_size
         ? logo_icon_size + ozone->dimensions.entry_icon_padding : 0);
   title_width = (int)video_width - (int)status_row_size - (int)title_x;
   if (title_width <= 0)
   {
      ozone->header_ticker.valid = false;
      return;
   }

   /* Title */
   if (use_smooth_ticker)
   {
      ticker_smooth.idx         = ozone_header_ticker_index(ozone, p_anim,
            title_source, title_width, true);
      ticker_smooth.font        = ozone->fonts.title.font;
      ticker_smooth.selected    = true;
      ticker_smooth.field_width = title_width;
      ticker_smooth.src_str     = title_source;
      ticker_smooth.dst_str     = title;
      ticker_smooth.dst_str_len = sizeof(title);

      gfx_animation_ticker_smooth_view(&ticker_smooth, &header_text);
   }
   else
   {
      ticker.idx      = ozone_header_ticker_index(ozone, p_anim,
            title_source, title_width, false);
      ticker.s        = title;
      ticker.s_len    = sizeof(title);
      ticker.len      = title_width / ozone->fonts.title.glyph_width;
      ticker.str      = title_source;
      ticker.selected = true;

      gfx_animation_ticker_view(&ticker, &header_text);
   }

   /* Stepped tickers count glyphs; wide letters can exceed their field. */
   if (clip_title)
      gfx_display_scissor_begin(p_disp, userdata, video_dims, title_x, 0,
            VIDEO_SCALE_PACK(title_width, ozone->dimensions.header_height));

   gfx_display_draw_text(
         ozone->fonts.title.font,
         header_text,
         ticker_x_offset + title_x,
         ozone->dimensions.header_height / 2 + ozone->fonts.title.line_centre_offset,
         video_dims,
         ozone->theme->text_rgba,
         TEXT_ALIGN_LEFT,
         1.0f,
         false,
         1.0f,
         false);
   if (clip_title)
   {
      font_flush(video_dims, &ozone->fonts.title);
      dispctx->scissor_end(userdata, video_dims);
   }
}

/* "Press to Find" left of Manage, while a list of the controllers is
 * shown and two connected ones show one name. Draw only when the
 * remaining footer space fits the complete label. */
static OZONE_NOINLINE void ozone_draw_footer_pad_find(
      ozone_handle_t *ozone, const uintptr_t *icons_tex,
      gfx_display_t *p_disp, void *userdata, unsigned video_dims,
      math_matrix_4x4 *mymat, float *col, float icon_size, float icon_y,
      float icon_spacer, float icon_padding_small, float footer_text_y,
      float footer_margin)
{
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   ozone_footer_label_t *label       = &ozone->footer_labels.pad_find;

   label->x   -= label->width + icon_spacer;
   label->show = label->x >= footer_margin;
   if (!label->show)
   {
      label->x += label->width + icon_spacer;
      return;
   }

   if (dispctx && dispctx->draw)
   {
      gfx_display_blend_begin(dispctx, userdata);
      gfx_display_set_alpha(col, 0.5f);
      ozone_draw_icon(p_disp, userdata, video_dims, icon_size, icon_size,
            icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS],
            label->x, icon_y, 0.0f, 1.0f, col, mymat);
      gfx_display_blend_end(dispctx, userdata);
   }

   gfx_display_draw_text(ozone->fonts.footer.font, label->str,
         label->x + icon_size + icon_padding_small, footer_text_y,
         video_dims, ozone->theme->text_rgba, TEXT_ALIGN_LEFT,
         1.0f, false, 1.0f, false);
}

static void ozone_layout_footer(ozone_handle_t *ozone,
      unsigned video_width, float footer_margin, float icon_size,
      float icon_padding_small, float icon_spacer,
      bool input_menu_swap_ok_cancel_buttons, bool empty_browser)
{
   ozone_footer_label_t *labels[14];
   static const enum menu_action actions[] = {
      MENU_ACTION_RESUME, MENU_ACTION_SEARCH, MENU_ACTION_SEARCH,
      MENU_ACTION_SCAN, MENU_ACTION_SCAN, MENU_ACTION_SCAN, MENU_ACTION_SCAN,
      MENU_ACTION_RIGHT, MENU_ACTION_LEFT, MENU_ACTION_START, MENU_ACTION_INFO,
      MENU_ACTION_START, MENU_ACTION_START, MENU_ACTION_INFO
   };
   bool wanted[14];
   bool single_artwork = ozone->media.artwork
         && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS);
   bool game_options = (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         && (ozone->confirm_action == OZONE_CONFIRM_RUN
               || ozone->confirm_action == OZONE_CONFIRM_RESUME)
         && !ozone->home.active && ozone->depth == 1;
   float total = 0;
   bool combo_hidden = false;
   bool prioritize_manage = (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && ozone->footer_labels.manage.show;
   /* Right opens More from a focused cover row with a visible sidebar. */
   bool group_cover_actions = ozone->show_sidebar
         && ozone_focused_game_cover(ozone);
   bool show_ok = ozone->more_open
         || (ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         || (!empty_browser && (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               || !(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST)));
   unsigned primary_count = show_ok ? 2 : 1;
   ozone_footer_label_t *right = !show_ok || input_menu_swap_ok_cancel_buttons
         ? &ozone->footer_labels.back : &ozone->footer_labels.ok;
   ozone_footer_label_t *left = input_menu_swap_ok_cancel_buttons
         ? &ozone->footer_labels.ok : &ozone->footer_labels.back;
   float x;
   size_t i;
   size_t slot;

   ozone->footer_labels.compact_reset = false;
   /* Layout, rendering and pointer hits share the visible verb's width. */
   ozone->footer_labels.ok.str = ozone->footer_labels.confirm[ozone->confirm_action].str;
   ozone->footer_labels.ok.width = ozone->footer_labels.confirm[ozone->confirm_action].width;
   ozone->footer_labels.ok.action   = MENU_ACTION_OK;
   ozone->footer_labels.back.action = MENU_ACTION_CANCEL;
   labels[0]  = &ozone->footer_labels.resume;
   labels[1]  = &ozone->footer_labels.search;
   labels[2]  = &ozone->footer_labels.cycle_thumbnails;
   labels[3]  = &ozone->footer_labels.random_select;
   labels[4]  = &ozone->footer_labels.clear_setting;
   labels[5]  = &ozone->footer_labels.delete_state;
   labels[6]  = &ozone->footer_labels.scan;
   labels[7]  = &ozone->footer_labels.combo_right;
   labels[8]  = &ozone->footer_labels.combo_left;
   labels[9]  = &ozone->footer_labels.reset_to_default;
   labels[10] = &ozone->footer_labels.help;
   labels[11] = &ozone->footer_labels.fullscreen_thumbnails;
   labels[12] = &ozone->footer_labels.manage;
   labels[13] = &ozone->footer_labels.metadata_override;

   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      wanted[i] = labels[i]->show;
      if (wanted[i])
         total += labels[i]->width + icon_spacer;
   }

   ozone->footer_labels.text_offset = icon_size + icon_padding_small;
   /* Keep cached label widths intact; constrain only their visible text. */
   ozone->footer_labels.primary_width = show_ok && left->width > right->width
         ? left->width : right->width;
   x = (float)video_width - footer_margin - right->width
         - icon_size - icon_padding_small;
   if (show_ok)
      x -= left->width + icon_spacer;
   if (x - ozone->footer_labels.more.width - icon_spacer < footer_margin)
   {
      float available = (float)video_width - footer_margin * 2
            - icon_size - icon_padding_small - (primary_count - 1) * icon_spacer;
      float cap;
      if ((game_options || total > 0 || ozone->footer_labels.sort_by_title.show
               || ozone->footer_labels.restore_playlist_order.show)
            && !single_artwork
            && available >= ozone->footer_labels.more.width + icon_spacer)
         available -= ozone->footer_labels.more.width + icon_spacer;
      /* Give unused space from the shorter action to the longer one. */
      cap = available / primary_count;
      if (show_ok && MIN(left->width, right->width) < cap)
         cap = available - MIN(left->width, right->width);
      ozone->footer_labels.primary_width = cap > 0 ? (int)cap : 0;
   }
   right->x = (float)video_width - footer_margin
         - MIN(right->width, ozone->footer_labels.primary_width)
         - icon_size - icon_padding_small;
   x = right->x;
   if (show_ok)
   {
      left->x = x - MIN(left->width, ozone->footer_labels.primary_width) - icon_spacer;
      x = left->x;
   }
   /* The panel borrows these immutable strings; freeze its actions until closed. */
   if (!ozone->more_open)
   {
      ozone->more_count = 0;
      ozone->more_label_width = 0;
      ozone->more_ticker_selection = OZONE_ENTRY_NONE;
   }
   ozone->footer_labels.ok.show   = show_ok;
   ozone->footer_labels.back.show = true;
   /* Single artwork accepts OK and Back but no playlist commands.
    * Clear cached hit targets as well as the overflow actions. */
   if (single_artwork)
   {
      for (i = 0; i < ARRAY_SIZE(labels); i++)
         labels[i]->show = false;
      ozone->footer_labels.sort_by_title.show = false;
      ozone->footer_labels.restore_playlist_order.show = false;
      ozone->footer_labels.more.show = false;
      ozone->footer_labels.page_navigation.show = false;
      ozone->footer_labels.pad_find.x = x;
      ozone->footer_labels.pad_find.show = false;
      return;
   }
   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      labels[i]->action = (labels[i] == &ozone->footer_labels.fullscreen_thumbnails
            && *ozone->savestate_thumbnail_file_path) ? MENU_ACTION_SEARCH : actions[i];
   }
   /* Keep Start discoverable when a shorter Reset label lets every
    * requested action fit in the footer. */
   if (ozone->footer_labels.reset_to_default.show && !ozone->more_open
         && total > x - footer_margin && ozone->footer_labels.reset_short.width > 0)
   {
      int saved = ozone->footer_labels.reset_to_default.width
            - ozone->footer_labels.reset_short.width;
      if (total - saved <= x - footer_margin)
      {
         total -= saved;
         ozone->footer_labels.compact_reset = true;
      }
   }

   ozone->footer_labels.more.show = (game_options || total > x - footer_margin
         || ozone->footer_labels.sort_by_title.show
         || ozone->footer_labels.restore_playlist_order.show
         || (group_cover_actions && (ozone->footer_labels.random_select.show
               || ozone->footer_labels.fullscreen_thumbnails.show
               || ozone->footer_labels.metadata_override.show)))
         && x - ozone->footer_labels.more.width - icon_spacer >= footer_margin;
   if (ozone->footer_labels.more.show)
      x -= ozone->footer_labels.more.width + icon_spacer;
   ozone->footer_labels.more.x = x;
   for (slot = 0; slot < ARRAY_SIZE(labels); slot++)
   {
      ozone_footer_label_t *label;
      float next;
      /* Give Manage the first secondary slot on a collection. */
      i = slot;
      if (prioritize_manage && slot <= 12)
         i = slot ? slot - 1 : 12;
      label = labels[i];
      next = x - icon_spacer - ((label == &ozone->footer_labels.reset_to_default
            && ozone->footer_labels.compact_reset)
            ? ozone->footer_labels.reset_short.width : label->width);
      if (label == &ozone->footer_labels.combo_right)
         combo_hidden = wanted[i]
               && next - ozone->footer_labels.combo_left.width - icon_spacer
                     < footer_margin;
      label->show = wanted[i] && next >= footer_margin
            && !(group_cover_actions && ozone->footer_labels.more.show
                  && (label == &ozone->footer_labels.random_select
                     || label == &ozone->footer_labels.fullscreen_thumbnails
                     || label == &ozone->footer_labels.metadata_override))
            && !((label == &ozone->footer_labels.combo_right
                  || label == &ozone->footer_labels.combo_left) && combo_hidden);
      if (label->show)
         x = next;
      else if (wanted[i] && !ozone->more_open
            && ozone->more_count < ARRAY_SIZE(ozone->more_items))
      {
         size_t idx = ozone->more_count++;
         int label_width = label->str ? label->width
               : ozone->footer_labels.confirm[OZONE_CONFIRM_RESUME].width;
         ozone->more_items[idx].label = label->str ? label->str
               : ozone->footer_labels.confirm[OZONE_CONFIRM_RESUME].str;
         if (ozone->more_label_width < label_width)
            ozone->more_label_width = label_width;
         ozone->more_items[idx].action = (enum menu_action)label->action;
      }
      label->x = x;
   }
   if (!ozone->more_open && game_options)
   {
      const ozone_footer_label_t *options = &ozone->footer_labels.confirm[OZONE_CONFIRM_OPTIONS];
      size_t idx = ozone->more_count++;
      ozone->more_items[idx].label = options->str;
      ozone->more_items[idx].action = MENU_ACTION_SELECT;
      if (ozone->more_label_width < options->width)
         ozone->more_label_width = options->width;
   }
   if (!ozone->more_open && (ozone->footer_labels.sort_by_title.show
            || ozone->footer_labels.restore_playlist_order.show))
   {
      const ozone_footer_label_t *sort_label = ozone->footer_labels.sort_by_title.show
            ? &ozone->footer_labels.sort_by_title : &ozone->footer_labels.restore_playlist_order;
      size_t idx = ozone->more_count++;
      ozone->more_items[idx].label = sort_label->str;
      ozone->more_items[idx].action = MENU_ACTION_NOOP;
      if (ozone->more_label_width < sort_label->width)
         ozone->more_label_width = sort_label->width;
   }
   if (!ozone->more_open && !ozone->more_count)
      ozone->footer_labels.more.show = false;
   /* The core title must stop before every visible hint. */
   ozone->footer_labels.pad_find.x = x;
   ozone->footer_labels.pad_find.show = false;
}

static bool ozone_footer_pages_fit(ozone_handle_t *ozone,
      float margin, float size, float gap, float padding, bool quick_scroll)
{
   ozone_footer_label_t *label = &ozone->footer_labels.page_navigation;
   label->x = margin + 2 * (size + gap);
   return quick_scroll && ozone->depth > 1 && !ozone->more_open
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->flags2 & (OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
         && label->x + label->width < ozone->footer_labels.pad_find.x - padding * 2;
}

static void ozone_draw_footer_primary(ozone_handle_t *ozone,
      const ozone_footer_label_t *label, unsigned dims, float baseline)
{
   const char *str = label->str;
   int text_width = label->width;
   gfx_animation_ctx_ticker_smooth_t ticker;
   char text[NAME_MAX_LENGTH];
   unsigned offset = 0;
   if (!label->show || ozone->footer_labels.primary_width <= 0)
      return;
   /* Borrow cached text directly unless truncation is required. */
   if (text_width > ozone->footer_labels.primary_width)
   {
      ticker.font = ozone->fonts.footer.font;
      ticker.font_scale = 1.0f;
      ticker.glyph_width = ozone->fonts.footer.glyph_width;
      ticker.idx = 0;
      ticker.type_enum = TICKER_TYPE_BOUNCE;
      ticker.spacer = NULL;
      ticker.x_offset = &offset;
      ticker.dst_str_width = NULL;
      ticker.selected = false;
      ticker.field_width = ozone->footer_labels.primary_width;
      ticker.src_str = label->str;
      ticker.dst_str = text;
      ticker.dst_str_len = sizeof(text);
      gfx_animation_ticker_smooth(&ticker);
      str = text;
   }
   gfx_display_draw_text(ozone->fonts.footer.font, str,
         label->x + ozone->footer_labels.text_offset, baseline, dims,
         ozone->theme->text_rgba, TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
}

/* Keep one stable column as actions appear and disappear. Only unified
 * bindings can introduce a text legend in place of a square keycap. */
static bool ozone_footer_needs_key_text(void)
{
   static const enum menu_action actions[] = {
      MENU_ACTION_OK, MENU_ACTION_CANCEL, MENU_ACTION_LEFT, MENU_ACTION_RIGHT,
      MENU_ACTION_SEARCH, MENU_ACTION_SCAN, MENU_ACTION_START, MENU_ACTION_INFO
   };
   size_t i;
   for (i = 0; i < ARRAY_SIZE(actions); i++)
   {
      const char *key = menu_button_label(actions[i]);
      if (!string_is_empty(key) && !menu_key_symbol_id(key))
         return true;
   }
   return false;
}

static void ozone_footer_scan_action(ozone_handle_t *ozone,
      const struct menu_row_view *selected_entry)
{
   if (ozone_home_context_available(ozone))
   {
      ozone->footer_labels.scan = ozone->footer_labels.confirm[OZONE_CONFIRM_OPTIONS];
      ozone->footer_labels.scan.show = true;
      ozone->footer_labels.clear_setting.show = false;
      ozone->footer_labels.cycle_thumbnails.show = false;
   }
   else
   {
      ozone->footer_labels.scan = ozone->footer_labels.scan_default;
      ozone->footer_labels.scan.show = !ozone->footer_labels.cycle_thumbnails.show
            && !ozone->footer_labels.clear_setting.show
            && ozone_scan_available(selected_entry);
   }
}

static void ozone_draw_footer(
      ozone_handle_t *ozone,
      const uintptr_t *icons_tex,
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      void *userdata,
      unsigned video_dims,
      const video_frame_info_t *video_info,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_ctx_driver_t *dispctx      = p_disp->dispctx;
   bool menu_core_enable                  = ((video_info->menu.flags & VIDEO_MENU_FLAG_CORE_ENABLE) ? true : false);
   bool input_menu_swap_ok_cancel_buttons = video_info->input_menu_swap_ok_cancel_buttons;
   size_t selection                       = ozone->selection;
   menu_rows_t *list                      = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   size_t entries_end                     = list->size;
   bool empty_browser                     = !entries_end && list->browser_status;
   float *col                             = ozone->theme_dynamic.entries_icon;
   float scale_factor                     = ozone->last_scale_factor;
   float footer_margin                    = 40 * scale_factor;
   float footer_margin_min                = ozone->dimensions.sidebar_entry_icon_padding;
   float footer_text_y                    = (float)video_height
         - (ozone->dimensions.footer_height / 2.0f)
         + ozone->fonts.footer.line_centre_offset;
   float icon_size                        = 35 * scale_factor;
   float icon_padding                     = 8 * scale_factor;
   bool keyboard                          = menu_button_uses_keyboard(menu_st)
         && !menu_st->legend_pointer;
   float legend_width                     = keyboard
         && ozone->footer_labels.key_width > icon_size
         && config_get_ptr()->bools.menu_unified_controls
         && ozone_footer_needs_key_text()
         ? (float)ozone->footer_labels.key_width : icon_size;
   float key_gap                          = keyboard ? 0.6f * icon_padding : 0.0f;
   float icon_padding_small               = icon_padding / 5 + key_gap;
   float icon_spacer                      = legend_width + (2.0f * icon_padding) + key_gap;
   float icon_y                           = (float)video_height
         - (ozone->dimensions.footer_height / 2.0f)
         - (icon_size / 2.0f);
   unsigned separator_margin              = 30 * scale_factor;
   unsigned separator                     = video_info->menu.ozone_header_separator;
   const ozone_footer_label_t *random_label = &ozone->footer_labels.random_generic;
   struct menu_row_view *selected_entry = &ozone->draw_entry.entry;
   bool check_reset, is_setting, combo, more_right, focused_cover;

   footer_margin *= ozone->last_padding_factor;
   if (footer_margin < footer_margin_min)
      footer_margin = footer_margin_min;

   if (ozone->media.artwork && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
   {
      ozone_layout_footer(ozone, video_width, footer_margin, legend_width,
            icon_padding_small, icon_spacer, input_menu_swap_ok_cancel_buttons, empty_browser);
      more_right = false;
      goto draw_footer;
   }

   ozone->footer_labels.fullscreen_thumbnails.show =
         ozone_fullscreen_thumbnails_available(ozone, menu_st);
   focused_cover = ozone_focused_game_cover(ozone);
   {
      bool details = focused_cover && !ozone->hide_thumbnail_bar;
      const ozone_footer_label_t *label = &ozone->footer_labels.toggle_metadata;
      if (details)
         label = ozone->cover_details_open ? &ozone->footer_labels.hide_details
               : &ozone->footer_labels.show_details;
      ozone->footer_labels.metadata_override.str = label->str;
      ozone->footer_labels.metadata_override.width = label->width;
      ozone->footer_labels.metadata_override.show = details
            || (ozone->footer_labels.fullscreen_thumbnails.show
                  && ozone_metadata_override_available(ozone,
                        video_info->menu.left_thumbnails));
   }

   if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
   {
      size_t tab_selection = (ozone->flags & OZONE_FLAG_CURSOR_MODE)
            ? ozone_get_onscreen_category_selection(ozone)
            : ozone->categories_selection_ptr;
      /* Sidebar random selection excludes the current playlist tab. */
      ozone->footer_labels.random_select.show = ozone->show_playlist_tabs
            && ozone->horizontal_list.size
                  > ((tab_selection > ozone->system_tab_end) ? 1u : 0u);
      /* Saved Explore views share the sidebar but have no playlist map entry. */
      if (ozone->playlist_node_index.count == ozone->horizontal_list.size)
         random_label = &ozone->footer_labels.random_playlist;
   }
   else
   {
      ozone->footer_labels.random_select.show = entries_end > 1
         && (  (ozone->flags  & OZONE_FLAG_IS_PLAYLIST)
            || (ozone->flags  & OZONE_FLAG_IS_EXPLORE_LIST)
            || (ozone->flags2 & OZONE_FLAG2_IS_PLAYLISTS_TAB));
      if (focused_cover)
         random_label = &ozone->footer_labels.random_game;
   }
   ozone->footer_labels.random_select.str = random_label->str;
   ozone->footer_labels.random_select.width = random_label->width;
   ozone->footer_labels.sort_by_title.show = ozone_can_sort_playlist_view(ozone,
         MENU_LIST_GET_SELECTION(menu_st->entries.list, 0));
   ozone->footer_labels.restore_playlist_order.show = ozone->footer_labels.sort_by_title.show
         && menu_displaylist_playlist_view_title_order();
   if (ozone->footer_labels.restore_playlist_order.show)
      ozone->footer_labels.sort_by_title.show = false;

   ozone->footer_labels.cycle_thumbnails.show      =
            ozone->footer_labels.fullscreen_thumbnails.show
         && ((ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS) || (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
         && !(ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         && !*ozone->savestate_thumbnail_file_path;

   /* The row drawer reuses this scratch after the footer. Resolve
    * Clear, Scan, Reset and Help together for the current frame. */
   check_reset = !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !ozone->footer_labels.fullscreen_thumbnails.show;
   MENU_ENTRY_INITIALIZE((*selected_entry));
   selected_entry->value_buffer = ozone->draw_entry.fields.value;
   if (check_reset && !ozone_browser_value_is_readonly(list, selection))
      selected_entry->flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   if (!ozone->footer_labels.metadata_override.show
         && !(video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS))
      selected_entry->sublabel_buffer = ozone->draw_entry.sublabel;
   if (!ozone->footer_labels.cycle_thumbnails.show || check_reset
         || !ozone->footer_labels.metadata_override.show)
      menu_entry_get(selected_entry, 0, selection, list, true);
   is_setting = !(ozone->home.panes.width && ozone->home.panes.focus)
         && (selected_entry->flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
         && ozone_entry_is_settings(selected_entry);

   ozone->footer_labels.clear_setting.show         =
            !ozone->footer_labels.cycle_thumbnails.show
         && ozone_clear_available(selected_entry);

   ozone->footer_labels.delete_state.show =
            *ozone->savestate_thumbnail_file_path;

   ozone_footer_scan_action(ozone, selected_entry);

   ozone->footer_labels.reset_to_default.show      = is_setting;

   combo = !ozone->footer_labels.fullscreen_thumbnails.show
         && ozone_combo_row_selected(selection);
   ozone->footer_labels.combo_right.show = combo;
   ozone->footer_labels.combo_left.show  = combo;

   ozone->footer_labels.help.show                  =
            !ozone->footer_labels.metadata_override.show
         && ozone_help_available(ozone, selected_entry);

   ozone->footer_labels.manage = ozone_home_start_available(ozone)
         ? ozone->footer_labels.home : ozone->footer_labels.manage_default;
   ozone->footer_labels.manage.show = ozone_home_start_available(ozone)
         || ozone_manage_available(ozone, selection,
               ((video_info->menu.flags & VIDEO_MENU_FLAG_KIOSK_MODE_ENABLE) ? true : false));

   ozone->footer_labels.search.show                =
            !ozone_views_open(ozone) && !ozone->dropdown.depth
         && !((video_info->menu.disable_search_button) ? true : false)
         && !((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
         && !menu_is_running_quick_menu())
         &&  !*ozone->savestate_thumbnail_file_path
         &&  !(ozone->flags2 & OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS)
         &&  !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS);

   ozone->footer_labels.resume.show                =
            !retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL)
         && (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING);

   ozone_layout_footer(ozone, video_width, footer_margin, legend_width,
         icon_padding_small, icon_spacer, input_menu_swap_ok_cancel_buttons, empty_browser);

   /* > Press to find: the one test a frame it costs */
   if (menu_st->pad_find_hint)
      ozone_draw_footer_pad_find(ozone, icons_tex, p_disp, userdata,
            video_dims, mymat, col, icon_size, icon_y, icon_spacer,
            icon_padding_small, footer_text_y, footer_margin);

   /* A combination consumes both directions even when its controls
    * overflow. Measure after Press to Find has taken its space. */
   ozone->footer_labels.page_navigation.show = !menu_core_enable
         && !empty_browser && !combo
         && ozone_footer_pages_fit(ozone, footer_margin, legend_width,
               icon_padding_small, icon_padding, config_get_ptr()->bools.menu_scroll_quick)
         && !(check_reset ? is_setting : ozone_is_current_entry_settings(selection));
   more_right = ozone->footer_labels.more.show && ozone->depth == 1
         && !ozone->more_open && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         && (ozone->show_sidebar || (entries_end && selection == entries_end - 1
               && !(check_reset ? is_setting : ozone_is_current_entry_settings(selection))));

draw_footer:
   /* Separator */
   if (separator)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            ((separator == OZONE_HEADER_SEPARATOR_NORMAL) ? separator_margin : 0),
            video_height - ozone->dimensions.footer_height,
            VIDEO_SCALE_PACK(video_width
                  - ((separator == OZONE_HEADER_SEPARATOR_NORMAL)
                     ? (separator_margin * 2) : 0),
                  ozone->dimensions.spacer_1px),
            video_dims,
            ozone->theme->header_footer_separator,
            NULL);

   /* Buttons */

   /* Draw icons */
   if (dispctx)
   {
      gfx_display_blend_begin(dispctx, userdata);

      gfx_display_set_alpha(col, 0.5f);

      if (dispctx->draw)
      {
         menu_button_batch_t batch;
         batch.count = batch.vertices = 0;
         /* > Resume */
         if (ozone->footer_labels.resume.show)
            ozone_draw_icon(
               p_disp,
               userdata,
               video_dims,
               icon_size,
               icon_size,
               icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_RESUME],
               ozone->footer_labels.resume.x + (legend_width - icon_size) * 0.5f,
               icon_y,
               0.0f,
               1.0f,
               col,
               mymat);

         /* Use the same actions as the overflow list. */
#define OZONE_FOOTER_CONTROL(control, at) do { \
   unsigned icon; \
   if (legend_width > icon_size) \
   { \
      const char *key = menu_button_label(control); \
      float cell = menu_key_symbol_id(key) ? icon_size : legend_width; \
      menu_button_draw(&batch, p_disp, userdata, ozone->fonts.footer.font, key, \
            icon_y, (at) + (legend_width - cell) * 0.5f, footer_text_y, \
            cell, video_dims, ozone->theme->text_rgba); \
      break; \
   } \
   icon = ozone_button_icon(ozone, &batch, p_disp, userdata, icon_y, \
         (control), video_dims, icon_size, (at), footer_text_y); \
   if (icon != OZONE_ENTRIES_ICONS_TEXTURE_LAST) \
      ozone_draw_icon(p_disp, userdata, video_dims, icon_size, icon_size, \
            icons_tex[icon], (at), icon_y, 0.0f, 1.0f, col, mymat); \
} while (0)
#define OZONE_FOOTER_BUTTON(field) do { \
   const ozone_footer_label_t *item = &ozone->footer_labels.field; \
   if (item->show) \
      OZONE_FOOTER_CONTROL((enum menu_action)item->action, item->x); \
} while (0)
         OZONE_FOOTER_BUTTON(ok);
         OZONE_FOOTER_BUTTON(back);
         OZONE_FOOTER_BUTTON(search);
         OZONE_FOOTER_BUTTON(cycle_thumbnails);
         OZONE_FOOTER_BUTTON(random_select);
         OZONE_FOOTER_BUTTON(fullscreen_thumbnails);
         OZONE_FOOTER_BUTTON(metadata_override);

         OZONE_FOOTER_BUTTON(combo_right);
         OZONE_FOOTER_BUTTON(combo_left);
         OZONE_FOOTER_BUTTON(reset_to_default);
         OZONE_FOOTER_BUTTON(help);
         OZONE_FOOTER_BUTTON(clear_setting);
         OZONE_FOOTER_BUTTON(delete_state);
         OZONE_FOOTER_BUTTON(scan);
         OZONE_FOOTER_BUTTON(manage);
#undef OZONE_FOOTER_BUTTON
         if (ozone->footer_labels.page_navigation.show)
         {
            OZONE_FOOTER_CONTROL(MENU_ACTION_LEFT, footer_margin);
            OZONE_FOOTER_CONTROL(MENU_ACTION_RIGHT,
                  footer_margin + legend_width + icon_padding_small);
         }
         if (more_right)
            OZONE_FOOTER_CONTROL(MENU_ACTION_RIGHT, ozone->footer_labels.more.x);
#undef OZONE_FOOTER_CONTROL
         menu_button_batch_flush(&batch, p_disp, userdata, video_dims);
      }

      gfx_display_blend_end(dispctx, userdata);
   }

   /* Draw labels */

   /* > Resume */
   if (ozone->footer_labels.resume.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.resume.str,
            ozone->footer_labels.resume.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Ok */
   ozone_draw_footer_primary(ozone, &ozone->footer_labels.ok, video_dims, footer_text_y);

   /* > Back */
   ozone_draw_footer_primary(ozone, &ozone->footer_labels.back, video_dims, footer_text_y);

   /* > Search */
   if (ozone->footer_labels.search.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.search.str,
            ozone->footer_labels.search.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Thumbnail cycle */
   if (ozone->footer_labels.cycle_thumbnails.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.cycle_thumbnails.str,
            ozone->footer_labels.cycle_thumbnails.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Random select */
   if (ozone->footer_labels.random_select.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.random_select.str,
            ozone->footer_labels.random_select.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Fullscreen thumbnails */
   if (ozone->footer_labels.fullscreen_thumbnails.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.fullscreen_thumbnails.str,
            ozone->footer_labels.fullscreen_thumbnails.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Metadata toggle */
   if (ozone->footer_labels.metadata_override.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.metadata_override.str,
            ozone->footer_labels.metadata_override.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > A combination's row: Right and Left */
   if (ozone->footer_labels.combo_right.show)
   {
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.combo_right.str,
            ozone->footer_labels.combo_right.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.combo_left.str,
            ozone->footer_labels.combo_left.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);
   }

   /* > Reset to default */
   if (ozone->footer_labels.reset_to_default.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.compact_reset ? ozone->footer_labels.reset_short.str
                  : ozone->footer_labels.reset_to_default.str,
            ozone->footer_labels.reset_to_default.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Help */
   if (ozone->footer_labels.help.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.help.str,
            ozone->footer_labels.help.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Clear settings */
   if (ozone->footer_labels.clear_setting.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.clear_setting.str,
            ozone->footer_labels.clear_setting.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Delete */
   if (ozone->footer_labels.delete_state.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.delete_state.str,
            ozone->footer_labels.delete_state.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Scan entry */
   if (ozone->footer_labels.scan.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.scan.str,
            ozone->footer_labels.scan.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   /* > Manage */
   if (ozone->footer_labels.manage.show)
      gfx_display_draw_text(
            ozone->fonts.footer.font,
            ozone->footer_labels.manage.str,
            ozone->footer_labels.manage.x + ozone->footer_labels.text_offset,
            footer_text_y,
            video_dims,
            ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT,
            1.0f,
            false,
            1.0f,
            false);

   if (ozone->footer_labels.page_navigation.show)
      gfx_display_draw_text(ozone->fonts.footer.font,
            ozone->footer_labels.page_navigation.str, ozone->footer_labels.page_navigation.x,
            footer_text_y, video_dims, ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);

   if (ozone->footer_labels.more.show)
   {
      gfx_display_draw_text(ozone->fonts.footer.font,
            ozone->footer_labels.more.str,
            ozone->footer_labels.more.x + ozone->footer_labels.text_offset,
            footer_text_y, video_dims, ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);

      if (!more_right)
         gfx_display_draw_text(ozone->fonts.footer.font, "...",
               ozone->footer_labels.more.x + legend_width / 2,
               footer_text_y, video_dims, ozone->theme->text_rgba,
               TEXT_ALIGN_CENTER, 1.0f, false, 1.0f, false);
   }

   /* Core title or Switch icon */
   if (menu_core_enable && !ozone->footer_labels.page_navigation.show)
   {
      gfx_animation_ctx_ticker_t ticker;
      gfx_animation_ctx_ticker_smooth_t ticker_smooth;
      char core_title[NAME_MAX_LENGTH];
      char core_title_buf[NAME_MAX_LENGTH];
      const char *title;
      size_t title_len = 0;
      int usable_width;
      unsigned ticker_x_offset                        = 0;
      bool clip_core_title                            = false;
      bool use_smooth_ticker                          =
            ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
      enum gfx_animation_ticker_type menu_ticker_type =
            (enum gfx_animation_ticker_type)video_info->menu.ticker_type;

      core_title[0]     = '\0';
      core_title_buf[0] = '\0';

      /* Determine available width for core
       * title string */
      usable_width = ozone->footer_labels.pad_find.x;
      usable_width -= footer_margin + (icon_padding * 2);

      /* A one- or two-character ticker is only a distracting fragment. */
      if (ozone->fonts.footer.glyph_width > 0
            && usable_width >= (int)ozone->fonts.footer.glyph_width * 8)
      {
         /* Get core title */
         menu_entries_get_core_title(core_title, sizeof(core_title));

         /* Configure and run ticker */
         if (use_smooth_ticker)
         {
            ticker_smooth.idx           = p_anim->ticker_pixel_idx;
            ticker_smooth.font_scale    = 1.0f;
            ticker_smooth.type_enum     = menu_ticker_type;
            ticker_smooth.spacer        = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;
            ticker_smooth.x_offset      = &ticker_x_offset;
            ticker_smooth.dst_str_width = NULL;

            ticker_smooth.font          = ozone->fonts.footer.font;
            ticker_smooth.selected      = true;
            ticker_smooth.field_width   = usable_width;
            ticker_smooth.src_str       = core_title;
            ticker_smooth.dst_str       = core_title_buf;
            ticker_smooth.dst_str_len   = sizeof(core_title_buf);

            gfx_animation_ticker_smooth_view(&ticker_smooth, &title);
         }
         else
         {
            ticker.idx                  = p_anim->ticker_idx;
            ticker.type_enum            = menu_ticker_type;
            ticker.spacer               = (ozone->font_unicode) ? OZONE_TICKER_SPACER : NULL;

            ticker.s                    = core_title_buf;
            ticker.s_len                = sizeof(core_title_buf);
            ticker.len                  = usable_width / ozone->fonts.footer.glyph_width;
            ticker.str                  = core_title;
            ticker.selected             = true;

            gfx_animation_ticker_view(&ticker, &title);
         }

         if (!use_smooth_ticker && dispctx
               && dispctx->scissor_begin && dispctx->scissor_end)
         {
            title_len = strlen(title);
            clip_core_title = font_driver_get_message_width(ozone->fonts.footer.font,
                  title, title_len, 1.0f) > usable_width;
         }
         if (clip_core_title)
         {
            /* Other footer hints share this font and remain outside the clip. */
            font_flush(video_dims, &ozone->fonts.footer);
            gfx_display_scissor_begin(p_disp, userdata, video_dims, footer_margin,
                  VIDEO_SCALE_H(video_dims) - ozone->dimensions.footer_height,
                  VIDEO_SCALE_PACK(usable_width, ozone->dimensions.footer_height));
         }

         /* Draw text */
         gfx_display_draw_text_len(
               ozone->fonts.footer.font,
               title, title_len,
               ticker_x_offset + footer_margin,
               footer_text_y,
               video_dims,
               ozone->theme->text_rgba,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               false);
         if (clip_core_title)
         {
            font_flush(video_dims, &ozone->fonts.footer);
            dispctx->scissor_end(userdata, video_dims);
         }
      }
   }
#ifdef HAVE_LIBNX
   else if (!ozone->footer_labels.page_navigation.show)
   {
      uintptr_t custom = ozone->theme->name
            ? GFX_SURFACE_HANDLE(ozone->theme->textures[OZONE_THEME_TEXTURE_SWITCH]) : 0;
      if (dispctx)
      {
         gfx_display_blend_begin(dispctx, userdata);
         if (dispctx->draw)
            ozone_draw_icon(
                  p_disp,
                  userdata,
                  video_dims,
                  69 * scale_factor,
                  30 * scale_factor,
                  custom ? custom : GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_SWITCH]),
                  footer_margin,
                  video_height - ozone->dimensions.footer_height / 2 - 15 * scale_factor,
                  0.0f,
                  1.0f,
                  custom ? ozone->pure_white : ozone->theme->entries_icon,
                  mymat);
         gfx_display_blend_end(dispctx, userdata);
      }
   }
#endif
}

static void ozone_selection_changed(ozone_handle_t *ozone, bool allow_animation)
{
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t new_selection       = menu_st->selection_ptr;
   /* selection_ptr can exceed the list size: a selection remembered
    * per tab is restored after the playlist shrank (cf. #18797). */
   ozone_node_t *node         = (new_selection < selection_buf->size)
      ? (ozone_node_t*)selection_buf->list[new_selection].userdata
      : NULL;
   bool menu_show_sublabels   = settings->bools.menu_show_sublabels;
   bool menu_current_sel_only = settings->bools.menu_show_sublabels_current_selection_only;

   if (!node || ozone->dropdown.depth)
      return;

   if (ozone->selection != new_selection)
   {
      uintptr_t tag                = (uintptr_t)selection_buf;

      ozone->shader_thumb.type     = 0;
      ozone->selection_old         = ozone->selection;
      ozone->selection             = new_selection;

      /* If only the sublabel for the currently selected entry is shown,
       * recalculate geometry values to keep correct spacing and animation. */
      if (menu_show_sublabels && menu_current_sel_only)
         ozone->flags             |= OZONE_FLAG_NEED_COMPUTE;

      if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         ozone->flags             |=  OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;
      else
         ozone->flags             &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR_OLD;

      gfx_animation_kill_by_tag(&tag);
      ozone_update_scroll(ozone, allow_animation, node);

      /* Update thumbnail */
      if (!menu_media_controls_settings_active(&ozone->media)
            && (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
               || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
      {
         bool update_thumbnails = false;

         /* Playlist updates */
         if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         {
            ozone_set_thumbnail_content(ozone, "");
            update_thumbnails = true;
            ozone->flags &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
         }
         /* Database + Explore list updates */
         else if (  ((ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST) && (ozone->depth == 4))
               ||    (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST))
         {
            ozone_set_thumbnail_content(ozone, "");
            update_thumbnails = true;
            ozone->flags &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
         }
         /* Filebrowser image updates */
         else if (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         {
            ozone_set_thumbnail_content(ozone, "imageviewer");
            if (!(ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR))
               ozone_unload_thumbnail_textures(ozone);
            update_thumbnails = true;
         }

         if (update_thumbnails)
            ozone_update_thumbnail_image(ozone);
      }
      else if (ozone_uses_cover_details(ozone) && ozone->cover_details_open)
         ozone_update_content_metadata(ozone, settings->bools.content_runtime_log,
               settings->bools.content_runtime_log_aggregate,
               settings->bools.ozone_scroll_content_metadata,
               settings->bools.playlist_show_entry_idx);

      ozone_update_savestate_thumbnail_path(ozone, (unsigned)ozone->selection);
      ozone_update_savestate_thumbnail_image(ozone);
   }
}

static void ozone_navigation_clear(void *data, bool pending_push)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;
   if (!pending_push)
      ozone_selection_changed(ozone, true);
}

static void ozone_navigation_pointer_changed(void *data)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;
   ozone_selection_changed(ozone, true);
}

static void ozone_navigation_set(void *data, bool scroll)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;
   if (ozone->dropdown.depth)
      return;
   if ((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_media_selected_is_image(menu_state_get_ptr()))
      gfx_thumbnail_take_still(&ozone->thumbnails.previous_picture,
            ozone->thumbnails.left.status == GFX_THUMBNAIL_STATUS_AVAILABLE
               ? &ozone->thumbnails.left : &ozone->thumbnails.right);
   ozone_selection_changed(ozone, true);
   if ((ozone->flags & (OZONE_FLAG_IS_FILE_LIST | OZONE_FLAG_IS_PLAYLIST))
         && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && ((ozone->flags & OZONE_FLAG_IS_FILE_LIST)
            || menu_media_selected_in_history(menu_state_get_ptr()))
         && menu_media_open_selected_file(menu_state_get_ptr(),
               &ozone->thumbnails.left, &ozone->thumbnails.right,
               ozone->fullscreen_thumbnail_label,
               sizeof(ozone->fullscreen_thumbnail_label)))
      ozone->thumbnails.pending = OZONE_PENDING_THUMBNAIL_NONE;
}

static void ozone_navigation_alphabet(void *data, size_t *unused)
{
   ozone_handle_t *ozone = (ozone_handle_t*)data;
   ozone_selection_changed(ozone, true);
}

/* Batch adjacent scanlines of equal width into a single strip. */
static void ozone_dropdown_panel(gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, int width, int height, int gap, float *color)
{
   int radius = MIN(2 * gap, MIN(width, height) / 2);
   int i = 0;
   while (i < radius)
   {
      int start = i;
      float dy = radius - i - 0.5f;
      int inset = radius - (int)(sqrtf(radius * radius - dy * dy) + 0.5f);
      unsigned strip;
      if (!inset)
         break;
      do
      {
         i++;
         dy -= 1.0f;
      } while (i < radius && radius - (int)(sqrtf(radius * radius - dy * dy) + 0.5f) == inset);
      strip = VIDEO_SCALE_PACK(width - 2 * inset, i - start);
      gfx_display_draw_quad(disp, userdata, dims, x + inset, y + start,
            strip, dims, color, NULL);
      gfx_display_draw_quad(disp, userdata, dims, x + inset, y + height - i,
            strip, dims, color, NULL);
   }
   gfx_display_draw_quad(disp, userdata, dims, x, y + i,
         VIDEO_SCALE_PACK(width, height - 2 * i), dims, color, NULL);
}

static void ozone_draw_dropdown(ozone_handle_t *ozone, gfx_display_t *disp,
      gfx_animation_t *anim, const video_frame_info_t *video_info,
      void *userdata, math_matrix_4x4 *mymat)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *list = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   ozone_dropdown_t *d = &ozone->dropdown;
   unsigned dims = video_info->dims;
   int gap = MAX(1, ozone->dimensions.spacer_5px);
   int pad = d->row / 3;
   int height = (int)d->visible * d->row;
   size_t i;
   float shadow[16] = {0};
   gfx_animation_ctx_ticker_smooth_t ticker = {0};
   unsigned offset = 0;
   rarch_setting_t *setting = NULL;
   retro_time_t elapsed = menu_driver_get_current_time() - d->opened;
   bool reveal = !ozone->reduce_motion && elapsed >= 0 && elapsed < 120000
         && disp->dispctx && disp->dispctx->scissor_begin && disp->dispctx->scissor_end;
   if (height <= 2 * gap || !list->size || d->width <= gap * 4)
      return;

   /* Reveal around the active row without moving the hit targets. */
   if (reveal)
   {
      float t = 1.0f - (float)elapsed / 120000.0f;
      int trim = (int)(height * 0.24f * t * t);
      int above = trim * MAX(0, MIN(height, d->anchor - d->y)) / height;
      gfx_display_scissor_begin(disp, userdata, dims, 0, d->y - gap * 2 + above,
            VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims), height + 5 * gap - trim));
   }
   gfx_display_set_alpha(shadow, 0.10f);
   ozone_dropdown_panel(disp, userdata, dims, d->x - gap, d->y - gap,
         d->width + 2 * gap, height + 4 * gap, gap, shadow);
   gfx_display_set_alpha(shadow, 0.16f);
   ozone_dropdown_panel(disp, userdata, dims, d->x - gap / 2, d->y - gap,
         d->width + 2 * (gap / 2), height + 3 * gap, gap, shadow);
   ozone_dropdown_panel(disp, userdata, dims, d->x, d->y - gap,
         d->width, height + 2 * gap, gap, ozone->theme->message_background);
   if (st->selection_ptr >= d->first && st->selection_ptr - d->first < d->visible)
      ozone_draw_cursor(ozone, disp, userdata, dims, d->x + gap,
            d->width - 3 * gap, d->row,
            d->y + (int)(st->selection_ptr - d->first) * d->row, 1.0f, mymat);

   ticker.font = ozone->fonts.entries_label.font;
   ticker.font_scale = 1.0f;
   ticker.glyph_width = ozone->fonts.entries_label.glyph_width;
   ticker.idx = anim->ticker_pixel_idx;
   ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   ticker.dst_str = ozone->draw_entry.rich_label;
   ticker.dst_str_len = sizeof(ozone->draw_entry.rich_label);
   ticker.x_offset = &offset;
   for (i = d->first; i < list->size && i - d->first < d->visible; i++)
   {
      struct menu_row_view entry;
      char path[NAME_MAX_LENGTH];
      const char *text;
      int mid = d->y + (int)(i - d->first) * d->row + d->row / 2;
      int left = d->x + pad;
      int preview = d->row;
      bool checked;
      MENU_ENTRY_INITIALIZE(entry);
      entry.path_buffer = path;
      entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED;
      ticker.src_str = menu_entry_get_draw(&entry, i, list);
      checked = (entry.flags & MENU_ENTRY_FLAG_CHECKED) != 0;
      if (checked)
         ozone_draw_checkmark(ozone, disp, userdata, dims,
               d->x + d->width - pad - 2 * gap, mid + gap, mymat);
      if (entry.dropdown_id != MSG_UNKNOWN && (preview >= 32
               || entry.dropdown_id == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
               || entry.dropdown_id == MENU_ENUM_LABEL_OZONE_HEADER_ICON))
      {
         ozone_draw_choice_preview(ozone, disp, userdata, dims, &entry,
               left, mid, preview, 1.0f, mymat, &setting);
         left += preview + gap;
      }
      offset = 0;
      ticker.field_width = MAX(1, d->x + d->width - d->row - left);
      ticker.selected = i == st->selection_ptr;
      gfx_animation_ticker_smooth_view(&ticker, &text);
      gfx_display_draw_text(ozone->fonts.entries_label.font, text,
            left + offset, mid + ozone->fonts.entries_label.line_centre_offset,
            dims, checked ? ozone->theme->text_selected_rgba : ozone->theme->text_rgba,
            TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
   }
   font_flush(dims, &ozone->fonts.entries_label);
   if (d->visible < list->size)
   {
      int thumb = ozone_dropdown_thumb(d, list->size, gap);
      int y = d->y + (height - thumb) * d->first / (list->size - d->visible);
      gfx_display_draw_quad(disp, userdata, dims, d->x + d->width - gap, y,
            VIDEO_SCALE_PACK(gap, thumb), dims, ozone->theme->text, NULL);
   }
   if (reveal)
      disp->dispctx->scissor_end(userdata, dims);
}

#ifdef HAVE_OVERLAY
static void ozone_draw_layout_detail(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_net_grid_t grid = ozone_net_layout(ozone, dims);
   size_t index = ozone->more_target_selection;
   const struct menu_row *row;
   const menu_file_list_cbs_t *cbs;
   const ozone_pad_preview_t *preview;
   unsigned group;
   char name[NAME_MAX_LENGTH];
   int x = ozone->detail_x, y = ozone->detail_y;
   int w = ozone->detail_width, h = ozone->detail_height;
   int line = MAX(1, (int)ozone->fonts.entries_label.line_height);
   float tint[16];
   if (index >= ozone->more_target_list->size || index - grid.first >= ARRAY_SIZE(ozone->pad_previews))
      return;
   row = &ozone->more_target_list->list[index];
   cbs = (const menu_file_list_cbs_t*)row->actiondata;
   preview = &ozone->pad_previews[index - grid.first];
   group = row->entry_idx < ARRAY_SIZE(overlay_builtin_pads)
         ? ozone_pad_group(&overlay_builtin_pads[row->entry_idx]) : OZ_PAD_MINE;
   strlcpy(name, group == OZ_PAD_MINE ? path_basename_nocompression(row->path)
         : row->path, sizeof(name));
   if (group == OZ_PAD_MINE)
      path_remove_extension(name);
   ozone_home_tint(tint, group == OZ_PAD_MINE ? 0x32C99D : 0x41B6FF);
   gfx_display_blend_begin(disp->dispctx, userdata);
   gfx_display_set_alpha(tint, 0.12f);
   ozone_grid_panel(ozone, disp, userdata, dims, matrix, x, y, w, h, tint);
   gfx_display_set_alpha(tint, 1.0f);
   if (preview->count && preview->key == row->entry_idx + 1 + (group == OZ_PAD_MINE ? index : 0))
      ozone_pad_preview_draw(ozone, preview, disp, userdata, dims, matrix,
            x + w / 2, y + h / 2, w, MAX(1, h - 5 * line), tint);
   gfx_display_blend_end(disp->dispctx, userdata);
   ozone_home_text(ozone, dims, name, x + w / 2, y + line * 3 / 2, w * 9 / 10,
         ozone->theme->text_rgba, true);
   if (ozone->detail_scopes)
   {
      static const enum msg_hash_enums labels[] = {
         MSG_OZONE_LAYOUT_GAME, MSG_OZONE_LAYOUT_CORE, MSG_OZONE_LAYOUT_SYSTEM
      };
      unsigned i;
      char scopes[256] = {0};
      for (i = 0; i < ARRAY_SIZE(labels); i++)
         if (ozone->detail_scopes & (1u << i))
         {
            if (*scopes)
               strlcat(scopes, "  /  ", sizeof(scopes));
            strlcat(scopes, msg_hash_to_str(labels[i]), sizeof(scopes));
         }
      ozone_home_text(ozone, dims, scopes, x + w / 2, y + h - line * 3 / 2,
            w * 9 / 10, ozone->theme->text_selected_rgba, false);
   }
   else
      ozone_home_text(ozone, dims, msg_hash_to_str(cbs && cbs->checked
               ? MSG_OZONE_PICK_ACTIVE : ozone_pad_groups[group]),
            x + w / 2, y + h - line * 3 / 2, w * 9 / 10, ozone->theme->text_selected_rgba, false);
   font_flush(dims, &ozone->fonts.footer);
}
#endif

static void ozone_draw_more(ozone_handle_t *ozone, const uintptr_t *icons_tex,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim, const video_frame_info_t *video_info,
      void *userdata, unsigned dims, math_matrix_4x4 *mymat)
{
   size_t i;
   int padding = ozone->dimensions.entry_icon_padding;
   int x, y;
   int close_size;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   gfx_animation_ctx_ticker_smooth_t ticker;
   gfx_animation_ctx_ticker_t plain;
   const char *text;
   bool smooth = (video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH)
         || !ozone->fonts.footer.glyph_width;
   char range[32];
   int range_width = 0;
   int action_inset = 0;
   bool clip_rows = dispctx && dispctx->scissor_begin && dispctx->scissor_end;
   unsigned offset = 0;
   if (!ozone_more_geometry(ozone, dims))
   {
      ozone->more_open = false;
      return;
   }
   x = ozone->more_x;
   y = ozone->more_y;
#ifdef HAVE_OVERLAY
   if (ozone->detail_width)
      ozone_draw_layout_detail(ozone, p_disp, userdata, dims, mymat);
   else
#endif
      ozone_draw_backdrop(userdata, video_info->disp_userdata, dims, 1.0f);
   gfx_display_draw_quad(p_disp, userdata, dims, x, y,
         VIDEO_SCALE_PACK(ozone->more_width, ozone->more_height), dims,
         ozone->theme->message_background, NULL);
   close_size = ozone->more_header_height - padding * 2;
   if (ozone->pointer.type == MENU_POINTER_MOUSE
         && ozone_more_close_hit(ozone, VIDEO_POS_X(ozone->pointer.pos),
               VIDEO_POS_Y(ozone->pointer.pos)))
      gfx_display_draw_quad(p_disp, userdata, dims,
            x + ozone->more_width - ozone->more_header_height, y,
            VIDEO_SCALE_PACK(ozone->more_header_height, ozone->more_header_height),
            dims, ozone->theme->selection, NULL);
   if (icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE] && dispctx && dispctx->draw)
   {
      gfx_display_blend_begin(dispctx, userdata);
      ozone_draw_icon(p_disp, userdata, dims, close_size, close_size,
            icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_CLOSE],
            x + ozone->more_width - ozone->more_header_height + padding,
            y + padding, 0.0f, 1.0f, ozone->theme->text, mymat);
      gfx_display_blend_end(dispctx, userdata);
   }
   else
      gfx_display_draw_text(ozone->fonts.entries_label.font, "x",
            x + ozone->more_width - ozone->more_header_height / 2,
            y + ozone->more_header_height / 2
                  + ozone->fonts.entries_label.line_centre_offset,
            dims, ozone->theme->text_rgba, TEXT_ALIGN_CENTER,
            1.0f, false, 1.0f, false);
   /* The range makes actions beyond the visible rows discoverable. */
   if (ozone->more_rows < ozone->more_count)
   {
      size_t range_len;
      if (ozone->more_rows == 1)
         snprintf(range, sizeof(range), "%u / %u",
               (unsigned)ozone->more_first + 1, (unsigned)ozone->more_count);
      else
         snprintf(range, sizeof(range), "%u-%u / %u",
               (unsigned)ozone->more_first + 1,
               (unsigned)(ozone->more_first + ozone->more_rows),
               (unsigned)ozone->more_count);
      range_len = strlen(range);
      range_width = font_driver_get_message_width(
            ozone->fonts.entries_label.font, range, range_len, 1.0f);
      if (range_width <= 0)
         range_width = range_len * ozone->fonts.entries_label.glyph_width;
      if (range_width + padding * 3 + ozone->more_header_height >= ozone->more_width)
         range_width = 0;
      else
         gfx_display_draw_text_len(ozone->fonts.entries_label.font, range, range_len,
               x + ozone->more_width - ozone->more_header_height - padding,
               y + ozone->more_header_height / 2
                     + ozone->fonts.entries_label.line_centre_offset,
               dims, ozone->theme->text_rgba, TEXT_ALIGN_RIGHT,
               1.0f, false, 1.0f, false);
   }
   ticker.font = ozone->fonts.entries_label.font;
   ticker.font_scale = 1.0f;
   ticker.glyph_width = ozone->fonts.entries_label.glyph_width;
   ticker.idx = p_anim->ticker_pixel_idx;
   ticker.type_enum = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   ticker.spacer = NULL;
   ticker.x_offset = &offset;
   ticker.dst_str_width = NULL;
   ticker.selected = false;
   ticker.field_width = ozone->more_width - padding * 2 - ozone->more_header_height
         - (range_width ? range_width + padding : 0);
   ticker.src_str = ozone->footer_labels.more.str;
#ifdef HAVE_OVERLAY
   if (ozone->layout_menu != MSG_UNKNOWN)
      ticker.src_str = msg_hash_to_str(ozone->layout_menu);
#endif
   ticker.dst_str = ozone->draw_entry.rich_label;
   ticker.dst_str_len = sizeof(ozone->draw_entry.rich_label);
   gfx_animation_ticker_smooth_view(&ticker, &text);
   gfx_display_draw_text(ozone->fonts.entries_label.font, text,
         x + padding, y + ozone->more_header_height / 2
               + ozone->fonts.entries_label.line_centre_offset,
         dims, ozone->theme->text_rgba, TEXT_ALIGN_LEFT,
         1.0f, false, 1.0f, false);
   font_flush(dims, &ozone->fonts.entries_label);
   if (ozone->more_selection >= ozone->more_first
         && ozone->more_selection < ozone->more_count
         && ozone->more_selection - ozone->more_first < ozone->more_rows)
      ozone_draw_cursor(ozone, p_disp, userdata, dims,
            x + ozone->dimensions.spacer_3px,
            ozone->more_width - ozone->dimensions.spacer_5px,
            ozone->more_row_height, y + ozone->more_header_height
                  + (ozone->more_selection - ozone->more_first) * ozone->more_row_height,
            1.0f, mymat);
#ifdef HAVE_OVERLAY
   if (ozone->detail_width && dispctx && dispctx->draw)
   {
      int side = MIN(ozone->more_row_height / 2, ozone->more_header_height * 2 / 3);
      action_inset = side + padding;
      gfx_display_blend_begin(dispctx, userdata);
      for (i = 0; i < ozone->more_rows; i++)
      {
         unsigned icon;
         float tint[16];
         int mid = y + ozone->more_header_height + i * ozone->more_row_height + ozone->more_row_height / 2;
         enum msg_hash_enums id = ozone->layout_actions[ozone->more_first + i];
         switch (id)
         {
            case MSG_OZONE_LAYOUT_TRY: icon = OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS; break;
            case MSG_OZONE_LAYOUT_USE: icon = OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK; break;
            case MSG_OVERLAY_EDIT_LAYOUT: icon = OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS; break;
            case MSG_OZONE_LAYOUT_COPY: icon = OZONE_ENTRIES_ICONS_TEXTURE_ADD; break;
            case MSG_OZONE_LAYOUT_ASSIGN: icon = OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS; break;
            case MSG_OZONE_LAYOUT_RENAME: icon = OZONE_ENTRIES_ICONS_TEXTURE_RENAME; break;
#ifdef HAVE_RQR
            case MSG_OVERLAY_QR_SHARE_PAGE: icon = OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST; break;
#endif
            case MSG_OZONE_LAYOUT_DELETE: icon = OZONE_ENTRIES_ICONS_TEXTURE_CLOSE; break;
            default: icon = OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS; break;
         }
         memcpy(tint, ozone->theme->text, sizeof(tint));
         if (id == MSG_OZONE_LAYOUT_DELETE)
            ozone_home_tint(tint, 0xFF705E);
         if (icons_tex[icon])
            ozone_draw_icon(p_disp, userdata, dims, side, side, icons_tex[icon],
                  x + padding, mid - side / 2, 0.0f, 1.0f, tint, mymat);
      }
      gfx_display_blend_end(dispctx, userdata);
   }
#endif
   /* Keep wide glyphs in stepped tickers inside the row's text field. */
   if (clip_rows)
      gfx_display_scissor_begin(p_disp, userdata, dims,
            x + padding, y + ozone->more_header_height,
            VIDEO_SCALE_PACK(ozone->more_width - padding * 2,
                  ozone->more_height - ozone->more_header_height));
   /* All visible actions share the selected row's scroll clock. */
   ticker.field_width = MAX(1, ozone->more_width - padding * 2 - action_inset);
   if (smooth)
   {
      ticker.font = ozone->fonts.footer.font;
      ticker.glyph_width = ozone->fonts.footer.glyph_width;
      ticker.idx = ozone_more_ticker_index(ozone, p_anim, true);
   }
   else
   {
      plain.idx = ozone_more_ticker_index(ozone, p_anim, false);
      plain.type_enum = ticker.type_enum;
      plain.spacer = NULL;
      plain.len = ticker.field_width / ozone->fonts.footer.glyph_width;
      plain.s = ticker.dst_str;
      plain.s_len = ticker.dst_str_len;
   }
   for (i = 0; i < ozone->more_rows && i + ozone->more_first < ozone->more_count; i++)
   {
      size_t idx = i + ozone->more_first;
      int row_y = y + ozone->more_header_height + i * ozone->more_row_height;
      offset = 0;
      if (smooth)
      {
         ticker.selected = idx == ozone->more_selection;
         ticker.src_str = ozone->more_items[idx].label;
         gfx_animation_ticker_smooth_view(&ticker, &text);
      }
      else
      {
         plain.selected = idx == ozone->more_selection;
         plain.str = ozone->more_items[idx].label;
         gfx_animation_ticker_view(&plain, &text);
      }
      gfx_display_draw_text(ozone->fonts.footer.font, text,
            x + padding + action_inset + offset, row_y + ozone->more_row_height / 2
                  + ozone->fonts.footer.line_centre_offset,
            dims, ozone->theme->text_rgba, TEXT_ALIGN_LEFT,
            1.0f, false, 1.0f, false);
   }
   font_flush(dims, &ozone->fonts.footer);
   if (clip_rows)
      dispctx->scissor_end(userdata, dims);
}

static void ozone_frame(void *data, video_frame_info_t *video_info)
{
   math_matrix_4x4 *mymat;
   gfx_animation_ctx_entry_t entry;
   bool ozone_last_use_preferred_system_color_theme;
   ozone_handle_t* ozone                  = (ozone_handle_t*)data;
   const char *color_theme                = video_info->menu.ozone_color_theme;
   bool use_preferred_system_color_theme  = ((video_info->menu.flags & VIDEO_MENU_FLAG_USE_PREFERRED_SYSTEM_COLOR_THEME) ? true : false);
   uintptr_t messagebox_tag               = (uintptr_t)&ozone->animations.messagebox_alpha;
   bool draw_osk                          = menu_input_dialog_get_display_kb();
   static bool draw_osk_old               = false;
   enum ozone_artwork_coverage coverage;
   float settings_color[16], settings_alpha = 0.0f;
   float *background_color                = NULL;
   float background_color_buf[16]; /* stack copy to avoid mutating static theme struct */
   void *userdata                         = video_info->userdata;
   unsigned video_width                   = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height                  = VIDEO_SCALE_H(video_info->dims);
   float menu_framebuffer_opacity         = video_info->menu_framebuffer_opacity;
   bool libretro_running                  = video_info->libretro_running;
   bool video_fullscreen                  = video_info->fullscreen;
   bool mouse_grabbed                     = video_info->input_driver_grab_mouse_state;
   bool menu_mouse_enable                 = video_info->menu_mouse_enable;
   bool battery_level_enable              = video_info->battery_level_enable;
   bool timedate_enable                   = video_info->timedate_enable;
   gfx_display_t            *p_disp       = (gfx_display_t*)video_info->disp_userdata;
   gfx_animation_t *p_anim                = anim_get_ptr();
   gfx_display_ctx_driver_t *dispctx      = p_disp->dispctx;
   video_driver_state_t *video_st         = video_state_get_ptr();
   struct menu_state *menu_st             = menu_state_get_ptr();
   menu_list_t *menu_list                 = menu_st->entries.list;
   bool quick_dialog                      = false;

   if (!ozone)
      return;

   if (menu_tiles_begin_frame())
   {
      const menu_tiles_theme_t *theme = menu_tile_icons_theme(&ozone->browser_icons);
      bool quick = menu_quick_active() || menu_quick_backdrop();
      if (quick && ozone->theme)
      {
         static menu_tiles_theme_t panel;
         panel = *theme;
         panel.background = ozone_theme_rgb(ozone->theme->background, false);
         panel.header = ozone_theme_rgb(ozone->theme->sidebar_background, false);
         panel.selection = ozone_theme_rgb(ozone->theme->selection, false);
         panel.accent = panel.scrollbar = ozone_theme_rgb(ozone->theme->cursor_border_0, false);
         panel.text = panel.header_text = panel.hint = ozone->theme->text_rgba;
         panel.selected_text = ozone->theme->text_selected_rgba;
         theme = &panel;
      }
      if (menu_tiles_draw_frame(video_info,
               quick ? ozone->fonts.entries_label.font : ozone->fonts.footer.font,
               GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_POINTER]),
               ozone->dimensions.cursor_size, theme))
      {
         if (!quick || !video_info->menu.msgbox || menu_quick_dialog_drawn())
            return;
         quick_dialog = true;
      }
   }
   ozone->changed_setting_color = video_info->menu.changed_setting_color;
   if (ozone->shader_parameters && !ozone->media.settings_open)
   {
      bool available = libretro_running && p_disp->game_preview;
      if (available != ozone->game_preview)
      {
         ozone->game_preview = available;
         ozone_entries_update_thumbnail_bar(ozone, false, false, true);
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
      }
   }

   /* Snapshot context generation — if ozone_context_destroy()
    * runs on the main thread while we are mid-render on the
    * video thread, the generation will change and we must
    * abandon the frame to avoid use-after-free on freed
    * textures and fonts. */
   {
      uint32_t ctx_gen = ozone->context_generation;

   if (ozone->flags & OZONE_FLAG_FIRST_FRAME)
   {
      menu_input_get_pointer_state(&ozone->pointer);

      ozone->cursor_pos_old = ozone->pointer.pos;
      ozone->flags         &= ~OZONE_FLAG_FIRST_FRAME;

      /* If ozone_render() hasn't run yet (which is the case at
       * startup when video_info->menu.startup_page != Main Menu —
       * the runloop's PENDING_STARTUP_PAGE branch handles the list
       * swap and doesn't fall through to menu_driver_iterate()),
       * NEED_COMPUTE is still set and entry node positions are
       * uninitialised.  Drawing entries at this point produces
       * every entry overlapping at the header offset.  Compute
       * them inline now so the very first frame renders correctly. */
      if (ozone->flags & OZONE_FLAG_NEED_COMPUTE)
      {
         menu_rows_t *fl_compute = MENU_LIST_GET_SELECTION(menu_list, 0);
         ozone_compute_entries_position(ozone,
               ((video_info->menu.flags & VIDEO_MENU_FLAG_SAVESTATE_THUMBNAIL_ENABLE) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_CONTENT_RUNTIME_LOG_AGGREGATE) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_OZONE_SCROLL_CONTENT_METADATA) ? true : false),
               ((video_info->menu.flags & VIDEO_MENU_FLAG_PLAYLIST_SHOW_ENTRY_IDX) ? true : false),
               fl_compute ? fl_compute->size : 0);
         ozone->flags &= ~OZONE_FLAG_NEED_COMPUTE;
      }
   }

   /* OSK Fade detection */
   if (draw_osk != draw_osk_old)
   {
      draw_osk_old = draw_osk;
      if (!draw_osk)
      {
         ozone->msgbox_shown                 = false;
         ozone->animations.messagebox_alpha  = 0.0f;
      }
   }

   if (ozone_load_acquire_ptr(&ozone_omarchy_pending))
   {
      ozone_omarchy_palette_t *p = (ozone_omarchy_palette_t*)
         ozone_exchange_ptr(&ozone_omarchy_pending, NULL);
      if (p)
      {
         ozone_omarchy_apply(p);
         free(p);
         if (ozone->theme == &ozone_theme_omarchy)
         {
            ozone_set_color_theme(ozone, "omarchy");
            ozone_set_background_running_opacity(ozone, menu_framebuffer_opacity);
         }
      }
   }

   /* Change theme on the fly */
   ozone_last_use_preferred_system_color_theme =
         ozone->flags2 & OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME;

   if (   string_is_not_equal(color_theme, ozone->last_color_theme)
       || (ozone_last_use_preferred_system_color_theme != use_preferred_system_color_theme))
   {
      if (use_preferred_system_color_theme)
      {
         color_theme                   = ozone_get_system_theme();
         /* The persisted setting is written by the main thread in
          * ozone_render(): a configuration_set_string() here would
          * write from the frame path, and aiming it at the snapshot
          * copy instead only discards the value with the frame. */
         ozone->pending_color_theme    = color_theme;
         ozone->flags2                |= OZONE_FLAG2_COLOR_THEME_WRITE_PENDING;
      }

      ozone_set_color_theme(ozone, color_theme);
      ozone_store_release_ptr(&ozone->pending_theme, ozone->theme);
      if (ozone->theme->background_libretro_running)
         ozone_set_background_running_opacity(ozone, menu_framebuffer_opacity);

      if (use_preferred_system_color_theme)
         ozone->flags2 |=  OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME;
      else
         ozone->flags2 &= ~OZONE_FLAG2_LAST_USE_PREFERRED_SYSTEM_COLOR_THEME;
   }

   /* If menu screensaver is active, draw
    * screensaver and return */
   if (ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
   {
      ozone->header_ticker.valid = false;
      menu_screensaver_frame(ozone->screensaver,
            video_info, p_disp);
      return;
   }

   /* Only menu frames borrow the context's icon handles. Keep one
    * snapshot across all layers, including the outgoing list. */
   {
      uintptr_t icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
      uintptr_t tab_tex[OZONE_TAB_TEXTURE_LAST];
      uintptr_t fallback_logo;
      bool draw_sidebar;

      if (ctx_gen != ozone->context_generation)
         return;

      draw_sidebar = (ozone->flags & OZONE_FLAG_DRAW_SIDEBAR) != 0;
      if (draw_sidebar)
         ozone_icons_snapshot(ozone->tab_textures, tab_tex, OZONE_TAB_TEXTURE_LAST);
      fallback_logo = GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_RETROARCH]);
      if (battery_level_enable)
         ozone_icons_snapshot(ozone->icons_textures, icons_tex,
               OZONE_ENTRIES_ICONS_TEXTURE_LAST);
      else
      {
         /* Only the battery indicator uses the six slots between
          * the clock and pointer. Keep both contiguous ranges. */
         unsigned start = OZONE_ENTRIES_ICONS_TEXTURE_POINTER;
         ozone_icons_snapshot(ozone->icons_textures, icons_tex,
               OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL);
         ozone_icons_snapshot(ozone->icons_textures + start, icons_tex + start,
               OZONE_ENTRIES_ICONS_TEXTURE_LAST - start);
      }

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, true, false);

   if (draw_osk || video_info->menu.msgbox)
      ozone->more_open = false;
   if (!ozone->more_open)
      menu_media_controls_frame(&ozone->media, ozone->thumbnails.previous_picture.texture != 0);

   /* Guard: bail if context was destroyed after we started */
   if (ctx_gen != ozone->context_generation)
      goto ctx_destroyed;

   coverage = ozone_get_artwork_coverage(ozone, video_width, video_height);
#ifdef HAVE_OVERLAY
   if (libretro_running && !draw_osk && !video_info->menu.msgbox &&
         menu_overlay_canvas_game_frame(p_disp, userdata, video_info->dims,
            ozone->fonts.entries_label.font))
      goto draw_canvas_cursor;
#endif
   /* Clear text */
   font_driver_bind_block(ozone->fonts.footer.font,
         &ozone->fonts.footer.raster_block);
   ozone->fonts.footer.raster_block.carr.coords.vertices = 0;
   if (coverage != OZONE_COVERS_SCREEN)
   {
      font_driver_bind_block(ozone->fonts.title.font,
            &ozone->fonts.title.raster_block);
      ozone->fonts.title.raster_block.carr.coords.vertices = 0;
      font_driver_bind_block(ozone->fonts.time.font,
            &ozone->fonts.time.raster_block);
      ozone->fonts.time.raster_block.carr.coords.vertices = 0;
   }
   font_driver_bind_block(ozone->fonts.entries_label.font,
         &ozone->fonts.entries_label.raster_block);
   ozone->fonts.entries_label.raster_block.carr.coords.vertices = 0;
   if (coverage == OZONE_COVERS_NONE)
   {
      font_driver_bind_block(ozone->fonts.entries_sublabel.font,
            &ozone->fonts.entries_sublabel.raster_block);
      ozone->fonts.entries_sublabel.raster_block.carr.coords.vertices = 0;
      font_driver_bind_block(ozone->fonts.sidebar.font,
            &ozone->fonts.sidebar.raster_block);
      ozone->fonts.sidebar.raster_block.carr.coords.vertices = 0;
   }

   if (quick_dialog)
   {
      mymat = gfx_display_icon_mvp(p_disp, userdata);
      goto draw_confirmation;
   }

   /* Single-click playlist button hold delay */
   if (     ozone->animations.list_alpha == 0.0f
         && ozone->draw_entry_hold_until
         && menu_driver_get_current_time() >= ozone->draw_entry_hold_until)
   {
      ozone->draw_entry_hold_until = 0;
      ozone_animation_list_alpha(ozone, true);
   }

   /* The opaque viewer paints its own black backdrop. Keep the menu
    * background whenever the header and footer may still be visible. */
   if (coverage == OZONE_COVERS_SCREEN)
      goto setup_transform;

   /* Blank dummy core output */
   if (!libretro_running)
   {
      float pure_black[16] = COLOR_HEX_TO_FLOAT(0x000000, 1.00f);

      gfx_display_draw_quad(p_disp,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            0,
            0,
            VIDEO_SCALE_PACK(video_width, video_height),
            VIDEO_SCALE_PACK(video_width, video_height),
            pure_black,
            NULL);
   }

   /* Background (Always use running background due to overlays) */
   if (ozone->home.active && ozone->theme == &ozone_theme_light
         && !runloop_content_loaded())
      menu_framebuffer_opacity = 1.0f;
   if (menu_framebuffer_opacity < 1.0f)
   {
      if (menu_framebuffer_opacity != ozone->last_framebuffer_opacity)
         if (ozone->theme->background_libretro_running)
            ozone_set_background_running_opacity(ozone, menu_framebuffer_opacity);

      background_color = ozone->background_running;
   }
   else
   {
      memcpy(background_color_buf, ozone->theme->background,
            sizeof(background_color_buf));
      background_color = background_color_buf;
   }

   gfx_display_set_alpha(background_color, menu_framebuffer_opacity * ozone->animations.alpha);

   gfx_display_draw_quad(p_disp,
         userdata,
         VIDEO_SCALE_PACK(video_width, video_height),
         0,
         0,
         VIDEO_SCALE_PACK(video_width, video_height),
         VIDEO_SCALE_PACK(video_width, video_height),
         background_color,
         NULL);

   /* Fade through the actual Home backdrop. With no core the menu
    * blends onto black, so bake its opacity into the opaque midpoint
    * instead of flashing the unblended theme colour. */
   if (ozone->home.settings_fade_time && !ozone->reduce_motion)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - ozone->home.settings_fade_time;
      bool out = ozone->home.settings_fading_out;
      float t = (float)elapsed / (out ? OZ_SETTINGS_OUT : OZ_SETTINGS_IN);
      bool light_home = ozone->theme == &ozone_theme_light && !runloop_content_loaded();
      t = MIN(1.0f, MAX(0.0f, t));
      t = t * t * (3.0f - 2.0f * t);
      settings_alpha = out ? t : 1.0f - t;
      memcpy(settings_color, ozone->theme->background, sizeof(settings_color));
      if (!libretro_running && !light_home && menu_framebuffer_opacity < 1.0f)
      {
         unsigned j;
         for (j = 0; j < 16; j += 4)
         {
            settings_color[j]     = background_color[j]     * background_color[j + 3];
            settings_color[j + 1] = background_color[j + 1] * background_color[j + 3];
            settings_color[j + 2] = background_color[j + 2] * background_color[j + 3];
         }
      }
      gfx_display_set_alpha(settings_color, settings_alpha);
      /* Light Home forces full opacity. Ease the Settings footer
       * background to match it before drawing the stationary controls. */
      if (light_home && menu_framebuffer_opacity < 1.0f)
         gfx_display_draw_quad(p_disp, userdata, video_info->dims, 0,
               video_height - ozone->dimensions.footer_height,
               VIDEO_SCALE_PACK(video_width, ozone->dimensions.footer_height),
               video_info->dims, settings_color, NULL);
   }

setup_transform:
   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Header, footer */
   if (!menu_media_view(&ozone->media)->statusbars_hidden
         && !(ozone->home.active && ozone->home.editing_canvas))
   {
      const gfx_media_view_t *viewer = menu_media_view(&ozone->media);
      unsigned hidden = viewer->image && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            ? viewer->layout.image_hidden_bars : 0;
      if (!(hidden & 1) && (!ozone->home.active || !ozone->home.grid))
         ozone_draw_header(ozone,
            icons_tex,
            fallback_logo,
            p_disp,
            p_anim,
            video_info,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            battery_level_enable,
            timedate_enable,
            mymat);

      /* A modal confirmation owns input and draws its own choices.
       * Don't advertise actions from the list behind it. */
      if (!(hidden & 2) && !(video_info->menu.msgbox &&
            (menu_st->dialog_st.confirm_cmd || menu_st->dialog_st.button_count)))
         ozone_draw_footer(ozone,
            icons_tex,
            menu_st,
            p_disp,
            p_anim,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            video_info,
            mymat);
   }

   if (menu_media_view(&ozone->media)->statusbars_hidden || ozone->more_open
         || video_info->menu.msgbox || draw_osk)
      ozone->header_ticker.valid = false;

   gfx_media_receive_slot(&ozone->player.slots);

   /* Skip the covered layers and their paired scissor calls together. */
   if (coverage != OZONE_COVERS_NONE)
      goto flush_first_layer;

   if (ozone_views_open(ozone))
   {
      ozone_views_draw(ozone, p_disp, userdata, video_info->dims, mymat, libretro_running);
      goto flush_first_layer;
   }
   if (ozone->home.active)
   {
      ozone_draw_home(ozone, p_disp, userdata, VIDEO_SCALE_PACK(video_width, video_height), mymat);
      goto flush_first_layer;
   }

#if defined(HAVE_NETWORKING) || defined(HAVE_OVERLAY)
   if (ozone_net_root(ozone))
   {
#ifdef HAVE_OVERLAY
      if (ozone->more_open && ozone->layout_menu == MSG_OZONE_LAYOUT_MANAGE
            && ozone_more_geometry(ozone, video_info->dims) && ozone->detail_width)
         goto flush_first_layer;
#endif
#ifdef HAVE_NETWORKING
      if (ozone_room_browser())
         ozone_draw_rooms(ozone, icons_tex, p_disp, userdata,
               VIDEO_SCALE_PACK(video_width, video_height), mymat);
      else
#endif
         ozone_draw_net_grid(ozone, icons_tex, p_disp, userdata,
               VIDEO_SCALE_PACK(video_width, video_height), mymat);
      if (!config_get_ptr()->bools.kiosk_mode_enable)
         ozone_home_text(ozone, video_info->dims, msg_hash_to_str(MSG_OZONE_EDIT_LAYOUT),
               video_width / 10, video_height - ozone->dimensions.footer_height
               - ozone->fonts.entries_label.line_height, video_width / 6,
               ozone->theme->text_selected_rgba, false);
      goto flush_first_layer;
   }
#endif
   /* Sidebar */
   if (ozone->home.panes.width)
      ozone_draw_settings_categories(ozone, p_disp, userdata,
            VIDEO_SCALE_PACK(video_width, video_height), mymat);
   else if (draw_sidebar)
      ozone_draw_sidebar(ozone,
            icons_tex,
            tab_tex,
            p_disp,
            p_anim,
            ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false),
            (enum gfx_animation_ticker_type)video_info->menu.ticker_type,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            libretro_running,
            menu_framebuffer_opacity,
            mymat);

   /* Menu entries */
   if (p_disp->dispctx && p_disp->dispctx->scissor_begin)
      gfx_display_scissor_begin(p_disp,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            ozone->sidebar_offset + (unsigned)ozone->dimensions_sidebar_width,
            ozone->dimensions.header_height + ozone->dimensions.spacer_1px,
            VIDEO_SCALE_PACK(video_width
                  - (unsigned)ozone->dimensions_sidebar_width
                  + (-ozone->sidebar_offset),
                  video_height
                  - ozone->dimensions.header_height
                  - ozone->dimensions.footer_height
                  - ozone->dimensions.spacer_1px));

#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_visible() && menu_pad_testing())
      menu_pad_draw(p_disp, userdata, video_info->dims, ozone->fonts.footer.font,
            0, video_width,
            ozone->dimensions.header_height, video_height - ozone->dimensions.footer_height);
   else
#endif
   {
      /* Current list */
      if (!ozone->dropdown.depth)
         ozone_draw_entries(ozone, icons_tex,
               p_disp,
               p_anim,
               video_info,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               (unsigned)ozone->selection,
               (unsigned)ozone->selection_old,
               MENU_LIST_GET_SELECTION(menu_list, 0),
               ozone->animations.list_alpha,
               ozone->animations.scroll_y,
               (ozone->flags & OZONE_FLAG_IS_PLAYLIST) ? true : false,
               false,
               mymat
               );

      /* Old list */
      if (ozone->dropdown.depth || (ozone->flags & OZONE_FLAG_DRAW_OLD_LIST))
         ozone_draw_entries(ozone, icons_tex,
               p_disp,
               p_anim,
               video_info,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               (unsigned)ozone->selection_old_list,
               (unsigned)ozone->selection_old_list,
               NULL,
               ozone->dropdown.depth ? 0.0f : ozone->animations.list_alpha,
               ozone->scroll_old,
               (ozone->flags & OZONE_FLAG_IS_PLAYLIST_OLD) ? true : false,
               true,
               mymat
         );

#ifdef HAVE_REMOTE_RETROPAD
      if (menu_pad_column() && !menu_pad_binding() && !(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST))
      {
         int right = (int)video_width - (int)ozone->animations.thumbnail_bar_position;
         menu_pad_draw(p_disp, userdata, video_info->dims, ozone->fonts.footer.font,
               right - ozone->stick_column_width, right, ozone->dimensions.header_height,
               video_height - ozone->dimensions.footer_height);
      }
      else if (menu_pad_visible() && !menu_pad_binding() && !(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST))
         menu_pad_draw(p_disp, userdata, video_info->dims, ozone->fonts.footer.font,
            0, video_width,
               (int)ozone->dimensions.header_height + ozone->dimensions.spacer_1px
               + ozone->dimensions.entry_padding_vertical + (int)ozone->entries_height
               + (int)ozone->animations.scroll_y, video_height - ozone->dimensions.footer_height);
#endif
   }

   /* Thumbnail bar */
   if (     ozone->show_thumbnail_bar
         && !ozone->player.pages[gfx_media_read_slot(&ozone->player.slots)].active
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
      ozone_draw_thumbnail_bar(ozone,
            menu_st,
            p_disp,
            p_anim,
            video_info,
            userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            libretro_running,
            menu_framebuffer_opacity,
            mymat);

   /* The camera preview, at the foot of the entries: the camera page
    * is a few entries tall. */
   if (     !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_camera_preview_update(&ozone->thumbnails.camera))
   {
      unsigned w = (unsigned)(video_width * 0.4f);
      unsigned h = w * 3 / 4;
      int margin = ozone->dimensions.entry_padding_horizontal_full;
      menu_camera_preview_draw(&ozone->thumbnails.camera, userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            (float)((int)video_width - (int)w - margin),
            (float)((int)video_height - ozone->dimensions.footer_height
               - (int)h - margin),
            VIDEO_SCALE_PACK(w, h));
   }

   if (dispctx && dispctx->scissor_end)
      dispctx->scissor_end(userdata, VIDEO_SCALE_PACK(video_width,
            video_height));

flush_first_layer:
   /* Flush first layer of text */
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &ozone->fonts.footer);
   if (coverage != OZONE_COVERS_SCREEN)
   {
      font_flush(VIDEO_SCALE_PACK(video_width, video_height), &ozone->fonts.title);
      font_flush(VIDEO_SCALE_PACK(video_width, video_height), &ozone->fonts.time);
   }
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &ozone->fonts.entries_label);
   if (coverage == OZONE_COVERS_NONE)
   {
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &ozone->fonts.entries_sublabel);
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &ozone->fonts.sidebar);
   }

   if (ozone->classic_editor.open && coverage == OZONE_COVERS_NONE)
      ozone_classic_draw(ozone, p_disp, userdata, video_info->dims, mymat);
   if (ozone->home.active && ozone->home.context.count && coverage == OZONE_COVERS_NONE)
      ozone_home_draw_context(ozone, p_disp, userdata, video_info->dims, mymat);

   if (settings_alpha > 0.0f)
      gfx_display_draw_quad(p_disp, userdata, video_info->dims, 0, 0,
            VIDEO_SCALE_PACK(video_width, video_height - ozone->dimensions.footer_height),
            video_info->dims, settings_color, NULL);

   /* Fade the entire Home layer, including the flushed text, across
    * the switch to All Games. */
   if (ozone->home.active && ozone->home.grid_open_time)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - ozone->home.grid_open_time;
      if (elapsed > OZ_GRID_FADE_START)
      {
         unsigned dims = VIDEO_SCALE_PACK(video_width, video_height);
         float color[16];
         float alpha = elapsed < OZ_GRID_SWITCH
               ? (float)(elapsed - OZ_GRID_FADE_START) / (OZ_GRID_SWITCH - OZ_GRID_FADE_START)
               : (float)(OZ_GRID_READY - elapsed) / (OZ_GRID_READY - OZ_GRID_SWITCH);
         memcpy(color, ozone->theme->background, sizeof(color));
         gfx_display_set_alpha(color, MIN(1.0f, MAX(0.0f, alpha)));
         gfx_display_draw_quad(p_disp, userdata, dims, 0, 0, dims, dims, color, NULL);
      }
   }

   if (!draw_osk && !video_info->menu.msgbox)
      ozone_player_draw(ozone, p_disp, userdata, video_info->dims, mymat);
   gfx_media_receive_slot(&ozone->queue_slots);
   {
      const ozone_queue_page_t *page = &ozone->queue_pages[gfx_media_read_slot(&ozone->queue_slots)];
      ozone->media.content_width = page->dims == video_info->dims
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            ? page->x : 0;
   }

   /* Draw fullscreen thumbnails, if required */
   ozone_draw_fullscreen_thumbnails(ozone,
         userdata,
         video_info->disp_userdata,
         VIDEO_SCALE_PACK(video_width, video_height), video_info->menu.right_thumbnails);
   if (ozone->media.content_width)
   {
      const ozone_queue_page_t *page = &ozone->queue_pages[gfx_media_read_slot(&ozone->queue_slots)];
      ozone_queue_draw(ozone, p_disp, userdata, video_info->dims, page,
            page->x, page->top, page->row);
   }
   ozone->media.animate_buttons = !ozone->reduce_motion;
   menu_media_controls_draw(&ozone->media, p_disp, userdata,
         video_info->dims, ozone->fonts.footer.font);
   font_flush(video_info->dims, &ozone->fonts.footer);

   if (ozone->dropdown.depth && !video_info->menu.msgbox && !draw_osk)
      ozone_draw_dropdown(ozone, p_disp, p_anim, video_info, userdata, mymat);

   if (ozone->more_open && !video_info->menu.msgbox && !draw_osk)
      ozone_draw_more(ozone, icons_tex, p_disp, p_anim, video_info, userdata,
            VIDEO_SCALE_PACK(video_width, video_height), mymat);

draw_confirmation:
   /* Message box & OSK - second layer of text */
   if (video_info->menu.msgbox || draw_osk)
   {
      /* Fade in animation */
      if (!ozone->msgbox_shown)
      {
         ozone->msgbox_shown                = true;

         gfx_animation_kill_by_tag(&messagebox_tag);
         if (ozone->reduce_motion)
            ozone->animations.messagebox_alpha = 1.0f;
         else
         {
            ozone->animations.messagebox_alpha = 0.0f;

            entry.cb                           = NULL;
            entry.duration                     = ANIMATION_PUSH_ENTRY_DURATION;
            entry.easing_enum                  = OZONE_EASING_ALPHA;
            entry.subject                      = &ozone->animations.messagebox_alpha;
            entry.tag                          = messagebox_tag;
            entry.target_value                 = 1.0f;
            entry.userdata                     = NULL;

            gfx_animation_push(&entry);
         }
      }

      ozone_draw_backdrop(userdata,
            video_info->disp_userdata,
            VIDEO_SCALE_PACK(video_width, video_height),
            ozone->animations.messagebox_alpha);

      if (draw_osk)
      {
         const char *label           = input_driver_text_entry_label();
         const char *str             = menu_input_dialog_get_buffer();

         ozone_draw_osk(ozone,
               userdata,
               video_info->disp_userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               label,
               str);
      }
#ifdef HAVE_REMOTE_RETROPAD
      else if (menu_pad_binding())
         menu_pad_prompt(p_disp, userdata, video_info->dims, ozone->fonts.entries_label.font);
#endif
      else if (video_info->menu.msgbox)
         ozone_draw_messagebox(ozone,
               video_info,
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               video_info->menu.msgbox,
               mymat);

      /* Guard: bail if context was destroyed during the draw pass */
      if (ctx_gen != ozone->context_generation)
         goto ctx_destroyed;

      /* Flush second layer of text */
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &ozone->fonts.footer);
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &ozone->fonts.entries_label);
   }
   else if (ozone->msgbox_shown)
   {
      ozone->msgbox_shown                = false;
      gfx_animation_kill_by_tag(&messagebox_tag);
      ozone->animations.messagebox_alpha = 0.0f;
   }

   {
      menu_grid_palette_t palette;
      palette.background = menu_grid_rgb(ozone->theme->background);
      palette.text       = ozone->theme->text_rgba >> 8;
      palette.accent     = ozone->theme->text_selected_rgba >> 8;
      palette.check      = GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK]);
      menu_grid_gpu(p_disp, userdata, video_info->dims, MENU_GRID_OZONE, ozone->fonts.entries_label.font, &palette);
#ifdef HAVE_HOME_PLACEMENT
      if (ozone_media_edit_visible(ozone))
      {
         float tint[16];
         ozone_home_tint(tint, palette.accent);
         gfx_display_blend_begin(p_disp->dispctx, userdata);
         ozone_home_glyph(ozone, p_disp, userdata, video_info->dims, mymat,
               OZ_HOME_EDIT, 60 * ozone->last_scale_factor,
               ozone_media_edit_top(ozone, &menu_media_view(&ozone->media)->layout)
                  + ozone->dimensions.header_height / 2,
               60 * ozone->last_scale_factor, tint);
         gfx_display_blend_end(p_disp->dispctx, userdata);
      }
      if (menu_core_grid_selection_visible() && !config_get_ptr()->bools.kiosk_mode_enable
            && !menu_grid_placement_active())
      {
         int bar = MAX(12, (int)video_height / 16);
         float tint[16];
         ozone_home_tint(tint, palette.accent);
         gfx_display_blend_begin(p_disp->dispctx, userdata);
         ozone_home_glyph(ozone, p_disp, userdata, video_info->dims, mymat,
               OZ_HOME_EDIT, video_width - bar, bar + bar/2, bar * 2/3, tint);
         gfx_display_blend_end(p_disp->dispctx, userdata);
      }
#endif
   }

#ifdef HAVE_OVERLAY
draw_canvas_cursor:
#endif
   /* Cursor */
   if (     (ozone->flags & OZONE_FLAG_SHOW_CURSOR)
         && (ozone->pointer.type != MENU_POINTER_DISABLED))
   {
      bool cursor_visible = (video_fullscreen || mouse_grabbed) && menu_mouse_enable;

      gfx_display_set_alpha(ozone->pure_white, 1.0f);
#ifdef HAVE_HOME_PLACEMENT
      if (menu_grid_placement_resize_cursor())
         cursor_visible = false;
#endif
      if (cursor_visible)
         gfx_display_draw_cursor(p_disp,
               userdata,
               video_info->dims,
               cursor_visible,
               ozone->pure_white,
               ozone->dimensions.cursor_size,
               icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_POINTER],
               VIDEO_POS_X(ozone->pointer.pos),
               VIDEO_POS_Y(ozone->pointer.pos));
   }

   /* Unbind fonts */
   font_driver_bind_block(ozone->fonts.footer.font, NULL);
   if (coverage != OZONE_COVERS_SCREEN)
   {
      font_driver_bind_block(ozone->fonts.title.font, NULL);
      font_driver_bind_block(ozone->fonts.time.font, NULL);
   }
   font_driver_bind_block(ozone->fonts.entries_label.font, NULL);
   if (coverage == OZONE_COVERS_NONE)
   {
      font_driver_bind_block(ozone->fonts.entries_sublabel.font, NULL);
      font_driver_bind_block(ozone->fonts.sidebar.font, NULL);
   }

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, false, true);

ctx_destroyed:
   ; /* no-op — reached if context was destroyed mid-frame */

   } /* end of texture snapshot scope */
   } /* end of context generation scope */
}

static void ozone_get_playlist_index_header_icon(ozone_handle_t *ozone)
{
   const struct playlist_entry *pl_entry = NULL;
   ozone_node_t *db_node                 = NULL;

   playlist_get_index(playlist_get_cached(), ozone->playlist_index, &pl_entry);

   if (     ozone->playlist_node_index.count && pl_entry
         && (pl_entry->db_name && *pl_entry->db_name)
         && (db_node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, pl_entry->db_name))
         && GFX_SURFACE_HANDLE(db_node->icon))
      ozone->header_icon = GFX_SURFACE_HANDLE(db_node->icon);
}

static void ozone_search_header_icon(ozone_handle_t *ozone,
      enum msg_hash_enums *enum_idx, const char *path, const char *label, unsigned type)
{
   int i;

   for (i = 0; i < MSG_LAST && *enum_idx == MSG_UNKNOWN; i++)
   {
      if (string_is_equal(label, msg_hash_to_str((enum msg_hash_enums)i)))
         *enum_idx = (enum msg_hash_enums)i;
   }

   switch (*enum_idx)
   {
      default:
         break;
      case MSG_UNKNOWN:
      case MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST:
         return;
      case MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS:
         ozone_get_playlist_index_header_icon(ozone);
         return;
#ifdef HAVE_LIBRETRODB
      case MENU_ENUM_LABEL_EXPLORE_TAB:
         if (ozone_is_main_menu_explore() || !menu_explore_is_content_list())
            break;
         ozone->header_icon = menu_explore_get_entry_icon(type);
         return;
      case MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST:
         if (!string_is_equal(path, MENU_ENUM_LABEL_GOTO_EXPLORE_STR))
            *enum_idx = MENU_ENUM_LABEL_EXPLORE_TAB;
         break;
#endif
   }

   {
      uintptr_t icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
      ozone_icons_snapshot(ozone->icons_textures, icons_tex,
            OZONE_ENTRIES_ICONS_TEXTURE_LAST);
      ozone->header_icon = ozone_entries_icon_get_texture(ozone, icons_tex,
            *enum_idx, path, label, type, false);
   }
}

static void ozone_set_header(ozone_handle_t *ozone)
{
   settings_t *settings = config_get_ptr();
   uint8_t header_icon  = settings->uints.menu_ozone_header_icon;

   if (     (ozone->categories_selection_ptr <= ozone->system_tab_end)
         || ((ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU) && !menu_is_running_quick_menu())
         || (ozone->depth > 1))
      menu_entries_get_title(ozone->title, sizeof(ozone->title));
   else if (ozone->categories_selection_ptr - ozone->system_tab_end - 1
         < ozone->horizontal_list.size)
   {
      ozone_node_t *node = (ozone_node_t*)menu_rows_get_userdata_at_offset(
            &ozone->horizontal_list,
            ozone->categories_selection_ptr - ozone->system_tab_end - 1);

      if (node && node->console_name)
      {
         size_t used = utf8cpy(ozone->title, sizeof(ozone->title),
               node->console_name, sizeof(ozone->title));
         menu_entries_search_append_terms_len(ozone->title,
               sizeof(ozone->title), used);
      }
   }

   if (ozone->depth > 1 && ozone->home.panes.width)
      strlcpy(ozone->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS_TAB),
            sizeof(ozone->title));

   ozone_set_header_icon(ozone, header_icon);
}

/* The header icon, by the setting @header_icon: a handle borrowed
 * from a surface, taken again when one retires (see ozone_render) */
static void ozone_set_header_icon(ozone_handle_t *ozone, uint8_t header_icon)
{
   ozone->header_retired = gfx_surface_retired();
   if (header_icon == OZONE_HEADER_ICON_NONE)
      ozone->header_icon = 0;
   else if (header_icon == OZONE_HEADER_ICON_FIXED)
      ozone->header_icon = GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_RETROARCH]);
   else if (header_icon == OZONE_HEADER_ICON_DYNAMIC)
   {
      unsigned type                = FILE_TYPE_NONE;
      enum msg_hash_enums enum_idx = MSG_UNKNOWN;
      const char *path             = NULL;
      const char *label            = NULL;
      static uint8_t max_depth     = 3;

      if (ozone->home.panes.width)
      {
         ozone->header_icon = GFX_SURFACE_HANDLE(ozone->tab_textures[OZONE_TAB_TEXTURE_SETTINGS]);
         return;
      }
      menu_entries_get_last_stack(&path, &label, &type, &enum_idx, NULL);

      /* Quick Menu depth is based on launch depth */
      if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
         max_depth = ozone->depth + 1;
      else if (ozone->categories_selection_ptr == OZONE_SYSTEM_TAB_SETTINGS)
         max_depth = 2;
      else if (ozone->depth < 4)
         max_depth = 3;

      if (type == MENU_SETTING_ACTION_CORE_OPTIONS)
      {
         max_depth = ozone->depth + 1;
         path      = ozone->title;
      }

      /* Main Menu & Settings */
      if (     ozone->depth > 1
            && ozone->categories_selection_ptr <= OZONE_SYSTEM_TAB_SETTINGS)
      {
         /* Main Menu playlists */
         if (     ozone->categories_selection_ptr == OZONE_SYSTEM_TAB_MAIN
               && type == FILE_TYPE_PLAYLIST_COLLECTION)
         {
            ozone_node_t *node = NULL;

            /* The sidebar map owns basename keys. Hidden playlists and
             * Explore views have no node and use the default icon. */
            if (ozone->playlist_node_index.count && !string_is_empty(path))
               node = (ozone_node_t*)menu_playlist_index_get(&ozone->playlist_node_index,
                        &ozone->horizontal_list, path_basename_nocompression(path));

            if (node && GFX_SURFACE_HANDLE(node->icon))
               ozone->header_icon = GFX_SURFACE_HANDLE(node->icon);
         }
         else if (ozone->depth <= max_depth)
            ozone_search_header_icon(ozone, &enum_idx, path, label, type);
      }
      else if (ozone->depth <= max_depth)
      {
         /* Sidebar system tabs */
         if (ozone->categories_selection_ptr <= ozone->system_tab_end)
         {
            size_t tab_texture = ozone_selected_system_tab(ozone);
            ozone->header_icon = GFX_SURFACE_HANDLE(ozone->tab_textures[tab_texture]);

            if (label && !strcmp(label,
                     MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR))
               ozone_get_playlist_index_header_icon(ozone);
            else if (ozone->depth > 1)
               ozone_search_header_icon(ozone, &enum_idx, path, label, type);
         }
         /* Sidebar playlist tabs */
         else if (ozone->system_tab_end
               && ozone->categories_selection_ptr > ozone->system_tab_end
               && ozone->categories_selection_ptr - ozone->system_tab_end - 1
                     < ozone->horizontal_list.size)
         {
            ozone_node_t *node = (ozone_node_t*)
                  ozone->horizontal_list.list[ozone->categories_selection_ptr - ozone->system_tab_end - 1].userdata;

            if (node && GFX_SURFACE_HANDLE(node->icon))
               ozone->header_icon = GFX_SURFACE_HANDLE(node->icon);

            if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
               ozone_get_playlist_index_header_icon(ozone);
            else if (ozone->depth > 2)
               ozone_search_header_icon(ozone, &enum_idx, path, label, type);
         }
      }

      if (!ozone->header_icon)
         ozone->header_icon = GFX_SURFACE_HANDLE(ozone->textures[OZONE_TEXTURE_RETROARCH]);
   }
}

static void ozone_animation_end(void *userdata)
{
   ozone_handle_t *ozone            = (ozone_handle_t*)userdata;
   ozone_release_old_covers(ozone);
   ozone->flags                    &= ~OZONE_FLAG_DRAW_OLD_LIST;
   ozone->animations.cursor_alpha   = 1.0f;
}

static void ozone_animation_list_alpha(ozone_handle_t *ozone, bool fade_in)
{
   struct gfx_animation_ctx_entry entry;

   if (ozone->reduce_motion)
   {
      ozone->animations.list_alpha = fade_in ? 1.0f : 0.0f;
      ozone_animation_end(ozone);
      return;
   }

   entry.cb                     = ozone_animation_end;
   entry.duration               = ANIMATION_PUSH_ENTRY_DURATION;
   entry.easing_enum            = (fade_in) ? OZONE_EASING_ALPHA_IN : OZONE_EASING_ALPHA;
   entry.subject                = &ozone->animations.list_alpha;
   entry.tag                    = (uintptr_t)&ozone->animations.list_alpha;
   entry.target_value           = (fade_in) ? 1.0f : 0.0f;
   entry.userdata               = ozone;

   gfx_animation_push(&entry);
}

static void ozone_list_open(
      ozone_handle_t *ozone,
      bool ozone_collapse_sidebar,
      bool animate)
{
   struct gfx_animation_ctx_entry entry;
   uintptr_t sidebar_tag           = (uintptr_t)&ozone->sidebar_offset;

   bool covers = ozone->old_cover_list || (ozone->depth == 1
         && ozone->cover_list_enabled && (ozone->flags & OZONE_FLAG_IS_PLAYLIST));

   animate = animate && !ozone->reduce_motion;

   ozone->flags                   |= OZONE_FLAG_DRAW_OLD_LIST;

   /* Sidebar animation */
   ozone_sidebar_update_collapse(ozone, ozone_collapse_sidebar, animate);

   /* Kill any existing sidebar slide-in/out animations
    * before pushing a new one
    * > This is required since the 'ozone_collapse_end'
    *   callback from an unfinished slide-out animation
    *   may subsequently override the OZONE_FLAG_DRAW_SIDEBAR
    *   value set at the beginning of the next slide-in
    *   animation... */
   gfx_animation_kill_by_tag(&sidebar_tag);

   if (ozone->depth == 1)
   {
      ozone->flags            |= OZONE_FLAG_DRAW_SIDEBAR;

      if (animate)
      {
         entry.cb              = NULL;
         entry.duration        = ANIMATION_PUSH_ENTRY_DURATION;
         entry.easing_enum     = OZONE_EASING_XY;
         entry.subject         = &ozone->sidebar_offset;
         entry.tag             = sidebar_tag;
         entry.target_value    = 0.0f;
         entry.userdata        = NULL;

         gfx_animation_push(&entry);

         /* Skip "left/right" animation if animating already */
         if (!covers && ozone->sidebar_offset != entry.target_value)
            animate = false;
      }
      else
         ozone->sidebar_offset = 0.0f;
   }
   else if (ozone->depth > 1)
   {
      if (animate)
      {
         entry.cb              = ozone_collapse_end;
         entry.duration        = ANIMATION_PUSH_ENTRY_DURATION;
         entry.easing_enum     = OZONE_EASING_XY;
         entry.subject         = &ozone->sidebar_offset;
         entry.tag             = sidebar_tag;
         entry.target_value    = -ozone->dimensions_sidebar_width;
         entry.userdata        = ozone;

         gfx_animation_push(&entry);

         /* Skip "left/right" animation if animating already */
         if (!covers && ozone->sidebar_offset != entry.target_value)
            animate = false;
      }
      else
         ozone->sidebar_offset = -ozone->dimensions_sidebar_width;
   }

   if (covers)
   {
      uintptr_t tag = (uintptr_t)&ozone->animations.list_alpha;
      gfx_animation_kill_by_tag(&tag);
      if (!ozone->draw_entry_hold_until)
         ozone->animations.list_alpha = 1.0f;
   }
   if (animate && ozone->animations.list_alpha != 0.0f)
   {
      ozone->animations.list_alpha = 0.0f;

      entry.cb                     = ozone_animation_end;
      entry.duration               = covers ? ANIMATION_PUSH_ENTRY_DURATION
                                            : ANIMATION_PUSH_ENTRY_DURATION / 2;
      entry.easing_enum            = OZONE_EASING_ALPHA_IN;
      entry.subject                = &ozone->animations.list_alpha;
      entry.tag                    = (uintptr_t)&ozone->animations.list_alpha;
      entry.target_value           = 1.0f;
      entry.userdata               = ozone;

      gfx_animation_push(&entry);
   }
   else
      ozone_animation_end(ozone);
}

static void ozone_populate_entries(
      void *data,
      const char *path,
      const char *label,
      unsigned k)
{
   settings_t *settings                 = config_get_ptr();
   int new_depth                        = 0;
   bool was_db_manager_list             = false;
   bool want_thumbnail_bar              = false;
   bool fs_thumbnails_available         = false;
   bool animate                         = false;
   struct menu_state *menu_st           = menu_state_get_ptr();
   menu_list_t *menu_list               = menu_st->entries.list;
   bool ozone_collapse_sidebar          = settings->bools.ozone_collapse_sidebar;
   ozone_handle_t *ozone                = (ozone_handle_t*) data;

   if (!ozone)
      return;

#ifdef HAVE_GFX_WIDGETS
   ozone->views_edit.mode = 0;
#endif
#ifdef HAVE_OVERLAY
   {
      unsigned cell;
      /* Opening the library from Overlays can carry a pending copy
       * or assignment. Clear it when leaving that picker. */
      unsigned assignment = ozone_assignment_picker();
      if (assignment || ozone_template_picker())
      {
         ozone->layout_assign = assignment;
         ozone->layout_template = !assignment;
      }
      else if (!ozone_overlay_picker())
      {
         ozone->layout_template = false;
         ozone->layout_assign = 0;
      }
      for (cell = 0; cell < ARRAY_SIZE(ozone->pad_previews); cell++)
         ozone->pad_previews[cell].key = 0;
   }
#endif
   if (ozone->dropdown.depth)
   {
      if (MENU_LIST_GET(menu_list, 0)->size == ozone->dropdown.depth
            && MENU_LIST_GET_SELECTION(menu_list, 0)->size)
         return;
      ozone->dropdown.depth = 0;
      ozone->flags &= ~OZONE_FLAG_DRAW_OLD_LIST;
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   }

   ozone->home.active = false;
   if (!ozone->home.return_depth)
      ozone_home_clear(&ozone->home);
   if (ozone->core_icons_pending)
   {
      uint32_t *scratch = NULL;
      ozone_bind_core_icons(ozone, MENU_LIST_GET_SELECTION(menu_list, 0), &scratch);
      free(scratch);
      ozone->core_icons_pending = false;
   }

   /* A replacement list may have exactly the previous visible range. */
   ozone->cover_load_visible = true;
   ozone->more_open = false;
   ozone->more_count = 0;

   ozone->show_playlist_tabs            = settings->bools.menu_content_show_playlist_tabs;
   ozone->show_sidebar                  = settings->bools.ozone_show_sidebar;

   if ((menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE) > 0)
   {
      menu_st->flags                 &=  ~MENU_ST_FLAG_PREVENT_POPULATE;
      /* Staged rows replace the list without per-row insertions. */
      ozone->flags                   |=   OZONE_FLAG_NEED_COMPUTE;
      ozone_selection_changed(ozone, false);

      /* Refresh title for search terms */
      ozone_set_header(ozone);

      /* Handle playlist searches
       * (Ozone is a fickle beast...) */
      if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
      {
         menu_search_terms_t *menu_search_terms = menu_entries_search_get_terms();
         size_t num_search_terms                = menu_search_terms
               ? menu_search_terms->size
               : 0;

         if (ozone->num_search_terms_old != num_search_terms)
         {
            /* Refresh thumbnails */
            ozone_unload_thumbnail_textures(ozone);

            if (   gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
                || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
            {
               ozone_set_thumbnail_content(ozone, "");
               ozone_update_thumbnail_image(ozone);
            }

            /* Returning from an empty search restores the shared search
             * selection without applying the per-tab remembered one. */
            if (num_search_terms < ozone->num_search_terms_old
                  && (ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST)
                  && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
            {
               menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_list, 0);
               if (list && list->size && list->list[0].type == FILE_TYPE_RPL_ENTRY)
               {
                  ozone->flags &= ~OZONE_FLAG_EMPTY_PLAYLIST;
                  ozone_leave_sidebar(ozone, ozone_collapse_sidebar,
                        (uintptr_t)&ozone->animations.cursor_alpha,
                        MENU_REMEMBER_SELECTION_OFF);
                  ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
               }
            }

            /* If we are currently inside an empty
             * playlist, return to the sidebar */
            if (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
            {
               menu_rows_t *list       = MENU_LIST_GET_SELECTION(menu_list, 0);
               uintptr_t animation_tag = (uintptr_t)&ozone->animations.cursor_alpha;
               bool goto_sidebar       = false;

               if (!list || (list->size < 1))
                  goto_sidebar         = true;
               else if ((list->list[0].type != FILE_TYPE_RPL_ENTRY))
                  goto_sidebar         = true;

               if (goto_sidebar)
               {
                  gfx_animation_kill_by_tag(&animation_tag);
                  ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST;
                  ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, animation_tag);
               }
            }

            ozone->num_search_terms_old = num_search_terms;
         }
      }
      return;
   }

   ozone->flags               |=  OZONE_FLAG_NEED_COMPUTE;
   ozone->flags               &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;
   /* A different list needs its scroll derived from the selection,
    * whatever an earlier transition asked for. */
   ozone->preserve_scroll_on_compute = false;

   if (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
      ozone->flags            |=  OZONE_FLAG_WAS_QUICK_MENU;
   else
      ozone->flags            &= ~OZONE_FLAG_WAS_QUICK_MENU;

   ozone->first_onscreen_entry = 0;
   ozone->last_onscreen_entry  = 0;

   new_depth                   = (int)ozone_list_get_size(ozone, MENU_LIST_PLAIN);
   was_db_manager_list         = (ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST)
                                 && new_depth > ozone->depth;

   animate                     = new_depth != ozone->depth;

   if (new_depth <= ozone->depth)
      ozone->flags            |=  OZONE_FLAG_FADE_DIRECTION;
   else
      ozone->flags            &= ~OZONE_FLAG_FADE_DIRECTION;
   if (ozone->home.panes.width || (ozone->home.panes.count && new_depth == 3))
   {
      ozone->flags2 |= OZONE_FLAG2_BLOCK_ANIMATION;
      ozone->sidebar_offset = -ozone->dimensions_sidebar_width;
   }
   ozone->depth                = new_depth;
   if (ozone->home.panes.count && (new_depth < 2 || ozone->home.classic
         || settings->uints.menu_ozone_main_menu_layout || ozone->categories_selection_ptr
         || !string_is_equal(MENU_LIST_GET(menu_list, 0)->list[1].label,
               MENU_ENUM_LABEL_SETTINGS_STR)))
      ozone->home.panes.count = 0;
   ozone->home.panes.width = new_depth == 3 && ozone->home.panes.count
         && !menu_settings_search_active() && !menu_entries_search_get_terms()
         ? ozone_settings_pane_width(ozone, ozone->last_dims) : 0;
   if (ozone->home.panes.width)
      ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
   else
   {
      ozone->home.panes.pressed = ozone->home.panes.coasting = false;
      ozone->home.panes.controls_pressed = ozone->home.panes.suppress_release = false;
   }

   if (!strcmp(label, MENU_ENUM_LABEL_DEFERRED_DATABASE_MANAGER_LIST_STR))
      ozone->flags            |=  OZONE_FLAG_IS_DB_MANAGER_LIST;
   else
      ozone->flags            &= ~OZONE_FLAG_IS_DB_MANAGER_LIST;

#if defined(HAVE_LIBRETRODB)
   if (     !strcmp(label, MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR)
         || !strcmp(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR)
         || ozone_get_horizontal_selection_type(ozone) == MENU_EXPLORE_TAB)
      ozone->flags |=  OZONE_FLAG_IS_EXPLORE_LIST;
   else
      ozone->flags &= ~OZONE_FLAG_IS_EXPLORE_LIST;
#endif

   ozone->shader_parameters = string_is_equal(label,
         MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS_STR);
   if (!ozone->shader_parameters)
      ozone->game_preview = false;

   if (     string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR))
      ozone->flags |=  OZONE_FLAG_IS_FILE_LIST;
   else
      ozone->flags &= ~OZONE_FLAG_IS_FILE_LIST;

   if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_CONTENT_SETTINGS_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_SAVESTATE_LIST_STR))
      ozone->flags2 |=  OZONE_FLAG2_IS_QUICK_MENU;
   else
      ozone->flags2 &= ~OZONE_FLAG2_IS_QUICK_MENU;

   if (     string_is_equal(label, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR))
      ozone->flags |=  OZONE_FLAG_IS_CONTENTLESS_CORES;
   else
      ozone->flags &= ~OZONE_FLAG_IS_CONTENTLESS_CORES;

   if (     string_to_unsigned(path) == MENU_ENUM_LABEL_STATE_SLOT
         || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR))
      ozone->flags |=  OZONE_FLAG_IS_STATE_SLOT;
   else
      ozone->flags &= ~OZONE_FLAG_IS_STATE_SLOT;

   if (ozone_is_playlist(ozone, true))
      ozone->flags |=  OZONE_FLAG_IS_PLAYLIST;
   else
      ozone->flags &= ~OZONE_FLAG_IS_PLAYLIST;

   if (     !(ozone->flags & OZONE_FLAG_IS_PLAYLIST)
         && string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
      ozone->flags2 |=  OZONE_FLAG2_IS_PLAYLISTS_TAB;
   else
      ozone->flags2 &= ~OZONE_FLAG2_IS_PLAYLISTS_TAB;

   if (was_db_manager_list)
      ozone->flags |= OZONE_FLAG_IS_DB_MANAGER_LIST
                    | OZONE_FLAG_SKIP_THUMBNAIL_RESET;

#if defined(HAVE_LIBRETRODB)
   if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
   {
      if (menu_entries_explore_is_quick_menu())
      {
         ozone->flags2 |=  OZONE_FLAG2_IS_QUICK_MENU;
         ozone->flags  &= ~OZONE_FLAG_IS_EXPLORE_LIST;
      }
   }
#endif

   ozone_set_header(ozone);

   /* Refresh sidebar after enabling it and returning from Appearance menu */
   if (     ozone->show_sidebar
         && ozone->depth == 1
         && ozone->dimensions_sidebar_width == 0
         && ozone->categories_selection_ptr == 0)
      ozone_refresh_sidebars(ozone, ozone_collapse_sidebar, VIDEO_SCALE_H(ozone->last_dims));

   if (ozone->reduce_motion || !settings->bools.menu_horizontal_animation)
      ozone->flags2 |= OZONE_FLAG2_BLOCK_ANIMATION;

   if (animate)
      if (ozone->categories_selection_ptr == ozone->categories_active_idx_old)
         ozone_list_open(ozone, ozone_collapse_sidebar,
               (  !(ozone->flags & OZONE_FLAG_FIRST_FRAME)
               && !(ozone->flags2 & OZONE_FLAG2_BLOCK_ANIMATION)));

   ozone->flags2 &= ~OZONE_FLAG2_BLOCK_ANIMATION;

   if (ozone->home.panes.width)
      ozone->sidebar_offset = ozone->home.panes.width - ozone->dimensions_sidebar_width;

   /* Reset savestate thumbnails always */
   ozone_update_savestate_thumbnail_path(ozone, (unsigned)menu_st->selection_ptr);
   ozone_update_savestate_thumbnail_image(ozone);

   /* Thumbnails
    * > Note: Leave current thumbnails loaded when
    *   opening the quick menu - allows proper fade
    *   out of the fullscreen thumbnail viewer
    * > Do not reset thumbnail when returning from quick menu */
   if (     (!(ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU))
         &&   (ozone->flags  & OZONE_FLAG_WAS_QUICK_MENU)
         && (!(ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
         && (  gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
         ||    gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
         && (  ozone->thumbnails.left.status  == GFX_THUMBNAIL_STATUS_AVAILABLE
         ||    ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         ||    ozone->thumbnails.left.status  == GFX_THUMBNAIL_STATUS_MISSING
         ||    ozone->thumbnails.right.status == GFX_THUMBNAIL_STATUS_MISSING))
      ozone->flags |= OZONE_FLAG_SKIP_THUMBNAIL_RESET;

   /* Always allow thumbnail reset in Information page */
   if (!strcmp(label, MENU_ENUM_LABEL_INFORMATION_STR))
      ozone->flags &= ~OZONE_FLAG_SKIP_THUMBNAIL_RESET;

   if (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
   {
      if (menu_is_running_quick_menu())
      {
         ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR
                         | OZONE_FLAG_SKIP_THUMBNAIL_RESET);
         ozone_update_savestate_thumbnail_path(ozone, (unsigned)menu_st->selection_ptr);
         ozone_update_savestate_thumbnail_image(ozone);
      }
      else if (   gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
               || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
      {
         ozone->flags |=  (OZONE_FLAG_WANT_THUMBNAIL_BAR
                         | OZONE_FLAG_SKIP_THUMBNAIL_RESET);
         ozone_update_thumbnail_image(ozone);
      }
   }
   else if (ozone->flags & OZONE_FLAG_IS_STATE_SLOT)
      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR;
   else if (ozone->flags & OZONE_FLAG_IS_EXPLORE_LIST)
   {
      ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
      ozone_set_thumbnail_content(ozone, "");
      ozone_update_thumbnail_image(ozone);
   }
   else if ((!(ozone->flags & OZONE_FLAG_IS_STATE_SLOT))
         && (!(ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET)))
   {
      if ((ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST) && (ozone->depth == 4))
         ozone->flags |= OZONE_FLAG_SKIP_THUMBNAIL_RESET;

      if (!(ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET)
            && !menu_media_controls_settings_active(&ozone->media))
         ozone_unload_thumbnail_textures(ozone);

      if (   gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
          || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
      {
         if (    (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
             || ((ozone->flags & OZONE_FLAG_IS_DB_MANAGER_LIST) && (ozone->depth >= 4)))
         {
            ozone_set_thumbnail_content(ozone, "");
            ozone_update_thumbnail_image(ozone);
         }
         else if (ozone->flags & OZONE_FLAG_IS_FILE_LIST)
         {
            menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_list, 0);
            size_t selection = menu_st->selection_ptr;
            /* An archive has no parent row. Its initial selection may
             * already be an image, before any navigation callback. */
            if (list && selection < list->size
                  && (list->list[selection].type == FILE_TYPE_IMAGEVIEWER
                   || list->list[selection].type == FILE_TYPE_IMAGE))
            {
               ozone_set_thumbnail_content(ozone, "imageviewer");
               if (ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)
                  ozone_update_thumbnail_image(ozone);
            }
            else
               ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
         }
      }
   }

   if (     (ozone->flags & OZONE_FLAG_SKIP_THUMBNAIL_RESET)
         && (     gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
               || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR;

   switch (ozone_selected_system_tab(ozone))
   {
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case OZONE_SYSTEM_TAB_VIDEO:
#endif
      case OZONE_SYSTEM_TAB_MUSIC:
         if (ozone->categories_selection_ptr <= ozone->system_tab_end)
            ozone->flags &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR
                            | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE);
         break;
   }

   /* Fullscreen thumbnails are only available on
    * playlists, database manager lists, file lists
    * and savestate slots */
   if (
            (   (ozone->flags  & OZONE_FLAG_WANT_THUMBNAIL_BAR))
         && (   (ozone->flags  & OZONE_FLAG_IS_PLAYLIST)
            || ((ozone->flags  & OZONE_FLAG_IS_DB_MANAGER_LIST) && (ozone->depth >= 4))
            ||  (ozone->flags  & OZONE_FLAG_IS_EXPLORE_LIST)
            ||  (ozone->flags  & OZONE_FLAG_IS_FILE_LIST)
            ||  (ozone->flags  & OZONE_FLAG_IS_STATE_SLOT)
            ||  (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
            )
      )
      ozone->flags |=  OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
   else
      ozone->flags &= ~OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;

   if (ozone->media.settings_open)
      ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;

   fs_thumbnails_available = (ozone->flags & OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE) ? true : false;
   want_thumbnail_bar      = (ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR) ? true : false;

   if (fs_thumbnails_available != want_thumbnail_bar)
   {
      if (fs_thumbnails_available)
         ozone->flags |=  OZONE_FLAG_WANT_THUMBNAIL_BAR;
      else
         ozone->flags &= ~OZONE_FLAG_WANT_THUMBNAIL_BAR;
   }
}

static void ozone_player_toggle(ozone_handle_t *ozone, bool menu_on)
{
#ifdef HAVE_GFX_WIDGETS
   ozone->views_edit.mode = 0;
   ozone->player.game_repeat_button = 0;
   ozone->player.game_buttons = 0;
   ozone->player.game_toggle = false;
   if (menu_on)
   {
      if (retro_atomic_load_acquire_int(&ozone_side_controls))
         ozone->player.focus = 0;
      ozone_side_set_layout(0);
   }
   else if (ozone->player.active && runloop_content_loaded()
         && !runloop_is_content_switching())
   {
      ozone->player.focus = 0;
      ozone->player.pressed = 0;
      ozone_side_set_layout(ozone_game_layout(config_get_ptr()));
   }
   else
#endif
   if (!menu_on)
      ozone_player_stop(ozone);
}

static void ozone_toggle(void *userdata, bool menu_on)
{
   bool ozone_collapse_sidebar = config_get_ptr()->bools.ozone_collapse_sidebar;
   struct menu_state *menu_st  = menu_state_get_ptr();
   ozone_handle_t *ozone       = (ozone_handle_t*)userdata;

   if (!ozone)
      return;

   ozone->more_open = false;
   ozone->more_count = 0;

   ozone_player_toggle(ozone, menu_on);

   /* Resuming from an open grid does not dispatch a playlist entry.
    * Keep its catalog and selection just as for a launch from a tile.
    * Rebuilding by index can select another game after History moves
    * the running game to the front. */
   if (!menu_on && ozone->home.active && ozone->home.grid &&
         !ozone->home.return_depth && ozone_home_root(ozone) &&
         runloop_content_loaded() && !runloop_is_content_switching())
   {
      ozone->home.pending_tab = ozone->categories_selection_ptr;
      ozone->home.return_depth = 2;
      ozone->home.context.count = 0;
   }
   ozone->home.active = false;
   ozone_home_cancel_pending(&ozone->home);
   ozone_home_suspend(&ozone->home);
   if (menu_on && ozone->omarchy_active)
      ozone_omarchy_reload();

   /* Reset */
   ozone->animations.list_alpha    = 1.0f;
   ozone->animations.alpha         = 1.0f;

   /* Have to reset this, otherwise savestate
    * thumbnail won't update after selecting
    * 'save state' option */
   if (ozone->flags2 & OZONE_FLAG2_IS_QUICK_MENU)
   {
      ozone->flags              &= ~(OZONE_FLAG_WANT_THUMBNAIL_BAR
                                   | OZONE_FLAG_SKIP_THUMBNAIL_RESET);
      gfx_thumbnail_reset(&ozone->thumbnails.savestate);
      ozone_update_savestate_thumbnail_path(ozone, (unsigned)menu_st->selection_ptr);
      ozone_update_savestate_thumbnail_image(ozone);
   }

   if (MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      menu_st->flags                 &=  ~MENU_ST_FLAG_PREVENT_POPULATE;
   else
      menu_st->flags                 |=   MENU_ST_FLAG_PREVENT_POPULATE;

   if (ozone->depth == 1)
   {
      ozone->flags                   |= OZONE_FLAG_DRAW_SIDEBAR;
      ozone->sidebar_offset           = 0.0f;
   }

   ozone_sidebar_update_collapse(ozone, ozone_collapse_sidebar, false);
}

static bool ozone_menu_init_list(void *data)
{
   menu_displaylist_info_t info;

   settings_t *settings         = config_get_ptr();
   struct menu_state *menu_st   = menu_state_get_ptr();
   menu_list_t *menu_list       = menu_st->entries.list;
   menu_rows_t *menu_stack      = MENU_LIST_GET(menu_list, 0);
   menu_rows_t *selection_buf   = MENU_LIST_GET_SELECTION(menu_list, 0);

   menu_displaylist_info_init(&info);

   info.label                   = strdup(MENU_ENUM_LABEL_MAIN_MENU_STR);
   info.type_default            = FILE_TYPE_PLAIN;
   info.enum_idx                = MENU_ENUM_LABEL_MAIN_MENU;

   menu_entries_append(menu_stack,
         info.path,
         info.label,
         MENU_ENUM_LABEL_MAIN_MENU,
         info.type,
         info.flags,
         0,
         NULL);

   info.list                    = selection_buf;

   if (!menu_displaylist_ctl(DISPLAYLIST_MAIN_MENU, &info, settings))
      goto error;

   info.flags |= MD_FLAG_NEED_PUSH;

   if (!menu_displaylist_process(&info))
      goto error;

   menu_displaylist_info_free(&info);
   return true;

error:
   menu_displaylist_info_free(&info);
   return false;
}

static void ozone_list_insert(void *userdata,
      menu_rows_t *list,
      const char *path,
      const char *fullpath,
      const char *label,
      size_t list_size,
      unsigned type)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   ozone_node_t *node    = NULL;
   int i                 = (int)list_size;

   if (!ozone || !list)
      return;

   if (menu_core_art_row(type))
      ozone->core_icons_pending = true;
   ozone->more_open = false;
   ozone->more_count = 0;

   if (list != MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0))
      ozone->flags      |= OZONE_FLAG_NEED_COMPUTE;

   if (!(node = (ozone_node_t*)list->list[i].userdata))
   {
      if (!(node = ozone_alloc_node()))
         return;
   }

   if (fullpath && *fullpath)
   {
      if (node->fullpath)
         menu_str_unref(node->fullpath);

      node->fullpath      = menu_str_ref(fullpath);
   }

   list->userdata_free    = ozone_free_node_cb;
   list->list[i].userdata = node;
}

/* Clicks, touch and drops must hit the same fitted image. Only a drop
 * can target an empty slot. */
static int ozone_sidebar_image(ozone_handle_t *ozone,
      const struct menu_file_drop *drop, bool open)
{
   gfx_thumbnail_path_data_t *path = menu_state_get_ptr()->thumbnail_path_data;
   unsigned padding = ozone->dimensions.sidebar_entry_icon_padding;
   int w = ozone->dimensions.thumbnail_bar_width - 3 * padding;
   int h = (VIDEO_SCALE_H(ozone->last_dims) - (int)ozone->dimensions.header_height
         - ozone->dimensions.spacer_2px - ozone->dimensions.footer_height
         - 3 * (int)padding) / 2;
   int x = VIDEO_SCALE_W(ozone->last_dims) - (int)ozone->animations.thumbnail_bar_position + padding;
   int y = ozone->dimensions.header_height + ozone->dimensions.spacer_1px + padding;
   bool right;
   unsigned i;
   if (!path || !ozone->show_thumbnail_bar || w <= 0 || h <= 0
         || !(ozone->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)
         || ozone->flags & (OZONE_FLAG_IS_STATE_SLOT | OZONE_FLAG_SHOW_SCREENSAVER)
         || ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS | OZONE_FLAG2_SELECTION_CORE_IS_VIEWER)
         || menu_media_view(&ozone->media)->settings_preview || menu_input_dialog_get_display_kb()
         || ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_AVAILABLE
         || ozone->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_PENDING)
      return -1;
   /* With neither image present the sidebar shows one placeholder
    * above the metadata. It represents the primary enabled slot. */
   if ((ozone->flags & OZONE_FLAG_NO_THUMBNAIL_AVAILABLE)
         && !ozone_uses_cover_details(ozone)
         && drop->x >= x && drop->x < x + w && drop->y >= y && drop->y < y + h)
   {
      enum gfx_thumbnail_id id = gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_RIGHT)
            ? GFX_THUMBNAIL_RIGHT : GFX_THUMBNAIL_LEFT;
      if (open)
         return -1;
      if (gfx_thumbnail_is_enabled(path, id) && gfx_thumbnail_update_path(path, id)
            && menu_thumbnail_replace(drop, id == GFX_THUMBNAIL_RIGHT
               ? path->right_path : path->left_path, path))
         ozone_refresh_thumbnail_image(ozone, path->playlist_index, MENU_THUMBNAIL_REFRESH_CONTENT);
      return 0;
   }
   right = !ozone_uses_cover_details(ozone)
         && ozone->thumbnails.right.status != GFX_THUMBNAIL_STATUS_MISSING
         && gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_RIGHT);
   for (i = 0; i < 2; i++)
   {
      gfx_thumbnail_t *thumb = i ? &ozone->thumbnails.left : &ozone->thumbnails.right;
      enum gfx_thumbnail_alignment align;
      bool bottom = i && right;
      if ((!i && !right) || (i && !gfx_thumbnail_is_enabled(path, GFX_THUMBNAIL_LEFT))
            || thumb->status != GFX_THUMBNAIL_STATUS_AVAILABLE || thumb->alpha <= 0.0f
            || (bottom && ozone->animations.left_thumbnail_alpha <= 0.0f))
         continue;
      align = config_get_ptr()->bools.menu_thumbnail_background_enable
            ? GFX_THUMBNAIL_ALIGN_CENTRE
            : (bottom ? GFX_THUMBNAIL_ALIGN_TOP : GFX_THUMBNAIL_ALIGN_BOTTOM);
      if (menu_drop_hits_thumbnail(drop, thumb, x, y + (bottom ? h + padding : 0),
               VIDEO_SCALE_PACK(w, h), align))
      {
         if (open)
         {
            ozone_show_fullscreen_thumbnails(ozone);
            ozone->media.artwork = thumb;
            return 0;
         }
         if (gfx_thumbnail_update_path(path, i ? GFX_THUMBNAIL_LEFT : GFX_THUMBNAIL_RIGHT)
               && menu_thumbnail_replace(drop, i ? path->left_path : path->right_path, path))
            ozone_refresh_thumbnail_image(ozone, path->playlist_index, MENU_THUMBNAIL_REFRESH_CONTENT);
         return 0;
      }
   }
   return -1;
}

static bool ozone_hits_row_cover(ozone_handle_t *ozone, menu_rows_t *list,
      size_t idx, unsigned x, unsigned y, bool drop)
{
   struct menu_file_drop point = {0};
   ozone_node_t *node = (ozone_node_t*)list->list[idx].userdata;
   int pad = ozone->dimensions.entry_icon_padding;
   int margin = ozone_get_entries_padding(ozone);
   int left = ozone->dimensions_sidebar_width + ozone->sidebar_offset + margin;
   int width = (int)VIDEO_SCALE_W(ozone->last_dims) - left - margin
         - ozone->animations.thumbnail_bar_position;
   int box = VIDEO_PX(120 * ozone->last_scale_factor);
   int height;
   float top;
   if (!node || !node->cover || idx < ozone->cover_first || idx >= ozone->cover_end
         || width <= pad * 3 || !ozone->cover_row_height
         || (!drop && node->cover->image.status != GFX_THUMBNAIL_STATUS_AVAILABLE))
      return false;
   height = OZONE_NODE_HEIGHT(node) - ozone->dimensions.entry_spacing - 2 * pad;
   top = ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical
         + ozone->dimensions.spacer_1px + node->position_y + ozone->animations.scroll_y;
   if (drop)
      return (int)x >= left + pad && (int)x < left + pad + MIN(box, width / 3)
            && y >= top + pad && y < top + pad + height;
   point.x = x;
   point.y = y;
   return height > 0 && menu_drop_hits_thumbnail(&point, &node->cover->image,
         left + pad, top + pad, VIDEO_SCALE_PACK(MIN(box, width / 3), height),
         GFX_THUMBNAIL_ALIGN_CENTRE);
}

static int ozone_home_replace_art(ozone_handle_t *ozone,
      const struct menu_file_drop *drop)
{
   ozone_home_t *h = &ozone->home;
   playlist_t *pl = g_defaults.content_history;
   char dst[PATH_MAX_LENGTH];
   int hit;
   if (!h->active || !ozone_home_root(ozone) || ozone->more_open
         || menu_input_dialog_get_display_kb()
         || (ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
         || (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         || (h->grid && (h->browser.popup || h->browser.lists)))
      return -1;
   if (drop)
      hit = ozone_home_hit(h, drop->x, drop->y);
   else if (!h->lower && !(h->grid && h->browser.focus))
      hit = (int)h->tile;
   else
      return -1;
   if (h->grid && h->catalog && h->catalog->view)
      pl = h->catalog->view;
   if (hit < 0 || (unsigned)hit >= h->count || h->tiles[hit].id != OZ_HOME_RECENT
         || !ozone_home_art_path(pl, h->tiles[hit].index, dst))
      return -1;
   if (menu_home_cover_replace(drop, dst))
      ozone_home_clear_covers(h);
   return 0;
}

static int ozone_drop_row_cover(ozone_handle_t *ozone,
      const struct menu_file_drop *drop)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *list;
   playlist_t *playlist = playlist_get_cached();
   size_t i;
   if (!ozone->cover_list || !ozone->cover_path || !playlist || !menu->entries.list
         || ozone->more_open || menu_input_dialog_get_display_kb()
         || ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER
         || ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
         || drop->y < (int)ozone->dimensions.header_height
         || drop->y >= (int)VIDEO_SCALE_H(ozone->last_dims) - (int)ozone->dimensions.footer_height)
      return -1;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   for (i = ozone->cover_first; list && i < ozone->cover_end && i < list->size; i++)
      if (ozone_hits_row_cover(ozone, list, i, drop->x, drop->y, true))
      {
         gfx_thumbnail_path_data_t *path = ozone->cover_path;
         if (gfx_thumbnail_set_content_playlist(path, playlist, list->list[i].entry_idx)
               && gfx_thumbnail_update_path(path, GFX_THUMBNAIL_RIGHT)
               && menu_thumbnail_replace(drop, path->right_path, path))
            ozone_refresh_thumbnail_image(ozone, menu->selection_ptr, MENU_THUMBNAIL_REFRESH_CONTENT);
         return 0;
      }
   return -1;
}

/* Home items carry the index of the underlying main menu row.
 * Recent games and the dock have their own focus and hit boxes. */
static size_t ozone_home_load_content_index(ozone_handle_t *ozone,
      const struct menu_drop_row *row)
{
   ozone_home_t *h = &ozone->home;
   const ozone_home_item_t *item;
   int hit;
   if (!ozone_home_root(ozone) || h->grid || ozone->more_open
         || (ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER)
         || (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS))
      return SIZE_MAX;
   hit = row ? ozone_home_hit(h, row->x, row->y)
             : (int)(h->lower ? h->count + h->button : h->tile);
   if (hit < 0 || (unsigned)hit >= h->count + h->shortcuts)
      return SIZE_MAX;
   item = (unsigned)hit < h->count ? &h->tiles[hit] : &h->dock[hit - h->count];
   return item->id == OZ_HOME_LOAD ? item->index : SIZE_MAX;
}

static int ozone_environ_cb(enum menu_environ_cb type, void *data, void *userdata)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;

   if (!ozone)
      return -1;

   switch (type)
   {
      case MENU_ENVIRON_HOME_LOAD_CONTENT_INDEX:
         if (!ozone->home.active)
            return -1;
         *(size_t*)data = ozone_home_load_content_index(ozone, NULL);
         return 0;
      case MENU_ENVIRON_DROP_HIT_ENTRY:
         {
            const struct menu_drop_row *row = (const struct menu_drop_row*)data;
            ozone_node_t *node = (ozone_node_t*)row->node;
            float pad = (ozone->depth == 1 || ozone->home.panes.width)
                  ? ozone->dimensions.entry_padding_horizontal_half
                  : ozone->dimensions.entry_padding_horizontal_full;
            float x = ozone->dimensions_sidebar_width + ozone->sidebar_offset + pad;
            float y;
            if (ozone->home.active)
               return row->index == ozone_home_load_content_index(ozone, row) ? 0 : -1;
            if (!node || ozone->flags & OZONE_FLAG_SHOW_SCREENSAVER
                  || ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
               return -1;
            y = ozone->dimensions.header_height + ozone->dimensions.spacer_1px
                  + ozone->dimensions.entry_padding_vertical + ozone->animations.scroll_y + node->position_y;
            return row->x > x && row->x < VIDEO_SCALE_W(ozone->last_dims) - pad - ozone->animations.thumbnail_bar_position
                  && row->y > ozone->dimensions.header_height
                  && row->y < (int)VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height
                  && row->y > y && row->y < y + OZONE_NODE_HEIGHT(node) ? 0 : -1;
         }
      case MENU_ENVIRON_PASTE_HOME_COVER:
         return ozone_home_replace_art(ozone, NULL);
      case MENU_ENVIRON_DROP_COVER_URL:
      case MENU_ENVIRON_DROP_THUMBNAIL:
         if (ozone->home.active)
            return ozone_home_replace_art(ozone, (const struct menu_file_drop*)data);
         if (type == MENU_ENVIRON_DROP_COVER_URL)
            return ozone_drop_row_cover(ozone, (const struct menu_file_drop*)data);
         if (!ozone_drop_row_cover(ozone, (const struct menu_file_drop*)data))
            return 0;
         return ozone_sidebar_image(ozone, (const struct menu_file_drop*)data, false);
      case MENU_ENVIRON_HAS_HTTP_MOVIE:
         return gfx_thumbnail_has_file(&ozone->thumbnails.left, (const char*)data)
               && ozone->thumbnails.left.http_movie ? 0 : -1;
#ifdef HAVE_AUDIOMIXER
      case MENU_ENVIRON_OPEN_MUSIC:
#endif
      case MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE:
#ifdef HAVE_NETWORKING
      case MENU_ENVIRON_OPEN_HTTP_MOVIE:
         if (type == MENU_ENVIRON_OPEN_HTTP_MOVIE)
         {
            if (!gfx_thumbnail_request_http_movie((const char*)data, &ozone->thumbnails.left))
               return -1;
         }
         else
#endif
#ifdef HAVE_AUDIOMIXER
         if (type == MENU_ENVIRON_OPEN_MUSIC)
         {
            if (!gfx_thumbnail_request_music_file((const char*)data, &ozone->thumbnails.left))
               return -1;
         }
         else
#endif
         if (!gfx_thumbnail_show_image(&ozone->thumbnails.left,
                  (struct texture_image*)data))
            return -1;
         gfx_thumbnail_reset(&ozone->thumbnails.right);
         ozone->flags |= OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
         ozone_show_fullscreen_thumbnails(ozone);
         strlcpy(ozone->fullscreen_thumbnail_label, type != MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE
               ? path_basename((const char*)data) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE),
               sizeof(ozone->fullscreen_thumbnail_label));
         return 0;
      case MENU_ENVIRON_OPEN_DVD:
         ozone->flags |= OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
         ozone_show_fullscreen_thumbnails(ozone);
         if (!menu_media_open_dvd_file(&ozone->thumbnails.left,
                  &ozone->thumbnails.right, (const char*)data)) return -1;
         strlcpy(ozone->fullscreen_thumbnail_label, "DVD",
               sizeof(ozone->fullscreen_thumbnail_label));
         return 0;
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      case MENU_ENVIRON_COPY_VIEWER_IMAGE:
         return menu_media_copy_thumbnail(&ozone->media, (const struct texture_image*)data) ? 0 : -1;
#endif
      case MENU_ENVIRON_QUERY_FULLSCREEN_THUMBNAILS:
         return (ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS)) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_PRESET_APPLIED:
         return menu_media_controls_preset_applied(&ozone->media) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_SHADERS:
         return menu_media_controls_toggle_shaders(&ozone->media) ? 0 : -1;
      case MENU_ENVIRON_ENABLE_MOUSE_CURSOR:
         ozone->flags |=  OZONE_FLAG_SHOW_CURSOR;
         break;
      case MENU_ENVIRON_DISABLE_MOUSE_CURSOR:
         ozone->flags &= ~OZONE_FLAG_SHOW_CURSOR;
         break;
      case MENU_ENVIRON_RESET_HORIZONTAL_LIST:
         ozone_refresh_system_tabs_list(ozone);
         ozone_refresh_horizontal_list(ozone, config_get_ptr());
         break;
      case MENU_ENVIRON_ENABLE_SCREENSAVER:
         ozone->flags |=  OZONE_FLAG_SHOW_SCREENSAVER;
         break;
      case MENU_ENVIRON_DISABLE_SCREENSAVER:
         ozone->flags &= ~OZONE_FLAG_SHOW_SCREENSAVER;
         break;
      default:
         return -1;
   }

   return 0;
}

static int ozone_deferred_push_content_actions(menu_displaylist_info_t *info)
{
   settings_t *settings         = config_get_ptr();
   if (!menu_displaylist_ctl(DISPLAYLIST_HORIZONTAL_CONTENT_ACTIONS, info, settings))
      return -1;
   menu_displaylist_process(info);
   menu_displaylist_info_free(info);
   return 0;
}

static int ozone_list_bind_init_compare_label(menu_file_list_cbs_t *cbs)
{
   if (cbs && cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_CONTENT_ACTIONS:
            cbs->action_deferred_push = ozone_deferred_push_content_actions;
            break;
         default:
            return -1;
      }
   }

   return 0;
}

static int ozone_list_bind_init(menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label,
      unsigned type,
      size_t idx)
{
   if (ozone_list_bind_init_compare_label(cbs) == 0)
      return 0;

   return -1;
}

static enum menu_action ozone_footer_action(
      ozone_handle_t *ozone, unsigned x)
{
   ozone_footer_label_t *labels[16];
   size_t i;

   labels[0]  = &ozone->footer_labels.ok;
   labels[1]  = &ozone->footer_labels.back;
   labels[2]  = &ozone->footer_labels.resume;
   labels[3]  = &ozone->footer_labels.search;
   labels[4]  = &ozone->footer_labels.cycle_thumbnails;
   labels[5]  = &ozone->footer_labels.random_select;
   labels[6]  = &ozone->footer_labels.clear_setting;
   labels[7]  = &ozone->footer_labels.delete_state;
   labels[8]  = &ozone->footer_labels.scan;
   labels[9]  = &ozone->footer_labels.combo_right;
   labels[10] = &ozone->footer_labels.combo_left;
   labels[11] = &ozone->footer_labels.reset_to_default;
   labels[12] = &ozone->footer_labels.help;
   labels[13] = &ozone->footer_labels.fullscreen_thumbnails;
   labels[14] = &ozone->footer_labels.manage;
   labels[15] = &ozone->footer_labels.metadata_override;

   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      ozone_footer_label_t *label = labels[i];
      int text_width = label->width;
      if (label == &ozone->footer_labels.reset_to_default && ozone->footer_labels.compact_reset)
         text_width = ozone->footer_labels.reset_short.width;
      if (label == &ozone->footer_labels.ok || label == &ozone->footer_labels.back)
         text_width = MIN(text_width, ozone->footer_labels.primary_width);
      if (label->show && x >= label->x
            && x <= label->x + ozone->footer_labels.text_offset + text_width)
         return (enum menu_action)label->action;
   }
   return MENU_ACTION_NOOP;
}

/* The pointer index survives a miss. Recheck the release against the
 * scrolled row before acting on the cached index. */
static bool ozone_entry_hit(const ozone_handle_t *ozone,
      const menu_rows_t *list, unsigned ptr, unsigned x, unsigned y)
{
   const ozone_node_t *node = (const ozone_node_t*)list->list[ptr].userdata;
   int padding = (ozone->depth == 1 || ozone->home.panes.width)
         ? ozone->dimensions.entry_padding_horizontal_half
         : ozone->dimensions.entry_padding_horizontal_full;
   float top;
   if (!node || x <= ozone->dimensions_sidebar_width + ozone->sidebar_offset + padding
         || x >= VIDEO_SCALE_W(ozone->last_dims) - ozone->animations.thumbnail_bar_position - padding)
      return false;
   top = ozone_entry_top(ozone, node);
   return y > top && y < top + OZONE_NODE_HEIGHT(node);
}

static int ozone_pointer_down(void *userdata, unsigned x, unsigned y,
      unsigned ptr, menu_file_list_cbs_t *cbs, struct menu_row_view *entry, unsigned action)
{
   ozone_handle_t *ozone = (ozone_handle_t*)userdata;
   menu_list_t *list = menu_state_get_ptr()->entries.list;
   menu_rows_t *rows;
   size_t i;

   if (!ozone)
      return -1;

   if (ozone_player_pointer(ozone, x, y, true, false))
      return 0;
   ozone->dropdown.captured = false;
   if (ozone->dropdown.depth)
   {
      ozone_dropdown_t *d = &ozone->dropdown;
      d->captured = true;
      d->pressed = ozone_dropdown_hit(d, x, y);
      d->drag_y = y;
      d->scrollbar = d->pressed != OZONE_ENTRY_NONE
            && d->visible < MENU_LIST_GET_SELECTION(list, 0)->size
            && (int)x >= d->x + d->width - 2 * MAX(1, ozone->dimensions.spacer_5px);
      d->dragged = d->scrollbar;
      if (d->scrollbar)
         ozone_dropdown_track(ozone, y);
      return 0;
   }
   if (ozone->classic_editor.open)
   {
      menu_main_editor_t *e = &ozone->classic_editor;
      e->press = menu_main_hit(e, x, y);
      e->arrow = menu_main_arrow(e, x);
      e->dragged = false;
      return 0;
   }
   if (ozone->home.context.count)
   {
      ozone_home_context_t *p = &ozone->home.context;
      p->press = ozone_home_context_hit(p, x, y);
      p->pressed_arrow = ozone_home_edit_arrow(p, x);
      if (p->press >= 0)
         p->selection = (unsigned)p->press;
      return 0;
   }
   ozone_home_cancel_pending(&ozone->home);
   if (ozone->home.dock_press_time || ozone->home.settings_fading_out)
      return 0;
   if (ozone_views_open(ozone) && !ozone->more_open
         && y >= (unsigned)ozone->dimensions.header_height
         && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height)
   {
      ozone->net_press = ozone_views_hit(ozone, x, y) + 1;
      return 0;
   }
   if (ozone_net_root(ozone) && !ozone->more_open)
   {
      ozone->net_press = ozone_net_hit(ozone, x, y) + 1;
      if (y >= (unsigned)ozone->dimensions.header_height
            && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height)
         return 0;
   }
   if (ozone->home.active && ozone_home_root(ozone)
         && (ozone->home.grid || y >= (unsigned)ozone->dimensions.header_height)
         && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height)
   {
      ozone_grid_t *b = &ozone->home.browser;
      ozone_home_t *h = &ozone->home;
      b->tracking = !h->grid
            ? h->count > h->columns && h->columns && (int)y >= h->top
               && (int)y < h->top + h->size
            : !b->popup
            && ((int)x >= b->source_w || (int)y < b->source_y)
            && (int)y >= ozone->home.top && (int)y < b->bottom;
      b->scrolling = false;
      /* A touch that stops a glide must not launch the tile underneath. */
      h->dragged = b->tracking && (h->grid
            ? b->destination != b->position : h->scroll != h->first);
      if (!h->grid && h->dragged)
         ozone_home_snap(h, 0.0f);
      b->drag_pixels = 0;
      b->sample_time = menu_driver_get_current_time();
      if (b->tracking)
      {
         b->velocity = 0;
         b->destination = b->position;
      }
      ozone->home.press = ozone_home_hit(&ozone->home, x, y);
      b->source_drag = h->grid && !b->popup && b->source_w &&
            h->press >= OZ_GRID_CHOICE;
      if (b->source_drag)
      {
         int height = b->source_h * (int)b->visible_sources;
         int thumb = ozone_source_thumb(b);
         int travel = height - thumb;
         int local = (int)y - b->source_y;
         int start = (int)(travel * b->source_pos / MAX(1, ozone_source_limit(b)));
         b->source_thumb = ozone_source_limit(b) && (int)x >= b->source_w - MAX(6, b->source_h / 5);
         h->dragged = b->source_thumb || fabsf(b->source_target - b->source_pos) > 0.02f;
         if (b->source_thumb && travel > 0 && (local < start || local >= start + thumb))
         {
            float pos = (local - thumb / 2) * (float)ozone_source_limit(b) / travel;
            b->source_pos = MAX(0.0f, MIN((float)ozone_source_limit(b), pos));
         }
         b->source_start = b->source_target = b->source_pos;
         b->source_speed = 0.0f;
      }
      ozone->home.press_pos = VIDEO_POS_PACK(x, y);
      return 0;
   }
   if (ozone->home.panes.width && !ozone->more_open)
   {
      ozone_settings_panes_t *p = &ozone->home.panes;
      p->suppress_release = false;
      p->pressed = (int)x < p->width && (int)y > ozone->dimensions.header_height
            && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height;
      p->controls_pressed = (int)x >= p->width && (int)y > ozone->dimensions.header_height
            && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height;
      p->last_y = y;
      p->dragged = p->coasting;
      p->coasting = false;
      if (p->pressed)
      {
         p->focus = true;
         return 0;
      }
   }
   ozone->touch_stopped_scroll = ozone->entries_coasting && !ozone->more_open
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && (int)y > ozone->dimensions.header_height
         && y < VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height
         && (int)x > ozone->dimensions_sidebar_width + ozone->sidebar_offset
         && (int)x < (int)VIDEO_SCALE_W(ozone->last_dims) - ozone->animations.thumbnail_bar_position;
   if (ozone->touch_stopped_scroll)
   {
      menu_state_get_ptr()->input_state.pointer.y_accel = 0.0f;
      ozone->pointer.y_accel = 0.0f;
   }

   ozone->search_press_node = 0;
   if (!list || !menu_settings_search_active() ||
       (int)y <= ozone->dimensions.header_height ||
       y >= VIDEO_SCALE_H(ozone->last_dims) - ozone->dimensions.footer_height)
      return 0;

   /* Touch hover can still refer to the previous row on pointer down.
    * Resolve the press before scrolling can move another row under it. */
   rows = MENU_LIST_GET_SELECTION(list, 0);
   for (i = ozone->first_onscreen_entry; rows && i < rows->size &&
        i <= ozone->last_onscreen_entry; i++)
      if (ozone_entry_hit(ozone, rows, (unsigned)i, x, y))
      {
         ozone->search_press_node = (uintptr_t)rows->list[i].userdata;
         break;
      }
   return 0;
}

static int ozone_pointer_up(void *userdata,
      unsigned x,
      unsigned y,
      unsigned ptr,
      enum menu_input_pointer_gesture gesture,
      menu_file_list_cbs_t *cbs,
      struct menu_row_view *entry,
      unsigned action)
{
   ozone_handle_t *ozone             = (ozone_handle_t*)userdata;
   unsigned int width                = VIDEO_SCALE_W(ozone->last_dims);
   unsigned int height               = VIDEO_SCALE_H(ozone->last_dims);
   struct menu_state *menu_st        = menu_state_get_ptr();
   menu_input_t *menu_input          = &menu_st->input_state;
   menu_list_t *menu_list            = menu_st->entries.list;
   menu_rows_t *selection_buf        = MENU_LIST_GET_SELECTION(menu_list, 0);
   uintptr_t sidebar_tag             = (uintptr_t)selection_buf;
   size_t selection                  = menu_st->selection_ptr;
   size_t entries_end                = MENU_LIST_GET_SELECTION(menu_list, 0)->size;
   settings_t *settings              = config_get_ptr();
   bool ozone_collapse_sidebar       = settings->bools.ozone_collapse_sidebar;

   uintptr_t press_node;

   if (!ozone)
      return -1;

   if (ozone_player_pointer(ozone, x, y, false, gesture == MENU_INPUT_GESTURE_TAP
            || gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
      return 0;
   /* A controller may have closed the popup while the pointer was down.
    * Consume that release even when the parent is already visible. */
   if (ozone->dropdown.depth || ozone->dropdown.captured)
   {
      ozone_dropdown_t *d = &ozone->dropdown;
      size_t hit = ozone_dropdown_hit(d, x, y);
      if (!d->captured)
         return 0;
      d->captured = false;
      if (!d->depth || d->dragged || hit != d->pressed || (gesture != MENU_INPUT_GESTURE_TAP
               && gesture != MENU_INPUT_GESTURE_SHORT_PRESS))
         return 0;
      if (hit == OZONE_ENTRY_NONE)
         return ozone_dropdown_action(ozone, MENU_ACTION_CANCEL);
      menu_st->selection_ptr = hit;
      return ozone_dropdown_action(ozone, MENU_ACTION_OK);
   }
   if (ozone->classic_editor.open)
   {
      menu_main_release(&ozone->classic_editor, x, y);
      return 0;
   }
   if (ozone->home.context.count)
   {
      ozone_home_context_t *p = &ozone->home.context;
      int press = p->press;
      int arrow = ozone_home_edit_arrow(p, x);
      p->press = -1;
      if ((gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
            && press == ozone_home_context_hit(p, x, y))
      {
         if (press == -2)
            return ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
         if (press >= 0)
         {
            if (arrow != p->pressed_arrow)
               return 0;
            p->selection = (unsigned)press;
            return ozone_home_context_input(ozone, arrow < 0 ? MENU_ACTION_LEFT
                  : arrow > 0 ? MENU_ACTION_RIGHT : MENU_ACTION_OK);
         }
      }
      return 0;
   }
   if (ozone->home.dock_press_time || ozone->home.settings_fading_out)
      return 0;
   if (ozone_views_open(ozone) && !ozone->more_open
         && (ozone->net_press || (y >= (unsigned)ozone->dimensions.header_height
            && y < height - ozone->dimensions.footer_height)))
   {
      int hit = ozone_views_hit(ozone, x, y);
      int press = ozone->net_press - 1;
#ifdef HAVE_GFX_WIDGETS
      if (ozone->views_edit.mode)
      {
         ozone->net_press = 0;
         if (hit == press && (gesture == MENU_INPUT_GESTURE_TAP
               || gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
            ozone_views_edit_action(ozone, hit == (int)ozone->views_edit.mode
                  ? MENU_ACTION_OK : MENU_ACTION_CANCEL);
         return 0;
      }
#endif
      ozone->views_columns = 0;
      ozone->net_press = 0;
      if (hit >= 0 && hit == press && (gesture == MENU_INPUT_GESTURE_TAP
            || gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
      {
         struct menu_row_view tile;
         MENU_ENTRY_INITIALIZE(tile);
         ozone_net_focus(ozone, hit);
         menu_entry_get(&tile, 0, hit, NULL, true);
         return ozone_menu_entry_action(ozone, &tile, hit, MENU_ACTION_OK);
      }
      return 0;
   }
   if (ozone_net_root(ozone) && !ozone->more_open
         && (ozone->net_press || (y >= (unsigned)ozone->dimensions.header_height
            && y < height - ozone->dimensions.footer_height)))
   {
      int hit = ozone_net_hit(ozone, x, y);
      int press = ozone->net_press - 1;
      ozone->net_press = 0;
      if (hit == press && (hit == -2 ||
            (hit >= 0 && gesture == MENU_INPUT_GESTURE_LONG_PRESS)))
         ozone_net_edit(ozone, false);
      else if (gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
         ozone_net_move(ozone, gesture == MENU_INPUT_GESTURE_SWIPE_UP
               ? MENU_ACTION_SCROLL_DOWN : MENU_ACTION_SCROLL_UP);
      else if (hit >= 0 && hit == press && (gesture == MENU_INPUT_GESTURE_TAP
               || gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
      {
         struct menu_row_view tile;
         MENU_ENTRY_INITIALIZE(tile);
         ozone_net_focus(ozone, hit);
         menu_entry_get(&tile, 0, hit, NULL, true);
         return ozone_menu_entry_action(ozone, &tile, hit, MENU_ACTION_OK);
      }
      return 0;
   }
   if (ozone->home.active && ozone_home_root(ozone)
         && (ozone->home.browser.source_drag || ozone->home.browser.tracking || ozone->home.press >= 0 || ((ozone->home.grid || y >= (unsigned)ozone->dimensions.header_height)
               && y < height - ozone->dimensions.footer_height)))
      return ozone_home_release(ozone, x, y, gesture);

   if (ozone->home.panes.width && !ozone->more_open)
   {
      ozone_settings_panes_t *p = &ozone->home.panes;
      bool inside = (int)y > ozone->dimensions.header_height
            && y < height - ozone->dimensions.footer_height;
      p->controls_pressed = false;
      if (p->suppress_release)
      {
         p->suppress_release = false;
         menu_input->pointer.y_accel = 0.0f;
         return 0;
      }
      if (p->pressed)
      {
         int local = (int)y - p->top + (int)roundf(p->scroll);
         p->pressed = false;
         if (p->dragged || (menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
               || gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
         {
            p->scroll += p->last_y - (int)y;
            p->coasting = menu_input->pointer.y_accel != 0.0f;
            return 0;
         }
         if (inside && (int)x < p->width && local >= 0 && p->row > 0
               && (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
         {
            unsigned row = local / p->row;
            if (row < p->count)
               return ozone_settings_select(ozone, entry, selection, row);
         }
         return 0;
      }
      if (inside && (int)x < p->width)
         return 0;
      if (inside)
         p->focus = false;
   }

   press_node = ozone->search_press_node;
   ozone->search_press_node = 0;

   if (ozone->touch_stopped_scroll)
   {
      ozone->touch_stopped_scroll = false;
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS
            || gesture == MENU_INPUT_GESTURE_LONG_PRESS)
         return 0;
   }

   if (ozone->more_open)
   {
      size_t idx;
      /* Captured drags must not lend momentum to the covered list. */
      menu_input->pointer.y_accel = 0.0f;
      ozone->pointer.y_accel = 0.0f;
      ozone_more_input(ozone, menu_st, MENU_ACTION_NOOP);
      if (!ozone->more_open)
         return 0;
      if (gesture == MENU_INPUT_GESTURE_SWIPE_UP
            || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
      {
         ozone_more_input(ozone, menu_st, gesture == MENU_INPUT_GESTURE_SWIPE_UP
               ? MENU_ACTION_SCROLL_DOWN : MENU_ACTION_SCROLL_UP);
         return 0;
      }
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
      {
         if (gesture == MENU_INPUT_GESTURE_TAP && ozone_more_close_hit(ozone, x, y))
            return ozone_menu_entry_action(ozone, entry, selection, MENU_ACTION_CANCEL);
         idx = ozone_more_pointer_index(ozone, x, y);
         if (idx != OZONE_ENTRY_NONE)
         {
            bool changed = idx != ozone->more_selection;
            ozone->more_selection = idx;
            if (gesture == MENU_INPUT_GESTURE_TAP)
               return ozone_menu_entry_action(ozone, entry, selection, MENU_ACTION_OK);
            if (changed)
               ozone_more_speak(ozone, false);
         }
         else if ((int)x < ozone->more_x || (int)x >= ozone->more_x + ozone->more_width
               || (int)y < ozone->more_y || (int)y >= ozone->more_y + ozone->more_height)
            return ozone_menu_entry_action(ozone, entry, selection, MENU_ACTION_CANCEL);
      }
      return 0;
   }
   if ((gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
         && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (int)y > (int)height - ozone->dimensions.footer_height
         && ozone->footer_labels.more.show
         && x >= ozone->footer_labels.more.x
         && x <= ozone->footer_labels.more.x + ozone->footer_labels.text_offset
               + ozone->footer_labels.more.width)
   {
      ozone_open_more(ozone, menu_st);
      return 0;
   }

#ifdef HAVE_HOME_PLACEMENT
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && (ozone->media.controls.target.image || ozone->media.controls.visible)
         && !ozone->media.controls.statusbars_hidden
         && gesture == MENU_INPUT_GESTURE_TAP
         && ozone_media_edit_hit(ozone, x, y)
         && ozone_media_edit_open(ozone))
      return 0;
#endif
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && ozone->queue_dims && !ozone->media.picker && !ozone->media.edit_pressed
         && !ozone->media.controls.dragging && (int)x >= ozone->queue_x)
   {
      int dy = (int)y - ozone->queue_top - ozone->queue_row;
      menu_input->pointer.y_accel = 0.0f;
      gfx_media_controls_cancel_pointer(&ozone->media.controls);
      if (gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
         ozone_queue_action(ozone, gesture == MENU_INPUT_GESTURE_SWIPE_UP
               ? MENU_ACTION_DOWN : MENU_ACTION_UP);
      else if ((gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
            && dy >= 0 && dy < ozone->queue_row * OZONE_QUEUE_ROWS)
      {
         ozone->queue_focus = ozone->queue_first + dy / ozone->queue_row;
         ozone_queue_action(ozone, MENU_ACTION_OK);
      }
      return 0;
   }
   if (ozone->queue_dims && (int)x < ozone->queue_x)
      ozone->queue_focus = 0;
   if ((ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_media_controls_release(&ozone->media, x, y,
            menu_driver_get_current_time()))
   {
      menu_input->pointer.y_accel = 0.0f;
      return 0;
   }

   /* Handle gestures outside the fullscreen viewer controls. */
   if (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
   {
      /* Must reset scroll acceleration, in case
       * user performed a swipe (don't want menu
       * list to 'drift' after hiding fullscreen
       * thumbnails...) */
      menu_input->pointer.y_accel    = 0.0f;

      /* An uncaptured drag on playlist artwork is not a close tap. */
      if (ozone->media.artwork && gesture != MENU_INPUT_GESTURE_TAP
            && gesture != MENU_INPUT_GESTURE_SHORT_PRESS)
      {
         if (gesture == MENU_INPUT_GESTURE_LONG_PRESS
               && ozone->pointer.type == MENU_POINTER_TOUCHSCREEN
               && ozone->media.controls.target.image)
         {
            gfx_media_controls_t *controls = &ozone->media.controls;
            controls->image_zoom = controls->image_zoom ? 0 : 1;
            controls->pan_x = controls->pan_y = 0;
         }
         return 0;
      }

      ozone_hide_fullscreen_thumbnails(ozone, true);
      ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
      return 0;
   }

   switch (gesture)
   {
      case MENU_INPUT_GESTURE_TAP:
      case MENU_INPUT_GESTURE_SHORT_PRESS:
         /* Keep the rest of the header and the footer on normal Back. */
         if ((int)y < ozone->dimensions.header_height
               && (int)x < ozone->dimensions.header_height * 3 / 2
               && config_get_ptr()->uints.menu_ozone_header_icon != OZONE_HEADER_ICON_NONE
               && ozone->home.icons[OZ_HOME_BACK] && ((ozone->depth == 1 && ozone_net_root(ozone)) || ozone_home_link_visible(ozone)))
         {
            ozone_home_return(ozone);
            return 0;
         }
         if ((int)y < ozone->dimensions.header_height)
            return ozone_menu_entry_action(ozone, entry, selection, MENU_ACTION_CANCEL);
         else if ((int)y > (int)height - ozone->dimensions.footer_height)
         {
            enum menu_action action = ozone_footer_action(ozone, x);
            if (action != MENU_ACTION_NOOP)
               return ozone_menu_entry_action(ozone, entry, selection, action);
            return 0;
         }
         /* Tap/press entries: Activate and/or select item */
         else if ((ptr < entries_end)
               && ((int)x > (int)(ozone->dimensions_sidebar_width + ozone->sidebar_offset))
               && ((int)x < (int)((float)width - ozone->animations.thumbnail_bar_position)))
         {
            bool search = menu_settings_search_active();
            if (!ozone_entry_hit(ozone, selection_buf, ptr, x, y)
                  || (search && press_node != (uintptr_t)selection_buf->list[ptr].userdata))
               return 0;
            if (ozone_uses_cover_details(ozone)
                  && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
                  && ozone_hits_row_cover(ozone, selection_buf, ptr, x, y, false))
            {
               menu_st->selection_ptr = ptr;
               ozone_selection_changed(ozone, false);
               ozone_show_fullscreen_thumbnails(ozone);
               ozone->media.artwork = &ozone->thumbnails.right;
               return 0;
            }
            if (gesture == MENU_INPUT_GESTURE_TAP)
            {
               /* A 'tap' always produces a menu action */

               /* If current 'pointer' item is not active,
                * activate it immediately */
               if (ptr != selection)
                  menu_st->selection_ptr = ptr;

               /* A direct tap targets a specific result. Leave the sidebar
                * first, then pass the old selection so the dispatcher
                * reloads the tapped row when the selection changed. */
               if (search && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
                  ozone_leave_sidebar(ozone, ozone_collapse_sidebar, sidebar_tag,
                        MENU_REMEMBER_SELECTION_OFF);
               if (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
                  return ozone_menu_entry_action(ozone, entry,
                        selection, (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
                        && menu_entries_get_type(ptr) == FILE_TYPE_RPL_ENTRY
                        ? MENU_ACTION_OK : MENU_ACTION_SELECT);

               /* If we currently in the sidebar, leave it */
               if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
               {
                  ozone_leave_sidebar(ozone, ozone_collapse_sidebar, sidebar_tag,
                        settings->uints.menu_remember_selection);
                  ozone_set_thumbnail_content(ozone, "");
                  ozone_update_thumbnail_image(ozone);
               }
            }
            else
            {
               /* A 'short' press is used only to activate (highlight)
                * an item - it does not invoke a MENU_ACTION_SELECT
                * action */
               menu_input->pointer.y_accel    = 0.0f;

               if (ptr != selection)
                  menu_st->selection_ptr = ptr;

               /* If we are currently in the sidebar, leave it */
               if (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
               {
                  if (!(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST))
                     ozone_leave_sidebar(ozone, ozone_collapse_sidebar, sidebar_tag,
                           settings->uints.menu_remember_selection);
               }
               /* If this is a playlist and the selection
                * has changed, must update thumbnails */
               else if (   (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
                        && (ptr != selection))
               {
                  ozone_set_thumbnail_content(ozone, "");
                  ozone_update_thumbnail_image(ozone);
               }
            }
         }
         /* Open only the artwork under the pointer. Leave taps on
          * metadata available for toggling details. */
         else if (x > width - ozone->animations.thumbnail_bar_position)
         {
            if (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
            {
               struct menu_file_drop point = {0};
               point.x = x;
               point.y = y;
               if (!ozone_sidebar_image(ozone, &point, true))
                  return 0;
            }
            if (ozone_cover_details_available(ozone)
                  || ozone_metadata_override_available(ozone,
                     settings->uints.menu_left_thumbnails))
               return ozone_menu_entry_action(ozone, entry, selection, MENU_ACTION_INFO);
         }
         /* Tap/press sidebar: return to sidebar or select
          * category */
         else if (ozone->flags2 & OZONE_FLAG2_POINTER_IN_SIDEBAR)
         {
            /* If cursor is not in sidebar, return to sidebar */
            if (!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
               ozone_go_to_sidebar(ozone, ozone_collapse_sidebar, sidebar_tag);
            /* Otherwise, select current category */
            else if ((ozone->flags2 & OZONE_FLAG2_POINTER_ON_CATEGORY)
                  && ozone->pointer_categories_selection != ozone->categories_selection_ptr)
            {
               unsigned horizontal_list_size = (unsigned)ozone->horizontal_list.size;

               /* Ensure that current category is valid */
               if (ozone->pointer_categories_selection <= ozone->system_tab_end + horizontal_list_size)
                  ozone_sidebar_goto(ozone, ozone->pointer_categories_selection);
            }
         }
         break;
      case MENU_INPUT_GESTURE_LONG_PRESS:
         /* 'Reset to default' action */
         if (     ((int)y > ozone->dimensions.header_height)
               && ((int)y < (int)(height - ozone->dimensions.footer_height))
               && (ptr < entries_end)
               && (ptr == selection)
               && ozone_entry_hit(ozone, selection_buf, ptr, x, y)
               && (!menu_settings_search_active() ||
                     press_node == (uintptr_t)selection_buf->list[ptr].userdata))
            return ozone_menu_entry_action(ozone, entry, selection,
                  (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
                  && menu_entries_get_type(selection) == FILE_TYPE_RPL_ENTRY
                  ? MENU_ACTION_SELECT : MENU_ACTION_START);
         break;
      case MENU_INPUT_GESTURE_SWIPE_LEFT:
         /* If this is a playlist, descend alphabet
          * > Note: Can only do this if we are not using
          *   a mouse, since it conflicts with auto selection
          *   of entry under cursor */
         if (     (ozone->pointer.type != MENU_POINTER_MOUSE)
               && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && (ozone->depth == 1))
            return ozone_menu_entry_action(ozone, entry, (size_t)ptr, MENU_ACTION_SCROLL_UP);
         break;
      case MENU_INPUT_GESTURE_SWIPE_RIGHT:
         /* If this is a playlist, ascend alphabet
          * > Note: Can only do this if we are not using
          *   a mouse, since it conflicts with auto selection
          *   of entry under cursor */
         if (     (ozone->pointer.type != MENU_POINTER_MOUSE)
               && (ozone->flags & OZONE_FLAG_IS_PLAYLIST)
               && (ozone->depth == 1))
            return ozone_menu_entry_action(ozone, entry, (size_t)ptr, MENU_ACTION_SCROLL_DOWN);
         break;
      default:
         /* Ignore input */
         break;
   }

   return 0;
}

menu_ctx_driver_t menu_ctx_ozone = {
   NULL,                         /* set_texture */
   NULL,                         /* render_messagebox */
   ozone_render,
   ozone_frame,
   ozone_init,
   ozone_free,
   ozone_context_reset,
   ozone_context_destroy,
   ozone_populate_entries,
   ozone_toggle,
   ozone_navigation_clear,
   NULL,
   NULL,
   ozone_navigation_set,
   ozone_navigation_pointer_changed,
   ozone_navigation_alphabet,
   ozone_navigation_alphabet,
   ozone_menu_init_list,
   ozone_list_insert,
   NULL,                         /* list_prepend */
   ozone_list_free,
   ozone_list_clear,
   ozone_list_cache,
   ozone_list_push,
   ozone_list_get_selection,
   ozone_list_get_size,
   ozone_list_get_entry,
   NULL,                         /* list_set_selection */
   ozone_list_bind_init,
   NULL,
   "ozone",
   ozone_environ_cb,
   NULL,
   ozone_update_thumbnail_image,
   ozone_refresh_thumbnail_image,
   ozone_set_thumbnail_content,
   gfx_display_osk_ptr_at_pos,
   ozone_osk_pointer_over_textbox,
   ozone_update_savestate_thumbnail_path,
   ozone_update_savestate_thumbnail_image,
   ozone_pointer_down,           /* pointer_down */
   ozone_pointer_up,
   ozone_menu_entry_action,
   ozone_wheel_scroll
};
