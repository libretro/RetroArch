/*  RetroArch - A frontend for libretro.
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

#include <array/array_storage.h>
#include <memory/mempool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <limits.h>

#include <compat/posix_string.h>
#include <compat/strcasestr.h>
#include <compat/strl.h>
#include <file/archive_mount.h>
#include <file/file_path.h>
#include <formats/image.h>
#include <gfx/math/matrix_types.h>
#include <string/stdstring.h>
#include <lists/dir_list.h>
#include <encodings/utf.h>
#include <retro_inline.h>
#include <math.h>
#include <retro_math.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../gfx/gfx_surface.h"
#include "../../frontend/frontend_driver.h"
#include "../../ui/ui_companion_driver.h"

#include "../menu_driver.h"
#include "../menu_value_color.h"
#include "../menu_media_browser.h"
#include "../menu_media_controls.h"
#include "../../frontend/clipboard.h"
#include "../menu_screensaver.h"

#include "../../gfx/gfx_animation.h"
#include "../../gfx/gfx_thumbnail.h"
#include "../../msg_hash_lbl_str.h"

#include "../../core_info.h"
#include "../../configuration.h"
#include "../../runtime_file.h"
#include "../../file_path_special.h"
#include "menu_core_art.h"
#include "../../input/input_osk.h"
#include "../../tasks/tasks_internal.h"
#include "../../tasks/task_image_art_path.h"

#ifdef HAVE_AUDIOMIXER
#include "../../audio/audio_driver.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../../cheevos/cheevos_menu.h"
#endif

/* Defines the 'device independent pixel' base
 * unit reference size for all UI elements.
 * 212 px corresponds to the the baseline standard
 * 22 inch, 96 DPI display */
/* Force a render phase out of line even though it has a single call
 * site.  Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.
 *
 * materialui_frame() is already factored into named phases, but at -O3
 * the ones called exactly once are inlined straight back into it, so
 * branches that are not taken on a given frame still occupy the
 * fall-through path in L1i.  Under -Os the compiler already optimises
 * for size and the forced outlining only adds call overhead, so it is
 * disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define MUI_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define MUI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define MUI_NOINLINE __declspec(noinline)
#else
#define MUI_NOINLINE
#endif

#define MUI_DIP_BASE_UNIT_SIZE (212.0f)

/* Spacer for left scrolling ticker text */
#if defined(__APPLE__)
/* UTF-8 support is currently broken on Apple devices... */
#define MUI_TICKER_SPACER TICKER_SPACER_DEFAULT
#else
/* <EM SPACE><BULLET><EM SPACE>
 * UCN equivalent: "\u2003\u2022\u2003" */
#define MUI_TICKER_SPACER "\xE2\x80\x83\xE2\x80\xA2\xE2\x80\x83"
#endif

/* Specifies minimum period (in usec) between
 * tab switch events when input repeat is
 * active (i.e. when navigating between top level
 * menu categories by *holding* left/right on
 * RetroPad or keyboard)
 * > Note: We want to set a value of 300 ms
 *   here, but doing so leads to bad pacing when
 *   running at 60 Hz (due to random frame time
 *   deviations - input repeat cycles always take
 *   slightly more or less than 300 ms, so tab
 *   switches occur every n or (n + 1) frames,
 *   which gives the appearance of stuttering).
 *   Reducing the delay by 1 ms accommodates
 *   any timing fluctuations, resulting in
 *   smooth motion */
#define MUI_TAB_SWITCH_REPEAT_DELAY (299000)

/* Animation defines */
#define MUI_ANIM_DURATION_SCROLL (166.66667f)
#define MUI_ANIM_DURATION_SCROLL_RESET (83.333333f)
#define MUI_OVERSCROLL_RESISTANCE 0.35f
#define MUI_OVERSCROLL_MAX_FRACTION 0.25f
#define MUI_OVERSCROLL_SPRING_STIFFNESS 70.0f
#define MUI_OVERSCROLL_SPRING_DAMPING 14.0f
#define MUI_OVERSCROLL_STOP_DISTANCE 0.5f
#define MUI_OVERSCROLL_STOP_VELOCITY 5.0f
/* According to Material UI specifications, animations
 * that affect a large portion of the screen should
 * have a duration of between 250ms and 300ms. This
 * should therefore be the value used for menu
 * transitions - but even 250ms feels too slow...
 * We compromise by setting a time of 200ms, which
 * is the same as the 'short press' duration.
 * This is reasonably fast, without making slide
 * animations too 'jarring'... */
#define MUI_ANIM_DURATION_MENU_TRANSITION 200.0f
#define MUI_ANIM_DURATION_MENU_FADE       150.0f
#define MUI_ANIM_DURATION_TOUCH_IN         80.0f
#define MUI_ANIM_DURATION_TOUCH_OUT       100.0f

/* Set a baseline aspect ratio of 4:3 for thumbnail
 * images */
#define MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO 1.3333333f

/* Default thumbnail type to select when force-enabling
 * secondary thumbnails
 * > 1 == Named_Snaps */
#define MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE 1
/* Default thumbnail type to select when force-enabling
 * secondary thumbnails *if* primary thumbnail is
 * already set to MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE
 * > 3 == Named_Boxarts */
#define MUI_DEFAULT_SECONDARY_THUMBNAIL_FALLBACK_TYPE 3

/* Thumbnail stream delay when performing standard
 * menu navigation */
#define MUI_THUMBNAIL_STREAM_DELAY_DEFAULT (50.0f) /* ms */
/* Thumbnail stream delay when performing 'fast'
 * navigation by dragging the scrollbar
 * > Must increase stream delay, otherwise it's
 *   too easy to enqueue vast numbers of image
 *   requests... */
#define MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG MUI_ANIM_DURATION_SCROLL
/* Thumbnail stream delay when viewing
 * 'desktop'-layout playlists
 * > In this case, thumbnails are loaded
 *   as the entry selection is changed. We
 *   therefore want the stream delay to match
 *   the scroll animation duration */
#define MUI_THUMBNAIL_STREAM_DELAY_PLAYLIST_DESKTOP MUI_ANIM_DURATION_SCROLL

/* Maximum number of menu tabs that can be shown on
 * the navigation bar */
#define MUI_NAV_BAR_NUM_MENU_TABS_MAX 3

/* Number of action tabs shown on the navigation bar */
#define MUI_NAV_BAR_NUM_ACTION_TABS 2

#define MUI_BATTERY_PERCENT_MAX_LENGTH 12

/* Maximum number of playlist tabs whose last-selected
 * entry index can be cached in mui->playlist_selection[].
 * Indexed by the user's row in the playlists tab.  Power
 * users with many cores can have hundreds of playlists --
 * 1024 covers any plausible setup with comfortable margin
 * while still bounding mui's heap footprint to ~8 KB for
 * this cache. */
#define MUI_PLAYLIST_SELECTION_MAX 1024

/* Allow force enabling secondary thumbnail */
#define MUI_FORCE_ENABLE_SECONDARY 0

/* Forward declarations */
extern int action_switch_thumbnail(const char *path, const char *label, unsigned type, size_t idx);
extern int action_delete_savestate(const char *path, const char *label, unsigned type, size_t idx);

/* Defines the various types of supported menu
 * list views
 * - MUI_LIST_VIEW_DEFAULT is the standard for
 *   all non-playlist views
 * - MUI_LIST_VIEW_PLAYLIST is for playlists
 *   without thumbnails
 * - Everything else is for playlists with fancy
 *   thumbnail-based layouts */
enum materialui_list_view_type
{
   MUI_LIST_VIEW_DEFAULT = 0,
   MUI_LIST_VIEW_SAVESTATE,
   MUI_LIST_VIEW_PLAYLIST,
   MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL,
   MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM,
   MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE,
   MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON,
   MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP
};

/* Defines the various types of icon that
 * can be associated with menu entries */
enum materialui_node_icon_type
{
   MUI_ICON_TYPE_NONE = 0,
   MUI_ICON_TYPE_INTERNAL,
   MUI_ICON_TYPE_MENU_EXPLORE,
   MUI_ICON_TYPE_PLAYLIST,
   MUI_ICON_TYPE_MENU_CONTENTLESS_CORE,
   MUI_ICON_TYPE_ACHIEVEMENT,
   MUI_ICON_TYPE_APPICON
};

/* Defines all standard menu textures */
enum
{
   /* Keep all IDs used by the frame snapshot together, including
    * the dynamically selected navigation tabs. */
   MUI_TEXTURE_POINTER = 0,
   MUI_TEXTURE_TAB_MAIN,
   MUI_TEXTURE_TAB_PLAYLISTS,
   MUI_TEXTURE_TAB_SETTINGS,
   MUI_TEXTURE_TAB_BACK,
   MUI_TEXTURE_TAB_RESUME,
   MUI_TEXTURE_BACK,
   MUI_TEXTURE_SEARCH,
   MUI_TEXTURE_SWITCH_VIEW,
   /* Battery icons form the optional tail of the snapshot. */
   MUI_TEXTURE_BATTERY_CRITICAL,
   MUI_TEXTURE_BATTERY_20,
   MUI_TEXTURE_BATTERY_30,
   MUI_TEXTURE_BATTERY_50,
   MUI_TEXTURE_BATTERY_60,
   MUI_TEXTURE_BATTERY_80,
   MUI_TEXTURE_BATTERY_90,
   MUI_TEXTURE_BATTERY_100,
   MUI_TEXTURE_BATTERY_CHARGING,
   MUI_FRAME_TEXTURE_COUNT,

   MUI_TEXTURE_SWITCH_ON = MUI_FRAME_TEXTURE_COUNT,
   MUI_TEXTURE_SWITCH_OFF,
   MUI_TEXTURE_SWITCH_BG,
   MUI_TEXTURE_KEY,
   MUI_TEXTURE_KEY_HOVER,
   MUI_TEXTURE_FOLDER,
   MUI_TEXTURE_PARENT_DIRECTORY,
   MUI_TEXTURE_ARCHIVE,
   MUI_TEXTURE_IMAGE,
   MUI_TEXTURE_MUSIC,
   MUI_TEXTURE_VIDEO,
   MUI_TEXTURE_QUIT,
   MUI_TEXTURE_HISTORY,
   MUI_TEXTURE_INFO,
   MUI_TEXTURE_ADD,
   MUI_TEXTURE_SETTINGS,
   MUI_TEXTURE_FILE,
   MUI_TEXTURE_PLAYLIST,
   MUI_TEXTURE_UPDATER,
   MUI_TEXTURE_QUICKMENU,
   MUI_TEXTURE_NETPLAY,
   MUI_TEXTURE_CORES,
   MUI_TEXTURE_SHADERS,
   MUI_TEXTURE_CONTROLS,
   MUI_TEXTURE_CLOSE,
   MUI_TEXTURE_CORE_OPTIONS,
   MUI_TEXTURE_CORE_CHEAT_OPTIONS,
   MUI_TEXTURE_RESUME,
   MUI_TEXTURE_RESTART,
   MUI_TEXTURE_ADD_TO_FAVORITES,
   MUI_TEXTURE_RUN,
   MUI_TEXTURE_RENAME,
   MUI_TEXTURE_DATABASE,
   MUI_TEXTURE_ADD_TO_MIXER,
   MUI_TEXTURE_SCAN,
   MUI_TEXTURE_REMOVE,
   MUI_TEXTURE_START_CORE,
   MUI_TEXTURE_LOAD_STATE,
   MUI_TEXTURE_SAVE_STATE,
   MUI_TEXTURE_UNDO_LOAD_STATE,
   MUI_TEXTURE_UNDO_SAVE_STATE,
   MUI_TEXTURE_STATE_SLOT,
   MUI_TEXTURE_TAKE_SCREENSHOT,
   MUI_TEXTURE_CONFIGURATIONS,
   MUI_TEXTURE_LOAD_CONTENT,
   MUI_TEXTURE_DISK,
   MUI_TEXTURE_EJECT,
   MUI_TEXTURE_CHECKMARK,
   MUI_TEXTURE_FAST_FORWARD,
   MUI_TEXTURE_BLUETOOTH,
   MUI_TEXTURE_USER,
   MUI_TEXTURE_ACCESSIBILITY,
   MUI_TEXTURE_QUALITY,
   MUI_TEXTURE_RECORDING,
   MUI_TEXTURE_CAMERA,
#if defined(HAVE_ONLINE_UPDATER) || defined(HAVE_CHEEVOS)
   MUI_TEXTURE_EXPERIMENTAL,
#endif
#if HAVE_CLOUDSYNC
   MUI_TEXTURE_CLOUD,
#endif
   MUI_TEXTURE_SORT,
   MUI_TEXTURE_LOCATION,
#ifdef HAVE_TRANSLATE
   MUI_TEXTURE_AI_SERVICE,
#endif
#ifdef HAVE_NETWORKING
   MUI_TEXTURE_SERVER,
   MUI_TEXTURE_NETWORK,
#endif
#ifdef HAVE_OVERLAY
   MUI_TEXTURE_TOUCH_TWO,
   MUI_TEXTURE_TOUCH_THREE,
   MUI_TEXTURE_TOUCH_FOUR,
   MUI_TEXTURE_LIGHTGUN,
#endif
   MUI_TEXTURE_KEYBOARD,
   MUI_TEXTURE_MOUSE,
   MUI_TEXTURE_DPAD,
   MUI_TEXTURE_PULSE,
   MUI_TEXTURE_AXIS_THRESHOLD,
   MUI_TEXTURE_TRIGGER_RANGE,
   MUI_TEXTURE_TRIGGER_ZONE,
   MUI_TEXTURE_ANTI_ZONE,
   MUI_TEXTURE_SENSITIVITY,
   MUI_TEXTURE_OUTER_ZONE,
   MUI_TEXTURE_RESPONSE_CURVE,
   MUI_TEXTURE_TAP,
   MUI_TEXTURE_SWAP,
   MUI_TEXTURE_LEFT_STICK,
   MUI_TEXTURE_RIGHT_STICK,
   MUI_TEXTURE_HEADPHONES,
   MUI_TEXTURE_MIDI_INPUT,
   MUI_TEXTURE_MIDI_OUTPUT,
#ifdef HAVE_AUDIOMIXER
   MUI_TEXTURE_STOP,
   MUI_TEXTURE_PLAY_NEXT,
#endif
   MUI_TEXTURE_PRIORITY,
   MUI_TEXTURE_WAVEFORM,
   MUI_TEXTURE_MUTE,
   MUI_TEXTURE_MIXER_MUTE,
   MUI_TEXTURE_REWIND,
   MUI_TEXTURE_SLOW_MOTION,
   MUI_TEXTURE_REWIND_MUTE,
   MUI_TEXTURE_FAST_FORWARD_MUTE,
   MUI_TEXTURE_SPEAKER,
   MUI_TEXTURE_MICROPHONE,
   MUI_TEXTURE_MIXER,
   MUI_TEXTURE_BRIGHTNESS,
   MUI_TEXTURE_OPACITY,
   MUI_TEXTURE_AXIS_X,
   MUI_TEXTURE_AXIS_Y,
   MUI_TEXTURE_MONITOR,
   MUI_TEXTURE_SCALING,
   MUI_TEXTURE_GAME_SCREENS,
   MUI_TEXTURE_STEREO,
   MUI_TEXTURE_PAUSE,
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
   MUI_TEXTURE_PASSPHRASE,
#endif
   MUI_TEXTURE_LOCK,
   MUI_TEXTURE_FONT,
   MUI_TEXTURE_SCALE,
   MUI_TEXTURE_APPEARANCE,
   MUI_TEXTURE_VISIBILITY,
   MUI_TEXTURE_USER_INTERFACE,
   MUI_TEXTURE_ONSCREEN_DISPLAY,
   MUI_TEXTURE_ONSCREEN_NOTIFICATIONS,
   MUI_TEXTURE_ONSCREEN_OVERLAY,
   MUI_TEXTURE_DIRECTORY,
   MUI_TEXTURE_DRIVERS,
   MUI_TEXTURE_LATENCY,
   MUI_TEXTURE_LOGGING,
   MUI_TEXTURE_POWER_MANAGEMENT,
#ifdef HAVE_CHEEVOS
   MUI_TEXTURE_PODIUM,
   MUI_TEXTURE_ACHIEVEMENTS,
#endif
   MUI_TEXTURE_FILE_BROWSER_SETTINGS,
   MUI_TEXTURE_QR_FIRST,
   MUI_TEXTURE_LAST = MUI_TEXTURE_QR_FIRST + MENU_QR_ICON_COUNT
};

/* Defines the various types of menu tab that can
 * be shown on the navigation bar */
enum materialui_nav_bar_menu_tab_type
{
   MUI_NAV_BAR_MENU_TAB_NONE = 0,
   MUI_NAV_BAR_MENU_TAB_MAIN,
   MUI_NAV_BAR_MENU_TAB_PLAYLISTS,
   MUI_NAV_BAR_MENU_TAB_SETTINGS
};

/* Defines the various types of action tab that can
 * be shown on the navigation bar */
enum materialui_nav_bar_action_tab_type
{
   MUI_NAV_BAR_ACTION_TAB_NONE = 0,
   MUI_NAV_BAR_ACTION_TAB_BACK,
   MUI_NAV_BAR_ACTION_TAB_RESUME
};

enum materialui_header_action
{
   MUI_HEADER_NONE,
   MUI_HEADER_BACK,
   MUI_HEADER_SEARCH,
   MUI_HEADER_SWITCH_VIEW
};

/* Defines navigation bar draw locations
 * Note: Only bottom, right and 'hidden'
 * are supported at present... */
enum materialui_nav_bar_location_type
{
   MUI_NAV_BAR_LOCATION_BOTTOM = 0,
   MUI_NAV_BAR_LOCATION_RIGHT,
   MUI_NAV_BAR_LOCATION_HIDDEN
};

/* Defines all possible entry value types
 * > Note: These are not necessarily 'values',
 *   but they correspond to the object drawn in
 *   the 'value' location when rendering
 *   menu lists */
enum materialui_entry_value_type
{
   MUI_ENTRY_VALUE_NONE = 0,
   MUI_ENTRY_VALUE_TEXT,
   MUI_ENTRY_VALUE_SWITCH_ON,
   MUI_ENTRY_VALUE_SWITCH_OFF,
   MUI_ENTRY_VALUE_CHECKMARK,
   MUI_ENTRY_VALUE_SETTINGS_LINK
};

/* Defines common positions when referencing
 * the list of currently on screen menu entries
 * > Used to specify a target when the current
 *   selection is off screen, and we wish to
 *   automatically move the selection marker
 *   to a specific on screen location */
enum materialui_onscreen_entry_position_type
{
   MUI_ONSCREEN_ENTRY_FIRST = 0,
   MUI_ONSCREEN_ENTRY_LAST,
   MUI_ONSCREEN_ENTRY_CENTRE
};

enum materialui_scroll_type
{
   MUI_SCROLL_SELECTION = 0,
   MUI_SCROLL_WHEEL,
   MUI_SCROLL_PAGE
};

/* Theme colours */
typedef struct
{
   /* Text (& small inline icon) colours */
   uint32_t on_sys_bar;
   uint32_t on_header;
   uint32_t list_text;
   uint32_t list_text_highlighted;
   uint32_t list_hint_text;
   uint32_t list_hint_text_highlighted;
   uint32_t status_bar_text;
   /* Background colours */
   uint32_t sys_bar_background;
   uint32_t title_bar_background;
   uint32_t list_background;
   uint32_t list_highlighted_background;
   uint32_t nav_bar_background;
   uint32_t surface_background;
   uint32_t thumbnail_background;
   uint32_t side_bar_background;
   uint32_t status_bar_background;
   /* List icon colours */
   uint32_t list_icon;
   uint32_t list_switch_on;
   uint32_t list_switch_on_background;
   uint32_t list_switch_off;
   uint32_t list_switch_off_background;
   /* Navigation bar icon colours */
   uint32_t nav_bar_icon_active;
   uint32_t nav_bar_icon_passive;
   uint32_t nav_bar_icon_disabled;
   /* Screensaver */
   uint32_t screensaver_tint;
   /* Misc. colours */
   uint32_t header_shadow;
   uint32_t landscape_border_shadow;
   uint32_t status_bar_shadow;
   uint32_t selection_marker_shadow;
   uint32_t scrollbar;
   uint32_t divider;
   uint32_t screen_fade;
   uint32_t missing_thumbnail_icon;
   float header_shadow_opacity;
   float landscape_border_shadow_opacity;
   float status_bar_shadow_opacity;
   float selection_marker_shadow_opacity;
   float screen_fade_opacity;
} materialui_theme_t;

typedef struct
{
   /* Text */
   uint32_t sys_bar_text;
   uint32_t header_text;
   uint32_t list_text;
   uint32_t list_text_highlighted;
   uint32_t list_hint_text;
   uint32_t list_hint_text_highlighted;
   uint32_t status_bar_text;
   uint32_t disabled_text;
   /* Screensaver */
   uint32_t screensaver_tint;
   /* Background colours */
   float sys_bar_background[16];
   float title_bar_background[16];
   float list_background[16];
   float list_highlighted_background[16];
   float nav_bar_background[16];
   float surface_background[16];
   float thumbnail_background[16];
   float side_bar_background[16];
   float status_bar_background[16];
   /* System bar + header icon colours */
   float sys_bar_icon[16];
   float header_icon[16];
   /* List icon colours */
   float list_icon[16];
   float list_switch_on[16];
   float list_switch_on_background[16];
   float list_switch_off[16];
   float list_switch_off_background[16];
   /* Navigation bar icon colours */
   float nav_bar_icon_active[16];
   float nav_bar_indicator[16];
   float popup_surface[16];
   float popup_focus[16];
   float popup_ink[16];
   float row_hover_color[16];
   float nav_hover_color[16];
   float nav_bar_icon_passive[16];
   float nav_bar_icon_disabled[16];
   /* Misc. colours */
   float header_shadow[16];
   float landscape_border_shadow_left[16];
   float landscape_border_shadow_right[16];
   float status_bar_shadow[16];
   float selection_marker_shadow_top[16];
   float selection_marker_shadow_bottom[16];
   float scrollbar[16];
   float divider[16];
   float entry_divider[16];
   float screen_fade[16];
   float missing_thumbnail_icon[16];
   float landscape_border_shadow_opacity;
   float status_bar_shadow_opacity;
   float selection_marker_shadow_opacity;
   float screen_fade_opacity;
} materialui_colors_t;

/* Shared by live entries and popup snapshots. Only live entries own
 * thumbnail resources and participate in asynchronous thumbnail loading. */
typedef struct
{
   unsigned icon_texture_index;
   unsigned core_platform;
   float entry_width;
   float entry_height;
   float text_height;
   float x;
   float y;
   enum materialui_node_icon_type icon_type;
   float switch_progress; /* Negative until the first draw. */
   bool choice_list;
   bool stacked_slider;
   bool reserve_file_icon;
   bool switch_changed[2]; /* Last observed baseline tint for off and on. */
} materialui_row_layout_t;

typedef struct
{
   gfx_thumbnail_t primary;
   gfx_thumbnail_t secondary;
} materialui_thumbnails_t;

typedef struct
{
   materialui_thumbnails_t *thumbnails;
   materialui_row_layout_t layout;
} materialui_node_t;

/* The main thread owns both pools. Lists can outlive the driver, and
 * thumbnail jobs require stable addresses even when the list grows. */
static mempool_t materialui_nodes;
static mempool_t materialui_images;
static bool materialui_release_pools;

static void materialui_release_idle_pools(void)
{
   if (materialui_release_pools && !materialui_nodes.live)
   {
      mempool_deinit(&materialui_images);
      mempool_deinit(&materialui_nodes);
      materialui_release_pools = false;
   }
}

static bool materialui_ensure_thumbnails(materialui_node_t *node)
{
   if (!node->thumbnails)
   {
      if (!materialui_images.block_size)
         mempool_init(&materialui_images, sizeof(*node->thumbnails), 16);
      node->thumbnails = (materialui_thumbnails_t*)mempool_alloc(&materialui_images);
      if (!node->thumbnails)
         return false;
      gfx_thumbnail_init_blank(&node->thumbnails->primary);
      gfx_thumbnail_init_blank(&node->thumbnails->secondary);
      /* No request has targeted these slots, even in generation zero. */
      node->thumbnails->primary.list_id = node->thumbnails->secondary.list_id =
            gfx_thumb_get_ptr()->list_id - 1;
   }
   return true;
}

static bool materialui_current_targets(const materialui_thumbnails_t *images)
{
   uint64_t id = gfx_thumb_get_ptr()->list_id;
   return images->primary.list_id == id || images->secondary.list_id == id;
}

static void materialui_release_images(materialui_node_t *node)
{
   gfx_thumbnail_reset(&node->thumbnails->primary);
   gfx_thumbnail_reset(&node->thumbnails->secondary);
   mempool_free(&materialui_images, node->thumbnails);
   node->thumbnails = NULL;
}

/* A fast scroll can retire a row before its delay timer expires.
 * Recycle these slots without cancelling loads on other rows. Keep
 * current targets stable even if a pending request was reset earlier. */
static bool materialui_prepare_stream(materialui_node_t *node, bool visible)
{
   if (visible)
      return materialui_ensure_thumbnails(node);
   if (!node->thumbnails)
      return false;
   if (materialui_current_targets(node->thumbnails))
      return true;
   materialui_release_images(node);
   return false;
}

static void materialui_free_node(void *data)
{
   materialui_node_t *node = (materialui_node_t*)data;
   if (node->thumbnails)
   {
      /* List clear invalidates the batch up front. A single pop may
       * bypass it, so invalidate outstanding targets before reuse. */
      if (materialui_current_targets(node->thumbnails))
         gfx_thumbnail_cancel_pending_requests();
      materialui_release_images(node);
   }
   mempool_free(&materialui_nodes, node);
   materialui_release_idle_pools();
}

/* Only the visible parent rows need a snapshot: the generic menu replaces
 * their list when it builds the choices. Choice strings stay in that list. */
typedef struct
{
   struct menu_row_view entry;
   materialui_row_layout_t node;
   float group_top, group_height;
} materialui_popup_row_t;

typedef struct
{
   materialui_popup_row_t *rows;
   size_t count, anchor, first, pressed_row;
   unsigned dims, slots, row_height;
   int x, y, width, max_width, press_y;
   size_t slider_choice; /* One-based, zero until the anchor slider changes. */
   bool opens_above;
   bool parent_settings;
   bool parent_grouped;
   size_t press_first;
   float parent_scroll;
   char title[NAME_MAX_LENGTH];
} materialui_popup_t;

static void materialui_set_core_platform(void *data, unsigned platform)
{
   ((materialui_node_t*)data)->layout.core_platform = platform;
}

/* This structure holds all runtime parameters
 * associated with landscape optimisation
 * (enable state, border width, nominal
 * additional horizontal margin/padding for
 * menu entries) */
typedef struct
{
   unsigned border_width;
   unsigned entry_margin;
   bool enabled;
} materialui_landscape_optimization_t;

/* This structure holds all runtime parameters
 * associated with a navigation bar menu tab */
typedef struct
{
   unsigned texture_index;
   enum materialui_nav_bar_menu_tab_type type;
   bool active;
} materialui_nav_bar_menu_tab_t;

/* This structure holds all runtime parameters
 * associated with a navigation bar action tab */
typedef struct
{
   unsigned texture_index;
   enum materialui_nav_bar_action_tab_type type;
   bool enabled;
} materialui_nav_bar_action_tab_t;

/* This structure holds all runtime parameters for
 * the navigation bar */
typedef struct
{
   unsigned width;
   unsigned divider_width;
   size_t   active_menu_tab_index;
   size_t   last_active_menu_tab_index;
   size_t   num_menu_tabs;
   materialui_nav_bar_action_tab_t back_tab;    /* unsigned alignment */
   materialui_nav_bar_action_tab_t resume_tab;  /* unsigned alignment */
   materialui_nav_bar_menu_tab_t menu_tabs[MUI_NAV_BAR_NUM_MENU_TABS_MAX]; /* unsigned alignment */
   enum materialui_nav_bar_location_type location;
} materialui_nav_bar_t;

/* This structure holds all runtime parameters for
 * the scrollbar */
typedef struct
{
   int x;
   int y;
   unsigned width;
   unsigned height;
   float grab_fraction;
   int grab_margin;
} materialui_scrollbar_t;

/* This structure is used to cache system bar
 * string data (+ metadata) to improve rendering
 * performance */
typedef struct
{
   unsigned battery_percent;
   int battery_percent_width;
   int entry_index_width;
   int timedate_width;
   /* The clock text timedate_width was measured for; 0 for none */
   unsigned timedate_gen;
   char battery_percent_str[MUI_BATTERY_PERCENT_MAX_LENGTH];
} materialui_sys_bar_cache_t;

/* A single UTF-8 character or an ASCII action such as "Enter". */
typedef struct
{
   int width;
   char label[6];
} materialui_key_width_t;

/* This structure holds all runtime parameters
 * for the status bar (used to display auxiliary
 * information at the bottom of the current list
 * view). At present, this enables metadata for
 * the currently selected playlist entry to be
 * shown when using the 'desktop'-layout */
typedef struct
{
   size_t last_selected;
   unsigned height;
   float delay_timer;
   float alpha;
   char str[MENU_LABEL_MAX_LENGTH];
} materialui_status_bar_t;

/* Contains the playlist filename and texture pointer
 * of a single playlist icon */
typedef struct
{
   const char *playlist_file;
   gfx_surface_t *image;
} materialui_playlist_icon_t;

/* Contains icon data for all installed
 * playlists */
typedef struct
{
   materialui_playlist_icon_t *icons;
   char *names;
   struct retro_array_size names_size;
   size_t size;
} materialui_playlist_icons_t;

enum materialui_handle_flags
{
   MUI_FLAG_IS_PORTRAIT                     = (1 << 0),
   MUI_FLAG_NEED_COMPUTE                    = (1 << 1),
   MUI_FLAG_SHOW_MOUSE                      = (1 << 2),
   MUI_FLAG_SHOW_SCREENSAVER                = (1 << 3),
   MUI_FLAG_IS_PLAYLISTS_TAB                = (1 << 4),
   MUI_FLAG_IS_PLAYLIST                     = (1 << 5),
   MUI_FLAG_IS_EXPLORE_LIST                 = (1 << 6),
   MUI_FLAG_IS_FILE_LIST                    = (1 << 7),
   MUI_FLAG_IS_DROPDOWN_LIST                = (1 << 8),
   MUI_FLAG_IS_CORE_UPDATER_LIST            = (1 << 9),
   MUI_FLAG_IS_SAVESTATE_LIST               = (1 << 10),
   MUI_FLAG_LAST_SHOW_NAVBAR                = (1 << 11),
   MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR         = (1 << 12),
   MUI_FLAG_MENU_STACK_FLUSHED              = (1 << 13),
   /* Used to track scroll animations */
   MUI_FLAG_SCROLL_ANIMATION_ACTIVE         = (1 << 14),
   MUI_FLAG_USE_SMOOTH_TICKER               = (1 << 15),
   MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION = (1 << 16),
   MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE     = (1 << 17),
   MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED     = (1 << 18),
   MUI_FLAG_PRIMARY_THUMBNAIL_BLOCKED       = (1 << 19),
   MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED     = (1 << 20),
   MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS      = (1 << 21),
   MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW    = (1 << 22),
   MUI_FLAG_STATUSBAR_ENABLED               = (1 << 23),
   MUI_FLAG_STATUSBAR_CACHED                = (1 << 24),
   MUI_FLAG_SCROLLBAR_ACTIVE                = (1 << 25),
   MUI_FLAG_SCROLLBAR_DRAGGED               = (1 << 26),
   MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED  = (1 << 27),
   MUI_FLAG_COL_DIVIDER_IS_LIST_BG          = (1 << 28),
   MUI_FLAG_OVERSCROLL_ACTIVE               = (1 << 29),
   MUI_FLAG_FIRST_FRAME                     = (1 << 30)
};

enum materialui_directory_kind
{
   MUI_DIRECTORY_NORMAL,
   MUI_DIRECTORY_ARCHIVE_ROOT,
   MUI_DIRECTORY_ARCHIVE_MEMBER
};

enum materialui_browser_icon
{
   MUI_BROWSER_ASCENDING,
   MUI_BROWSER_DESCENDING,
   MUI_BROWSER_GRID,
   MUI_BROWSER_LIST,
   MUI_BROWSER_CHEVRON,
   MUI_CHOICE_DOWN,
   MUI_CHOICE_UP,
   MUI_MEDIA_CAPTIONS,
   MUI_MEDIA_REWIND,
   MUI_MEDIA_FORWARD,
   MUI_MEDIA_PREVIOUS,
   MUI_MEDIA_NEXT,
   MUI_BROWSER_ICON_COUNT
};

typedef struct materialui_handle
{
   char row_text[MENU_LABEL_MAX_LENGTH];
   char row_sublabel[MENU_LABEL_MAX_LENGTH];
   char row_title[MENU_LABEL_MAX_LENGTH];
   struct menu_row_text row_fields;
   /* Pointer info */
   menu_input_pointer_t pointer;                      /* int64_t alignment */
   menu_media_controls_t media;
   menu_core_art_t core_art;
   float scrub_progress;
   struct
   {
      unsigned seconds;
      int size, width;
      const font_data_t *font;
      char text[12];
   } seek_label;
   unsigned media_button_count;
   struct
   {
      float hover, press, tone;
   } media_buttons[ARRAY_SIZE(((gfx_media_layout_t*)0)->buttons)];
   struct
   {
      retro_time_t ready;
      enum msg_hash_enums label;
      int width, unit, index, drag_center;
      int64_t time_key;
      char timestamp[24];
   } media_tip;
   gfx_thumbnail_t browser_slots[2];
   gfx_thumbnail_t *browser_thumbnail;
   gfx_thumbnail_t *previous_picture;
   retro_time_t browser_preview_due;
   char browser_path[PATH_MAX_LENGTH];
   size_t browser_directory_len; /* excludes any separator added by the join */
   size_t browser_name_offset;
   bool browser_suspended, browser_resume_paused;
   bool savestate_thumbnail_dirty;
   bool browser_preview;
   bool browser_thumbnails_enabled;
   bool clipboard_image_open;
   bool browser_archived;
   bool browser_name_music, browser_name_music_placeholder;
   enum materialui_directory_kind browser_directory_kind;
   enum image_type_enum browser_name_type;
   unsigned browser_pane_width;
   unsigned analog_column;
   unsigned pad_height;
   /* Use common tickers for all text
    * > Simplifies configuration and
    *   improves performance */
   gfx_animation_ctx_ticker_t ticker;                 /* uint64_t alignment */
   gfx_animation_ctx_ticker_smooth_t ticker_smooth;   /* uint64_t alignment */
   /* Keeps track of the last time tabs were switched
    * via a MENU_ACTION_LEFT/MENU_ACTION_RIGHT event */
   retro_time_t last_tab_switch_time;  /* uint64_t alignment */
   retro_time_t draw_entry_hold_until;

   playlist_t *playlist;            /* ptr alignment */

   /* Font data */
   struct
   {
      font_data_impl_t title; /* ptr alignment */
      font_data_impl_t list;  /* ptr alignment */
      font_data_impl_t hint;  /* ptr alignment */
   } font_data;

   struct
   {
      gfx_thumbnail_t savestate;   /* uintptr_t alignment */
      gfx_thumbnail_t camera;      /* Settings > Camera > Preview */
   } thumbnails;

   size_t (*word_wrap)(
         char *s, size_t len,
         const char *src, size_t src_len,
         int line_width, int wideglyph_width, unsigned max_lines);

   struct
   {
      materialui_playlist_icons_t playlist;  /* ptr alignment */
      gfx_surface_t *bg;
      gfx_surface_t *selection;
      gfx_surface_t *selection_medium;
      gfx_surface_t *selection_large;
      gfx_surface_t *tile_disc;
      gfx_surface_t *browser_icons[MUI_BROWSER_ICON_COUNT];
      gfx_surface_t *list[MUI_TEXTURE_LAST];
   } textures;

   menu_screensaver_t *screensaver;

   /* Status bar */
   materialui_status_bar_t status_bar; /* size_t alignment */
   size_t last_stack_size;
   size_t first_onscreen_entry;
   size_t last_onscreen_entry;
   size_t thumbnail_scan_size;
   size_t thumbnail_scan_selection;
   size_t thumbnail_scan_sidebar;
   /* Used to track scroll animations */
   size_t scroll_animation_selection;
   size_t fullscreen_thumbnail_selection;
   retro_time_t artwork_position_until;
   /* > When viewing 'desktop'-layout playlists,
    *   need to cache the index of the last
    *   selected entry so we can keep displaying
    *   its thumbnails while waiting for next
    *   to load after the selection has changed */
   size_t desktop_thumbnail_last_selection;
   /* The video size this was last laid out for, one word,
    * VIDEO_SCALE_PACK's layout. */
   unsigned last_dims;
   unsigned sys_bar_height;
   unsigned title_bar_height;
   unsigned header_shadow_height;
   unsigned selection_marker_shadow_height;
   unsigned icon_size;
   unsigned sys_bar_icon_size;
   unsigned margin;
   unsigned sys_bar_margin;
   unsigned entry_divider_width;
   unsigned sublabel_gap;
   unsigned sublabel_padding;
   unsigned settings_hint_width;
   unsigned settings_target;
   /* Navigation bar parameters
    * Note: layout width and height are convenience
    * variables used when determining usable width/
    * height for all other menu elements - e.g. when
    * navigation bar is at the bottom of the screen
    * nav_bar_screen_width is zero */
   /* The nav bar's laid-out size, one word. */
   unsigned nav_bar_layout_dims;

   unsigned ticker_x_offset;
   unsigned ticker_str_width;

   /* Touch feedback animation parameters */
   uintptr_t touch_feedback_node;
   unsigned mouse_hover_row; /* One-based; zero when outside a row. */
   unsigned touch_feedback_selection;

   unsigned thumbnail_width_max;
   unsigned thumbnail_height_max;
   materialui_landscape_optimization_t
         landscape_optimization; /* unsigned alignment */
   materialui_nav_bar_t nav_bar; /* unsigned alignment */
   /* Colour theme parameters */
   materialui_colors_t colors;   /* uint32_t alignment */
   menu_tiles_theme_t tile_theme;
   uint32_t flags;
   uint32_t context_generation;

   size_t playlist_selection[MUI_PLAYLIST_SELECTION_MAX];
   size_t playlist_selection_ptr;
   uint8_t mainmenu_selection_ptr;
   uint8_t settings_selection_ptr;

   /* Scrollbar parameters */
   materialui_scrollbar_t scrollbar;   /* int alignment */
   int cursor_size;
   /* The on-screen keyboard's text box, as VIDEO_POS_PACK's origin
    * and VIDEO_SCALE_PACK's size. Written as a unit when the box is
    * drawn and read as a unit by the pointer hit test. */
   unsigned osk_textbox_pos;
   unsigned osk_textbox_dims;
   /* Cached system bar data */
   materialui_sys_bar_cache_t sys_bar_cache; /* int alignment */
   float last_scale_factor;
   float dip_base_unit_size;
   /* Y position of the vertical scroll */
   float scroll_y;
   float thumbnail_scan_scroll;
   enum materialui_scroll_type scroll_type;
   float scroll_target;
   float content_height;
   float pointer_start_scroll_y;
   float transition_alpha;
   float transition_x_offset;
   float thumbnail_stream_delay;
   float fullscreen_thumbnail_alpha;
   float touch_feedback_alpha;
   float overscroll_velocity;
   float overscroll_target;
   uint32_t pointer_start_pos;   /* VIDEO_POS_PACK */
   size_t pointer_preview_selection;
   uintptr_t pointer_press_row;
   int pointer_press_nav_tab;
   enum materialui_header_action pointer_press_header;
   bool transition_alpha_lock;
   bool animate_tab_indicator;
   /* Set when a pending MUI_FLAG_NEED_COMPUTE was raised by something that
    * did not change the list contents - only entry geometry. The compute
    * pass then keeps the user's scroll position instead of re-deriving it
    * from the selection. */
   bool preserve_scroll_on_compute;
   bool restore_reset_scroll;
   enum msg_hash_enums reset_setting;
   float reset_scroll_y;
   bool pointer_blocked;
   bool suppress_viewer_return_hover;
   bool pointer_outside_list;
   bool ignore_launch_press;
   materialui_popup_t popup;
   bool settings_page;
   bool settings_results;
   bool pointer_press_active;
   bool viewer_back_pressed;
   bool viewer_reveal_pressed;
   bool viewer_toolbar_pressed;
   bool pointer_press_in_preview;
   bool pointer_press_cancelled;

   /* Colour theme parameters */
   enum materialui_color_theme color_theme;
   unsigned changed_setting_color;
   unsigned cutie_highlight;
   /* Unselected, then selected or touched */
   struct menu_value_tint_cache changed_tint[2];

   enum materialui_landscape_layout_optimization_type
         last_landscape_layout_optimization;
   enum materialui_list_view_type list_view_type;

   char entry_index_str[32];
   char entry_index_offset;

   /* The box's button labels as last measured */
   menu_dialog_label_widths_t label_widths;
   materialui_key_width_t key_widths[44];

   /* Borrowed from the translation table. */
   const char *missing_caption;
   uint32_t missing_caption_generation;
   int missing_caption_width;

   /* The message box's text as last wrapped and measured, by the
    * thread that draws it: a box whose text and font are unchanged
    * draws from here. len is 0 when it holds nothing. */
   struct
   {
      const char *lines[64];
      int lengths[64];
      font_data_t *font;
      size_t len;
      size_t wrapped_len;
      uint32_t font_generation;
      unsigned columns;
      unsigned wideglyph_width;
      int line_count;
      int rule_line; /* where the heading's rule goes; 0 for none */
      int longest_width;
      bool heading;
      char text[MENU_LABEL_MAX_LENGTH];
      char wrapped[MENU_LABEL_MAX_LENGTH];
   } box_wrap;

   char menu_title[NAME_MAX_LENGTH];
   char fullscreen_thumbnail_label[NAME_MAX_LENGTH];
   char savestate_thumbnail_file_path[PATH_MAX_LENGTH];
   /* Slot and state name the path above was built for: see
    * menu_savestate_thumbnail_path_update() */
   uint64_t savestate_thumbnail_key;
} materialui_handle_t;

static void hex32_to_rgba_normalized(uint32_t hex, float* rgba, float alpha)
{
   rgba[0] = rgba[4] = rgba[8]  = rgba[12] = ((hex >> 16) & 0xFF) * (1.0f / 255.0f); /* r */
   rgba[1] = rgba[5] = rgba[9]  = rgba[13] = ((hex >> 8 ) & 0xFF) * (1.0f / 255.0f); /* g */
   rgba[2] = rgba[6] = rgba[10] = rgba[14] = ((hex >> 0 ) & 0xFF) * (1.0f / 255.0f); /* b */
   rgba[3] = rgba[7] = rgba[11] = rgba[15] = alpha;
}

static const materialui_theme_t *materialui_get_theme(enum materialui_color_theme color_theme)
{
   static const materialui_theme_t materialui_theme_cutie_blue = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0x246EB9, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0x3399FF, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x3399FF, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_cyan = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0x317487, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0x5A99AB, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x39859A, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_blue = {
      /* Text (& small inline icon) colours */
      0xF2F2F2, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0x212121, /* list_text */
      0x000000, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0x0069c0, /* sys_bar_background */
      0x1976D2, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xABBDC7, /* list_highlighted_background */
      0xE1E2E1, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xc1d5e0, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0x0066BA, /* list_icon */
      0x1668B9, /* list_switch_on */
      0x6ec6ff, /* list_switch_on_background */
      0x5E686D, /* list_switch_off */
      0xbabdbe, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x0069c0, /* nav_bar_icon_active */
      0x757575, /* nav_bar_icon_passive */
      0xffffff, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x0069c0, /* scrollbar */
      0x9ea7aa, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_blue_grey = {
      /* Text (& small inline icon) colours */
      0xDEDEDE, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0x212121, /* list_text */
      0x000000, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0x34515e, /* sys_bar_background */
      0x5C7886, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xBABABA, /* list_highlighted_background */
      0xE1E2E1, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xe0e0e0, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0x34515e, /* list_icon */
      0x455A64, /* list_switch_on */
      0x8eacbb, /* list_switch_on_background */
      0x6E6E6E, /* list_switch_off */
      0xc7c7c7, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x34515e, /* nav_bar_icon_active */
      0x757575, /* nav_bar_icon_passive */
      0xffffff, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x34515e, /* scrollbar */
      0xc2c2c2, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.2f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_dark_blue = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xDEDEDE, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0x999999, /* list_hint_text */
      0xDEDEDE, /* list_hint_text_highlighted */
      0x999999, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x1F1F1F, /* title_bar_background */
      0x121212, /* list_background */
      0x34515e, /* list_highlighted_background */
      0x242424, /* nav_bar_background */
      0x1D1D1D, /* surface_background */
      0x000000, /* thumbnail_background */
      0x1D1D1D, /* side_bar_background */
      0x242424, /* status_bar_background */
      /* List icon colours */
      0x90caf9, /* list_icon */
      0x294A64, /* list_switch_on */
      0x5d99c6, /* list_switch_on_background */
      0x263238, /* list_switch_off */
      0x607d8b, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x6ec6ff, /* nav_bar_icon_active */
      0xA5B4BB, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xDEDEDE, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x3B3B3B, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x3B3B3B, /* selection_marker_shadow */
      0x90caf9, /* scrollbar */
      0x607d8b, /* divider */
      0x000000, /* screen_fade */
      0xDEDEDE, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.2f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_green = {
      /* Text (& small inline icon) colours */
      0xF2F2F2, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0x212121, /* list_text */
      0x000000, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0x087f23, /* sys_bar_background */
      0x2E7D32, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xB2BFA2, /* list_highlighted_background */
      0xE1E2E1, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xdcedc8, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0x077620, /* list_icon */
      0x338137, /* list_switch_on */
      0x80e27e, /* list_switch_on_background */
      0x646E59, /* list_switch_off */
      0xbec5b7, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x087f23, /* nav_bar_icon_active */
      0x757575, /* nav_bar_icon_passive */
      0xffffff, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x087f23, /* scrollbar */
      0xaabb97, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.15f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_red = {
      /* Text (& small inline icon) colours */
      0xDEDEDE, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0x212121, /* list_text */
      0x000000, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0xba000d, /* sys_bar_background */
      0xD32F2F, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xE3ABBE, /* list_highlighted_background */
      0xE1E2E1, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xf8bbd0, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0xba000d, /* list_icon */
      0x992A22, /* list_switch_on */
      0xff7961, /* list_switch_on_background */
      0x763A50, /* list_switch_off */
      0xc48b9f, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xba000d, /* nav_bar_icon_active */
      0x757575, /* nav_bar_icon_passive */
      0xffffff, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0xba000d, /* scrollbar */
      0xbf5f82, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.15f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_yellow = {
      /* Text (& small inline icon) colours */
      0x212121, /* on_sys_bar */
      0x000000, /* on_header */
      0x212121, /* list_text */
      0x000000, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0xc8b900, /* sys_bar_background */
      0xffeb3b, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xC9BA8D, /* list_highlighted_background */
      0xE1E2E1, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xffecb3, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0x796300, /* list_icon */
      0x826B00, /* list_switch_on */
      0xccc5af, /* list_switch_on_background */
      0x7C6B33, /* list_switch_off */
      0xccc5af, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x917900, /* nav_bar_icon_active */
      0x757575, /* nav_bar_icon_passive */
      0xFFFFFF, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x33311A, /* selection_marker_shadow */
      0x927800, /* scrollbar */
      0xcbba83, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.15f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_nvidia_shield = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xDEDEDE, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0x999999, /* list_hint_text */
      0xDEDEDE, /* list_hint_text_highlighted */
      0x999999, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x1F1F1F, /* title_bar_background */
      0x121212, /* list_background */
      0x255d00, /* list_highlighted_background */
      0x242424, /* nav_bar_background */
      0x1D1D1D, /* surface_background */
      0x000000, /* thumbnail_background */
      0x1D1D1D, /* side_bar_background */
      0x242424, /* status_bar_background */
      /* List icon colours */
      0x7ab547, /* list_icon */
      0xBFDCAA, /* list_switch_on */
      0x498515, /* list_switch_on_background */
      0x5C874B, /* list_switch_off */
      0x003d00, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x7ab547, /* nav_bar_icon_active */
      0x558b2f, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xDEDEDE, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x3B3B3B, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x3B3B3B, /* selection_marker_shadow */
      0x7ab547, /* scrollbar */
      0x498515, /* divider */
      0x000000, /* screen_fade */
      0xDEDEDE, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.2f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_materialui = {
      /* Text (& small inline icon) colours */
      0x49454F, /* on_sys_bar */
      0x1D1B20, /* on_header */
      0x212121, /* list_text */
      0x381E72, /* list_text_highlighted */
      0x5B5B5B, /* list_hint_text */
      0x212121, /* list_hint_text_highlighted */
      0x000000, /* status_bar_text */
      /* Background colours */
      0xF3EDF7, /* sys_bar_background */
      0xF3EDF7, /* title_bar_background */
      0xF5F5F6, /* list_background */
      0xC1B6D2, /* list_highlighted_background */
      0xF3EDF7, /* nav_bar_background */
      0xFFFFFF, /* surface_background */
      0x242424, /* thumbnail_background */
      0xEADDFF, /* side_bar_background */
      0x9F9FA0, /* status_bar_background */
      /* List icon colours */
      0x3700B3, /* list_icon */
      0xB7ACD4, /* list_switch_on */
      0x6750A4, /* list_switch_on_background */
      0x79747E, /* list_switch_off */
      0xE6E0E9, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x1D192B, /* nav_bar_icon_active */
      0x49454F, /* nav_bar_icon_passive */
      0xA19DA6, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xF5F5F6, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x756A83, /* scrollbar */
      0xCAC4D0, /* divider */
      0x000000, /* screen_fade */
      0xF5F5F6, /* missing_thumbnail_icon */
      0.10f,    /* header_shadow_opacity */
      0.35f,    /* landscape_border_shadow_opacity */
      0.45f,    /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_materialui_dark = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xDEDEDE, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0x999999, /* list_hint_text */
      0xDEDEDE, /* list_hint_text_highlighted */
      0x999999, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x1F1F1F, /* title_bar_background */
      0x121212, /* list_background */
      0x51455E, /* list_highlighted_background */
      0x242424, /* nav_bar_background */
      0x1D1D1D, /* surface_background */
      0x000000, /* thumbnail_background */
      0x1D1D1D, /* side_bar_background */
      0x242424, /* status_bar_background */
      /* List icon colours */
      0xbb86fc, /* list_icon */
      0x01534B, /* list_switch_on */
      0x00a895, /* list_switch_on_background */
      0xDBBFFD, /* list_switch_off */
      0x8858c8, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x03DAC6, /* nav_bar_icon_active */
      0x00a895, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xDEDEDE, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x3B3B3B, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x3B3B3B, /* selection_marker_shadow */
      0xC89EFC, /* scrollbar */
      0x03DAC6, /* divider */
      0x000000, /* screen_fade */
      0xDEDEDE, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.2f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_ozone_dark = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x373737, /* title_bar_background */
      0x2D2D2D, /* list_background */
      0x217965, /* list_highlighted_background */
      0x373737, /* nav_bar_background */
      0x333333, /* surface_background */
      0x0B0B0B, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x191919, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0x00775C, /* list_switch_on */
      0x00D8AE, /* list_switch_on_background */
      0xDCDCDC, /* list_switch_off */
      0x7D7D7D, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x00FFC5, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x242424, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xDADADA, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x9F9F9F, /* scrollbar */
      0xFFFFFF, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.05f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_nord = {
      /* Text (& small inline icon) colours */
      0xD8DEE9, /* on_sys_bar */
      0xECEFF4, /* on_header */
      0xD8DEE9, /* list_text */
      0xECEFF4, /* list_text_highlighted */
      0x93E5CC, /* list_hint_text */
      0x93E5CC, /* list_hint_text_highlighted */
      0x93E5CC, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x4C566A, /* title_bar_background */
      0x2E3440, /* list_background */
      0x585C66, /* list_highlighted_background */
      0x3B4252, /* nav_bar_background */
      0x3B4252, /* surface_background */
      0x0B0B0B, /* thumbnail_background */
      0x3f444f, /* side_bar_background */
      0x191D23, /* status_bar_background */
      /* List icon colours */
      0xD8DEE9, /* list_icon */
      0x3B4533, /* list_switch_on */
      0x7E946D, /* list_switch_on_background */
      0xDECDDB, /* list_switch_off */
      0x8A6D84, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xD8DEE9, /* nav_bar_icon_active */
      0x81A1C1, /* nav_bar_icon_passive */
      0x242A33, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xD8DEE9, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0xA0A5AD, /* scrollbar */
      0x81A1C1, /* divider */
      0x000000, /* screen_fade */
      0xD8DEE9, /* missing_thumbnail_icon */
      0.4f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.35f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_gruvbox_dark = {
      /* Text (& small inline icon) colours */
      0xA89984, /* on_sys_bar */
      0xFBF1C7, /* on_header */
      0xEBDBB2, /* list_text */
      0xFBF1C7, /* list_text_highlighted */
      0xDDA841, /* list_hint_text */
      0xFABD2F, /* list_hint_text_highlighted */
      0xD79921, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x504945, /* title_bar_background */
      0x282828, /* list_background */
      0x54514F, /* list_highlighted_background */
      0x1D2021, /* nav_bar_background */
      0x32302F, /* surface_background */
      0x0B0B0B, /* thumbnail_background */
      0x3C3836, /* side_bar_background */
      0x161616, /* status_bar_background */
      /* List icon colours */
      0xAC9E8A, /* list_icon */
      0x48490F, /* list_switch_on */
      0x98971A, /* list_switch_on_background */
      0xFDABA1, /* list_switch_off */
      0xCC241D, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xBF9137, /* nav_bar_icon_active */
      0xA89984, /* nav_bar_icon_passive */
      0x3C3836, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xEBDBB2, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x8A7E74, /* scrollbar */
      0xD5C4A1, /* divider */
      0x000000, /* screen_fade */
      0xA89984, /* missing_thumbnail_icon */
      0.4f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.35f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_solarized_dark = {
      /* Text (& small inline icon) colours */
      0x657B83, /* on_sys_bar */
      0x93A1A1, /* on_header */
      0xA1B0B0, /* list_text */
      0xB7C1C1, /* list_text_highlighted */
      0x49BDB3, /* list_hint_text */
      0x7ECCC5, /* list_hint_text_highlighted */
      0x2AA198, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x053542, /* title_bar_background */
      0x002B36, /* list_background */
      0x29525C, /* list_highlighted_background */
      0x003541, /* nav_bar_background */
      0x073642, /* surface_background */
      0x0B0B0B, /* thumbnail_background */
      0x073642, /* side_bar_background */
      0x00181E, /* status_bar_background */
      /* List icon colours */
      0x93A1A1, /* list_icon */
      0xC3CD81, /* list_switch_on */
      0x667500, /* list_switch_on_background */
      0xADB0DE, /* list_switch_off */
      0x565A9C, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x2AA198, /* nav_bar_icon_active */
      0x839496, /* nav_bar_icon_passive */
      0x00222B, /* nav_bar_icon_disabled */
      /* Screensaver */
      0x839496, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x687E85, /* scrollbar */
      0x2AA198, /* divider */
      0x000000, /* screen_fade */
      0x657B83, /* missing_thumbnail_icon */
      0.4f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.8f,     /* status_bar_shadow_opacity */
      0.35f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_green = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0x1B7B4D, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0x25A468, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x23A367, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_orange = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0xA65719, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0xD27B32, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xCE6E1F, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_pink = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0x98509E, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0xD16FD8, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xD16FD8, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_purple = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0x7745F0, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0x9E78FF, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x9268FF, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_cutie_red = {
      /* Text (& small inline icon) colours */
      0xC4C4C4, /* on_sys_bar */
      0xFFFFFF, /* on_header */
      0xFFFFFF, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xDADADA, /* list_hint_text */
      0xEEEEEE, /* list_hint_text_highlighted */
      0xDADADA, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x353535, /* title_bar_background */
      0x191919, /* list_background */
      0xCB1619, /* list_highlighted_background */
      0x282828, /* nav_bar_background */
      0x333333, /* surface_background */
      0x000000, /* thumbnail_background */
      0x333333, /* side_bar_background */
      0x0E0E0E, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0xDF6E70, /* list_switch_on */
      0x454545, /* list_switch_on_background */
      0x8C8C8C, /* list_switch_off */
      0x414141, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xF1383C, /* nav_bar_icon_active */
      0xDADADA, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xFFFFFF, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x000000, /* selection_marker_shadow */
      0x767676, /* scrollbar */
      0x727272, /* divider */
      0x000000, /* screen_fade */
      0xDADADA, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.9f,     /* status_bar_shadow_opacity */
      0.1f,     /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_virtual_boy = {
      /* Text (& small inline icon) colours */
      0xFF0000, /* on_sys_bar */
      0xFF0000, /* on_header */
      0xFF0000, /* list_text */
      0xFF5F5F, /* list_text_highlighted */
      0xFF0000, /* list_hint_text */
      0xFF5F5F, /* list_hint_text_highlighted */
      0xFF0000, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x350000, /* title_bar_background */
      0x000000, /* list_background */
      0x462626, /* list_highlighted_background */
      0x350000, /* nav_bar_background */
      0x300000, /* surface_background */
      0x250000, /* thumbnail_background */
      0x400000, /* side_bar_background */
      0x000000, /* status_bar_background */
      /* List icon colours */
      0xE92121, /* list_icon */
      0xEA2B2B, /* list_switch_on */
      0x6B0000, /* list_switch_on_background */
      0xA86969, /* list_switch_off */
      0x6B0000, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xF00000, /* nav_bar_icon_active */
      0xCC0000, /* nav_bar_icon_passive */
      0x300000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0xE60000, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x000000, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0xE60000, /* selection_marker_shadow */
      0xCC0000, /* scrollbar */
      0xE60000, /* divider */
      0x000000, /* screen_fade */
      0xE60000, /* missing_thumbnail_icon */
      0.3f,     /* header_shadow_opacity */
      0.45f,    /* landscape_border_shadow_opacity */
      0.7f,     /* status_bar_shadow_opacity */
      0.35f,    /* selection_marker_shadow_opacity */
      0.75f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_hacking_the_kernel = {
      /* Text (& small inline icon) colours */
      0x00E000, /* on_sys_bar */
      0x00E02D, /* on_header */
      0x00E000, /* list_text */
      0x00E02D, /* list_text_highlighted */
      0x83FF83, /* list_hint_text */
      0x83FF83, /* list_hint_text_highlighted */
      0x83FF83, /* status_bar_text */
      /* Background colours */
      0x000000, /* sys_bar_background */
      0x003400, /* title_bar_background */
      0x000000, /* list_background */
      0x0F3A28, /* list_highlighted_background */
      0x002200, /* nav_bar_background */
      0x022F1C, /* surface_background */
      0x001100, /* thumbnail_background */
      0x022F1C, /* side_bar_background */
      0x002200, /* status_bar_background */
      /* List icon colours */
      0x089008, /* list_icon */
      0xA4E63A, /* list_switch_on */
      0x4A8500, /* list_switch_on_background */
      0x70B799, /* list_switch_off */
      0x02663C, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0x00E02D, /* nav_bar_icon_active */
      0x008C00, /* nav_bar_icon_passive */
      0x000000, /* nav_bar_icon_disabled */
      /* Screensaver */
      0x00E000, /* screensaver_tint */
      /* Misc. colours */
      0x000000, /* header_shadow */
      0x08ED8D, /* landscape_border_shadow */
      0x000000, /* status_bar_shadow */
      0x00FF00, /* selection_marker_shadow */
      0x008C00, /* scrollbar */
      0x006F00, /* divider */
      0x000000, /* screen_fade */
      0x008C00, /* missing_thumbnail_icon */
      0.8f,     /* header_shadow_opacity */
      0.2f,     /* landscape_border_shadow_opacity */
      1.0f,     /* status_bar_shadow_opacity */
      0.12f,    /* selection_marker_shadow_opacity */
      0.85f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_gray_dark = {
      /* Text (& small inline icon) colours */
      0x808080, /* on_sys_bar */
      0xC0C0C0, /* on_header */
      0xC0C0C0, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0x939393, /* list_hint_text */
      0xA7A7A7, /* list_hint_text_highlighted */
      0x808080, /* status_bar_text */
      /* Background colours */
      0x101010, /* sys_bar_background */
      0x101010, /* title_bar_background */
      0x101010, /* list_background */
      0x3D3D3D, /* list_highlighted_background */
      0x101010, /* nav_bar_background */
      0x202020, /* surface_background */
      0x020202, /* thumbnail_background */
      0x101010, /* side_bar_background */
      0x101010, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0xFFFFFF, /* list_switch_on */
      0x202020, /* list_switch_on_background */
      0x6A6A6A, /* list_switch_off */
      0x202020, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xFFFFFF, /* nav_bar_icon_active */
      0x606060, /* nav_bar_icon_passive */
      0x303030, /* nav_bar_icon_disabled */
      /* Screensaver */
      0x101010, /* screensaver_tint */
      /* Misc. colours */
      0x202020, /* header_shadow */
      0x202020, /* landscape_border_shadow */
      0x202020, /* status_bar_shadow */
      0x202020, /* selection_marker_shadow */
      0x909090, /* scrollbar */
      0x101010, /* divider */
      0x020202, /* screen_fade */
      0x202020, /* missing_thumbnail_icon */
      0.0f,     /* header_shadow_opacity */
      0.0f,     /* landscape_border_shadow_opacity */
      0.0f,     /* status_bar_shadow_opacity */
      0.0f,     /* selection_marker_shadow_opacity */
      0.95f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_gray_light = {
      /* Text (& small inline icon) colours */
      0x909090, /* on_sys_bar */
      0xC0C0C0, /* on_header */
      0xC0C0C0, /* list_text */
      0xFFFFFF, /* list_text_highlighted */
      0xA3A3A3, /* list_hint_text */
      0xB8B8B8, /* list_hint_text_highlighted */
      0x909090, /* status_bar_text */
      /* Background colours */
      0x202020, /* sys_bar_background */
      0x202020, /* title_bar_background */
      0x202020, /* list_background */
      0x494949, /* list_highlighted_background */
      0x202020, /* nav_bar_background */
      0x202020, /* surface_background */
      0x020202, /* thumbnail_background */
      0x202020, /* side_bar_background */
      0x202020, /* status_bar_background */
      /* List icon colours */
      0xFFFFFF, /* list_icon */
      0xFFFFFF, /* list_switch_on */
      0x303030, /* list_switch_on_background */
      0x797979, /* list_switch_off */
      0x303030, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xFFFFFF, /* nav_bar_icon_active */
      0x808080, /* nav_bar_icon_passive */
      0x303030, /* nav_bar_icon_disabled */
      /* Screensaver */
      0x101010, /* screensaver_tint */
      /* Misc. colours */
      0x202020, /* header_shadow */
      0x202020, /* landscape_border_shadow */
      0x202020, /* status_bar_shadow */
      0x202020, /* selection_marker_shadow */
      0x909090, /* scrollbar */
      0x202020, /* divider */
      0x020202, /* screen_fade */
      0x202020, /* missing_thumbnail_icon */
      0.0f,     /* header_shadow_opacity */
      0.0f,     /* landscape_border_shadow_opacity */
      0.0f,     /* status_bar_shadow_opacity */
      0.0f,     /* selection_marker_shadow_opacity */
      0.95f     /* screen_fade_opacity */
   };

   static const materialui_theme_t materialui_theme_dracula = {
      /* Text (& small inline icon) colours */
      0xF8F8F2, /* on_sys_bar */
      0xFF79C6, /* on_header */
      0xF8F8F2, /* list_text */
      0xF8F8F2, /* list_text_highlighted */
      0xF8F8F2, /* list_hint_text */
      0xF8F8F2, /* list_hint_text_highlighted */
      0x8998C4, /* status_bar_text */
      /* Background colours */
      0x1E2029, /* sys_bar_background */
      0x1E2029, /* title_bar_background */
      0x282A36, /* list_background */
      0x535668, /* list_highlighted_background */
      0x1E2029, /* nav_bar_background */
      0x282A36, /* surface_background */
      0x282A36, /* thumbnail_background */
      0x282A36, /* side_bar_background */
      0x282A36, /* status_bar_background */
      /* List icon colours */
      0xF8F8F2, /* list_icon */
      0x50FA7B, /* list_switch_on */
      0x6272A4, /* list_switch_on_background */
      0xFFBFBF, /* list_switch_off */
      0x6272A4, /* list_switch_off_background */
      /* Navigation bar icon colours */
      0xFF79C6, /* nav_bar_icon_active */
      0xF8F8F2, /* nav_bar_icon_passive */
      0x1E2029, /* nav_bar_icon_disabled */
      /* Screensaver */
      0x282A36, /* screensaver_tint */
      /* Misc. colours */
      0x44475A, /* header_shadow */
      0x44475A, /* landscape_border_shadow */
      0x44475A, /* status_bar_shadow */
      0x44475A, /* selection_marker_shadow */
      0x7785B0, /* scrollbar */
      0x1E2029, /* divider */
      0x282A36, /* screen_fade */
      0x282A36, /* missing_thumbnail_icon */
      0.0f,     /* header_shadow_opacity */
      0.0f,     /* landscape_border_shadow_opacity */
      0.0f,     /* status_bar_shadow_opacity */
      0.0f,     /* selection_marker_shadow_opacity */
      0.95f     /* screen_fade_opacity */
   };

   switch (color_theme)
   {
      case MATERIALUI_THEME_BLUE:
         return &materialui_theme_blue;
      case MATERIALUI_THEME_BLUE_GREY:
         return &materialui_theme_blue_grey;
      case MATERIALUI_THEME_DARK_BLUE:
         return &materialui_theme_dark_blue;
      case MATERIALUI_THEME_GREEN:
         return &materialui_theme_green;
      case MATERIALUI_THEME_RED:
         return &materialui_theme_red;
      case MATERIALUI_THEME_YELLOW:
         return &materialui_theme_yellow;
      case MATERIALUI_THEME_NVIDIA_SHIELD:
         return &materialui_theme_nvidia_shield;
      case MATERIALUI_THEME_MATERIALUI:
         return &materialui_theme_materialui;
      case MATERIALUI_THEME_MATERIALUI_DARK:
         return &materialui_theme_materialui_dark;
      case MATERIALUI_THEME_OZONE_DARK:
         return &materialui_theme_ozone_dark;
      case MATERIALUI_THEME_NORD:
         return &materialui_theme_nord;
      case MATERIALUI_THEME_GRUVBOX_DARK:
         return &materialui_theme_gruvbox_dark;
      case MATERIALUI_THEME_SOLARIZED_DARK:
         return &materialui_theme_solarized_dark;
      case MATERIALUI_THEME_CUTIE_BLUE:
         return &materialui_theme_cutie_blue;
      case MATERIALUI_THEME_CUTIE_CYAN:
         return &materialui_theme_cutie_cyan;
      case MATERIALUI_THEME_CUTIE_GREEN:
         return &materialui_theme_cutie_green;
      case MATERIALUI_THEME_CUTIE_ORANGE:
         return &materialui_theme_cutie_orange;
      case MATERIALUI_THEME_CUTIE_PINK:
         return &materialui_theme_cutie_pink;
      case MATERIALUI_THEME_CUTIE_PURPLE:
         return &materialui_theme_cutie_purple;
      case MATERIALUI_THEME_CUTIE_RED:
         return &materialui_theme_cutie_red;
      case MATERIALUI_THEME_VIRTUAL_BOY:
         return &materialui_theme_virtual_boy;
      case MATERIALUI_THEME_HACKING_THE_KERNEL:
         return &materialui_theme_hacking_the_kernel;
      case MATERIALUI_THEME_GRAY_DARK:
         return &materialui_theme_gray_dark;
      case MATERIALUI_THEME_GRAY_LIGHT:
         return &materialui_theme_gray_light;
      case MATERIALUI_THEME_DRACULA:
         return &materialui_theme_dracula;
      default:
         break;
   }

   return &materialui_theme_blue;
}

typedef struct
{
   uint16_t dst;   /* byte offset into materialui_colors_t */
   uint8_t  src;   /* byte offset into materialui_theme_t  */
   uint8_t  alpha;
} materialui_color_map_t;

#define MUI_COLOR_MAP(s, d, a) \
   { (uint16_t)offsetof(materialui_colors_t, d), \
     (uint8_t)offsetof(materialui_theme_t, s), (a) }

typedef char materialui_color_map_src_check[
   (sizeof(materialui_theme_t) <= 256) ? 1 : -1];

static const materialui_color_map_t materialui_color_map[] = {
   MUI_COLOR_MAP(sys_bar_background, sys_bar_background, 1),
   MUI_COLOR_MAP(title_bar_background, title_bar_background, 1),
   MUI_COLOR_MAP(list_background, list_background, 1),
   MUI_COLOR_MAP(list_highlighted_background, list_highlighted_background, 1),
   MUI_COLOR_MAP(nav_bar_background, nav_bar_background, 1),
   MUI_COLOR_MAP(surface_background, surface_background, 1),
   MUI_COLOR_MAP(thumbnail_background, thumbnail_background, 1),
   MUI_COLOR_MAP(side_bar_background, side_bar_background, 1),
   MUI_COLOR_MAP(status_bar_background, status_bar_background, 1),
   MUI_COLOR_MAP(on_sys_bar, sys_bar_icon, 1),
   MUI_COLOR_MAP(on_header, header_icon, 1),
   MUI_COLOR_MAP(list_icon, list_icon, 1),
   MUI_COLOR_MAP(list_switch_on, list_switch_on, 1),
   MUI_COLOR_MAP(list_switch_on_background, list_switch_on_background, 1),
   MUI_COLOR_MAP(list_switch_off, list_switch_off, 1),
   MUI_COLOR_MAP(list_switch_off_background, list_switch_off_background, 1),
   MUI_COLOR_MAP(nav_bar_icon_active, nav_bar_icon_active, 1),
   MUI_COLOR_MAP(nav_bar_icon_passive, nav_bar_icon_passive, 1),
   MUI_COLOR_MAP(nav_bar_icon_disabled, nav_bar_icon_disabled, 1),
   MUI_COLOR_MAP(header_shadow, header_shadow, 0),
   MUI_COLOR_MAP(landscape_border_shadow, landscape_border_shadow_left, 0),
   MUI_COLOR_MAP(landscape_border_shadow, landscape_border_shadow_right, 0),
   MUI_COLOR_MAP(status_bar_shadow, status_bar_shadow, 0),
   MUI_COLOR_MAP(selection_marker_shadow, selection_marker_shadow_top, 0),
   MUI_COLOR_MAP(selection_marker_shadow, selection_marker_shadow_bottom, 0),
   MUI_COLOR_MAP(scrollbar, scrollbar, 1),
   MUI_COLOR_MAP(divider, divider, 1),
   MUI_COLOR_MAP(divider, entry_divider, 1),
   MUI_COLOR_MAP(missing_thumbnail_icon, missing_thumbnail_icon, 1),
};

static unsigned materialui_highlight_color(enum materialui_color_theme theme,
      const materialui_theme_t *palette, unsigned custom)
{
   if (MATERIALUI_THEME_IS_CUTIE(theme) && custom <= 0xFFFFFFu)
      return custom;
   return palette->list_highlighted_background;
}

/* Linearize sRGB only when resolving a user-supplied Cutie row fill. */
static double materialui_linear_channel(unsigned channel)
{
   double value = (channel & 255) / 255.0;
   return value <= 0.04045 ? value / 12.92
         : pow((value + 0.055) / 1.055, 2.4);
}

static void materialui_prepare_colors(
      materialui_handle_t *mui, enum materialui_color_theme color_theme)
{
   const materialui_theme_t *current_theme = materialui_get_theme(color_theme);
   size_t i;

   unsigned surface = 0, focus = 0;
   materialui_theme_t palette = *current_theme;

   mui->cutie_highlight = config_get_ptr()->uints.menu_materialui_cutie_highlight;
   palette.list_highlighted_background = materialui_highlight_color(
         color_theme, current_theme, mui->cutie_highlight);
   if (palette.list_highlighted_background != current_theme->list_highlighted_background)
   {
      unsigned fill = palette.list_highlighted_background;
      double luma = 0.2126 * materialui_linear_channel(fill >> 16)
                  + 0.7152 * materialui_linear_channel(fill >> 8)
                  + 0.0722 * materialui_linear_channel(fill);
      /* Pick the higher contrast of black and white for arbitrary fills. */
      palette.list_text_highlighted = luma > 0.17913 ? 0 : 0xFFFFFF;
      palette.list_hint_text_highlighted = palette.list_text_highlighted;
   }
   current_theme = &palette;

   /* Parse theme colours */

   /* > Text (& small inline icon) colours */
   mui->colors.sys_bar_text               = (current_theme->on_sys_bar                 << 8) | 0xFF;
   mui->colors.header_text                = (current_theme->on_header                  << 8) | 0xFF;
   mui->colors.list_text                  = (current_theme->list_text                  << 8) | 0xFF;
   mui->colors.list_text_highlighted      = (current_theme->list_text_highlighted      << 8) | 0xFF;
   mui->colors.list_hint_text             = (current_theme->list_hint_text             << 8) | 0xFF;
   mui->colors.list_hint_text_highlighted = (current_theme->list_hint_text_highlighted << 8) | 0xFF;
   mui->colors.status_bar_text            = (current_theme->status_bar_text            << 8) | 0xFF;
   /* Disabled color */
   mui->colors.disabled_text              = (current_theme->list_text                  << 8) | 0x7F;

   mui->tile_theme.background    = current_theme->list_background;
   mui->tile_theme.header        = current_theme->title_bar_background;
   mui->tile_theme.selection     = current_theme->list_highlighted_background;
   mui->tile_theme.accent        = current_theme->list_switch_on;
   mui->tile_theme.scrollbar     = current_theme->scrollbar;
   mui->tile_theme.button        = current_theme->list_highlighted_background;
   mui->tile_theme.button_icon   = current_theme->list_text_highlighted;
   mui->tile_theme.header_text   = mui->colors.header_text;
   mui->tile_theme.counter       = mui->colors.header_text;
   mui->tile_theme.text          = mui->colors.list_text;
   mui->tile_theme.selected_text = mui->colors.list_text_highlighted;
   mui->tile_theme.hint          = mui->colors.list_hint_text;
   mui->tile_theme.selected_hint = mui->colors.list_hint_text_highlighted;
   /* Precompose the same 8% hover layer used by list rows. */
   mui->tile_theme.hover = mui->tile_theme.button_hover = 0;
   for (i = 0; i < 24; i += 8)
   {
      unsigned bg = (mui->tile_theme.background >> i) & 255;
      unsigned fg = (current_theme->list_text >> i) & 255;
      unsigned button = (mui->tile_theme.button >> i) & 255;
      unsigned icon = (mui->tile_theme.button_icon >> i) & 255;
      unsigned accent = (current_theme->list_switch_on >> i) & 255;
      /* Keep the menu close to the list tone across light and dark palettes. */
      unsigned tone = (93 * bg + 4 * fg + 3 * accent + 50) / 100;
      surface |= tone << i;
      focus |= ((90 * tone + 10 * fg + 50) / 100) << i;
      mui->tile_theme.hover |= ((92 * bg + 8 * fg + 50) / 100) << i;
      mui->tile_theme.button_hover |= ((92 * button + 8 * icon + 50) / 100) << i;
   }

   for (i = 0; i < ARRAY_SIZE(materialui_color_map); i++)
   {
      const materialui_color_map_t *m = &materialui_color_map[i];
      hex32_to_rgba_normalized(
            *(const uint32_t*)((const char*)current_theme + m->src),
            (float*)((char*)&mui->colors + m->dst),
            (float)m->alpha);
   }

   hex32_to_rgba_normalized(surface, mui->colors.popup_surface, 1.0f);
   hex32_to_rgba_normalized(focus, mui->colors.popup_focus, 1.0f);
   hex32_to_rgba_normalized(current_theme->list_text, mui->colors.popup_ink, 1.0f);
   hex32_to_rgba_normalized(current_theme->list_text, mui->colors.row_hover_color, 0.08f);
   hex32_to_rgba_normalized(current_theme->nav_bar_icon_passive, mui->colors.nav_hover_color, 0.08f);
   /* M3 pairs a secondary container with its own foreground colour. */
   hex32_to_rgba_normalized(color_theme == MATERIALUI_THEME_MATERIALUI
         ? 0xE8DEF8 : current_theme->nav_bar_icon_active,
         mui->colors.nav_bar_indicator, 1.0f);

   /* Have to record nominal screen fade opacity,
    * since the actual value is set dynamically
    * (based on animation transitions) */
   mui->colors.screen_fade_opacity = current_theme->screen_fade_opacity;
   hex32_to_rgba_normalized(
            current_theme->screen_fade,
            mui->colors.screen_fade, mui->colors.screen_fade_opacity);

   /* Shadow colours require special handling
    * (since they are gradients) */
   mui->colors.header_shadow[11]                 = current_theme->header_shadow_opacity;
   mui->colors.header_shadow[15]                 = current_theme->header_shadow_opacity;
   mui->colors.landscape_border_shadow_left[7]   = current_theme->landscape_border_shadow_opacity;
   mui->colors.landscape_border_shadow_left[15]  = current_theme->landscape_border_shadow_opacity;
   mui->colors.landscape_border_shadow_right[3]  = current_theme->landscape_border_shadow_opacity;
   mui->colors.landscape_border_shadow_right[11] = current_theme->landscape_border_shadow_opacity;
   mui->colors.landscape_border_shadow_opacity   = current_theme->landscape_border_shadow_opacity;
   mui->colors.status_bar_shadow[11]             = current_theme->status_bar_shadow_opacity;
   mui->colors.status_bar_shadow[15]             = current_theme->status_bar_shadow_opacity;
   mui->colors.status_bar_shadow_opacity         = current_theme->status_bar_shadow_opacity;
   mui->colors.selection_marker_shadow_top[11]   = current_theme->selection_marker_shadow_opacity;
   mui->colors.selection_marker_shadow_top[15]   = current_theme->selection_marker_shadow_opacity;
   mui->colors.selection_marker_shadow_bottom[3] = current_theme->selection_marker_shadow_opacity;
   mui->colors.selection_marker_shadow_bottom[7] = current_theme->selection_marker_shadow_opacity;
   mui->colors.selection_marker_shadow_opacity   = current_theme->selection_marker_shadow_opacity;

   /* Screensaver 'tint' */
   mui->colors.screensaver_tint = current_theme->screensaver_tint;

   /* Flags */
   if (current_theme->divider == current_theme->list_background)
      mui->flags |= MUI_FLAG_COL_DIVIDER_IS_LIST_BG;
}

static const char *materialui_texture_path(unsigned id)
{
   switch (id)
   {
      case MUI_TEXTURE_POINTER:
         return "pointer.png";
      case MUI_TEXTURE_BACK:
         return "back.png";
      case MUI_TEXTURE_SWITCH_ON:
         return "switch_on.png";
      case MUI_TEXTURE_SWITCH_OFF:
         return "switch_off.png";
      case MUI_TEXTURE_SWITCH_BG:
         return "switch_bg.png";
      case MUI_TEXTURE_TAB_MAIN:
         return "main_tab_passive.png";
      case MUI_TEXTURE_TAB_PLAYLISTS:
         return "playlists_tab_passive.png";
      case MUI_TEXTURE_TAB_SETTINGS:
         return "settings_tab_passive.png";
      case MUI_TEXTURE_TAB_BACK:
         return "back_tab.png";
      case MUI_TEXTURE_TAB_RESUME:
         return "resume_tab.png";
      case MUI_TEXTURE_KEY:
         return "key.png";
      case MUI_TEXTURE_KEY_HOVER:
         return "key-hover.png";
      case MUI_TEXTURE_FILE_BROWSER_SETTINGS:
         return "file_browser_settings.png";
      case MUI_TEXTURE_FOLDER:
         return "folder.png";
      case MUI_TEXTURE_PARENT_DIRECTORY:
         return "parent_directory.png";
      case MUI_TEXTURE_IMAGE:
         return "image.png";
      case MUI_TEXTURE_MUSIC:
         return "music.png";
      case MUI_TEXTURE_VIDEO:
         return "video.png";
      case MUI_TEXTURE_ARCHIVE:
         return "archive.png";
      case MUI_TEXTURE_QUIT:
         return "quit.png";
      case MUI_TEXTURE_NETPLAY:
         return "netplay.png";
      case MUI_TEXTURE_CORES:
         return "cores.png";
      case MUI_TEXTURE_CONTROLS:
         return "controls.png";
      case MUI_TEXTURE_RESUME:
         return "resume.png";
      case MUI_TEXTURE_RESTART:
         return "restart.png";
      case MUI_TEXTURE_CLOSE:
         return "close.png";
      case MUI_TEXTURE_CORE_OPTIONS:
         return "core_options.png";
      case MUI_TEXTURE_CORE_CHEAT_OPTIONS:
         return "core_cheat_options.png";
      case MUI_TEXTURE_SHADERS:
         return "shaders.png";
      case MUI_TEXTURE_ADD_TO_FAVORITES:
         return "add_to_favorites.png";
      case MUI_TEXTURE_RUN:
         return "run.png";
      case MUI_TEXTURE_RENAME:
         return "rename.png";
      case MUI_TEXTURE_DATABASE:
         return "database.png";
      case MUI_TEXTURE_ADD_TO_MIXER:
         return "add_to_mixer.png";
      case MUI_TEXTURE_SCAN:
         return "scan.png";
      case MUI_TEXTURE_REMOVE:
         return "remove.png";
      case MUI_TEXTURE_START_CORE:
         return "start_core.png";
      case MUI_TEXTURE_STATE_SLOT:
         return "state_slot.png";
      case MUI_TEXTURE_LOAD_STATE:
         return "load_state.png";
      case MUI_TEXTURE_SAVE_STATE:
         return "save_state.png";
      case MUI_TEXTURE_UNDO_LOAD_STATE:
         return "undo_load_state.png";
      case MUI_TEXTURE_UNDO_SAVE_STATE:
         return "undo_save_state.png";
      case MUI_TEXTURE_DISK:
         return "disk.png";
      case MUI_TEXTURE_EJECT:
         return "eject.png";
      case MUI_TEXTURE_CHECKMARK:
         return "menu_check.png";
      case MUI_TEXTURE_FAST_FORWARD:
         return "fast_forward.png";
      case MUI_TEXTURE_BLUETOOTH:
         return "bluetooth.png";
      case MUI_TEXTURE_USER:
         return "user.png";
      case MUI_TEXTURE_ACCESSIBILITY:
         return "accessibility.png";
      case MUI_TEXTURE_QUALITY:
         return "quality.png";
      case MUI_TEXTURE_RECORDING:
         return "recording.png";
#if defined(HAVE_ONLINE_UPDATER) || defined(HAVE_CHEEVOS)
      case MUI_TEXTURE_EXPERIMENTAL:
         return "experimental.png";
#endif
#if HAVE_CLOUDSYNC
      case MUI_TEXTURE_CLOUD:
         return "cloud.png";
#endif
      case MUI_TEXTURE_SORT:
         return "sort.png";
      case MUI_TEXTURE_LOCATION:
         return "location.png";
      case MUI_TEXTURE_CAMERA:
         return "camera.png";
#ifdef HAVE_TRANSLATE
      case MUI_TEXTURE_AI_SERVICE:
         return "ai_service.png";
#endif
#ifdef HAVE_NETWORKING
      case MUI_TEXTURE_SERVER:
         return "server.png";
      case MUI_TEXTURE_NETWORK:
         return "network.png";
#endif
#ifdef HAVE_OVERLAY
      case MUI_TEXTURE_TOUCH_TWO:
         return "touch_two.png";
      case MUI_TEXTURE_TOUCH_THREE:
         return "touch_three.png";
      case MUI_TEXTURE_TOUCH_FOUR:
         return "touch_four.png";
      case MUI_TEXTURE_LIGHTGUN:
         return "lightgun.png";
#endif
      case MUI_TEXTURE_KEYBOARD:
         return "keyboard.png";
      case MUI_TEXTURE_MOUSE:
         return "mouse.png";
      case MUI_TEXTURE_DPAD:
         return "dpad.png";
      case MUI_TEXTURE_PULSE:
         return "pulse.png";
      case MUI_TEXTURE_AXIS_THRESHOLD:
         return "axis_threshold.png";
      case MUI_TEXTURE_TRIGGER_RANGE:
         return "trigger_range.png";
      case MUI_TEXTURE_TRIGGER_ZONE:
         return "trigger_zone.png";
      case MUI_TEXTURE_ANTI_ZONE:
         return "anti_zone.png";
      case MUI_TEXTURE_SENSITIVITY:
         return "sensitivity.png";
      case MUI_TEXTURE_OUTER_ZONE:
         return "outer_zone.png";
      case MUI_TEXTURE_RESPONSE_CURVE:
         return "response_curve.png";
      case MUI_TEXTURE_TAP:
         return "tap.png";
      case MUI_TEXTURE_SWAP:
         return "swap.png";
      case MUI_TEXTURE_LEFT_STICK:
         return "left_stick.png";
      case MUI_TEXTURE_RIGHT_STICK:
         return "right_stick.png";
      case MUI_TEXTURE_HEADPHONES:
         return "headphones.png";
      case MUI_TEXTURE_MIDI_INPUT:
         return "midi_input.png";
      case MUI_TEXTURE_MIDI_OUTPUT:
         return "midi_output.png";
#ifdef HAVE_AUDIOMIXER
      case MUI_TEXTURE_STOP:
         return "stop.png";
      case MUI_TEXTURE_PLAY_NEXT:
         return "play_next.png";
#endif
      case MUI_TEXTURE_PRIORITY:
         return "priority.png";
      case MUI_TEXTURE_WAVEFORM:
         return "waveform.png";
      case MUI_TEXTURE_MUTE:
         return "mute.png";
      case MUI_TEXTURE_MIXER_MUTE:
         return "mixer_mute.png";
      case MUI_TEXTURE_REWIND:
         return "rewind.png";
      case MUI_TEXTURE_SLOW_MOTION:
         return "slow_motion.png";
      case MUI_TEXTURE_REWIND_MUTE:
         return "rewind_mute.png";
      case MUI_TEXTURE_FAST_FORWARD_MUTE:
         return "fast_forward_mute.png";
      case MUI_TEXTURE_SPEAKER:
         return "speaker.png";
      case MUI_TEXTURE_MICROPHONE:
         return "microphone.png";
      case MUI_TEXTURE_MIXER:
         return "mixer.png";
      case MUI_TEXTURE_BRIGHTNESS:
         return "brightness.png";
      case MUI_TEXTURE_OPACITY:
         return "opacity.png";
      case MUI_TEXTURE_AXIS_X:
         return "axis_x.png";
      case MUI_TEXTURE_AXIS_Y:
         return "axis_y.png";
      case MUI_TEXTURE_MONITOR:
         return "monitor.png";
      case MUI_TEXTURE_SCALING:
         return "scaling.png";
      case MUI_TEXTURE_GAME_SCREENS:
         return "game_screens.png";
      case MUI_TEXTURE_STEREO:
         return "stereo.png";
      case MUI_TEXTURE_PAUSE:
         return "pause.png";
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
      case MUI_TEXTURE_PASSPHRASE:
         return "passphrase.png";
#endif
      case MUI_TEXTURE_LOCK:
         return "lock.png";
      case MUI_TEXTURE_FONT:
         return "font.png";
      case MUI_TEXTURE_SCALE:
         return "scale.png";
      case MUI_TEXTURE_APPEARANCE:
         return "appearance.png";
      case MUI_TEXTURE_VISIBILITY:
         return "visibility.png";
      case MUI_TEXTURE_USER_INTERFACE:
         return "user_interface.png";
      case MUI_TEXTURE_ONSCREEN_DISPLAY:
         return "onscreen_display.png";
      case MUI_TEXTURE_ONSCREEN_NOTIFICATIONS:
         return "onscreen_notifications.png";
      case MUI_TEXTURE_ONSCREEN_OVERLAY:
         return "onscreen_overlay.png";
      case MUI_TEXTURE_DIRECTORY:
         return "directory.png";
      case MUI_TEXTURE_DRIVERS:
         return "drivers.png";
      case MUI_TEXTURE_LATENCY:
         return "latency.png";
      case MUI_TEXTURE_LOGGING:
         return "logging.png";
      case MUI_TEXTURE_POWER_MANAGEMENT:
         return "power_management.png";
#ifdef HAVE_CHEEVOS
      case MUI_TEXTURE_PODIUM:
         return "podium.png";
      case MUI_TEXTURE_ACHIEVEMENTS:
         return "achievements.png";
#endif
      case MUI_TEXTURE_TAKE_SCREENSHOT:
         return "take_screenshot.png";
      case MUI_TEXTURE_CONFIGURATIONS:
         return "configurations.png";
      case MUI_TEXTURE_LOAD_CONTENT:
         return "load_content.png";
      case MUI_TEXTURE_UPDATER:
         return "update.png";
      case MUI_TEXTURE_QUICKMENU:
         return "quickmenu.png";
      case MUI_TEXTURE_HISTORY:
         return "history.png";
      case MUI_TEXTURE_INFO:
         return "information.png";
      case MUI_TEXTURE_ADD:
         return "add.png";
      case MUI_TEXTURE_SETTINGS:
         return "settings.png";
      case MUI_TEXTURE_FILE:
         return "file.png";
      case MUI_TEXTURE_PLAYLIST:
         return "playlist.png";
      case MUI_TEXTURE_SEARCH:
         return "search.png";
      case MUI_TEXTURE_BATTERY_CRITICAL:
         return "battery_critical.png";
      case MUI_TEXTURE_BATTERY_20:
         return "battery_20.png";
      case MUI_TEXTURE_BATTERY_30:
         return "battery_30.png";
      case MUI_TEXTURE_BATTERY_50:
         return "battery_50.png";
      case MUI_TEXTURE_BATTERY_60:
         return "battery_60.png";
      case MUI_TEXTURE_BATTERY_80:
         return "battery_80.png";
      case MUI_TEXTURE_BATTERY_90:
         return "battery_90.png";
      case MUI_TEXTURE_BATTERY_100:
         return "battery_100.png";
      case MUI_TEXTURE_BATTERY_CHARGING:
         return "battery_charging.png";
      case MUI_TEXTURE_SWITCH_VIEW:
         return "switch_view.png";
   }

   return NULL;
}

/* ==============================
 * Playlist icons START
 * ============================== */

static void materialui_context_destroy_playlist_icons(materialui_handle_t *mui)
{
   size_t i;
   for (i = 0; i < mui->textures.playlist.size; i++)
   {
      gfx_surface_free(mui->textures.playlist.icons[i].image);
      mui->textures.playlist.icons[i].image = NULL;
   }
}

/* The cache holds basenames, so only the last extension needs
 * replacing. Leave the buffer untouched if the PNG name will not fit. */
static bool materialui_playlist_artwork_name(char *out, size_t size,
      const char *name)
{
   const char *dot = strrchr(name, '.');
   size_t stem = dot ? (size_t)(dot - name) : strlen(name);
   if (size < sizeof(".png") || stem > size - sizeof(".png"))
      return false;
   memcpy(out, name, stem);
   memcpy(out + stem, ".png", sizeof(".png"));
   return true;
}

static void materialui_submit_playlist_icons(
      materialui_handle_t *mui, char *texpath, size_t capacity)
{
   size_t i, prefix;
   uint32_t *scratch = NULL;
   bool supports_rgba;
   enum texture_filter_type filter;

   /* Keep the directory and its platform separator across the batch.
    * Only the filename changes between submissions. */
   prefix = *texpath ? fill_pathname_slash(texpath, capacity) : 0;
   supports_rgba = gfx_surface_wants_rgba();
   filter = gfx_display_texture_filter();

   for (i = 0; i < mui->textures.playlist.size; i++)
   {
      materialui_playlist_icon_t *icon = &mui->textures.playlist.icons[i];
      char name[128];
      const char *dot = strrchr(icon->playlist_file, '.');
      size_t len = dot ? (size_t)(dot - icon->playlist_file) : strlen(icon->playlist_file);
      /* A failed decode leaves a surface's current texture intact.
       * Retire old uploads before requesting the replacement. Pending
       * decodes alone are superseded by the surface generation. */
      if (icon->image && (icon->image->handle || icon->image->inflight))
      {
         gfx_surface_free(icon->image);
         icon->image = NULL;
      }
      if (len < sizeof(name))
      {
         memcpy(name, icon->playlist_file, len);
         name[len] = '\0';
         /* Playlist rows use the theme's icon tint for both generated
          * masks and external artwork. Keep platform colours for tiles. */
         if (menu_core_art_upload(&icon->image,
               menu_playlist_icon_id(name), MENU_ART_MONO, &scratch,
               mui->textures.playlist.size))
            continue;
      }
      if (prefix && prefix < capacity - 1
            && materialui_playlist_artwork_name(texpath + prefix,
               capacity - prefix, icon->playlist_file)
            && gfx_surface_submit_path(gfx_surface_still(&icon->image, filter),
               texpath, supports_rgba))
         continue;

      /* No replacement was queued. Retire any previous request so its
       * completion cannot restore artwork from the old directory. */
      gfx_surface_free(icon->image);
      icon->image = NULL;
   }
   free(scratch);
}

static void materialui_context_reset_playlist_icons(materialui_handle_t *mui)
{
   char texpath[PATH_MAX_LENGTH];
   if (!mui->textures.playlist.size)
      return;

   /* Unrecognized playlists still use the configured artwork directory. */
   texpath[0] = 0;
   fill_pathname_application_special(texpath, sizeof(texpath),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_OZONE_ICONS);
   materialui_submit_playlist_icons(mui, texpath, sizeof(texpath));
}

static void materialui_free_playlist_icon_list(materialui_handle_t *mui)
{
   materialui_context_destroy_playlist_icons(mui);
   RETRO_ARRAY_FREE(mui->textures.playlist.names, mui->textures.playlist.names_size);
   free(mui->textures.playlist.icons);
   mui->textures.playlist.icons = NULL;
   mui->textures.playlist.size  = 0;
}

static int materialui_compare_playlist_icons(const void *a, const void *b)
{
   const materialui_playlist_icon_t *left  = (const materialui_playlist_icon_t*)a;
   const materialui_playlist_icon_t *right = (const materialui_playlist_icon_t*)b;
   return strcmp(left->playlist_file, right->playlist_file);
}

static bool materialui_collect_playlist_name(void *ctx, const char *name, int type)
{
   materialui_playlist_icons_t *cache = (materialui_playlist_icons_t*)ctx;
   size_t len = strlen(name);
   size_t pos = cache->names_size.count;
   if (!len || string_ends_with_size(name, "_history.lpl", len, STRLEN_CONST("_history.lpl"))
         || string_is_equal(name, FILE_PATH_CONTENT_FAVORITES))
      return true;
   if (len >= SIZE_MAX - pos || RETRO_ARRAY_RESIZE(char, cache->names, cache->names_size, pos + len + 1) != pos + len + 1)
      return false;
   memcpy(cache->names + pos, name, len + 1);
   cache->size++;
   return true;
}

static void materialui_refresh_playlist_icon_list(
      materialui_handle_t *mui, const char *dir_playlist,
      bool icons_enabled, bool playlist_icons_enabled)
{
   materialui_playlist_icons_t *cache = &mui->textures.playlist;
   dir_list_iter_t *iter;
   size_t i;
   char *name;
   int done;

   materialui_free_playlist_icon_list(mui);
   if (!icons_enabled || !playlist_icons_enabled || !dir_playlist || !*dir_playlist)
      return;
   iter = dir_list_iter_new_sink(dir_playlist, "lpl", false, false, false,
         materialui_collect_playlist_name, cache);
   if (!iter)
      return;
   done = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   if (done < 0 || !cache->size ||
         !(cache->icons = (materialui_playlist_icon_t*)calloc(cache->size, sizeof(*cache->icons))))
   {
      RETRO_ARRAY_FREE(cache->names, cache->names_size);
      cache->size = 0;
      return;
   }
   name = cache->names;
   for (i = 0; i < cache->size; i++)
   {
      cache->icons[i].playlist_file = name;
      name += strlen(name) + 1;
   }
   qsort(cache->icons, cache->size, sizeof(*cache->icons),
         materialui_compare_playlist_icons);
}

static void materialui_set_playlist_icon_by_name(
      materialui_handle_t *mui, materialui_node_t* node,
      const char *playlist_file)
{
   size_t lo = 0;
   size_t hi = mui->textures.playlist.size;

   if (!playlist_file || !*playlist_file)
      return;

   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = strcmp(playlist_file, mui->textures.playlist.icons[mid].playlist_file);
      if (cmp < 0)
         hi = mid;
      else if (cmp > 0)
         lo = mid + 1;
      else
      {
         node->layout.icon_texture_index = (unsigned)mid;
         node->layout.icon_type          = MUI_ICON_TYPE_PLAYLIST;
         return;
      }
   }
}

/* Playlist artwork and its fallback can both be awaiting upload.
 * Keep the label and sublabel aligned across texture changes. */
static bool materialui_reserve_playlist_icon(const materialui_row_layout_t *node)
{
   return node->icon_type == MUI_ICON_TYPE_PLAYLIST
         || (node->icon_type == MUI_ICON_TYPE_INTERNAL
            && node->icon_texture_index == MUI_TEXTURE_PLAYLIST);
}

/* Both layouts can preview archived images. Movies and embedded
 * album covers require a regular file. */
static bool materialui_browser_can_preview(unsigned type, const char *path,
      bool archived)
{
   enum image_type_enum media;
   if (!path || !*path)
      return false;
   if (archived && type != FILE_TYPE_IMAGE && type != FILE_TYPE_IMAGEVIEWER)
      return false;
   if ((type == FILE_TYPE_MUSIC || type == FILE_TYPE_PLAIN)
         && task_image_art_path(path) && menu_media_music_supported(path))
      return true;
   if (type != FILE_TYPE_PLAIN && type != FILE_TYPE_MOVIE
         && type != FILE_TYPE_IMAGE && type != FILE_TYPE_IMAGEVIEWER)
      return false;
   media = image_texture_get_type(path);
   if (image_type_is_movie(media))
      return !archived;
   return media != IMAGE_TYPE_NONE
         && (type == FILE_TYPE_IMAGE || type == FILE_TYPE_IMAGEVIEWER);
}

/* Reserve space before either the preview or file icon is ready. */
static bool materialui_reserve_inline_preview(const materialui_handle_t *mui,
      unsigned type, const char *path)
{
   return (mui->flags & MUI_FLAG_IS_FILE_LIST) && !mui->browser_pane_width
         && mui->browser_thumbnails_enabled
         && materialui_browser_can_preview(type, path, mui->browser_archived);
}

static uintptr_t materialui_get_playlist_icon(
      materialui_handle_t *mui, unsigned texture_index)
{
   uintptr_t playlist_icon;
   /* Always use MUI_TEXTURE_PLAYLIST as
    * a fallback */
   if (texture_index >= mui->textures.playlist.size)
      return GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_PLAYLIST]);
   if ((playlist_icon = GFX_SURFACE_HANDLE(
               mui->textures.playlist.icons[texture_index].image)))
      return playlist_icon;
   return GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_PLAYLIST]);
}

/* ==============================
 * Playlist icons END
 * ============================== */

/* Keep the exact row name, including any separators within the row.
 * An empty path has offset zero, including on first use. */
/* The built-in viewer has its own Back action and transport. Browser
 * destinations occupy no space while a media file is fullscreen. */
static unsigned materialui_visible_nav_dims(const materialui_handle_t *mui)
{
   if (*mui->browser_path && (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      return 0;
   return mui->nav_bar_layout_dims;
}

static const char *materialui_browser_name(const materialui_handle_t *mui)
{
   return mui->browser_path + mui->browser_name_offset;
}

/* The browser owns its filename until the preview changes or closes.
 * Resolve it at draw time so the header follows the active preview. */
static const char *materialui_header_title(const materialui_handle_t *mui)
{
   if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      return mui->popup.rows ? mui->popup.title : mui->menu_title;
   if (menu_media_view(&mui->media)->external_image)
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE);
   return *mui->browser_path ? materialui_browser_name(mui) : mui->fullscreen_thumbnail_label;
}

static void materialui_update_fullscreen_thumbnail_label(
      materialui_handle_t *mui)
{
   if (*mui->browser_path)
      return;

   /* Cache selected entry label
    * (used as menu title when fullscreen thumbnails
    * are shown) */
   mui->fullscreen_thumbnail_label[0] = '\0';

   /* The shared formatter handles numeric state slots separately
    * from named Quick Menu actions in the same entry lookup. */
   menu_update_fullscreen_thumbnail_label(mui->fullscreen_thumbnail_label,
         sizeof(mui->fullscreen_thumbnail_label), true, NULL);
}

static void materialui_update_savestate_thumbnail_path(void *data, unsigned i)
{
   /* Off the frame and off the heap: the path is built straight into
    * the one this driver keeps, and only when the slot or the
    * content's state name changed, not on every selection move.
    * The row's label is read in place. */
   settings_t *settings     = config_get_ptr();
   materialui_handle_t *mui = (materialui_handle_t*)data;
   bool force               = (i & MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD) ? true : false;
   bool slot_dropdown;
   int state_slot;

   if (!mui)
      return;

   /* Opening the viewer builds its title. While open, refresh it
    * even when the new row has no thumbnail or shares the same slot. */
   if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
      materialui_update_fullscreen_thumbnail_label(mui);

   i &= ~MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD;

   if (     !settings->bools.savestate_thumbnail_enable
         || (state_slot = menu_savestate_row_slot(i,
               settings->ints.state_slot, &slot_dropdown))
               == MENU_SAVESTATE_ROW_NONE)
   {
      /* A failed file request can also have MISSING status. Retire
       * its file state before reusing the empty placeholder. */
      if (*mui->savestate_thumbnail_file_path)
         mui->savestate_thumbnail_dirty = true;
      mui->savestate_thumbnail_file_path[0] = '\0';
      mui->savestate_thumbnail_key = 0;
      return;
   }

   if (menu_savestate_thumbnail_path_update(
         mui->savestate_thumbnail_file_path,
         sizeof(mui->savestate_thumbnail_file_path),
         &mui->savestate_thumbnail_key, state_slot, force))
   {
      /* Must let invalid be empty here as opposed to other drivers
       * in order to see the missing image placeholder in normal list */
      if (     menu_savestate_thumbnail_known_missing(
                  mui->savestate_thumbnail_key)
            || !path_is_valid(mui->savestate_thumbnail_file_path))
         mui->savestate_thumbnail_file_path[0] = '\0';
      /* The paired image callback resets missing previews itself.
       * gfx_thumbnail_request_file() resets before loading a file. */
      mui->savestate_thumbnail_dirty = true;
   }
}

static void materialui_update_savestate_thumbnail_image(void *data)
{
   materialui_handle_t *mui   = (materialui_handle_t*)data;

   if (!mui)
      return;

   if (!*mui->savestate_thumbnail_file_path)
   {
      if (mui->savestate_thumbnail_dirty
            || mui->thumbnails.savestate.status != GFX_THUMBNAIL_STATUS_MISSING)
         gfx_thumbnail_reset(&mui->thumbnails.savestate);
      /* Allow showing missing thumbnail placeholder */
      mui->thumbnails.savestate.status = GFX_THUMBNAIL_STATUS_MISSING;
      mui->thumbnails.savestate.alpha  = 1.0f;
   }
   else if (mui->savestate_thumbnail_dirty
         || mui->thumbnails.savestate.status == GFX_THUMBNAIL_STATUS_UNKNOWN)
      gfx_thumbnail_request_file(
            mui->savestate_thumbnail_file_path,
            &mui->thumbnails.savestate,
            config_get_ptr()->uints.gfx_thumbnail_upscale_threshold);

   mui->savestate_thumbnail_dirty = false;
   mui->thumbnails.savestate.flags |= GFX_THUMB_FLAG_CORE_ASPECT | GFX_THUMB_FLAG_BG_ONLY;
}

typedef struct
{
   char path[PATH_MAX_LENGTH];
   size_t len;
} materialui_icon_prefix_t;

static void materialui_icon_prefix(materialui_icon_prefix_t *prefix,
      const char *assets)
{
   fill_pathname_join_special(prefix->path, assets, "glui", sizeof(prefix->path));
   prefix->len = fill_pathname_slash(prefix->path, sizeof(prefix->path));
}

static void materialui_texture_file_path(unsigned i, void *ud, char *buf,
      size_t len)
{
   const materialui_icon_prefix_t *prefix = (const materialui_icon_prefix_t*)ud;
   const char *name = materialui_texture_path(i);
   if (!len)
      return;
   if (!name || prefix->len >= len)
   {
      *buf = 0;
      return;
   }
   memcpy(buf, prefix->path, prefix->len);
   if (strlcpy(buf + prefix->len, name, len - prefix->len) >= len - prefix->len)
      *buf = 0;
}

/* A shared white mask with a stretchable centre. Generate it once
 * per context so themes only need to supply the tint. */
#define MUI_CORNER 16
#define MUI_MASK_SIZE (2 * MUI_CORNER + 2)
#define MUI_MEDIUM_MASK_SCALE 2
#define MUI_LARGE_MASK_SCALE 4
#define MUI_BROWSER_ICON_SCALE 8
#define MUI_BROWSER_ICON_SIZE (24 * MUI_BROWSER_ICON_SCALE)
#define MUI_BUILTIN_ICON_SIZE 256

/* A pending replacement needs private pixels even when the current
 * video driver uploads synchronously. */
static uint32_t *materialui_mask_pixels(gfx_surface_t *surface, unsigned size,
      uint32_t *scratch)
{
   if (scratch && size <= MUI_BROWSER_ICON_SIZE && surface && !surface->inflight)
      return scratch;
   return (uint32_t*)malloc(size * size * sizeof(uint32_t));
}

static void materialui_submit_mask(gfx_surface_t *surface,
      struct texture_image *img, uint32_t *scratch)
{
   if (img->pixels == scratch)
      gfx_surface_submit_image_now_borrowed(surface, img);
   else
   {
      if (surface)
         surface->menu_mask = 1;
      if (!gfx_surface_take_image(surface, img))
         image_texture_free(img);
   }
}

static void materialui_init_round_mask(gfx_surface_t **slot,
      unsigned size, unsigned corner, uint32_t *scratch)
{
   unsigned x, y;
   unsigned first_edge = corner, first_solid = corner;
   float outer = (corner + 0.5f) * (corner + 0.5f);
   float inner = (corner - 0.5f) * (corner - 0.5f);
   gfx_surface_t *surface = gfx_surface_still(slot, gfx_display_texture_filter());
   struct texture_image img = {0};
   img.width = img.height = size;
   img.pixels = materialui_mask_pixels(surface, size, scratch);
   if (!img.pixels)
      return;
   /* The mask is even-sized and symmetric about both axes. */
   for (y = 0; y < size / 2; y++)
   {
      uint32_t *top = img.pixels + y * size;
      uint32_t *bottom = img.pixels + (size - 1 - y) * size;
      float dy = MAX(0.0f, (float)corner - y - 0.5f);
      /* From the top to the centre both circle intersections move
       * left. Walk each boundary once across the whole quadrant. */
      while (first_edge)
      {
         float dx = (float)(corner - first_edge) + 0.5f;
         if (dx * dx + dy * dy >= outer)
            break;
         first_edge--;
      }
      while (first_solid)
      {
         float dx = (float)(corner - first_solid) + 0.5f;
         if (dx * dx + dy * dy > inner)
            break;
         first_solid--;
      }
      for (x = 0; x < first_edge; x++)
         top[x] = top[size - 1 - x] = 0x00ffffffu;
      for (; x < first_solid; x++)
      {
         float dx = (float)corner - x - 0.5f;
         float coverage = corner + 0.5f - sqrtf(dx * dx + dy * dy);
         unsigned alpha = (unsigned)(255.0f * MAX(0.0f, MIN(coverage, 1.0f)));
         top[x] = top[size - 1 - x] = (alpha << 24) | 0xffffffu;
      }
      for (; x < size - first_solid; x++)
         top[x] = 0xffffffffu;
      memmove(bottom, top, size * sizeof(*top));
   }
   materialui_submit_mask(surface, &img, scratch);
}

static void materialui_init_selection_mask(gfx_surface_t **slot, unsigned scale,
      uint32_t *scratch)
{
   materialui_init_round_mask(slot, MUI_MASK_SIZE * scale, MUI_CORNER * scale, scratch);
}

/* Draw the browser symbols once on a 24-unit grid. Their white masks
 * take the current theme colour at draw time, just like back.png. */
static void materialui_init_browser_icons(materialui_handle_t *mui,
      uint32_t *scratch, menu_icon_batch_t *batch)
{
   enum { scale = MUI_BROWSER_ICON_SCALE, size = MUI_BROWSER_ICON_SIZE };
   /* Transparent margins in whole design units. Keep the fractional
    * antialiased edge inside the region passed to the rasterizer. */
   static const uint8_t inset[MUI_BROWSER_ICON_COUNT][2] = {
      {2, 4}, {2, 4}, {2, 2}, {2, 4}, {7, 4}, /* sort, grid, list, chevron */
      {5, 8}, {5, 8}, /* collapsed and expanded choices */
      {1, 4}, {1, 4}, {1, 4}, {3, 4}, {3, 4}  /* captions, seek, skip */
   };
   unsigned icon, i;
   float coord[size];
   for (i = 0; i < size; i++)
      coord[i] = (i + 0.5f) / scale;
   for (icon = 0; icon < MUI_BROWSER_ICON_COUNT; icon++)
   {
      /* Reciprocal multiplication under fast math can round the two
       * halves differently. The grid does so even with exact division. */
#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
      const bool mirror = false;
#else
      const bool mirror = icon == MUI_BROWSER_LIST || icon == MUI_BROWSER_CHEVRON
            || icon >= MUI_MEDIA_CAPTIONS;
#endif
      unsigned x, y;
      unsigned pad_x = inset[icon][0] * scale;
      unsigned pad_y = inset[icon][1] * scale;
      gfx_surface_t *surface;
      struct texture_image img = {0};
      img.width = img.height = size;
      surface = gfx_surface_still(&mui->textures.browser_icons[icon],
            gfx_display_texture_filter());
      scratch = menu_icon_batch_pixels(batch, scratch);
      img.pixels = materialui_mask_pixels(surface, size, scratch);
      if (!img.pixels)
         return;
      for (i = 0; i < pad_y * size; i++)
         img.pixels[i] = img.pixels[size * size - 1 - i] = 0x00ffffffu;
      for (y = pad_y; y < size - pad_y; y++)
         for (x = 0; x < pad_x; x++)
            img.pixels[y * size + x] = img.pixels[y * size + size - 1 - x] = 0x00ffffffu;
      for (y = pad_y; y < (mirror ? size / 2 : size - pad_y); y++)
         for (x = pad_x; x < size - pad_x; x++)
         {
            float px = coord[x];
            float py = coord[y];
            float dx, dy, coverage;
            if (icon == MUI_MEDIA_CAPTIONS)
            {
               /* Round both the badge and the inner caption strokes. */
               float u = fabsf(px - 12.0f);
               float v = fabsf(py - 12.0f);
               float a = MAX(0.0f, u - 8.0f);
               float b = MAX(0.0f, v - 5.5f);
               float badge = sqrtf(a*a + b*b) - 2.0f;
               float c = px - (px < 12.0f ? 8.0f : 16.0f);
               float end = MAX(0.0f, fabsf(c) - 2.0f);
               float side = MAX(0.0f, v - 3.0f);
               float stroke = MIN((c+2)*(c+2) + side*side,
                     end*end + (v-3)*(v-3));
               dx = MAX(0.0f, 1.0f + MAX(badge, 1.0f - sqrtf(stroke)));
               dy = 0.0f;
            }
            else if (icon >= MUI_MEDIA_REWIND)
            {
               bool skip = icon == MUI_MEDIA_PREVIOUS || icon == MUI_MEDIA_NEXT;
               float u = (icon == MUI_MEDIA_PREVIOUS || icon == MUI_MEDIA_REWIND)
                     ? 24.0f - px : px;
               float v = fabsf(py - 12.0f);
               float edge;
               if (skip)
               {
                  if (u < 16)
                     edge = menu_media_wedge(u-5, v, 10.5, 0.65, 1.5);
                  else
                  {
                     float a = MAX(0.0f, fabsf(u-18) - 0.6f);
                     float b = MAX(0.0f, v - 6.35f);
                     edge = sqrtf(a*a+b*b) - 0.65f;
                  }
               }
               else
                  /* The rounded tip ends before the second wedge begins. */
                  edge = menu_media_wedge(u < 11.875f ? u-2 : u-12, v, 10, 0.5, 1.5);
               dx = MAX(0.0f, 1.0f + edge);
               dy = 0.0f;
            }
            else if (icon == MUI_CHOICE_DOWN || icon == MUI_CHOICE_UP)
            {
               float v = icon == MUI_CHOICE_DOWN ? py : 24.0f - py;
               float slope = (fabsf(px - 12.0f) + v - 15.0f) * 0.707107f;
               dx = MAX(0.0f, 1.0f + MAX(9.0f - v, slope));
               dy = 0.0f;
            }
            else if (icon == MUI_BROWSER_CHEVRON)
            {
               /* Mirror the distance to the stroke from (15,12) to (9,6). */
               float v = fabsf(py-12.0f);
               float t = (15.0f-px+v)*0.5f;
               t = MIN(6.0f, MAX(0.0f, t));
               dx = px-15.0f+t;
               dy = v-t;
            }
            else if (icon == MUI_BROWSER_GRID)
            {
               dx = MAX(0.0f, fabsf(px - (px < 12 ? 7 : 17)) - 3);
               dy = MAX(0.0f, fabsf(py - (py < 12 ? 7 : 17)) - 3);
            }
            else
            {
               int row = py < 9 ? 0 : py < 15 ? 1 : 2;
               float left = 4, right = 20;
               if (icon == MUI_BROWSER_LIST)
                  left = 10;
               else /* Sort direction */
                  right -= 5 * (icon == MUI_BROWSER_DESCENDING ? 2-row : row);
               dx = MAX(0.0f, MAX(left-px, px-right));
               if (icon == MUI_BROWSER_LIST)
                  dx = MIN(dx, fabsf(px-4));
               dy = py - (6 + 6*row);
            }
            coverage = 0.5f + scale * (1.0f - sqrtf(dx*dx + dy*dy));
            img.pixels[y*size+x] = ((uint32_t)(255 * MAX(0.0f, MIN(1.0f, coverage))) << 24) | 0xffffff;
            if (mirror)
               img.pixels[(size - 1 - y) * size + x] = img.pixels[y * size + x];
         }
      if (img.pixels == scratch)
         menu_icon_batch_submit(batch, surface, &img, menu_icon_limit(0));
      else
      {
         menu_icon_reduce(&img, menu_icon_limit(0));
         materialui_submit_mask(surface, &img, scratch);
      }
   }
}

static MUI_NOINLINE void materialui_draw_icon(
      void *userdata,
      gfx_display_t *p_disp,
      unsigned video_dims,
      unsigned icon_size,
      uintptr_t texture,
      float x, float y,
      float rotation, float scale_factor,
      const float *color,
      math_matrix_4x4 *mymat)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
   bool own_blend = !p_disp->blend_on;

   /* Async loads start at zero and are written on completion. */
   if (!texture || !dispctx || !dispctx->draw || !icon_size)
      return;

   if (own_blend)
      gfx_display_blend_begin(dispctx, userdata);

   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;
   coords.color         = (const float*)color;

   draw.pos             = VIDEO_POS_PACK(VIDEO_PX(x),
         VIDEO_PX(video_height - y - icon_size));
   draw.dims            = VIDEO_SCALE_PACK(icon_size, icon_size);
   draw.scale_factor    = scale_factor;
   draw.rotation        = rotation;
   draw.coords          = &coords;
   draw.matrix_data     = mymat;
   draw.texture         = texture;
   draw.pipeline_id     = 0;
   draw.effect          = NULL;

   gfx_display_draw(dispctx, &draw, userdata, video_dims);
   if (own_blend)
      gfx_display_blend_end(dispctx, userdata);
}

static void materialui_draw_indicator_internal(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned height, unsigned radius, float *color,
      bool manage_blend, math_matrix_4x4 *mat);

static void materialui_draw_indicator(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned height, unsigned radius, float *color);

static bool materialui_is_thumbnail_list(const materialui_handle_t *mui)
{
   return mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL
       || mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM
       || mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE;
}

static void materialui_draw_thumbnail(
      materialui_handle_t *mui,
      gfx_thumbnail_t *thumbnail,
      settings_t *settings,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      float x, float y,
      float scale_factor,
      math_matrix_4x4 *mymat)
{
   /* Get background draw position + dimensions,
    * accounting for scale factor */
   float bg_width  = (float)mui->thumbnail_width_max  * scale_factor;
   float bg_height = (float)mui->thumbnail_height_max * scale_factor;
   float bg_x      = x - (bg_width - (float)mui->thumbnail_width_max) / 2.0f;
   float bg_y      = y - (bg_height - (float)mui->thumbnail_height_max) / 2.0f;

   unsigned radius = (materialui_is_thumbnail_list(mui)
         || mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON)
         ? MIN(mui->margin / 2, (unsigned)MIN(bg_width, bg_height) / 4) : 0;

   if (!thumbnail)
      return;

   /* If thumbnail is missing, draw fallback image... */
   switch (thumbnail->status)
   {
      case GFX_THUMBNAIL_STATUS_MISSING:
         {
            float icon_size = (float)mui->icon_size;
            float alpha     = mui->transition_alpha * thumbnail->alpha;

            if (alpha <= 0.0f)
               return;

            /* Adjust icon size based on scale factor */
            if (scale_factor < 1.0f)
               icon_size *= scale_factor;

            /* Background */
            gfx_display_set_alpha(
                  mui->colors.thumbnail_background, alpha);

            materialui_draw_indicator(mui, p_disp, userdata, video_dims,
                  bg_x, bg_y, (unsigned)bg_width, (unsigned)bg_height,
                  radius,
                  mui->colors.thumbnail_background);

            if (thumbnail->flags & GFX_THUMB_FLAG_BG_ONLY)
               break;

            /* Icon */
            gfx_display_set_alpha(
                  mui->colors.missing_thumbnail_icon, alpha * 0.5f);

            materialui_draw_icon(
                  userdata, p_disp,
                  video_dims,
                  (unsigned)icon_size,
                  GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_IMAGE]),
                  bg_x + (bg_width - icon_size) / 2.0f,
                  bg_y + (bg_height - icon_size) / 2.0f,
                  0.0f,
                  1.0f,
                  mui->colors.missing_thumbnail_icon,
                  mymat);
         }
         break;
      case GFX_THUMBNAIL_STATUS_AVAILABLE:
         /* If thumbnail is available, draw it
          * > Note that other conditions are ignored - i.e. we
          *   we draw nothing if thumbnail status is unknown,
          *   or we are waiting for a thumbnail to load) */
         {
            /* Background */
            if (settings &&
                  settings->bools.menu_materialui_thumbnail_background_enable)
            {
               /* > If enabled by the user, we draw a background here
                *   to ensure a uniform visual appearance regardless
                *   of thumbnail size
                * NOTE: Have to round up and add 1 to height,
                * otherwise background and thumbnail have obvious
                * misalignment (due to various rounding errors...) */

               /* > Set background alpha
                *   - Can't do this in materialui_colors_set_transition_alpha()
                *     because it's dependent upon thumbnail opacity
                *   - No need to restore the original alpha value, since it is
                *     always set 'manually' before use */
               gfx_display_set_alpha(
                     mui->colors.thumbnail_background,
                     mui->transition_alpha * thumbnail->alpha);

               materialui_draw_indicator(mui, p_disp, userdata, video_dims,
                     (int)bg_x, (int)bg_y, (unsigned)(bg_width + 0.5f),
                     (unsigned)(bg_height + 1.5f),
                     radius,
                     mui->colors.thumbnail_background);
            }

            /* Thumbnail */
            gfx_thumbnail_draw(
                  userdata,
                  video_dims,
                  thumbnail,
                  x, y, VIDEO_SCALE_PACK(mui->thumbnail_width_max,
                        mui->thumbnail_height_max),
                  GFX_THUMBNAIL_ALIGN_CENTRE,
                  mui->transition_alpha, scale_factor, NULL);
         }
         break;
      case GFX_THUMBNAIL_STATUS_UNKNOWN:
      default:
         break;
   }
}

/* The message box's height with n lines of text; with buttons, their
 * row and stack_h of buttons stacked under it */
static int materialui_messagebox_h(const materialui_handle_t *mui, int n,
      bool buttons, int stack_h)
{
   int h  = mui->font_data.list.line_height * n + mui->margin * 4.0;
   if (buttons)
   {
      h  += (mui->font_data.list.line_height + mui->margin) * 2;
      h  += stack_h;
   }
   return h;
}

static void materialui_render_messagebox(
      materialui_handle_t *mui,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      int y_centre,
      const char *msg,
      bool draw_caret,
      bool draw_focus,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   int i;
   int x                      = 0;
   int y                      = 0;
   int usable_width           = 0;
   int longest_width          = 0;
   int line_count             = 0;
   int slice_x                = 0;
   int slice_y                = 0;
   int slice_w                = 0;
   int slice_h                = 0;
   unsigned kb_state   = draw_caret ? input_driver_keyboard_line_state() : 0;
   bool draw_selection = (kb_state & INPUT_KEYBOARD_LINE_SELECTED) != 0;
   unsigned selection_first_line = 1;
   float selection_color[16] = {
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
      0.20f, 0.40f, 0.80f, 0.35f,
   };
   unsigned cursor_line       = 0;
   int cursor_x               = 0;
   size_t wrapped_len         = 0;
   size_t msg_len             = 0;
   unsigned columns           = 0;
   char wrapped_buf[MENU_LABEL_MAX_LENGTH];
   const char *lines_buf[64];
   int lengths_buf[64];
   char *wrapped_msg          = wrapped_buf;
   const char **lines         = lines_buf;
   int *lengths               = lengths_buf;
   bool keep_wrap             = false;
   struct menu_state *menu_st = menu_state_get_ptr();
   bool landscape             = video_width >= video_height;
   menu_dialog_buttons_t buttons;
   int button_w[MENU_DIALOG_BUTTONS_MAX];
   int button_x[MENU_DIALOG_BUTTONS_MAX];
   const int *label_w          = NULL;
   int row_h                  = 0;
   int row_y                  = 0;
   int stack_h                = 0;
   bool text_only             = false;
   bool stacked               = false;
   int rule_line              = 0;
   bool add_row               = false;
   bool heading               = false;

   wrapped_buf[0] = '\0';
   menu_dialog_get_buttons(menu_st, &buttons);

   /* Sanity check */
   if (  (!msg || !*msg)
       || !mui
       || !mui->font_data.list.font)
      return;

   /* The input dialog's label is no heading */
   if (!draw_caret)
      heading = menu_st->dialog_st.heading;

   /* Leave room for both inner and outer margins in portrait too. */
   usable_width = (int)video_width -
         (int)mui->margin * ((landscape || draw_focus) ? 4 : 1);
   if (usable_width < 1)
      usable_width = video_width;

   msg_len = strlen(msg);
   columns = (unsigned)(usable_width / (int)mui->font_data.list.glyph_width);

   /* A box's text is wrapped and measured again only when it or the
    * font changes */
   if (msg_len < sizeof(mui->box_wrap.text))
   {
      wrapped_msg = mui->box_wrap.wrapped;
      lines       = mui->box_wrap.lines;
      lengths     = mui->box_wrap.lengths;
      keep_wrap   = true;
      if (     mui->box_wrap.len == msg_len
            && mui->box_wrap.font == mui->font_data.list.font
            && mui->box_wrap.font_generation
               == mui->font_data.list.metrics_generation
            && mui->box_wrap.columns == columns
            && mui->box_wrap.wideglyph_width
               == mui->font_data.list.wideglyph_width
            && mui->box_wrap.heading == heading
            && !memcmp(mui->box_wrap.text, msg, msg_len))
      {
         line_count    = mui->box_wrap.line_count;
         rule_line     = mui->box_wrap.rule_line;
         wrapped_len   = mui->box_wrap.wrapped_len;
         longest_width = mui->box_wrap.longest_width;
      }
   }

   if (!line_count)
   {
      if (keep_wrap)
         mui->box_wrap.len = 0;
      /* Split message into lines */
      wrapped_len = (mui->word_wrap)(
            wrapped_msg, MENU_LABEL_MAX_LENGTH,
            msg, msg_len, columns,
            mui->font_data.list.wideglyph_width, 0);
      if (wrapped_len == 0)
         return;
      /* Replace newlines with null terminators,
       * record line pointers and lengths */
      {
         char *s          = wrapped_msg;
         size_t remaining = wrapped_len;
         lines[0] = wrapped_msg;
         while (remaining > 0)
         {
            char *nl = (char *)memchr(s, '\n', remaining);
            if (nl)
            {
               lengths[line_count] = (int)(nl - s);
               *nl = '\0';
               if (++line_count >= 64)
                  break;
               lines[line_count] = nl + 1;
               remaining         = wrapped_len - (size_t)(nl + 1 - wrapped_msg);
               s                 = nl + 1;
            }
            else
            {
               lengths[line_count] = (int)remaining;
               line_count++;
               break;
            }
         }
      }
      /* TODO/FIXME: Reduce text scale if width or height
       * are too large to fit on screen */
      /* Find the longest line width */
      for (i = 0; i < line_count; i++)
      {
         if (lengths[i] > 0)
         {
            int msg_width     = font_driver_get_message_width(
                  mui->font_data.list.font,
                  lines[i], lengths[i], 1.0f);
            longest_width = (msg_width > longest_width)
                  ? msg_width : longest_width;
         }
      }

      if (heading)
         rule_line = (int)menu_dialog_rule_line(msg, wrapped_msg,
               wrapped_len, (unsigned)line_count);

      if (keep_wrap)
      {
         /* The input dialog may hand back the kept text itself, and
          * the box measures what it is handed by its terminator */
         if (msg != mui->box_wrap.text)
            memcpy(mui->box_wrap.text, msg, msg_len + 1);
         mui->box_wrap.font            = mui->font_data.list.font;
         mui->box_wrap.font_generation = mui->font_data.list.metrics_generation;
         mui->box_wrap.columns         = columns;
         mui->box_wrap.wideglyph_width = mui->font_data.list.wideglyph_width;
         mui->box_wrap.heading         = heading;
         mui->box_wrap.line_count      = line_count;
         mui->box_wrap.rule_line       = rule_line;
         mui->box_wrap.wrapped_len     = wrapped_len;
         mui->box_wrap.longest_width   = longest_width;
         mui->box_wrap.len             = msg_len;
      }
   }

   /* Get coordinates of message box centre */
   x = video_width / 2;

   if (draw_focus)
      longest_width = MAX(longest_width, landscape
            ? usable_width * 3 / 4 : usable_width);

   if (buttons.count)
   {
      float icon_size    = 50 * mui->last_scale_factor;
      float icon_padding = 10 * mui->last_scale_factor;
      int row_max        = (int)video_width - (int)(mui->margin * 6.0);
      int row_need;
      unsigned b;
      /* Text wider than that makes the box as wide */
      if (row_max < longest_width)
         row_max = longest_width;
      label_w            = menu_dialog_label_widths(&mui->label_widths,
            &buttons, mui->font_data.list.font,
            (float)mui->font_data.list.line_height);
      row_need = (int)(buttons.count - 1) * (int)(icon_padding * 4);
      for (b = 0; b < buttons.count; b++)
      {
         /* Every button keeps room for an icon */
         button_w[b]     = label_w[b] + (int)(icon_padding * 4)
            + (int)icon_size;
         row_need += button_w[b];
      }
      /* Named buttons too wide with their icons go without */
      if (row_need > row_max && !buttons.classic)
      {
         text_only = true;
         for (b = 0; b < buttons.count; b++)
            button_w[b] -= (int)icon_size;
         row_need -= (int)buttons.count * (int)icon_size;
         /* Too wide even so: one under another, as wide as the text
          * column can be, with their icons unless a label would then
          * end past its button */
         if (row_need > row_max)
         {
            int widest_label = label_w[0];
            text_only    = false;
            stacked      = true;
            if (row_max < usable_width)
               row_max = usable_width;
            for (b = 1; b < buttons.count; b++)
               widest_label = MAX(widest_label, label_w[b]);
            if (widest_label + icon_padding * 2 + icon_size > row_max)
               text_only = true;
            row_need = MAX(0, widest_label + (int)(icon_padding * 4)
                  + (text_only ? 0 : (int)icon_size));
         }
      }
      row_h              = (int)(icon_size + icon_padding * 2);
      if (stacked)
         stack_h         = row_h * (int)(buttons.count - 1);
      /* A row wider than the screen packs from the left instead of
       * pushing the box and the text off it */
      if (row_need > row_max)
         row_need = row_max;
      /* Narrow font can make the box too narrow for Back & OK */
      if (longest_width < (int)video_width / 4)
         longest_width = video_width / 4;
      if (longest_width < row_need)
         longest_width = row_need;
   }

   /* The heading's rule, in the blank line under it or in a row added
    * there, only while the box fits the screen with it */
   if (rule_line)
   {
      bool blank = rule_line < line_count && !lengths[rule_line];
      if (     buttons.count
            && materialui_messagebox_h(mui, line_count + !blank, true, stack_h)
               > (int)video_height)
         rule_line = 0;
      add_row    = rule_line && !blank;
   }

   y = (int)(y_centre - ((line_count + add_row)
         * mui->font_data.list.line_height) / 2);

   if (draw_caret)
   {
      size_t line_cursor             = 0;
      const char *line_text          = input_driver_keyboard_line_view(&line_cursor);
      const char *input              = strchr(msg, '\n');

      draw_caret = false;

      if (input && line_text
            && (draw_selection || ((menu_driver_get_current_time() / 500000) & 1)))
      {
         size_t len = (size_t)(input - msg + 1);
         size_t at  = len + line_cursor;
         size_t d;
         int l;

         if (at > msg_len)
            at = msg_len;
         if (draw_selection)
         {
            d = word_wrap_offset(msg, len, wrapped_msg, wrapped_len);
            for (l = line_count - 1;
                  l > 0 && (size_t)(lines[l] - wrapped_msg) > d; l--);
            selection_first_line = l ? (unsigned)l : 1;
         }
         d = word_wrap_offset(msg, at, wrapped_msg, wrapped_len);
         for (l = line_count - 1;
               l > 0 && (size_t)(lines[l] - wrapped_msg) > d; l--);
         d -= (size_t)(lines[l] - wrapped_msg);
         if (d > (size_t)lengths[l])
            d = (size_t)lengths[l];
         cursor_line = (unsigned)l;
         /* Among Hebrew or Arabic, where the caret lands as drawn */
         cursor_x    = (kb_state & INPUT_KEYBOARD_LINE_RTL)
            ? font_driver_get_caret_x(mui->font_data.list.font, lines[l],
                  (size_t)lengths[l], d, 1.0f)
            : font_driver_get_message_width(
                  mui->font_data.list.font, lines[l], d, 1.0f);

         draw_caret  = !draw_selection;
      }
   }

   if (draw_focus)
   {
      slice_w = MIN((int)video_width, longest_width + 2 * (int)mui->margin);
      slice_x = x - slice_w / 2;
      slice_y = y - (int)mui->margin;
      slice_h = line_count * mui->font_data.list.line_height + 2 * (int)mui->margin;
   }
   else
   {
      slice_x                 = x - longest_width / 2.0 - mui->margin * (landscape ? 2.0 : 4.0);
      slice_y                 = y - mui->margin * 2.0;
      slice_w                 = longest_width + mui->margin * (landscape ? 4.0 : 8.0);
      slice_h                 = materialui_messagebox_h(mui, line_count + add_row,
            buttons.count > 0, stack_h);
   }

   /* Extra room for confirm buttons */
   if (buttons.count)
   {
      int lift;
      /* Centred with its buttons, but not above the top */
      lift                 = slice_y + slice_h / 2 - y_centre;
      if (lift > slice_y)
         lift              = slice_y;
      y                   -= lift;
      slice_y             -= lift;
      row_y                = slice_y + slice_h - row_h - stack_h
            - (int)mui->margin;
      /* Still taller than the screen: as tall as the screen, the row
       * at its bottom and the text stopped above the row */
      if (slice_h > (int)video_height)
      {
         int all           = line_count;
         row_y            -= slice_h - (int)video_height;
         slice_h           = (int)video_height;
         while (line_count
               && y + line_count * mui->font_data.list.line_height > row_y)
            line_count--;
         /* Only whole paragraphs: back to the blank line above the
          * cut, or the first paragraph cut short with "..." */
         if (line_count < all && lengths[line_count])
         {
            int keep       = line_count;
            while (keep && lengths[keep - 1])
               keep--;
            if (keep > 1)
               line_count  = keep - 1;
            else if (line_count)
            {
               char *s     = wrapped_msg
                     + (lines[line_count - 1] - wrapped_msg);
               int len     = lengths[line_count - 1];
               int dots_w  = font_driver_get_message_width(
                     mui->font_data.list.font, "...", 3, 1.0f);
               /* The kept lines are cut: wrap again next frame */
               mui->box_wrap.len = 0;
               while (len && font_driver_get_message_width(
                     mui->font_data.list.font, s, len, 1.0f) + dots_w
                     > longest_width)
               {
                  len--;
                  while (len && (s[len] & 0xC0) == 0x80)
                     len--;
               }
               while (len && s[len - 1] == ' ')
                  len--;
               if ((size_t)(s - wrapped_msg) + len + 4 <= MENU_LABEL_MAX_LENGTH)
               {
                  memcpy(s + len, "...", 4);
                  lengths[line_count - 1] = len + 3;
               }
            }
         }
      }
   }

   if (draw_focus)
   {
      mui->osk_textbox_pos  = VIDEO_POS_PACK(slice_x, slice_y);
      mui->osk_textbox_dims = VIDEO_SCALE_PACK(slice_w, slice_h);
   }

   /* Draw message box background */
   gfx_display_set_alpha(
         mui->colors.surface_background, mui->transition_alpha);
   if (draw_focus)
   {
      int radius = MIN((int)mui->margin,
            MIN(slice_w, slice_h) * MUI_CORNER / MUI_MASK_SIZE);
      int stroke = input_driver_keyboard_textbox_focus()
            ? MIN(radius, MAX(1, (int)(mui->last_scale_factor * 3.0f))) : 0;

      /* The full outer border remains part of the touch target. */
      if (stroke)
         materialui_draw_indicator(mui, p_disp, userdata, video_dims,
               slice_x, slice_y, slice_w, slice_h, radius,
               mui->colors.nav_bar_icon_active);
      materialui_draw_indicator(mui, p_disp, userdata, video_dims,
            slice_x + stroke, slice_y + stroke,
            slice_w - 2 * stroke, slice_h - 2 * stroke, radius - stroke,
            mui->colors.surface_background);
   }
   else
      materialui_draw_indicator(mui, p_disp, userdata, video_dims,
            slice_x, slice_y, slice_w, slice_h,
            MIN((int)mui->margin * 2,
               MIN(slice_w, slice_h) * MUI_CORNER / MUI_MASK_SIZE),
            mui->colors.surface_background);

   /* What sits under the text, gathered into the background's strip
    * ahead of it */
   if (draw_selection)
      for (i = (int)selection_first_line; i < line_count; i++)
      {
         int row = (add_row && i >= rule_line) ? i + 1 : i;
         if (lengths[i] > 0)
            gfx_display_draw_quad(p_disp, userdata, video_dims,
                  x - longest_width / 2.0f,
                  y + (row * mui->font_data.list.line_height),
                  VIDEO_SCALE_PACK(font_driver_get_message_width(
                        mui->font_data.list.font, lines[i], lengths[i],
                        1.0f), mui->font_data.list.line_ascender),
                  video_dims, selection_color, NULL);
      }

   if (heading)
   {
      unsigned firmware_line_state = 0;

      for (i = 0; i < line_count; i++)
      {
         int row = (add_row && i >= rule_line) ? i + 1 : i;
         menu_dialog_draw_path_underline(menu_st, &firmware_line_state,
               lines[i], mui->font_data.list.font, p_disp, userdata,
               video_dims, x - longest_width / 2.0f,
               y + (row * mui->font_data.list.line_height)
                  + mui->font_data.list.line_ascender,
               mui->colors.list_text);
      }

      if (rule_line)
         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               x - longest_width / 2.0f,
               y + (rule_line + 0.5f) * mui->font_data.list.line_height
                  - mui->entry_divider_width / 2,
               VIDEO_SCALE_PACK((unsigned)longest_width,
                  mui->entry_divider_width),
               video_dims,
               mui->colors.entry_divider,
               NULL);
   }

   /* Print each line of the message */
   for (i = 0; i < line_count; i++)
   {
      int row = (add_row && i >= rule_line) ? i + 1 : i;
      if (lengths[i] > 0)
         gfx_display_draw_text(
               mui->font_data.list.font, lines[i],
               x - longest_width / 2.0f,
               y + (row * mui->font_data.list.line_height)
                  + mui->font_data.list.line_ascender,
               video_dims, (draw_focus && !i)
                  ? mui->colors.list_hint_text : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, true);
   }

   if (draw_caret && (cursor_line < (unsigned)line_count))
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            x - longest_width / 2.0f + cursor_x,
            y + (cursor_line * mui->font_data.list.line_height),
            VIDEO_SCALE_PACK(2, mui->font_data.list.line_ascender),
            video_dims,
            mui->colors.list_icon,
            NULL);

   if (buttons.count)
   {
      float frame_color[16]                  = {
            0.5f, 0.5f, 0.5f, 0.1f,
            0.5f, 0.5f, 0.5f, 0.1f,
            0.5f, 0.5f, 0.5f, 0.1f,
            0.5f, 0.5f, 0.5f, 0.1f,
      };
      gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;
      float scale_factor = mui->last_scale_factor;
      float icon_size    = 50 * scale_factor;
      float icon_padding = 10 * scale_factor;
      float label_y      = row_y + icon_padding
            + ((mui->font_data.list.line_height + mui->margin) / 1.75f);
      const char *ok_key = !text_only && buttons.count > 1
            ? menu_dialog_legend(buttons.icon[1]) : NULL;
      int hover          = -1;
      bool own_blend     = !p_disp->blend_on;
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
         const char *str = mui->label_widths.str[b];
         float label_x   = button_x[b] + icon_padding * 2;
         float icon_x    = button_x[b] + icon_padding;
         int dy          = stacked ? row_h * (int)b : 0;
         bool lit        = ((int)b == buttons.highlight);

         /* Icon and label centred on what shows: the ink of Cancel's
          * back.png starts 64/192 of its width in from the left, of the
          * others' menu_check.png 52/192. Stacked, the labels line up */
         if (!buttons.classic && !text_only && !stacked)
         {
            float inset  = icon_size * (b ? 52.0f : 64.0f) / 192.0f;
            icon_x       = button_x[b] + (button_w[b] - label_w[b]
                  - icon_size - icon_padding - inset) / 2.0f;
            label_x      = icon_x + icon_padding;
         }

         if (     VIDEO_POS_X(mui->pointer.pos) >= button_x[b]
               && VIDEO_POS_X(mui->pointer.pos) <= button_x[b] + button_w[b]
               && VIDEO_POS_Y(mui->pointer.pos) >= row_y + dy
               && VIDEO_POS_Y(mui->pointer.pos) <= row_y + dy + row_h)
            hover = (int)b;

         if (own_blend)
            gfx_display_blend_begin(dispctx, userdata);

         /* Round only the visual state layer, keeping the full hit area. */
         if (lit || (int)b == hover)
            materialui_draw_indicator(mui, p_disp, userdata, video_dims,
                  button_x[b], row_y + dy, button_w[b], row_h,
                  MIN(button_w[b], row_h) * MUI_CORNER / MUI_MASK_SIZE,
                  lit ? mui->colors.list_highlighted_background : frame_color);

         if (buttons.icon[b] && !text_only
               && !menu_button_draw(NULL, p_disp, userdata, mui->font_data.list.font,
                     b ? ok_key : menu_dialog_legend(buttons.icon[b]),
                     row_y + dy + icon_padding, icon_x,
                     label_y + dy, icon_size, video_dims,
                     lit ? mui->colors.list_text_highlighted : mui->colors.list_text))
         {
            gfx_display_set_alpha(mui->colors.list_icon,
                  mui->transition_alpha * (lit ? 1.0f :
                     (buttons.icon[b] == MENU_DIALOG_ICON_OK_DIM)
                     ? 0.38f : 0.75f));
            materialui_draw_icon(
                  userdata, p_disp,
                  video_dims,
                  (unsigned)icon_size,
                  GFX_SURFACE_HANDLE(mui->textures.list[
                        (buttons.icon[b] == MENU_DIALOG_ICON_CANCEL)
                        ? MUI_TEXTURE_BACK : MUI_TEXTURE_CHECKMARK]),
                  icon_x,
                  row_y + dy + icon_padding,
                  0.0f,
                  1.0f,
                  mui->colors.list_icon,
                  mymat);
         }
         if (!text_only)
            label_x += icon_size;

         gfx_display_draw_text(
               mui->font_data.list.font,
               str,
               label_x,
               label_y + dy,
               video_dims,
               lit ? mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT,
               1.0f,
               false,
               1.0f,
               false);

         if (own_blend)
            gfx_display_blend_end(dispctx, userdata);
      }

      gfx_display_set_alpha(mui->colors.list_icon, mui->transition_alpha);

      menu_dialog_set_hover(menu_st, hover);
   }
}

static bool materialui_osk_pointer_over_textbox(
      void *data,
      int x,
      int y,
      unsigned dims)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;

   if (mui && menu_input_dialog_get_display_kb())
   {
      int box_x = VIDEO_POS_X(mui->osk_textbox_pos);
      int box_y = VIDEO_POS_Y(mui->osk_textbox_pos);

      if (     x > box_x
            && x < box_x + (int)VIDEO_SCALE_W(mui->osk_textbox_dims)
            && y > box_y
            && y < box_y + (int)VIDEO_SCALE_H(mui->osk_textbox_dims))
         return true;
   }

   return false;
}

/* Landscape borders extend alongside the status bar. List entries
 * and the scrollbar use only the space above it. */
static INLINE unsigned materialui_body_height(const materialui_handle_t *mui,
      unsigned height, unsigned header_height)
{
   unsigned nav = VIDEO_SCALE_H(mui->nav_bar_layout_dims);
   if (height <= header_height || height - header_height <= nav)
      return 0;
   return height - header_height - nav;
}

static INLINE unsigned materialui_list_view_height(const materialui_handle_t *mui,
      unsigned height, unsigned header_height)
{
   unsigned body = materialui_body_height(mui, height, header_height);
   unsigned reserved = mui->status_bar.height + mui->pad_height;
   return body > reserved ? body - reserved : 0;
}

/* The settings list and its live preview share the space between the
 * landscape borders. Reserve the same column on every layout pass. */
static unsigned materialui_settings_preview_width(const materialui_handle_t *mui,
      unsigned width)
{
   unsigned reserved = VIDEO_SCALE_W(mui->nav_bar_layout_dims) +
         mui->browser_pane_width + 2 * mui->landscape_optimization.border_width;
   return width > reserved ? MIN(width / 4, (width - reserved) / 3) : 0;
}

static unsigned materialui_settings_list_dims(const materialui_handle_t *mui,
      unsigned dims)
{
   unsigned width = VIDEO_SCALE_W(dims);
   if (!mui->media.settings_open)
      return dims;
   return VIDEO_SCALE_PACK(width - materialui_settings_preview_width(mui, width),
         VIDEO_SCALE_H(dims));
}

/* Initialises scrollbar parameters (width/height) */
static void materialui_scrollbar_init(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   int view_height = (int)materialui_list_view_height(mui,
         VIDEO_SCALE_H(dims), header_height);
   int track_height;

   /* Set initial defaults */
   mui->scrollbar.width   = VIDEO_PX(mui->dip_base_unit_size / 36);
   mui->scrollbar.height  = 0;
   mui->scrollbar.x       = 0;
   mui->scrollbar.y       = 0;
   /* Keep ownership until release, even if the track disappears. */
   mui->flags            &= ~MUI_FLAG_SCROLLBAR_ACTIVE;

   /* If current window is too small to show any content
    * (unlikely) or all entries currently fit on a single
    * screen, scrollbar is disabled - can return immediately */
   if (   (view_height <= 0)
       || (mui->content_height <= (float)view_height))
      goto disabled;

   /* Leave room for both end insets and at least one pixel of travel. */
   track_height = view_height - 2 * (int)mui->scrollbar.width;
   if (!mui->scrollbar.width || track_height <= (int)mui->scrollbar.width)
      goto disabled;

   mui->flags |= MUI_FLAG_SCROLLBAR_ACTIVE;
   mui->scrollbar.height = menu_browser_scrollbar_height(track_height,
         mui->scrollbar.width, (float)view_height / mui->content_height);

   if (mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
   {
      float travel = track_height - (int)mui->scrollbar.height;
      float start = (float)VIDEO_POS_Y(mui->pointer_start_pos)
            - (float)header_height - (float)mui->scrollbar.width
            - mui->scrollbar.grab_fraction * mui->scrollbar.height
            - mui->scrollbar.grab_margin;
      mui->pointer_start_scroll_y = start * ((mui->content_height - view_height) / travel);
      gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
   }

   /* X and Y position are dynamic, and must be
    * set elsewhere */
   return;

disabled:
   if (mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
      gfx_thumbnail_set_stream_delay(mui->thumbnail_stream_delay);
}

/* ==============================
 * materialui_compute_entries_box() START
 * ============================== */

/* Calculate physical size of each menu entry, plus
 * any derived screen dimensions of menu list elements */

/* Utility functions */

/* > Returns number of lines in a string */
static uint8_t materialui_count_lines(const char *str)
{
   uint8_t lines = 1;

   while ((str = strchr(str, '\n')) != NULL)
   {
      lines++;
      str++;
   }
   return lines;
}

/* A 52-unit track inside the nominal 64-unit trailing slot. */
static unsigned materialui_settings_switch_width(const materialui_handle_t *mui)
{
   return MAX(1U, mui->icon_size * 52 / 64);
}

/* Reserve the same trailing column during measurement and drawing.
 * On very narrow layouts keep the switch alongside the title only. */
static bool materialui_has_switch_column(const materialui_handle_t *mui,
      const struct menu_row_view *entry, int width)
{
   return mui->list_view_type == MUI_LIST_VIEW_DEFAULT
         && entry->setting_type == ST_BOOL
         && config_get_ptr()->bools.menu_materialui_switch_icons
         && width >= (int)mui->icon_size * 3;
}

/* Wrapped text is consumed before the next row or ticker. */
static const char *materialui_sublabel_view(materialui_handle_t *mui,
      struct menu_row_view *entry, int columns)
{
   size_t len = strlen(entry->sublabel);
   /* At exactly the column limit a space may still become a break. */
   if (columns > 0 && len < (size_t)columns)
      return entry->sublabel;

   /* Standard wrapping only replaces ASCII spaces. Paths and IDs
    * without any can be drawn and measured directly, even when long.
    * Wide-glyph wrapping can insert breaks between characters. */
   if (mui->word_wrap == word_wrap)
   {
      const char *line = entry->sublabel;
      const char *end  = line + len;
      if (!memchr(line, ' ', len))
         return line;

      /* A newline resets the standard wrapper's column count. Byte
       * lengths bound the character counts even for UTF-8. */
      if (columns > 0)
      {
         while (end - line >= columns)
         {
            const char *br = (const char*)memchr(line, '\n', columns);
            if (!br)
               break;
            line = br + 1;
         }
         if (end - line < columns)
            return entry->sublabel;
      }
   }

   mui->row_text[0] = '\0';
   mui->word_wrap(mui->row_text, sizeof(mui->row_text), entry->sublabel, len,
         columns, mui->font_data.hint.wideglyph_width, 0);
   return mui->row_text;
}

/* A dropdown replaces the live list, but the rows behind it still
 * need the parent page's line breaks and baseline. */
static bool materialui_settings_text_layout(const materialui_handle_t *mui)
{
   return mui->popup.rows ? mui->popup.parent_settings
         : mui->settings_page && !mui->settings_results;
}

static int materialui_sublabel_columns(const materialui_handle_t *mui,
      const char *text, int width)
{
   unsigned advance = mui->font_data.hint.glyph_width;
   if (materialui_settings_text_layout(mui) && mui->word_wrap == word_wrap)
   {
      int columns;
      size_t len = text ? strlen(text) : 0;
      advance = MAX(advance, mui->settings_hint_width);
      columns = MAX(1, width / (int)advance);
      /* A proportional line near the estimate can still fit intact. */
      if (len >= (size_t)columns && len <= (size_t)columns * 2
            && mui->font_data.hint.font && !memchr(text, '\n', len))
      {
         int pixels = font_driver_get_message_width(mui->font_data.hint.font, text, len, 1.0f);
         if (pixels > 0 && pixels <= width)
            return (int)len + 1;
      }
      return columns;
   }
   return MAX(1, width / (int)advance);
}

/* > Returns number of lines required to display
 *   the sublabel of entry 'entry_idx' */
static uint8_t materialui_count_sublabel_lines(
      materialui_handle_t* mui, int usable_width,
      menu_rows_t *list, size_t entry_idx, bool has_icon, bool entry_selected)
{
   const menu_file_list_cbs_t *cbs;
   struct menu_row_view entry;
   settings_t *settings     = config_get_ptr();
   bool show_sublabels      = settings->bools.menu_show_sublabels;
   bool current_sel_only    = settings->bools.menu_show_sublabels_current_selection_only;
   int sublabel_width_max   = 0;

   if (!show_sublabels || (current_sel_only && !entry_selected))
      return 0;

   /* Search results may supply a section even without a callback. */
   cbs = (const menu_file_list_cbs_t*)list->list[entry_idx].actiondata;
   if (!cbs || (!cbs->action_sublabel && !cbs->setting))
      return 0;

   /* Get entry sublabel */
   MENU_ENTRY_INITIALIZE(entry);
   entry.sublabel_buffer = mui->row_sublabel;

   menu_entry_get(&entry, 0, entry_idx, list, true);

   /* If sublabel is empty, return immediately */
   if (!*entry.sublabel)
      return 0;

   /* Wrap sublabel string to fit available width */
   if (has_icon)
      usable_width -= (int)mui->icon_size;
   if (materialui_has_switch_column(mui, &entry, usable_width))
      usable_width -= (int)(materialui_settings_switch_width(mui) + mui->margin / 2);
   sublabel_width_max = usable_width - (int)mui->sublabel_padding;

   return materialui_count_lines(materialui_sublabel_view(mui, &entry,
         materialui_sublabel_columns(mui, entry.sublabel, sublabel_width_max)));
}

/* Category actions and their visibility switches share the same artwork.
 * The entry callback ID is available at layout time, after list insertion. */
static unsigned materialui_category_icon(enum msg_hash_enums id)
{
   id = menu_analog_label(id);
   switch (id)
   {
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_DELAY:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_ALT_TWO_TOUCH_INPUT:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TWO_TOUCH_INPUT:
         return MUI_TEXTURE_TOUCH_TWO;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_THREE_TOUCH_INPUT:
         return MUI_TEXTURE_TOUCH_THREE;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_FOUR_TOUCH_INPUT:
         return MUI_TEXTURE_TOUCH_FOUR;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ENABLE:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_TOUCH_SCREEN:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_POINTER_ENABLE:
         return MUI_TEXTURE_ONSCREEN_OVERLAY;
      case MENU_ENUM_LABEL_OVERLAY_AUTOLOAD_PREFERRED:
         return MUI_TEXTURE_ADD_TO_FAVORITES;
      case MENU_ENUM_LABEL_OSK_OVERLAY_PRESET:
      case MENU_ENUM_LABEL_OVERLAY_PRESET:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_OSK_OVERLAY_THEME:
      case MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY:
      case MENU_ENUM_LABEL_OVERLAY_OPACITY:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_BEHIND_MENU:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_IN_MENU:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_WHEN_GAMEPAD_CONNECTED:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_PORT:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS_PORT:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_METHOD:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_MOUSE_CURSOR:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SPEED:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_TO_DRAG:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_TO_DRAG:
      case MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS:
         return MUI_TEXTURE_MOUSE;
      case MENU_ENUM_LABEL_OVERLAY_EDITOR:
         return MUI_TEXTURE_ONSCREEN_OVERLAY;
      case MENU_ENUM_LABEL_OVERLAY_PARAMETERS:
         return MUI_TEXTURE_SETTINGS;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ALLOW_ANIMATED_IMAGES:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_ROTATE:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE:
      case MENU_ENUM_LABEL_INPUT_OSK_OVERLAY_AUTO_SCALE:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_SCALE:
      case MENU_ENUM_LABEL_OVERLAY_SCALE_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_ALLOW_OFFSCREEN:
      case MENU_ENUM_LABEL_OVERLAY_X_OFFSET_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_X_OFFSET_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_ON_TOUCH:
      case MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS:
         return MUI_TEXTURE_LIGHTGUN;
      case MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS:
         return MUI_TEXTURE_KEYBOARD;
#endif
#ifdef HAVE_COCOATOUCH
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_LEFT:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_RIGHT:
#endif
#ifdef RARCH_MOBILE
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_X:
#endif
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_X:
         return MUI_TEXTURE_AXIS_X;
#ifdef HAVE_COCOATOUCH
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_TOP:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_BOTTOM:
#endif
#ifdef RARCH_MOBILE
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_Y:
#endif
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_Y:
         return MUI_TEXTURE_AXIS_Y;
#ifdef HAVE_TEMPORAL_UPSCALER
      case MENU_ENUM_LABEL_VIDEO_DLSS_DIRECTORY:
      case MENU_ENUM_LABEL_VIDEO_FSR_DIRECTORY:
      case MENU_ENUM_LABEL_VIDEO_XESS_DIRECTORY:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_QUALITY:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_SHARPNESS:
      case MENU_ENUM_LABEL_VIDEO_DLSS_NR_SETTINGS:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER:
#endif
      case MENU_ENUM_LABEL_VIDEO_SCALE:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_AXIS:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_SCALING:
         return MUI_TEXTURE_SCALING;
#ifdef DINGUX
      case MENU_ENUM_LABEL_VIDEO_DINGUX_IPU_KEEP_ASPECT:
#endif
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX:
      case MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX:
      case MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO:
         return MUI_TEXTURE_MONITOR;
#if defined(HAVE_D3DKMT) || defined(HAVE_KMS)
      case MENU_ENUM_LABEL_VIDEO_SCANLINE_SYNC:
      case MENU_ENUM_LABEL_VIDEO_SCANLINE_SYNC_OFFSET:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
#endif
      case MENU_ENUM_LABEL_VIDEO_VI_WIDTH:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_VIDEO_CROP_OVERSCAN:
      case MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_TOP:
      case MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_BOTTOM:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_VIDEO_VFILTER:
      case MENU_ENUM_LABEL_VIDEO_SMOOTH:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_VIDEO_VSYNC:
      case MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL:
      case MENU_ENUM_LABEL_VIDEO_ADAPTIVE_VSYNC:
      case MENU_ENUM_LABEL_VIDEO_HARD_SYNC:
      case MENU_ENUM_LABEL_VRR_RUNLOOP_ENABLE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES:
      case MENU_ENUM_LABEL_VIDEO_SCAN_SUBFRAMES:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION:
      case MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES:
         return MUI_TEXTURE_OPACITY;
      case MENU_ENUM_LABEL_VIDEO_D3D9EX_PRESENT:
      case MENU_ENUM_LABEL_VIDEO_WAITABLE_SWAPCHAINS:
      case MENU_ENUM_LABEL_VIDEO_DRIVER_PACING:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_VIDEO_MAX_FRAME_LATENCY:
      case MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES:
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO:
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_VIDEO_MAX_SWAPCHAIN_IMAGES:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_VIDEO_SWAPCHAIN_BIT_DEPTH:
      case MENU_ENUM_LABEL_VIDEO_FORCE_SRGB_DISABLE:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_VIDEO_HW_DECODE:
         return MUI_TEXTURE_VIDEO;
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      case MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH:
         return MUI_TEXTURE_FILE;
#endif
      case MENU_ENUM_LABEL_VIDEO_ALLOW_ROTATE:
      case MENU_ENUM_LABEL_VIDEO_ROTATION:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_ROTATION:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_ROTATION:
      case MENU_ENUM_LABEL_SCREEN_ORIENTATION:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_VIDEO_SOFT_FILTER:
      case MENU_ENUM_LABEL_VIDEO_FILTER_FLICKER:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_AUTO:
      case MENU_ENUM_LABEL_VIDEO_FRAME_TIME_SAMPLE_FROM_DISPLAY:
      case MENU_ENUM_LABEL_VIDEO_AUTOSWITCH_PAL_THRESHOLD:
         return MUI_TEXTURE_LATENCY;
#if defined(HAVE_THREADS) && !defined(__PSL1GHT__) && !defined(__PS3__)
      case MENU_ENUM_LABEL_VIDEO_THREADED_DISPLAY_PACING:
      case MENU_ENUM_LABEL_VIDEO_PRESENT_TIMING_FROM_DISPLAY:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_VIDEO_THREADED_PRESENT_REPEAT:
         return MUI_TEXTURE_LOAD_STATE;
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_THREADS:
         return MUI_TEXTURE_SHADERS;
#endif
#if defined(HAVE_D3DKMT) || defined(HAVE_KMS) || (defined(HAVE_X11) && defined(HAVE_XCB)) || (defined(HAVE_WAYLAND) && defined(__linux__))
      case MENU_ENUM_LABEL_VIDEO_THREADED_PACING_VBLANK:
#endif
      case MENU_ENUM_LABEL_VIDEO_THREADED:
         return MUI_TEXTURE_DRIVERS;
#endif
#if defined(WIIU)
      case MENU_ENUM_LABEL_VIDEO_WIIU_PREFER_DRC:
#endif
      case MENU_ENUM_LABEL_VIDEO_MONITOR_INDEX:
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED:
      case MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SDL_DISPLAY_SERVER:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_VIDEO_DRIVER:
      case MENU_ENUM_LABEL_VIDEO_GPU_INDEX:
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_THREADED_PIPELINE:
      case MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS:
#endif
      case MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_USE_METAL_ARG_BUFFERS:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_SCREEN_RESOLUTION:
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_CTX_SCALING:
         return MUI_TEXTURE_SCALING;
#if defined(_WIN32) && !defined(__WINRT__)
      case MENU_ENUM_LABEL_VIDEO_DXGI_PRESENT:
#endif
#if defined(DINGUX) && defined(DINGUX_BETA)
      case MENU_ENUM_LABEL_VIDEO_DINGUX_REFRESH_RATE:
#endif
      case MENU_ENUM_LABEL_PAL60_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE:
      case MENU_ENUM_LABEL_VIDEO_AUTOSWITCH_REFRESH_RATE:
      case MENU_ENUM_LABEL_VIDEO_FSE_NEGOTIATION:
      case MENU_ENUM_LABEL_AUDIO_SYNC:
      case MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_UI_MENUBAR_ENABLE:
         return MUI_TEXTURE_SETTINGS;
#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) || \
    (defined(HAVE_COCOA) && !defined(HAVE_COCOATOUCH)) || \
    (defined(HAVE_SDL3) && !defined(WEBOS))
      case MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION:
         return MUI_TEXTURE_SAVE_STATE;
#else
      case MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE:
         return MUI_TEXTURE_SCALING;
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__) \
      && (!defined(_WIN32_WINNT) || _WIN32_WINNT >= 0x0500)
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_VRR_WORKAROUND:
         return MUI_TEXTURE_SWAP;
#endif
#ifdef __WINRT__
      case MENU_ENUM_LABEL_VIDEO_FORCE_RESOLUTION:
#endif
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY:
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_NOTCH_WRITE_OVER:
         return MUI_TEXTURE_SCALE;
#ifdef HAVE_WINDOW_OFFSET
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OFFSET_X:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OFFSET_Y:
#endif
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_FULLSCREEN:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_SHOW_DECORATIONS:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
      case MENU_ENUM_LABEL_VIDEO_GAMMA:
         return MUI_TEXTURE_OPACITY;
      case MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_HDR_ENABLE:
      case MENU_ENUM_LABEL_MENU_HDR_BRIGHTNESS_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_MAX_NITS:
#ifdef HAVE_WAYLAND
      case MENU_ENUM_LABEL_VIDEO_HDR_SEND_LUMINANCE:
#endif
#ifdef HAVE_VIDEO_WINDOWS
      case MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_PAPER_WHITE_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MENU_NITS:
#endif
      case MENU_ENUM_LABEL_BRIGHTNESS_CONTROL:
         return MUI_TEXTURE_BRIGHTNESS;
#ifdef HAVE_VIDEO_WINDOWS
      case MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_MODE:
#endif
      case MENU_ENUM_LABEL_VIDEO_HDR_USE_DISPLAY_PEAK:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_VIDEO_HDR_EXPAND_GAMUT:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_VIDEO_HDR_SCANLINES:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_HDR_SUBPIXEL_LAYOUT:
         return MUI_TEXTURE_SCALING;
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_CRT_SWITCH_HIRES_MENU:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_USE_CUSTOM_REFRESH_RATE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_SUPER:
         return MUI_TEXTURE_SCALING;
      case MENU_ENUM_LABEL_CRT_SWITCH_PORCH_ADJUST:
      case MENU_ENUM_LABEL_CRT_SWITCH_X_AXIS_CENTERING:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_CRT_SWITCH_VERTICAL_ADJUST:
         return MUI_TEXTURE_AXIS_Y;
#ifdef HAVE_MODELINE
      case MENU_ENUM_LABEL_CRT_SWITCH_WRITE_EDID:
         return MUI_TEXTURE_SAVE_STATE;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SCALING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_HDR:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_SCREENS:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_LAYOUT:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_LAYOUT:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SWAP:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_VIDEO_SPLIT_SCREENS:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_POSITION:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_POSITION:
         return MUI_TEXTURE_SCALING;
      case MENU_ENUM_LABEL_VIDEO_SPLIT_GAP:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_RATIO:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_SIZE:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_GAP:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_RATIO:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SMALL_SIZE:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_GAP:
         return MUI_TEXTURE_SCALE;
#ifdef HAVE_VIDEO_WINDOWS
      case MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE:
         return MUI_TEXTURE_USER_INTERFACE;
#ifdef VIDEO_WINDOWS_PLACED
      case MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_VIDEO_NOTIFICATIONS_WINDOW:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
#else
      case MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOWS_RESTORE:
         return MUI_TEXTURE_RESTART;
#endif
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_CLEAR:
         return MUI_TEXTURE_RESTART;
#ifdef ANDROID
      case MENU_ENUM_LABEL_VIDEO_BLANK_UNUSED_SCREENS:
         return MUI_TEXTURE_VISIBILITY;
#endif
#endif
      case MENU_ENUM_LABEL_VIDEO_STEREO_SWAP_EYES:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_VIDEO_STEREO_MODE:
      case MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS:
         return MUI_TEXTURE_STEREO;
      case MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_SUSPEND_SCREENSAVER_ENABLE:
         return MUI_TEXTURE_PAUSE;
      case MENU_ENUM_LABEL_VIDEO_SHADER_DELAY:
         return MUI_TEXTURE_LATENCY;
#ifdef HAVE_OPENXR
      case MENU_ENUM_LABEL_VIDEO_HEADSET_SETTINGS:
         return MUI_TEXTURE_STEREO;
#endif
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_ENABLE:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_FILTER:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_VIDEO_FILTER_REMOVE:
         return MUI_TEXTURE_REMOVE;
#endif
      case MENU_ENUM_LABEL_MENU_QUICK_CLASSIC:
      case MENU_ENUM_LABEL_PAUSE_LIBRETRO:
         return MUI_TEXTURE_PAUSE;
      case MENU_ENUM_LABEL_PAUSE_NONACTIVE:
      case MENU_ENUM_LABEL_MENU_STARTUP_PAGE:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_PAUSE_ON_DISCONNECT:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_MENU_SAVESTATE_RESUME:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_MENU_AUTO_INSERT_DISK:
         return MUI_TEXTURE_DISK;
      case MENU_ENUM_LABEL_MENU_INSERT_DISK_RESUME:
         return MUI_TEXTURE_RESUME;
      case MENU_ENUM_LABEL_QUIT_ON_CLOSE_CONTENT:
      case MENU_ENUM_LABEL_CONFIRM_QUIT:
         return MUI_TEXTURE_QUIT;
      case MENU_ENUM_LABEL_MENU_REMEMBER_SELECTION:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_CONFIRM_CLOSE:
         return MUI_TEXTURE_CLOSE;
      case MENU_ENUM_LABEL_CONFIRM_RESET:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_NAVIGATION_WRAPAROUND:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_SHOW_ADVANCED_SETTINGS:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_MENU_ENABLE_KIOSK_MODE:
      case MENU_ENUM_LABEL_MENU_KIOSK_MODE_PASSWORD:
         return MUI_TEXTURE_LOCK;
      case MENU_ENUM_LABEL_THREADED_DATA_RUNLOOP_ENABLE:
      case MENU_ENUM_LABEL_THREAD_PREFER_FAST_CORES:
      case MENU_ENUM_LABEL_VIDEO_THREAD_PRIORITY:
      case MENU_ENUM_LABEL_MAIN_THREAD_PRIORITY:
      case MENU_ENUM_LABEL_MENU_DRIVER:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION:
      case MENU_ENUM_LABEL_APPICON_SETTINGS:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_USER_LANGUAGE:
         return MUI_TEXTURE_FONT;
#if !TARGET_OS_OSX
      case MENU_ENUM_LABEL_VIDEO_DISABLE_COMPOSITION:
         return MUI_TEXTURE_VIDEO;
#endif
#ifdef HAVE_COMPANION_WIMP
      case MENU_ENUM_LABEL_UI_COMPANION_ENABLE:
      case MENU_ENUM_LABEL_UI_COMPANION_TOGGLE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ENABLE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_VIEW_TYPE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SHOW_WELCOME_SCREEN:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_UI_COMPANION_START_ON_BOOT:
         return MUI_TEXTURE_RESUME;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_TYPE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_QUALITY:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_DESKTOP_MENU_SUGGEST_LOADED_CORE_FIRST:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_DESKTOP_MENU_SAVE_LAST_TAB:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SAVE_GEOMETRY:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_DESKTOP_MENU_TOGGLE_CYCLE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_DESKTOP_MENU_QUICK_MENU_OPACITY:
         return MUI_TEXTURE_OPACITY;
      case MENU_ENUM_LABEL_DESKTOP_MENU_SCAN_FINISH_CONFIRM:
         return MUI_TEXTURE_SCAN;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_CACHE_LIMIT:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_MAX_SIZE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ICON_VIEW_ZOOM:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_DESKTOP_MENU_ALL_PLAYLISTS_LIST_MAX_COUNT:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ALL_PLAYLISTS_GRID_MAX_COUNT:
         return MUI_TEXTURE_PLAYLIST;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THEME:
         return MUI_TEXTURE_APPEARANCE;
#endif
      case MENU_ENUM_LABEL_MENU_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY:
      case MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY:
         return MUI_TEXTURE_OPACITY;
      case MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME:
      case MENU_ENUM_LABEL_MATERIALUI_CUTIE_HIGHLIGHT:
      case MENU_ENUM_LABEL_MENU_USE_PREFERRED_SYSTEM_COLOR_THEME:
      case MENU_ENUM_LABEL_MENU_CHANGED_SETTING_COLOR:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_MENU_WALLPAPER:
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPER:
      case MENU_ENUM_LABEL_MENU_LINEAR_FILTER:
      case MENU_ENUM_LABEL_MENU_BACKDROP_BLUR:
      case MENU_ENUM_LABEL_MENU_TEXTURE_MIPMAPPING:
      case MENU_ENUM_LABEL_MENU_ICON_RESOLUTION:
      case MENU_ENUM_LABEL_MATERIALUI_CUSTOM_ICONS:
      case MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT:
      case MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_LANDSCAPE:
      case MENU_ENUM_LABEL_MATERIALUI_DUAL_THUMBNAIL_LIST_VIEW_ENABLE:
      case MENU_ENUM_LABEL_MATERIALUI_THUMBNAIL_BACKGROUND_ENABLE:
      case MENU_ENUM_LABEL_THUMBNAILS:
      case MENU_ENUM_LABEL_LEFT_THUMBNAILS:
      case MENU_ENUM_LABEL_ICON_THUMBNAILS:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_BACKGROUND_ENABLE:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_MATERIALUI_ICONS_ENABLE:
      case MENU_ENUM_LABEL_MATERIALUI_SWITCH_ICONS:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_MATERIALUI_PLAYLIST_ICONS_ENABLE:
         return MUI_TEXTURE_PLAYLIST;
      case MENU_ENUM_LABEL_MATERIALUI_MENU_TRANSITION_ANIMATION:
      case MENU_ENUM_LABEL_MENU_HORIZONTAL_ANIMATION:
      case MENU_ENUM_LABEL_MENU_TICKER_SPEED:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION:
      case MENU_ENUM_LABEL_MATERIALUI_SHOW_NAV_BAR:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_MATERIALUI_AUTO_ROTATE_NAV_BAR:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_AUDIO:
         return MUI_TEXTURE_MUSIC;
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_THREADS:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_MENU_CHANGED_SETTING_SOURCE:
         return MUI_TEXTURE_INFO;
      case MENU_ENUM_LABEL_MENU_TICKER_TYPE:
      case MENU_ENUM_LABEL_MENU_TICKER_SMOOTH:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_MENU_SHOW_FULL_PATHS:
         return MUI_TEXTURE_DIRECTORY;
      case MENU_ENUM_LABEL_TIMEDATE_MODE:
      case MENU_ENUM_LABEL_TIMEDATE_12HOUR:
      case MENU_ENUM_LABEL_TIMEDATE_STYLE:
      case MENU_ENUM_LABEL_TIMEDATE_DATE_SEPARATOR:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_MOUSE_ENABLE:
         return MUI_TEXTURE_MOUSE;
      case MENU_ENUM_LABEL_POINTER_ENABLE:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_MENU_INPUT_SWAP_OK_CANCEL:
      case MENU_ENUM_LABEL_MENU_INPUT_SWAP_SCROLL:
         return MUI_TEXTURE_SWAP;
#ifdef HAVE_REMOTE_RETROPAD
      case MSG_INPUT_PORT_TEST:
      case MSG_REMOTE_PAD_TEST:
#endif
      case MENU_ENUM_LABEL_INPUT_PORT_SETUP_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_MAPPING_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_PERIPHERAL_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_BEHAVIOR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS:
         return MUI_TEXTURE_DPAD;
      case MENU_ENUM_LABEL_INPUT_CONTROLLERS:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS:
      case MENU_ENUM_LABEL_INPUT_ASSIGN_PORTS_KEYBOARD:
      case MENU_ENUM_LABEL_INPUT_SMALL_KEYBOARD_ENABLE:
      case MENU_ENUM_LABEL_INPUT_KEYBOARD_GAMEPAD_MAPPING_TYPE:
         return MUI_TEXTURE_KEYBOARD;
      case MENU_ENUM_LABEL_INPUT_MENU_SETTINGS:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_INPUT_MAX_USERS:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_INPUT_AUTO_MOUSE_GRAB:
         return MUI_TEXTURE_MOUSE;
      case MENU_ENUM_LABEL_INPUT_AUTO_GAME_FOCUS:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_INPUT_AUTODETECT_ENABLE:
         return MUI_TEXTURE_SCAN;
      case MENU_ENUM_LABEL_INPUT_REMAP_BINDS_ENABLE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_INPUT_REMAP_SORT_BY_CONTROLLER_ENABLE:
         return MUI_TEXTURE_SORT;
      case MENU_ENUM_LABEL_INPUT_ASSIGN_PORTS_ON_BUTTON_PRESS:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_INPUT_ROTATION:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_INPUT_SOCD_HORIZONTAL:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL:
         return MUI_TEXTURE_AXIS_Y;
      case MENU_ENUM_LABEL_INPUT_ICADE_ENABLE:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_DESCRIPTOR_LABEL_SHOW:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_INPUT_DESCRIPTOR_HIDE_UNBOUND:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD:
         return MUI_TEXTURE_AXIS_THRESHOLD;
      case MENU_ENUM_LABEL_INPUT_TRIGGER_FULL_RANGE:
         return MUI_TEXTURE_TRIGGER_RANGE;
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
         return MUI_TEXTURE_TRIGGER_ZONE;
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
         return MUI_TEXTURE_OUTER_ZONE;
      case MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE:
         return MUI_TEXTURE_ANTI_ZONE;
      case MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE:
         return MUI_TEXTURE_RESPONSE_CURVE;
      case MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY:
         return MUI_TEXTURE_SENSITIVITY;
      case MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT:
      case MENU_ENUM_LABEL_INPUT_POLL_TYPE_BEHAVIOR:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_INPUT_BIND_HOLD:
      case MENU_ENUM_LABEL_INPUT_TOUCH_ENABLE:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_INPUT_TOUCH_SCALE:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_INPUT_JOYPAD_BACKGROUND:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_TURBO_ENABLE:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_INPUT_TURBO_MODE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_INPUT_TURBO_BIND:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_TURBO_BUTTON:
      case MENU_ENUM_LABEL_VIBRATE_ON_KEYPRESS:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_INPUT_TURBO_ALLOW_DPAD:
         return MUI_TEXTURE_DPAD;
      case MENU_ENUM_LABEL_INPUT_TURBO_PERIOD:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE:
         return MUI_TEXTURE_PULSE;
      case MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_SENSORS_ENABLE:
         return MUI_TEXTURE_BRIGHTNESS;
      case MENU_ENUM_LABEL_INPUT_SENSOR_ORIENTATION:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_INPUT_SENSOR_ACCELEROMETER_SENSITIVITY:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_INPUT_SENSOR_GYROSCOPE_SENSITIVITY:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS:
      case MENU_ENUM_LABEL_ENABLE_DEVICE_VIBRATION:
      case MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_INPUT_UNIFIED_MENU_CONTROLS:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_ALL_USERS_CONTROL_MENU:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_MENU_SINGLECLICK_PLAYLISTS:
         return MUI_TEXTURE_PLAYLIST;
      case MENU_ENUM_LABEL_MENU_ALLOW_TABS_BACK:
         return MUI_TEXTURE_BACK;
      case MENU_ENUM_LABEL_MENU_SCROLL_QUICK:
      case MENU_ENUM_LABEL_MENU_SCROLL_FAST:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_MENU_SCROLL_DELAY:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_INPUT_DISABLE_INFO_BUTTON:
         return MUI_TEXTURE_INFO;
      case MENU_ENUM_LABEL_INPUT_DISABLE_SEARCH_BUTTON:
         return MUI_TEXTURE_SEARCH;
      case MENU_ENUM_LABEL_INPUT_DISABLE_LEFT_ANALOG_IN_MENU:
         return MUI_TEXTURE_LEFT_STICK;
      case MENU_ENUM_LABEL_INPUT_DISABLE_RIGHT_ANALOG_IN_MENU:
         return MUI_TEXTURE_RIGHT_STICK;
      case MENU_ENUM_LABEL_VIDEO_FONT_ENABLE:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
      case MENU_ENUM_LABEL_MENU_WIDGETS_ENABLE:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_AUTO:
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR:
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR_WINDOWED:
#endif
      case MENU_ENUM_LABEL_WIDGET_VOLUME_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_FONT_SIZE:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_VIDEO_FONT_PATH:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_WIDGET_VOLUME_POSITION:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_X:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_ENABLE:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_WIDGET_VOLUME_ROUNDING:
      case MENU_ENUM_LABEL_WIDGET_VOLUME_RED:
      case MENU_ENUM_LABEL_WIDGET_VOLUME_GREEN:
      case MENU_ENUM_LABEL_WIDGET_VOLUME_BLUE:
      case MENU_ENUM_LABEL_VALUE_PICKER_VOLUME:
      case MENU_ENUM_LABEL_VALUE_PICKER_NOTIFICATION:
      case MENU_ENUM_LABEL_VALUE_PICKER_BACKGROUND:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_TIME_SHOW:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_STATISTICS_HIDE_IN_MENU:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_WHEN_MENU_IS_ALIVE:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
#ifdef HAVE_CHEATS
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CHEATS_APPLIED:
         return MUI_TEXTURE_CORE_CHEAT_OPTIONS;
#endif
#ifdef HAVE_PATCH
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_PATCH_APPLIED:
         return MUI_TEXTURE_FILE;
#endif
#ifdef HAVE_CORE_SIGNING_TEST_KEY
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CORE_SIGNING_TEST_KEY:
         return MUI_TEXTURE_CORES;
#endif
#ifdef HAVE_NETWORKING
#ifdef HAVE_GFX_WIDGETS
      case MENU_ENUM_LABEL_NETPLAY_PING_SHOW:
         return MUI_TEXTURE_NETWORK;
#endif
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_NETPLAY_EXTRA:
         return MUI_TEXTURE_NETPLAY;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESUME_CONTENT:
         return MUI_TEXTURE_RESUME;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESTART_CONTENT:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CLOSE_CONTENT:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG_FAILS:
         return MUI_TEXTURE_CLOSE;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CORE_OPTIONS_FLUSH:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SAVE_STATE:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE:
         return MUI_TEXTURE_UNDO_SAVE_STATE;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
         return MUI_TEXTURE_LOAD_STATE;
#ifdef HAVE_SCREENSHOTS
#ifdef HAVE_GFX_WIDGETS
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_DURATION:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_FLASH:
         return MUI_TEXTURE_CAMERA;
#endif
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_TAKE_SCREENSHOT:
         return MUI_TEXTURE_TAKE_SCREENSHOT;
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_OVERLAYS:
         return MUI_TEXTURE_ONSCREEN_OVERLAY;
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_CONTENT_SHOW_REWIND:
         return MUI_TEXTURE_HISTORY;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CONFIG_OVERRIDE_LOAD:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CHEATS:
         return MUI_TEXTURE_CORE_CHEAT_OPTIONS;
#ifdef HAVE_GAME_AI
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_AI:
         return MUI_TEXTURE_CORES;
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SHADERS:
         return MUI_TEXTURE_SHADERS;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESET_CORE_ASSOCIATION:
         return MUI_TEXTURE_CORES;
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_DOWNLOAD_THUMBNAILS:
         return MUI_TEXTURE_IMAGE;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_OPTIONS:
      case MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS:
         return MUI_TEXTURE_CORE_OPTIONS;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CORE:
#ifdef HAVE_DYNAMIC
      case MENU_ENUM_LABEL_CONTENT_SHOW_CONTENTLESS_CORES:
#endif
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT:
      case MENU_ENUM_LABEL_MENU_SHOW_START_SESSION:
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT_ANIMATION:
         return MUI_TEXTURE_LOAD_CONTENT;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_DISC:
      case MENU_ENUM_LABEL_MENU_SHOW_DUMP_DISC:
#if defined(HAVE_CDROM) && defined(HAVE_LAKKA)
      case MENU_ENUM_LABEL_MENU_SHOW_EJECT_DISC:
#endif
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SET_INITIAL_DISK:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_DISK_CONTROL:
         return MUI_TEXTURE_DISK;
      case MENU_ENUM_LABEL_CONTENT_SHOW_HISTORY:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES_FIRST:
         return MUI_TEXTURE_ADD_TO_FAVORITES;
      case MENU_ENUM_LABEL_CONTENT_SHOW_IMAGES:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_CONTENT_SHOW_NETPLAY:
         return MUI_TEXTURE_NETPLAY;
      case MENU_ENUM_LABEL_CONTENT_SHOW_ADD_ENTRY:
         return MUI_TEXTURE_ADD;
      case MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE:
         return MUI_TEXTURE_SEARCH;
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_MENU_SHOW_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_MENU_SHOW_CORE_UPDATER:
         return MUI_TEXTURE_UPDATER;
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_STATISTICS_SHOW:
         return MUI_TEXTURE_INFO;
#if !TARGET_OS_IPHONE
      case MENU_ENUM_LABEL_MENU_SHOW_QUIT_RETROARCH:
         return MUI_TEXTURE_QUIT;
      case MENU_ENUM_LABEL_MENU_SHOW_RESTART_RETROARCH:
         return MUI_TEXTURE_RESTART;
#endif
      case MENU_ENUM_LABEL_MENU_SHOW_REBOOT:
      case MENU_ENUM_LABEL_MENU_SHOW_SHUTDOWN:
         return MUI_TEXTURE_POWER_MANAGEMENT;
      case MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER_INTERFACE:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ONSCREEN_DISPLAY:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER:
         return MUI_TEXTURE_FILE_BROWSER_SETTINGS;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_STREAMING:
      case MENU_ENUM_LABEL_VIDEO_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_VIDEO:
      case MENU_ENUM_LABEL_CONTENT_SHOW_VIDEO:
      case MENU_ENUM_LABEL_FRAMECOUNT_SHOW:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_REFRESH_RATE:
         return MUI_TEXTURE_VIDEO;
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_THREAD_PRIORITY:
         return MUI_TEXTURE_PRIORITY;
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_AUDIO_WASAPI_MMCSS:
         return MUI_TEXTURE_DRIVERS;
#endif
      case MENU_ENUM_LABEL_AUDIO_PIPELINE_FILL_CAP:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_AUDIO_TIME_STRETCH:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_AUDIO_TIME_STRETCH_LOWPASS:
         return MUI_TEXTURE_MIXER;
#endif
      case MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA:
         return MUI_TEXTURE_MIXER;
      case MENU_ENUM_LABEL_AUDIO_SINK_RATE_ESTIMATION:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_AUDIO_ENABLE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_ENABLE:
#endif
         return MUI_TEXTURE_POWER_MANAGEMENT;
      case MENU_ENUM_LABEL_AUDIO_DRIVER:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_DRIVER:
#endif
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE:
#endif
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
      case MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
#endif
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_MICROPHONE_BLOCK_FRAMES:
#endif
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY:
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_HQ_OVERSAMPLING:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_QUALITY:
#endif
         return MUI_TEXTURE_MIXER;
      case MENU_ENUM_LABEL_AUDIO_FASTPATH_S16:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_AUDIO_HEADPHONE_VIRTUAL_SURROUND:
         return MUI_TEXTURE_HEADPHONES;
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_AUDIO_WASAPI_EXCLUSIVE_MODE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_EXCLUSIVE_MODE:
#endif
         return MUI_TEXTURE_LOCK;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_FLOAT_FORMAT:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_SH_BUFFER_LENGTH:
#endif
      case MENU_ENUM_LABEL_AUDIO_WASAPI_SH_BUFFER_LENGTH:
         return MUI_TEXTURE_LATENCY;
#endif
#ifdef HAVE_ASIO
      case MENU_ENUM_LABEL_AUDIO_ASIO_CONTROL_PANEL:
         return MUI_TEXTURE_SETTINGS;
      case MENU_ENUM_LABEL_AUDIO_ASIO_OUTPUT_CHANNEL:
         return MUI_TEXTURE_MIXER;
#endif
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_LAYOUT:
      case MENU_ENUM_LABEL_AUDIO_DEVICE:
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS:
         return MUI_TEXTURE_SPEAKER;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_DEVICE:
      case MENU_ENUM_LABEL_MICROPHONE_SETTINGS:
         return MUI_TEXTURE_MICROPHONE;
#endif
#ifdef HAVE_AUDIOMIXER
      case MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS:
         return MUI_TEXTURE_MIXER;
#endif
      case MENU_ENUM_LABEL_MIDI_INPUT:
         return MUI_TEXTURE_MIDI_INPUT;
      case MENU_ENUM_LABEL_MIDI_OUTPUT:
         return MUI_TEXTURE_MIDI_OUTPUT;
      case MENU_ENUM_LABEL_AUDIO_MUTE:
      case MENU_ENUM_LABEL_AUDIO_RESPECT_SILENT_MODE:
         return MUI_TEXTURE_MUTE;
      case MENU_ENUM_LABEL_AUDIO_MIXER_MUTE:
         return MUI_TEXTURE_MIXER_MUTE;
      case MENU_ENUM_LABEL_AUDIO_REWIND_MUTE:
         return MUI_TEXTURE_REWIND_MUTE;
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_MUTE:
         return MUI_TEXTURE_FAST_FORWARD_MUTE;
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_SPEEDUP:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_CALLBACK:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_SYSTEM_BGM_ENABLE:
         return MUI_TEXTURE_MUSIC;
#ifdef HAVE_DSP_FILTER
      case MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN:
         return MUI_TEXTURE_CORE_OPTIONS;
      case MENU_ENUM_LABEL_AUDIO_DSP_PLUGIN_REMOVE:
         return MUI_TEXTURE_REMOVE;
#endif
      case MENU_ENUM_LABEL_AUDIO_VOLUME:
      case MENU_ENUM_LABEL_MIDI_VOLUME:
         return MUI_TEXTURE_SPEAKER;
      case MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_ENABLE_MENU:
         return MUI_TEXTURE_MIXER;
      case MENU_ENUM_LABEL_MENU_SOUND_OK:
         return MUI_TEXTURE_CHECKMARK;
      case MENU_ENUM_LABEL_MENU_SOUND_CANCEL:
         return MUI_TEXTURE_CLOSE;
      case MENU_ENUM_LABEL_MENU_SOUND_NOTICE:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
      case MENU_ENUM_LABEL_MENU_SOUND_BGM:
         return MUI_TEXTURE_MUSIC;
      case MENU_ENUM_LABEL_MENU_SOUND_SCROLL:
         return MUI_TEXTURE_AXIS_Y;
      case MENU_ENUM_LABEL_MENU_SOUNDS:
         return MUI_TEXTURE_TAP;
      case MENU_ENUM_LABEL_AUDIO_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AUDIO:
      case MENU_ENUM_LABEL_CONTENT_SHOW_MUSIC:
         return MUI_TEXTURE_MUSIC;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CONTROLS:
      case MENU_ENUM_LABEL_INPUT_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_INPUT:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_REMAP_LOAD:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_CONTENT_SHOW_LATENCY:
      case MENU_ENUM_LABEL_LATENCY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LATENCY:
      case MENU_ENUM_LABEL_FPS_SHOW:
      case MENU_ENUM_LABEL_FPS_UPDATE_INTERVAL:
      case MENU_ENUM_LABEL_MEMORY_UPDATE_INTERVAL:
         return MUI_TEXTURE_LATENCY;
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_SETTINGS:
      case MENU_ENUM_LABEL_REWIND_ENABLE:
         return MUI_TEXTURE_REWIND;
      case MENU_ENUM_LABEL_REWIND_GRANULARITY:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE_STEP:
         return MUI_TEXTURE_SCALE;
#endif
      case MENU_ENUM_LABEL_MENU_FRAME_RATE:
      case MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_VIDEO_FRAME_TIME_SAMPLE_GATED:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_FRAME_TIME_COUNTER_AUTO_RESET:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_SLOWMOTION_RATIO:
         return MUI_TEXTURE_SLOW_MOTION;
      case MENU_ENUM_LABEL_FASTFORWARD_FRAMESKIP:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_FASTFORWARD_RATIO:
      case MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FRAME_THROTTLE:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_FAST_FORWARD:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_DRIVER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DRIVERS:
      case MENU_ENUM_LABEL_MEMORY_SHOW:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_SORT_SAVEFILES_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_ENABLE:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SORT_SCREENSHOTS_BY_CONTENT_ENABLE:
         return MUI_TEXTURE_DIRECTORY;
      case MENU_ENUM_LABEL_SAVEFILES_IN_CONTENT_DIR_ENABLE:
      case MENU_ENUM_LABEL_SAVESTATES_IN_CONTENT_DIR_ENABLE:
      case MENU_ENUM_LABEL_SCREENSHOTS_IN_CONTENT_DIR_ENABLE:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_AUTOSAVE_INTERVAL:
      case MENU_ENUM_LABEL_SAVESTATE_AUTOMATIC_INTERVAL:
      case MENU_ENUM_LABEL_REPLAY_CHECKPOINT_INTERVAL:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_BLOCK_SRAM_OVERWRITE:
         return MUI_TEXTURE_LOCK;
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_SAVE:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_LOAD:
      case MENU_ENUM_LABEL_REPLAY_CHECKPOINT_DESERIALIZE:
         return MUI_TEXTURE_LOAD_STATE;
      case MENU_ENUM_LABEL_SAVESTATE_SLOT_SIZE:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_SAVESTATE_THUMBNAIL_ENABLE:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_INDEX:
         return MUI_TEXTURE_ADD;
      case MENU_ENUM_LABEL_SAVESTATE_MAX_KEEP:
      case MENU_ENUM_LABEL_REPLAY_MAX_KEEP:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_REPLAY_AUTO_INDEX:
         return MUI_TEXTURE_LOAD_STATE;
      case MENU_ENUM_LABEL_VIDEO_GPU_SCREENSHOT:
         return MUI_TEXTURE_TAKE_SCREENSHOT;
#ifdef HAVE_COMPRESSION
      case MENU_ENUM_LABEL_SAVE_FILE_COMPRESSION:
      case MENU_ENUM_LABEL_SAVESTATE_FILE_COMPRESSION:
#ifdef HAVE_RZSTD
      case MENU_ENUM_LABEL_SAVE_COMPRESSION_CODEC:
#endif
         return MUI_TEXTURE_ARCHIVE;
#endif
#if HAVE_CLOUDSYNC
      case MENU_ENUM_LABEL_CLOUD_SYNC_SETTINGS:
      case MENU_ENUM_LABEL_CLOUD_SYNC_ENABLE:
         return MUI_TEXTURE_CLOUD;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_MODE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_CLOUD_SYNC_DESTRUCTIVE:
         return MUI_TEXTURE_REMOVE;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SAVE_FILES:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SAVE_STATES:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_CONFIGS:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_THUMBS:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SYSTEM:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_CLOUD_SYNC_DRIVER:
         return MUI_TEXTURE_DRIVERS;
#ifdef HAVE_S3
      case MENU_ENUM_LABEL_CLOUD_SYNC_ACCESS_KEY_ID:
#endif
      case MENU_ENUM_LABEL_CLOUD_SYNC_USERNAME:
         return MUI_TEXTURE_USER;
#ifdef HAVE_S3
      case MENU_ENUM_LABEL_CLOUD_SYNC_SECRET_ACCESS_KEY:
#endif
      case MENU_ENUM_LABEL_CLOUD_SYNC_PASSWORD:
         return MUI_TEXTURE_LOCK;
#ifdef HAVE_NFSCLIENT
      case MENU_ENUM_LABEL_CLOUD_SYNC_NFS_SUBDIR:
         return MUI_TEXTURE_DIRECTORY;
#endif
#ifdef HAVE_S3
      case MENU_ENUM_LABEL_CLOUD_SYNC_S3_URL:
#endif
      case MENU_ENUM_LABEL_CLOUD_SYNC_URL:
         return MUI_TEXTURE_LOCATION;
#endif
      case MENU_ENUM_LABEL_CORE_FIRMWARE_NOTIFICATION_ENABLE:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
      case MENU_ENUM_LABEL_CORE_INFO_CACHE_ENABLE:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_CORE_INFO_SAVESTATE_BYPASS:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_SYSTEMFILES_IN_CONTENT_DIR_ENABLE:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_CORE_OPTION_CATEGORY_ENABLE:
         return MUI_TEXTURE_CORE_OPTIONS;
      case MENU_ENUM_LABEL_DRIVER_SWITCH_ENABLE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_VIDEO_SHARED_CONTEXT:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_DUMMY_ON_CORE_SHUTDOWN:
         return MUI_TEXTURE_POWER_MANAGEMENT;
#ifndef HAVE_DYNAMIC
      case MENU_ENUM_LABEL_ALWAYS_RELOAD_CORE_ON_RUN_CONTENT:
         return MUI_TEXTURE_RESTART;
#endif
#ifdef HAVE_CORE_SIGNATURES
      case MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK:
         return MUI_TEXTURE_CHECKMARK;
#endif
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_UPDATER_SETTINGS:
         return MUI_TEXTURE_UPDATER;
      case MENU_ENUM_LABEL_CORE_UPDATER_BUILDBOT_URL:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_BUILDBOT_ASSETS_URL:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_EXTRACT_ARCHIVE:
         return MUI_TEXTURE_FOLDER;
#ifdef HAVE_ASSET_MOUNTS
      case MENU_ENUM_LABEL_KEEP_ASSETS_IN_ZIP:
#endif
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP_COMPRESS:
         return MUI_TEXTURE_ARCHIVE;
      case MENU_ENUM_LABEL_CORE_UPDATER_CATEGORIES:
      case MENU_ENUM_LABEL_CORE_UPDATER_SHOW_EXPERIMENTAL_CORES:
         return MUI_TEXTURE_EXPERIMENTAL;
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE:
         return MUI_TEXTURE_HISTORY;
#endif
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS:
         return MUI_TEXTURE_MIDI_INPUT;
#endif
      case MENU_ENUM_LABEL_PLAYLIST_USE_FILENAME:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_PLAYLIST_ALLOW_NON_PNG:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_PLAYLIST_THUMBNAIL_OTHER_REGIONS:
         return MUI_TEXTURE_LOCATION;
      case MENU_ENUM_LABEL_HISTORY_LIST_ENABLE:
      case MENU_ENUM_LABEL_PLAYLIST_SUBLABEL_LAST_PLAYED_STYLE:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_CONTENT_HISTORY_SIZE:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_CONTENT_FAVORITES_SIZE:
         return MUI_TEXTURE_ADD_TO_FAVORITES;
      case MENU_ENUM_LABEL_OZONE_TRUNCATE_PLAYLIST_NAME:
      case MENU_ENUM_LABEL_PLAYLIST_ENTRY_RENAME:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME:
      case MENU_ENUM_LABEL_PLAYLIST_SORT_ALPHABETICAL:
         return MUI_TEXTURE_SORT;
      case MENU_ENUM_LABEL_PLAYLIST_PORTABLE_PATHS:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_PLAYLIST_ENTRY_REMOVE:
         return MUI_TEXTURE_REMOVE;
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_INLINE_CORE_NAME:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_HISTORY_ICONS:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_SUBLABELS:
         return MUI_TEXTURE_INFO;
      case MENU_ENUM_LABEL_PLAYLIST_SUBLABEL_RUNTIME_TYPE:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_PLAYLIST_FUZZY_ARCHIVE_MATCH:
         return MUI_TEXTURE_SEARCH;
      case MENU_ENUM_LABEL_SCAN_WITHOUT_CORE_MATCH:
         return MUI_TEXTURE_SCAN;
      case MENU_ENUM_LABEL_SCAN_SERIAL_AND_CRC:
         return MUI_TEXTURE_CHECKMARK;
      case MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG:
         return MUI_TEXTURE_LOGGING;
      case MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG_AGGREGATE:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_PLAYLIST_USE_OLD_FORMAT:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_PLAYLIST_COMPRESSION:
         return MUI_TEXTURE_ARCHIVE;
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST:
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_ENTRY_IDX:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_PLAYLIST:
      case MENU_ENUM_LABEL_PLAYLIST_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLIST_TABS:
         return MUI_TEXTURE_PLAYLIST;
      case MENU_ENUM_LABEL_CORE_MANAGER_LIST:
      case MENU_ENUM_LABEL_CORE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CORE:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_SAVING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_SAVING:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_CAMERA_DRIVER:
      case MENU_ENUM_LABEL_VIDEO_RECORD_THREADS:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_VIDEO_RECORD_QUALITY:
      case MENU_ENUM_LABEL_VIDEO_STREAM_QUALITY:
         return MUI_TEXTURE_QUALITY;
      case MENU_ENUM_LABEL_RECORD_CONFIG:
      case MENU_ENUM_LABEL_STREAM_CONFIG:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_VIDEO_POST_FILTER_RECORD:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_VIDEO_GPU_RECORD:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_VIDEO_RECORD_GAME_ONLY:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_VIDEO_RECORD_ALLOW_FRAME_DROP:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_VIDEO_RECORD_HW_ENCODER:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_VIDEO_RECORD_FIFO_FRAMES:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_STREAMING_MODE:
         return MUI_TEXTURE_MIDI_OUTPUT;
      case MENU_ENUM_LABEL_STREAMING_TITLE:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_STREAMING_URL:
         return MUI_TEXTURE_LOCATION;
      case MENU_ENUM_LABEL_UDP_STREAM_PORT:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_LOCATION_ALLOW:
         return MUI_TEXTURE_LOCATION;
      case MENU_ENUM_LABEL_DISCORD_ALLOW:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_ACCOUNTS_LIST:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_NETPLAY_NICKNAME:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_ACCOUNTS_YOUTUBE:
      case MENU_ENUM_LABEL_ACCOUNTS_TWITCH:
      case MENU_ENUM_LABEL_ACCOUNTS_FACEBOOK:
      case MENU_ENUM_LABEL_ACCOUNTS_KICK:
         return MUI_TEXTURE_MIDI_OUTPUT;
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
      case MENU_ENUM_LABEL_KEYCHAIN_PASSPHRASE:
         return MUI_TEXTURE_PASSPHRASE;
#endif
      case MENU_ENUM_LABEL_PRIVACY_SETTINGS:
         return MUI_TEXTURE_LOCK;
      case MENU_ENUM_LABEL_CAMERA_PREVIEW:
         return MUI_TEXTURE_VISIBILITY;
#ifdef HAVE_GFX_WIDGETS
      case MENU_ENUM_LABEL_CAMERA_PIP:
         return MUI_TEXTURE_SCALING;
      case MENU_ENUM_LABEL_CAMERA_PIP_CORNER:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_CAMERA_PIP_SIZE:
         return MUI_TEXTURE_SCALE;
#endif
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE:
         return MUI_TEXTURE_SEARCH;
      case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_PYROWAVE_SEND:
      case MENU_ENUM_LABEL_PYROWAVE_FULL_OUTPUT:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_PYROWAVE_DEVICE_NAME:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY:
         return MUI_TEXTURE_FOLDER;
#endif
      case MENU_ENUM_LABEL_RECORD_DRIVER:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_RECORDING:
      case MENU_ENUM_LABEL_RECORDING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_RECORDING:
         return MUI_TEXTURE_RECORDING;
      case MENU_ENUM_LABEL_CAMERA_ALLOW:
      case MENU_ENUM_LABEL_CAMERA_DEVICE:
      case MENU_ENUM_LABEL_CAMERA_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CAMERA:
         return MUI_TEXTURE_CAMERA;
      case MENU_ENUM_LABEL_CONFIG_SAVE_ON_EXIT:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_REMAP_SAVE_ON_EXIT:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_GAME_SPECIFIC_OPTIONS:
         return MUI_TEXTURE_CORE_OPTIONS;
      case MENU_ENUM_LABEL_AUTO_OVERRIDES_ENABLE:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_AUTO_REMAPS_ENABLE:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_INITIAL_DISK_CHANGE_ENABLE:
         return MUI_TEXTURE_DISK;
      case MENU_ENUM_LABEL_CONFIG_SAVE_MINIMAL:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_GLOBAL_CORE_OPTIONS:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_CONFIGURATION_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CONFIGURATION:
      case MENU_ENUM_LABEL_MENU_SHOW_CONFIGURATIONS:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_ACCESSIBILITY_NARRATOR_SPEECH_SPEED:
         return MUI_TEXTURE_WAVEFORM;
      case MENU_ENUM_LABEL_ACCESSIBILITY_ENABLED:
      case MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACCESSIBILITY:
         return MUI_TEXTURE_ACCESSIBILITY;
#ifdef HAVE_TRANSLATE
      case MENU_ENUM_LABEL_AI_SERVICE_MODE:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_AI_SERVICE_URL:
         return MUI_TEXTURE_LOCATION;
      case MENU_ENUM_LABEL_AI_SERVICE_BACKEND:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_AI_SERVICE_PAUSE:
         return MUI_TEXTURE_PAUSE;
      case MENU_ENUM_LABEL_AI_SERVICE_SOURCE_LANG:
         return MUI_TEXTURE_MIDI_INPUT;
      case MENU_ENUM_LABEL_AI_SERVICE_TARGET_LANG:
         return MUI_TEXTURE_MIDI_OUTPUT;
      case MENU_ENUM_LABEL_AI_SERVICE_ENABLE:
      case MENU_ENUM_LABEL_AI_SERVICE_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AI_SERVICE:
         return MUI_TEXTURE_AI_SERVICE;
#endif
      case MENU_ENUM_LABEL_CPU_PERFPOWER:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_SUSTAINED_PERFORMANCE_MODE:
         return MUI_TEXTURE_PRIORITY;
#ifdef HAVE_LAKKA
      case MENU_ENUM_LABEL_GAMEMODE_ENABLE:
         return MUI_TEXTURE_CONTROLS;
#endif
#ifdef _3DS
      case MENU_ENUM_LABEL_NEW3DS_SPEEDUP_ENABLE:
         return MUI_TEXTURE_FAST_FORWARD;
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN_IDLE_DISABLE:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN:
#endif
      case MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_POWER_MANAGEMENT:
         return MUI_TEXTURE_POWER_MANAGEMENT;
      case MENU_ENUM_LABEL_BLUETOOTH_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_BLUETOOTH:
         return MUI_TEXTURE_BLUETOOTH;
#ifdef HAVE_NETWORKING
#ifdef HAVE_SMBCLIENT
      case MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS:
         return MUI_TEXTURE_FOLDER;
#endif
#ifdef HAVE_NFSCLIENT
      case MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS:
         return MUI_TEXTURE_DIRECTORY;
#endif
      case MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE:
         return MUI_TEXTURE_NETWORK;
      case MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER:
#ifdef HAVE_MCP
      case MENU_ENUM_LABEL_MCP_SERVER_ENABLE:
#endif
         return MUI_TEXTURE_SERVER;
      case MENU_ENUM_LABEL_NETPLAY_MITM_SERVER:
      case MENU_ENUM_LABEL_NETPLAY_CUSTOM_MITM_SERVER:
      case MENU_ENUM_LABEL_NETPLAY_IP_ADDRESS:
         return MUI_TEXTURE_LOCATION;
      case MENU_ENUM_LABEL_NETPLAY_TCP_UDP_PORT:
      case MENU_ENUM_LABEL_NETWORK_CMD_PORT:
      case MENU_ENUM_LABEL_NETWORK_REMOTE_PORT:
#ifdef HAVE_MCP
      case MENU_ENUM_LABEL_MCP_SERVER_PORT:
#endif
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_NETPLAY_MAX_CONNECTIONS:
#ifdef HAVE_NETWORKGAMEPAD
      case MENU_ENUM_LABEL_NETWORK_REMOTE_FIRST_SENDER:
#endif
      case MENU_ENUM_LABEL_NETWORK_REMOTE_USERS:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_NETPLAY_MAX_PING:
      case MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_MIN:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_NETPLAY_REQUIRE_SLAVES:
      case MENU_ENUM_LABEL_NETPLAY_PASSWORD:
      case MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD:
#ifdef HAVE_MCP
      case MENU_ENUM_LABEL_MCP_SERVER_TOKEN:
#endif
         return MUI_TEXTURE_LOCK;
      case MENU_ENUM_LABEL_NETPLAY_START_AS_SPECTATOR:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_NETPLAY_FADE_CHAT:
         return MUI_TEXTURE_OPACITY;
      case MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_NAME:
         return MUI_TEXTURE_FONT;
      case MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_MSG:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING:
         return MUI_TEXTURE_PAUSE;
      case MENU_ENUM_LABEL_NETPLAY_ANALOG_JOYPADS:
      case MENU_ENUM_LABEL_NETPLAY_SHARE_ANALOG:
         return MUI_TEXTURE_LEFT_STICK;
      case MENU_ENUM_LABEL_NETPLAY_LOCKSTEP:
      case MENU_ENUM_LABEL_NETPLAY_LINK:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_NETPLAY_ALLOW_SLAVES:
         return MUI_TEXTURE_NETPLAY;
      case MENU_ENUM_LABEL_NETPLAY_CHECK_FRAMES:
         return MUI_TEXTURE_CHECKMARK;
      case MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_RANGE:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_NETPLAY_NAT_TRAVERSAL:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_NETPLAY_SHARE_DIGITAL:
      case MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES:
      case MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_NETWORK_CMD_ENABLE:
      case MENU_ENUM_LABEL_STDIN_CMD_ENABLE:
         return MUI_TEXTURE_LOGGING;
      case MENU_ENUM_LABEL_NETWORK_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_NETWORK:
         return MUI_TEXTURE_NETWORK;
#endif
#ifdef HAVE_CHEEVOS
      case MENU_ENUM_LABEL_CHEEVOS_USERNAME:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_ACCOUNT:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_CHEEVOS_PASSWORD:
         return MUI_TEXTURE_LOCK;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SETTINGS:
         return MUI_TEXTURE_VISIBILITY;
      case MENU_ENUM_LABEL_CHEEVOS_HARDCORE_MODE_ENABLE:
         return MUI_TEXTURE_PRIORITY;
      case MENU_ENUM_LABEL_CHEEVOS_LEADERBOARDS_ENABLE:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_TRACKERS:
         return MUI_TEXTURE_PODIUM;
      case MENU_ENUM_LABEL_CHEEVOS_RICHPRESENCE_ENABLE:
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_ANCHOR:
         return MUI_TEXTURE_ONSCREEN_DISPLAY;
      case MENU_ENUM_LABEL_CHEEVOS_BADGES_ENABLE:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_CHEEVOS_START_ACTIVE:
         return MUI_TEXTURE_RESTART;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_AUTO:
         return MUI_TEXTURE_SCALE;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_H:
         return MUI_TEXTURE_AXIS_X;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_V:
         return MUI_TEXTURE_AXIS_Y;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SUMMARY:
         return MUI_TEXTURE_INFO;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_UNLOCK:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
      case MENU_ENUM_LABEL_CHEEVOS_CHALLENGE_INDICATORS:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_PROGRESS_TRACKER:
         return MUI_TEXTURE_QUALITY;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_START:
         return MUI_TEXTURE_RESUME;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_SUBMIT:
         return MUI_TEXTURE_CHECKMARK;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_CANCEL:
         return MUI_TEXTURE_CLOSE;
      case MENU_ENUM_LABEL_CHEEVOS_VERBOSE_ENABLE:
         return MUI_TEXTURE_LOGGING;
      case MENU_ENUM_LABEL_CHEEVOS_TEST_UNOFFICIAL:
         return MUI_TEXTURE_EXPERIMENTAL;
#ifdef HAVE_AUDIOMIXER
      case MENU_ENUM_LABEL_CHEEVOS_UNLOCK_SOUND_ENABLE:
         return MUI_TEXTURE_SPEAKER;
#endif
#ifdef HAVE_SCREENSHOTS
      case MENU_ENUM_LABEL_CHEEVOS_AUTO_SCREENSHOT:
         return MUI_TEXTURE_TAKE_SCREENSHOT;
#endif
      case MENU_ENUM_LABEL_ACCOUNTS_RETRO_ACHIEVEMENTS:
      case MENU_ENUM_LABEL_CHEEVOS_ENABLE:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_MASTERY:
      case MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACHIEVEMENTS:
         return MUI_TEXTURE_ACHIEVEMENTS;
#endif
      case MENU_ENUM_LABEL_USER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER:
         return MUI_TEXTURE_USER;
      case MENU_ENUM_LABEL_RGUI_BROWSER_DIRECTORY:
         return MUI_TEXTURE_FOLDER;
      case MENU_ENUM_LABEL_CACHE_DIRECTORY:
         return MUI_TEXTURE_ARCHIVE;
      case MENU_ENUM_LABEL_SYSTEM_DIRECTORY:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_SAVEFILE_DIRECTORY:
         return MUI_TEXTURE_SAVE_STATE;
      case MENU_ENUM_LABEL_SAVESTATE_DIRECTORY:
         return MUI_TEXTURE_STATE_SLOT;
      case MENU_ENUM_LABEL_LIBRETRO_DIR_PATH:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_LIBRETRO_INFO_PATH:
         return MUI_TEXTURE_INFO;
      case MENU_ENUM_LABEL_RGUI_CONFIG_DIRECTORY:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_CORE_ASSETS_DIRECTORY:
         return MUI_TEXTURE_CORE_OPTIONS;
      case MENU_ENUM_LABEL_ASSETS_DIRECTORY:
         return MUI_TEXTURE_APPEARANCE;
      case MENU_ENUM_LABEL_THUMBNAILS_DIRECTORY:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPERS_DIRECTORY:
         return MUI_TEXTURE_MONITOR;
#ifdef HAVE_CHEATS
      case MENU_ENUM_LABEL_CHEAT_DATABASE_PATH:
         return MUI_TEXTURE_DATABASE;
      case MENU_ENUM_LABEL_CHEAT_USER_PATH:
         return MUI_TEXTURE_CORE_CHEAT_OPTIONS;
#endif
      case MENU_ENUM_LABEL_CONTENT_DATABASE_DIRECTORY:
         return MUI_TEXTURE_DATABASE;
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_DIR:
         return MUI_TEXTURE_VIDEO;
#endif
#ifdef HAVE_DSP_FILTER
      case MENU_ENUM_LABEL_AUDIO_FILTER_DIR:
         return MUI_TEXTURE_WAVEFORM;
#endif
      case MENU_ENUM_LABEL_VIDEO_SHADER_DIR:
         return MUI_TEXTURE_SHADERS;
      case MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY:
         return MUI_TEXTURE_RECORDING;
      case MENU_ENUM_LABEL_RECORDING_CONFIG_DIRECTORY:
         return MUI_TEXTURE_CONFIGURATIONS;
      case MENU_ENUM_LABEL_OVERLAY_DIRECTORY:
         return MUI_TEXTURE_ONSCREEN_OVERLAY;
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_OSK_OVERLAY_DIRECTORY:
         return MUI_TEXTURE_KEYBOARD;
#endif
#ifdef HAVE_SCREENSHOTS
      case MENU_ENUM_LABEL_SCREENSHOT_DIRECTORY:
         return MUI_TEXTURE_TAKE_SCREENSHOT;
#endif
      case MENU_ENUM_LABEL_JOYPAD_AUTOCONFIG_DIR:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_INPUT_REMAPPING_DIRECTORY:
         return MUI_TEXTURE_SWAP;
      case MENU_ENUM_LABEL_PLAYLIST_DIRECTORY:
         return MUI_TEXTURE_PLAYLIST;
      case MENU_ENUM_LABEL_CONTENT_FAVORITES_DIRECTORY:
         return MUI_TEXTURE_ADD_TO_FAVORITES;
      case MENU_ENUM_LABEL_CONTENT_HISTORY_DIRECTORY:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_CONTENT_IMAGE_HISTORY_DIRECTORY:
         return MUI_TEXTURE_IMAGE;
      case MENU_ENUM_LABEL_CONTENT_MUSIC_HISTORY_DIRECTORY:
         return MUI_TEXTURE_MUSIC;
      case MENU_ENUM_LABEL_CONTENT_VIDEO_HISTORY_DIRECTORY:
         return MUI_TEXTURE_VIDEO;
      case MENU_ENUM_LABEL_RUNTIME_LOG_DIRECTORY:
         return MUI_TEXTURE_LATENCY;
      case MENU_ENUM_LABEL_LOG_DIR:
         return MUI_TEXTURE_LOGGING;
      case MENU_ENUM_LABEL_DIRECTORY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DIRECTORY:
         return MUI_TEXTURE_DIRECTORY;
#ifdef HAVE_MIST
      case MENU_ENUM_LABEL_STEAM_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_STEAM:
         return MUI_TEXTURE_CORES;
#endif
      case MENU_ENUM_LABEL_FRONTEND_LOG_LEVEL:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_LIBRETRO_LOG_LEVEL:
         return MUI_TEXTURE_CORES;
      case MENU_ENUM_LABEL_LOG_TO_FILE:
         return MUI_TEXTURE_FILE;
      case MENU_ENUM_LABEL_LOG_TO_FILE_TIMESTAMP:
         return MUI_TEXTURE_HISTORY;
      case MENU_ENUM_LABEL_PERFCNT_ENABLE:
         return MUI_TEXTURE_QUALITY;
      case MENU_ENUM_LABEL_LOG_VERBOSITY:
      case MENU_ENUM_LABEL_LOGGING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LOGGING:
         return MUI_TEXTURE_LOGGING;
      default:
         /* Screen-specific rows reserve a contiguous ID range per property. */
         if (id < MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS
               || id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT_LAST)
            return MUI_TEXTURE_LAST;
#ifdef HAVE_VIDEO_WINDOWS
         if (id >= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS
               && id < MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_LAST)
            return MUI_TEXTURE_MONITOR;
         if (id >= MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS
               && id < MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS_LAST)
            return MUI_TEXTURE_MONITOR;
#endif
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY_LAST)
            return MUI_TEXTURE_MONITOR;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_LAST)
            return MUI_TEXTURE_MONITOR;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER_LAST)
            return MUI_TEXTURE_SCALING;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER_LAST)
            return MUI_TEXTURE_SCALING;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_SIZE_LAST)
            return MUI_TEXTURE_SCALE;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_FULLSCREEN_LAST)
            return MUI_TEXTURE_SCALE;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_OPACITY_LAST)
            return MUI_TEXTURE_OPACITY;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_SHADER_LAST)
            return MUI_TEXTURE_SHADERS;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_FILTER_LAST)
            return MUI_TEXTURE_IMAGE;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_X_LAST)
            return MUI_TEXTURE_AXIS_X;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_WIDTH_LAST)
            return MUI_TEXTURE_AXIS_X;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_Y_LAST)
            return MUI_TEXTURE_AXIS_Y;
         if (id >= MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT
               && id < MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOW_HEIGHT_LAST)
            return MUI_TEXTURE_AXIS_Y;
         return MUI_TEXTURE_LAST;
   }
}

/* The Drivers list identifies the subsystem, while its dedicated
 * settings page uses the chip to identify the driver selector. */
static unsigned materialui_driver_icon(enum msg_hash_enums id)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_MENU_DRIVER:
         return MUI_TEXTURE_USER_INTERFACE;
      case MENU_ENUM_LABEL_VIDEO_DRIVER:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_AUDIO_DRIVER:
         return MUI_TEXTURE_SPEAKER;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_DRIVER:
         return MUI_TEXTURE_MICROPHONE;
#endif
      case MENU_ENUM_LABEL_INPUT_DRIVER:
         return MUI_TEXTURE_MOUSE;
      case MENU_ENUM_LABEL_JOYPAD_DRIVER:
         return MUI_TEXTURE_CONTROLS;
      case MENU_ENUM_LABEL_RECORD_DRIVER:
         return MUI_TEXTURE_RECORDING;
      case MENU_ENUM_LABEL_MIDI_DRIVER:
         return MUI_TEXTURE_MUSIC;
#ifdef HAVE_BLUETOOTH
      case MENU_ENUM_LABEL_BLUETOOTH_DRIVER:
         return MUI_TEXTURE_BLUETOOTH;
#endif
#if defined(HAVE_NETWORKING) && (defined(HAVE_LAKKA) || defined(HAVE_WIFI))
      case MENU_ENUM_LABEL_WIFI_DRIVER:
         return MUI_TEXTURE_NETWORK;
#endif
      case MENU_ENUM_LABEL_CAMERA_DRIVER:
         return MUI_TEXTURE_CAMERA;
      case MENU_ENUM_LABEL_LOCATION_DRIVER:
         return MUI_TEXTURE_LOCATION;
#if defined(HAVE_RSLC) && defined(HAVE_GLSLANG)
      case MENU_ENUM_LABEL_VIDEO_SHADER_COMPILER:
         return MUI_TEXTURE_SHADERS;
#endif
      default:
         return MUI_TEXTURE_LAST;
   }
}

/* Latency combines settings from several pages. Identify the device
 * instead of repeating the same timer for every audio row. */
static unsigned materialui_latency_icon(enum msg_hash_enums id)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_VIDEO_VSYNC:
         return MUI_TEXTURE_MONITOR;
      case MENU_ENUM_LABEL_VIDEO_HARD_SYNC:
         return MUI_TEXTURE_DRIVERS;
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO:
         return MUI_TEXTURE_MIXER;
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
         return MUI_TEXTURE_SPEAKER;
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
         return MUI_TEXTURE_MICROPHONE;
#endif
#ifdef HAVE_RUNAHEAD
      case MENU_ENUM_LABEL_RUNAHEAD_MODE:
         return MUI_TEXTURE_FAST_FORWARD;
      case MENU_ENUM_LABEL_RUN_AHEAD_FRAMES:
      case MENU_ENUM_LABEL_PREEMPT_FRAMES:
         return MUI_TEXTURE_GAME_SCREENS;
      case MENU_ENUM_LABEL_RUN_AHEAD_HIDE_WARNINGS:
         return MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
      case MENU_ENUM_LABEL_RUN_AHEAD_UNSUPPORTED:
         return MUI_TEXTURE_INFO;
#endif
#ifndef HAVE_LAKKA
      case MENU_ENUM_LABEL_GAMEMODE_ENABLE:
         return MUI_TEXTURE_CONTROLS;
#endif
      default:
         return materialui_category_icon(id);
   }
}

static void materialui_draw_setting_meter(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims, const struct menu_row_view *entry,
      int x, int y, unsigned width, uint32_t color, enum menu_meter_style style,
      int row_top, int row_height)
{
   if (style == MENU_METER_THUMB && width >= 8 && row_height >= 8
         && menu_materialui_slider_index(entry->enum_idx) >= 0)
   {
      unsigned thumb = menu_slider_thumb_width(width);
      unsigned height = MIN((unsigned)row_height / 2, MAX(6u, mui->icon_size / 2));
      unsigned track = MAX(2u, height / (mui->settings_page ? 5 : 4));
      int gap = MAX(1u, track / 2);
      int mark, active, rest;
      int radius;
      float ink[16];
      float *accent = mui->colors.list_icon;
      float alpha = (color & 0xff) / 255.0f;
      float fraction = menu_setting_meter_fraction(entry);
      /* Keep both the handle and its vertical hit area in the owning row. */
      y = MAX(row_top + (int)height / 2,
            MIN(y, row_top + row_height - 1 - (int)height / 2));
      radius = MIN((int)(mui->settings_page ? mui->settings_target : mui->icon_size) / 2,
            MIN(y - row_top, row_top + row_height - 1 - y));
      radius = MIN(radius, MIN(y - (int)disp->header_height,
                  (int)VIDEO_SCALE_H(dims) - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - 1 - y));
      /* Only the anchor owns pointer input while the popup is open. */
      if (mui->popup.rows && entry != &mui->popup.rows[mui->popup.anchor].entry)
         mark = fraction >= 0.0f && fraction <= 1.0f
               ? (int)(fraction * (width - thumb) + 0.5f) : -1;
      else
         mark = menu_slider_track(entry, x, y, width, radius, fraction);
      if (mark >= 0)
      {
         bool own_blend = !disp->blend_on;
         if (own_blend)
            gfx_display_blend_begin(disp->dispctx, userdata);
         /* Keep the shared drag centre while narrowing wide Settings handles. */
         if (mui->settings_page)
         {
            unsigned bar = MIN(thumb, 2 * MAX(1U, height / 14));
            mark += (int)(thumb - bar) / 2;
            thumb = bar;
         }
         active = mark - gap;
         rest = mark + (int)thumb + gap;
         if ((entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
               && mui->changed_setting_color != MENU_CHANGED_SETTING_COLOR_OFF)
         {
            hex32_to_rgba_normalized(color >> 8, ink, alpha);
            accent = ink;
         }
         if (radius > 0 && mui->settings_page && menu_slider_pointer_active()
               && menu_state_get_ptr()->selection_ptr == entry->idx)
         {
            unsigned halo = MIN((unsigned)(2 * radius), height + height / 6);
            float layer[16];
            hex32_to_rgba_normalized(color >> 8, layer, 0.10f * alpha);
            materialui_draw_indicator(mui, disp, userdata, dims,
                  x + mark + (int)thumb / 2 - (int)halo / 2, y - (int)halo / 2,
                  halo, halo, halo / 2, layer);
         }
         if (active > 0)
            materialui_draw_indicator(mui, disp, userdata, dims, x, y - (int)track / 2,
                  active, track, MIN((unsigned)active, track) / 2, accent);
         materialui_draw_indicator(mui, disp, userdata, dims, x + mark, y - (int)height / 2,
               thumb, height, thumb / 2, accent);
         if (rest < (int)width)
         {
            hex32_to_rgba_normalized(color >> 8, ink, alpha * 0.30f);
            materialui_draw_indicator(mui, disp, userdata, dims, x + rest, y - (int)track / 2,
                  width - rest, track, MIN(width - rest, track) / 2, ink);
         }
         if (own_blend)
            gfx_display_blend_end(disp->dispctx, userdata);
         return;
      }
   }
   menu_setting_meter_draw(disp, userdata, dims, entry, x, y, width, color, style);
}

/* Used for standard, non-playlist entries
 * > MUI_LIST_VIEW_DEFAULT */
static void materialui_compute_entries_box_default(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   size_t i;
   const menu_rows_t *stack;
   bool categories, latency, drivers;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   float node_entry_width     = (float)VIDEO_SCALE_W(dims) -
         (float)mui->browser_pane_width - (float)mui->analog_column -
         (float)(mui->landscape_optimization.border_width * 2) -
         (float)VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   float node_x               = (float)mui->landscape_optimization.border_width;
   int usable_width           = node_entry_width -
         (int)(mui->margin * 2) -
         (int)(mui->landscape_optimization.entry_margin * 2);
   float sum                  = 0;
   size_t entries_end         = list ? list->size : 0;

   if (!list)
      return;

   stack = MENU_LIST_GET(menu_list, 0);
   categories = stack && stack->size && stack->list[0].type == MENU_SETTINGS;
   latency = categories && stack->size > 1
         && string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST_STR);
   drivers = categories && stack->size > 1
         && string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_DRIVER_SETTINGS_LIST_STR);
   categories = categories && (stack->size == 1 || latency || drivers
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_SETTINGS_VIEWS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_MENU_VIEWS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_MENU_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_TURBO_FIRE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_SENSOR_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_MIDI_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_MENU_SOUNDS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_AUDIO_OUTPUT_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_AUDIO_SYNCHRONIZATION_SETTINGS_LIST_STR)
#ifdef HAVE_THREADS
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_AUDIO_THREADING_SETTINGS_LIST_STR)
#endif
#ifdef HAVE_MICROPHONE
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_MICROPHONE_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST_STR)
#if HAVE_CLOUDSYNC
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST_STR)
#ifdef HAVE_ONLINE_UPDATER
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_UPDATER_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_FRAME_TIME_COUNTER_SETTINGS_LIST_STR)
#ifdef HAVE_REWIND
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_WINDOWED_MODE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_STEREO_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CRT_SWITCHRES_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST_STR)
#ifdef HAVE_VIDEO_WINDOWS
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_DISPLAY_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_SYNCHRONIZATION_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_THREADING_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST_STR)
#ifdef HAVE_OVERLAY
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_OVERLAY_LIGHTGUN_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_OVERLAY_MOUSE_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_POWER_MANAGEMENT_SETTINGS_LIST_STR)
#ifdef HAVE_NETWORKING
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_USER_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_PRIVACY_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_ACCOUNTS_LIST_STR)
#ifdef HAVE_CHEEVOS
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CHEEVOS_APPEARANCE_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CHEEVOS_VISIBILITY_SETTINGS_LIST_STR)
#endif
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_CONFIGURATION_SETTINGS_LIST_STR)
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_ACCESSIBILITY_SETTINGS_LIST_STR)
#ifdef HAVE_TRANSLATE
            || string_is_equal(stack->list[stack->size - 1].label,
               MENU_ENUM_LABEL_DEFERRED_AI_SERVICE_SETTINGS_LIST_STR)
#endif
            )
         && config_get_ptr()->bools.menu_materialui_icons_enable;

   for (i = 0; i < entries_end; i++)
   {
      uint8_t num_sublabel_lines  = 0;
      materialui_node_t *node     = (materialui_node_t*)list->list[i].userdata;
      bool has_icon               = false;

      if (!node)
         continue;

      if (categories)
      {
         const menu_file_list_cbs_t *item = (const menu_file_list_cbs_t*)list->list[i].actiondata;
         unsigned icon = !item ? MUI_TEXTURE_LAST
               : drivers ? materialui_driver_icon((enum msg_hash_enums)item->enum_idx)
               : latency ? materialui_latency_icon((enum msg_hash_enums)item->enum_idx)
               : materialui_category_icon((enum msg_hash_enums)item->enum_idx);
         if (icon != MUI_TEXTURE_LAST && GFX_SURFACE_HANDLE(mui->textures.list[icon]))
         {
            node->layout.icon_type = MUI_ICON_TYPE_INTERNAL;
            node->layout.icon_texture_index = icon;
         }
      }

      switch (node->layout.icon_type)
      {
         case MUI_ICON_TYPE_INTERNAL:
            has_icon = materialui_reserve_playlist_icon(&node->layout)
                  || GFX_SURFACE_HANDLE(mui->textures.list[node->layout.icon_texture_index]) != 0;
            break;
         case MUI_ICON_TYPE_PLAYLIST:
         case MUI_ICON_TYPE_MENU_EXPLORE:
         case MUI_ICON_TYPE_MENU_CONTENTLESS_CORE:
            has_icon = true;
            break;
         default:
            break;
      }

      if (!has_icon)
         has_icon = materialui_reserve_inline_preview(mui,
               list->list[i].type, list->list[i].path);

      /* Draw with the same column measured from the real filename.
       * The rendered entry may only contain a display label. */
      node->layout.reserve_file_icon = has_icon && (mui->flags & MUI_FLAG_IS_FILE_LIST);

      node->layout.stacked_slider = false;
      node->layout.choice_list = false;
      if (mui->settings_page && !mui->settings_results)
      {
         const menu_file_list_cbs_t *item = (const menu_file_list_cbs_t*)list->list[i].actiondata;
         node->layout.choice_list = item && menu_setting_opens_choice_list(item->setting);
         node->layout.stacked_slider = item && menu_materialui_slider_index((enum msg_hash_enums)item->enum_idx) >= 0
               && (usable_width < (int)mui->font_data.list.glyph_width * 44
                  || usable_width < (int)mui->icon_size * 8);
      }

      num_sublabel_lines = materialui_count_sublabel_lines(
            mui, usable_width, list, i, has_icon, i == menu_st->selection_ptr);

      node->layout.text_height  = mui->font_data.list.line_height +
            (num_sublabel_lines * mui->font_data.hint.line_height);

      node->layout.entry_height = node->layout.text_height +
            mui->dip_base_unit_size / 10;

      node->layout.entry_height += mui->dip_base_unit_size / 13;
      if (mui->settings_page && !mui->settings_results)
      {
         if (node->layout.stacked_slider)
            node->layout.entry_height += mui->settings_target;
         else if (node->layout.entry_height < mui->settings_target)
            node->layout.entry_height = mui->settings_target;
      }
      node->layout.y                  = sum;

      node->layout.entry_width        = node_entry_width;
      node->layout.x                  = node_x;

      sum                     += node->layout.entry_height;
   }

   mui->content_height = sum;

   /* Total height is now known - can initialise scrollbar */
   materialui_scrollbar_init(mui, dims, header_height);
}

/* Used for playlist 'list view' (with and without
 * thumbnails) entries
 * > MUI_LIST_VIEW_PLAYLIST
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE */
static void materialui_compute_entries_box_playlist_list(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   size_t i;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = list ? list->size : 0;
   float node_entry_width     = (float)VIDEO_SCALE_W(dims) -
         (float)(mui->landscape_optimization.border_width * 2) -
         (float)VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   float node_x               = (float)mui->landscape_optimization.border_width;
   int usable_width           = node_entry_width - (int)(mui->margin * 2);
   float sum                  = 0;

   if (!list)
      return;

   /* If thumbnails are *not* enabled, decrease usable
    * width by landscape optimisation entry margin */
   if (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST)
      usable_width -= (int)(mui->landscape_optimization.entry_margin * 2);
   /* If a thumbnail view mode is enabled, must reduce
    * usable width by thumbnail width */
   else
   {
      int thumbnail_margin = (int)mui->margin;

      usable_width          -= mui->thumbnail_width_max + thumbnail_margin;

      /* Account for second thumbnail, if enabled */
      if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
         usable_width       -= mui->thumbnail_width_max + thumbnail_margin;
   }

   for (i = 0; i < entries_end; i++)
   {
      uint8_t num_sublabel_lines  = 0;
      materialui_node_t *node     = (materialui_node_t*)list->list[i].userdata;

      if (!node)
         continue;

      num_sublabel_lines = materialui_count_sublabel_lines(
            mui, usable_width, list, i, false, i == menu_st->selection_ptr);

      node->layout.text_height  = mui->font_data.list.line_height +
            (num_sublabel_lines * mui->font_data.hint.line_height);

      node->layout.entry_height = node->layout.text_height +
            mui->dip_base_unit_size / 10;

      /* If thumbnails are enabled, must ensure
       * that line_height is greater than maximum
       * thumbnail height */
      if (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST)
         node->layout.entry_height = (node->layout.entry_height < mui->thumbnail_height_max) ?
               mui->thumbnail_height_max : node->layout.entry_height;

      node->layout.entry_height      += mui->dip_base_unit_size / 10;
      node->layout.y                  = sum;

      node->layout.entry_width        = node_entry_width;
      node->layout.x                  = node_x;

      sum                     += node->layout.entry_height;
   }

   mui->content_height = sum;

   /* Total height is now known - can initialise scrollbar */
   materialui_scrollbar_init(mui, dims, header_height);
}

/* Used for playlist 'dual icon' entries
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON */
static void materialui_compute_entries_box_playlist_dual_icon(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   size_t i;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = list ? list->size : 0;
   float node_entry_width     = (float)VIDEO_SCALE_W(dims) -
         (float)(mui->landscape_optimization.border_width * 2) -
         (float)VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   float node_x               = (float)mui->landscape_optimization.border_width;
   /* Entry height is constant:
    * > One line of list text */
   float node_text_height     = (float)mui->font_data.list.line_height;
   /* > List text + thumbnail height + padding */
   float node_entry_height    = node_text_height +
         (float)mui->thumbnail_height_max +
         ((float)mui->dip_base_unit_size / 5.0f);
   float sum                  = 0;

   if (!list)
      return;

   for (i = 0; i < entries_end; i++)
   {
      materialui_node_t *node = (materialui_node_t*)list->list[i].userdata;

      if (!node)
         continue;

      node->layout.text_height  = node_text_height;
      node->layout.entry_width  = node_entry_width;
      node->layout.entry_height = node_entry_height;
      node->layout.x            = node_x;
      node->layout.y            = sum;
      sum               += node_entry_height;
   }

   mui->content_height = sum;

   /* Total height is now known - can initialise scrollbar */
   materialui_scrollbar_init(mui, dims, header_height);
}

/* Used for playlist 'desktop'-layout entries
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP */
static void materialui_compute_entries_box_playlist_desktop(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   size_t i;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = list ? list->size : 0;
   /* Entry width is available screen width minus
    * thumbnail sidebar
    * > Note: If landscape optimisations are enabled,
    *   need to allow space for a second divider at
    *   the left hand edge of the sidebar */
   float node_entry_width  = (float)VIDEO_SCALE_W(dims) -
         (float)(mui->landscape_optimization.border_width * 2) -
         (float)VIDEO_SCALE_W(mui->nav_bar_layout_dims) -
         (float)mui->thumbnail_width_max -
         (float)(mui->margin * 2) -
         (float)(mui->entry_divider_width *
               (mui->landscape_optimization.enabled ?
                     2 : 1));
   /* Entry x position is the right hand edge of
    * the thumbnail sidebar */
   float node_x            = (float)mui->landscape_optimization.border_width +
         (float)mui->thumbnail_width_max + (float)(mui->margin * 2) +
         (float)(mui->entry_divider_width *
               (mui->landscape_optimization.enabled ?
                     2 : 1));
   /* Entry height:
    * > One line of list text */
   float node_text_height  = (float)mui->font_data.list.line_height;
   /* > List text + padding
    *   Note: Since this is intended for the desktop,
    *   use less padding than normal to increase list
    *   density (each entry will still be large enough
    *   to select with a finger via touchscreen, but
    *   this is optimised for gamepad/keyboard) */
   float node_entry_height = node_text_height +
         ((float)mui->dip_base_unit_size / 7.0f);
   float sum               = 0;

   if (!list)
      return;

   for (i = 0; i < entries_end; i++)
   {
      materialui_node_t *node = (materialui_node_t*)list->list[i].userdata;

      if (!node)
         continue;

      node->layout.text_height  = node_text_height;
      node->layout.entry_width  = node_entry_width;
      node->layout.entry_height = node_entry_height;
      node->layout.x            = node_x;
      node->layout.y            = sum;
      sum               += node_entry_height;
   }

   mui->content_height = sum;

   /* Total height is now known - can initialise scrollbar */
   materialui_scrollbar_init(mui, dims, header_height);
}

/* Used for savestate layout entries
 * > MUI_LIST_VIEW_SAVESTATE */
static void materialui_compute_entries_box_savestate_list(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height)
{
   size_t i;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = list ? list->size : 0;
   /* Entry width is available screen width minus
    * thumbnail sidebar
    * > Note: If landscape optimisations are enabled,
    *   need to allow space for a second divider at
    *   the left hand edge of the sidebar */
   float node_entry_width     = (float)VIDEO_SCALE_W(dims) -
         (float)(mui->landscape_optimization.border_width * 2) -
         (float)VIDEO_SCALE_W(mui->nav_bar_layout_dims) -
         ((mui->flags & MUI_FLAG_IS_PORTRAIT) ? 0 : (float)(mui->thumbnail_width_max) + (float)(mui->margin * 2)) -
         (float)(mui->entry_divider_width * (mui->landscape_optimization.enabled ? 2 : 1));
   float node_x               = (float)mui->landscape_optimization.border_width +
         (float)(mui->entry_divider_width * (mui->landscape_optimization.enabled ? 2 : 1));
   int usable_width           = node_entry_width -
         (int)(mui->margin * 2) -
         (int)(mui->landscape_optimization.entry_margin * 2);
   float sum                  = 0;

   if (!list)
      return;

   for (i = 0; i < entries_end; i++)
   {
      materialui_node_t *node    = (materialui_node_t*)list->list[i].userdata;
      uint8_t num_sublabel_lines = 0;

      if (!node)
         continue;

      num_sublabel_lines  = materialui_count_sublabel_lines(
            mui, usable_width, list, i, true, i == menu_st->selection_ptr);

      node->layout.text_height   = mui->font_data.list.line_height +
            (num_sublabel_lines * mui->font_data.hint.line_height);
      node->layout.entry_height  = node->layout.text_height + mui->dip_base_unit_size / 10;

      node->layout.entry_height += mui->dip_base_unit_size / 10;
      node->layout.entry_width   = node_entry_width;

      node->layout.x             = node_x;
      node->layout.y             = sum;
      sum                += node->layout.entry_height;
   }

   mui->content_height = sum;

   /* Total height is now known - can initialise scrollbar */
   materialui_scrollbar_init(mui, dims, header_height);
}

static void (*materialui_compute_entries_box)(
      materialui_handle_t* mui,
      unsigned dims, unsigned header_height) = materialui_compute_entries_box_default;

/* ==============================
 * materialui_compute_entries_box() END
 * ============================== */

/* Each layout records the running height before adding the current row.
 * During a rebuild the old positions may no longer match the list. */
static float materialui_get_entry_top(const menu_rows_t *list, size_t index,
      bool layout_valid)
{
   size_t i;
   float top = 0.0f;

   if (!list)
      return 0.0f;

   if (layout_valid && index < list->size)
   {
      const materialui_node_t *node = (const materialui_node_t*)list->list[index].userdata;
      if (node)
         return node->layout.y;
   }

   if (index > list->size)
      index = list->size;

   for (i = 0; i < index; i++)
   {
      const materialui_node_t *node = (const materialui_node_t*)list->list[i].userdata;
      if (node)
         top += node->layout.entry_height;
   }

   return top;
}

/* Compute the scroll value depending on the highlighted entry */
static float materialui_get_scroll(materialui_handle_t *mui,
      gfx_display_t *p_disp, bool layout_valid)
{
   unsigned height;
   materialui_node_t *node    = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = MENU_LIST_GET_SELECTION(menu_list, 0);
   size_t selection           = menu_st->selection_ptr;
   unsigned header_height     = p_disp->header_height;
   float view_centre          = 0.0f;
   float selection_centre     = 0.0f;

   if (!mui || !list || !list->size)
      return 0;
   /* scroll to the last entry, as a selection past the end would be */
   if (selection >= list->size)
      selection = list->size - 1;

   /* Read cached size from mui rather than locking video_st via
    * video_driver_get_output_dims: mui->last_{width,height} is updated
    * every frame in materialui_render. */
   height = VIDEO_SCALE_H(mui->last_dims);

   /* Get the vertical midpoint of the actual
    * list view - i.e. account for header +
    * navigation bar */
   view_centre = materialui_list_view_height(mui, height, header_height) / 2.0f;

   selection_centre = materialui_get_entry_top(list, selection, layout_valid);
   node = (materialui_node_t*)list->list[selection].userdata;
   if (node)
      selection_centre += node->layout.entry_height / 2.0f;

   /* If selected entry is near the beginning of the list
    * (such that it fits within the first half of the
    * list view when the list is rendered from the start),
    * scroll position can be reset to zero */
   if (selection_centre < view_centre)
      return 0.0f;

   /* ...Otherwise, set the scroll position such that the
    * centre of the selected item is at the centre of the
    * list view */
   return selection_centre - view_centre;
}

static INLINE float materialui_get_scroll_y_max(
      materialui_handle_t *mui, unsigned height,
      unsigned header_height)
{
   float scroll_y_max = mui->content_height
         - materialui_list_view_height(mui, height, header_height);

   return (scroll_y_max > 0.0f) ? scroll_y_max : 0.0f;
}

static INLINE float materialui_get_overscroll_max(
      materialui_handle_t *mui, unsigned height,
      unsigned header_height)
{
   return materialui_list_view_height(mui, height, header_height)
         * MUI_OVERSCROLL_MAX_FRACTION;
}

static INLINE float materialui_apply_overscroll(
      float scroll_y, float scroll_y_max, float overscroll_max)
{
   if (scroll_y < 0.0f)
   {
      scroll_y *= MUI_OVERSCROLL_RESISTANCE;

      if (scroll_y < -overscroll_max)
         scroll_y = -overscroll_max;
   }
   else if (scroll_y > scroll_y_max)
   {
      scroll_y = scroll_y_max +
            ((scroll_y - scroll_y_max) * MUI_OVERSCROLL_RESISTANCE);

      if (scroll_y > scroll_y_max + overscroll_max)
         scroll_y = scroll_y_max + overscroll_max;
   }

   return scroll_y;
}

static INLINE float materialui_clamp_scroll(
      float scroll_y, float scroll_y_max)
{
   if (scroll_y < 0.0f)
      return 0.0f;

   if (scroll_y > scroll_y_max)
      return scroll_y_max;

   return scroll_y;
}

static INLINE float materialui_abs_float(float value)
{
   return (value < 0.0f) ? -value : value;
}

static void materialui_update_overscroll_spring(
      materialui_handle_t *mui, float target, float delta_time)
{
   float delta_time_sec;
   float displacement;
   float acceleration;

   if (delta_time <= 0.0f)
      return;

   delta_time_sec = delta_time / 1000.0f;

   /* Prevent a long frame from injecting excessive energy. */
   if (delta_time_sec > 0.033333f)
      delta_time_sec = 0.033333f;

   displacement              = mui->scroll_y - target;
   acceleration              = (-MUI_OVERSCROLL_SPRING_STIFFNESS * displacement) -
         (MUI_OVERSCROLL_SPRING_DAMPING * mui->overscroll_velocity);
   mui->overscroll_velocity += acceleration * delta_time_sec;
   mui->scroll_y            += mui->overscroll_velocity * delta_time_sec;

   if (   (materialui_abs_float(mui->scroll_y - target) < MUI_OVERSCROLL_STOP_DISTANCE)
       && (materialui_abs_float(mui->overscroll_velocity) < MUI_OVERSCROLL_STOP_VELOCITY))
   {
      mui->scroll_y             = target;
      mui->overscroll_velocity  = 0.0f;
      mui->flags               &= ~MUI_FLAG_OVERSCROLL_ACTIVE;
   }
}

/* Returns true if specified entry is currently
 * displayed on screen */
static INLINE bool materialui_entry_onscreen(
      materialui_handle_t *mui, size_t idx)
{
   return   (idx >= mui->first_onscreen_entry)
         && (idx <= mui->last_onscreen_entry);
}

/* If currently selected entry is off screen,
 * moves selection to specified on screen target
 * > Does nothing if currently selected item is
 *   already on screen
 * > Does nothing if we are already scrolling
 *   towards currently selected item
 * > Returns index of selected item */
static size_t materialui_auto_select_onscreen_entry(
      materialui_handle_t *mui,
      enum materialui_onscreen_entry_position_type target_entry)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;

   /* Navigation in the viewer follows its file, not the covered list. */
   if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
      return selection;
   /* Check whether selected item is already on screen */
   if (materialui_entry_onscreen(mui, selection))
      return selection;

   /* If selected item is off screen but we are
    * currently scrolling towards it (via an animation),
    * no action is required */
   if (   (mui->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
       && mui->scroll_type == MUI_SCROLL_SELECTION
       && (mui->scroll_animation_selection == selection))
      return selection;

   /* Update selection index */
   switch (target_entry)
   {
      case MUI_ONSCREEN_ENTRY_FIRST:
         selection = mui->first_onscreen_entry;
         break;
      case MUI_ONSCREEN_ENTRY_LAST:
         selection = mui->last_onscreen_entry;
         break;
      case MUI_ONSCREEN_ENTRY_CENTRE:
      default:
         selection = mui->first_onscreen_entry +
               (mui->last_onscreen_entry - mui->first_onscreen_entry) / 2;
         break;
   }

   /* Apply new selection */
   menu_st->selection_ptr = selection;

   return selection;
}

static bool materialui_end_scrollbar_drag(materialui_handle_t *mui)
{
   if (!(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))
      return false;

   mui->flags &= ~MUI_FLAG_SCROLLBAR_DRAGGED;
   gfx_thumbnail_set_stream_delay(mui->thumbnail_stream_delay);
   return true;
}

static bool materialui_setting_pressed(const materialui_handle_t *mui, size_t index)
{
   return mui->settings_page && mui->touch_feedback_selection == index
         && menu_state_get_ptr()->input_state.ptr == index
         && (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         && !(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
         && !(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED);
}

static void materialui_clear_touch_feedback(materialui_handle_t *mui)
{
   mui->touch_feedback_selection = UINT_MAX;
   mui->touch_feedback_node = 0;
   mui->touch_feedback_alpha = 0.0f;
}

static void materialui_cancel_pointer_press(materialui_handle_t *mui)
{
   /* Remember a cancelled press until release or the next pointer-down. */
   if (mui->pointer_press_active)
      mui->pointer_press_cancelled = true;
   mui->ignore_launch_press = false;
   mui->pointer_outside_list = false;
   materialui_clear_touch_feedback(mui);
   materialui_end_scrollbar_drag(mui);
   mui->flags &= ~MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION;
}

/* Kills any existing scroll animation and
 * resets scroll acceleration */
static INLINE void materialui_kill_scroll_animation(
      materialui_handle_t *mui, struct menu_state *menu_st)
{
   uintptr_t scroll_tag            = (uintptr_t)&mui->scroll_y;
   menu_input_t    *menu_input     = &menu_st->input_state;

   gfx_animation_kill_by_tag(&scroll_tag);
   menu_input->pointer.y_accel     = 0.0f;

   mui->flags                     &= ~MUI_FLAG_SCROLL_ANIMATION_ACTIVE;
   mui->flags                     &= ~MUI_FLAG_OVERSCROLL_ACTIVE;
   mui->scroll_animation_selection = 0;
   mui->overscroll_velocity        = 0.0f;
   mui->overscroll_target          = 0.0f;
}

/* Leave navigation to the selected row running when pointer input stops. */
static INLINE void materialui_stop_pointer_scroll(
      materialui_handle_t *mui, struct menu_state *menu_st)
{
   if ((mui->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
         && mui->scroll_type == MUI_SCROLL_WHEEL)
      materialui_kill_scroll_animation(mui, menu_st);
   if (mui->flags & MUI_FLAG_OVERSCROLL_ACTIVE)
   {
      mui->scroll_y = mui->overscroll_target;
      mui->overscroll_velocity = 0.0f;
      mui->flags &= ~MUI_FLAG_OVERSCROLL_ACTIVE;
   }
}

static void materialui_animate_scroll(materialui_handle_t *mui,
      float scroll_pos, float duration, enum materialui_scroll_type type);

static void materialui_restore_scroll_anchor(materialui_handle_t *mui,
      float position, unsigned height, unsigned header_height)
{
   float previous = mui->scroll_y;
   mui->scroll_y = position;

   /* Dragging is measured from pointer down. Shift that origin too,
    * or the next pointer update undoes the restored row position. */
   if ((menu_state_get_ptr()->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         && !mui->pointer_outside_list && !mui->ignore_launch_press
         && !(mui->flags & (MUI_FLAG_SCROLLBAR_DRAGGED
                          | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)))
      mui->pointer_start_scroll_y += position - previous;

   /* A wheel tween still uses the old row geometry. Carry its remaining
    * distance forward, but leave an unchanged animation running. */
   if ((mui->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
         && mui->scroll_type == MUI_SCROLL_WHEEL)
   {
      float limit = materialui_get_scroll_y_max(mui, height, header_height);
      float target = materialui_clamp_scroll(
            mui->scroll_target + (position - previous), limit);
      if (position != previous || target != mui->scroll_target)
         materialui_animate_scroll(mui, target, MUI_ANIM_DURATION_SCROLL,
               MUI_SCROLL_WHEEL);
   }
}

/* ==============================
 * materialui_render_process_entry() START
 * ============================== */

/* Handles any auxiliary entry-specific processing
 * required during the per-frame 'materialui_render()'
 * task. This typically involves the loading/unloading
 * of playlist thumbnails.
 * > Should be called within a loop over all entries
 *   in the current menu list
 * > If return value is false, loop should break
 *   (i.e. indicates that last entry to be processed
 *   has been found) */

/* Used for non-playlist menus, and playlists
 * without thumbnails (i.e. any list without
 * thumbnails)
 * > MUI_LIST_VIEW_DEFAULT
 * > MUI_LIST_VIEW_PLAYLIST
 * Returns false when the last on-screen entry
 * is detected */
static bool materialui_render_process_entry_default(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   /* 'Normal' menu lists require no entry-specific
    * processing */
   return !last_entry_found;
}

/* Only the first visible row needs to collect retired media players.
 * The scan may start earlier to release rows that scrolled off screen. */
static void materialui_animate_row(gfx_thumbnail_t *primary,
      gfx_thumbnail_t *secondary, bool first, retro_time_t now)
{
   if (first)
      gfx_thumbnail_animate_group(primary, secondary, NULL, now);
   else
   {
      gfx_thumbnail_advance(primary, now);
      if (secondary)
         gfx_thumbnail_advance(secondary, now);
   }
}

/* Used for 'list view' playlists *with*
 * thumbnails
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE
 * Always returns true */
static bool materialui_render_process_entry_playlist_thumb_list(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   bool on_screen          = first_entry_found && !last_entry_found;

   if (!materialui_prepare_stream(node, on_screen))
      return true;

   /* Advance animated thumbnails for on-screen entries (no-op for
    * still images) */
   if (on_screen)
   {
      materialui_animate_row(&node->thumbnails->primary,
            (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
               ? &node->thumbnails->secondary : NULL,
            entry_idx == mui->first_onscreen_entry, menu_st->current_time_us);
   }

   /* Load thumbnails for all on-screen entries
    * and free thumbnails for all off-screen entries */
   if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
      gfx_thumbnail_process_streams(
            menu_st->thumbnail_path_data,
            p_anim,
            mui->playlist, playlist_idx,
            &node->thumbnails->primary,
            &node->thumbnails->secondary,
            on_screen,
            thumbnail_upscale_threshold,
            network_on_demand_thumbnails);
   else
      gfx_thumbnail_process_stream(
            menu_st->thumbnail_path_data,
            p_anim,
            GFX_THUMBNAIL_RIGHT,
            mui->playlist, playlist_idx,
            &node->thumbnails->primary,
            on_screen,
            thumbnail_upscale_threshold,
            network_on_demand_thumbnails);

   /* Process the entire requested range. */
   return true;
}

/* Used for 'dual icon' playlists
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON
 * Always returns true */
static bool materialui_render_process_entry_playlist_dual_icon(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   bool on_screen          = first_entry_found && !last_entry_found;

   if (!materialui_prepare_stream(node, on_screen))
      return true;

   /* Advance animated thumbnails for on-screen entries (no-op for
    * still images) */
   if (on_screen)
   {
      materialui_animate_row(&node->thumbnails->primary,
            &node->thumbnails->secondary,
            entry_idx == mui->first_onscreen_entry, menu_st->current_time_us);
   }

   /* Load thumbnails for all on-screen entries
    * and free thumbnails for all off-screen entries
    * > Note that secondary thumbnail is force
    *   enabled in dual icon mode */
   gfx_thumbnail_process_streams(
         menu_st->thumbnail_path_data,
         p_anim,
         mui->playlist, playlist_idx,
         &node->thumbnails->primary,
         &node->thumbnails->secondary,
         on_screen,
         thumbnail_upscale_threshold,
         network_on_demand_thumbnails);

   /* Process the entire requested range. */
   return true;
}

/* Playlist values already include their labels. Only build a translated
 * fallback when needed, directly in the cached status text. */
static void materialui_append_metadata(char *dst, size_t size, size_t *len,
      const char *value, enum msg_hash_enums label)
{
   strlcpy_append(dst, size, len, MUI_TICKER_SPACER);
   if (!value || !*value)
   {
      strlcpy_append(dst, size, len, msg_hash_to_str(label));
      strlcpy_append(dst, size, len, " ");
      value = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED);
   }
   strlcpy_append(dst, size, len, value);
}

/* Used for 'desktop'-layout playlists
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP
 * Always returns true */
static bool materialui_render_process_entry_playlist_desktop(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   bool is_selected = entry_idx == selection;
   /* Preload adjacent rows for fullscreen navigation and retain the
    * previous sidebar artwork until the selected row is ready. Only
    * the selection owns the metadata timer and sidebar index. */
   bool is_on_screen = is_selected
         || (selection > 0 && entry_idx == selection - 1)
         || (entry_idx > 0 && entry_idx - 1 == selection)
         || entry_idx == mui->desktop_thumbnail_last_selection;

   if (!materialui_prepare_stream(node, is_on_screen))
      return true;

   /* Advance animated thumbnails for on-screen entries (no-op for
    * still images) */
   if (is_on_screen)
   {
      gfx_thumbnail_animate_group(&node->thumbnails->primary,
            &node->thumbnails->secondary, NULL, menu_driver_get_current_time());
   }

   /* Load thumbnails for selected (and last
    * selected) entry and free thumbnails for
    * all other entries
    * > Note that secondary thumbnail is force
    *   enabled */
   gfx_thumbnail_process_streams(
         menu_st->thumbnail_path_data,
         p_anim,
         mui->playlist, playlist_idx,
         &node->thumbnails->primary,
         &node->thumbnails->secondary,
         is_on_screen,
         thumbnail_upscale_threshold,
         network_on_demand_thumbnails);

   /* If this is *not* the currently selected
    * entry, then our work is done */
   if (!is_selected)
      return true;

   /* If thumbnails have been requested for the
    * selected entry, then it has valid content
    * to display in the sidebar -> cache this as
    * the 'last selected' entry */
   if (     (node->thumbnails->primary.status   != GFX_THUMBNAIL_STATUS_UNKNOWN)
         && (node->thumbnails->secondary.status != GFX_THUMBNAIL_STATUS_UNKNOWN))
      mui->desktop_thumbnail_last_selection = selection;

   /* Fetch metadata for selected entry */
   if (mui->flags & MUI_FLAG_STATUSBAR_ENABLED)
   {
      uintptr_t alpha_tag = (uintptr_t)&mui->status_bar.alpha;

      /* Reset metadata if current selection
       * has changed */
      if (selection != mui->status_bar.last_selected)
      {
         gfx_animation_kill_by_tag(&alpha_tag);

         mui->flags                   &= ~MUI_FLAG_STATUSBAR_CACHED;
         mui->status_bar.last_selected = selection;
         mui->status_bar.delay_timer   = 0.0f;
         mui->status_bar.alpha         = 0.0f;
         mui->status_bar.str[0]        = '\0';
      }

      /* Check whether metadata needs to be cached */
      if (!(mui->flags & MUI_FLAG_STATUSBAR_CACHED))
      {
         gfx_animation_t *p_anim        = anim_get_ptr();
         /* Check if delay timer has elapsed */
         mui->status_bar.delay_timer   += p_anim->delta_time;

         if (mui->status_bar.delay_timer > mui->thumbnail_stream_delay)
         {
            size_t _len;
            settings_t *settings               = config_get_ptr();
            bool content_runtime_log           = settings->bools.content_runtime_log;
            bool content_runtime_log_aggregate = settings->bools.content_runtime_log_aggregate;
            float fade_duration                = gfx_thumb_get_ptr()->fade_duration;
            const struct playlist_entry *entry = NULL;
            const char *core_name              = NULL;
            const char *runtime_str            = NULL;
            const char *last_played_str        = NULL;

            /* Read playlist entry */
            playlist_get_index(mui->playlist, playlist_idx, &entry);

            /* Sanity check */
            if (!entry)
            {
               /* If this happens, then everything is
                * broken - just ensure that metadata
                * string is NUL and set cached status
                * to 'true' to avoid reading this
                * broken playlist again... */
               mui->status_bar.str[0]  = '\0';
               mui->flags             |= MUI_FLAG_STATUSBAR_CACHED;
               return true;
            }

            /* Get core name */
            if (   (!entry->core_name || !*entry->core_name)
                || string_is_equal(entry->core_name, FILE_PATH_DETECT))
               core_name = msg_hash_to_str(MSG_AUTODETECT);
            else
               core_name = entry->core_name;

            /* Get runtime info, if available */
            if (content_runtime_log || content_runtime_log_aggregate)
            {
               if (PLAYLIST_RUNTIME_STATUS(entry) == PLAYLIST_RUNTIME_UNKNOWN)
                  runtime_update_playlist(mui->playlist, playlist_idx);

               runtime_str = entry->runtime_str;
               last_played_str = entry->last_played_str;
            }

            /* Keep the write position bounded even if a field is truncated. */
            _len = 0;
            strlcpy_append(mui->status_bar.str, sizeof(mui->status_bar.str),
                  &_len, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_CORE));
            strlcpy_append(mui->status_bar.str, sizeof(mui->status_bar.str),
                  &_len, " ");
            strlcpy_append(mui->status_bar.str, sizeof(mui->status_bar.str),
                  &_len, core_name);
            materialui_append_metadata(mui->status_bar.str, sizeof(mui->status_bar.str),
                  &_len, runtime_str, MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME);
            materialui_append_metadata(mui->status_bar.str, sizeof(mui->status_bar.str),
                  &_len, last_played_str, MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED);

            /* All metadata is cached */
            mui->flags |= MUI_FLAG_STATUSBAR_CACHED;

            /* Trigger fade in animation */
            if (fade_duration > 0.0f)
            {
               gfx_animation_ctx_entry_t animation_entry;

               mui->status_bar.alpha = 0.0f;

               animation_entry.easing_enum      = EASING_OUT_QUAD;
               animation_entry.tag              = alpha_tag;
               animation_entry.duration         = fade_duration;
               animation_entry.target_value     = 1.0f;
               animation_entry.subject          = &mui->status_bar.alpha;
               animation_entry.cb               = NULL;
               animation_entry.userdata         = NULL;

               gfx_animation_push(&animation_entry);
            }
            else
               mui->status_bar.alpha = 1.0f;
         }
      }
   }

   /* Always return true - every entry must
    * be processed */
   return true;
}

/* Used for savestate-layout lists
 * > MUI_LIST_VIEW_SAVESTATE
 * Always returns true */
static bool materialui_render_process_entry_savestate_list(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails)
{
   return true;
}

static bool (*materialui_render_process_entry)(
      materialui_handle_t* mui,
      struct menu_state *menu_st, materialui_node_t *node,
      size_t entry_idx, size_t selection,
      size_t playlist_idx,
      bool first_entry_found, bool last_entry_found,
      unsigned thumbnail_upscale_threshold,
      bool network_on_demand_thumbnails) = materialui_render_process_entry_default;

/* ==============================
 * materialui_render_process_entry() END
 * ============================== */

static void materialui_update_list_view(materialui_handle_t *mui,
      struct menu_state *menu_st, settings_t *settings);

static void materialui_layout(
      materialui_handle_t *mui,
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      settings_t *settings,
      bool video_is_threaded);

static void materialui_hide_fullscreen_thumbnails(materialui_handle_t *mui, bool animate);

static void materialui_show_fullscreen_thumbnails(materialui_handle_t *data,
      struct menu_state *menu_st, size_t selection);

static void materialui_media_settings_show(void *user)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   materialui_handle_t *mui = (materialui_handle_t*)user;
   /* A refreshed directory may have inserted rows before the file. */
   if ((mui->flags & MUI_FLAG_IS_FILE_LIST) && *materialui_browser_name(mui))
   {
      menu_rows_t *list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
      size_t i = menu_st->selection_ptr;
      if (list && (i >= list->size
            || !string_is_equal(list->list[i].path, materialui_browser_name(mui))))
         for (i = 0; i < list->size; i++)
            if (string_is_equal(list->list[i].path, materialui_browser_name(mui)))
               break;
      if (!list || i == list->size || list->list[i].type == FILE_TYPE_DIRECTORY)
      {
         /* The original file disappeared. Leave the browser at its
          * current selection without playing the replacement row. */
         menu_media_controls_cancel(&mui->media);
         gfx_thumbnail_reset(mui->browser_thumbnail);
         mui->flags |= MUI_FLAG_NEED_COMPUTE;
         return;
      }
      if (i != menu_st->selection_ptr)
      {
         menu_st->selection_ptr = i;
         if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(mui, false);
      }
   }
   materialui_show_fullscreen_thumbnails(mui, menu_st, menu_st->selection_ptr);
   mui->flags |= MUI_FLAG_NEED_COMPUTE;
}

static void materialui_media_settings_hide(void *user)
{
   materialui_handle_t *mui = (materialui_handle_t*)user;
   materialui_hide_fullscreen_thumbnails(mui, false);
   mui->flags |= MUI_FLAG_NEED_COMPUTE;
}

static void materialui_request_browser_media(materialui_handle_t *mui, bool music_view, bool viewing)
{
   mui->browser_preview_due = 0;
   mui->browser_suspended = false;
#ifdef HAVE_AUDIOMIXER
   if (music_view)
      gfx_thumbnail_request_music_file(mui->browser_path, mui->browser_thumbnail);
   else
#endif
      gfx_thumbnail_request_file_ex(mui->browser_path, mui->browser_thumbnail,
            config_get_ptr()->uints.gfx_thumbnail_upscale_threshold, viewing);
}

/* The selected path can change before the next layout pass. Only
 * reuse archive information for the exact directory we resolved. */
static enum materialui_directory_kind materialui_directory_kind_for_path(
      const char *path)
{
   if (path && *path)
   {
      if (path_is_compressed_file(path))
         return MUI_DIRECTORY_ARCHIVE_ROOT;
      if (path_contains_compressed_file(path))
         return MUI_DIRECTORY_ARCHIVE_MEMBER;
   }
   return MUI_DIRECTORY_NORMAL;
}

static bool materialui_browser_directory_matches(const materialui_handle_t *mui,
      const char *directory)
{
   size_t len = mui->browser_directory_len;
   return len && directory && !strncmp(mui->browser_path, directory, len)
         && !directory[len];
}

/* History excludes archive members and supplies a complete path.
 * Borrow its directory prefix including the trailing separator. */
static size_t materialui_history_directory(const char *path,
      const char **directory, const char **name)
{
   *name = path_basename_nocompression(path);
   if (*name == path)
   {
      *directory = "." PATH_DEFAULT_SLASH();
      return 2;
   }
   *directory = path;
   return *name - path;
}

static void materialui_release_previous_picture(materialui_handle_t *mui)
{
   if (mui->previous_picture)
   {
      gfx_thumbnail_reset(mui->previous_picture);
      mui->previous_picture = NULL;
   }
}

/* Only the file browser owns the thumbnail queue here. History shares
 * it with playlist rows, whose pending requests must remain valid. */
static void materialui_reset_browser_selection(materialui_handle_t *mui)
{
   if ((mui->flags & MUI_FLAG_IS_FILE_LIST)
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_PENDING)
      gfx_thumbnail_cancel_pending_requests();
   gfx_thumbnail_reset(mui->browser_thumbnail);
}

static void materialui_browser_update(materialui_handle_t *mui,
      struct menu_state *menu_st, bool opening)
{
   menu_rows_t *list = menu_st->entries.list
      ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   menu_rows_t *stack = menu_st->entries.list
      ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
   const char *directory = NULL, *name = NULL;
   size_t history_prefix = 0;
   gfx_media_playback_state_t state;
   bool viewing = opening || (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS);
   bool music_view = false;
   bool same_directory = false;
   bool same_name = false;
   enum image_type_enum type = IMAGE_TYPE_NONE;
   enum materialui_directory_kind kind = MUI_DIRECTORY_NORMAL;
   bool music_placeholder = false;
   mui->browser_preview = false;
   if (mui->browser_thumbnail->http_movie && !viewing
         && !menu_media_controls_settings_active(&mui->media))
   {
      if (mui->browser_thumbnails_enabled
            && menu_driver_http_movie_selected(mui->browser_thumbnail))
      {
         mui->browser_preview = true;
         gfx_thumbnail_animate(mui->browser_thumbnail, menu_driver_get_current_time());
         return;
      }
      gfx_thumbnail_reset(mui->browser_thumbnail);
   }
   if (mui->clipboard_image_open)
   {
      gfx_thumbnail_animate(mui->browser_thumbnail, menu_driver_get_current_time());
      return;
   }
   /* A missing browser file will never publish a playback target.
    * Release the selection so navigation can load another file. */
   if (mui->media.settings_returning && *mui->browser_path
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING)
      mui->media.settings_returning = false;
   if (menu_media_controls_settings_active(&mui->media))
   {
      /* A context reset may have discarded the viewer texture. Reload
       * its saved path without consulting the settings menu selection. */
      if (mui->media.settings_returning && viewing && *mui->browser_path
            && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN)
         materialui_request_browser_media(mui, menu_media_music_supported(mui->browser_path), true);
      gfx_thumbnail_animate(mui->browser_thumbnail, menu_driver_get_current_time());
      return;
   }
   if ((mui->flags & MUI_FLAG_IS_FILE_LIST) && list && stack && stack->size
         && menu_st->selection_ptr < list->size)
   {
      const struct menu_row *item = &list->list[menu_st->selection_ptr];
      bool music;
      /* Reuse positive format checks only. The player can be
       * disabled while the same track remains selected. */
      same_name = string_is_equal(item->path, materialui_browser_name(mui));
      if (item->type != FILE_TYPE_DIRECTORY)
         type = same_name ? mui->browser_name_type : image_texture_get_type(item->path);
      music = item->type != FILE_TYPE_DIRECTORY && type == IMAGE_TYPE_NONE
            && (same_name && mui->browser_name_music
                  ? config_get_ptr()->bools.multimedia_builtin_mediaplayer_enable
                  : menu_media_music_supported(item->path));
      if (item->type == FILE_TYPE_IMAGE || item->type == FILE_TYPE_IMAGEVIEWER
            || image_type_is_movie(type) || music)
      {
         const char *parent = stack->list[stack->size - 1].path;
         same_directory = materialui_browser_directory_matches(mui, parent);
         kind = same_directory ? mui->browser_directory_kind
               : materialui_directory_kind_for_path(parent);
         if (kind == MUI_DIRECTORY_NORMAL
               || (type != IMAGE_TYPE_NONE && !image_type_is_movie(type)))
         {
            directory = parent;
            name = item->path;
            /* An audio-only movie keeps its movie extension after the
             * viewer has handed it to the music player. */
            music_view = viewing && (music || (same_name && same_directory
                  && type == IMAGE_TYPE_MP4 && mui->browser_thumbnail->music_player));
            /* A mixed folder may already have a pane. Its music icon
             * can open a track even when no artwork reader exists. */
            music_placeholder = music && (same_name && mui->browser_name_music
                  ? mui->browser_name_music_placeholder : !task_image_art_path(name));
            mui->browser_name_music = music;
            mui->browser_name_music_placeholder = music_placeholder;
            mui->browser_preview = (type != IMAGE_TYPE_NONE
                  || (music && (!music_placeholder || mui->browser_pane_width)))
               && mui->list_view_type == MUI_LIST_VIEW_DEFAULT
               && !(mui->flags & (MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS
                     | MUI_FLAG_SHOW_SCREENSAVER))
               && menu_st->selection_ptr >= mui->first_onscreen_entry
               && menu_st->selection_ptr <= mui->last_onscreen_entry
               && mui->browser_thumbnails_enabled;
         }
      }
   }
   /* An image history entry is viewed while the viewer is open */
   else if ((mui->flags & MUI_FLAG_IS_PLAYLIST)
         && viewing
         && (name = menu_media_selected_history_image(menu_st)))
   {
      mui->browser_name_music = false;
      /* History supplies the full path on every frame. Reuse its
       * components only while the selected path still matches. */
      if (!mui->browser_thumbnail->music_player
            && string_is_equal(name, mui->browser_path))
      {
         directory = mui->browser_path;
         name = materialui_browser_name(mui);
         same_directory = same_name = true;
         type = mui->browser_name_type;
         kind = mui->browser_directory_kind;
      }
      else
      {
         history_prefix = materialui_history_directory(name, &directory, &name);
         same_directory = history_prefix == mui->browser_directory_len
               && !memcmp(mui->browser_path, directory, history_prefix);
         same_name = string_is_equal(name, materialui_browser_name(mui));
         type = same_name ? mui->browser_name_type : image_texture_get_type(name);
      }
   }
   if (!directory || !*directory || !name || !*name
         || history_prefix >= sizeof(mui->browser_path))
   {
      if (mui->pointer_press_in_preview)
         mui->pointer_press_cancelled = true;
      if (*mui->browser_path)
      {
         materialui_reset_browser_selection(mui);
         materialui_hide_fullscreen_thumbnails(mui, false);
      }
      mui->browser_path[0] = '\0';
      mui->browser_directory_len = 0;
      mui->browser_name_offset = 0;
      return;
   }
   /* A preview that disappears and returns under a held pointer
    * must require a new tap, even if the filename is unchanged. */
   if (mui->pointer_press_in_preview && !mui->browser_preview)
      mui->pointer_press_cancelled = true;
   if (!same_directory || !same_name
         || music_view != (mui->browser_thumbnail->music_player != NULL))
   {
      /* A redraw can replace the file between press and release. */
      if (mui->pointer_press_in_preview)
         mui->pointer_press_cancelled = true;
      /* The fading viewer shares the browser texture. Stop drawing
       * it before the next selection takes over that texture. */
      if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
            && mui->fullscreen_thumbnail_alpha > 0.0f)
         materialui_hide_fullscreen_thumbnails(mui, false);
      /* Keep one picture while paging. Only the current slot advances,
       * so an outgoing animation supplies its last displayed frame. */
      if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
            || type == IMAGE_TYPE_NONE || image_type_is_movie(type))
         materialui_release_previous_picture(mui);
      else if (mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE
            && mui->browser_thumbnail->texture && !mui->browser_thumbnail->music_player
            && !mui->browser_thumbnail->dvd_player
            && mui->browser_name_type != IMAGE_TYPE_NONE
            && !image_type_is_movie(mui->browser_name_type))
      {
         materialui_release_previous_picture(mui);
         mui->previous_picture = mui->browser_thumbnail;
         mui->browser_thumbnail = mui->previous_picture == &mui->browser_slots[0]
               ? &mui->browser_slots[1] : &mui->browser_slots[0];
      }
      materialui_reset_browser_selection(mui);
      mui->browser_suspended = false;
      mui->browser_preview_due = 0;
      /* Changing playback mode alone does not change the path. */
      if (!same_directory || !same_name)
      {
         size_t remaining;
         if (!same_directory)
         {
            mui->browser_directory_kind = kind;
            if (history_prefix)
            {
               memcpy(mui->browser_path, directory, history_prefix);
               mui->browser_directory_len = history_prefix;
               mui->browser_name_offset = history_prefix;
            }
            else
            {
               mui->browser_directory_len = strlen(directory);
               mui->browser_name_offset = kind == MUI_DIRECTORY_ARCHIVE_ROOT
                     ? fill_pathname_join_delim(mui->browser_path, directory,
                           NULL, '#', sizeof(mui->browser_path))
                     : fill_pathname_join_special(mui->browser_path, directory,
                           "", sizeof(mui->browser_path));
            }
         }
         remaining = sizeof(mui->browser_path) - mui->browser_name_offset;
         if (strlcpy(mui->browser_path + mui->browser_name_offset,
                  name, remaining) >= remaining)
         {
            /* Never request a preview for a truncated filename. */
            mui->browser_path[0] = 0;
            mui->browser_directory_len = 0;
            mui->browser_name_offset = 0;
            mui->browser_preview = false;
            materialui_hide_fullscreen_thumbnails(mui, false);
            return;
         }
         mui->browser_name_type = type;
      }
   }

   if (opening && image_type_is_movie(type))
      menu_tiles_take_preview(mui->browser_thumbnail, mui->browser_path);

   /* The selected picture may have been repaired since a failed preview. */
   if (opening && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING
         && (type == IMAGE_TYPE_MP4 || menu_media_selected_is_image(menu_st)))
      gfx_thumbnail_reset(mui->browser_thumbnail);

   /* Resolve the path even when previews are disabled, but avoid
    * opening a decoder or queuing an image until it can be shown. */
   if (mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN)
   {
      /* Skip files passed during rapid navigation. Explicit opens
       * and already loaded previews never wait for the stream delay. */
      if (!viewing)
      {
         retro_time_t now = menu_driver_get_current_time();
         retro_time_t delay = (retro_time_t)(mui->thumbnail_stream_delay * 1000.0f);
         if (!mui->browser_preview || music_placeholder)
         {
            mui->browser_preview_due = 0;
            return;
         }
         /* The preceding frame may have belonged to another file. */
         if (!mui->browser_preview_due || mui->browser_preview_due > now + delay)
            mui->browser_preview_due = now + delay;
         if (now < mui->browser_preview_due)
            return;
      }
      materialui_request_browser_media(mui, music_view, viewing);
   }
   if (mui->previous_picture &&
         (mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING ||
          (mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE &&
           mui->browser_thumbnail->texture)))
      materialui_release_previous_picture(mui);
   if (mui->browser_preview || (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
   {
      if (mui->browser_suspended)
      {
         gfx_thumbnail_set_paused(mui->browser_thumbnail, mui->browser_resume_paused,
               menu_driver_get_current_time());
         mui->browser_suspended = false;
      }
      gfx_thumbnail_animate(mui->browser_thumbnail, menu_driver_get_current_time());
   }
   else if (!mui->browser_suspended && gfx_thumbnail_get_playback_state(
            mui->browser_thumbnail, menu_driver_get_current_time(), &state))
   {
      mui->browser_resume_paused = state.paused;
      gfx_thumbnail_set_paused(mui->browser_thumbnail, true, menu_driver_get_current_time());
      mui->browser_suspended = true;
   }
}

static bool materialui_get_selected_thumbnails(
      materialui_handle_t *mui, size_t selection,
      gfx_thumbnail_t **primary_thumbnail,
      gfx_thumbnail_t **secondary_thumbnail);

static bool materialui_mouse_hover(const materialui_handle_t *mui)
{
   return mui->pointer.type == MENU_POINTER_MOUSE && !mui->pointer_blocked
         && !mui->suppress_viewer_return_hover
         && !mui->transition_alpha_lock && !mui->pointer_press_active
         && !(mui->pointer.flags & (MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED))
         && !(mui->flags & (MUI_FLAG_SCROLLBAR_DRAGGED | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS));
}

/* The menu driver dispatches stationary taps and holds at the
 * press origin. Keep their feedback on that same target even if
 * the pointer crosses a divider below the drag threshold. */
static uint32_t materialui_pointer_target(const materialui_handle_t *mui)
{
   /* Dialog buttons and the cursor still need the real coordinates. */
   if (mui->pointer_blocked)
      return VIDEO_POS_PACK(-1, -1);
   if (   (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
       && !(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      return mui->pointer_start_pos;
   return mui->pointer.pos;
}

/* Playlist rows have ordered top and bottom edges. Use their stored
 * coordinates to match the render loop's pixel rounding even after
 * many fractional row heights have accumulated. */
static size_t materialui_playlist_row_bound(const menu_rows_t *list,
      float origin, int edge, bool use_bottom)
{
   size_t lo = 0;
   size_t hi = list->size;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      const materialui_node_t *node =
            (const materialui_node_t*)list->list[mid].userdata;
      int y;
      if (!node)
         return (size_t)-1;
      y = (int)(origin + node->layout.y);
      if (use_bottom ? y + (int)node->layout.entry_height <= edge : y < edge)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

/* Called on each frame. We use this callback to:
 * - Determine current scroll position
 * - Determine index of first/last on-screen entries
 * - Handle dynamic pointer input
 * - Handle streaming thumbnails */
static MUI_NOINLINE void materialui_popup_cancel(materialui_handle_t *mui,
      menu_rows_t *list, size_t selection)
{
   struct menu_row_view choice;
   char choice_path[NAME_MAX_LENGTH];
   char action_label[MENU_LABEL_MAX_LENGTH];
   MENU_ENTRY_INITIALIZE(choice);
   choice.path_buffer = choice_path;
   choice.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&choice, 0, selection, list, false);
   menu_entry_keep_label(&choice, action_label);
   generic_menu_entry_action(mui, &choice, selection, MENU_ACTION_CANCEL);
}

static void materialui_popup_close(materialui_handle_t *mui)
{
   free(mui->popup.rows);
   memset(&mui->popup, 0, sizeof(mui->popup));
}

/* Only the captured anchor can lend its slider to the choice list. */
bool materialui_popup_slider_matches(void *data, enum msg_hash_enums id,
      const menu_rows_t *choices)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;
   unsigned type;
   if (!mui || !mui->popup.rows || !choices || !choices->size
         || mui->popup.rows[mui->popup.anchor].entry.enum_idx != id
         || !choices->list[0].label || (unsigned)atoi(choices->list[0].label) != (unsigned)id)
      return false;
   type = choices->list[0].type;
   return type == MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM
         || type == MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM
         || type == MENU_SETTING_DROPDOWN_SETTING_INT_ITEM;
}

void materialui_popup_slider_changed(struct menu_state *menu_st, rarch_setting_t *setting)
{
   materialui_handle_t *mui = (materialui_handle_t*)menu_st->userdata;
   menu_rows_t *list;
   size_t i;
   int index;
   float value;
   struct menu_row_view *entry;
   if (!mui || !mui->popup.rows || !menu_st->entries.list)
      return;
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!materialui_popup_slider_matches(mui, (enum msg_hash_enums)setting->enum_idx, list)
         || !setting->short_description || !*setting->short_description)
      return;
   if (setting->actions->read)
      setting->actions->read(setting);
   if (setting->type == ST_UINT)
   {
      unsigned current = setting_uint_get(setting);
      for (i = 0; i < list->size; i++)
         if (list->list[i].entry_idx == current)
            break;
   }
   else
   {
      value = setting->type == ST_FLOAT ? *setting->value.target.fraction : (float)setting_int_get(setting);
      index = (int)floorf((value - ((setting->flags & SD_FLAG_ENFORCE_MINRANGE)
               ? setting->aux.range.min : 0.0f)) / setting->data.number.step + 0.5f);
      if (index < 0)
         return;
      i = (size_t)index;
   }
   if (i >= list->size || !list->list[i].path)
      return;
   entry = &mui->popup.rows[mui->popup.anchor].entry;
   strlcpy(entry->value_buffer, list->list[i].path, NAME_MAX_LENGTH);
   mui->popup.slider_choice = i + 1;
   menu_st->selection_ptr = i;
   if (i < mui->popup.first || i >= mui->popup.first + mui->popup.slots)
      mui->popup.first = MIN(i, list->size - mui->popup.slots);
}

static void materialui_popup_scroll(materialui_popup_t *popup,
      struct menu_state *menu_st, int first, size_t count)
{
   if (count < popup->slots || !popup->slots)
      return;
   popup->first = (size_t)MAX(0, MIN(first, (int)(count - popup->slots)));
   menu_st->selection_ptr = MAX(popup->first, MIN(menu_st->selection_ptr,
            popup->first + popup->slots - 1));
}

static int materialui_popup_hit(const materialui_popup_t *popup, int x, int y)
{
   if (x < popup->x || x >= popup->x + popup->width || y < popup->y
         || y >= popup->y + (int)(popup->row_height * popup->slots))
      return -1;
   return (int)popup->first + (y - popup->y) / (int)popup->row_height;
}

static float materialui_display_scale(gfx_display_t *disp,
      settings_t *settings, unsigned dims)
{
   float scale = gfx_display_get_dpi_scale(disp, settings, dims, false, false);
#if defined(HAVE_COCOATOUCH) && !TARGET_OS_TV
   /* Fit 23 label ems across the short edge before applying the user's scale. */
   unsigned edge = MIN(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   float limit = edge * (9.0f / (23.0f * MUI_DIP_BASE_UNIT_SIZE))
         * settings->floats.menu_scale_factor;
   if (limit > 0.0f && scale > limit)
      scale = limit;
#endif
   return scale;
}

static void materialui_render(void *data,
      unsigned dims, bool is_idle)
{
   unsigned dims_w = VIDEO_SCALE_W(dims);
   unsigned dims_h = VIDEO_SCALE_H(dims);
   size_t i, scan_begin = 0, scan_end;
   size_t scan_selection, scan_sidebar, gap_begin = (size_t)-1, gap_end = 0;
   bool stream_rows, desktop_rows;
   float scroll_y_max;
   float overscroll_max;
   bool list_drag_active;
   bool defer_browser_update;
   uint32_t pointer_target;
   /* c.f. https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323
    * On some platforms (e.g. 32-bit x86 without SSE),
    * gcc can produce inconsistent floating point results
    * depending upon optimisation level. This can break
    * floating point variable comparisons. A workaround is
    * to declare the affected variable as 'volatile', which
    * disables optimisations and removes excess precision
    * (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=323#c87) */
   volatile float scale_factor;
   settings_t *settings       = config_get_ptr();
   materialui_handle_t *mui   = (materialui_handle_t*)data;
   gfx_display_t *p_disp      = disp_get_ptr();
   gfx_animation_t *p_anim    = anim_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_input_t *menu_input   = &menu_st->input_state;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = list ? list->size : 0;
   size_t selection           = menu_st->selection_ptr;
   unsigned header_height     = p_disp->header_height;
   bool first_entry_found     = false;
   bool last_entry_found      = false;
   unsigned landscape_layout_optimization
                              = settings->uints.menu_materialui_landscape_layout_optimization;
   bool show_nav_bar          = settings->bools.menu_materialui_show_nav_bar;
   bool auto_rotate_nav_bar   = settings->bools.menu_materialui_auto_rotate_nav_bar;
   unsigned thumbnail_upscale_threshold =
      settings->uints.gfx_thumbnail_upscale_threshold;
   bool network_on_demand_thumbnails    =
      settings->bools.network_on_demand_thumbnails;
   bool show_sublabels        = settings->bools.menu_show_sublabels;
   bool current_sel_only      = settings->bools.menu_show_sublabels_current_selection_only;
   bool keyboard_over_tiles   = menu_input_dialog_get_display_kb() && menu_tiles_grid_active();

   if (!mui || !list)
      return;

   if (mui->popup.rows)
   {
      materialui_popup_t *popup = &mui->popup;
      if (dims != popup->dims && selection < entries_end)
      {
         materialui_popup_cancel(mui, list, selection);
         return;
      }
      if (entries_end >= popup->slots && popup->slots)
      {
         uint32_t previous = mui->pointer.pos;
         menu_input_get_pointer_state(&mui->pointer);
         if (mui->pointer.type == MENU_POINTER_MOUSE && previous != mui->pointer.pos
               && !(mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
         {
            int hit = materialui_popup_hit(popup, VIDEO_POS_X(mui->pointer.pos),
                  VIDEO_POS_Y(mui->pointer.pos));
            if (hit >= 0)
               menu_st->selection_ptr = (size_t)hit;
         }
         if (popup->pressed_row && (mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         {
            int first = (int)popup->press_first + (popup->press_y
                  - VIDEO_POS_Y(mui->pointer.pos)) / (int)popup->row_height;
            materialui_popup_scroll(popup, menu_st, first, entries_end);
         }
         return;
      }
      materialui_popup_close(mui);
   }

   menu_tiles_list_header(mui->icon_size, mui->sys_bar_height,
         (int)VIDEO_SCALE_W(dims) - (int)VIDEO_SCALE_W(materialui_visible_nav_dims(mui))
         - 2*(int)mui->icon_size, mui->title_bar_height,
         VIDEO_PX(mui->dip_base_unit_size / 36), mui->margin);
   if (menu_tiles_update(&mui->media, dims, (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS),
            (mui->flags & MUI_FLAG_SHOW_SCREENSAVER),
            mui->browser_thumbnail, NULL))
      return;
   mui->mouse_hover_row = 0;
   menu_media_controls_settings_iterate(&mui->media);
   /* The viewer may fail to reopen or be dismissed before its media
    * loads. Stop waiting so browser previews can follow selection again. */
   if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      mui->media.settings_returning = false;

   /* Check whether screen dimensions, menu scale
    * factor or layout optimisation settings have changed */
   scale_factor = materialui_display_scale(p_disp, settings, dims);

   if (   (scale_factor != mui->last_scale_factor)
       || (dims != mui->last_dims)
       || ((enum materialui_landscape_layout_optimization_type)
            landscape_layout_optimization !=
                  mui->last_landscape_layout_optimization)
       || (show_nav_bar != ((mui->flags & MUI_FLAG_LAST_SHOW_NAVBAR) > 0))
       || (auto_rotate_nav_bar != ((mui->flags &
                MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR) > 0)))
   {
      /* A browser row or preview can move under a held press.
       * Scrollbar drags preserve their grab point across layout changes. */
      if (mui->pointer_press_active
            && ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
               || ((mui->flags & MUI_FLAG_IS_FILE_LIST)
                  && !(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))))
         materialui_cancel_pointer_press(mui);

      mui->dip_base_unit_size                 = scale_factor * MUI_DIP_BASE_UNIT_SIZE;
      mui->last_scale_factor                  = scale_factor;
      mui->last_dims                          = dims;
      mui->last_landscape_layout_optimization =
            (enum materialui_landscape_layout_optimization_type)
                  landscape_layout_optimization;
      if (show_nav_bar)
         mui->flags |=  MUI_FLAG_LAST_SHOW_NAVBAR;
      else
         mui->flags &= ~MUI_FLAG_LAST_SHOW_NAVBAR;
      if (auto_rotate_nav_bar)
         mui->flags |=  MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR;
      else
         mui->flags &= ~MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR;

      /* Screen dimensions/layout are going to change
       * > Once this happens, menu will scroll to the
       *   currently selected entry
       * > If selected entry is off screen, this will
       *   throw the user to an unexpected location
       * > To avoid this, we auto select the 'middle'
       *   on screen entry before readjusting the layout.
       * Opening Search exposes a list whose onscreen range predates
       * Tiles. Keep the tile selection for the search history. */
      if (!keyboard_over_tiles && !mui->restore_reset_scroll)
         materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);

      /* Note: We don't need a full context reset here
       * > Just rescale layout, and reset frame time counter */
      materialui_layout(mui, menu_st, p_disp,
            settings, video_driver_is_threaded());
      video_driver_monitor_reset();
   }

   if ((mui->flags & MUI_FLAG_IS_FILE_LIST)
         && mui->browser_thumbnails_enabled !=
            (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
             || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT)))
   {
      /* Toggling thumbnails can reflow rows without a window resize.
       * Keep fixed controls and scrollbar grabs independent of rows. */
      if (mui->pointer_press_active && !mui->pointer_outside_list
            && !(mui->flags & (MUI_FLAG_SCROLLBAR_DRAGGED
                             | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)))
         materialui_cancel_pointer_press(mui);
      materialui_update_list_view(mui, menu_st, settings);
   }

   {
      unsigned column = 0;
      unsigned pad_height = 0;
      if (menu_pad_column() || menu_setting_has_input_preview(menu_st->stick_preview.id))
      {
         int available = (int)VIDEO_SCALE_W(dims) - (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims)
               - 2 * (int)mui->landscape_optimization.border_width;
         if (menu_pad_column() && dims_h > dims_w && p_disp->dispctx
               && p_disp->dispctx->scissor_begin && p_disp->dispctx->scissor_end)
            pad_height = materialui_body_height(mui, dims_h, header_height) / 3;
         else if (available > 0)
            column = menu_pad_column() ? available / 3 : available / 5;
      }
      if (column != mui->analog_column || pad_height != mui->pad_height)
      {
         mui->pad_height = pad_height;
         mui->analog_column = column;
         mui->flags |= MUI_FLAG_NEED_COMPUTE;
      }
   }

   if (mui->flags & MUI_FLAG_NEED_COMPUTE)
   {
      bool   preserve      = mui->preserve_scroll_on_compute;
      bool   compute       = mui->font_data.list.font && mui->font_data.hint.font;
      size_t anchor_idx    = 0;
      float  anchor_offset = 0.0f;

      /* Remember where the view actually is, in terms of which entry sits
       * at the top and by how much it is clipped. Entry heights may change
       * across the recompute below (a newly downloaded thumbnail can flip
       * the secondary-thumbnail state, which feeds into entry_height), so
       * the raw pixel offset alone would drift. */
      if (preserve)
      {
         anchor_idx    = mui->first_onscreen_entry;
         anchor_offset = mui->scroll_y
               - materialui_get_entry_top(list, anchor_idx, false);
      }

      if (compute)
         materialui_compute_entries_box(mui, materialui_settings_list_dims(mui, dims),
               header_height);

      if (mui->restore_reset_scroll)
      {
         float limit = materialui_get_scroll_y_max(mui, dims_h, header_height);
         mui->scroll_y = materialui_clamp_scroll(mui->reset_scroll_y, limit);
         mui->restore_reset_scroll = false;
         mui->preserve_scroll_on_compute = false;
      }
      else if (preserve)
      {
         /* Nothing was added, removed or reordered - only geometry
          * changed - so restore the same view rather than jumping. */
         materialui_restore_scroll_anchor(mui,
               materialui_get_entry_top(list, anchor_idx, compute) + anchor_offset,
               dims_h, header_height);
         mui->preserve_scroll_on_compute = false;
      }
      else
      {
         /* After calling populate_entries(), we need to call
          * materialui_get_scroll() so the last selected item
          * is correctly displayed on screen.
          * But we can't do this until materialui_compute_entries_box()
          * has been called, so we delay it until here, when
          * MUI_FLAG_NEED_COMPUTE is acted upon. */

         /* Kill any existing scroll animation
          * and reset scroll acceleration */
         materialui_kill_scroll_animation(mui, menu_st);

         /* Get new scroll position */
         mui->scroll_y = materialui_get_scroll(mui, p_disp, compute);
      }

      mui->thumbnail_scan_size = 0;
      mui->flags       &= ~MUI_FLAG_NEED_COMPUTE;
   }

   /* Need to update this each frame, otherwise touchscreen
    * input breaks when changing orientation */
   p_disp->framebuf_dims   = dims;

   /* Read pointer state */
   {
      uint32_t previous_pos = mui->pointer.pos;
      menu_input_get_pointer_state(&mui->pointer);
      if (menu_grid_captures_pointer())
         mui->suppress_viewer_return_hover = true;
      else if (mui->pointer.pos != previous_pos || mui->pointer.type != MENU_POINTER_MOUSE
            || (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
         mui->suppress_viewer_return_hover = false;
   }
   /* Match menu_driver's release routing. Drop list inertia but
    * leave the live gesture available to the dialog. */
   mui->pointer_blocked = menu_grid_captures_pointer()
         || (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY)
         || (menu_st->driver_data
             && BIT64_GET(menu_st->driver_data->state, MENU_STATE_RENDER_MESSAGEBOX)
             && *MENU_STATE_TEXT(menu_st->driver_data));
   if (mui->pointer_blocked)
   {
      materialui_stop_pointer_scroll(mui, menu_st);
      /* Dialogs intercept both press and release. Keep cancellation
       * across dismissal only while the pointer is still held. */
      mui->pointer_press_active = (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED) != 0;
      materialui_cancel_pointer_press(mui);
   }
   else if (mui->pointer.type == MENU_POINTER_DISABLED)
      materialui_cancel_pointer_press(mui);
   /* Keep cancelled gestures out of both scrolling and pressed-state
    * feedback. Leave live input intact for release dispatch. */
   if (mui->pointer_press_active && mui->pointer_press_cancelled
         && (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
      mui->pointer_blocked = true;
   if (mui->pointer_blocked)
   {
      mui->pointer.flags &= ~(MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED);
      mui->pointer.y_accel = 0.0f;
      menu_input->pointer.y_accel = 0.0f;
   }
   pointer_target = materialui_pointer_target(mui);
   /* The browser preview needs this frame's visible rows and touch
    * selection. Fullscreen controls still need their media up front. */
   defer_browser_update = (mui->flags & MUI_FLAG_IS_FILE_LIST)
         && !(mui->flags & (MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS
               | MUI_FLAG_SHOW_SCREENSAVER));
   if (!defer_browser_update)
      materialui_browser_update(mui, menu_st, false);
   {
      gfx_thumbnail_t *primary = NULL, *secondary = NULL;
      menu_input_pointer_t controls_pointer = mui->pointer;
      /* The keyboard takes pointer input without closing the viewer.
       * Keep its playback target and continuous playback queue alive. */
      bool shown = (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && !(mui->flags & MUI_FLAG_SHOW_SCREENSAVER);
      if (shown)
         materialui_get_selected_thumbnails(mui, menu_st->selection_ptr,
               &primary, &secondary);
      mui->media.settings_user = mui;
      mui->media.settings_hide = materialui_media_settings_hide;
      mui->media.settings_show = materialui_media_settings_show;
      mui->media.picture_path  = mui->browser_path;
      mui->media.dock_media_controls = true;
      mui->media.edit_header_height = mui->sys_bar_height + mui->icon_size;
      mui->media.statusbar_width = VIDEO_SCALE_W(materialui_visible_nav_dims(mui));
      mui->media.statusbar_height = VIDEO_SCALE_H(materialui_visible_nav_dims(mui));
      if (mui->pointer_blocked)
      {
         /* Cancel before feeding the masked pointer to the transport.
          * Otherwise it sees a lost release and rejects the next tap
          * until another idle frame arrives. */
         if (mui->media.controls.held)
            gfx_media_controls_cancel_pointer(&mui->media.controls);
         controls_pointer.pos = pointer_target;
      }
      /* Back owns this gesture. Keep the transport idle even when
       * the first frame after pointer down is over the timeline. */
      else if (shown && mui->pointer_press_active && mui->viewer_back_pressed)
      {
         controls_pointer.pos = mui->pointer_start_pos;
         controls_pointer.flags &= ~(MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED);
      }
      /* Tap releases use the press origin, including timeline seeks.
       * A captured image pan uses the live pointer on every frame,
       * including movement below the menu's swipe threshold. */
      else if (shown && mui->pointer_press_active && !mui->media.controls.pan_capture)
      {
         if (!(controls_pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
            controls_pointer.pos = pointer_target;
         else if (mui->media.controls.dragging)
            controls_pointer.pos = VIDEO_POS_PACK(VIDEO_POS_X(controls_pointer.pos),
                  mui->media.controls.layout.timeline.y);
         else
            controls_pointer.pos = VIDEO_POS_PACK(-1, -1);
      }
      menu_media_controls_thumbnail(&mui->media, primary, secondary, shown,
            dims_w, dims_h,
            &controls_pointer, menu_driver_get_current_time());
   }

   /* If menu screensaver is active, update
    * screensaver and return */
   if (mui->flags & MUI_FLAG_SHOW_SCREENSAVER)
   {
      menu_screensaver_iterate(
            mui->screensaver,
            p_disp, anim_get_ptr(),
            (enum menu_screensaver_effect)settings->uints.menu_screensaver_animation,
            settings->floats.menu_screensaver_animation_speed,
            mui->colors.screensaver_tint,
            dims);
      return;
   }

   /* Need to adjust/range-check scroll position first,
    * otherwise cannot determine correct entry index for
    * MENU_ENTRIES_CTL_SET_START */
   scroll_y_max    = materialui_get_scroll_y_max(mui, dims_h, header_height);
   overscroll_max  = materialui_get_overscroll_max(mui, dims_h, header_height);
   /* A drag belongs to the region where the press began. */
   if (mui->pointer_outside_list && (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
      mui->pointer.y_accel = 0.0f;

   list_drag_active =
            (mui->pointer.type != MENU_POINTER_DISABLED)
         && !mui->transition_alpha_lock && !mui->ignore_launch_press
         && !mui->pointer_outside_list
         && (!(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))
         && (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
         && (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         && (mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED);

   if (mui->pointer.type != MENU_POINTER_DISABLED
         && !mui->transition_alpha_lock && !mui->ignore_launch_press)
   {
      /* If user is dragging the scrollbar, scroll
       * location is determined by current pointer
       * y position */
      if (mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
      {
         float view_height = materialui_list_view_height(mui, dims_h, header_height);
         float travel = view_height - 2 * mui->scrollbar.width - mui->scrollbar.height;
         int delta = VIDEO_POS_Y(mui->pointer.pos) - VIDEO_POS_Y(mui->pointer_start_pos);

         /* Preserve the grab point, even when pressed near either end. */
         if ((mui->flags & MUI_FLAG_SCROLLBAR_ACTIVE) && travel > 0.0f)
            mui->scroll_y = mui->pointer_start_scroll_y +
                  delta * ((mui->content_height - view_height) / travel);
      }
      /* If fullscreen thumbnail view is enabled,
       * scrolling is disabled - otherwise, follow active
       * touch drags directly and use acceleration for
       * post-release inertial scrolling */
      else if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      {
         if (list_drag_active)
         {
            /* Scrolling cancels the press. Do not fade the pressed
             * highlight over moving entries or resume it on release. */
            mui->touch_feedback_alpha = 0.0f;
            mui->flags &= ~MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION;
            mui->flags              &= ~MUI_FLAG_OVERSCROLL_ACTIVE;
            mui->overscroll_velocity = 0.0f;
            mui->scroll_y = materialui_apply_overscroll(
                  mui->pointer_start_scroll_y -
                  (float)(VIDEO_POS_Y(mui->pointer.pos)
                     - VIDEO_POS_Y(mui->pointer_start_pos)),
                  scroll_y_max, overscroll_max);
         }
         else
            mui->scroll_y -= mui->pointer.y_accel;
      }
   }

   if (   !list_drag_active
      && (mui->flags & MUI_FLAG_OVERSCROLL_ACTIVE))
      materialui_update_overscroll_spring(
            mui, materialui_clamp_scroll(mui->overscroll_target, scroll_y_max),
            p_anim->delta_time);

   if (   !list_drag_active
       && (!(mui->flags & MUI_FLAG_OVERSCROLL_ACTIVE)))
      mui->scroll_y = materialui_clamp_scroll(mui->scroll_y, scroll_y_max);

   scan_selection = selection;
   /* Remember the sidebar at the start of each pass. If the selection
    * takes over mid-pass, the next scan can retire the old row alone. */
   scan_sidebar   = mui->thumbnail_scan_sidebar;
   mui->thumbnail_scan_sidebar = mui->desktop_thumbnail_last_selection;
   desktop_rows = materialui_render_process_entry == materialui_render_process_entry_playlist_desktop;
   stream_rows = (desktop_rows && selection < entries_end)
         || materialui_render_process_entry == materialui_render_process_entry_playlist_thumb_list
         || materialui_render_process_entry == materialui_render_process_entry_playlist_dual_icon;
   scan_end = entries_end;
   if (stream_rows && mui->thumbnail_scan_size == entries_end
         && (desktop_rows ? mui->thumbnail_scan_selection < entries_end
                          : mui->thumbnail_scan_selection == (size_t)-1)
         && mui->first_onscreen_entry <= mui->last_onscreen_entry
         && mui->last_onscreen_entry < entries_end)
   {
      /* List and dual-icon layouts must also visit the old viewport
       * to release thumbnails. Desktop only needs its preload range. */
      size_t extra_begin = mui->first_onscreen_entry;
      size_t extra_end   = mui->last_onscreen_entry + 1;
      scan_begin = extra_begin;
      scan_end   = extra_end;
      if (desktop_rows)
      {
         extra_begin = selection ? selection - 1 : 0;
         extra_end   = selection + 1 < entries_end ? selection + 2 : entries_end;
      }

      if (mui->thumbnail_scan_scroll != mui->scroll_y)
      {
         float origin = (float)header_height - mui->scroll_y;
         int bottom = (int)dims_h - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims)
               - (int)mui->status_bar.height;
         scan_begin = materialui_playlist_row_bound(list, origin, (int)header_height, true);
         scan_end   = materialui_playlist_row_bound(list, origin, bottom, false);
         if (scan_begin >= scan_end || scan_end > entries_end)
         {
            scan_begin = 0;
            scan_end   = entries_end;
         }
      }

      /* Visit overlapping rows once and skip any gap. */
      if (extra_end < scan_begin)
      {
         gap_begin = extra_end;
         gap_end   = scan_begin;
      }
      else if (scan_end < extra_begin)
      {
         gap_begin = scan_end;
         gap_end   = extra_begin;
      }
      scan_begin = MIN(scan_begin, extra_begin);
      scan_end   = MAX(scan_end, extra_end);

      if (desktop_rows)
      {
         size_t previous[4];
         size_t count = 0;
         size_t old = mui->thumbnail_scan_selection;

         /* Only the last sidebar and the old preload window can
          * still own thumbnails outside the new scan. */
         if (scan_sidebar < entries_end)
            previous[count++] = scan_sidebar;
         if (old != selection)
         {
            size_t row = old ? old - 1 : 0;
            for (; row < entries_end && row <= old + 1; row++)
               if (row != scan_sidebar)
                  previous[count++] = row;
         }

         for (i = 0; i < count; i++)
         {
            size_t row = previous[i];
            materialui_node_t *node;
            if (row >= scan_begin && row < scan_end
                  && !(row >= gap_begin && row < gap_end))
               continue;
            node = (materialui_node_t*)list->list[row].userdata;
            if (node)
               materialui_render_process_entry_playlist_desktop(mui, menu_st,
                     node, row, selection, list->list[row].entry_idx,
                     false, false, thumbnail_upscale_threshold, network_on_demand_thumbnails);
         }
      }
   }
   mui->first_onscreen_entry = 0;
   mui->last_onscreen_entry  = scan_end ? scan_end - 1 : 0;

   for (i = scan_begin; i < scan_end; i++)
   {
      int entry_x;
      int entry_y;
      materialui_node_t *node;

      if (i == gap_begin)
      {
         /* Jumping past the bottom edge bypasses the normal
          * first-offscreen-row check below. */
         if (first_entry_found)
         {
            mui->last_onscreen_entry = i - 1;
            last_entry_found = true;
         }
         i = gap_end;
      }
      node = (materialui_node_t*)list->list[i].userdata;


      /* Sanity check */
      if (!node)
         break;

      /* Get current entry x/y position */
      entry_x = (int)node->layout.x;
      entry_y = (int)((float)header_height - mui->scroll_y + node->layout.y);

      /* Check whether this is the first on screen entry */
      if (!first_entry_found)
      {
         if ((entry_y + (int)node->layout.entry_height) > (int)header_height)
         {
            mui->first_onscreen_entry = i;
            first_entry_found = true;
         }
      }
      /* Check whether this is the last on screen entry */
      else if (!last_entry_found)
      {
         if (entry_y >= ((int)dims_h - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height))
         {
            /* Current entry is off screen - get index
             * of previous entry */
            if (i > 0)
            {
               mui->last_onscreen_entry = i - 1;
               last_entry_found = true;
            }
         }
      }

      /* Track pointer input, if required */
      if (   (first_entry_found)
          && (!last_entry_found)
          && !mui->transition_alpha_lock && !mui->ignore_launch_press
          && (mui->pointer.type != MENU_POINTER_DISABLED)
          && (!(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))
          && (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)))
      {
         int16_t pointer_x = VIDEO_POS_X(pointer_target);
         int16_t pointer_y = VIDEO_POS_Y(pointer_target);

         /* Check if pointer is within the 'list' region of
          * the window (i.e. exclude header, navigation bar,
          * landscape borders) */
         if (((unsigned)pointer_x >  mui->landscape_optimization.border_width) &&
             ((unsigned)pointer_x <  dims_w - mui->browser_pane_width - mui->landscape_optimization.border_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)) &&
             ((unsigned)pointer_y >= header_height) &&
             ((unsigned)pointer_y < header_height + materialui_list_view_height(mui, dims_h, header_height)))
         {
            /* Check if pointer is within the bounds of the
             * current entry */
            if ((pointer_x >= entry_x) &&
                (pointer_x < (entry_x + node->layout.entry_width)) &&
                (pointer_y >= entry_y) &&
                (pointer_y < (entry_y + node->layout.entry_height)))
            {
               /* Pointer selection is always updated */
               menu_input->ptr = (unsigned)i;
               if (materialui_mouse_hover(mui))
                  mui->mouse_hover_row = (unsigned)i + 1;

               /* If pointer is pressed and stationary... */
               if (       (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
                     && (!(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)))
               {
                  /* A newly inserted row can move under a stationary
                   * press before the hold timer selects it. Keep hover
                   * current, but do not transfer the held gesture. */
                  if (mui->pointer_press_active && mui->pointer_press_row
                        && mui->pointer_press_row != (uintptr_t)node)
                     materialui_cancel_pointer_press(mui);
                  else if (mui->flags & MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION)
                  {
                     /* ...apply touch feedback to current entry */
                     mui->touch_feedback_node = (uintptr_t)node;
                     mui->touch_feedback_selection = (unsigned)i;

                     /* ...and if pointer has been held for at least
                      * MENU_INPUT_PRESS_TIME_SHORT ms, automatically
                      * select current entry */
                     if (mui->pointer.press_duration >= MENU_INPUT_PRESS_TIME_SHORT)
                     {
                        menu_st->selection_ptr = i;
                        selection              = i;

                        /* If sublabels are enabled only for the currently selected entry,
                         * recalculate geometry values to keep correct spacing and animation. */
                        if (show_sublabels && current_sel_only)
                        {
                           mui->flags                     |= MUI_FLAG_NEED_COMPUTE;
                           mui->preserve_scroll_on_compute = true;
                        }

                        /* Once an entry has been auto selected, disable
                         * touch feedback selection updates until the next
                         * pointer down event */
                        mui->flags &= ~MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION;
                     }
                  }
               }
            }
         }
      }

#if defined(HAVE_LIBRETRODB)
      if (mui->flags & MUI_FLAG_IS_EXPLORE_LIST)
      {
         size_t list_size       = entries_end;
         size_t playlist_idx    = list->list[i].entry_idx;
         size_t entry_idx       = i;

         if (first_entry_found && !last_entry_found)
         {
            const struct playlist_entry *playlist_entry = NULL;
            ssize_t list_idx                            = 0;

            mui->playlist = NULL;
            list_idx      = menu_explore_get_entry_playlist_index(
                  list->list[entry_idx].type, &mui->playlist, &playlist_entry, list, &entry_idx, &list_size);

            if (list_idx > -1)
            {
               playlist_idx = list_idx;
               menu_explore_push_thumbnail_match(mui->playlist);
            }
         }

         if (!materialui_render_process_entry(
               mui, menu_st, node,
               i, selection,
               playlist_idx,
               first_entry_found, last_entry_found,
               thumbnail_upscale_threshold,
               network_on_demand_thumbnails))
            break;
      }
      else
#endif
      /* Perform any additional processing required
       * for the current entry */
      if (!materialui_render_process_entry(
            mui, menu_st, node,
            i, selection,
            list->list[i].entry_idx,
            first_entry_found, last_entry_found,
            thumbnail_upscale_threshold,
            network_on_demand_thumbnails))
         break;
   }

   mui->thumbnail_scan_size = (stream_rows && i == scan_end && first_entry_found
         && (!desktop_rows || scan_selection == selection)
         && header_height == p_disp->header_height) ? entries_end : 0;
   mui->thumbnail_scan_selection = desktop_rows ? selection : (size_t)-1;
   mui->thumbnail_scan_scroll = mui->scroll_y;
   menu_st->entries.begin = mui->first_onscreen_entry;

   if (defer_browser_update)
      materialui_browser_update(mui, menu_st, false);

   /* The frame's thumbnail requests go out together */
   gfx_thumbnail_flush_requests();
}

/* ==============================
 * materialui_render_menu_entry() START
 * ============================== */

/* Draws specified menu entry */

/* Utility functions */

static enum materialui_entry_value_type materialui_get_entry_value_type(
      materialui_handle_t *mui,
      const char *entry_value, bool entry_checked,
      unsigned entry_type, enum msg_file_type entry_file_type,
      uint8_t entry_setting_type)
{
   enum materialui_entry_value_type value_type = MUI_ENTRY_VALUE_NONE;

   /* Check entry value string */
   if (entry_value && *entry_value)
   {
      settings_t *settings       = config_get_ptr();
      bool menu_switch_icons     = settings->bools.menu_materialui_switch_icons;

      /* Toggle switch off */
      if (menu_switch_icons && entry_setting_type == ST_BOOL)
      {
         if (   string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_DISABLED))
             || string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
         {
            if (GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SWITCH_OFF]))
               value_type = MUI_ENTRY_VALUE_SWITCH_OFF;
            else
               value_type = MUI_ENTRY_VALUE_TEXT;
         }
         /* Toggle switch on */
         else if (   string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_ENABLED))
                  || string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)))
         {
            if (GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SWITCH_ON]))
               value_type = MUI_ENTRY_VALUE_SWITCH_ON;
            else
               value_type = MUI_ENTRY_VALUE_TEXT;
         }
         else
            value_type = MUI_ENTRY_VALUE_TEXT;
      }
      /* Normal value text */
      else
      {
         switch (entry_file_type)
         {
            case FILE_TYPE_SHADER:
            case FILE_TYPE_SHADER_PRESET:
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
                  value_type = MUI_ENTRY_VALUE_TEXT;
               break;
            default:
               value_type = MUI_ENTRY_VALUE_TEXT;
               break;
         }
      }
   }

   /* Check whether this is the currently selected item
    * of a drop down list */
   if (entry_checked &&
       ((entry_type >= MENU_SETTING_DROPDOWN_ITEM) &&
        (entry_type <= MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL)))
      value_type = MUI_ENTRY_VALUE_CHECKMARK;

   return value_type;
}

/* Keep phase on the control so it can reverse in flight. */
static float materialui_control_position(float *progress, bool on, float duration)
{
   float target = on ? 1.0f : 0.0f;
   float phase = *progress;

   if (phase == target)
      return target;
   if (phase < 0.0f || config_get_ptr()->uints.menu_materialui_transition_animation
         == MATERIALUI_TRANSITION_ANIM_NONE)
      phase = target;
   else
   {
      float step = MAX(0.0f, anim_get_ptr()->delta_time) / duration;
      phase = on ? MIN(1.0f, phase + step) : MAX(0.0f, phase - step);
   }
   *progress = phase;
   return phase * phase * (3.0f - 2.0f * phase);
}

/* A symmetric curve keeps reversals on the same path. Only horizontal
 * travel overshoots; the thumb size and colour stay within their range. */
static int materialui_switch_travel(float position, unsigned distance)
{
   float offset;
   if (position == 0.0f)
      return 0;
   if (position == 1.0f)
      return (int)distance;
   if (config_get_ptr()->uints.menu_materialui_transition_animation
         == MATERIALUI_TRANSITION_ANIM_AUTO)
      position += 2.0f * position * (1.0f - position) * (2.0f * position - 1.0f);
   offset = position * distance;
   return (int)(offset + (offset < 0.0f ? -0.5f : 0.5f));
}

static float *materialui_switch_tint(materialui_handle_t *mui, float *color,
      bool changed, float tinted[16])
{
   unsigned i;
   uint32_t tint;
   if (!changed || mui->changed_setting_color == MENU_CHANGED_SETTING_COLOR_OFF)
      return color;
   tint = menu_value_changed_tint(&mui->changed_tint[0],
         mui->colors.list_text, mui->changed_setting_color);
   for (i = 0; i < 16; i += 4)
   {
      float brightness = MAX(color[i], MAX(color[i + 1], color[i + 2]));
      tinted[i]     = ((tint >> 24) & 0xff) * (1.0f / 255.0f) * brightness;
      tinted[i + 1] = ((tint >> 16) & 0xff) * (1.0f / 255.0f) * brightness;
      tinted[i + 2] = ((tint >> 8) & 0xff) * (1.0f / 255.0f) * brightness;
      tinted[i + 3] = color[i + 3];
   }
   return tinted;
}

static float materialui_switch_luma(const float *color)
{
   return color[0] * 0.299f + color[1] * 0.587f + color[2] * 0.114f;
}

static float materialui_switch_ink(const materialui_handle_t *mui, const float *color)
{
   if (mui->color_theme == MATERIALUI_THEME_VIRTUAL_BOY)
      return 0.0f;
   return materialui_switch_luma(color) > 0.5f ? 0.0f : 1.0f;
}

static void materialui_draw_switch(materialui_handle_t *mui, gfx_display_t *p_disp,
      void *userdata, unsigned video_dims, int x, float y, unsigned w,
      bool on, float position, float *switch_color, float *bg_color,
      bool other_changed, bool pressed, math_matrix_4x4 *mat)
{
   unsigned h = w * 32 / 52;
   unsigned min_width = w * 16 / 52;
   unsigned large = w * 24 / 52;
   unsigned thumb = pressed ? w * 28 / 52 : min_width + (unsigned)((large - min_width) * position + 0.5f);
   int inset = (h - thumb) / 2;
   int stroke = MAX(1U, w * 2 / 52);
   int top = (int)(y + (w - h) * 0.5f);
   int thumb_x = x + inset + materialui_switch_travel(position, w - thumb - 2 * inset);
   int thumb_y = top + inset;
   float rim_strength = 0.0f;
   float rim_ink = 0.0f;
   float contrast[16], track_mix[16], thumb_mix[16], inner_mix[16];
   float *track = switch_color;
   float *inner = mui->color_theme == MATERIALUI_THEME_MATERIALUI ? bg_color : contrast;
   float *handle = on ? contrast : switch_color;
   unsigned i;
   float ink = materialui_switch_ink(mui, switch_color);
   bool own_blend = !p_disp->blend_on;

   if (position != (on ? 1.0f : 0.0f))
   {
      float other_tinted[16];
      float *other = materialui_switch_tint(mui, on ? mui->colors.list_switch_off
            : mui->colors.list_switch_on, other_changed, other_tinted);
      const float *off = on ? other : switch_color;
      const float *active = on ? switch_color : other;
      float off_ink = materialui_switch_ink(mui, off);
      float on_ink = materialui_switch_ink(mui, active);
      for (i = 0; i < 16; i++)
      {
         bool alpha = (i & 3) == 3;
         float thumb_end = alpha ? active[i] : on_ink;
         float inner_start = mui->color_theme == MATERIALUI_THEME_MATERIALUI
               ? mui->colors.list_switch_off_background[i] : (alpha ? off[i] : off_ink);
         track_mix[i] = off[i] + position * (active[i] - off[i]);
         thumb_mix[i] = off[i] + position * (thumb_end - off[i]);
         inner_mix[i] = inner_start + position * (active[i] - inner_start);
      }
      track = track_mix;
      handle = thumb_mix;
      inner = inner_mix;
      /* The fill and thumb can cross in brightness during a fade.
       * Give the moving thumb an edge only around that crossing. */
      rim_strength = 1.0f - 4.0f * fabsf(materialui_switch_luma(inner)
            - materialui_switch_luma(handle));
      rim_ink = materialui_switch_ink(mui, inner);
   }
   else
      for (i = 0; i < 16; i += 4)
      {
         contrast[i] = contrast[i + 1] = contrast[i + 2] = ink;
         contrast[i + 3] = switch_color[i + 3];
      }

   /* The track and thumb share one group, including during animation. */
   if (own_blend)
      gfx_display_blend_begin(p_disp->dispctx, userdata);
   materialui_draw_indicator_internal(mui, p_disp, userdata, video_dims,
         x, top, w, h, h * MUI_CORNER / MUI_MASK_SIZE, track, false, mat);
   if (position < 1.0f)
      materialui_draw_indicator_internal(mui, p_disp, userdata, video_dims,
            x + stroke, top + stroke, w - 2 * stroke, h - 2 * stroke,
            (h - 2 * stroke) * MUI_CORNER / MUI_MASK_SIZE,
            inner, false, mat);
   if (rim_strength > 0.0f && thumb > 2U * stroke)
   {
      float rim[16];
      for (i = 0; i < 16; i++)
         rim[i] = (i & 3) == 3 ? handle[i]
               : handle[i] + rim_strength * (rim_ink - handle[i]);
      materialui_draw_indicator_internal(mui, p_disp, userdata, video_dims,
            thumb_x, thumb_y, thumb, thumb, thumb * MUI_CORNER / MUI_MASK_SIZE, rim, false, mat);
      thumb_x += stroke;
      thumb_y += stroke;
      thumb -= 2 * stroke;
   }
   materialui_draw_indicator_internal(mui, p_disp, userdata, video_dims,
         thumb_x, thumb_y,
         thumb, thumb, thumb * MUI_CORNER / MUI_MASK_SIZE,
         handle, false, mat);
   if (own_blend)
      gfx_display_blend_end(p_disp->dispctx, userdata);
}

static void materialui_sort_switch(void *data, video_frame_info_t *info,
      int x, int y, unsigned size, bool on, float *progress)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;
   gfx_display_t *disp = disp_get_ptr();
   materialui_draw_switch(mui, disp, info->userdata, info->dims,
         x, y, size, on, materialui_control_position(progress, on, 160.0f),
         on ? mui->colors.list_switch_on : mui->colors.list_switch_off,
         on ? mui->colors.list_switch_on_background : mui->colors.list_switch_off_background,
         false, false, gfx_display_icon_mvp(disp, info->userdata));
}

static void materialui_render_switch_icon(
      materialui_handle_t *mui,
      materialui_row_layout_t *node,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      float y,
      int x_offset,
      bool on,
      bool changed,
      unsigned width, bool pressed,
      math_matrix_4x4 *mymat)
{
   unsigned switch_texture_index = on ?
         MUI_TEXTURE_SWITCH_ON : MUI_TEXTURE_SWITCH_OFF;
   float *bg_color               = on ?
         mui->colors.list_switch_on_background : mui->colors.list_switch_off_background;
   float *switch_color           = on ?
         mui->colors.list_switch_on : mui->colors.list_switch_off;
   float changed_color[16];
   int x                         = x_offset + node->x + node->entry_width -
         (int)mui->landscape_optimization.entry_margin -
         (int)mui->margin - (int)width;

   y += (mui->icon_size - width) * 0.5f;

   switch_color = materialui_switch_tint(mui, switch_color, changed, changed_color);

   /* Keep the trailing icon slot. Thumb size and track fill
    * distinguish the two states independently of colour. */
   if (GFX_SURFACE_HANDLE(mui->textures.selection) && width >= 16)
   {
      node->switch_changed[on] = changed;
      materialui_draw_switch(mui, p_disp, userdata, video_dims, x, y,
            width, on, materialui_control_position(&node->switch_progress, on, 160.0f),
            switch_color, bg_color, node->switch_changed[!on], pressed, mymat);
      return;
   }

   /* Draw background */
   if (GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SWITCH_BG]))
      materialui_draw_icon(
            userdata, p_disp,
            video_dims,
            width,
            GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SWITCH_BG]),
            x,
            y,
            0,
            1,
            bg_color,
            mymat);

   /* Draw switch */
   if (GFX_SURFACE_HANDLE(mui->textures.list[switch_texture_index]))
      materialui_draw_icon(
            userdata, p_disp,
            video_dims,
            width,
            GFX_SURFACE_HANDLE(mui->textures.list[switch_texture_index]),
            x,
            y,
            0,
            1,
            switch_color,
            mymat);
}

/* Icon lookup and sublabel drawing are complete. Each value or
 * title is drawn before the next ticker reuses the row buffer.
 * Preserve the original NAME_MAX_LENGTH truncation limit. */
static INLINE bool materialui_entry_ticker(materialui_handle_t *mui,
      gfx_animation_ctx_ticker_t *ticker,
      struct menu_row_view *entry, const char **text)
{
   ticker->s     = mui->row_text;
   ticker->s_len = MIN(sizeof(mui->row_text), NAME_MAX_LENGTH);
   if (menu_entry_is_filename(entry->type) && ticker->str != entry->value)
      return gfx_animation_ticker_filename(ticker, text);
   return gfx_animation_ticker_view(ticker, text);
}

static INLINE bool materialui_entry_ticker_smooth(materialui_handle_t *mui,
      gfx_animation_ctx_ticker_smooth_t *ticker, struct menu_row_view *entry,
      const char **text)
{
   ticker->dst_str     = mui->row_text;
   ticker->dst_str_len = MIN(sizeof(mui->row_text), NAME_MAX_LENGTH);
   if (menu_entry_is_filename(entry->type) && ticker->src_str != entry->value)
      return gfx_animation_ticker_smooth_filename(ticker, text);
   return gfx_animation_ticker_smooth_view(ticker, text);
}

/* The default renderer omits values only for browser badges.
 * Preserve the two fallback icons without formatting a badge. */
static enum msg_file_type materialui_default_file_type(
      const struct menu_row_view *entry, const char *value)
{
   if (!(entry->flags & MENU_ENTRY_FLAG_VALUE_ENABLED))
   {
      switch (entry->type)
      {
         case FILE_TYPE_IMAGE:
         case FILE_TYPE_IMAGEVIEWER:
            return FILE_TYPE_IMAGE;
         case FILE_TYPE_CARCHIVE:
            return FILE_TYPE_COMPRESSED;
      }
      return FILE_TYPE_NONE;
   }
   if (entry->file_metadata || !*value)
      return FILE_TYPE_NONE;
   /* Shader pickers supply a fixed badge even outside sortable lists. */
   if (entry->type == FILE_TYPE_SHADER || entry->type == FILE_TYPE_SHADER_PRESET)
      return (enum msg_file_type)entry->type;
   return msg_hash_to_file_type(value);
}

/* Used for standard, non-playlist entries
 * > MUI_LIST_VIEW_DEFAULT */
/* The category grid and the first row of All Cores share one selector.
 * The active half identifies the view independently of list focus. */
static void materialui_core_tabs(void *data, void *userdata, unsigned dims,
      int x, int y, int width, int height, bool all)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;
   gfx_display_t *disp = disp_get_ptr();
   font_data_t *font = mui->font_data.list.font;
   int half = width / 3;
   int h = MIN(height * 4 / 5, width / 8);
   int inset = MAX(1, h / 12);
   int center = x + width / 2;
   int mid = y + height / 2;
   float *accent = mui->colors.list_icon;
   float light = 0.299f * accent[0] + 0.587f * accent[1] + 0.114f * accent[2];
   uint32_t on_accent = light > 0.55f ? 0x000000ff : 0xffffffff;
   int i;
   if (!font || font->metrics.height <= 0 || h < 6)
      return;
   materialui_draw_indicator(mui, disp, userdata, dims, center - half,
         mid - h / 2, 2 * half, h, h * MUI_CORNER / MUI_MASK_SIZE,
         mui->colors.popup_surface);
   materialui_draw_indicator(mui, disp, userdata, dims,
         center - (all ? 0 : half) + inset, mid - h / 2 + inset,
         half - 2 * inset, h - 2 * inset,
         (h - 2 * inset) * MUI_CORNER / MUI_MASK_SIZE, accent);
   for (i = 0; i < (width >= 360 ? 4 : 2); i++)
   {
      bool hint = i >= 2;
      bool right = (i & 1) != 0;
      const char *str = hint ? (right ? "R2" : "L2")
            : msg_hash_to_str(right ? MENU_ENUM_LABEL_VALUE_CORE_DOWNLOAD_ALL
                                    : MENU_ENUM_LABEL_VALUE_CORE_INFO_CATEGORIES);
      size_t len = strlen(str);
      int offset = hint ? half + width / 26 : half / 2;
      int limit = hint ? width / 16 : half * 4 / 5;
      float scale = MIN(1.0f, (hint ? 0.6f : 0.8f) * h / font->metrics.height);
      int measured = font_driver_get_message_width(font, str, len, scale);
      if (measured > limit)
         scale *= (float)limit / measured;
      gfx_display_draw_text_len(font, str, len, center + (right ? offset : -offset),
            mid + (font->metrics.ascender - font->metrics.descender) * scale * 0.5f,
            dims, !hint && right == all ? on_accent : mui->colors.list_text,
            TEXT_ALIGN_CENTER, scale, false, 0, false);
   }
}

static void materialui_render_default_layout(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_row_layout_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   math_matrix_4x4 *mymat;
   const char *entry_value                           = NULL;
   unsigned entry_type                               = 0;
   enum materialui_entry_value_type entry_value_type = MUI_ENTRY_VALUE_NONE;
   size_t entry_value_width                          = 0;
   enum msg_file_type entry_file_type                = FILE_TYPE_NONE;
   int entry_x                                       = x_offset + node->x;
   int entry_y                                       = header_height - mui->scroll_y + node->y;
   int entry_margin                                  = (int)mui->margin + (int)mui->landscape_optimization.entry_margin;
   int usable_width                                  = (int)node->entry_width -
         (int)(mui->margin * 2) - (int)(mui->landscape_optimization.entry_margin * 2);
   int label_y                                       = 0;
   int value_icon_y                                  = 0;
   bool system_art = false;
   uintptr_t icon_texture                            = 0;
   bool draw_text_outside                            = (x_offset != 0);
   gfx_display_t *p_disp                             = disp_get_ptr();
   uico_driver_state_t *uico_st                      = uico_state_get_ptr();

   static const float color_white[16] = {
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
   };

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Initial ticker configuration
    * > Note: ticker is only used for labels/values,
    *   not sublabel text */
   if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
   {
      mui->ticker_smooth.font     = mui->font_data.list.font;
      mui->ticker_smooth.selected = entry_selected;
   }
   else
      mui->ticker.selected = entry_selected;

   entry_value = entry->value;
   entry_type              = entry->type;

   if (entry_type == FILE_TYPE_CORE_VIEW)
   {
      materialui_core_tabs(mui, userdata, video_dims, entry_x, entry_y,
            node->entry_width, node->entry_height, true);
      return;
   }

   entry_file_type         = materialui_default_file_type(entry, entry_value);
   entry_value_type        = entry->bind_key ? MUI_ENTRY_VALUE_TEXT
         : materialui_get_entry_value_type(mui, entry_value,
               entry->flags & MENU_ENTRY_FLAG_CHECKED,
               entry_type, entry_file_type, entry->setting_type);

   if (entry_file_type == FILE_TYPE_MORE && menu_entry_is_settings_link(entry))
   {
      if (GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_CHEVRON]))
         entry_value_type = MUI_ENTRY_VALUE_SETTINGS_LINK;
      else
      {
         entry_value = "\xe2\x80\xba";
         entry_value_type = MUI_ENTRY_VALUE_TEXT;
      }
   }

   /* Draw entry icon
    * > Has to be done first, since it affects the left
    *   hand margin size for label + sublabel text */
   switch (node->icon_type)
   {
      case MUI_ICON_TYPE_INTERNAL:
         /* Note: Checked entries never have icons */
         if (!(entry->flags & MENU_ENTRY_FLAG_CHECKED))
         {
            unsigned icon = node->icon_texture_index;
#ifdef HAVE_AUDIOMIXER
            /* The displayed name can change without rebuilding the list. */
            if (entry_type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN
                  && entry_type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_END
                  && !string_is_empty(entry_value)
                  && !string_is_equal(entry_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE))
                  && GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_MUSIC]))
               icon = MUI_TEXTURE_MUSIC;
#endif
            icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[icon]);
         }
         break;
#if defined(HAVE_LIBRETRODB)
      case MUI_ICON_TYPE_MENU_EXPLORE:
         icon_texture = menu_explore_get_entry_icon(entry_type);
         break;
#endif
      case MUI_ICON_TYPE_MENU_CONTENTLESS_CORE:
         icon_texture = menu_contentless_cores_get_entry_icon(entry->label);
         break;
      case MUI_ICON_TYPE_PLAYLIST:
         icon_texture = materialui_get_playlist_icon(
               mui, node->icon_texture_index);
         break;
#ifdef HAVE_CHEEVOS
      case MUI_ICON_TYPE_ACHIEVEMENT:
         icon_texture = rcheevos_menu_get_badge_texture(node->icon_texture_index);
         if (icon_texture)
         {
            /* draw the icon ourselves - the draw_icon below tints it to match the theme */
            materialui_draw_icon(
                  userdata, p_disp,
                  video_dims,
                  mui->icon_size,
                  (uintptr_t)icon_texture,
                  entry_x + (int)mui->landscape_optimization.entry_margin,
                  entry_y + (node->entry_height / 2.0f) - (mui->icon_size / 2.0f),
                  0,
                  1,
                  color_white,
                  mymat);

            entry_margin += mui->icon_size;
            usable_width -= mui->icon_size;

            icon_texture = 0; /* prevent drawing tinted icon */
         }
         else
         {
            char buffer[64];
            if (!rcheevos_menu_get_state(node->icon_texture_index, buffer, sizeof(buffer)))
            {
               /* no state means its a header - show the info icon */
               icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_INFO]);
            }
            else
            {
               /* placeholder badge image was not found, show generic menu icon */
               icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_IMAGE]);
            }
         }
         break;
#endif
      case MUI_ICON_TYPE_APPICON:
         if (uico_st->drv && uico_st->drv->get_app_icon_texture)
         {
            icon_texture = uico_st->drv->get_app_icon_texture(entry_label);
            if (icon_texture)
            {
               /* draw the icon ourselves - the draw_icon below tints it to match the theme */
               materialui_draw_icon(
                     userdata, p_disp,
                     video_dims,
                     mui->icon_size,
                     (uintptr_t)icon_texture,
                     entry_x + (int)mui->landscape_optimization.entry_margin,
                     entry_y + (node->entry_height / 2.0f) - (mui->icon_size / 2.0f),
                     0,
                     1,
                     color_white,
                     mymat);

               entry_margin += mui->icon_size;
               usable_width -= mui->icon_size;

               icon_texture = 0; /* prevent drawing tinted icon */
            }
         }
         break;
      default:
         switch (entry_file_type)
         {
            case FILE_TYPE_COMPRESSED:
               /* Note that we have to perform a backup check here,
                * since the 'manual content scan - file extensions'
                * setting may have a value of 'zip' or '7z' etc, which
                * means it would otherwise get incorrectly identified as
                * an archive file... */
               if (entry_type == FILE_TYPE_CARCHIVE)
                  icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_ARCHIVE]);
               break;
            case FILE_TYPE_IMAGE:
               icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_IMAGE]);
               break;
            default:
               break;
         }
         break;
   }

   if (node->core_platform && node->icon_type != MUI_ICON_TYPE_NONE
         && !(entry->flags & MENU_ENTRY_FLAG_CHECKED))
   {
      uintptr_t system = GFX_SURFACE_HANDLE(mui->core_art.icons[node->core_platform]);
      if (system)
      {
         system_art = true;
         icon_texture = system;
      }
   }

   /* Fit the selected media into the leading icon column. Keep the
    * ordinary file icon until the first frame is ready. */
   if (entry_selected && !mui->browser_pane_width && mui->browser_preview
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE
         && mui->browser_thumbnail->texture)
   {
      unsigned side = MIN(mui->icon_size, node->entry_height) * 3 / 4;
      gfx_thumbnail_draw(userdata, video_dims, mui->browser_thumbnail,
            entry_x + (int)mui->landscape_optimization.entry_margin
               + (mui->margin + mui->icon_size - side) / 2.0f,
            entry_y + (node->entry_height - side) / 2.0f,
            VIDEO_SCALE_PACK(side, side), GFX_THUMBNAIL_ALIGN_CENTRE,
            mui->transition_alpha, 1.0f, NULL);
      entry_margin += mui->icon_size;
      usable_width -= mui->icon_size;
   }
   else if (icon_texture)
   {
      /* Centre the icon between the row edge and the label. */
      unsigned side = mui->icon_size * 5 / 6;
      float tint[16];
      const float *icon_color = mui->colors.list_icon;
      if (system_art)
      {
         hex32_to_rgba_normalized(0xFFFFFF, tint, mui->transition_alpha);
         icon_color = tint;
      }
      else if (entry_selected && MATERIALUI_THEME_IS_CUTIE(mui->color_theme)
            && mui->cutie_highlight <= 0xFFFFFFu)
      {
         hex32_to_rgba_normalized(mui->colors.list_text_highlighted >> 8,
               tint, mui->colors.list_icon[3]);
         icon_color = tint;
      }
      materialui_draw_icon(
            userdata, p_disp,
            video_dims,
            side,
            (uintptr_t)icon_texture,
            entry_x + (int)mui->landscape_optimization.entry_margin
               + (mui->margin + mui->icon_size - side) / 2.0f,
            entry_y + (node->entry_height - side) / 2.0f,
            0,
            1,
            icon_color,
            mymat);

      entry_margin += mui->icon_size;
      usable_width -= mui->icon_size;
   }
   else if (!(entry->flags & MENU_ENTRY_FLAG_CHECKED)
         && (node->reserve_file_icon || materialui_reserve_playlist_icon(node)))
   {
      entry_margin += mui->icon_size;
      usable_width -= mui->icon_size;
   }

   /* Draw entry sublabel
    * > Must be done before label + value, since it
    *   affects y offset positions */
   if (*entry->sublabel)
   {
      /* Note: Due to the way the selection highlight
       * marker is drawn (height is effectively 1px larger
       * than the entry height, to avoid visible seams),
       * drawing the label+sublabel text at the exact centre
       * of the entry gives the illusion of misalignment
       * > Have to offset the label downwards by half a pixel
       *   (rounded up) */
      int vertical_margin = ((node->entry_height - (node->stacked_slider ? mui->settings_target : 0) - node->text_height) / 2.0f) - (float)mui->sublabel_gap + 1.0f;
      int sublabel_width = usable_width - (int)mui->sublabel_padding;
      int sublabel_y;
      const char *sublabel;

      /* Label + sublabel 'block' is drawn at the
       * vertical centre of the current node.
       * > Value icon is drawn in line with the centre
       *   of the part of the label above the baseline
       *   (needs a little extra padding at the top, since
       *   the line ascender is usually somewhat taller
       *   than the visible text) */
      if (materialui_settings_text_layout(mui))
         vertical_margin += mui->sublabel_gap / 2;
      label_y      = entry_y + vertical_margin + mui->font_data.list.line_ascender;
      value_icon_y = label_y + (mui->dip_base_unit_size / 60.0f) - (mui->font_data.list.line_ascender / 2.0f) - (mui->icon_size / 2.0f);
      sublabel_y   = entry_y + vertical_margin + mui->font_data.list.line_height + (int)mui->sublabel_gap + mui->font_data.hint.line_ascender;

      if (materialui_has_switch_column(mui, entry, usable_width))
      {
         sublabel_width -= (int)(materialui_settings_switch_width(mui) + mui->margin / 2);
         if (entry_value_type == MUI_ENTRY_VALUE_SWITCH_ON
               || entry_value_type == MUI_ENTRY_VALUE_SWITCH_OFF)
            value_icon_y = entry_y + (node->entry_height - mui->icon_size) * 0.5f;
      }

      /* The layout pass already measured single-line Settings descriptions. */
      if (materialui_settings_text_layout(mui)
            && node->text_height == mui->font_data.list.line_height + mui->font_data.hint.line_height)
         sublabel = entry->sublabel;
      else
         sublabel = materialui_sublabel_view(mui, entry,
               materialui_sublabel_columns(mui, NULL, sublabel_width));

      /* Draw sublabel string
       * > Note: We must allow text to be drawn off-screen
       *   if the current y position is negative, otherwise topmost
       *   entries with very long sublabels may get 'clipped' too
       *   early as they are scrolled upwards beyond the top edge
       *   of the screen */
      gfx_display_draw_text(mui->font_data.hint.font, sublabel,
            entry_x + entry_margin,
            sublabel_y,
            video_dims,
            (entry_selected || touch_feedback_active) ?
                  mui->colors.list_hint_text_highlighted : mui->colors.list_hint_text,
            TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
            draw_text_outside || (sublabel_y < 0));
   }
   else if (entry_selected && !mui->browser_pane_width && mui->browser_preview
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING
         && (entry_type == FILE_TYPE_IMAGEVIEWER || entry_type == FILE_TYPE_IMAGE)
         && mui->font_data.hint.glyph_width > 0
         && usable_width >= (int)mui->font_data.hint.glyph_width)
   {
      char buffer[256];
      const char *caption = msg_hash_to_str(MSG_UNABLE_TO_DISPLAY_IMAGE);
      int width = font_driver_get_message_width(mui->font_data.hint.font,
            caption, strlen(caption), 1.0f);
      float scale = 1.0f;
      int top = entry_y + ((int)node->entry_height
            - (int)mui->font_data.list.line_height
            - (int)mui->font_data.hint.line_height) / 2;
      label_y = top + mui->font_data.list.line_ascender;
      value_icon_y = entry_y + ((int)node->entry_height - (int)mui->icon_size) / 2;
      if (width > usable_width)
      {
         scale = (float)usable_width / width;
         if (scale < 0.85f)
         {
            gfx_animation_ctx_ticker_t ticker = mui->ticker;
            ticker.selected = false;
            ticker.s = buffer;
            ticker.s_len = sizeof(buffer);
            ticker.len = usable_width / mui->font_data.hint.glyph_width;
            ticker.str = caption;
            gfx_animation_ticker_view(&ticker, &caption);
            scale = 1.0f;
         }
      }
      gfx_display_draw_text(mui->font_data.hint.font, caption,
            entry_x + entry_margin, top + mui->font_data.list.line_height
               + mui->font_data.hint.line_ascender,
            video_dims, mui->colors.list_hint_text_highlighted,
            TEXT_ALIGN_LEFT, scale, false, 0.0f, draw_text_outside);
   }
   else
   {
      /* If we don't have a sublabel, entry label is drawn
       * at the vertical centre of the current node */
      label_y      = entry_y + ((node->entry_height - (node->stacked_slider ? mui->settings_target : 0)) / 2.0f) + mui->font_data.list.line_centre_offset;
      value_icon_y = entry_y + (node->entry_height / 2.0f) - (mui->icon_size / 2.0f);
   }

   /* Draw entry value */
   switch (entry_value_type)
   {
      case MUI_ENTRY_VALUE_SETTINGS_LINK:
         entry_value_width = mui->font_data.list.glyph_width * 2;
         materialui_draw_icon(userdata, p_disp, video_dims, entry_value_width,
               GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_CHEVRON]),
               entry_x + node->entry_width - (int)mui->margin
                  - (int)mui->landscape_optimization.entry_margin - (int)entry_value_width,
               entry_y + (node->entry_height - entry_value_width) * 0.5f,
               0, 1, mui->colors.list_icon, mymat);
         break;
      case MUI_ENTRY_VALUE_TEXT:
         {
            bool meter_drawn               = false;
            int value_x_offset             = 0;
            uint32_t entry_value_color     = 0;
            unsigned key_height = mui->font_data.list.line_height;
            unsigned key_width = menu_bind_key_width(entry->bind_key) * key_height / 10;
            unsigned reserve = key_width ? key_width + mui->margin / 2 : 0;
            unsigned entry_value_width_max = (usable_width / 2) - mui->margin;
            const char *draw_value;
            int value_right = entry_x + node->entry_width - (int)mui->margin
                  - (int)mui->landscape_optimization.entry_margin;

            unsigned arrow = !key_width && (node->choice_list || menu_shader_slider(entry)) && usable_width > (int)mui->icon_size * 3
                  ? MAX(mui->font_data.list.glyph_width * 2, mui->icon_size / 3) : 0;
            entry_value_width_max -= MIN(entry_value_width_max, reserve);

            /* Apply ticker */
            if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
            {
               mui->ticker_smooth.field_width = entry_value_width_max;
               mui->ticker_smooth.src_str     = entry_value;

               if (materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_value))
               {
                  /* If ticker is active, then value text is effectively
                   * entry_value_width_max pixels wide... */
                  entry_value_width = entry_value_width_max;
                  /* ...and since value text is right aligned, have to
                   * offset x position by the 'padding' width at the
                   * end of the ticker string */
                  value_x_offset =
                        (int)(mui->ticker_x_offset + mui->ticker_str_width) -
                              (int)entry_value_width_max;
               }
               /* If ticker is inactive, width of value string is
                * exactly mui->ticker_str_width pixels, and no x offset
                * is required */
               else
                  entry_value_width = mui->ticker_str_width;
            }
            else
            {
               size_t entry_value_len     = utf8len(entry_value);
               size_t entry_value_len_max =
                     (size_t)(entry_value_width_max / mui->font_data.list.glyph_width);

               /* Limit length of value string */
               if (entry_value_len_max > 0)
                  entry_value_len_max  = entry_value_len_max - 1;
               if (entry_value_len > entry_value_len_max)
                  entry_value_len      = entry_value_len_max;

               mui->ticker.len         = entry_value_len;
               mui->ticker.str         = entry_value;

               materialui_entry_ticker(mui, &mui->ticker, entry, &draw_value);

               /* Get effective width of value string
                * > Approximate value - only the smooth ticker
                *   returns the actual width in pixels, and any
                *   platform too slow to run the smooth ticker
                *   won't appreciate the overheads of using
                *   font_driver_get_message_width() here... */
               entry_value_width = (entry_value_len + 1) * mui->font_data.list.glyph_width;
            }

            entry_value_color = (entry_selected || touch_feedback_active)
                  ? mui->colors.list_text_highlighted : mui->colors.list_text;

            /* Muted/disabled color for disabled values */
            if (     string_is_equal(draw_value, "null")
                  || string_is_equal(draw_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
               entry_value_color = mui->colors.disabled_text;
            if (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
            {
               bool on = entry_selected || touch_feedback_active;
               entry_value_color = (menu_value_changed_tint(
                        &mui->changed_tint[on ? 1 : 0],
                        on ? mui->colors.list_text_highlighted
                           : mui->colors.list_text,
                        mui->changed_setting_color)
                     & 0xffffff00) | (entry_value_color & 0xff);
            }

            entry_value_width += arrow;
            if (arrow)
            {
               unsigned icon = mui->popup.rows && entry_selected ? MUI_CHOICE_UP : MUI_CHOICE_DOWN;
               materialui_draw_icon(userdata, p_disp, video_dims, arrow,
                     GFX_SURFACE_HANDLE(mui->textures.browser_icons[icon]),
                     value_right - (int)arrow,
                     label_y - mui->font_data.list.line_centre_offset - arrow * 0.5f,
                     0, 1, mui->colors.list_icon, mymat);
            }

            if ((entry_selected || menu_shader_slider(entry)
                     || ((mui->settings_page || mui->popup.rows)
                         && menu_materialui_slider_index(entry->enum_idx) >= 0))
                  && menu_setting_has_diagram(entry) && usable_width > 0)
            {
               unsigned columns = menu_shader_slider(entry) ? 16 : menu_setting_has_fixed_diagram(entry) ? 6 : 9;
               unsigned w = MIN((unsigned)usable_width / 5, mui->font_data.list.glyph_width * columns);
               const char *meter_sample = menu_setting_meter_sample(entry->enum_idx);
               if (menu_shader_slider(entry))
                  entry_value_width = MAX(entry_value_width, arrow + entry->spacing * mui->font_data.list.glyph_width);
               else if (meter_sample)
               {
                  unsigned reserve = font_driver_get_message_width(mui->font_data.list.font,
                        meter_sample, strlen(meter_sample), 1.0f) + mui->font_data.list.glyph_width;
                  entry_value_width = MAX(entry_value_width, reserve);
               }
               else if (menu_setting_needs_five_chars(entry->enum_idx))
                  entry_value_width = MAX(entry_value_width, 6 * mui->font_data.list.glyph_width);
               else if (menu_setting_is_runahead_count(entry->enum_idx))
                  entry_value_width = MAX(entry_value_width, 3 * mui->font_data.list.glyph_width);
               else if (menu_setting_is_overlay_position(entry->enum_idx))
                  entry_value_width = MAX(entry_value_width, 7 * mui->font_data.list.glyph_width);
               else if (entry->enum_idx == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN)
                  entry_value_width = MAX(entry_value_width, 5 * mui->font_data.list.glyph_width);
               if (node->stacked_slider)
               {
                  int top = entry_y + (int)node->entry_height - (int)mui->settings_target;
                  meter_drawn = true;
                  materialui_draw_setting_meter(mui, p_disp, userdata, video_dims, entry,
                        entry_x + entry_margin, top + mui->settings_target / 2, usable_width,
                        entry_value_color, MENU_METER_THUMB, top, mui->settings_target);
               }
               else if (w >= menu_setting_meter_min_width(entry) && entry_value_width + mui->margin + w
                     < (unsigned)(usable_width - usable_width / 3))
               {
                  meter_drawn = true;
                  entry_value_width += mui->margin + w;
                  materialui_draw_setting_meter(mui, p_disp, userdata, video_dims, entry,
                        entry_x + (int)node->entry_width - (int)mui->margin
                           - (int)mui->landscape_optimization.entry_margin - (int)entry_value_width,
                        value_icon_y + (int)mui->icon_size / 2, w, entry_value_color, MENU_METER_THUMB,
                        entry_y, (int)node->entry_height);
               }
            }
            if (!meter_drawn && (entry_selected || menu_picker_channel(entry) || menu_shader_slider(entry))
                  && !menu_setting_has_fixed_diagram(entry)
                  && menu_setting_has_scale(entry) && usable_width > 0)
            {
               bool channel = menu_picker_channel(entry);
               bool centered = (entry->enum_idx == MENU_ENUM_LABEL_VALUE_PICKER_PALETTE || channel)
                     && (unsigned)usable_width >= mui->font_data.list.glyph_width * 36;
               unsigned w = channel && centered
                     ? MIN((unsigned)usable_width * 2 / 5, (unsigned)node->entry_height * 3)
                     : MIN((unsigned)usable_width / 4, mui->font_data.list.glyph_width * 7);
               materialui_draw_setting_meter(mui, p_disp, userdata, video_dims, entry,
                     entry_x + (centered ? ((int)node->entry_width - (int)w) / 2 :
                        (int)node->entry_width - entry_margin - (int)w),
                     entry_y + (centered ? (int)node->entry_height / 2 :
                        (int)node->entry_height - (int)(w / 12) - 2),
                     w, entry_value_color, centered ? MENU_METER_PALETTE : MENU_METER_THUMB,
                     entry_y, (int)node->entry_height);
            }
            /* Draw value string */
            if (key_width)
            {
               menu_bind_key_draw(p_disp, userdata, video_dims, entry->bind_key,
                     value_right - (int)key_width,
                     label_y - mui->font_data.list.line_centre_offset,
                     key_height, entry_value_color);
               entry_value_width += reserve;
               value_right -= reserve;
            }
            gfx_display_draw_text(mui->font_data.list.font, draw_value,
                  value_right + value_x_offset - (int)arrow,
                  label_y,
                  video_dims,
                  entry_value_color,
                  TEXT_ALIGN_RIGHT, 1.0f, false, 0.0f, draw_text_outside);
         }
         break;
      case MUI_ENTRY_VALUE_SWITCH_ON:
      case MUI_ENTRY_VALUE_SWITCH_OFF:
         {
            bool settings_switch = entry->setting_type == ST_BOOL;
            entry_value_width = settings_switch ? materialui_settings_switch_width(mui) : mui->icon_size;
            materialui_render_switch_icon(mui, node, p_disp, userdata,
                  video_dims, value_icon_y, x_offset,
                  entry_value_type == MUI_ENTRY_VALUE_SWITCH_ON,
                  (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS) != 0,
                  (unsigned)entry_value_width, settings_switch && touch_feedback_active, mymat);
            if (entry_selected && menu_setting_has_fixed_diagram(entry) && usable_width > 0)
            {
               unsigned w = MIN((unsigned)usable_width / 5, mui->font_data.list.glyph_width * 6);
               if (w >= 40 && entry_value_width + mui->margin + w
                     < (unsigned)(usable_width - usable_width / 3))
               {
                  /* The leading icon changes entry_margin. Anchor the
                   * diagram to the trailing switch and the title line,
                   * leaving the wrapped description clear. */
                  int right = entry_x + (int)node->entry_width
                        - (int)mui->landscape_optimization.entry_margin - (int)mui->margin;
                  entry_value_width += mui->margin + w;
                  menu_setting_meter_draw(p_disp, userdata, video_dims, entry,
                        right - (int)entry_value_width,
                        label_y - (int)mui->font_data.list.line_ascender / 2, w,
                        mui->colors.list_text_highlighted, MENU_METER_THUMB);
               }
            }
         }
         break;
      case MUI_ENTRY_VALUE_CHECKMARK:
         {
            /* Draw checkmark */
            if (GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]))
               materialui_draw_icon(
                     userdata, p_disp,
                     video_dims,
                     mui->icon_size,
                     GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]),
                     entry_x + node->entry_width - (int)mui->margin - (int)mui->landscape_optimization.entry_margin - (int)mui->icon_size,
                     value_icon_y,
                     0,
                     1,
                     mui->colors.list_switch_on,
                     mymat);

            entry_value_width = mui->icon_size;
         }
         break;
      default:
         entry_value_width = 0;
         break;
   }

   if (usable_width > 0 && (entry->dropdown_id != MSG_UNKNOWN
            || entry->enum_idx == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME))
   {
      bool current = entry->enum_idx == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME;
      unsigned w = MIN((unsigned)usable_width / 5, mui->font_data.list.glyph_width * 7);
      unsigned reserved = w + (current ? entry_value_width : mui->icon_size) + mui->margin;
      if (w >= 32 && reserved < (unsigned)usable_width / 2)
      {
         int left = entry_x + (int)node->entry_width - entry_margin - (int)reserved;
         int mid = value_icon_y + (int)mui->icon_size / 2;
         entry_value_width = reserved;
         if (current || entry->dropdown_id == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME)
         {
            enum materialui_color_theme theme = (enum materialui_color_theme)(current
                  ? config_get_ptr()->uints.menu_materialui_color_theme : entry->dropdown_value);
            const materialui_theme_t *t = materialui_get_theme(theme);
            menu_dropdown_swatches(p_disp, userdata, video_dims, left, mid, w, 255,
                  t->list_background, t->title_bar_background,
                  materialui_highlight_color(theme, t, mui->cutie_highlight), t->list_text);
         }
         else
            menu_dropdown_gpu_row(p_disp, userdata, video_dims, entry, left, mid, w,
                  entry_selected || touch_feedback_active
                     ? mui->colors.list_text_highlighted : mui->colors.list_text,
                  dropdown_setting);
      }
   }

   /* Draw entry label */
   if (entry_label && *entry_label)
   {
      int label_width = usable_width;
      const char *draw_text;

      /* Get maximum width of label string
       * > If a value is present, need additional padding
       *   between label and value */
      label_width = (entry_value_width > 0) ?
            label_width - (int)(entry_value_width + mui->margin) : label_width;

      if (label_width > 0)
      {
         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            /* Label */
            mui->ticker_smooth.field_width = (unsigned)label_width;
            mui->ticker_smooth.src_str     = entry_label;

            materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_text);
         }
         else
         {
            /* Label */
            mui->ticker.len      = (size_t)(label_width / mui->font_data.list.glyph_width);
            mui->ticker.str      = entry_label;

            materialui_entry_ticker(mui, &mui->ticker, entry, &draw_text);
         }

         /* Draw label string */
         gfx_display_draw_text(mui->font_data.list.font, draw_text,
               (int)mui->ticker_x_offset + entry_x + entry_margin,
               label_y,
               video_dims,
               (entry_selected || touch_feedback_active) ?
                     mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, draw_text_outside);
      }
   }
}

static void materialui_draw_playlist_divider(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width)
{
   float divider[16];
   memcpy(divider, mui->colors.entry_divider, sizeof(divider));
   gfx_display_set_alpha(divider, divider[3] * 0.25f);
   gfx_display_draw_quad(disp, userdata, dims, x, y,
         VIDEO_SCALE_PACK(width, mui->entry_divider_width), dims, divider, NULL);
}

static void materialui_render_menu_entry_default(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   materialui_render_default_layout(mui, userdata, video_dims, &node->layout,
         entry, entry_label, entry_selected, touch_feedback_active,
         header_height, x_offset, dropdown_setting);
}

/* Used for playlist 'list view' (with and without
 *   thumbnails) entries
 * > MUI_LIST_VIEW_PLAYLIST
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE */
static void materialui_render_menu_entry_playlist_list(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   bool draw_divider;
   math_matrix_4x4 *mymat;
   int entry_x                = x_offset + node->layout.x;
   int entry_y                = header_height - mui->scroll_y + node->layout.y;
   int divider_y              = entry_y + (int)node->layout.entry_height;
   int entry_margin           = (int)mui->margin;
   int usable_width           = (int)node->layout.entry_width - (int)(mui->margin * 2);
   int label_y                = 0;
   bool draw_text_outside     = (x_offset != 0);
   bool draw_thumbnails       = (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST);
   settings_t *settings       = config_get_ptr();
   gfx_display_t *p_disp      = disp_get_ptr();

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Initial ticker configuration
    * > Note: ticker is only used for labels,
    *   not sublabel text */
   if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
   {
      mui->ticker_smooth.font     = mui->font_data.list.font;
      mui->ticker_smooth.selected = entry_selected;
   }
   else
      mui->ticker.selected        = entry_selected;

   /* Skip thumbnails for Explore extra items */
   if (mui->flags & MUI_FLAG_IS_EXPLORE_LIST)
   {
      if (     entry->type == FILE_TYPE_NONE
            || entry->type == FILE_TYPE_PLAIN
            || entry->type == FILE_TYPE_RDB)
         draw_thumbnails = false;
   }

   /* If thumbnails are *not* enabled, increase entry
    * margin and decrease usable width by landscape
    * optimisation margin */
   if (!draw_thumbnails)
   {
      entry_margin += (int)mui->landscape_optimization.entry_margin;
      usable_width -= (int)(mui->landscape_optimization.entry_margin * 2);
   }
   /* Draw entry thumbnail(s)
    * > Has to be done first, since it affects the left
    *   hand margin size and total width for label +
    *   sublabel text */
   else
   {
      int thumbnail_margin = (int)mui->margin;
      float thumbnail_y    = entry_y +
            (node->layout.entry_height - (float)mui->thumbnail_height_max) / 2.0f;

      /* Draw primary thumbnail */
      materialui_draw_thumbnail(
            mui,
            node->thumbnails ? &node->thumbnails->primary : NULL,
            settings,
            p_disp,
            userdata,
            video_dims,
            (float)(entry_x + thumbnail_margin),
            thumbnail_y,
            1.0f,
            mymat);

      entry_margin += mui->thumbnail_width_max + thumbnail_margin;
      usable_width -= mui->thumbnail_width_max + thumbnail_margin;

      /* Draw secondary thumbnail, if required */
      if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
      {
         materialui_draw_thumbnail(
               mui,
               node->thumbnails ? &node->thumbnails->secondary : NULL,
               settings,
               p_disp,
               userdata,
               video_dims,
               (float)(entry_x + node->layout.entry_width - thumbnail_margin - (int)mui->thumbnail_width_max),
               thumbnail_y,
               1.0f,
               mymat);

         usable_width -= mui->thumbnail_width_max + thumbnail_margin;
      }
   }

   /* Draw entry sublabel
    * > Must be done before label, since it
    *   affects y offset positions */
   if (*entry->sublabel)
   {
      /* Centre the title and metadata together, including their gap. */
      int vertical_margin = (node->layout.entry_height - node->layout.text_height
            - (float)mui->sublabel_gap) / 2.0f;
      int sublabel_y;
      const char *sublabel;

      /* Label + sublabel 'block' is drawn at the
       * vertical centre of the current node */
      label_y      = entry_y + vertical_margin + mui->font_data.list.line_ascender;
      sublabel_y   = entry_y + vertical_margin + mui->font_data.list.line_height + (int)mui->sublabel_gap + mui->font_data.hint.line_ascender;

      sublabel = materialui_sublabel_view(mui, entry,
            (int)((usable_width - (int)mui->sublabel_padding)
               / mui->font_data.hint.glyph_width));

      /* Draw sublabel string
       * > Note: We must allow text to be drawn off-screen
       *   if the current y position is negative, otherwise topmost
       *   entries with very long sublabels may get 'clipped' too
       *   early as they are scrolled upwards beyond the top edge
       *   of the screen */
      gfx_display_draw_text(mui->font_data.hint.font, sublabel,
            entry_x + entry_margin,
            sublabel_y,
            video_dims,
            (entry_selected || touch_feedback_active) ?
                  mui->colors.list_hint_text_highlighted : mui->colors.list_hint_text,
            TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
            draw_text_outside || (sublabel_y < 0));
   }
   /* If we don't have a sublabel, entry label is drawn
    * at the vertical centre of the current node */
   else
      label_y = entry_y + (node->layout.entry_height / 2.0f) + mui->font_data.list.line_centre_offset;

   /* Draw entry label */
   if (entry_label && *entry_label)
   {
      const char *draw_text;

      if (usable_width > 0)
      {
         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            /* Label */
            mui->ticker_smooth.field_width = (unsigned)usable_width;
            mui->ticker_smooth.src_str     = entry_label;

            materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_text);
         }
         else
         {
            /* Label */
            mui->ticker.len      = (size_t)(usable_width / mui->font_data.list.glyph_width);
            mui->ticker.str      = entry_label;

            materialui_entry_ticker(mui, &mui->ticker, entry, &draw_text);
         }

         /* Draw label string */
         gfx_display_draw_text(mui->font_data.list.font, draw_text,
               (int)mui->ticker_x_offset + entry_x + entry_margin,
               label_y,
               video_dims,
               (entry_selected || touch_feedback_active) ?
                     mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
               draw_text_outside);
      }
   }

   /* Keep separators in the text column and clear of the selection. */
   draw_divider = (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST)
         && (!(mui->flags & MUI_FLAG_COL_DIVIDER_IS_LIST_BG))
         && (usable_width > 0)
         && ((divider_y + (mui->entry_divider_width * 2)) <
             (video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height));

   if (draw_divider && !entry_selected && !touch_feedback_active)
      materialui_draw_playlist_divider(mui, p_disp, userdata, video_dims,
            entry_x + entry_margin, divider_y, usable_width);
}

/* Used for playlist 'dual icon' entries
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON */
static void materialui_render_menu_entry_playlist_dual_icon(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   math_matrix_4x4 *mymat;
   float entry_x           = (float)x_offset + node->layout.x;
   float entry_y           = (float)header_height - mui->scroll_y + node->layout.y;
   float entry_center      = (!(mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED))
         ? (float)mui->thumbnail_width_max / 2 : 0.0f;
   int usable_width        = (int)node->layout.entry_width - (int)(mui->margin * 2);
   float thumbnail_y       = entry_y + ((float)mui->dip_base_unit_size / 10.0f);
   float divider_y         = thumbnail_y + (float)mui->thumbnail_height_max +
         ((float)mui->dip_base_unit_size / 10.0f) +
               (float)mui->font_data.list.line_height;
   /* To prevent any ugly alignment issues, we
    * only draw a divider if its bottom edge is
    * more than two times the divider thickness from
    * the bottom edge of the list region */
   bool draw_divider       = (usable_width > 0)
         && (!(mui->flags & MUI_FLAG_COL_DIVIDER_IS_LIST_BG))
         && ((divider_y + (mui->entry_divider_width * 2)) <
            (video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height));
   gfx_display_t *p_disp   = disp_get_ptr();
   settings_t *settings    = config_get_ptr();

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Initial ticker configuration
    * > Note: ticker is only used for labels */
   if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
   {
      mui->ticker_smooth.font     = mui->font_data.list.font;
      mui->ticker_smooth.selected = entry_selected;
   }
   else
      mui->ticker.selected = entry_selected;

   /* Draw thumbnails
    * > These go at the top of the entry, with a
    *   small vertical margin */

   /* > Primary thumbnail */
   materialui_draw_thumbnail(
         mui,
         node->thumbnails ? &node->thumbnails->primary : NULL,
         settings,
         p_disp,
         userdata,
         video_dims,
         entry_x + (float)mui->margin + entry_center,
         thumbnail_y,
         1.0f,
         mymat);

   /* > Secondary thumbnail */
   if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
      materialui_draw_thumbnail(
         mui,
         node->thumbnails ? &node->thumbnails->secondary : NULL,
         settings,
         p_disp,
         userdata,
         video_dims,
         entry_x + node->layout.entry_width
         - (float)mui->margin - (float)mui->thumbnail_width_max,
         thumbnail_y,
         1.0f,
         mymat);

   /* Draw entry label */
   if (entry_label && *entry_label)
   {
      float label_x          = 0.0f;
      /* Label is drawn beneath thumbnails,
       * with a small vertical margin */
      float label_y          =
            thumbnail_y + (float)mui->thumbnail_height_max +
            ((float)mui->dip_base_unit_size / 20.0f) +
            ((float)mui->font_data.list.line_height / 2.0f) +
            (float)mui->font_data.list.line_centre_offset;

      bool draw_text_outside = (x_offset != 0);
      const char *draw_text;

      if (usable_width > 0)
      {
         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            /* Label */
            mui->ticker_smooth.field_width = (unsigned)usable_width;
            mui->ticker_smooth.src_str     = entry_label;

            /* If ticker is inactive, centre the text */
            if (!materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_text))
               label_x = (float)(usable_width - mui->ticker_str_width) / 2.0f;
         }
         else
         {
            /* Label */
            mui->ticker.len = (size_t)(usable_width / mui->font_data.list.glyph_width);
            mui->ticker.str = entry_label;

            /* If ticker is inactive, centre the text */
            if (!materialui_entry_ticker(mui, &mui->ticker, entry, &draw_text))
            {
               int str_width = (int)(utf8len(draw_text) *
                  mui->font_data.list.glyph_width);

               label_x = (float)(usable_width - str_width) / 2.0f;
            }
         }

         label_x += (float)mui->ticker_x_offset + entry_x + (float)mui->margin;

         /* Draw label string */
         gfx_display_draw_text(mui->font_data.list.font, draw_text,
               label_x,
               label_y,
               video_dims,
               (entry_selected || touch_feedback_active) ?
                     mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
               draw_text_outside);
      }
   }

   /* Draw divider */
   if (draw_divider && !entry_selected && !touch_feedback_active)
      materialui_draw_playlist_divider(mui, p_disp, userdata, video_dims,
            entry_x + mui->margin, divider_y, usable_width);
}

/* Used for playlist 'desktop'-layout entries
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP */
static void materialui_render_menu_entry_playlist_desktop(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   gfx_display_t *p_disp   = disp_get_ptr();
   int entry_x             = x_offset + node->layout.x;
   int entry_y             = header_height - mui->scroll_y + node->layout.y;
   int divider_y           = entry_y + (int)node->layout.entry_height;
   int entry_margin        = (int)mui->margin;
   int usable_width        = node->layout.entry_width - (int)(mui->margin * 2);
   bool draw_text_outside  = (x_offset != 0);
   /* To prevent any ugly alignment issues, we
    * only draw a divider if its bottom edge is
    * more than two times the divider thickness from
    * the bottom edge of the list region */
   bool draw_divider = (usable_width > 0)
         && (!(mui->flags & MUI_FLAG_COL_DIVIDER_IS_LIST_BG))
         && ((divider_y + (mui->entry_divider_width * 2)) <
               (video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height));

   /* Draw entry label */
   if (entry_label && *entry_label)
   {
      if (usable_width > 0)
      {
         int label_y;
         const char *draw_text;
         /* Entry label is drawn at the vertical centre
          * of the current node */
         label_y = entry_y + (node->layout.entry_height / 2.0f) +
            mui->font_data.list.line_centre_offset;

         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            mui->ticker_smooth.font        = mui->font_data.list.font;
            mui->ticker_smooth.selected    = entry_selected;
            mui->ticker_smooth.field_width = (unsigned)usable_width;
            mui->ticker_smooth.src_str     = entry_label;

            materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_text);
         }
         else
         {
            mui->ticker.selected = entry_selected;
            mui->ticker.len      = (size_t)(usable_width / mui->font_data.list.glyph_width);
            mui->ticker.str      = entry_label;

            materialui_entry_ticker(mui, &mui->ticker, entry, &draw_text);
         }

         /* Draw text */
         gfx_display_draw_text(mui->font_data.list.font, draw_text,
               (int)mui->ticker_x_offset + entry_x + entry_margin,
               label_y,
               video_dims,
               (entry_selected || touch_feedback_active) ?
               mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
               draw_text_outside);
      }
   }

   /* Draw divider */
   if (draw_divider)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            (float)entry_x,
            (float)divider_y,
            VIDEO_SCALE_PACK((unsigned)node->layout.entry_width,
                  mui->entry_divider_width),
            video_dims,
            mui->colors.entry_divider,
            NULL);
}

/* Used for savestate layout entries
 * > MUI_LIST_VIEW_SAVESTATE */
static void materialui_render_menu_entry_savestate_list(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   math_matrix_4x4 *mymat;
   const char *entry_value  = NULL;
   unsigned entry_type      = 0;
   size_t entry_value_width = 0;
   enum msg_file_type entry_file_type
                            = FILE_TYPE_NONE;
   enum materialui_entry_value_type entry_value_type
                            = MUI_ENTRY_VALUE_NONE;
   gfx_display_t *p_disp    = disp_get_ptr();
   int entry_x              = x_offset + node->layout.x;
   int entry_y              = header_height - mui->scroll_y + node->layout.y;
   int divider_y            = entry_y + (int)node->layout.entry_height;
   int entry_margin         = (int)mui->margin + (int)mui->landscape_optimization.entry_margin;
   int usable_width         = (int)node->layout.entry_width -
         (int)(mui->margin * 2) - (int)(mui->landscape_optimization.entry_margin * 2);
   /* Entry label is drawn at the vertical centre
    * of the current node */
   int label_y              = 0;
   int value_icon_y         = 0;
   uintptr_t icon_texture   = 0;
   bool draw_text_outside   = (x_offset != 0);
   /* To prevent any ugly alignment issues, we
    * only draw a divider if its bottom edge is
    * more than two times the divider thickness from
    * the bottom edge of the list region */
   bool draw_divider = (usable_width > 0)
         && (!(mui->flags & MUI_FLAG_COL_DIVIDER_IS_LIST_BG))
         && ((divider_y + (mui->entry_divider_width * 2)) <
               (video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height));

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   entry_value             = entry->value;
   entry_type              = entry->type;
   entry_file_type         = msg_hash_to_file_type(entry_value);
   entry_value_type        = materialui_get_entry_value_type(
         mui, entry_value, entry->flags & MENU_ENTRY_FLAG_CHECKED,
         entry_type, entry_file_type, entry->setting_type);

   /* Draw entry icon
    * > Has to be done first, since it affects the left
    *   hand margin size for label + sublabel text */
   switch (node->layout.icon_type)
   {
      case MUI_ICON_TYPE_INTERNAL:
         icon_texture = GFX_SURFACE_HANDLE(mui->textures.list[node->layout.icon_texture_index]);
         break;
      default:
         break;
   }

   if (icon_texture)
   {
      materialui_draw_icon(
            userdata, p_disp,
            video_dims,
            mui->icon_size,
            (uintptr_t)icon_texture,
            entry_x + (int)mui->landscape_optimization.entry_margin,
            entry_y + (node->layout.entry_height / 2.0f) - (mui->icon_size / 2.0f),
            0,
            1,
            mui->colors.list_icon,
            mymat);

      entry_margin += mui->icon_size;
      usable_width -= mui->icon_size;
   }

   /* Draw entry sublabel
    * > Must be done before label + value, since it
    *   affects y offset positions */
   if (*entry->sublabel)
   {
      /* Note: Due to the way the selection highlight
       * marker is drawn (height is effectively 1px larger
       * than the entry height, to avoid visible seams),
       * drawing the label+sublabel text at the exact centre
       * of the entry gives the illusion of misalignment
       * > Have to offset the label downwards by half a pixel
       *   (rounded up) */
      int vertical_margin = ((node->layout.entry_height - node->layout.text_height) / 2.0f) - (float)mui->sublabel_gap + 1.0f;
      int sublabel_y;
      const char *sublabel;

      /* Label + sublabel 'block' is drawn at the
       * vertical centre of the current node.
       * > Value icon is drawn in line with the centre
       *   of the part of the label above the baseline
       *   (needs a little extra padding at the top, since
       *   the line ascender is usually somewhat taller
       *   than the visible text) */
      label_y      = entry_y + vertical_margin + mui->font_data.list.line_ascender;
      value_icon_y = label_y + (mui->dip_base_unit_size / 60.0f) - (mui->font_data.list.line_ascender / 2.0f) - (mui->icon_size / 2.0f);
      sublabel_y   = entry_y + vertical_margin + mui->font_data.list.line_height + (int)mui->sublabel_gap + mui->font_data.hint.line_ascender;

      sublabel = materialui_sublabel_view(mui, entry,
            (int)((usable_width - (int)mui->sublabel_padding)
               / mui->font_data.hint.glyph_width));

      /* Draw sublabel string
       * > Note: We must allow text to be drawn off-screen
       *   if the current y position is negative, otherwise topmost
       *   entries with very long sublabels may get 'clipped' too
       *   early as they are scrolled upwards beyond the top edge
       *   of the screen */
      gfx_display_draw_text(mui->font_data.hint.font, sublabel,
            entry_x + entry_margin,
            sublabel_y,
            video_dims,
            (entry_selected || touch_feedback_active) ?
                  mui->colors.list_hint_text_highlighted : mui->colors.list_hint_text,
            TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
            draw_text_outside || (sublabel_y < 0));
   }
   else
   {
      /* If we don't have a sublabel, entry label is drawn
       * at the vertical centre of the current node */
      label_y      = entry_y + (node->layout.entry_height / 2.0f) + mui->font_data.list.line_centre_offset;
      value_icon_y = entry_y + (node->layout.entry_height / 2.0f) - (mui->icon_size / 2.0f);
   }

   /* Draw entry value */
   switch (entry_value_type)
   {
      case MUI_ENTRY_VALUE_TEXT:
         {
            uint32_t entry_value_color     = 0;
            unsigned entry_value_width_max = (usable_width / 2) - mui->margin;
            const char *draw_value;
            unsigned glyph_width           = mui->font_data.list.glyph_width;
            size_t entry_value_len         = utf8len(entry_value);
            size_t entry_value_len_max     =
                  (size_t)(entry_value_width_max / glyph_width);

            /* Apply ticker. The smooth ticker is not used for a value:
             * it reads the width back in pixels, which a right-aligned
             * value would then have to offset itself by, and the plain
             * ticker's character count is enough for a field this
             * narrow. */
            if (entry_value_len_max > 0)
               entry_value_len_max  = entry_value_len_max - 1;
            if (entry_value_len > entry_value_len_max)
               entry_value_len      = entry_value_len_max;

            mui->ticker.len         = entry_value_len;
            mui->ticker.str         = entry_value;

            materialui_entry_ticker(mui, &mui->ticker, entry, &draw_value);

            /* Get effective width of value string
             * > Approximate value - only the smooth ticker
             *   returns the actual width in pixels, and any
             *   platform too slow to run the smooth ticker
             *   won't appreciate the overheads of using
             *   font_driver_get_message_width() here... */
            entry_value_width = (entry_value_len + 1) * glyph_width;

            entry_value_color = (entry_selected || touch_feedback_active)
                  ? mui->colors.list_text_highlighted : mui->colors.list_text;

            /* Muted/disabled color for disabled values */
            if (     string_is_equal(draw_value, "null")
                  || string_is_equal(draw_value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF)))
               entry_value_color = mui->colors.disabled_text;
            if (entry->flags & MENU_ENTRY_FLAG_BASELINE_DIFFERS)
            {
               bool on = entry_selected || touch_feedback_active;
               entry_value_color = (menu_value_changed_tint(
                        &mui->changed_tint[on ? 1 : 0],
                        on ? mui->colors.list_text_highlighted
                           : mui->colors.list_text,
                        mui->changed_setting_color)
                     & 0xffffff00) | (entry_value_color & 0xff);
            }

            /* Draw value string */
            gfx_display_draw_text(mui->font_data.list.font, draw_value,
                  entry_x + node->layout.entry_width - (int)mui->margin
                        - (int)mui->landscape_optimization.entry_margin,
                  label_y,
                  video_dims,
                  entry_value_color,
                  TEXT_ALIGN_RIGHT, 1.0f, false, 0.0f, draw_text_outside);
         }
         break;
      case MUI_ENTRY_VALUE_CHECKMARK:
         {
            /* Draw checkmark */
            if (GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]))
               materialui_draw_icon(
                     userdata, p_disp,
                     video_dims,
                     mui->icon_size,
                     GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]),
                     entry_x + node->layout.entry_width - (int)mui->margin - (int)mui->landscape_optimization.entry_margin - (int)mui->icon_size,
                     value_icon_y,
                     0,
                     1,
                     mui->colors.list_switch_on,
                     mymat);

            entry_value_width = mui->icon_size;
         }
         break;
      default:
         entry_value_width = 0;
         break;
   }

   /* Draw entry label */
   if (entry_label && *entry_label)
   {
      int label_width = usable_width;
      const char *draw_text;

      label_width = (entry_value_width > 0) ?
            label_width - (int)(entry_value_width + mui->margin) : label_width;

      if (usable_width > 0)
      {
         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            mui->ticker_smooth.font        = mui->font_data.list.font;
            mui->ticker_smooth.selected    = entry_selected;
            mui->ticker_smooth.field_width = (unsigned)label_width;
            mui->ticker_smooth.src_str     = entry_label;

            materialui_entry_ticker_smooth(mui, &mui->ticker_smooth, entry, &draw_text);
         }
         else
         {
            mui->ticker.selected = entry_selected;
            mui->ticker.len      = (size_t)(usable_width / mui->font_data.list.glyph_width);
            mui->ticker.str      = entry_label;

            materialui_entry_ticker(mui, &mui->ticker, entry, &draw_text);
         }

         /* Draw text */
         gfx_display_draw_text(mui->font_data.list.font, draw_text,
               (int)mui->ticker_x_offset + entry_x + entry_margin,
               label_y,
               video_dims,
               (entry_selected || touch_feedback_active) ?
                     mui->colors.list_text_highlighted : mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
               draw_text_outside);
      }
   }

   /* Draw divider */
   if (draw_divider)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            (float)entry_x,
            (float)divider_y,
            VIDEO_SCALE_PACK((unsigned)node->layout.entry_width,
                  mui->entry_divider_width),
            video_dims,
            mui->colors.entry_divider,
            NULL);
}

static void (*materialui_render_menu_entry)(
      materialui_handle_t *mui,
      void *userdata,
      unsigned video_dims,
      materialui_node_t *node,
      struct menu_row_view *entry,
      const char *entry_label,
      bool entry_selected,
      bool touch_feedback_active,
      unsigned header_height,
      int x_offset, rarch_setting_t **dropdown_setting) = materialui_render_menu_entry_default;

/* ==============================
 * materialui_render_menu_entry() END
 * ============================== */

/* ==============================
 * materialui_render_selected_entry_aux() START
 * ============================== */

/* Draws any auxiliary items required for the
 * currently selected menu entry */

/* Used for 'desktop'-layout playlist displays.
 * Draws thumbnails + metadata for currently
 * selected item.
 * > MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP */
static void materialui_render_selected_entry_aux_playlist_desktop(
      materialui_handle_t *mui, void *userdata,
      unsigned video_dims,
      unsigned header_height, int x_offset,
      menu_rows_t *list, size_t selection, char *metadata_buf)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   math_matrix_4x4 *mymat;
   materialui_node_t *node = list && selection < list->size
         ? (materialui_node_t*)list->list[selection].userdata : NULL;
   float background_x      = (float)(x_offset + (int)mui->landscape_optimization.border_width);
   float background_y      = (float)header_height;
   /* Note: If landscape optimisations are enabled,
    * need to allow space for a second divider at
    * the left hand edge of the sidebar */
   int background_width    = mui->thumbnail_width_max + (mui->margin * 2) +
         (mui->entry_divider_width * (mui->landscape_optimization.enabled ?
               2 : 1));
   int background_height   = (int)video_height - (int)header_height -
         (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height;
   float thumbnail_x       = background_x + (float)mui->margin +
         (mui->landscape_optimization.enabled ? mui->entry_divider_width : 0);
   float thumbnail_y       = background_y + (float)mui->margin;
   gfx_display_t *p_disp   = disp_get_ptr();
   settings_t *settings    = config_get_ptr();

   /* Sanity check */
   if (   (background_width  <= 0)
       || (background_height <= 0))
      return;

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Draw sidebar background
    * > Surface */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         background_x,
         background_y,
         VIDEO_SCALE_PACK((unsigned)background_width,
               (unsigned)background_height),
         video_dims,
         mui->colors.side_bar_background,
         NULL);

   /* > Divider */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         background_x + (float)background_width - (float)mui->entry_divider_width,
         background_y,
         VIDEO_SCALE_PACK(mui->entry_divider_width,
               (unsigned)background_height),
         video_dims,
         mui->colors.entry_divider,
         NULL);

   /* > Additional divider */
   if (mui->landscape_optimization.enabled)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            background_x,
            background_y,
            VIDEO_SCALE_PACK(mui->entry_divider_width,
                  (unsigned)background_height),
            video_dims,
            mui->colors.entry_divider,
            NULL);

   /* Draw thumbnails */
   if (node && node->thumbnails)
   {
      gfx_thumbnail_t *primary_thumbnail   = &node->thumbnails->primary;
      gfx_thumbnail_t *secondary_thumbnail = &node->thumbnails->secondary;

      /* If we have not yet requested thumbnails
       * for the currently selected entry, keep
       * drawing thumbnails for the last 'valid'
       * entry instead (this ensures we always
       * display *something* in the sidebar
       * - leaving it blank is ugly...) */
      if (     mui->desktop_thumbnail_last_selection < list->size
            && (primary_thumbnail->status   == GFX_THUMBNAIL_STATUS_UNKNOWN)
            && (secondary_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN))
      {
         materialui_node_t *last_node = (materialui_node_t*)list->list[mui->desktop_thumbnail_last_selection].userdata;

         if (last_node && last_node->thumbnails)
         {
            primary_thumbnail   = &last_node->thumbnails->primary;
            secondary_thumbnail = &last_node->thumbnails->secondary;
         }
      }

      /* Draw primary */
      materialui_draw_thumbnail(
            mui,
            primary_thumbnail,
            settings,
            p_disp,
            userdata,
            video_dims,
            thumbnail_x,
            thumbnail_y,
            1.0f,
            mymat);

      /* Draw secondary */
      if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
         materialui_draw_thumbnail(
            mui,
            secondary_thumbnail,
            settings,
            p_disp,
            userdata,
            video_dims,
            thumbnail_x,
            thumbnail_y
            + (float)mui->thumbnail_height_max + (float)mui->margin,
            1.0f,
            mymat);
   }

   /* Draw status bar */
   if (mui->flags & MUI_FLAG_STATUSBAR_ENABLED)
   {
      float status_bar_x   = background_x;
      float status_bar_y   = (float)(video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height);
      int status_bar_width = (int)video_width - (int)(mui->landscape_optimization.border_width * 2) -
            (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims);
      int text_width       = status_bar_width - (int)(mui->margin * 2);

      /* Sanity check */
      if (status_bar_width <= 0)
         return;

      /* Status bar overlaps list entries
       * > Must flush list font before attempting
       *   to draw it */
      font_flush(video_dims, &mui->font_data.list);

      /* Background
       * > Surface */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            status_bar_x,
            status_bar_y,
            VIDEO_SCALE_PACK((unsigned)status_bar_width,
                  mui->status_bar.height),
            video_dims,
            mui->colors.status_bar_background,
            NULL);

      /* > Shadow
       *   (For symmetry, header and status bar
       *    shadows have the same height) */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            status_bar_x,
            status_bar_y,
            VIDEO_SCALE_PACK((unsigned)status_bar_width,
                  mui->header_shadow_height),
            video_dims,
            mui->colors.status_bar_shadow,
            NULL);

      /* Text */
      if ((text_width > 0) && *mui->status_bar.str)
      {
         bool draw_text_outside = (x_offset != 0);
         uint32_t text_color    = mui->colors.status_bar_text;
         float text_x           = 0.0f;
         const char *draw_text = metadata_buf;

         metadata_buf[0] = '\0';

         /* Set text opacity */
         text_color = (text_color & 0xFFFFFF00)
                    | (unsigned)((255.0f * mui->transition_alpha * mui->status_bar.alpha) + 0.5f);

         /* Apply ticker */
         if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
         {
            mui->ticker_smooth.font        = mui->font_data.hint.font;
            mui->ticker_smooth.selected    = true;
            mui->ticker_smooth.field_width = (unsigned)text_width;
            mui->ticker_smooth.src_str     = mui->status_bar.str;
            mui->ticker_smooth.dst_str     = metadata_buf;
            mui->ticker_smooth.dst_str_len = MENU_LABEL_MAX_LENGTH;

            /* If ticker is inactive, centre the text */
            if (!gfx_animation_ticker_smooth_view(&mui->ticker_smooth, &draw_text))
               text_x = (float)(text_width - mui->ticker_str_width) / 2.0f;
         }
         else
         {
            mui->ticker.selected = true;
            mui->ticker.s        = metadata_buf;
            mui->ticker.s_len    = MENU_LABEL_MAX_LENGTH;
            mui->ticker.len      = (size_t)(text_width / mui->font_data.hint.glyph_width);
            mui->ticker.str      = mui->status_bar.str;

            /* If ticker is inactive, centre the text */
            if (!gfx_animation_ticker_view(&mui->ticker, &draw_text))
            {
               int str_width = (int)(utf8len(draw_text) *
                     mui->font_data.hint.glyph_width);

               text_x = (float)(text_width - str_width) / 2.0f;
            }
         }

         text_x += (float)mui->ticker_x_offset + status_bar_x + (float)mui->margin;

         /* Draw metadata string */
         gfx_display_draw_text(mui->font_data.hint.font, draw_text,
               text_x,
               status_bar_y + ((float)mui->status_bar.height * 0.5f) +
                     (float)mui->font_data.hint.line_centre_offset,
               video_dims,
               text_color,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f,
               draw_text_outside);
      }
   }
}

/* Whether the selected row shows a save state thumbnail: the State
 * Slot, Save State and Load State rows, or a slot dropdown's row.
 * Asked while drawing, so the row's label is read in place. */
static bool materialui_selection_has_savestate(void)
{
   bool slot_dropdown;
   return menu_savestate_row_slot(menu_state_get_ptr()->selection_ptr,
         0, &slot_dropdown) != MENU_SAVESTATE_ROW_NONE;
}

/* Whether the selected row is a slot dropdown's */
static bool materialui_is_savestate_slot(materialui_handle_t *mui)
{
   bool slot_dropdown;
   menu_savestate_row_slot(menu_state_get_ptr()->selection_ptr,
         0, &slot_dropdown);
   return slot_dropdown;
}

/* Used for savestate layout list displays.
 * Draws thumbnails + metadata for currently
 * selected item.
 * > MUI_LIST_VIEW_SAVESTATE */
static void materialui_render_selected_entry_aux_savestate_list(
      materialui_handle_t *mui, void *userdata,
      unsigned video_dims,
      unsigned header_height, int x_offset,
      menu_rows_t *list, size_t selection, char *metadata_buf)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   math_matrix_4x4 *mymat;
   materialui_node_t *node = (materialui_node_t*)list->list[selection].userdata;
   float background_x      = (float)(x_offset + (int)mui->landscape_optimization.border_width) + node->layout.entry_width;
   float background_y      = (float)header_height;
   /* Note: If landscape optimisations are enabled,
    * need to allow space for a second divider at
    * the left hand edge of the sidebar */
   int background_width    = mui->thumbnail_width_max + (mui->margin * 2) +
         (mui->entry_divider_width * (mui->landscape_optimization.enabled ?
               2 : 1));
   int background_height   = (int)video_height - (int)header_height -
         (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height;
   float thumbnail_x       = background_x + (float)mui->margin +
         (mui->landscape_optimization.enabled ? mui->entry_divider_width : 0);
   float thumbnail_y       = background_y + (background_height - mui->thumbnail_height_max) / 2;
   gfx_display_t *p_disp   = disp_get_ptr();
   settings_t *settings    = config_get_ptr();

   (void)metadata_buf;

   /* Portrait moves thumbnail to bottom and full width */
   if (mui->flags & MUI_FLAG_IS_PORTRAIT)
   {
      background_x      = (float)(x_offset + (int)mui->landscape_optimization.border_width);
      background_y      = video_height - mui->thumbnail_height_max - (mui->margin * 2) -
            (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height;
      background_width  = video_width;
      background_height = mui->thumbnail_height_max + (mui->margin * 2);
      thumbnail_x       = background_x + (background_width - mui->thumbnail_width_max) / 2;
      thumbnail_y       = background_y + (float)mui->margin;
   }

   /* Sanity check */
   if (   (background_width  <= 0)
       || (background_height <= 0))
      return;

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Draw sidebar background
    * > Surface */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         background_x,
         background_y,
         VIDEO_SCALE_PACK((unsigned)background_width,
               (unsigned)background_height),
         video_dims,
         mui->colors.side_bar_background,
         NULL);

   /* > Divider */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         background_x + (float)background_width - (float)mui->entry_divider_width,
         background_y,
         VIDEO_SCALE_PACK(mui->entry_divider_width,
               (unsigned)background_height),
         video_dims,
         mui->colors.entry_divider,
         NULL);

   /* > Additional divider */
   if (mui->landscape_optimization.enabled)
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            background_x,
            background_y,
            VIDEO_SCALE_PACK(mui->entry_divider_width,
                  (unsigned)background_height),
            video_dims,
            mui->colors.entry_divider,
            NULL);

   /* Draw thumbnails */
   if (node)
   {
      gfx_thumbnail_t *thumbnail = &mui->thumbnails.savestate;

      if (!materialui_selection_has_savestate())
         return;

      /* Draw primary */
      materialui_draw_thumbnail(
            mui,
            thumbnail,
            settings,
            p_disp,
            userdata,
            video_dims,
            thumbnail_x,
            thumbnail_y,
            1.0f,
            mymat);
   }
}

static void (*materialui_render_selected_entry_aux)(
      materialui_handle_t *mui, void *userdata,
      unsigned video_dims,
      unsigned header_height, int x_offset,
      menu_rows_t *list, size_t selection, char *metadata_buf) = NULL;

/* ==============================
 * materialui_render_selected_entry_aux() END
 * ============================== */

/* Draws current menu list */
static void materialui_render_browser_pane(materialui_handle_t *mui,
      void *userdata, unsigned dims, unsigned header, int offset,
      const struct menu_row *item, char *label)
{
   unsigned width = mui->browser_pane_width;
   unsigned bottom = VIDEO_SCALE_H(dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims);
   unsigned pad = mui->margin;
   unsigned line = mui->font_data.list.line_height;
   unsigned height;
   int x = offset + (int)VIDEO_SCALE_W(dims)
      - (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims) - (int)width;
   gfx_display_t *disp = disp_get_ptr();
   if (bottom <= header + 3 * pad + line || width <= 2 * pad)
      return;
   height = bottom - header - 3 * pad - line;
   gfx_display_draw_quad(disp, userdata, dims, x, header,
         VIDEO_SCALE_PACK(width, bottom - header), dims,
         mui->colors.side_bar_background, NULL);
   gfx_display_draw_quad(disp, userdata, dims, x, header,
         VIDEO_SCALE_PACK(mui->entry_divider_width, bottom - header), dims,
         mui->colors.entry_divider, NULL);
   if (mui->browser_preview && mui->browser_thumbnail->texture)
      gfx_thumbnail_draw(userdata, dims, mui->browser_thumbnail,
            x + (int)pad, header + pad, VIDEO_SCALE_PACK(width - 2 * pad, height),
            GFX_THUMBNAIL_ALIGN_CENTRE, mui->transition_alpha, 1.0f, NULL);
   else if (mui->browser_preview
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING
         && (item->type == FILE_TYPE_IMAGEVIEWER || item->type == FILE_TYPE_IMAGE)
         && mui->font_data.hint.glyph_width > 0)
   {
      const char *caption;
      mui->ticker.selected = false;
      mui->ticker.s = label;
      mui->ticker.s_len = MENU_LABEL_MAX_LENGTH;
      mui->ticker.len = (width - 2 * pad) / mui->font_data.hint.glyph_width;
      mui->ticker.str = msg_hash_to_str(MSG_UNABLE_TO_DISPLAY_IMAGE);
      gfx_animation_ticker_view(&mui->ticker, &caption);
      gfx_display_draw_text(mui->font_data.hint.font, caption,
            x + (int)width / 2, header + pad + height / 2
               + mui->font_data.hint.line_centre_offset,
            dims, mui->colors.list_text, TEXT_ALIGN_CENTER, 1.0f, false, 0.0f, offset != 0);
   }
   else
   {
      materialui_node_t *node = (materialui_node_t*)item->userdata;
      if (node && node->layout.icon_type == MUI_ICON_TYPE_INTERNAL)
      {
         math_matrix_4x4 *mat = gfx_display_icon_mvp(disp, userdata);
         materialui_draw_icon(userdata, disp, dims, mui->icon_size,
               GFX_SURFACE_HANDLE(mui->textures.list[node->layout.icon_texture_index]),
               x + (int)(width - mui->icon_size) / 2,
               header + pad + (int)(height - mui->icon_size) / 2,
               0, 1, mui->colors.list_icon, mat);
      }
   }
   if (!string_is_empty(item->path) && mui->font_data.list.glyph_width > 0)
   {
      const char *draw_text;
      mui->ticker.selected = false;
      mui->ticker.s = label;
      mui->ticker.s_len = MENU_LABEL_MAX_LENGTH;
      mui->ticker.len = (width - 2 * pad) / mui->font_data.list.glyph_width;
      mui->ticker.str = item->path;
      gfx_animation_ticker_view(&mui->ticker, &draw_text);
      gfx_display_draw_text(mui->font_data.list.font, draw_text,
            x + (int)width / 2, bottom - pad - line / 2
               + mui->font_data.list.line_centre_offset,
            dims, mui->colors.list_text, TEXT_ALIGN_CENTER, 1.0f, false, 0.0f, offset != 0);
   }
}

static void materialui_scroll_indicator(materialui_handle_t *mui, gfx_display_t *disp,
      void *userdata, unsigned dims, int right, int y, unsigned width,
      unsigned height, bool dragging, bool moving)
{
   unsigned side = dragging ? width + width / 2
         : moving ? width : MAX(1U, width * 2 / 3);
   materialui_draw_indicator(mui, disp, userdata, dims, right - (int)side, y,
         side, height, MIN(side, height) * MUI_CORNER / MUI_MASK_SIZE,
         dragging ? mui->colors.nav_bar_icon_active : mui->colors.scrollbar);
}

static void materialui_tile_scrollbar(void *userdata, video_frame_info_t *info,
      int right, int y, unsigned width, unsigned height, bool dragging, bool moving)
{
   materialui_scroll_indicator((materialui_handle_t*)userdata, disp_get_ptr(),
         info->userdata, info->dims, right, y, width, height, dragging, moving);
}

static unsigned materialui_empty_message_icon(const menu_rows_t *list)
{
   const menu_file_list_cbs_t *cbs;
   if (!list || list->size != 1 || !list->list)
      return MUI_TEXTURE_LAST;
   cbs = (const menu_file_list_cbs_t*)list->list[0].actiondata;
   if (cbs)
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_NO_FAVORITES_AVAILABLE:
            return MUI_TEXTURE_ADD_TO_FAVORITES;
         case MENU_ENUM_LABEL_NO_IMAGES_AVAILABLE:
            return MUI_TEXTURE_IMAGE;
         case MENU_ENUM_LABEL_NO_VIDEOS_AVAILABLE:
            return MUI_TEXTURE_VIDEO;
         case MENU_ENUM_LABEL_NO_MUSIC_AVAILABLE:
            return MUI_TEXTURE_MUSIC;
         case MENU_ENUM_LABEL_NO_SHADER_PARAMETERS:
            return MUI_TEXTURE_SHADERS;
         default:
            break;
      }
   return MUI_TEXTURE_LAST;
}

static void materialui_render_empty_message(materialui_handle_t *mui,
      gfx_display_t *p_disp, void *userdata, unsigned video_dims,
      unsigned header_height, int x_offset, int row_offset,
      unsigned texture, const char *message)
{
   int width = (int)VIDEO_SCALE_W(video_dims)
         - VIDEO_SCALE_W(mui->nav_bar_layout_dims) - (int)mui->browser_pane_width;
   int center = x_offset + width / 2;
   int top = (int)header_height + row_offset;
   int bottom = (int)VIDEO_SCALE_H(video_dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims);
   int icon = mui->icon_size;
   int line = mui->font_data.list.line_height;
   int gap = mui->margin;
   int label_y = top + (bottom - top) / 2;
   if (bottom - top < line)
      return;
   if (bottom - top >= icon + gap + line)
   {
      int icon_y = top + (bottom - top - icon - gap - line) / 2;
      math_matrix_4x4 *mat = gfx_display_icon_mvp(p_disp, userdata);
      materialui_draw_icon(userdata, p_disp, video_dims, icon,
            GFX_SURFACE_HANDLE(mui->textures.list[texture]),
            center - icon / 2, icon_y, 0, 1, mui->colors.list_icon, mat);
      label_y = icon_y + icon + gap + line / 2;
   }
   gfx_display_draw_text(mui->font_data.list.font, message, center,
         label_y + mui->font_data.list.line_centre_offset, video_dims,
         mui->colors.list_text, TEXT_ALIGN_CENTER, 1.0f, false, 0.0f, x_offset != 0);
}

MUI_NOINLINE static void materialui_render_menu_list(
      materialui_handle_t *mui, gfx_display_t *p_disp,
      void *userdata, size_t selection,
      unsigned video_dims, uint32_t menu_flags,
      int x_offset)
{
   struct menu_row_view entry;
   rarch_setting_t *dropdown_setting = NULL;
   size_t i;
   struct menu_state *menu_st  = menu_state_get_ptr();
   menu_list_t *menu_list      = menu_st->entries.list;
   menu_input_t *menu_input    = &menu_st->input_state;
   menu_rows_t *list           = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end          = list ? list->size : 0;
   unsigned header_height      = p_disp->header_height;
   bool touch_feedback_enabled =
            (!(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))
         && (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
         && (mui->touch_feedback_alpha >= 0.5f
               || materialui_setting_pressed(mui, menu_st->selection_ptr))
         && (mui->touch_feedback_selection == menu_input->ptr);
   bool entry_value_enabled    =
            (mui->list_view_type == MUI_LIST_VIEW_DEFAULT)
         || (mui->list_view_type == MUI_LIST_VIEW_SAVESTATE);
   bool browser_list = mui->list_view_type == MUI_LIST_VIEW_DEFAULT
         && list && (list->browser_sortable || list->browser_preview);
   /* Use the frame snapshot before running any sublabel callbacks. */
   bool selected_only = (menu_flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY) != 0;
   bool entry_sublabel_enabled =
            (menu_flags & VIDEO_MENU_FLAG_SHOW_SUBLABELS)
         && (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON)
         && (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP);
   if (!list)
      return;

   if (list->browser_status)
      materialui_render_empty_message(mui, p_disp, userdata, video_dims,
            header_height, x_offset, entries_end ? (int)(mui->content_height - mui->scroll_y) : 0,
            list->browser_status == MENU_ENUM_LABEL_VALUE_NO_CORES_AVAILABLE
               ? MUI_TEXTURE_CORES : MUI_TEXTURE_FOLDER,
            msg_hash_to_str((enum msg_hash_enums)list->browser_status));

   /* The list can shrink after the visible range was computed. */
   for (i = mui->first_onscreen_entry; i < entries_end && i <= mui->last_onscreen_entry; i++)
   {
      bool entry_selected        = (selection == i);
      bool touch_feedback_active = touch_feedback_enabled && (mui->touch_feedback_selection == i);
      materialui_node_t *node    = (materialui_node_t*)list->list[i].userdata;
      const char *entry_path;

      /* Sanity check */
      if (!node)
         break;

      /* Get current entry */
      MENU_ENTRY_INITIALIZE(entry);

      /* Titles use the rich label or path. Only contentless core
       * icons need the internal ID. */
      entry.rich_label = mui->row_title;
      entry.path_buffer = mui->row_fields.path;
      entry.value_buffer = mui->row_fields.value;
      if (node->layout.icon_type == MUI_ICON_TYPE_MENU_CONTENTLESS_CORE)
         entry.flags |= MENU_ENTRY_FLAG_LABEL_ENABLED;
      if (entry_value_enabled
            && !(browser_list && menu_entry_has_browser_badge(list, i)))
         entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED
                      | MENU_ENTRY_FLAG_BASELINE_ENABLED;
      if (entry_sublabel_enabled && (!selected_only || entry_selected))
         entry.sublabel_buffer = mui->row_sublabel;

      entry_path = menu_entry_get_draw(&entry, i, list);

      /* Render entry: label, value + associated icons */
      materialui_render_menu_entry(
            mui,
            userdata,
            video_dims,
            node,
            &entry,
            *entry.rich_label ? entry.rich_label : entry_path,
            entry_selected,
            touch_feedback_active,
            header_height,
            x_offset, &dropdown_setting);
   }

   /* Both panes can reuse the ticker buffer once all rows have been drawn. */
   if (mui->browser_pane_width && selection < list->size
         && !(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      materialui_render_browser_pane(mui, userdata, video_dims,
            header_height, x_offset, &list->list[selection], mui->row_text);
   else if (materialui_render_selected_entry_aux && selection < list->size)
      materialui_render_selected_entry_aux(
            mui, userdata,
            video_dims,
            header_height, x_offset,
            list, selection, mui->row_text);

   /* Draw scrollbar */
   if (mui->flags & MUI_FLAG_SCROLLBAR_ACTIVE)
   {
      bool dragging = (mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED) != 0;
      bool moving = (mui->flags & (MUI_FLAG_SCROLL_ANIMATION_ACTIVE |
            MUI_FLAG_OVERSCROLL_ACTIVE)) || mui->pointer.y_accel != 0.0f ||
            (!mui->pointer_outside_list && (mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED));
      materialui_scroll_indicator(mui, p_disp, userdata, video_dims,
            mui->scrollbar.x + mui->scrollbar.width, mui->scrollbar.y,
            mui->scrollbar.width, mui->scrollbar.height, dragging, moving);
   }
}

static size_t materialui_list_get_size(void *data, enum menu_list_type type)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;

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
      case MENU_LIST_TABS:
         if (mui)
            return mui->nav_bar.num_menu_tabs;
         break;
      default:
         break;
   }

   return 0;
}

MUI_NOINLINE static void materialui_render_background(
      materialui_handle_t *mui,
      uintptr_t tex_bg,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      bool libretro_running,
      float menu_wallpaper_opacity,
      float menu_framebuffer_opacity)
{
   gfx_display_ctx_draw_t draw;
   bool add_opacity       = false;
   float opacity_override = 1.0f;
   float draw_color[16]   = {
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f
   };
   gfx_display_ctx_driver_t *dispctx = p_disp->dispctx;

   /* Configure draw object */
   draw.pos                   = VIDEO_POS_PACK(0, 0);
   draw.dims                  = video_dims;
   draw.coords                = NULL;
   draw.matrix_data           = NULL;
   draw.vertex                = NULL;
   draw.tex_coord             = NULL;
   draw.vertex_count          = 4;
   draw.pipeline_id           = 0;
   draw.effect                = NULL;
   draw.backend_data          = NULL;
   draw.color                 = draw_color;
   draw.texture               = 0;

   if (tex_bg && !libretro_running)
   {
      draw.texture = tex_bg;

      /* We are showing a wallpaper - set opacity
       * override to menu_wallpaper_opacity */
      add_opacity      = true;
      opacity_override = menu_wallpaper_opacity;
   }
   else
   {
      /* Copy 'list_background' colour to draw colour */
      memcpy(draw_color, mui->colors.list_background, sizeof(draw_color));

      /* We are not showing a wallpaper - if content
       * is running, set opacity override to
       * menu_framebuffer_opacity */
      if (libretro_running)
      {
         add_opacity      = true;
         opacity_override = menu_framebuffer_opacity;
      }
   }

   /* Draw background */
   if (dispctx)
   {
      struct video_coords coords;
      gfx_display_blend_begin(dispctx, userdata);
      gfx_display_draw_bg(p_disp, &draw, &coords, userdata,
            add_opacity, opacity_override);
      if (dispctx->draw)
         if (VIDEO_SCALE_H(draw.dims) > 0 && VIDEO_SCALE_W(draw.dims) > 0)
            gfx_display_draw(dispctx, &draw, userdata,
                  video_dims);
      gfx_display_blend_end(dispctx, userdata);
   }
}

MUI_NOINLINE static void materialui_render_landscape_border(
      materialui_handle_t *mui,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned video_dims,
      unsigned header_height, int x_offset)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   if (mui->landscape_optimization.enabled)
   {
      unsigned border_height = materialui_body_height(mui, video_height, header_height);
      int left_x             = x_offset;
      int right_x            = x_offset + (int)video_width -
            (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims) -
            (int)mui->landscape_optimization.border_width;
      int y                  = (int)header_height;

      if (!border_height || !mui->landscape_optimization.border_width)
         return;

      /* Draw left border */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            left_x,
            y,
            VIDEO_SCALE_PACK(mui->landscape_optimization.border_width,
                  border_height),
            video_dims,
            mui->colors.landscape_border_shadow_left,
            NULL);

      /* Draw right border */
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_dims,
            right_x,
            y,
            VIDEO_SCALE_PACK(mui->landscape_optimization.border_width,
                  border_height),
            video_dims,
            mui->colors.landscape_border_shadow_right,
            NULL);
   }
}

static void materialui_draw_indicator_internal(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned height, unsigned radius, float *color,
      bool manage_blend, math_matrix_4x4 *mat)
{
   uintptr_t texture = GFX_SURFACE_HANDLE(mui->textures.selection);
   unsigned scale = 1;
   /* Avoid magnifying the small mask or heavily minifying the large
    * one on controls just above the native corner radius. */
   if (radius >= 27 && GFX_SURFACE_HANDLE(mui->textures.selection_large))
   {
      texture = GFX_SURFACE_HANDLE(mui->textures.selection_large);
      scale = MUI_LARGE_MASK_SCALE;
   }
   else if (radius > MUI_CORNER && GFX_SURFACE_HANDLE(mui->textures.selection_medium))
   {
      texture = GFX_SURFACE_HANDLE(mui->textures.selection_medium);
      scale = MUI_MEDIUM_MASK_SCALE;
   }
   if (!texture || !radius || !disp->dispctx)
   {
      gfx_display_draw_quad(disp, userdata, dims, x, y,
            VIDEO_SCALE_PACK(width, height), dims, color, NULL);
      return;
   }
   if (!mat)
      mat = gfx_display_icon_mvp(disp, userdata);
   manage_blend = manage_blend && !disp->blend_on;
   if (manage_blend)
      gfx_display_blend_begin(disp->dispctx, userdata);
   gfx_display_draw_texture_slice(disp, userdata, dims, x, y + (int)radius,
         VIDEO_SCALE_PACK(MUI_MASK_SIZE * scale, MUI_MASK_SIZE * scale),
         VIDEO_SCALE_PACK(width, height), dims, color, MUI_CORNER * scale,
         (float)radius / (MUI_CORNER * scale), texture, mat);
   if (manage_blend)
      gfx_display_blend_end(disp->dispctx, userdata);
}

static void materialui_draw_indicator(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned height, unsigned radius, float *color)
{
   materialui_draw_indicator_internal(mui, disp, userdata, dims,
         x, y, width, height, radius, color, true, NULL);
}

static void materialui_grid_rounded(void *data, gfx_display_t *disp,
      void *userdata, unsigned dims, int x, int y, unsigned w, unsigned h,
      unsigned radius, float *color)
{
   materialui_draw_indicator((materialui_handle_t*)data, disp, userdata,
         dims, x, y, w, h, radius, color);
}

static uintptr_t materialui_tile_icon(void *data, unsigned type)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;
   unsigned icon;
   switch (type)
   {
      case FILE_TYPE_PARENT_DIRECTORY: icon = MUI_TEXTURE_PARENT_DIRECTORY; break;
      case FILE_TYPE_DIRECTORY:        icon = MUI_TEXTURE_FOLDER; break;
      case FILE_TYPE_CARCHIVE:         icon = MUI_TEXTURE_ARCHIVE; break;
      case FILE_TYPE_MUSIC:            icon = MUI_TEXTURE_MUSIC; break;
      case FILE_TYPE_MOVIE:            icon = MUI_TEXTURE_VIDEO; break;
      case FILE_TYPE_IMAGE:            icon = MUI_TEXTURE_IMAGE; break;
      default:                         icon = MUI_TEXTURE_FILE; break;
   }
   return GFX_SURFACE_HANDLE(mui->textures.list[icon]);
}

static void materialui_tile_highlight(void *data, video_frame_info_t *info,
      int x, int y, unsigned width, unsigned height, unsigned radius, unsigned rgb)
{
   float color[16];
   hex32_to_rgba_normalized(rgb, color, 1.0f);
   /* The tile viewport already owns the blend state. */
   materialui_draw_indicator_internal((materialui_handle_t*)data, disp_get_ptr(),
         info->userdata, info->dims, x, y, width, height, radius, color, false, NULL);
}

static void materialui_settings_surfaces(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      const menu_rows_t *list, int x_offset)
{
   size_t i = mui->first_onscreen_entry;
   size_t limit = mui->last_onscreen_entry < list->size
         ? mui->last_onscreen_entry + 1 : list->size;
   menu_settings_span_t span = {0};
   int inset = mui->margin / 4;
   float tint[16];
   hex32_to_rgba_normalized(mui->colors.list_text >> 8, tint,
         0.065f * mui->transition_alpha);
   while (i < limit)
   {
      const materialui_node_t *first, *last;
      int width, height;

      menu_settings_group_span(list, mui->first_onscreen_entry, limit, i, &span);
      /* Extend clipped corners by one row behind the header or footer. */
      first = (const materialui_node_t*)list->list[i - span.above].userdata;
      last  = (const materialui_node_t*)list->list[span.end - 1 + span.below].userdata;
      i = span.end;
      if (!first || !last)
         continue;
      width  = (int)first->layout.entry_width - 2 * inset;
      height = (int)(last->layout.y + last->layout.entry_height - first->layout.y) - 2 * inset;
      if (width > 0 && height > 0)
         materialui_draw_indicator(mui, disp, userdata, dims,
               x_offset + (int)first->layout.x + inset,
               (int)(disp->header_height - mui->scroll_y + first->layout.y) + inset,
               width, height, mui->margin * 5 / 4, tint);
   }
}

static void materialui_render_selection_highlight(
      materialui_handle_t *mui,
      gfx_display_t *p_disp, void *userdata,
      unsigned video_dims,
      unsigned header_height, int x_offset,
      size_t selection, bool grouped, float *highlight_color,
      float *shadow_top_colour, float *shadow_bottom_colour)
{
   /* Only draw highlight if selection is onscreen */
   if (mui->popup.rows ? selection < mui->popup.count : materialui_entry_onscreen(mui, selection))
   {
      int highlight_x;
      int highlight_y;
      int highlight_width;
      int highlight_height;
      const materialui_row_layout_t *layout;
      if (mui->popup.rows)
         layout = &mui->popup.rows[selection].node;
      else
      {
         menu_list_t *menu_list = menu_state_get_ptr()->entries.list;
         menu_rows_t *list = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
         if (!list || selection >= list->size || !list->list[selection].userdata)
            return;
         layout = &((materialui_node_t*)list->list[selection].userdata)->layout;
      }

      /* Now we have a valid node, can determine
       * highlight position and size...
       * > Note: We round x/y position down and add 1 to
       *   the height in order to avoid obvious 'seams'
       *   when entries have dividers (rounding errors
       *   would otherwise cause 1px vertical gaps) */
      highlight_x      = (int)(x_offset + layout->x);
      highlight_width  = (int)(layout->entry_width + 0.5f);
      highlight_y      = (int)((float)header_height - mui->scroll_y + layout->y);
      highlight_height = (int)(layout->entry_height + 1.5f);

      /* Inset the paint only. The whole row remains a touch target. */
      if ((grouped || !(mui->flags & MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW))
            && highlight_width > (int)mui->margin && highlight_height > (int)mui->margin)
      {
         int inset = (int)mui->margin / (grouped ? 2 : 4);
         int vertical = grouped ? inset * 3 / 4 : inset / 2;
         materialui_draw_indicator(mui, p_disp, userdata, video_dims,
               highlight_x + inset, highlight_y + vertical,
               highlight_width - 2 * inset, highlight_height - 2 * vertical,
               mui->margin * 3 / 4, highlight_color);
         if (grouped && highlight_color == mui->colors.list_highlighted_background)
         {
            float ink[16];
            hex32_to_rgba_normalized(mui->colors.list_text_highlighted >> 8,
                  ink, mui->transition_alpha);
            if (!mui->popup.rows && materialui_setting_pressed(mui, selection))
            {
               gfx_display_set_alpha(ink, 0.10f * mui->transition_alpha);
               materialui_draw_indicator(mui, p_disp, userdata, video_dims,
                     highlight_x + inset, highlight_y + vertical,
                     highlight_width - 2 * inset, highlight_height - 2 * vertical,
                     mui->margin * 3 / 4, ink);
               gfx_display_set_alpha(ink, mui->transition_alpha);
            }
            materialui_draw_indicator(mui, p_disp, userdata, video_dims,
                  highlight_x + inset + mui->margin / 4,
                  highlight_y + highlight_height / 4, MAX(2U, mui->margin / 8),
                  highlight_height / 2, mui->margin / 16, ink);
         }
         return;
      }
      gfx_display_draw_quad(p_disp, userdata, video_dims, highlight_x, highlight_y,
            VIDEO_SCALE_PACK((unsigned)highlight_width, (unsigned)highlight_height),
            video_dims, highlight_color, NULL);

      /* Draw shadow, if required */
      if (shadow_top_colour && (mui->flags & MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW))
      {
         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               highlight_x,
               highlight_y,
               VIDEO_SCALE_PACK((unsigned)highlight_width,
                     mui->selection_marker_shadow_height),
               video_dims,
               shadow_top_colour,
               NULL);

         gfx_display_draw_quad(
               p_disp,
               userdata,
               video_dims,
               highlight_x,
               highlight_y + highlight_height -
                     (int)mui->selection_marker_shadow_height,
               VIDEO_SCALE_PACK((unsigned)highlight_width,
                     mui->selection_marker_shadow_height),
               video_dims,
               shadow_bottom_colour,
               NULL);
      }
   }
}

MUI_NOINLINE static void materialui_render_entry_touch_feedback(
      materialui_handle_t *mui,
      gfx_display_t *p_disp, void *userdata,
      menu_input_t *menu_input, const menu_rows_t *list,
      unsigned video_dims,
      unsigned header_height, int x_offset,
      size_t current_selection, bool grouped)
{
   uint32_t pointer_target = materialui_pointer_target(mui);
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   /* Check whether pointer is currently
    * held and stationary */
   bool pointer_active =
         (    (!(mui->flags & MUI_FLAG_SCROLLBAR_DRAGGED))
          &&  (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
          &&    (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
          &&  (!(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)));

   /* Sorting can put another entry at the same index mid-fade.
    * Discard stale feedback before drawing the background or text. */
   if (mui->touch_feedback_selection == UINT_MAX
         || (!pointer_active && mui->touch_feedback_alpha <= 0.0f))
      return;
   if (!list || mui->touch_feedback_selection >= list->size
         || (uintptr_t)list->list[mui->touch_feedback_selection].userdata
               != mui->touch_feedback_node)
   {
      materialui_clear_touch_feedback(mui);
      return;
   }

   /* If pointer is held and stationary, need to check
    * that current pointer selection is valid
    * i.e. user may be touching the header/navigation bar,
    * or pointer may no longer be held above the entry
    * currently selected for feedback animations */
   if (pointer_active)
      pointer_active =
         (mui->touch_feedback_selection == menu_input->ptr)
         && ((unsigned)VIDEO_POS_X(pointer_target) >  mui->landscape_optimization.border_width)
         && ((unsigned)VIDEO_POS_X(pointer_target) < video_width - mui->browser_pane_width
               - mui->landscape_optimization.border_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims))
         && ((unsigned)VIDEO_POS_Y(pointer_target) >= header_height)
         && ((unsigned)VIDEO_POS_Y(pointer_target) < video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height);

   /* Touch feedback highlight fades in when pointer
    * is held stationary on a menu entry */
   if (pointer_active)
   {
      /* If pointer is held on currently selected item,
       * background highlight is already drawn
       * > Feedback animation is over, so reset
       *   alpha value and draw nothing */
      if (mui->touch_feedback_selection == current_selection)
      {
         mui->touch_feedback_alpha = 0.0f;
         return;
      }

      /* Update highlight opacity */
      mui->touch_feedback_alpha    = (float)mui->pointer.press_duration
         / (1000.0f * MUI_ANIM_DURATION_TOUCH_IN);
      if (mui->touch_feedback_alpha > 1.0f)
         mui->touch_feedback_alpha = 1.0f;
   }
   /* If pointer has moved, or has been released, any
    * unfinished feedback highlight animation must
    * fade out */
   else if (mui->touch_feedback_alpha > 0.0f)
   {
      gfx_animation_t *p_anim      = anim_get_ptr();
      mui->touch_feedback_alpha   -= p_anim->delta_time
         / MUI_ANIM_DURATION_TOUCH_OUT;
      if (mui->touch_feedback_alpha < 0.0f)
         mui->touch_feedback_alpha = 0.0f;
   }

   /* If alpha value is greater than zero, draw
    * touch feedback highlight */
   if (mui->touch_feedback_alpha > 0.0f)
   {
      float highlight_color[16];
      float shadow_top_color[16];
      float shadow_bottom_color[16];

      /* Set highlight colour */
      memcpy(highlight_color, mui->colors.list_highlighted_background,
            sizeof(highlight_color));
      gfx_display_set_alpha(highlight_color,
            mui->transition_alpha * mui->touch_feedback_alpha);

      /* Set shadow colour (if required) */
      if (mui->flags & MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW)
      {
         float selection_marker_shadow_alpha =
               mui->colors.selection_marker_shadow_opacity *
                     mui->transition_alpha * mui->touch_feedback_alpha;

         memcpy(shadow_top_color, mui->colors.selection_marker_shadow_top,
               sizeof(shadow_top_color));
         shadow_top_color[11]   = selection_marker_shadow_alpha;
         shadow_top_color[15]   = selection_marker_shadow_alpha;

         memcpy(shadow_bottom_color, mui->colors.selection_marker_shadow_bottom,
               sizeof(shadow_bottom_color));
         shadow_bottom_color[3] = selection_marker_shadow_alpha;
         shadow_bottom_color[7] = selection_marker_shadow_alpha;
      }

      /* Draw highlight */
      materialui_render_selection_highlight(
            mui, p_disp, userdata, video_dims,
            header_height, x_offset,
            mui->touch_feedback_selection, grouped,
            highlight_color,
            shadow_top_color, shadow_bottom_color);
   }
}

static bool materialui_header_action_highlighted(const materialui_handle_t *mui, int x)
{
   uint32_t pointer_target = materialui_pointer_target(mui);
   int y = mui->sys_bar_height;
   int size = mui->icon_size;
   bool pressed = (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED) != 0;

   /* A press that reveals the viewer header belongs to the media. */
   if (pressed && (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && !mui->viewer_back_pressed)
      return false;

   return mui->pointer.type != MENU_POINTER_DISABLED
         && (pressed || (mui->pointer.type == MENU_POINTER_MOUSE
               && !mui->suppress_viewer_return_hover))
         && !(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
         && VIDEO_POS_X(pointer_target) >= x
         && VIDEO_POS_X(pointer_target) < x + size
         && VIDEO_POS_Y(pointer_target) >= y
         && VIDEO_POS_Y(pointer_target) < y + size;
}

static void materialui_draw_header_action(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims, uintptr_t texture,
      int x, math_matrix_4x4 *mat)
{
   int y = mui->sys_bar_height;
   int size = mui->icon_size;
   bool pressed = (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED) != 0;

   if (materialui_header_action_highlighted(mui, x))
   {
      float color[16];
      int inset = size / 12;
      int side = size - 2 * inset;
      memcpy(color, mui->colors.header_icon, sizeof(color));
      gfx_display_set_alpha(color, pressed ? 0.18f : 0.10f);
      materialui_draw_indicator(mui, disp, userdata, dims,
            x + inset, y + inset, side, side,
            side * MUI_CORNER / MUI_MASK_SIZE, color);
   }

   materialui_draw_icon(userdata, disp, dims, size, texture, x, y,
         0, 1, mui->colors.header_icon, mat);
}

/* Fullscreen input goes to the viewer. Keep list actions out of
 * its title bar and give the filename the remaining space. */
static bool materialui_header_has_search(const materialui_handle_t *mui)
{
   return !(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
      && ((mui->flags & (MUI_FLAG_IS_PLAYLIST | MUI_FLAG_IS_FILE_LIST
                     | MUI_FLAG_IS_CORE_UPDATER_LIST))
            || ((mui->settings_page || mui->popup.rows) && !config_get_ptr()->bools.menu_disable_search_button));
}

/* Return the length to measure, or zero when the width is still valid. */
static size_t materialui_update_battery_text(materialui_sys_bar_cache_t *cache,
      unsigned percent)
{
   if (cache->battery_percent_str[0] && cache->battery_percent == percent)
      return 0;

   cache->battery_percent = percent;
   return snprintf(cache->battery_percent_str,
         sizeof(cache->battery_percent_str), "%u%%", percent);
}

static int materialui_entry_index_width(materialui_handle_t *mui)
{
   if (mui->sys_bar_cache.entry_index_width <= 0)
      mui->sys_bar_cache.entry_index_width = font_driver_get_message_width(
            mui->font_data.hint.font, mui->entry_index_str,
            strlen(mui->entry_index_str), 1.0f);
   return mui->sys_bar_cache.entry_index_width;
}

/* Frame path: runs on the draw thread under threaded video, so the
 * display preferences come from the video_info snapshot the main
 * thread assembled, never the live settings. */
MUI_NOINLINE static void materialui_render_header(
      materialui_handle_t *mui,
      const uintptr_t *tex_list,
      struct menu_state *menu_st,
      menu_list_t *menu_list,
      video_frame_info_t *video_info,
      gfx_display_t *p_disp,
      void *userdata,
      unsigned nav_dims,
      math_matrix_4x4 *mymat)
{
   unsigned video_dims   = video_info->dims;
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned rail_width   = VIDEO_SCALE_W(nav_dims);
   /* Both draws consume their text immediately. Only clipped or
    * scrolling titles need the shared ticker output buffer. */
   char ticker_buf[NAME_MAX_LENGTH];
   const char *draw_title;
   int menu_title_margin                 = 0;
   int usable_sys_bar_width              = (int)video_width - (int)rail_width;
   int title_bar_width                   = usable_sys_bar_width;
   int usable_title_bar_width;
   int title_width                       = 0;
   size_t sys_bar_battery_width          = 0;
   size_t sys_bar_clock_width            = 0;
   int sys_bar_text_y                    = (int)(((float)mui->sys_bar_height / 2.0f) + (float)mui->font_data.hint.line_centre_offset);
   int title_x                           = 0;
   bool show_back_icon                   = mui->settings_results
      || (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
      || (menu_list && MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) > 1);
   bool show_search_icon                 = materialui_header_has_search(mui);
   bool show_switch_view_icon            =
         (mui->flags & MUI_FLAG_IS_PLAYLIST)
      && (mui->flags & MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE);
   bool use_landscape_layout             = (!(mui->flags & MUI_FLAG_IS_PORTRAIT)) &&
         (mui->last_landscape_layout_optimization != MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED);
   const char *menu_title                = materialui_header_title(mui);
   bool battery_level_enable             = video_info->battery_level_enable;
   bool menu_timedate_enable             = video_info->timedate_enable;
   unsigned menu_timedate_style          = video_info->menu.timedate_style;
   unsigned menu_timedate_date_separator = video_info->menu.timedate_date_separator;
   bool menu_core_enable                 = ((video_info->menu.flags & VIDEO_MENU_FLAG_CORE_ENABLE) ? true : false);

   /* Draw background quads
    * > Title bar is underneath system bar
    * > Shadow is underneath title bar */

   /* > Shadow */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         0,
         mui->sys_bar_height + mui->title_bar_height,
         VIDEO_SCALE_PACK(video_width, mui->header_shadow_height),
         video_dims,
         mui->colors.header_shadow,
         NULL);

   /* > Title bar background */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         0,
         0,
         VIDEO_SCALE_PACK(video_width,
               mui->sys_bar_height + mui->title_bar_height),
         video_dims,
         mui->colors.title_bar_background,
         NULL);

   /* > System bar background */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         0,
         0,
         VIDEO_SCALE_PACK(video_width, mui->sys_bar_height),
         video_dims,
         mui->colors.sys_bar_background,
         NULL);

   /* System bar items */

   /* > Draw battery indicator (if required) */
   if (battery_level_enable)
   {
      gfx_display_ctx_powerstate_t powerstate;
      menu_get_powerstate(&powerstate);

      if (powerstate.battery_enabled)
      {
         size_t len = materialui_update_battery_text(&mui->sys_bar_cache,
               powerstate.percent);
         if (len)
            mui->sys_bar_cache.battery_percent_width =
               font_driver_get_message_width(mui->font_data.hint.font,
                     mui->sys_bar_cache.battery_percent_str, len, 1.0f);

         if (mui->sys_bar_cache.battery_percent_width > 0)
         {
            /* Set critical by default, to ensure texture_battery
             * is always valid */
            uintptr_t texture_battery =
               tex_list[MUI_TEXTURE_BATTERY_CRITICAL];

            /* Draw battery icon */
            if (powerstate.charging)
               texture_battery = tex_list[MUI_TEXTURE_BATTERY_CHARGING];
            else
            {
               if (powerstate.percent >= 100)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_100];
               else if (powerstate.percent >= 90)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_90];
               else if (powerstate.percent >= 80)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_80];
               else if (powerstate.percent >= 60)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_60];
               else if (powerstate.percent >= 50)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_50];
               else if (powerstate.percent >= 30)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_30];
               else if (powerstate.percent >= 20)
                  texture_battery = tex_list[MUI_TEXTURE_BATTERY_20];
            }

            materialui_draw_icon(
                  userdata, p_disp,
                  video_dims,
                  mui->sys_bar_icon_size,
                  (uintptr_t)texture_battery,
                  (int)video_width - (
                     (int)mui->sys_bar_cache.battery_percent_width +
                     (int)mui->sys_bar_margin                      +
                     (int)mui->sys_bar_icon_size                   +
                     (int)rail_width),
                  0,
                  0,
                  1,
                  mui->colors.sys_bar_icon,
                  mymat);

            /* Draw percent text */
            gfx_display_draw_text(mui->font_data.hint.font,
                  mui->sys_bar_cache.battery_percent_str,
                  (int)video_width - ((int)mui->sys_bar_cache.battery_percent_width + (int)mui->sys_bar_margin + (int)rail_width),
                  sys_bar_text_y,
                  video_dims, mui->colors.sys_bar_text,
                  TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);

            sys_bar_battery_width = mui->sys_bar_cache.battery_percent_width +
                  mui->sys_bar_margin + mui->sys_bar_icon_size;
            usable_sys_bar_width -= sys_bar_battery_width;
         }
      }
   }

   /* > Draw clock (if required) */
   if (menu_timedate_enable)
   {
      size_t timedate_len;
      unsigned timedate_gen;
      const char *timedate_str = menu_display_timedate(menu_timedate_style,
            menu_timedate_date_separator, &timedate_len, &timedate_gen);

      /* Measuring is expensive: only when the text changes */
      if (timedate_gen != mui->sys_bar_cache.timedate_gen)
      {
         mui->sys_bar_cache.timedate_gen   = timedate_gen;
         mui->sys_bar_cache.timedate_width = font_driver_get_message_width(
               mui->font_data.hint.font, timedate_str, timedate_len, 1.0f);
      }

      /* Draw time string */
      if (mui->sys_bar_cache.timedate_width > 0)
      {
         sys_bar_clock_width = mui->sys_bar_cache.timedate_width;

         /* If there is no battery indicator, must add padding */
         if (sys_bar_battery_width == 0)
            sys_bar_clock_width += mui->sys_bar_margin;

         gfx_display_draw_text(mui->font_data.hint.font,
               timedate_str,
               (int)video_width - (
                    (int)sys_bar_clock_width
                  + (int)sys_bar_battery_width
                  + (int)rail_width),
               sys_bar_text_y,
               video_dims, mui->colors.sys_bar_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);

         usable_sys_bar_width -= sys_bar_clock_width;
      }
   }

   /* Centre the playlist position within the content area, excluding
    * the side rail. Reserve space on both sides when it fits. */
   if (*mui->entry_index_str)
   {
      int index_x;
      int margin = (int)mui->sys_bar_margin;
      int width = materialui_entry_index_width(mui);
      index_x = (title_bar_width - width) / 2;
      if (width > 0 && index_x >= margin
            && index_x + width + margin <= usable_sys_bar_width)
      {
         gfx_display_draw_text(mui->font_data.hint.font, mui->entry_index_str,
               index_x, sys_bar_text_y, video_dims, mui->colors.sys_bar_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);
         usable_sys_bar_width = index_x;
      }
   }

   usable_sys_bar_width    -= (2 * mui->sys_bar_margin);
   if (usable_sys_bar_width <= 0)
      usable_sys_bar_width  = 0;

   /* > Draw core name, if required */
   if (menu_core_enable && usable_sys_bar_width >= (int)mui->font_data.hint.glyph_width)
   {
      char core_title[NAME_MAX_LENGTH];

      core_title[0] = '\0';

      menu_entries_get_core_title(core_title, sizeof(core_title));

      if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
      {
         mui->ticker_smooth.font        = mui->font_data.hint.font;
         mui->ticker_smooth.selected    = true;
         mui->ticker_smooth.field_width = (unsigned)usable_sys_bar_width;
         mui->ticker_smooth.src_str     = core_title;
         mui->ticker_smooth.dst_str     = ticker_buf;
         mui->ticker_smooth.dst_str_len = sizeof(ticker_buf);

         gfx_animation_ticker_smooth_view(&mui->ticker_smooth, &draw_title);
      }
      else
      {
         mui->ticker.s        = ticker_buf;
         mui->ticker.s_len    = sizeof(ticker_buf);
         mui->ticker.len      = (unsigned)(usable_sys_bar_width / mui->font_data.hint.glyph_width);
         mui->ticker.str      = core_title;
         mui->ticker.selected = true;

         gfx_animation_ticker_view(&mui->ticker, &draw_title);
      }

      gfx_display_draw_text(mui->font_data.hint.font, draw_title,
            (int)mui->ticker_x_offset + (int)mui->sys_bar_margin,
            sys_bar_text_y,
            video_dims, mui->colors.sys_bar_text,
            TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);
   }

   /* Title bar items */

   menu_title_margin = show_back_icon ? mui->icon_size : mui->margin;
   usable_title_bar_width = title_bar_width - menu_title_margin;

   if (show_back_icon)
      materialui_draw_header_action(mui, p_disp, userdata, video_dims,
            tex_list[MUI_TEXTURE_BACK], 0, mymat);

   if (show_search_icon)
   {
      int action_x = title_bar_width - (int)mui->icon_size;
      materialui_draw_header_action(mui, p_disp, userdata, video_dims,
            tex_list[MUI_TEXTURE_SEARCH], action_x, mymat);
      if (show_switch_view_icon)
      {
         action_x -= (int)mui->icon_size;
         materialui_draw_header_action(mui, p_disp, userdata, video_dims,
               tex_list[MUI_TEXTURE_SWITCH_VIEW], action_x, mymat);
      }
      usable_title_bar_width = action_x - menu_title_margin;
   }
   else
      usable_title_bar_width -= (int)mui->margin;

   if (usable_title_bar_width < (int)mui->font_data.title.glyph_width)
      return;

   /* > Draw title string */

   if (!show_switch_view_icon && menu_tiles_draw_path(mui->font_data.title.font,
            video_info, (int)(mui->sys_bar_height + mui->title_bar_height / 2.0f
               + mui->font_data.title.line_centre_offset), 1.0f, mui->colors.header_text,
            show_search_icon && mui->pointer.type == MENU_POINTER_MOUSE &&
            materialui_header_action_highlighted(mui,title_bar_width-(int)mui->icon_size)
               ? title_bar_width-(int)mui->icon_size : -1))
      return;

   if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
   {
      mui->ticker_smooth.font        = mui->font_data.title.font;
      mui->ticker_smooth.selected    = true;
      mui->ticker_smooth.field_width = (unsigned)usable_title_bar_width;
      mui->ticker_smooth.src_str     = menu_title;
      mui->ticker_smooth.dst_str     = ticker_buf;
      mui->ticker_smooth.dst_str_len = sizeof(ticker_buf);

      if (!gfx_animation_ticker_smooth_view(&mui->ticker_smooth, &draw_title))
         title_width = (int)mui->ticker_str_width;
      else
         title_x = (int)mui->ticker_x_offset;
   }
   else
   {
      unsigned columns = (unsigned)(usable_title_bar_width /
            mui->font_data.title.glyph_width);
      mui->ticker.s        = ticker_buf;
      mui->ticker.s_len    = sizeof(ticker_buf);
      mui->ticker.len      = columns > 1 ? columns - 1 : 1;
      mui->ticker.str      = menu_title;
      mui->ticker.selected = true;

      if (!gfx_animation_ticker_view(&mui->ticker, &draw_title) && use_landscape_layout)
         title_width = font_driver_get_message_width(mui->font_data.title.font,
               draw_title, strlen(draw_title), 1.0f);
   }

   /* Centre on the bar, clamping to the space between visible actions.
    * A scrolling title always starts at the leading margin. */
   if (use_landscape_layout && title_width > 0)
      title_x = MAX(0, MIN((title_bar_width - title_width) / 2 - menu_title_margin,
               usable_title_bar_width - title_width));
   title_x += menu_title_margin;

   gfx_display_draw_text(mui->font_data.title.font, draw_title,
         title_x,
         (int)(mui->sys_bar_height + (mui->title_bar_height / 2.0f) + mui->font_data.title.line_centre_offset),
         video_dims, mui->colors.header_text,
         TEXT_ALIGN_LEFT, 1.0f, false, 0.0f, false);
}

static int materialui_nav_tab_at(const materialui_handle_t *mui,
      unsigned x, unsigned y);

static void materialui_draw_destination(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      uintptr_t texture, unsigned tab_index, bool active, float cx, float cy,
      unsigned width, unsigned height, math_matrix_4x4 *mat)
{
   /* Fit the M3 64 x 32 indicator and 24-unit icon inside the
    * destination cell. A narrow side rail may shorten the pill. */
   unsigned size = MIN(mui->icon_size, MIN(width, height));
   unsigned h = MAX(1U, size * 3 / 4);
   unsigned icon_size = MAX(1U, h * 3 / 4);
   float *icon_color = mui->colors.nav_bar_icon_passive;
   bool hovered = !active && materialui_mouse_hover(mui)
         && materialui_nav_tab_at(mui, VIDEO_POS_X(mui->pointer.pos),
               VIDEO_POS_Y(mui->pointer.pos)) == (int)tab_index;
   if (active || hovered)
   {
      unsigned w = MAX(h, MIN(h * 2, width * 9 / 10));
      /* Follow the existing tab slide. Keep the icon and hit area fixed
       * while the indicator expands and settles around the new selection. */
      if (active && mui->animate_tab_indicator && mui->transition_x_offset != 0.0f)
      {
         float remaining = fabsf(mui->transition_x_offset);
         float scale = 1.0f + remaining * (0.36f - 0.56f * remaining);
         w = MAX(h, (unsigned)(w * scale + 0.5f));
      }
      if (active)
         icon_color = mui->color_theme == MATERIALUI_THEME_MATERIALUI
               ? mui->colors.nav_bar_icon_active : mui->colors.nav_bar_background;
      materialui_draw_indicator(mui, disp, userdata, dims,
            (int)(cx - w * 0.5f), (int)(cy - h * 0.5f), w, h,
            h * MUI_CORNER / MUI_MASK_SIZE,
            active ? mui->colors.nav_bar_indicator : mui->colors.nav_hover_color);
   }
   materialui_draw_icon(userdata, disp, dims, icon_size, texture,
         cx - icon_size * 0.5f, cy - icon_size * 0.5f, 0, 1,
         icon_color, mat);
}

/* Use separate functions for bottom/right navigation
 * bars. This involves substantial code duplication, but if
 * we try to handle this with a single function then
 * things get incredibly messy and inefficient... */
static void materialui_render_nav_bar_bottom(materialui_handle_t *mui,
      const uintptr_t *tex_list,
      gfx_display_t *p_disp, void *userdata,
      unsigned video_dims, math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   size_t i;
   unsigned nav_bar_width           = video_width;
   unsigned nav_bar_height          = mui->nav_bar.width;
   int nav_bar_x                    = 0;
   int nav_bar_y                    = (int)video_height - (int)mui->nav_bar.width;
   size_t num_tabs                  = mui->nav_bar.num_menu_tabs + MUI_NAV_BAR_NUM_ACTION_TABS;
   float tab_width                  = (float)video_width / (float)num_tabs;
   /* Draw navigation bar background */

   /* > Background */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         nav_bar_x,
         nav_bar_y,
         VIDEO_SCALE_PACK(nav_bar_width, nav_bar_height),
         video_dims,
         mui->colors.nav_bar_background,
         NULL);

   /* > Divider */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         nav_bar_x,
         nav_bar_y,
         VIDEO_SCALE_PACK(nav_bar_width, mui->nav_bar.divider_width),
         video_dims,
         mui->colors.divider,
         NULL);

   /* Draw tabs */

   /* > Back - left hand side */
   materialui_draw_icon(
         userdata, p_disp,
         video_dims,
         mui->icon_size,
         tex_list[mui->nav_bar.back_tab.texture_index],
         (int)((0.5f * tab_width) - ((float)mui->icon_size / 2.0f)),
         nav_bar_y,
         0,
         1,
         mui->nav_bar.back_tab.enabled
         ? mui->colors.nav_bar_icon_passive
         : mui->colors.nav_bar_icon_disabled,
         mymat);

   /* > Resume - right hand side */
   materialui_draw_icon(
         userdata, p_disp,
         video_dims,
         mui->icon_size,
         tex_list[mui->nav_bar.resume_tab.texture_index],
         (int)((((float)num_tabs - 0.5f) * tab_width) - ((float)mui->icon_size / 2.0f)),
         nav_bar_y,
         0,
         1,
         mui->nav_bar.resume_tab.enabled
         ? mui->colors.nav_bar_icon_passive
         : mui->colors.nav_bar_icon_disabled,
         mymat);

   /* Menu tabs - in the centre, left to right */
   for (i = 0; i < mui->nav_bar.num_menu_tabs; i++)
   {
      materialui_nav_bar_menu_tab_t *tab = &mui->nav_bar.menu_tabs[i];
      materialui_draw_destination(mui, p_disp, userdata, video_dims,
            tex_list[tab->texture_index], (unsigned)i + 1, i == mui->nav_bar.active_menu_tab_index,
            ((float)i + 1.5f) * tab_width, nav_bar_y + nav_bar_height * 0.5f, tab_width, nav_bar_height, mymat);
   }
}

static void materialui_render_nav_bar_right(materialui_handle_t *mui,
      const uintptr_t *tex_list,
      gfx_display_t *p_disp, void *userdata,
      unsigned video_dims,
      math_matrix_4x4 *mymat)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   size_t i;
   unsigned nav_bar_width           = mui->nav_bar.width;
   unsigned nav_bar_height          = video_height;
   int nav_bar_x                    = (int)video_width - (int)mui->nav_bar.width;
   int nav_bar_y                    = 0;
   size_t num_tabs                  = mui->nav_bar.num_menu_tabs + MUI_NAV_BAR_NUM_ACTION_TABS;
   float tab_height                 = (float)video_height / (float)num_tabs;
   /* Draw navigation bar background */

   /* > Background */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         nav_bar_x,
         nav_bar_y,
         VIDEO_SCALE_PACK(nav_bar_width, nav_bar_height),
         video_dims,
         mui->colors.nav_bar_background,
         NULL);

   /* > Divider */
   gfx_display_draw_quad(
         p_disp,
         userdata,
         video_dims,
         nav_bar_x,
         nav_bar_y,
         VIDEO_SCALE_PACK(mui->nav_bar.divider_width, nav_bar_height),
         video_dims,
         mui->colors.divider,
         NULL);

   /* Draw tabs */

   /* > Back - bottom */
   materialui_draw_icon(
         userdata, p_disp,
         video_dims,
         mui->icon_size,
         tex_list[mui->nav_bar.back_tab.texture_index],
         nav_bar_x,
         (int)((((float)num_tabs - 0.5f) * tab_height) - ((float)mui->icon_size / 2.0f)),
         0,
         1,
         mui->nav_bar.back_tab.enabled
         ? mui->colors.nav_bar_icon_passive
         : mui->colors.nav_bar_icon_disabled,
         mymat);

   /* > Resume - top */
   materialui_draw_icon(
         userdata, p_disp,
         video_dims,
         mui->icon_size,
         tex_list[mui->nav_bar.resume_tab.texture_index],
         nav_bar_x,
         (int)((0.5f * tab_height)
            - ((float)mui->icon_size / 2.0f)),
         0,
         1,
         mui->nav_bar.resume_tab.enabled
         ? mui->colors.nav_bar_icon_passive
         : mui->colors.nav_bar_icon_disabled,
         mymat);

   /* Menu tabs - in the centre, top to bottom */
   for (i = 0; i < mui->nav_bar.num_menu_tabs; i++)
   {
      materialui_nav_bar_menu_tab_t *tab = &mui->nav_bar.menu_tabs[i];
      materialui_draw_destination(mui, p_disp, userdata, video_dims,
            tex_list[tab->texture_index], (unsigned)i + 1, i == mui->nav_bar.active_menu_tab_index,
            nav_bar_x + nav_bar_width * 0.5f, ((float)i + 1.5f) * tab_height, nav_bar_width, tab_height, mymat);
   }
}

MUI_NOINLINE static void materialui_render_nav_bar(materialui_handle_t *mui,
      const uintptr_t *tex_list,
      gfx_display_t *p_disp, void *userdata,
      unsigned video_dims,
      math_matrix_4x4 *mymat)
{
   switch (mui->nav_bar.location)
   {
      case MUI_NAV_BAR_LOCATION_RIGHT:
         materialui_render_nav_bar_right(
            mui, tex_list, p_disp, userdata, video_dims,
            mymat);
         break;
      case MUI_NAV_BAR_LOCATION_HIDDEN:
         /* Draw nothing */
         break;
      /* 'Bottom' is the default case */
      case MUI_NAV_BAR_LOCATION_BOTTOM:
      default:
         materialui_render_nav_bar_bottom(
            mui, tex_list, p_disp, userdata, video_dims,
            mymat);
         break;
   }
}

/* Convenience function for accessing the thumbnails
 * associated with the selected node.
 * > Thumbnails are only valid if function returns true
 * > Returns false if current selection is off screen,
 *   or node is unallocated */
static bool materialui_get_selected_thumbnails(
      materialui_handle_t *mui, size_t selection,
      gfx_thumbnail_t **primary_thumbnail,
      gfx_thumbnail_t **secondary_thumbnail)
{
   menu_rows_t *list            = NULL;
   materialui_node_t *node      = NULL;
   struct menu_state   *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list       = menu_st->entries.list;

   if (*mui->browser_path || mui->clipboard_image_open)
   {
      *primary_thumbnail = *secondary_thumbnail = mui->browser_thumbnail;
      return true;
   }

   /* The compact Quick Menu can show a slot before the native list
    * has a visible range. The preview belongs to the driver, not a row. */
   if (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
   {
      *primary_thumbnail = *secondary_thumbnail = &mui->thumbnails.savestate;
      return true;
   }

   /* Ensure selection is on screen
    * > Special case: When viewing 'desktop'-layout
    *   playlists skip this check, since thumbnails
    *   for the selected item are always shown via
    *   the sidebar regardless of whether the current
    *   selection is on screen */
   if (     (mui->list_view_type != MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP)
         && !materialui_entry_onscreen(mui, selection))
      return false;

   /* Get currently selected node */
   list = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   if (!list || selection >= list->size)
      return false;

   node = (materialui_node_t*)list->list[selection].userdata;
   if (!node || !materialui_ensure_thumbnails(node))
      return false;

   /* Assign thumbnails */
   *primary_thumbnail   = &node->thumbnails->primary;
   *secondary_thumbnail = &node->thumbnails->secondary;

   return true;
}

/* Disables the fullscreen thumbnail view, with
 * an optional fade out animation */
static void materialui_hide_fullscreen_thumbnails(
      materialui_handle_t *mui, bool animate)
{
   uintptr_t alpha_tag = (uintptr_t)&mui->fullscreen_thumbnail_alpha;
   mui->artwork_position_until = 0;
   materialui_release_previous_picture(mui);

   /* Back may close the viewer before the finger lifts. Do not pass
    * that release through to the browser underneath. */
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS) && mui->pointer_press_active)
      materialui_cancel_pointer_press(mui);

#ifdef HAVE_AUDIOMIXER
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS) && mui->browser_thumbnail->music_player
         && !menu_media_controls_settings_active(&mui->media))
      gfx_thumbnail_reset(mui->browser_thumbnail);
#endif

   /* Kill any existing fade in/out animations */
   gfx_animation_kill_by_tag(&alpha_tag);

   /* Return from the built-in media viewer in one frame. A thumbnail
    * fade here would composite the outgoing media over the file list. */
   if (animate && !mui->clipboard_image_open && !*mui->browser_path && (mui->fullscreen_thumbnail_alpha > 0.0f)
         && config_get_ptr()->uints.menu_materialui_transition_animation
               != MATERIALUI_TRANSITION_ANIM_NONE)
   {
      gfx_animation_ctx_entry_t animation_entry;

      /* Back can interrupt a fade-in. Scale the duration to the
       * opacity remaining, just as when reopening the viewer. */
      animation_entry.easing_enum  = EASING_OUT_QUAD;
      animation_entry.tag          = alpha_tag;
      animation_entry.duration     = gfx_thumb_get_ptr()->fade_duration
            * mui->fullscreen_thumbnail_alpha;
      animation_entry.target_value = 0.0f;
      animation_entry.subject      = &mui->fullscreen_thumbnail_alpha;
      animation_entry.cb           = NULL;
      animation_entry.userdata     = NULL;

      if (!gfx_animation_push(&animation_entry))
         mui->fullscreen_thumbnail_alpha = 0.0f;
   }
   /* No animation - just set thumbnail alpha to zero */
   else
      mui->fullscreen_thumbnail_alpha = 0.0f;

   if (mui->clipboard_image_open)
   {
      if (!mui->browser_thumbnail->http_movie || !mui->browser_thumbnails_enabled
            || !menu_driver_http_movie_selected(mui->browser_thumbnail))
         gfx_thumbnail_reset(mui->browser_thumbnail);
      mui->clipboard_image_open = false;
   }

   /* Disable fullscreen thumbnails */
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && mui->pointer.type == MENU_POINTER_MOUSE)
      mui->suppress_viewer_return_hover = true;
   mui->flags &= ~MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
   gfx_thumbnail_set_stream_delay(mui->thumbnail_stream_delay);
}

/* Enables (and triggers a fade in of) the fullscreen
 * thumbnail view */
static void materialui_show_fullscreen_thumbnails(
      materialui_handle_t *mui, struct menu_state *menu_st,
      size_t selection)
{
   gfx_animation_ctx_entry_t animation_entry;
   gfx_thumbnail_t *primary_thumbnail   = NULL;
   gfx_thumbnail_t *secondary_thumbnail = NULL;
   uintptr_t                  alpha_tag = (uintptr_t)&mui->fullscreen_thumbnail_alpha;

   /* Changing files cancels the previous fade in materialui_browser_update().
    * Reopening the same file can continue from its current opacity. */
   float start_alpha = (*mui->browser_path &&
         !(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS) &&
         mui->fullscreen_thumbnail_selection == selection)
         ? mui->fullscreen_thumbnail_alpha : 0.0f;

   /* Before showing fullscreen thumbnails, must
    * ensure that any existing fullscreen thumbnail
    * view is disabled... */
   materialui_hide_fullscreen_thumbnails(mui, false);

   /* Sanity check: Return immediately if this is a view
    * mode without thumbnails */
   if (!*mui->browser_path
         && !(mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
         && ((mui->list_view_type == MUI_LIST_VIEW_DEFAULT)
            || (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST)))
      return;

   /* Get thumbnails */
   if (!materialui_get_selected_thumbnails(
         mui, selection, &primary_thumbnail, &secondary_thumbnail))
      return;

   gfx_thumbnail_set_stream_delay(0);
   mui->fullscreen_thumbnail_alpha = start_alpha;

   /* Menu list must be stationary while fullscreen
    * thumbnails are shown
    * > Kill any existing scroll animation
    *   and reset scroll acceleration */
   materialui_kill_scroll_animation(mui, menu_st);

   /* Update thumbnail label */
   materialui_update_fullscreen_thumbnail_label(mui);

   /* Configure fade in animation */
   animation_entry.easing_enum  = EASING_OUT_QUAD;
   animation_entry.tag          = alpha_tag;
   animation_entry.duration     = gfx_thumb_get_ptr()->fade_duration * (1.0f - start_alpha);
   animation_entry.target_value = 1.0f;
   animation_entry.subject      = &mui->fullscreen_thumbnail_alpha;
   animation_entry.cb           = NULL;
   animation_entry.userdata     = NULL;

   /* Direct launches and zero-duration fades start fully visible.
    * Hiding the previous viewer already cancelled its animation. */
   if (menu_driver_media_startup_token()
         || config_get_ptr()->uints.menu_materialui_transition_animation
               == MATERIALUI_TRANSITION_ANIM_NONE
         || !gfx_animation_push(&animation_entry))
      mui->fullscreen_thumbnail_alpha = 1.0f;

   /* A quick reopen need not have an intervening closed frame. */
   mui->media.statusbars_active = false;
   /* Enable fullscreen thumbnails */
   mui->fullscreen_thumbnail_selection = selection;
   /* Confirm can open the viewer while a browser press is still held. */
   if (mui->pointer_press_active)
      materialui_cancel_pointer_press(mui);
   mui->flags                         |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
}

/* Reserve a line and a gap only when the translated label fits
 * and leaves at least one line of space for the icon. */
static unsigned materialui_missing_thumbnail_size(unsigned width,
      unsigned height, unsigned preferred, unsigned line, int text_width,
      unsigned *caption)
{
   *caption = 0;
   if (line && text_width > 0 && (unsigned)text_width <= width
         && height >= 2 * line + line / 2)
      *caption = line + line / 2;
   height -= *caption;
   if (preferred > width)
      preferred = width;
   return preferred > height ? height : preferred;
}

static int materialui_missing_caption_width(materialui_handle_t *mui,
      const char *label)
{
   uint32_t generation;
   if (!mui->font_data.list.font)
      return 0;

   generation = font_driver_get_generation();
   if (mui->missing_caption != label
         || mui->missing_caption_generation != generation
         || mui->missing_caption_width <= 0)
   {
      mui->missing_caption = label;
      mui->missing_caption_generation = generation;
      mui->missing_caption_width = font_driver_get_message_width(
            mui->font_data.list.font, label, strlen(label), 1.0f);
   }
   return mui->missing_caption_width;
}

MUI_NOINLINE static void materialui_draw_no_thumbnail_available(
      materialui_handle_t *mui, gfx_display_t *p_disp, void *userdata,
      unsigned video_dims, unsigned header_height,
      unsigned view_width, unsigned view_height)
{
   const char *label = NULL;
   unsigned line = mui->font_data.list.line_height;
   int text_width = 0;
   unsigned width = view_width / 3;
   unsigned height = view_height / 3;
   unsigned caption, size, x, y, top;

   if (!width || !height)
      return;

   if (line && height >= 2 * line + line / 2)
   {
      label = msg_hash_to_str((mui->flags & MUI_FLAG_IS_FILE_LIST)
               && menu_media_selected_is_image(menu_state_get_ptr())
               ? MSG_UNABLE_TO_DISPLAY_IMAGE : MSG_NO_THUMBNAIL_AVAILABLE);
      text_width = materialui_missing_caption_width(mui, label);
   }
   if (text_width > 0 && (unsigned)text_width + line <= view_width
         && (unsigned)text_width + line > width)
      width = (unsigned)text_width + line;
   size = materialui_missing_thumbnail_size(width, height,
         2 * mui->icon_size, line, text_width, &caption);
   x = (view_width - width) / 2;
   y = header_height + (view_height - height) / 2;
   top = y + (height - size - caption) / 2;

   gfx_display_set_alpha(mui->colors.thumbnail_background,
         mui->fullscreen_thumbnail_alpha);
   gfx_display_draw_quad(p_disp, userdata, video_dims, x, y,
         VIDEO_SCALE_PACK(width, height), video_dims,
         mui->colors.thumbnail_background, NULL);

   if (size && p_disp->dispctx && p_disp->dispctx->draw)
   {
      gfx_display_set_alpha(mui->colors.missing_thumbnail_icon,
            mui->fullscreen_thumbnail_alpha);
      materialui_draw_icon(userdata, p_disp, video_dims, size,
            GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_IMAGE]),
            x + (width - size) / 2, top, 0.0f, 1.0f,
            mui->colors.missing_thumbnail_icon, NULL);
   }

   if (caption && mui->fullscreen_thumbnail_alpha >= 0.5f)
   {
      gfx_display_draw_text(mui->font_data.list.font, label,
            x + width / 2, top + size + line / 2 + mui->font_data.list.line_ascender,
            video_dims, (mui->colors.list_text & 0xFFFFFF00)
                  | (uint8_t)(0xFF * mui->fullscreen_thumbnail_alpha),
            TEXT_ALIGN_CENTER, 1.0f, false, 0.0f, true);
      /* The list font was already flushed before the fullscreen layer. */
      font_flush(video_dims, &mui->font_data.list);
   }
}

MUI_NOINLINE static void materialui_render_fullscreen_thumbnails(materialui_handle_t *mui,
      gfx_display_t *p_disp, void *userdata,
      unsigned video_dims,
      unsigned header_height, size_t selection)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   int startup_token = menu_driver_media_startup_token();
   /* Gallery padding separates framed artwork. Standalone media can
    * use the entire area below the viewer header. */
   const gfx_media_view_t *media_view = menu_media_view(&mui->media);
   unsigned margin = (*mui->browser_path || media_view->statusbars_hidden)
         ? 0 : mui->margin;
   bool viewer_open = (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS) != 0;
   bool still_open = viewer_open && *mui->browser_path
         && mui->browser_name_type != IMAGE_TYPE_NONE
         && !image_type_is_movie(mui->browser_name_type);
   /* Overlay the viewer header so revealing it cannot resize or
    * reposition the image, including while paging between files. */
   if (*mui->browser_path || media_view->statusbars_hidden)
      header_height = 0;
   if (startup_token
         && (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && mui->fullscreen_thumbnail_alpha >= 0.9999f
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_AVAILABLE
         && mui->browser_thumbnail->alpha >= 0.9999f)
      menu_driver_media_startup_ready(startup_token);

   if (startup_token
         && mui->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_MISSING)
      menu_driver_media_startup_ready(startup_token);

   if (viewer_open || mui->fullscreen_thumbnail_alpha > 0.0f)
   {
      int view_width;
      int view_height;
      int thumbnail_box_width;
      int thumbnail_box_height;
      int primary_thumbnail_x;
      int primary_thumbnail_y;
      int secondary_thumbnail_x;
      int secondary_thumbnail_y;
      gfx_thumbnail_t *primary_thumbnail    = NULL;
      gfx_thumbnail_t *secondary_thumbnail  = NULL;
      bool show_primary_thumbnail           = false;
      bool show_secondary_thumbnail         = false;
      unsigned num_thumbnails               = 0;
      float primary_thumbnail_draw_width    = 0.0f;
      float primary_thumbnail_draw_height   = 0.0f;
      float secondary_thumbnail_draw_width  = 0.0f;
      float secondary_thumbnail_draw_height = 0.0f;

      /* Cover the full viewport before thumbnail lookup. Letterboxing,
       * transparent images and pending frames all share this backdrop. */
      float backdrop[16] = {0};
      gfx_display_set_alpha(backdrop,
            viewer_open ? 1.0f : mui->fullscreen_thumbnail_alpha);
      gfx_display_draw_quad(p_disp, userdata, video_dims, 0, 0,
            video_dims, video_dims, backdrop, NULL);

      /* Get dimensions of list view */
      view_width  = (int)video_width - (media_view->statusbars_hidden
            ? 0 : (int)VIDEO_SCALE_W(materialui_visible_nav_dims(mui)));
      view_height = (int)video_height - (media_view->statusbars_hidden
            ? 0 : (int)VIDEO_SCALE_H(materialui_visible_nav_dims(mui))) - (int)header_height;

      /* Sanity check: Return immediately if this is a view
       * mode without thumbnails
       * > Note: Baring inexplicable internal errors, this
       *   can never happen... */
      if (!mui->clipboard_image_open && !*mui->browser_path
         && !(mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
         && ((mui->list_view_type == MUI_LIST_VIEW_DEFAULT)
            || (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST)))
         goto error;

      /* Get thumbnails */
      if (!materialui_get_selected_thumbnails(
               mui, selection, &primary_thumbnail, &secondary_thumbnail))
         return;

      if (still_open
            && primary_thumbnail->status != GFX_THUMBNAIL_STATUS_MISSING
            && (primary_thumbnail->status != GFX_THUMBNAIL_STATUS_AVAILABLE
                  || !primary_thumbnail->texture))
      {
         if (!mui->previous_picture)
            return;
         primary_thumbnail = mui->previous_picture;
      }

      /* Get number of 'active' thumbnails */
      show_primary_thumbnail =
            (primary_thumbnail->status != GFX_THUMBNAIL_STATUS_MISSING);
      show_secondary_thumbnail = !mui->clipboard_image_open
            && !(mui->flags & (MUI_FLAG_IS_FILE_LIST | MUI_FLAG_IS_SAVESTATE_LIST))
            && !*mui->browser_path
            && !(mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED)
            && (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED)
            && (secondary_thumbnail->status != GFX_THUMBNAIL_STATUS_MISSING);

      if (show_primary_thumbnail)
         num_thumbnails++;

      if (show_secondary_thumbnail)
         num_thumbnails++;

      /* Check screen orientation
       * > When using portrait layouts, primary is shown
       *   at the top, secondary at the bottom
       * > When using landscape layouts, primary is shown
       *   on the left, secondary on the right */
      if (mui->flags & MUI_FLAG_IS_PORTRAIT)
      {
         /* Thumbnail bounding box width is fixed */
         thumbnail_box_width = view_width - (int)(margin * 4);

         /* Thumbnail x position is fixed */
         primary_thumbnail_x   = (int)(margin * 2);
         secondary_thumbnail_x = primary_thumbnail_x;

         /* Thumbnail bounding box height and y position
          * depend upon number of active thumbnails */
         if (num_thumbnails == 2)
         {
            thumbnail_box_height  = (view_height - (int)(margin * 4)) >> 1;
            primary_thumbnail_y   = (int)header_height + (int)(margin);
            secondary_thumbnail_y = primary_thumbnail_y + thumbnail_box_height + (int)(margin);
         }
         else
         {
            thumbnail_box_height  = view_height - (int)(margin * 4);
            primary_thumbnail_y   = (int)header_height + (int)(margin * 2);
            secondary_thumbnail_y = primary_thumbnail_y;
         }
      }
      else
      {
         /* Thumbnail bounding box height is fixed */
         thumbnail_box_height = view_height - (int)(margin * 2);

         /* Thumbnail y position is fixed */
         primary_thumbnail_y   = (int)header_height + (int)(margin * 1);
         secondary_thumbnail_y = primary_thumbnail_y;

         /* Thumbnail bounding box width and x position
          * depend upon number of active thumbnails */
         if (num_thumbnails == 2)
         {
            thumbnail_box_width   = (view_width - (int)(margin * 4)) >> 1;
            primary_thumbnail_x   = (int)(margin);
            secondary_thumbnail_x = primary_thumbnail_x + thumbnail_box_width + (int)(margin * 2);
         }
         else
         {
            thumbnail_box_width   = view_width - (int)(margin * 4);
            primary_thumbnail_x   = (view_width - thumbnail_box_width) / 2;
            secondary_thumbnail_x = primary_thumbnail_x;
         }
      }

      /* A resize can temporarily leave no room for the viewer.
       * Keep its selection and playback until the next usable frame. */
      if (view_width < 1 || view_height < 1)
         return;

      /* Set colour alpha values */
      gfx_display_set_alpha(
            mui->colors.surface_background,
            mui->fullscreen_thumbnail_alpha);

      /* Keep the browser covered even if only the margins fit. */
      if (thumbnail_box_width < 1 || thumbnail_box_height < 1)
         return;

      /* Get thumbnail draw dimensions
       * > Note: The following code is a bit awkward, since
       *   we have to do things in a very specific order
       *   - i.e. we cannot determine proper thumbnail
       *     layout until we have thumbnail draw dimensions.
       *     and we cannot get draw dimensions until we have
       *     the bounding box dimensions...  */
      if (show_primary_thumbnail)
      {
         gfx_thumbnail_get_draw_dimensions(
               primary_thumbnail,
               VIDEO_SCALE_PACK(thumbnail_box_width,
                     thumbnail_box_height), 1.0f,
               &primary_thumbnail_draw_width, &primary_thumbnail_draw_height);
      }

      if (show_secondary_thumbnail)
      {
         gfx_thumbnail_get_draw_dimensions(
               secondary_thumbnail,
               VIDEO_SCALE_PACK(thumbnail_box_width,
                     thumbnail_box_height), 1.0f,
               &secondary_thumbnail_draw_width, &secondary_thumbnail_draw_height);
      }

      /* Adjust thumbnail draw positions to achieve
       * uniform appearance (accounting for actual
       * draw dimensions...) */
      if (num_thumbnails == 2)
      {
         if (mui->flags & MUI_FLAG_IS_PORTRAIT)
         {
            int primary_padding   = (thumbnail_box_height - (int)primary_thumbnail_draw_height)   >> 1;
            int secondary_padding = (thumbnail_box_height - (int)secondary_thumbnail_draw_height) >> 1;

            /* Move thumbnails as close together as possible,
             * and vertically centre the resultant 'block'
             * of images */
            primary_thumbnail_y   += secondary_padding;
            secondary_thumbnail_y -= primary_padding;
         }
         else
         {
            int primary_padding   = (thumbnail_box_width - (int)primary_thumbnail_draw_width)   >> 1;
            int secondary_padding = (thumbnail_box_width - (int)secondary_thumbnail_draw_width) >> 1;

            /* Move thumbnails as close together as possible,
             * and horizontally centre the resultant 'block'
             * of images */
            primary_thumbnail_x   += secondary_padding;
            secondary_thumbnail_x -= primary_padding;
         }
      }

      /* Draw thumbnails
       * > Primary */
      if (show_primary_thumbnail)
      {
         /* Background */
         if (!*mui->browser_path && !media_view->statusbars_hidden)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  primary_thumbnail_x - (int)(margin >> 2) +
                        ((thumbnail_box_width - (int)primary_thumbnail_draw_width) >> 1),
                  primary_thumbnail_y - (int)(margin >> 2) +
                        ((thumbnail_box_height - (int)primary_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)primary_thumbnail_draw_width
                        + (int)(margin >> 1),
                     (unsigned)primary_thumbnail_draw_height
                        + (int)(margin >> 1)),
                  video_dims,
                  mui->colors.surface_background,
                  NULL);

         /* Thumbnail */
         if (still_open)
            menu_media_draw_thumbnail(media_view, true, userdata, video_dims, primary_thumbnail,
                  primary_thumbnail_x, primary_thumbnail_y,
                  VIDEO_SCALE_PACK((unsigned)thumbnail_box_width, (unsigned)thumbnail_box_height),
                   1.0f, NULL);
         else
            menu_media_draw_thumbnail(media_view, false, userdata,
                  video_dims,
                  primary_thumbnail,
                  primary_thumbnail_x,
                  primary_thumbnail_y,
                  VIDEO_SCALE_PACK((unsigned)thumbnail_box_width,
                        (unsigned)thumbnail_box_height),
                  mui->fullscreen_thumbnail_alpha,
                  NULL);
      }

      /* > Secondary */
      if (show_secondary_thumbnail)
      {
         /* Background */
         if (!*mui->browser_path && !media_view->statusbars_hidden)
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  video_dims,
                  secondary_thumbnail_x - (int)(margin >> 2) +
                        ((thumbnail_box_width - (int)secondary_thumbnail_draw_width) >> 1),
                  secondary_thumbnail_y - (int)(margin >> 2) +
                        ((thumbnail_box_height - (int)secondary_thumbnail_draw_height) >> 1),
                  VIDEO_SCALE_PACK(
                     (unsigned)secondary_thumbnail_draw_width
                        + (int)(margin >> 1),
                     (unsigned)secondary_thumbnail_draw_height
                        + (int)(margin >> 1)),
                  video_dims,
                  mui->colors.surface_background,
                  NULL);

         /* Thumbnail */
         menu_media_draw_thumbnail(media_view, false, userdata,
               video_dims,
               secondary_thumbnail,
               secondary_thumbnail_x,
               secondary_thumbnail_y,
               VIDEO_SCALE_PACK((unsigned)thumbnail_box_width,
                     (unsigned)thumbnail_box_height),
               mui->fullscreen_thumbnail_alpha,
               NULL);
      }

      /* Show "No thumbnail available" */
      if (     !show_primary_thumbnail
            && !show_secondary_thumbnail)
         materialui_draw_no_thumbnail_available(mui, p_disp, userdata,
               video_dims, header_height, view_width, view_height);
   }
   return;

error:
   /* If fullscreen thumbnails are enabled at
    * this point, must disable them immediately... */
   if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
      materialui_hide_fullscreen_thumbnails(mui, false);
}

/* Sets transparency of all menu list colours if
 * a transition animation is in process */
static void materialui_colors_set_transition_alpha(materialui_handle_t *mui)
{
   if (mui->transition_alpha_lock)
      mui->transition_alpha = 0.0f;

   if (mui->transition_alpha < 1.0f)
   {
      float alpha        = mui->transition_alpha;
      unsigned alpha_255 = (unsigned)((255.0f * alpha) + 0.5f);

      /* Text colours */
      mui->colors.list_text                  = (mui->colors.list_text                  & 0xFFFFFF00) | alpha_255;
      mui->colors.list_text_highlighted      = (mui->colors.list_text_highlighted      & 0xFFFFFF00) | alpha_255;
      mui->colors.list_hint_text             = (mui->colors.list_hint_text             & 0xFFFFFF00) | alpha_255;
      mui->colors.list_hint_text_highlighted = (mui->colors.list_hint_text_highlighted & 0xFFFFFF00) | alpha_255;

      /* Background/object colours */
      gfx_display_set_alpha(mui->colors.list_highlighted_background, alpha);
      gfx_display_set_alpha(mui->colors.list_icon,                   alpha);
      gfx_display_set_alpha(mui->colors.list_switch_on,              alpha);
      gfx_display_set_alpha(mui->colors.list_switch_on_background,   alpha);
      gfx_display_set_alpha(mui->colors.list_switch_off,             alpha);
      gfx_display_set_alpha(mui->colors.list_switch_off_background,  alpha);
      gfx_display_set_alpha(mui->colors.scrollbar,                   alpha);
      gfx_display_set_alpha(mui->colors.entry_divider,               alpha);

      /* Landscape border shadow only fades if:
       * - Landscape border is shown
       * - We are currently performing a slide animation */
      if (mui->landscape_optimization.enabled &&
          (mui->transition_x_offset != 0.0f))
      {
         float border_shadow_alpha =
               mui->colors.landscape_border_shadow_opacity * alpha;

         mui->colors.landscape_border_shadow_left[7]   = border_shadow_alpha;
         mui->colors.landscape_border_shadow_left[15]  = border_shadow_alpha;
         mui->colors.landscape_border_shadow_right[3]  = border_shadow_alpha;
         mui->colors.landscape_border_shadow_right[11] = border_shadow_alpha;
      }

      /* Sidebar and status bar only fade if we are
       * currently viewing a playlist 'desktop'-layout */
      if (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP)
      {
         float status_bar_shadow_alpha =
               mui->colors.status_bar_shadow_opacity * alpha;

         gfx_display_set_alpha(mui->colors.side_bar_background,   alpha);
         gfx_display_set_alpha(mui->colors.status_bar_background, alpha);

         mui->colors.status_bar_shadow[11] = status_bar_shadow_alpha;
         mui->colors.status_bar_shadow[15] = status_bar_shadow_alpha;
      }

      /* Selection marker shadow only fades if
       * it is enabled (i.e. content running +
       * semi-transparent background) */
      if (mui->flags & MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW)
      {
         float selection_marker_shadow_alpha =
               mui->colors.selection_marker_shadow_opacity * alpha;

         mui->colors.selection_marker_shadow_top[11]   = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_top[15]   = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_bottom[3] = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_bottom[7] = selection_marker_shadow_alpha;
      }
   }
}

/* Resets transparency of all menu list colours if
 * previously altered by a menu transition animation */
static void materialui_colors_reset_transition_alpha(materialui_handle_t *mui)
{
   if (mui->transition_alpha_lock)
      mui->transition_alpha = 0.0f;

   if (mui->transition_alpha < 1.0f)
   {
      /* Text colours */
      mui->colors.list_text                  = (mui->colors.list_text                  | 0xFF);
      mui->colors.list_text_highlighted      = (mui->colors.list_text_highlighted      | 0xFF);
      mui->colors.list_hint_text             = (mui->colors.list_hint_text             | 0xFF);
      mui->colors.list_hint_text_highlighted = (mui->colors.list_hint_text_highlighted | 0xFF);

      /* Background/object colours */
      gfx_display_set_alpha(mui->colors.list_highlighted_background, 1.0f);
      gfx_display_set_alpha(mui->colors.list_icon,                   1.0f);
      gfx_display_set_alpha(mui->colors.list_switch_on,              1.0f);
      gfx_display_set_alpha(mui->colors.list_switch_on_background,   1.0f);
      gfx_display_set_alpha(mui->colors.list_switch_off,             1.0f);
      gfx_display_set_alpha(mui->colors.list_switch_off_background,  1.0f);
      gfx_display_set_alpha(mui->colors.scrollbar,                   1.0f);
      gfx_display_set_alpha(mui->colors.entry_divider,               1.0f);

      /* Landscape border shadow only fades if:
       * - Landscape border is shown
       * - We are currently performing a slide animation */
      if (mui->landscape_optimization.enabled &&
          (mui->transition_x_offset != 0.0f))
      {
         float border_shadow_alpha =
               mui->colors.landscape_border_shadow_opacity;

         mui->colors.landscape_border_shadow_left[7]   = border_shadow_alpha;
         mui->colors.landscape_border_shadow_left[15]  = border_shadow_alpha;
         mui->colors.landscape_border_shadow_right[3]  = border_shadow_alpha;
         mui->colors.landscape_border_shadow_right[11] = border_shadow_alpha;
      }

      /* Sidebar and status bar only fade if we are
       * currently viewing a playlist 'desktop'-layout */
      if (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP)
      {
         float status_bar_shadow_alpha     =
               mui->colors.status_bar_shadow_opacity;

         gfx_display_set_alpha(mui->colors.side_bar_background,   1.0f);
         gfx_display_set_alpha(mui->colors.status_bar_background, 1.0f);

         mui->colors.status_bar_shadow[11] = status_bar_shadow_alpha;
         mui->colors.status_bar_shadow[15] = status_bar_shadow_alpha;
      }

      /* Selection marker shadow only fades if
       * it is enabled (i.e. content running +
       * semi-transparent background) */
      if (mui->flags & MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW)
      {
         float selection_marker_shadow_alpha           =
               mui->colors.selection_marker_shadow_opacity;

         mui->colors.selection_marker_shadow_top[11]   = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_top[15]   = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_bottom[3] = selection_marker_shadow_alpha;
         mui->colors.selection_marker_shadow_bottom[7] = selection_marker_shadow_alpha;
      }
   }
}

/* Updates scrollbar draw position */
static void materialui_update_scrollbar(materialui_handle_t *mui,
      unsigned video_dims, unsigned header_height, int x_offset)
{
   int view_height = (int)materialui_list_view_height(mui,
         VIDEO_SCALE_H(video_dims), header_height);
   int travel = view_height - 2 * (int)mui->scrollbar.width - (int)mui->scrollbar.height;
   float range = mui->content_height - (float)view_height;

   /* Get X position */
   mui->scrollbar.x = x_offset + (int)VIDEO_SCALE_W(video_dims)
      - (int)mui->browser_pane_width
      - (int)mui->scrollbar.width -
      (int)mui->landscape_optimization.border_width -
      (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims);

   /* Use the actual thumb travel, including when its height is clamped. */
   mui->scrollbar.y = (int)header_height + (int)mui->scrollbar.width;
   if (travel > 0 && range > 0.0f)
      mui->scrollbar.y += (int)(travel *
            (materialui_clamp_scroll(mui->scroll_y, range) / range) + 0.5f);
}

/* Restore the list after the single-click launch hold ends. */
static void materialui_restore_list_alpha(materialui_handle_t *mui, bool animate)
{
   gfx_animation_ctx_entry_t entry;
   uintptr_t tag = (uintptr_t)&mui->transition_alpha;

   gfx_animation_kill_by_tag(&tag);
   mui->transition_alpha_lock = false;
   mui->draw_entry_hold_until = 0;

   entry.easing_enum  = EASING_OUT_QUAD;
   entry.tag          = tag;
   entry.duration     = gfx_thumb_get_ptr()->fade_duration;
   entry.target_value = 1.0f;
   entry.subject      = &mui->transition_alpha;
   entry.cb           = NULL;
   entry.userdata     = NULL;

   if (!animate || !gfx_animation_push(&entry))
      mui->transition_alpha = 1.0f;
}

/* Candidate text can change in place. Compare the bytes and never
 * retain a pointer into the keyboard grid. */
static int materialui_key_width(materialui_key_width_t *key,
      font_data_t *font, const char *label)
{
   size_t len;
   int width;
   if (font && key->width > 0 && !strcmp(key->label, label))
      return key->width;

   len   = strlen(label);
   width = font_driver_get_message_width(font, label, len, 1.0f);
   if (font && width > 0 && len < sizeof(key->label))
   {
      memcpy(key->label, label, len + 1);
      key->width = width;
   }
   return width;
}

static void materialui_draw_keyboard(materialui_handle_t *mui,
      gfx_display_t *disp, void *userdata, unsigned dims,
      char *grid[], unsigned selected)
{
   unsigned i;
   int height = VIDEO_SCALE_H(dims);

   if (input_osk_native_active())
      return;

   gfx_display_draw_quad(disp, userdata, dims, 0, height / 2,
         VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims), height - height / 2),
         dims, mui->colors.list_background, NULL);

   for (i = 0; i < ARRAY_SIZE(mui->key_widths); i++)
   {
      int x, y, w, h, gap;
      const char *label = grid[i];
      float scale = 1.0f;
      bool active = i == selected;
      gfx_display_osk_key_rect(dims, i, &x, &y, &w, &h);
      /* Inset the key face only. Touch targets keep the full cell. */
      gap = MIN(w, h) / 16;
      materialui_draw_indicator(mui, disp, userdata, dims,
            x + gap, y + gap, w - 2 * gap, h - 2 * gap,
            (MIN(w, h) - 2 * gap) / (active ? 3 : 5),
            active ? mui->colors.list_highlighted_background
                   : mui->colors.surface_background);
      if (!label || !*label)
         continue;
      if (label[0] == ' ' && !label[1])
      {
         int mark = MAX(1, MIN(w, h) / 28);
         int left = x + w / 4;
         int base = y + h * 2 / 3;
         int side;
         /* Raised ends distinguish Space from the adjacent underscore. */
         gfx_display_draw_quad(disp, userdata, dims, left, base,
               VIDEO_SCALE_PACK(w / 2, mark), dims, mui->colors.list_icon, NULL);
         for (side = 0; side < 2; side++)
            gfx_display_draw_quad(disp, userdata, dims,
                  left + side * (w / 2 - mark), base - 3 * mark,
                  VIDEO_SCALE_PACK(mark, 3 * mark), dims, mui->colors.list_icon, NULL);
         continue;
      }
      /* ASCII keyboard pages spell out the action keys. */
      if (label[1] && w > 4 * gap)
      {
         int width = materialui_key_width(&mui->key_widths[i],
               mui->font_data.list.font, label);
         if (width > w - 4 * gap)
            scale = (float)(w - 4 * gap) / width;
      }
      gfx_display_draw_text(mui->font_data.list.font, label,
            x + w / 2, y + h / 2 + scale * mui->font_data.list.line_centre_offset,
            dims, active ? mui->colors.list_text_highlighted : mui->colors.list_text,
            TEXT_ALIGN_CENTER, scale, false, 0.0f, false);
   }
}

static void materialui_draw_media_timeline(void *driver, gfx_display_t *disp,
      void *userdata, unsigned dims, const gfx_media_view_t *view, int progress)
{
   materialui_handle_t *mui = (materialui_handle_t*)driver;
   gfx_media_rect_t painted = view->layout.timeline;
   const gfx_media_rect_t *bar = &painted;
   unsigned style = view->layout.timeline_style;
   int radius = MEDIA_ICON_STYLE(style) ? menu_media_track_rect(&painted, style)
         : bar->h * MUI_CORNER / MUI_MASK_SIZE;
   float fill[16];
   if (bar->w <= 0 || bar->h <= 0)
      return;
   hex32_to_rgba_normalized(0x494F50, fill, 1.0f);
   materialui_draw_indicator(mui, disp, userdata, dims, bar->x, bar->y,
         bar->w, bar->h, radius, fill);
   if (progress > 0)
   {
      hex32_to_rgba_normalized(0x69E1DD, fill, 1.0f);
      materialui_draw_indicator(mui, disp, userdata, dims, bar->x, bar->y,
            progress, bar->h, MIN(radius, progress / 2), fill);
   }
   if (view->playback.seekable && view->playback.duration_us > 0)
   {
      float expansion = materialui_control_position(&mui->scrub_progress,
            view->dragging, view->dragging ? MUI_ANIM_DURATION_TOUCH_IN
                                          : MUI_ANIM_DURATION_TOUCH_OUT);
      gfx_media_rect_t thumb;
      int thumb_radius;
      const gfx_media_rect_t *hit = &view->layout.timeline;
      int idle = MAX(2, hit->h / 3);
      int extra = idle + (int)(MAX(0, hit->h - idle) * expansion + 0.5f);
      thumb.h = MIN(hit->w, hit->h + extra);
      thumb_radius = menu_media_thumb_rect(&thumb, hit, progress,
            MEDIA_SHAPE(style) ? style : (MEDIA_SHAPE_CIRCLE << 12));
      if (!MEDIA_SHAPE(style))
         thumb_radius = thumb.h * MUI_CORNER / MUI_MASK_SIZE;
      if (view->dragging)
         mui->media_tip.drag_center = thumb.x + thumb.w / 2;
      hex32_to_rgba_normalized(0xFFFFFF, fill, 1.0f);
      materialui_draw_indicator(mui, disp, userdata, dims, thumb.x, thumb.y,
            thumb.w, thumb.h, thumb_radius, fill);
   }
}

static void materialui_draw_media_tip(materialui_handle_t *mui,
      gfx_display_t *disp, video_frame_info_t *info)
{
   const gfx_media_view_t *view = menu_media_view(&mui->media);
   const font_data_t *font = mui->font_data.hint.font;
   enum msg_hash_enums label;
   const char *text;
   int unit = view->layout.unit;
   int w = VIDEO_SCALE_W(info->dims), pad = unit/3;
   int x, y, width, center;
   float fill[16], scale;
   if (!view->visible || unit <= 0 ||
         (!view->dragging && (mui->pointer.type != MENU_POINTER_MOUSE ||
               (mui->pointer.flags & MENU_INP_PTR_FLG_PRESSED))) ||
         !font || font->size <= 0 || w <= 4*pad)
   {
      mui->media_tip.ready = 0;
      return;
   }
   scale = unit*0.75f/font->size;
   if (view->dragging || view->timeline_hover_x >= 0)
   {
      int64_t position = view->dragging ? view->drag_us : view->hover_us;
      /* Negative keys keep millisecond tips distinct from whole seconds. */
      int64_t key = view->playback.duration_us > 0 && view->playback.duration_us < 1000000
            ? -1 - position : position / 1000000;
      if (mui->media_tip.index != -1 || mui->media_tip.time_key != key ||
            mui->media_tip.unit != unit || !mui->media_tip.timestamp[0])
      {
         mui->media_tip.index = -1;
         mui->media_tip.time_key = key;
         mui->media_tip.unit = unit;
         menu_media_controls_time(mui->media_tip.timestamp,
               sizeof(mui->media_tip.timestamp),position,view->playback.duration_us);
         mui->media_tip.width = font_driver_get_message_width((void*)font,
               mui->media_tip.timestamp,strlen(mui->media_tip.timestamp),scale);
      }
      mui->media_tip.ready = 0;
      center = view->dragging ? mui->media_tip.drag_center : view->timeline_hover_x;
      text = mui->media_tip.timestamp;
      width = mui->media_tip.width;
   }
   else
   {
      const gfx_media_rect_t *button;
      if ((unsigned)view->hover >= GFX_MEDIA_COUNT(view->layout))
      {
         mui->media_tip.ready = 0;
         return;
      }
      label = menu_media_tip_label(view, view->hover);
      if (!mui->media_tip.ready || mui->media_tip.index != view->hover ||
            mui->media_tip.label != label || mui->media_tip.unit != unit)
      {
         mui->media_tip.index = view->hover;
         mui->media_tip.label = label;
         mui->media_tip.unit = unit;
         mui->media_tip.ready = info->frame_time + 400000;
         mui->media_tip.width = 0;
      }
      if (info->frame_time < mui->media_tip.ready)
         return;
      text = msg_hash_to_str(label);
      if (!mui->media_tip.width)
         mui->media_tip.width = font_driver_get_message_width((void*)font,text,strlen(text),scale);
      width = mui->media_tip.width;
      button = GFX_MEDIA_BUTTON(view->layout, view->hover);
      center = button->x+button->w/2;
   }
   if (width > w-4*pad)
   {
      scale *= (float)(w-4*pad)/width;
      width = w-4*pad;
   }
   width += 2*pad;
   x = MAX(pad,MIN(center-width/2,w-width-pad));
   y = view->layout.top ? view->layout.panel.y + view->layout.panel.h + pad
         : MAX(0,view->layout.panel.y-unit-3*pad);
   hex32_to_rgba_normalized(0xF5F5F5,fill,1.0f);
   materialui_draw_indicator(mui,disp,info->userdata,info->dims,
         x,y,width,unit+2*pad,pad,fill);
   gfx_display_draw_text(font,text,x+width/2,y+pad+unit*3/4,info->dims,
         0x202020FF,TEXT_ALIGN_CENTER,scale,false,0.0f,false);
}

static bool materialui_draw_media_button(void *driver, gfx_display_t *disp,
      void *userdata, unsigned dims, const gfx_media_rect_t *button,
      bool primary, bool paused, bool focused, bool enabled, unsigned index)
{
   materialui_handle_t *mui = (materialui_handle_t*)driver;
   const gfx_media_view_t *view = menu_media_view(&mui->media);
   bool animate = index < MEDIA_BUTTON_CAPACITY;
   bool selected = focused && view->row_focus && view->focus == index;
   bool pressed = enabled && view->button_pressed && view->hover == (int)index;
   bool hover = enabled && !view->dragging && view->hover == (int)index &&
         (pressed || mui->pointer.type == MENU_POINTER_MOUSE);
   float highlight = !animate ? (hover ? 1.0f : 0.0f) :
         materialui_control_position(&mui->media_buttons[index].hover,
         hover, hover ? MUI_ANIM_DURATION_TOUCH_IN : MUI_ANIM_DURATION_TOUCH_OUT);
   float push = !animate ? (pressed ? 1.0f : 0.0f) :
         materialui_control_position(&mui->media_buttons[index].press,
         pressed, pressed ? MUI_ANIM_DURATION_TOUCH_IN : MUI_ANIM_DURATION_TOUCH_OUT);
   int size = MIN(button->w, button->h);
   int inset = enabled ? (int)(size * 0.075f * push + 0.5f) : 0;
   int cx = button->x + button->w / 2;
   int cy = button->y + button->h / 2;
   bool accent = primary && (!paused || mui->textures.list[MUI_TEXTURE_RESUME]);
   enum msg_hash_enums action = menu_media_tip_label(view, index);
   bool toggled = enabled &&
         ((action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES && view->subtitle_active) ||
          (action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SHADERS && disp->media_shader_active));
   float tone = (action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES ||
         action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SHADERS)
         ? !animate ? (toggled ? 1.0f : 0.0f) :
         materialui_control_position(&mui->media_buttons[index].tone, toggled, 160.0f)
         : 0.0f;
   bool tonal = tone > 0.0f && (action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES
         ? GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_MEDIA_CAPTIONS])
         : GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SHADERS]));
   float fill[16], ink[16];
   uint32_t custom = menu_media_fill(GFX_MEDIA_STYLE(view->layout, index), false);
   unsigned base = (GFX_MEDIA_STYLE(view->layout, index) & 7) ? custom & 0xffffff :
         accent ? 0x69E1DD : 0x292929;
   unsigned active = accent ? 0xFFFFFF : 0x0D7373;
   if (!enabled)
      highlight = 0.0f;
   if (selected)
      base = enabled ? active : 0x374242;
   hex32_to_rgba_normalized(base, fill, selected ? 1.0f : (custom >> 24)/255.0f);
   if (highlight > 0.0f && !selected)
   {
      unsigned i;
      hex32_to_rgba_normalized(active, ink, 1.0f);
      for (i = 0; i < 16; i++)
         fill[i] += (ink[i] - fill[i]) * highlight * 0.78f;
   }
   if (tone > 0.0f)
   {
      unsigned i;
      float emphasis = selected ? 1.0f : highlight * 0.78f;
      hex32_to_rgba_normalized(tonal ? 0xA6EFEB : 0x095958, ink, 1.0f);
      for (i = 0; i < 16; i++)
      {
         float target = ink[i] + (1.0f - ink[i]) * (tonal ? emphasis : 0.0f);
         fill[i] += (target - fill[i]) * tone;
      }
   }
   materialui_draw_indicator(mui, disp, userdata, dims,
         button->x + inset, button->y + inset,
         button->w - 2*inset, button->h - 2*inset,
         (GFX_MEDIA_STYLE(view->layout, index) & 0x3f00)
         ? MAX(0, menu_media_radius(GFX_MEDIA_STYLE(view->layout, index), button) - inset) :
         (size - 2*inset) * MUI_CORNER / MUI_MASK_SIZE, fill);
   if (!accent)
   {
      uintptr_t texture;
      hex32_to_rgba_normalized(tonal && fill[1] > 0.55f ? 0x003735 :
            enabled ? 0xFFFFFF : 0x808080, ink, 1.0f);
      switch (action)
      {
         case MENU_ENUM_LABEL_VALUE_MEDIA_SINGLE_VIEW:
         case MENU_ENUM_LABEL_VALUE_MEDIA_MULTI_VIEW:
         {
            int side=MAX(2,size/4),height=MAX(3,size/2);
            if (view->spread_active)
               hex32_to_rgba_normalized(0x69E1DD,ink,1.0f);
            materialui_draw_indicator(mui,disp,userdata,dims,cx-side-1,cy-height/2,side,height,1,ink);
            materialui_draw_indicator(mui,disp,userdata,dims,cx+1,cy-height/2,side,height,1,ink);
            return true;
         }
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_STOP:
         {
            int side = MAX(2, size*3/5);
            materialui_draw_indicator(mui, disp, userdata, dims,
                  cx-side/2, cy-side/2, side, side, MAX(1, side/8), ink);
            return true;
         }
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SETTINGS:
            texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_TAB_SETTINGS]);
            break;
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES:
            texture = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_MEDIA_CAPTIONS]);
            break;
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SHADERS:
            texture = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SHADERS]);
            break;
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PREVIOUS:
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_NEXT:
         {
            unsigned icon = action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PREVIOUS
                  ? MUI_MEDIA_PREVIOUS : MUI_MEDIA_NEXT;
            texture = GFX_SURFACE_HANDLE(mui->textures.browser_icons[icon]);
            break;
         }
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_BACK:
         case MENU_ENUM_LABEL_VALUE_MEDIA_TIP_FORWARD:
         {
            const font_data_t *font = mui->font_data.hint.font;
            bool back = action == MENU_ENUM_LABEL_VALUE_MEDIA_TIP_BACK;
            unsigned icon = back ? MUI_MEDIA_REWIND : MUI_MEDIA_FORWARD;
            int gap = MAX(1, size/10);
            float scale = size*0.68f/font->size;
            int width;
            unsigned seconds = GFX_MEDIA_INTERVAL(view->layout, index);
            if (!seconds)
               seconds = view->seek_seconds;
            texture = GFX_SURFACE_HANDLE(mui->textures.browser_icons[icon]);
            if (!texture)
               return false;
            if (mui->seek_label.seconds != seconds ||
                  mui->seek_label.size != size || mui->seek_label.font != font)
            {
               mui->seek_label.seconds = seconds;
               mui->seek_label.size = size;
               mui->seek_label.font = font;
               snprintf(mui->seek_label.text, sizeof(mui->seek_label.text), "%u", seconds);
               mui->seek_label.width = font_driver_get_message_width((void*)font,
                     mui->seek_label.text,strlen(mui->seek_label.text),scale);
            }
            width = mui->seek_label.width;
            /* Retain the compact signed interval on narrow screens. */
            if (width + size + gap + size/3 > button->w)
               return false;
            gfx_display_draw_text(font,mui->seek_label.text,cx + (back ? 1 : -1)*(size+gap)/2,
                  cy + size*0.26f,dims,enabled ? 0xffffffffU : 0x808080ffU,
                  TEXT_ALIGN_CENTER,scale,false,0.0f,false);
            cx += (back ? -1 : 1)*(width+gap)/2;
            break;
         }
         default:
            return false;
      }
      if (!texture)
         return false;
      materialui_draw_icon(userdata,disp,dims,size,texture,cx-size/2,cy-size/2,
            0,1,ink,gfx_display_icon_mvp(disp,userdata));
      return true;
   }
   hex32_to_rgba_normalized(0x003735, ink, 1.0f);
   if (paused)
      materialui_draw_icon(userdata, disp, dims, size,
            GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_RESUME]),
            cx - size / 2, cy - size / 2, 0, 1, ink, gfx_display_icon_mvp(disp, userdata));
   else
   {
      int bar = MAX(1, size / 7);
      unsigned bar_dims = VIDEO_SCALE_PACK(bar, size / 2);
      gfx_display_draw_quad(disp, userdata, dims, cx - 2 * bar, cy - size / 4,
            bar_dims, dims, ink, NULL);
      gfx_display_draw_quad(disp, userdata, dims, cx + bar, cy - size / 4,
            bar_dims, dims, ink, NULL);
   }
   return true;
}

/* Main function of the menu driver
 * Draws all menu elements */
static void materialui_popup_draw(materialui_handle_t *mui, gfx_display_t *disp,
      void *userdata, unsigned dims, const menu_rows_t *choices, size_t focus)
{
   materialui_popup_t *popup = &mui->popup;
   unsigned pad = MAX(1U, mui->margin / 3);
   unsigned height = popup->row_height * popup->slots;
   unsigned i;
   int right = popup->x + popup->width;
   unsigned icon = popup->row_height * 3 / 4;
   bool palette = popup->rows[popup->anchor].entry.enum_idx == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME;
   int label_x = popup->x + mui->margin;
   int check_x = right - mui->margin - icon;
   int label_end = palette ? check_x - (int)(popup->row_height + pad) : check_x;
   float shadow[16];
   int pressed = -1;
   if (popup->pressed_row && !(mui->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
   {
      int hit = materialui_popup_hit(popup, VIDEO_POS_X(mui->pointer.pos),
            VIDEO_POS_Y(mui->pointer.pos));
      if (hit >= 0 && (size_t)hit + 1 == popup->pressed_row)
         pressed = hit;
   }
   hex32_to_rgba_normalized(0, shadow, 0.30f);
   materialui_draw_indicator(mui, disp, userdata, dims, popup->x - 1,
         popup->y - pad + 2, popup->width + 2, height + 2 * pad + 2,
         pad, shadow);
   materialui_draw_indicator(mui, disp, userdata, dims, popup->x,
         popup->y - pad, popup->width, height + 2 * pad, pad,
         mui->colors.popup_surface);
   if (choices->size > popup->slots)
   {
      unsigned length = MAX(pad, (unsigned)(height * popup->slots / choices->size));
      unsigned offset = (unsigned)((height - length) * popup->first / (choices->size - popup->slots));
      materialui_draw_indicator(mui, disp, userdata, dims, right - MAX(2U, pad / 2),
            popup->y + offset, MAX(1U, pad / 3), length, 1, mui->colors.list_icon);
   }
   for (i = 0; i < popup->slots && popup->first + i < choices->size; i++)
   {
      size_t idx = popup->first + i;
      const struct menu_row *item = &choices->list[idx];
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)item->actiondata;
      bool checked = popup->slider_choice ? idx + 1 == popup->slider_choice : cbs && cbs->checked;
      int top = popup->y + i * popup->row_height;
      int mid = top + popup->row_height / 2;
      if (pressed >= 0 && idx == (size_t)pressed)
      {
         unsigned edge = MAX(1U, pad / 3);
         materialui_draw_indicator(mui, disp, userdata, dims, popup->x + pad, top,
               popup->width - 2 * pad, popup->row_height, pad, mui->colors.popup_ink);
         materialui_draw_indicator(mui, disp, userdata, dims, popup->x + pad + edge,
               top + edge, popup->width - 2 * (pad + edge), popup->row_height - 2 * edge,
               pad - edge, mui->colors.popup_focus);
      }
      else if (!popup->pressed_row && idx == focus)
      {
         materialui_draw_indicator(mui, disp, userdata, dims, popup->x + pad, top,
               popup->width - 2 * pad, popup->row_height, pad,
               mui->colors.popup_focus);
         materialui_draw_indicator(mui, disp, userdata, dims, popup->x + pad,
               top + pad, MAX(2U, pad / 2), popup->row_height - 2 * pad,
               pad / 4, mui->colors.popup_ink);
      }
      if (checked)
         materialui_draw_icon(userdata, disp, dims, icon,
               GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]),
               check_x, mid - icon / 2, 0, 1, mui->colors.popup_ink,
               gfx_display_icon_mvp(disp, userdata));
      if (palette)
      {
         unsigned w = popup->row_height;
         const materialui_theme_t *t = materialui_get_theme((enum materialui_color_theme)item->entry_idx);
         menu_dropdown_swatches(disp, userdata, dims, label_end, mid, w, 255,
               t->list_background, t->title_bar_background,
               materialui_highlight_color((enum materialui_color_theme)item->entry_idx, t, mui->cutie_highlight),
               t->list_text);
      }
      if (item->path && label_end > label_x)
      {
         const char *name = item->path;
         char ticker_buf[NAME_MAX_LENGTH];
         int text_x = label_x;
         if (idx == focus && popup->width == popup->max_width)
         {
            if (mui->flags & MUI_FLAG_USE_SMOOTH_TICKER)
            {
               mui->ticker_smooth.font = mui->font_data.list.font;
               mui->ticker_smooth.selected = true;
               mui->ticker_smooth.field_width = label_end - label_x;
               mui->ticker_smooth.src_str = name;
               mui->ticker_smooth.dst_str = ticker_buf;
               mui->ticker_smooth.dst_str_len = sizeof(ticker_buf);
               gfx_animation_ticker_smooth_view(&mui->ticker_smooth, &name);
               text_x += (int)mui->ticker_x_offset;
            }
            else
            {
               mui->ticker.selected = true;
               mui->ticker.str = name;
               mui->ticker.s = ticker_buf;
               mui->ticker.s_len = sizeof(ticker_buf);
               mui->ticker.len = (label_end - label_x) / MAX(1U, mui->font_data.list.glyph_width);
               gfx_animation_ticker_view(&mui->ticker, &name);
            }
         }
         gfx_display_draw_text(mui->font_data.list.font, name, text_x,
               mid + mui->font_data.list.line_centre_offset, dims,
               mui->colors.list_text,
               TEXT_ALIGN_LEFT, 1.0f, false, 0, false);
      }
   }
   if (label_end > label_x)
   {
      gfx_display_scissor_begin(disp, userdata, dims, label_x, popup->y,
            VIDEO_SCALE_PACK(label_end - label_x, height));
      font_flush(dims, &mui->font_data.list);
      disp->dispctx->scissor_end(userdata, dims);
   }
}

static void materialui_frame(void *data, video_frame_info_t *video_info)
{
   int list_x_offset;
   bool grouped;
#ifdef HAVE_REMOTE_RETROPAD
   bool clip_pad = false;
#endif
   math_matrix_4x4 *mymat;
   materialui_handle_t *mui       = (materialui_handle_t*)data;
   gfx_display_t *p_disp          = disp_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   menu_list_t *menu_list         = menu_st->entries.list;
   menu_rows_t *list              = menu_list ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
   menu_input_t *menu_input       = &menu_st->input_state;
   size_t selection               = menu_st->selection_ptr;
   unsigned header_height         = p_disp->header_height;
   enum gfx_animation_ticker_type
      menu_ticker_type            = (enum gfx_animation_ticker_type)video_info->menu.ticker_type;
   bool menu_ticker_smooth        = ((video_info->menu.flags & VIDEO_MENU_FLAG_TICKER_SMOOTH) ? true : false);
   bool libretro_running          = video_info->libretro_running;
   float menu_wallpaper_opacity   = video_info->menu_wallpaper_opacity;
   float menu_framebuffer_opacity = video_info->menu_framebuffer_opacity;
   void *userdata                 = video_info->userdata;
   unsigned video_width           = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height          = VIDEO_SCALE_H(video_info->dims);
   unsigned
      materialui_color_theme      = video_info->materialui_color_theme;
   bool cursor_visible            = video_info->menu_mouse_enable &&
         (video_info->fullscreen || video_info->input_driver_grab_mouse_state);
   gfx_animation_t *p_anim        = anim_get_ptr();
   bool quick_dialog              = false;

   if (!mui)
      return;

   if (mui->color_theme != materialui_color_theme
         || mui->cutie_highlight != config_get_ptr()->uints.menu_materialui_cutie_highlight)
   {
      materialui_prepare_colors(mui, (enum materialui_color_theme)materialui_color_theme);
      mui->color_theme = (enum materialui_color_theme)materialui_color_theme;
   }
   if (menu_tiles_begin_frame())
   {
      bool quick = menu_quick_active() || menu_quick_backdrop();
      mui->tile_theme.search_icon = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SEARCH]);
      mui->tile_theme.clear_icon = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CLOSE]);
      mui->tile_theme.play_backplate = GFX_SURFACE_HANDLE(mui->textures.tile_disc);
      mui->tile_theme.icon_backplate = GFX_SURFACE_HANDLE(mui->textures.selection_large);
      if (!mui->tile_theme.icon_backplate)
         mui->tile_theme.icon_backplate = GFX_SURFACE_HANDLE(mui->textures.selection_medium);
      mui->tile_theme.play_icon = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_RESUME]);
      mui->tile_theme.back_icon = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_BACK]);
      mui->tile_theme.sort_icon[0] = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_ASCENDING]);
      mui->tile_theme.sort_icon[1] = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_DESCENDING]);
      mui->tile_theme.view_icon[0] = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_GRID]);
      mui->tile_theme.view_icon[1] = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_LIST]);
      mui->tile_theme.chevron_icon = GFX_SURFACE_HANDLE(mui->textures.browser_icons[MUI_BROWSER_CHEVRON]);
      mui->tile_theme.check_icon = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]);
      mui->tile_theme.draw_switch = config_get_ptr()->bools.menu_materialui_switch_icons &&
            GFX_SURFACE_HANDLE(mui->textures.selection) ? materialui_sort_switch : NULL;
      if (menu_tiles_draw_frame(video_info,
               quick ? mui->font_data.list.font : mui->font_data.hint.font,
               GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_POINTER]), mui->cursor_size,
               &mui->tile_theme))
      {
         if (!quick || !video_info->menu.msgbox || menu_quick_dialog_drawn())
            return;
         quick_dialog = true;
      }
   }
   mui->changed_setting_color = video_info->menu.changed_setting_color;
   /* Keep automatic highlights within the Virtual Boy palette.
    * An explicitly chosen RGB tint still takes precedence. */
   if (mui->color_theme == MATERIALUI_THEME_VIRTUAL_BOY
         && mui->changed_setting_color == MENU_CHANGED_SETTING_COLOR_AUTO)
      mui->changed_setting_color = MENU_CHANGED_SETTING_COLOR_OFF;

   /* If menu screensaver is active, draw
    * screensaver and return */
   if (mui->flags & MUI_FLAG_SHOW_SCREENSAVER)
   {
      menu_screensaver_frame(mui->screensaver,
            video_info, p_disp);
      return;
   }

   /* Snapshot context generation — if materialui_context_destroy()
    * runs on the main thread while we are mid-render on the
    * video thread, the generation will change and we must
    * abandon the frame to avoid use-after-free on freed
    * textures and fonts. */
   {
      uint32_t ctx_gen = mui->context_generation;

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, true, false);

   menu_media_controls_frame(&mui->media, mui->previous_picture != NULL);

   /* Guard: bail if context was destroyed after we started */
   if (ctx_gen != mui->context_generation)
      return;

   mymat = gfx_display_icon_mvp(p_disp, userdata);

   /* Use one layout snapshot for both texture selection and drawing.
    * Media controls can change bar visibility at the start of a frame. */
   {
      uintptr_t tex_list[MUI_FRAME_TEXTURE_COUNT];
      uintptr_t tex_bg = libretro_running ? 0 : GFX_SURFACE_HANDLE(mui->textures.bg);
      bool show_bars = !menu_media_view(&mui->media)->statusbars_hidden;
      unsigned nav_dims = show_bars ? materialui_visible_nav_dims(mui) : 0;

      /* Unset navigation tabs also index slot zero (the pointer). */
      if (nav_dims || cursor_visible)
         tex_list[MUI_TEXTURE_POINTER] =
               GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_POINTER]);
      if (show_bars)
      {
         unsigned tex_end = video_info->battery_level_enable
               ? ARRAY_SIZE(tex_list) : MUI_TEXTURE_BATTERY_CRITICAL;
         unsigned tex_i = nav_dims ? MUI_TEXTURE_TAB_MAIN : MUI_TEXTURE_BACK;
         for (; tex_i < tex_end; tex_i++)
            tex_list[tex_i] = GFX_SURFACE_HANDLE(mui->textures.list[tex_i]);
      }

      if (ctx_gen != mui->context_generation)
         goto ctx_destroyed;

   /* Clear text */
   font_driver_bind_block(mui->font_data.title.font,
         &mui->font_data.title.raster_block);
   mui->font_data.title.raster_block.carr.coords.vertices = 0;
   font_driver_bind_block(mui->font_data.list.font,
         &mui->font_data.list.raster_block);
   mui->font_data.list.raster_block.carr.coords.vertices = 0;
   font_driver_bind_block(mui->font_data.hint.font,
         &mui->font_data.hint.raster_block);
   mui->font_data.hint.raster_block.carr.coords.vertices = 0;

   if (quick_dialog)
      goto draw_confirmation;

   /* Single-click playlist button hold delay */
   if (     mui->transition_alpha_lock
         && mui->draw_entry_hold_until
         && menu_driver_get_current_time() >= mui->draw_entry_hold_until)
   {
      materialui_restore_list_alpha(mui, true);
   }

   /* Update line ticker(s) */
   if (menu_ticker_smooth)
   {
      mui->ticker_smooth.idx       = p_anim->ticker_pixel_idx;
      mui->ticker_smooth.type_enum = menu_ticker_type;
      mui->flags                  |= MUI_FLAG_USE_SMOOTH_TICKER;
   }
   else
   {
      mui->ticker.idx              = p_anim->ticker_idx;
      mui->ticker.type_enum        = menu_ticker_type;
   }

   /* Determine whether a selection marker 'shadow'
    * should be drawn
    * > Improves selection marker visibility when
    *   running with a transparent background */
   if (libretro_running && (menu_framebuffer_opacity < 1.0f))
      mui->flags |=  MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW;
   else
      mui->flags &= ~MUI_FLAG_SHOW_SELECTION_MARKER_SHADOW;

   /* Handle any transparency adjustments required
    * by menu transition animations */
   materialui_colors_set_transition_alpha(mui);

   /* The viewer owns the whole viewport, including frames where the
    * next image is pending. Never submit the browser underneath it. */
   if (*mui->browser_path && (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
      goto draw_viewer;

   /* Get x offset for list items, required by
    * menu transition 'slide' animations */
   list_x_offset = (int)(mui->transition_x_offset * (float)((int)video_width - (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims)));

   /* Draw background */
   materialui_render_background(mui, tex_bg, p_disp,
         userdata,
         video_info->dims,
         libretro_running,
         menu_wallpaper_opacity,
         menu_framebuffer_opacity);

   /* Draw landscape border
    * (does nothing in portrait mode, or if landscape
    * optimisations are disabled) */
   materialui_render_landscape_border(mui,
         p_disp,
         userdata,
         video_info->dims,
         header_height, list_x_offset);

#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_testing())
   {
      menu_pad_draw(p_disp, userdata, video_info->dims, mui->font_data.list.font,
            0, (int)video_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims),
            header_height, (int)video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims));
      goto flush_list;
   }
#endif
   if (mui->popup.rows)
   {
      size_t j;
      float tint[16];
      rarch_setting_t *dropdown_setting = NULL;
      float scroll = mui->scroll_y;
      int inset = (int)mui->margin / 4;
      hex32_to_rgba_normalized(mui->colors.list_text >> 8, tint, 0.065f * mui->transition_alpha);
      mui->scroll_y = 0;
      for (j = 0; j < mui->popup.count; j++)
      {
         materialui_popup_row_t *row = &mui->popup.rows[j];
         if (row->group_height > 2 * inset)
            materialui_draw_indicator(mui, p_disp, userdata, video_info->dims,
                  (int)row->node.x + inset, (int)(header_height + row->group_top) + inset,
                  (int)row->node.entry_width - 2 * inset, (int)row->group_height - 2 * inset,
                  mui->margin * 5 / 4, tint);
         if (j == mui->popup.anchor)
            materialui_render_selection_highlight(mui, p_disp, userdata, video_info->dims,
                  header_height, 0, j, mui->popup.parent_grouped,
                  mui->colors.list_highlighted_background,
                  mui->colors.selection_marker_shadow_top,
                  mui->colors.selection_marker_shadow_bottom);
         materialui_render_default_layout(mui, userdata, video_info->dims,
               &row->node, &row->entry, !string_is_empty(row->entry.rich_label)
                  ? row->entry.rich_label : row->entry.path,
               j == mui->popup.anchor, false, header_height, 0, &dropdown_setting);
      }
      mui->scroll_y = scroll;
      goto flush_list;
   }
   {
      unsigned icon = materialui_empty_message_icon(list);
      if (icon != MUI_TEXTURE_LAST)
      {
         materialui_render_empty_message(mui, p_disp, userdata, video_info->dims,
               header_height, list_x_offset, 0, icon, list->list[0].path);
         goto flush_list;
      }
   }
#ifdef HAVE_REMOTE_RETROPAD
   if (mui->pad_height && p_disp->dispctx && p_disp->dispctx->scissor_begin
         && p_disp->dispctx->scissor_end)
   {
      clip_pad = true;
      gfx_display_scissor_begin(p_disp, userdata, video_info->dims, 0, header_height,
            VIDEO_SCALE_PACK(video_width, materialui_list_view_height(mui, video_height, header_height)));
   }
#endif
   grouped = list && menu_has_settings_groups(MENU_LIST_GET(menu_list, 0), MENU_SETTINGS);
   if (grouped)
      materialui_settings_surfaces(mui, p_disp, userdata, video_info->dims,
            list, list_x_offset);

   if (mui->mouse_hover_row && mui->mouse_hover_row - 1 != selection
         && materialui_mouse_hover(mui) && mui->transition_alpha >= 1.0f)
      materialui_render_selection_highlight(mui, p_disp, userdata, video_info->dims,
            header_height, list_x_offset, mui->mouse_hover_row - 1, grouped,
            mui->colors.row_hover_color, NULL, NULL);

   /* Draw 'short press' touch feedback highlight */
   materialui_render_entry_touch_feedback(
         mui, p_disp, userdata, menu_input, list, VIDEO_SCALE_PACK(video_width,
               video_height),
         header_height, list_x_offset, selection, grouped);

   /* Draw 'highlighted entry' selection box */
   materialui_render_selection_highlight(
         mui,
         p_disp,
         userdata, video_info->dims,
         header_height, list_x_offset, selection, grouped,
         mui->colors.list_highlighted_background,
         mui->colors.selection_marker_shadow_top,
         mui->colors.selection_marker_shadow_bottom);

   /* Draw menu list
    * > Must update scrollbar draw position before
    *   list is rendered
    * > We handle the scrollbar in a separate step
    *   like this because we need to track its
    *   position in order to enable fast navigation
    *   via scrollbar 'dragging' */
   if (mui->flags & MUI_FLAG_SCROLLBAR_ACTIVE)
      materialui_update_scrollbar(mui, video_info->dims,
            header_height, list_x_offset);

   if (list && (list->size || list->browser_status))
      materialui_render_menu_list(mui, p_disp,
            userdata, selection,
            video_info->dims, video_info->menu.flags, list_x_offset);

#ifdef HAVE_REMOTE_RETROPAD
   if (clip_pad)
   {
      int top = header_height + materialui_list_view_height(mui, video_height, header_height);
      font_flush(video_info->dims, &mui->font_data.list);
      font_flush(video_info->dims, &mui->font_data.hint);
      p_disp->dispctx->scissor_end(userdata, video_info->dims);
      if (!menu_pad_binding())
         menu_pad_draw(p_disp, userdata, video_info->dims, mui->font_data.list.font,
               0, video_width, top, top + mui->pad_height);
   }
   else if (menu_pad_column() && !menu_pad_binding() && !mui->popup.rows)
   {
      int right = (int)video_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)
            - (int)mui->landscape_optimization.border_width;
      menu_pad_draw(p_disp, userdata, video_info->dims, mui->font_data.list.font,
            right - mui->analog_column, right, header_height,
            (int)video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims));
   }
   else if (menu_pad_visible() && !menu_pad_binding() && !mui->popup.rows)
      menu_pad_draw(p_disp, userdata, video_info->dims, mui->font_data.list.font,
            0, (int)video_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims),
            header_height + (int)(mui->content_height - mui->scroll_y), (int)video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims));
#endif
flush_list:
   /* Flush first layer of text
    * > Menu list only uses list and hint fonts */
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &mui->font_data.list);
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &mui->font_data.hint);

   if (!mui->popup.rows && list && selection < list->size
         && menu_setting_has_input_preview(menu_state_get_ptr()->stick_preview.id))
   {
      materialui_node_t *node = (materialui_node_t*)list->list[selection].userdata;
      if (node)
         menu_stick_preview_draw(p_disp, userdata, video_info->dims,
               (int)(node->layout.x + node->layout.entry_width) + mui->analog_column,
               header_height, (int)video_height - VIDEO_SCALE_H(mui->nav_bar_layout_dims),
               (int)(header_height - mui->scroll_y + node->layout.y
                  + node->layout.entry_height / 2), mui->analog_column, NULL);
   }

draw_viewer:
   /* Draw fullscreen thumbnails, if currently active
    * > Must be done *after* we flush the first layer
    *   of text */
   materialui_render_fullscreen_thumbnails(mui, p_disp, userdata,
         video_info->dims, header_height, selection);
   if (!menu_media_view(&mui->media)->visible || menu_media_view(&mui->media)->image ||
         !menu_media_view(&mui->media)->playback.seekable || menu_media_view(&mui->media)->playback.duration_us <= 0)
      mui->scrub_progress = 0.0f;
   if (mui->media_button_count && (!menu_media_view(&mui->media)->visible ||
         mui->media_button_count != GFX_MEDIA_COUNT(menu_media_view(&mui->media)->layout)))
      memset(mui->media_buttons, 0, sizeof(mui->media_buttons));
   mui->media_button_count = menu_media_view(&mui->media)->visible
         ? GFX_MEDIA_COUNT(menu_media_view(&mui->media)->layout) : 0;
   menu_media_controls_draw_custom(&mui->media, p_disp, userdata,
         video_info->dims, mui->font_data.hint.font,
         materialui_draw_media_button,
         materialui_draw_media_timeline, mui);
   materialui_draw_media_tip(mui,p_disp,video_info);
   if (menu_media_view(&mui->media)->settings_preview)
   {
      unsigned column = materialui_settings_preview_width(mui, video_width);
      unsigned height = materialui_list_view_height(mui, video_height, header_height);
      unsigned pad = MIN(mui->margin / 2, column / 8);
      unsigned preview_height = MIN(video_height / 4, height);
      if (column > 2 * pad && preview_height)
      {
         unsigned right = video_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)
               - mui->browser_pane_width - mui->landscape_optimization.border_width;
         gfx_thumbnail_draw_shader(userdata, video_info->dims, mui->browser_thumbnail,
               (float)(right - column + pad),
               header_height + (height - preview_height) / 2.0f,
               VIDEO_SCALE_PACK(column - 2 * pad, preview_height),
               GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
      }
   }

   /* The camera preview, at the foot of the entries clear of the
    * navigation bar: the camera page is a few entries tall. */
   if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_camera_preview_update(&mui->thumbnails.camera))
   {
      unsigned right  = video_width;
      unsigned bottom = video_height;
      unsigned w      = (video_height > video_width)
         ? video_width * 3 / 4 : video_width * 2 / 5;
      unsigned h      = w * 3 / 4;
      unsigned margin = mui->margin;
      if (mui->nav_bar.location == MUI_NAV_BAR_LOCATION_RIGHT)
         right  -= MIN(right, mui->nav_bar.width);
      else if (mui->nav_bar.location == MUI_NAV_BAR_LOCATION_BOTTOM)
         bottom -= MIN(bottom, mui->nav_bar.width);
      menu_camera_preview_draw(&mui->thumbnails.camera, userdata,
            video_info->dims,
            (float)((int)right - (int)w - (int)margin),
            (float)((int)bottom - (int)h - (int)margin),
            VIDEO_SCALE_PACK(w, h));
   }

   /* Draw title + system bar */
   if (menu_media_view(&mui->media)->statusbars_hidden && mui->artwork_position_until
         && *mui->entry_index_str)
   {
      if (menu_driver_get_current_time() >= mui->artwork_position_until)
         mui->artwork_position_until = 0;
      else
      {
         int width = materialui_entry_index_width(mui);
         unsigned h = mui->sys_bar_height;
         unsigned w = width + 2 * mui->sys_bar_margin;
         int y = mui->sys_bar_margin;
         if (width > 0 && h && w <= video_width && y + h <= video_height)
         {
            materialui_draw_indicator(mui, p_disp, userdata, video_info->dims,
                  (video_width - w) / 2, y, w, h, h * MUI_CORNER / MUI_MASK_SIZE,
                  mui->colors.sys_bar_background);
            gfx_display_draw_text(mui->font_data.hint.font, mui->entry_index_str,
                  video_width / 2, y + h / 2 + mui->font_data.hint.line_centre_offset,
                  video_info->dims, mui->colors.sys_bar_text, TEXT_ALIGN_CENTER,
                  1.0f, false, 0.0f, false);
         }
      }
   }
   if (show_bars)
   {
      materialui_render_header(mui, tex_list, menu_st, menu_list,
            video_info, p_disp, userdata,
            nav_dims, mymat);

      /* Draw navigation bar */
      if (nav_dims)
         materialui_render_nav_bar(mui, tex_list, p_disp, userdata,
               video_info->dims, mymat);
   }

   /* Flush second layer of text
    * > Title + system bar only use title and hint fonts */
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &mui->font_data.title);
   font_flush(VIDEO_SCALE_PACK(video_width,
         video_height), &mui->font_data.hint);

   if (mui->popup.rows && list)
      materialui_popup_draw(mui, p_disp, userdata, video_info->dims, list, selection);
   menu_tiles_draw_transition(video_info, mui->tile_theme.background);

   /* Handle onscreen keyboard */
   if (menu_input_dialog_get_display_kb())
   {
      size_t _len;
      /* As long as the text the box wraps and keeps */
      char msg[MENU_LABEL_MAX_LENGTH];
      const char *text;
      const char *str                = menu_input_dialog_get_buffer();
      const char *label              = input_driver_text_entry_label();

      /* Darken screen */
      gfx_display_set_alpha(
            mui->colors.screen_fade, 0.95f);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            0, 0,
            video_info->dims,
            video_info->dims,
            mui->colors.screen_fade,
            NULL);

      /* Draw message box: from the text last wrapped while it is
       * unchanged */
      if (     mui->box_wrap.len
            && menu_input_dialog_text_is(mui->box_wrap.text,
               mui->box_wrap.len, label, str))
         text = mui->box_wrap.text;
      else
      {
         _len = 0;
         strlcpy_append(msg, sizeof(msg), &_len, label);
         strlcpy_append(msg, sizeof(msg), &_len, "\n");
         strlcpy_append(msg, sizeof(msg), &_len, (str && *str) ? str : " ");
         text = msg;
      }
      materialui_render_messagebox(mui,
            p_disp,
            userdata, video_info->dims,
            video_height / 4, text, true, true,
            mymat);

      materialui_draw_keyboard(mui, p_disp, userdata, video_info->dims,
            menu_st->osk_grid, input_driver_keyboard_textbox_focus()
               ? 44 : menu_st->osk_ptr);

      /* Flush message box & osk text
       * > Message box & osk only use list font */
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &mui->font_data.list);
   }

   /* Draw message box */
draw_confirmation:
   if (video_info->menu.msgbox)
   {
      /* Darken screen */
      gfx_display_set_alpha(
            mui->colors.screen_fade, 0.75f);
      gfx_display_draw_quad(
            p_disp,
            userdata,
            video_info->dims,
            0, 0,
            video_info->dims,
            video_info->dims,
            mui->colors.screen_fade,
            NULL);

      /* Draw message box */
#ifdef HAVE_REMOTE_RETROPAD
      if (menu_pad_binding())
         menu_pad_prompt(p_disp, userdata, video_info->dims, mui->font_data.list.font);
      else
#endif
         materialui_render_messagebox(mui,
               p_disp,
               userdata, video_info->dims,
               video_height / 2, video_info->menu.msgbox, false, false,
               mymat);

      /* Flush message box text
       * > Message box only uses list font */
      font_flush(VIDEO_SCALE_PACK(video_width,
            video_height), &mui->font_data.list);
   }

   {
      menu_grid_palette_t palette;
      palette.background = mui->tile_theme.background;
      palette.text       = mui->tile_theme.text >> 8;
      palette.accent     = menu_grid_rgb(mui->colors.list_icon);
      palette.data       = mui;
      palette.back       = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_BACK]);
      palette.search     = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_SEARCH]);
      palette.check      = GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_CHECKMARK]);
      palette.hint       = mui->colors.list_hint_text >> 8;
      palette.rounded    = materialui_grid_rounded;
      palette.core_tabs  = materialui_core_tabs;
      menu_grid_gpu(p_disp, userdata, video_info->dims, MENU_GRID_MATERIAL, mui->font_data.list.font, &palette);
   }

   /* Draw mouse cursor */
   if (     cursor_visible
         && (mui->flags & MUI_FLAG_SHOW_MOUSE)
         && (mui->pointer.type != MENU_POINTER_DISABLED))
   {
      float color_white[16] = {
         1.0f, 1.0f, 1.0f, 1.0f,
         1.0f, 1.0f, 1.0f, 1.0f,
         1.0f, 1.0f, 1.0f, 1.0f,
         1.0f, 1.0f, 1.0f, 1.0f
      };

      gfx_display_draw_cursor(
            p_disp,
            userdata,
            video_info->dims,
            cursor_visible,
            color_white,
            mui->cursor_size,
            tex_list[MUI_TEXTURE_POINTER],
            VIDEO_POS_X(mui->pointer.pos),
            VIDEO_POS_Y(mui->pointer.pos));
   }

   /* Undo any transparency adjustments caused
    * by menu transition animations */
   materialui_colors_reset_transition_alpha(mui);

   /* Guard: bail if context was destroyed during the draw pass */
   if (ctx_gen != mui->context_generation)
      goto ctx_destroyed;

   /* First-frame init done — subsequent frames are normal.
    * Cleared here (not on entry) so that a context-destroyed
    * mid-frame leaves the flag set for the retry. */
   mui->flags &= ~MUI_FLAG_FIRST_FRAME;

   /* Unbind fonts */
   font_driver_bind_block(mui->font_data.title.font, NULL);
   font_driver_bind_block(mui->font_data.list.font, NULL);
   font_driver_bind_block(mui->font_data.hint.font, NULL);

   if (video_st->current_video && video_st->current_video->set_viewport)
      video_st->current_video->set_viewport(
            video_st->data, video_info->dims, false, true);

ctx_destroyed:
   ; /* no-op — reached if context was destroyed mid-frame */

   } /* end of texture snapshot scope */
   } /* end of context generation scope */
}

/* Determines current list view type, based on
 * whether current menu is a playlist, and whether
 * user has enabled playlist thumbnails */
static void materialui_set_list_view_type(materialui_handle_t *mui,
      struct menu_state *menu_st,
      unsigned thumbnail_view_portrait,
      unsigned thumbnail_view_landscape)
{
   if (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
   {
      mui->list_view_type = MUI_LIST_VIEW_SAVESTATE;
      mui->flags         &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
   }
   else if ( !(mui->flags & MUI_FLAG_IS_PLAYLIST)
         && (!(mui->flags & MUI_FLAG_IS_EXPLORE_LIST)))
   {
      /* This is not a playlist - set default list
       * view and register that primary thumbnail
       * is disabled */
      mui->list_view_type  =  MUI_LIST_VIEW_DEFAULT;
      mui->flags          &= ~MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE;
   }
   else
   {
      /* This is a playlist - set non-thumbnail view
       * by default (saves checks later) */
      mui->list_view_type = MUI_LIST_VIEW_PLAYLIST;

      /* Check whether primary thumbnail is enabled */
      if (     !(mui->flags & MUI_FLAG_PRIMARY_THUMBNAIL_BLOCKED)
            && gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT))
      {
         mui->flags |= MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE;

         /* Get thumbnail view mode based on current
          * display orientation */
         if (mui->flags & MUI_FLAG_IS_PORTRAIT)
         {
            switch (thumbnail_view_portrait)
            {
               case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_SMALL:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LIST_MEDIUM:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DUAL_ICON:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DISABLED:
               default:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST;
                  break;
            }
         }
         else
         {
            switch (thumbnail_view_landscape)
            {
               case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_SMALL:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_MEDIUM:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_LARGE:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DESKTOP:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP;
                  break;
               case MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DISABLED:
               default:
                  mui->list_view_type = MUI_LIST_VIEW_PLAYLIST;
                  break;
            }
         }
      }

      /* Use default list with icons in Explore without thumbnails */
      if (     (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST)
            && (mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
         mui->list_view_type = MUI_LIST_VIEW_DEFAULT;
   }

   /* List view type has changed -> assign
    * relevant function pointers */
   switch (mui->list_view_type)
   {
      case MUI_LIST_VIEW_PLAYLIST:
         materialui_compute_entries_box       = materialui_compute_entries_box_playlist_list;
         materialui_render_process_entry      = materialui_render_process_entry_default;
         materialui_render_menu_entry         = materialui_render_menu_entry_playlist_list;
         materialui_render_selected_entry_aux = NULL;
         break;
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL:
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM:
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE:
         materialui_compute_entries_box       = materialui_compute_entries_box_playlist_list;
         materialui_render_process_entry      = materialui_render_process_entry_playlist_thumb_list;
         materialui_render_menu_entry         = materialui_render_menu_entry_playlist_list;
         materialui_render_selected_entry_aux = NULL;
         break;
      case MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON:
         materialui_compute_entries_box       = materialui_compute_entries_box_playlist_dual_icon;
         materialui_render_process_entry      = materialui_render_process_entry_playlist_dual_icon;
         materialui_render_menu_entry         = materialui_render_menu_entry_playlist_dual_icon;
         materialui_render_selected_entry_aux = NULL;
         break;
      case MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP:
         materialui_compute_entries_box       = materialui_compute_entries_box_playlist_desktop;
         materialui_render_process_entry      = materialui_render_process_entry_playlist_desktop;
         materialui_render_menu_entry         = materialui_render_menu_entry_playlist_desktop;
         materialui_render_selected_entry_aux = materialui_render_selected_entry_aux_playlist_desktop;
         break;
      case MUI_LIST_VIEW_SAVESTATE:
         materialui_compute_entries_box       = materialui_compute_entries_box_savestate_list;
         materialui_render_process_entry      = materialui_render_process_entry_savestate_list;
         materialui_render_menu_entry         = materialui_render_menu_entry_savestate_list;
         materialui_render_selected_entry_aux = materialui_render_selected_entry_aux_savestate_list;
         break;
      case MUI_LIST_VIEW_DEFAULT:
      default:
         materialui_compute_entries_box       = materialui_compute_entries_box_default;
         materialui_render_process_entry      = materialui_render_process_entry_default;
         materialui_render_menu_entry         = materialui_render_menu_entry_default;
         materialui_render_selected_entry_aux = NULL;
         break;
   }
}

/* Determines whether landscape optimisations should
 * be applied, and calculates appropriate landscape
 * entry margin size */
static void materialui_set_landscape_optimisations_enable(
      materialui_handle_t *mui)
{
   /* In landscape orientations, menu lists are too wide
    * (to the extent that they are rather uncomfortable
    * to look at...)
    * > Depending upon user configuration, we therefore
    *   use additional padding at the left/right sides of
    *   the screen */

   /* Disable optimisations by default */
   mui->landscape_optimization.enabled      = false;
   mui->landscape_optimization.border_width = 0;
   mui->landscape_optimization.entry_margin = 0;

   /* Early out if current orientation is portrait */
   if (mui->flags & MUI_FLAG_IS_PORTRAIT)
      return;

   /* Check whether optimisations are enabled, globally
    * or for current list view type */
   switch (mui->last_landscape_layout_optimization)
   {
      case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_ALWAYS:
         mui->landscape_optimization.enabled = true;
         break;
      case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_EXCLUDE_THUMBNAIL_VIEWS:

         switch (mui->list_view_type)
         {
            case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL:
            case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM:
            case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE:
            case MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON:
            case MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP:
               mui->landscape_optimization.enabled = false;
               break;
            case MUI_LIST_VIEW_PLAYLIST:
            case MUI_LIST_VIEW_DEFAULT:
            default:
               mui->landscape_optimization.enabled = true;
               break;
         }

         break;

      case MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED:
      default:
         mui->landscape_optimization.enabled = false;
         break;
   }

   /* Calculate landscape border size, if required */
   if (mui->landscape_optimization.enabled)
   {
      /* After testing various approaches, it seems that
       * simply enforcing a 4:3 aspect ratio produces the
       * best results */
      const float base_aspect = 4.0f / 3.0f;
      float landscape_margin  =
            ((float)(VIDEO_SCALE_W(mui->last_dims) - VIDEO_SCALE_W(mui->nav_bar_layout_dims)) -
                  (base_aspect * (float)VIDEO_SCALE_H(mui->last_dims))) / 2.0f;

      if (landscape_margin > 1.0f)
      {
         /* When landscape optimisations are active,
          * we increase the effective width of the list
          * view by up to 'mui->margin', and any remaining
          * 'landscape_margin' space is filled with a
          * (shadow gradient) border */
         float entry_margin = (landscape_margin >= (float)mui->margin)
                     ? (float)mui->margin : landscape_margin;
         float border_width = landscape_margin - entry_margin;
         /* Note: In all cases, we want to round down
          * when converting these to integers */
         mui->landscape_optimization.entry_margin = (unsigned)entry_margin;
         mui->landscape_optimization.border_width = (unsigned)border_width;
      }
      /* If margin is less than 1px, disable optimisations */
      else
         mui->landscape_optimization.enabled = false;
   }
}

/* Initialises status bar, determining current
 * enable state based on view mode and user
 * configuration */
static void materialui_status_bar_init(materialui_handle_t *mui,
      settings_t *settings)
{
   bool playlist_show_sublabels = settings->bools.playlist_show_sublabels;
   uintptr_t          alpha_tag = (uintptr_t)&mui->status_bar.alpha;

   /* Kill any existing fade in animation */
   if (   (mui->flags & MUI_FLAG_STATUSBAR_ENABLED)
       || (mui->status_bar.alpha > 0.0f))
      gfx_animation_kill_by_tag(&alpha_tag);

   /* Reset base parameters */
   mui->flags                                 &= ~MUI_FLAG_STATUSBAR_CACHED;
   mui->status_bar.last_selected               = 0;
   mui->status_bar.delay_timer                 = 0.0f;
   mui->status_bar.alpha                       = 0.0f;
   mui->status_bar.height                      = 0;
   mui->status_bar.str[0]                      = '\0';

   /* Determine enable state */
   if (    (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP)
         && playlist_show_sublabels)
      mui->flags |=  MUI_FLAG_STATUSBAR_ENABLED;
   else
      mui->flags &= ~MUI_FLAG_STATUSBAR_ENABLED;

   if (mui->flags & MUI_FLAG_STATUSBAR_ENABLED)
      mui->status_bar.height = (unsigned)(((float)mui->font_data.hint.line_height * 1.6f) + 0.5f);
}

/* Determines appropriate thumbnail dimensions based
 * on current list view type */
static void materialui_set_thumbnail_dimensions(materialui_handle_t *mui)
{
   switch (mui->list_view_type)
   {
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL:
         /* Maximum height is just standard icon size */
         mui->thumbnail_height_max = mui->icon_size;
         /* Set thumbnail width based on max height */
         mui->thumbnail_width_max =
               (unsigned)(((float)mui->thumbnail_height_max *
                     MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
         break;
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM:
         /* Maximum height corresponds to text height when
          * showing full playlist sublabel metadata
          * (core association + runtime info)
          * > One line of list text + three lines of
          *   hint text + padding */
         mui->thumbnail_height_max =
               mui->font_data.list.line_height +
               (3 * mui->font_data.hint.line_height) +
               (mui->dip_base_unit_size / 10);

         /* Set thumbnail width based on max height
          * Note: We're duplicating this calculation each time
          * for consistency - some view modes will require
          * something different, and we want each case to
          * be self-contained */
         mui->thumbnail_width_max =
               (unsigned)(((float)mui->thumbnail_height_max *
                     MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
         break;

      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE:
         /* Maximum height corresponds to twice the
          * text height when showing full playlist sublabel
          * metadata (core association + runtime info)
          * > Two lines of list text + three lines of
          *   hint text (no padding) */
         mui->thumbnail_height_max =
               (mui->font_data.list.line_height +
                (3 * mui->font_data.hint.line_height)) * 2;

         /* Set thumbnail width based on max height */
         mui->thumbnail_width_max =
               (unsigned)(((float)mui->thumbnail_height_max *
                     MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
         break;

      case MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON:
         {
            /* This view shows two thumbnail icons
             * side-by-side across the full width of
             * the list area */

            /* > Get total usable width
             *   (list view width minus padding between
             *   and either side of thumbnails) */
            int usable_width =
                  (int)VIDEO_SCALE_W(mui->last_dims) - (int)(mui->margin * 3) -
                  (int)(mui->landscape_optimization.border_width * 2) -
                  (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims);

            /* Sanity check */
            if (usable_width < 2)
            {
               mui->thumbnail_width_max  = 0;
               mui->thumbnail_height_max = 0;
            }
            else
            {
               /* Get maximum thumbnail width */
               mui->thumbnail_width_max = (usable_width >> 1);

               /* Set thumbnail height based on max width */
               mui->thumbnail_height_max =
                     (unsigned)(((float)mui->thumbnail_width_max *
                           (1.0f / MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO)) + 0.5f);
            }
         }
         break;

      case MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP:
         {
            /* This view shows two thumbnail icons
             * for the selected entry, one below the
             * other across the full height of the
             * list area */

            /* > Get total usable height
             *   (list view height minus vertical padding
             *    between thumbnails minus status bar height) */
            gfx_display_t *p_disp  = disp_get_ptr();
            unsigned header_height = p_disp->header_height;
            int usable_height      = (int)VIDEO_SCALE_H(mui->last_dims) - (int)header_height -
                  (int)(mui->margin * 3) - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) -
                  (int)mui->status_bar.height;

            /* Sanity check */
            if (usable_height < 2)
            {
               mui->thumbnail_width_max  = 0;
               mui->thumbnail_height_max = 0;
            }
            else
            {
               /* Get maximum thumbnail height */
               mui->thumbnail_height_max = (usable_height >> 1);

               /* Set thumbnail width based on max height */
               mui->thumbnail_width_max  =
                     (unsigned)(((float)mui->thumbnail_height_max *
                           MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
            }
         }
         break;

      case MUI_LIST_VIEW_SAVESTATE:
         mui->thumbnail_height_max =
               (mui->font_data.list.line_height +
                (3 * mui->font_data.hint.line_height)) * 4;

         /* Set thumbnail width based on max height */
         mui->thumbnail_width_max =
               (unsigned)(((float)mui->thumbnail_height_max *
                     MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);

         /* Limit size to half screen width in landscape and full in portrait,
          * and vice versa */
         {
            unsigned usable_width  =
                  (int)(VIDEO_SCALE_W(mui->last_dims)) -
                  (int)(mui->margin * 3) -
                  (int)(mui->landscape_optimization.border_width * 2) -
                  (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims);

            unsigned usable_height =
                  (int)VIDEO_SCALE_H(mui->last_dims) - (int)disp_get_ptr()->header_height -
                  (int)(mui->margin * 2) - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) -
                  (int)mui->status_bar.height;

            if (mui->flags & MUI_FLAG_IS_PORTRAIT)
            {
               unsigned half_height = (usable_height >> 1);
               if (usable_height > half_height)
                  usable_height = half_height;
            }
            else
            {
               unsigned half_width = (usable_width >> 1);
               if (usable_width > half_width)
                  usable_width = half_width;
            }

            if (mui->thumbnail_width_max >= usable_width)
            {
               mui->thumbnail_width_max  = usable_width;
               mui->thumbnail_height_max =
                     (unsigned)(((float)mui->thumbnail_width_max /
                           MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
            }

            if (mui->thumbnail_height_max >= usable_height)
            {
               mui->thumbnail_height_max = usable_height;
               mui->thumbnail_width_max  =
                     (unsigned)(((float)mui->thumbnail_height_max *
                           MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO) + 0.5f);
            }
         }
         break;

      case MUI_LIST_VIEW_PLAYLIST:
      case MUI_LIST_VIEW_DEFAULT:
      default:
         /* Not required, but might as well zero
          * out thumbnail dimensions... */
         mui->thumbnail_height_max = 0;
         mui->thumbnail_width_max  = 0;
         break;
   }

   /* Leave at least half the padded row for the title and metadata. */
   if (materialui_is_thumbnail_list(mui))
   {
      int available = (int)VIDEO_SCALE_W(mui->last_dims)
            - (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims)
            - 2 * (int)mui->landscape_optimization.border_width
            - 3 * (int)mui->margin;
      unsigned limit = (unsigned)MAX(0, available / 2);
      if (mui->thumbnail_width_max > limit)
      {
         mui->thumbnail_width_max = limit;
         mui->thumbnail_height_max = (unsigned)(limit /
               MUI_THUMBNAIL_DEFAULT_ASPECT_RATIO + 0.5f);
      }
   }
}

#if MUI_FORCE_ENABLE_SECONDARY
/* Checks global 'Secondary Thumbnail' option - if
 * currently set to 'OFF', changes value to
 * MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE
 * - Does not affect per-playlist thumbnail settings,
 *   i.e. a user with custom config may selectively
 *   force-disable secondary thumbnails regardless of
 *   list view mode
 * - Follows the existing precedent of automatically
 *   changing global settings->uints.menu_left_thumbnails
 *   value (i.e. XMB/Ozone already allow this parameter
 *   to be cycled via the 'scan' function)
 * - Returns false if secondary thumbnails cannot be
 *   enabled (due to per-playlist override) */
static bool materialui_force_enable_secondary_thumbnail(
      materialui_handle_t *mui, struct menu_state *menu_st,
      settings_t *settings)
{
   /* If secondary thumbnail is already enabled,
    * do nothing */
   if (gfx_thumbnail_is_enabled(
         menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
      return true;

   /* Secondary thumbnail is disabled
    * > Check if this is a global setting... */
   if (settings->uints.menu_left_thumbnails == 0)
   {
      /* > If possible, set secondary thumbnail
       *   type to MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE
       * > If primary thumbnail is already set to
       *   MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE, use
       *   MUI_DEFAULT_SECONDARY_THUMBNAIL_FALLBACK_TYPE
       *   instead */
      if (settings->uints.gfx_thumbnails ==
            MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE)
      {
         configuration_set_uint(settings,
               settings->uints.menu_left_thumbnails,
               MUI_DEFAULT_SECONDARY_THUMBNAIL_FALLBACK_TYPE);
      }
      else
      {
         configuration_set_uint(settings,
               settings->uints.menu_left_thumbnails,
               MUI_DEFAULT_SECONDARY_THUMBNAIL_TYPE);
      }
   }

   /* Final check - this will return true unless a
    * per-playlist override is in place */
   return gfx_thumbnail_is_enabled(
         menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT);
}
#endif

/* Determines whether dual thumbnails should be enabled
 * based on current list view mode, thumbnail dimensions
 * and screen size */
static void materialui_set_secondary_thumbnail_enable(materialui_handle_t *mui,
      struct menu_state *menu_st, settings_t *settings)
{
   if (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED)
   {
      mui->flags &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
      return;
   }

   switch (mui->list_view_type)
   {
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL:
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_MEDIUM:
      case MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_LARGE:
         /* List view has optional secondary thumbnails */
         {
            int usable_width     = 0;
            int thumbnail_margin = (int)mui->margin;
            bool menu_materialui_dual_thumbnail_list_view_enable =
                  settings->bools.menu_materialui_dual_thumbnail_list_view_enable;

            /* Disable by default */
            mui->flags &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;

            /* Check whether user has manually disabled
             * secondary thumbnails */
            if (!menu_materialui_dual_thumbnail_list_view_enable)
               return;

#if MUI_FORCE_ENABLE_SECONDARY
            /* Attempt to force enable secondary thumbnails if
             * global 'Secondary Thumbnail' type is set to OFF */
            if (!materialui_force_enable_secondary_thumbnail(mui, menu_st, settings))
               return;
#endif

            /* Secondary thumbnails are supported/enabled
             * Check whether screen has sufficient
             * width to display them */

            /* > Get total usable width */
            usable_width = (int)VIDEO_SCALE_W(mui->last_dims) - (int)(mui->margin * 2) -
                  (int)(mui->landscape_optimization.border_width * 2) -
                  (int)VIDEO_SCALE_W(mui->nav_bar_layout_dims);

            /* > Get remaining (text) width after drawing
             *   primary + secondary thumbnails */
            usable_width -= 2 * ((int)mui->thumbnail_width_max + thumbnail_margin);

            if (!gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
               break;

            /* > A secondary thumbnail may only be drawn
             *   if the remaining (text) width is greater
             *   than twice the thumbnail width */
            if (usable_width > (int)(mui->thumbnail_width_max * 2))
               mui->flags |=  MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
            else
               mui->flags &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
         }
         break;
      case MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON:
      case MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP:
#if MUI_FORCE_ENABLE_SECONDARY
         /* List view requires secondary thumbnails
          * > Attempt to force enable, but set
          *   MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED to 'true'
          *   regardless of the result since we still
          *   want 'missing thumbnail' images if
          *   thumbnails are actively disabled via
          *   a per-playlist override */
         materialui_force_enable_secondary_thumbnail(mui, menu_st, settings);
         mui->flags |=  MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
#else
         if (gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT))
            mui->flags |=  MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
         else
            mui->flags &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
#endif
         break;
      case MUI_LIST_VIEW_PLAYLIST:
      case MUI_LIST_VIEW_DEFAULT:
      default:
         /* List view has no thumbnails */
         mui->flags &= ~MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;
         break;
   }
}

/* Determines current list view mode based upon
 * display orientation and user config, then
 * applies view-dependent landscape display optimisations
 * and calculates appropriate thumbnail dimensions/settings.
 * Must be called when updating menu layout and
 * populating menu lists. */
/* Use scaled icon columns so increasing menu scale also makes the
 * layout compact. Reserve the pane for the whole folder, including
 * while the selection crosses a directory or a non-media file. */
static unsigned materialui_browser_pane_width(materialui_handle_t *mui,
      struct menu_state *menu_st)
{
   size_t i;
   menu_rows_t *list, *stack;
   const char *parent;
   unsigned width = VIDEO_SCALE_W(mui->last_dims);
   unsigned rail = VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   mui->browser_archived = false;
   if (!(mui->flags & MUI_FLAG_IS_FILE_LIST)
         || mui->list_view_type != MUI_LIST_VIEW_DEFAULT
         || !mui->browser_thumbnails_enabled || !mui->icon_size
         || !menu_st->entries.list)
      return 0;
   stack = MENU_LIST_GET(menu_st->entries.list, 0);
   if (!stack || !stack->size)
      return 0;
   parent = stack->list[stack->size - 1].path;
   if (!parent || !*parent)
      return 0;
   /* Compact rows need the same archive check even without a pane. */
   mui->browser_archived = materialui_directory_kind_for_path(parent) != MUI_DIRECTORY_NORMAL;
   if (width < rail + 15 * mui->icon_size
         || VIDEO_SCALE_H(mui->last_dims) < 6 * mui->icon_size)
      return 0;

   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   for (i = 0; list && i < list->size; i++)
      if (materialui_browser_can_preview(list->list[i].type,
               list->list[i].path, mui->browser_archived))
         return (width - rail) * 2 / 5;
   return 0;
}

static void materialui_update_list_view(materialui_handle_t *mui,
      struct menu_state *menu_st, settings_t *settings)
{
   materialui_set_list_view_type(mui, menu_st,
         settings->uints.menu_materialui_thumbnail_view_portrait,
         settings->uints.menu_materialui_thumbnail_view_landscape);
   materialui_set_landscape_optimisations_enable(mui);
   mui->browser_thumbnails_enabled =
         gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_RIGHT)
      || gfx_thumbnail_is_enabled(menu_st->thumbnail_path_data, GFX_THUMBNAIL_LEFT);
   mui->browser_pane_width = materialui_browser_pane_width(mui, menu_st);
   if (mui->browser_pane_width)
   {
      mui->landscape_optimization.enabled = false;
      mui->landscape_optimization.border_width = 0;
      mui->landscape_optimization.entry_margin = 0;
   }
   materialui_status_bar_init(mui, settings);
   materialui_set_thumbnail_dimensions(mui);
   materialui_set_secondary_thumbnail_enable(mui, menu_st, settings);

   /* Miscellaneous post-list-switch configuration:
    * > Set appropriate thumbnail stream delay */
   mui->thumbnail_stream_delay =
         (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP) ?
               MUI_THUMBNAIL_STREAM_DELAY_PLAYLIST_DESKTOP :
               MUI_THUMBNAIL_STREAM_DELAY_DEFAULT;
   gfx_thumbnail_set_stream_delay(mui->thumbnail_stream_delay);
   /* > Reset 'desktop'-layout last selected
    *   entry index (we only need to do this if
    *   list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP,
    *   but it's faster to always set the variable
    *   than it is to perform a check...) */
   mui->desktop_thumbnail_last_selection = 0;

   /* List view configuration complete - signal
    * that entry dimensions must be recalculated */
   mui->flags       |=  MUI_FLAG_NEED_COMPUTE;
}

typedef struct
{
   char pkg_dir[DIR_MAX_LENGTH];
   char fallback[PATH_MAX_LENGTH];
   char language[PATH_MAX_LENGTH];
} materialui_font_paths_t;

/* The three font sizes share one face and fallback for this layout. */
static const char *materialui_resolve_font_paths(materialui_font_paths_t *paths,
      const char *assets, const char *language)
{
   fill_pathname_join_special(paths->pkg_dir, assets, "pkg", sizeof(paths->pkg_dir));
   fill_pathname_menu_font(paths->fallback, sizeof(paths->fallback),
         assets, NULL);
   if (!language)
      return paths->fallback;

   fill_pathname_join_special(paths->language, paths->pkg_dir,
         language, sizeof(paths->language));
   return paths->language;
}

static void materialui_init_font(gfx_display_t *p_disp,
      font_data_impl_t *font_data, int font_size,
      bool video_is_threaded, const char *str_latin,
      const materialui_font_paths_t *paths, const char *fontpath,
      const char *wideglyph_str)
{
   font_data_t *old_font = font_data->font;

   /* Match the size actually loaded, including for tiny viewports. */
   if (font_size < GFX_DISPLAY_FONT_MIN_SIZE)
      font_size = GFX_DISPLAY_FONT_MIN_SIZE;

   /* Nothing to do if this is already the font that was asked for.
    * materialui_layout() also runs on a nav bar toggle and a
    * landscape-optimisation change, neither of which moves a font
    * size.
    *
    * Resolved above rather than below, so the path being compared is
    * the one that would be built. The wide-glyph sample follows the
    * menu language and is not refreshed by font_driver_sync_impl(),
    * so a change there falls through even when the face is
    * unchanged. */
   if (     font_data->wideglyph_str == wideglyph_str
         && font_driver_matches(font_data->font, fontpath, (float)font_size))
      return;

   /* We assume the average glyph aspect ratio is close to 3:4 */
   font_data->glyph_width    = (int)((font_size * (3.0f / 4.0f)) + 0.5f);

   /* Built before the old one is released, and the old one retired
    * rather than freed: materialui_layout() reaches here from
    * materialui_render(), which runs before the video driver's frame
    * function, so freeing the atlas outright can pull it out from
    * under a command list that still references it. Building first
    * also keeps the previous font in place if this fails. */
   font_data->font = gfx_display_font_file(p_disp,
         fontpath, font_size, video_is_threaded);

   if (!font_data->font)
      font_data->font = old_font;
   else if (old_font)
      font_driver_free_deferred(old_font);

   /* Follow the menu language, so a language change can rebuild this
    * where it stands instead of asking for a restart. */
   font_driver_set_language_font(font_data->font, paths->pkg_dir, paths->fallback);

   if (font_data->font)
   {
      /* Calculate a more realistic ticker_limit */
      int char_width                =
         font_driver_get_message_width(font_data->font, str_latin, 1, 1.0f);

      if (char_width > 0)
         font_data->glyph_width     = (unsigned)char_width;

      font_data->wideglyph_width    = 100;
      /* Kept so the derived metrics can be recomputed if the font is
       * rebuilt - a language switch picks a different face. */
      font_data->wideglyph_str      = wideglyph_str;
      font_data->metrics_generation = font_driver_get_generation();

      if (wideglyph_str)
      {
         int wideglyph_width        =
            font_driver_get_message_width(font_data->font, wideglyph_str, strlen(wideglyph_str), 1.0f);

         if (wideglyph_width > 0 && char_width > 0)
            font_data->wideglyph_width = wideglyph_width * 100 / char_width;
      }

      /* Get line metrics */
      font_data->line_height        = (int)roundf(font_data->font->metrics.height);
      font_data->line_ascender      = (int)roundf(font_data->font->metrics.ascender);
      font_data->line_centre_offset = (int)roundf((font_data->font->metrics.ascender
            - font_data->font->metrics.descender) * 0.5f);
   }
}

MUI_NOINLINE static void materialui_init_fonts(materialui_handle_t *mui,
      gfx_display_t *p_disp, const char *assets, bool video_is_threaded,
      int title_size, int list_size, int hint_size)
{
   materialui_font_paths_t paths;
   const char *wideglyph = msg_hash_get_wideglyph_str();
   const char *face = materialui_resolve_font_paths(&paths, assets,
         font_driver_language_font_file());

   materialui_init_font(p_disp, &mui->font_data.title, title_size,
         video_is_threaded, "a", &paths, face, wideglyph);
   materialui_init_font(p_disp, &mui->font_data.list, list_size,
         video_is_threaded, "a", &paths, face, wideglyph);
   materialui_init_font(p_disp, &mui->font_data.hint, hint_size,
         video_is_threaded, "t", &paths, face, wideglyph);
   /* A single narrow 't' underestimates prose in proportional fonts. */
   mui->settings_hint_width = 0;
   if (mui->font_data.hint.font)
   {
      static const char sample[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
      int pixels = font_driver_get_message_width(mui->font_data.hint.font,
            sample, sizeof(sample) - 1, 1.0f);
      if (pixels > 0)
         mui->settings_hint_width = (pixels + (sizeof(sample) - 1) / 2) / (sizeof(sample) - 1);
   }
}

/* Compute the positions of the widgets */
static void materialui_layout(materialui_handle_t *mui,
      struct menu_state *menu_st, gfx_display_t *p_disp,
      settings_t *settings, bool video_is_threaded)
{
   int title_font_size;
   int list_font_size;
   int hint_font_size;
   unsigned new_header_height;

   if (VIDEO_SCALE_H(mui->last_dims) >= VIDEO_SCALE_W(mui->last_dims))
      mui->flags            |=  MUI_FLAG_IS_PORTRAIT;
   else
      mui->flags            &= ~MUI_FLAG_IS_PORTRAIT;

   mui->cursor_size          = VIDEO_PX(mui->dip_base_unit_size / 3);

   mui->sys_bar_height       = VIDEO_PX(mui->dip_base_unit_size / 7);
   mui->title_bar_height     = VIDEO_PX(mui->dip_base_unit_size / 3);
   new_header_height         = mui->sys_bar_height + mui->title_bar_height;

   title_font_size           = VIDEO_PX(mui->dip_base_unit_size / 7);
   list_font_size            = VIDEO_PX(mui->dip_base_unit_size / 9);
   hint_font_size            = VIDEO_PX(mui->dip_base_unit_size / 11);

   mui->header_shadow_height           = VIDEO_PX(mui->dip_base_unit_size / 36);
   mui->selection_marker_shadow_height = VIDEO_PX(mui->dip_base_unit_size / 30);

   mui->margin               = VIDEO_PX(mui->dip_base_unit_size / 9);
   mui->icon_size            = VIDEO_PX(mui->dip_base_unit_size / 3);
   menu_icon_layout(mui->icon_size);
   mui->settings_target = mui->icon_size;
#if defined(ANDROID) || (defined(HAVE_COCOATOUCH) && !TARGET_OS_TV)
   /* Keep a 48-unit tap area when the user scales down the artwork. */
   if (settings->floats.menu_scale_factor > 0.0f && settings->floats.menu_scale_factor < 1.0f)
      mui->settings_target = VIDEO_PX(mui->dip_base_unit_size /
            (3.0f * settings->floats.menu_scale_factor));
#endif

   mui->sys_bar_margin       = VIDEO_PX(mui->dip_base_unit_size / 12);
   mui->sys_bar_icon_size    = VIDEO_PX(mui->dip_base_unit_size / 7);

   mui->entry_divider_width  = (mui->last_scale_factor > 1.0f)
         ? (unsigned)(mui->last_scale_factor + 0.5f) : 1;

   /* Additional vertical spacing between label and
    * sublabel text */
   mui->sublabel_gap         = VIDEO_PX(mui->dip_base_unit_size / 42);
   /* Additional horizontal padding inserted at the
    * end of sublabel text to prevent line overflow */
   mui->sublabel_padding     = VIDEO_PX(mui->dip_base_unit_size / 20);

   /* Note: We used to set scrollbar width here, but
    * since we now have several scrollbar parameters
    * that cannot be determined until materialui_compute_entries_box()
    * has been called, we delegate this to materialui_scrollbar_init() */

   /* Get navigation bar layout
    * > Normally drawn at the bottom of the screen,
    *   but in landscape orientations should be placed
    *   on the right hand side
    * > When navigation bar is hidden, just set layout
    *   width and height to zero */
   mui->nav_bar.width                  = VIDEO_PX(mui->dip_base_unit_size / 3);
   mui->nav_bar.divider_width          = mui->entry_divider_width;

   if (!(mui->flags & MUI_FLAG_LAST_SHOW_NAVBAR))
   {
      mui->nav_bar.location            = MUI_NAV_BAR_LOCATION_HIDDEN;
      mui->nav_bar_layout_dims         = VIDEO_SCALE_PACK(0, 0);
   }
   else if ((!(mui->flags & MUI_FLAG_IS_PORTRAIT))
         &&   (mui->flags & MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR))
   {
      mui->nav_bar.location            = MUI_NAV_BAR_LOCATION_RIGHT;
      mui->nav_bar_layout_dims         = VIDEO_SCALE_PACK(mui->nav_bar.width,
            0);
   }
   else
   {
      mui->nav_bar.location            = MUI_NAV_BAR_LOCATION_BOTTOM;
      mui->nav_bar_layout_dims         = VIDEO_SCALE_PACK(0,
            mui->nav_bar.width);
   }

   p_disp->header_height = new_header_height;

   materialui_init_fonts(mui, p_disp, settings->paths.directory_assets,
         video_is_threaded, title_font_size, list_font_size, hint_font_size);

   mui->missing_caption = NULL;
   memset(mui->key_widths, 0, sizeof(mui->key_widths));

   /* When updating the layout, the system bar
    * cache must be invalidated (since all text
    * size will change) */
   mui->sys_bar_cache.battery_percent_str[0] = '\0';
   mui->sys_bar_cache.battery_percent_width  = 0;
   mui->sys_bar_cache.entry_index_width      = 0;
   mui->sys_bar_cache.timedate_gen           = 0;
   mui->sys_bar_cache.timedate_width         = 0;

   materialui_update_list_view(mui, menu_st, settings);

   mui->flags       |=  MUI_FLAG_NEED_COMPUTE;
   /* Layout changed wholesale; scroll must be re-derived. */
   mui->preserve_scroll_on_compute = false;
}

static void materialui_init_nav_bar(materialui_handle_t *mui)
{
   /* Assign action tab textures and types, and ensure sane
    * menu tab starting values */
   int i;

   /* Back tab */
   mui->nav_bar.back_tab.type            = MUI_NAV_BAR_ACTION_TAB_BACK;
   mui->nav_bar.back_tab.texture_index   = MUI_TEXTURE_TAB_BACK;
   mui->nav_bar.back_tab.enabled         = false;

   /* Resume tab */
   mui->nav_bar.resume_tab.type          = MUI_NAV_BAR_ACTION_TAB_RESUME;
   mui->nav_bar.resume_tab.texture_index = MUI_TEXTURE_TAB_RESUME;
   mui->nav_bar.resume_tab.enabled       = false;

   /* Menu tabs */
   for (i = 0; i < MUI_NAV_BAR_NUM_MENU_TABS_MAX; i++)
   {
      mui->nav_bar.menu_tabs[i].type          = MUI_NAV_BAR_MENU_TAB_NONE;
      mui->nav_bar.menu_tabs[i].texture_index = 0;
      mui->nav_bar.menu_tabs[i].active        = false;
   }

   /* 'Metadata' */
   mui->nav_bar.num_menu_tabs              = 0;
   mui->nav_bar.active_menu_tab_index      = 0;
   mui->nav_bar.last_active_menu_tab_index = 0;
   mui->flags                             &= ~MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED;
   mui->nav_bar.location                   =  MUI_NAV_BAR_LOCATION_BOTTOM;
}

static void materialui_menu_animation_update_time(float *s,
      unsigned video_dims)
{
   gfx_display_t *p_disp      = disp_get_ptr();
   settings_t *settings       = config_get_ptr();
   /* MaterialUI uses DPI scaling
    * > Smooth ticker scaling multiplier is
    *   gfx_display_get_dpi_scale() multiplied by
    *   a small correction factor to achieve a
    *   default scroll speed equal to that of the
    *   non-smooth ticker */
   *(s) *= materialui_display_scale(p_disp, settings, video_dims) * 0.8f;
}

static void *materialui_init(void **userdata, bool video_is_threaded)
{
   unsigned out_dims;
   settings_t *settings                   = config_get_ptr();
   gfx_animation_t     *p_anim            = anim_get_ptr();
   materialui_handle_t *mui               = NULL;
   gfx_display_t *p_disp                  = disp_get_ptr();
   menu_handle_t *menu                    = (menu_handle_t*)
      calloc(1, sizeof(*menu));

   if (!menu)
      return NULL;

   if (!settings)
   {
      free(menu);
      return NULL;
   }

   if (!(mui = (materialui_handle_t*)calloc(1, sizeof(materialui_handle_t))))
      goto error;

   gfx_thumbnail_init_blank(&mui->browser_slots[0]);
   gfx_thumbnail_init_blank(&mui->browser_slots[1]);
   mui->browser_thumbnail = &mui->browser_slots[0];
   *userdata = mui;

   /* Get DPI/screen-size-aware base unit size for
    * UI elements */
   out_dims = video_driver_get_output_dims();

   mui->last_dims                         = out_dims;
   mui->last_scale_factor                 = materialui_display_scale(p_disp, settings, out_dims);
   mui->dip_base_unit_size                = mui->last_scale_factor
      * MUI_DIP_BASE_UNIT_SIZE;
   mui->flags                             = 0;
   mui->flags                            |= MUI_FLAG_FIRST_FRAME;

   if (settings->bools.menu_materialui_show_nav_bar)
      mui->flags |= MUI_FLAG_LAST_SHOW_NAVBAR;
   if (settings->bools.menu_materialui_auto_rotate_nav_bar)
      mui->flags |= MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR;

   mui->first_onscreen_entry              = 0;
   mui->last_onscreen_entry               = 0;

   mui->menu_title[0]                     = '\0';

   /* Set initial theme colours */
   mui->color_theme                       = (enum materialui_color_theme)
      settings->uints.menu_materialui_color_theme;
   materialui_prepare_colors(mui, (enum materialui_color_theme)mui->color_theme);
   mui->tile_theme.userdata = mui;
   mui->tile_theme.draw_highlight = materialui_tile_highlight;
   mui->tile_theme.draw_scrollbar = materialui_tile_scrollbar;
   mui->tile_theme.icon_texture = materialui_tile_icon;

   /* Initialise screensaver */
   if (!(mui->screensaver = menu_screensaver_init()))
      goto error;

   /* Initial ticker configuration */
   if (settings->bools.menu_ticker_smooth)
      mui->flags                         |= MUI_FLAG_USE_SMOOTH_TICKER;
   mui->ticker_smooth.font_scale          = 1.0f;
   mui->ticker_smooth.spacer              = MUI_TICKER_SPACER;
   mui->ticker_smooth.x_offset            = &mui->ticker_x_offset;
   mui->ticker_smooth.dst_str_width       = &mui->ticker_str_width;
   mui->ticker.spacer                     = MUI_TICKER_SPACER;

   /* Ensure menu animation parameters are properly
    * reset */
   materialui_clear_touch_feedback(mui);
   mui->transition_alpha                  = 1.0f;
   mui->transition_x_offset               = 0.0f;
   mui->reset_setting                     = MSG_UNKNOWN;
   mui->last_stack_size                   = 1;

   mui->scroll_animation_selection        = 0;
   mui->transition_alpha_lock             = false;

   mui->mainmenu_selection_ptr            = 0;
   mui->settings_selection_ptr            = 0;
   mui->playlist_selection_ptr            = 0;
   memset(mui->playlist_selection, 0, sizeof(mui->playlist_selection));

   /* Initialise navigation bar */
   materialui_init_nav_bar(mui);

   /* Set initial thumbnail stream delay */
   mui->thumbnail_stream_delay = MUI_THUMBNAIL_STREAM_DELAY_DEFAULT;
   gfx_thumbnail_set_stream_delay(mui->thumbnail_stream_delay);

   /* Set thumbnail fade duration to default */
   gfx_thumbnail_set_fade_duration(-1.0f);

   /* Enable fade in animation for missing thumbnails */
   gfx_thumbnail_set_fade_missing(true);

   /* Ensure that fullscreen thumbnails are inactive */
   mui->fullscreen_thumbnail_selection         = 0;
   mui->fullscreen_thumbnail_alpha             = 0.0f;
   mui->fullscreen_thumbnail_label[0]          = '\0';

   /* Savestate thumbnail empty */
   mui->savestate_thumbnail_file_path[0]       = '\0';
   mui->savestate_thumbnail_key = 0;

   /* Ensure status bar has sane initial values */
   mui->status_bar.height                      = 0;
   mui->status_bar.str[0]                      = '\0';

   /* Initialise playlist icon list */
   mui->textures.playlist.size                 = 0;
   mui->textures.playlist.icons                = NULL;
   materialui_refresh_playlist_icon_list(mui,
         settings->paths.directory_playlist,
         settings->bools.menu_materialui_icons_enable,
         settings->bools.menu_materialui_playlist_icons_enable);

   p_anim->updatetime_cb = materialui_menu_animation_update_time;

   /* set word_wrap function pointer */
   mui->word_wrap        = msg_hash_get_wideglyph_str() ? word_wrap_wideglyph : word_wrap;

   return menu;
error:
   if (menu)
      free(menu);
   p_anim->updatetime_cb = NULL;
   return NULL;
}

static void materialui_context_bg_destroy(materialui_handle_t *mui)
{
   if (!mui)
      return;

   gfx_surface_free(mui->textures.bg);
   mui->textures.bg = NULL;
}

static void materialui_free_textures(materialui_handle_t *mui)
{
   size_t i;
   menu_core_art_free(&mui->core_art);
   gfx_surface_free(mui->textures.selection);
   mui->textures.selection = NULL;
   gfx_surface_free(mui->textures.selection_medium);
   mui->textures.selection_medium = NULL;
   menu_quick_icons_free(&mui->tile_theme);
   gfx_surface_free(mui->textures.tile_disc);
   mui->textures.tile_disc = NULL;
   gfx_surface_free(mui->textures.selection_large);
   mui->textures.selection_large = NULL;
   for (i = 0; i < MUI_BROWSER_ICON_COUNT; i++)
   {
      gfx_surface_free(mui->textures.browser_icons[i]);
      mui->textures.browser_icons[i] = NULL;
   }
   for (i = 0; i < MUI_TEXTURE_LAST; i++)
   {
      gfx_surface_free(mui->textures.list[i]);
      mui->textures.list[i] = NULL;
   }
}

static void materialui_free(void *data)
{
   materialui_handle_t *mui    = (materialui_handle_t*)data;
   gfx_animation_t     *p_anim = anim_get_ptr();

   if (!mui)
      return;

   materialui_popup_close(mui);
   menu_media_controls_cancel(&mui->media);
   menu_media_controls_free_extras(&mui->media);
   menu_media_icons_free(&mui->media);
   materialui_release_previous_picture(mui);
   gfx_thumbnail_reset(mui->browser_thumbnail);
   materialui_free_textures(mui);
   materialui_context_bg_destroy(mui);

   video_coord_array_free(&mui->font_data.title.raster_block.carr);
   video_coord_array_free(&mui->font_data.list.raster_block.carr);
   video_coord_array_free(&mui->font_data.hint.raster_block.carr);

   materialui_free_playlist_icon_list(mui);

   p_anim->updatetime_cb = NULL;

   menu_screensaver_free(mui->screensaver);
   materialui_release_pools = true;
   materialui_release_idle_pools();
}


static void materialui_reset_thumbnails(materialui_handle_t *mui)
{
   int i;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *list          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;

   if (!list)
      return;

   /* Free node thumbnails */
   for (i = 0; i < (int)list->size; i++)
   {
      materialui_node_t *node = (materialui_node_t*)list->list[i].userdata;

      if (!node || !node->thumbnails)
         continue;

      gfx_thumbnail_reset(&node->thumbnails->primary);
      gfx_thumbnail_reset(&node->thumbnails->secondary);
   }

   gfx_thumbnail_reset(&mui->thumbnails.savestate);
   gfx_thumbnail_reset(&mui->thumbnails.camera);
}

static void materialui_reset_media_context(materialui_handle_t *mui)
{
   /* Settings hides the transport, but the browser preview keeps playing.
    * Sample its current position before the renderer discards it. */
   if (menu_media_controls_settings_active(&mui->media)
         && !mui->media.controls.target.user && *mui->browser_path)
      gfx_media_controls_thumbnail_target(mui->browser_thumbnail,
            &mui->media.controls.target);
   menu_media_controls_context_reset(&mui->media, true);
}

static void materialui_context_destroy(void *data)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;

   if (!mui)
      return;

   /* Signal the render path to stop using textures/fonts.
    * Under threaded video, materialui_frame() may be mid-render
    * on the video thread when this runs on the main thread. */
   materialui_reset_media_context(mui);
   mui->context_generation++;
   menu_button_textures_free();
   menu_media_icons_free(&mui->media);
   materialui_release_previous_picture(mui);
   gfx_thumbnail_reset(mui->browser_thumbnail);

   /* Free standard menu textures */
   materialui_free_textures(mui);

   /* Free playlist icons */
   materialui_context_destroy_playlist_icons(mui);

   /* Free fonts */
   if (mui->font_data.title.font)
      font_driver_free(mui->font_data.title.font);
   mui->font_data.title.font = NULL;

   if (mui->font_data.list.font)
      font_driver_free(mui->font_data.list.font);
   mui->font_data.list.font = NULL;

   if (mui->font_data.hint.font)
      font_driver_free(mui->font_data.hint.font);
   mui->font_data.hint.font = NULL;

   /* Free node thumbnails */
   materialui_reset_thumbnails(mui);

   /* Free background/wallpaper textures */
   materialui_context_bg_destroy(mui);

   /* Destroy screensaver context */
   menu_screensaver_context_destroy(mui->screensaver);
}

/* Note: This is only used for loading wallpaper
 * images. Thumbnails are 'streamed' and must be
 * handled differently */
static bool materialui_load_image(void *userdata,
      void *data, enum menu_image_type type)
{
   materialui_handle_t *mui = (materialui_handle_t*)userdata;

   if (type == MENU_IMAGE_WALLPAPER)
      /* Replaces the one up, once it is loaded */
      gfx_surface_take_image(gfx_surface_still(&mui->textures.bg,
            gfx_display_texture_filter()),
            (struct texture_image*)data);

   return true;
}

static void materialui_scroll_animation_end(void *userdata)
{
   materialui_handle_t *mui        = (materialui_handle_t*)userdata;
   mui->flags                     &= ~MUI_FLAG_SCROLL_ANIMATION_ACTIVE;
   mui->scroll_animation_selection = 0;
}

static void materialui_animate_scroll(materialui_handle_t *mui,
      float scroll_pos, float duration, enum materialui_scroll_type type)
{
   gfx_animation_ctx_entry_t animation_entry;
   struct menu_state *menu_st      = menu_state_get_ptr();
   menu_input_t    *menu_input     = &menu_st->input_state;
   uintptr_t animation_tag         = (uintptr_t)&mui->scroll_y;

   /* Kill any existing scroll animation */
   gfx_animation_kill_by_tag(&animation_tag);
   mui->flags              &= ~MUI_FLAG_OVERSCROLL_ACTIVE;
   mui->overscroll_velocity = 0.0f;

   /* mui->scroll_y will be modified by the animation
    * > Set scroll acceleration to zero to minimise
    *   potential conflicts */
   menu_input->pointer.y_accel     = 0.0f;

   if (!duration || scroll_pos == mui->scroll_y)
   {
      mui->scroll_y = scroll_pos;
      materialui_scroll_animation_end(mui);
      return;
   }

   /* Set 'animation active' flag */
   mui->flags                     |= MUI_FLAG_SCROLL_ANIMATION_ACTIVE;
   mui->scroll_animation_selection = menu_st->selection_ptr;
   mui->scroll_type                = type;
   mui->scroll_target               = scroll_pos;

   /* Configure animation */
   animation_entry.easing_enum     = type == MUI_SCROLL_WHEEL
         ? EASING_OUT_QUAD : EASING_IN_OUT_QUAD;
   animation_entry.tag             = animation_tag;
   animation_entry.duration        = duration;
   animation_entry.target_value    = scroll_pos;
   animation_entry.subject         = &mui->scroll_y;
   animation_entry.cb              = materialui_scroll_animation_end;
   animation_entry.userdata        = mui;

   if (!gfx_animation_push(&animation_entry))
   {
      mui->scroll_y = scroll_pos;
      materialui_scroll_animation_end(mui);
   }
}

static bool materialui_wheel_scroll(void *data, int notches)
{
   float scroll_y_max, base, target;
   materialui_handle_t *mui = (materialui_handle_t*)data;
   gfx_display_t *p_disp    = disp_get_ptr();

   if (!mui)
      return false;

   if (mui->popup.rows)
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
      int first = (int)mui->popup.first + notches;
      materialui_popup_scroll(&mui->popup, menu_state_get_ptr(), first, list->size);
      return true;
   }

   /* Let fullscreen controls and pending launches handle Up/Down. */
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         || mui->transition_alpha_lock)
      return false;

   /* Keep the pressed row under the pointer even before a drag starts.
    * Read live flags since the render snapshot can lag input by a frame.
    * Consume the notch to avoid falling back to a selection change. */
   if (menu_state_get_ptr()->input_state.pointer.flags
         & (MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED))
      return true;

   /* With the pointer up, a lingering drag means we missed the release.
    * Restore thumbnail timing and process this same notch. */
   materialui_end_scrollbar_drag(mui);

   scroll_y_max = materialui_get_scroll_y_max(mui, VIDEO_SCALE_H(mui->last_dims),
         p_disp->header_height);

   /* Accumulate rapid notches from the pending wheel destination.
    * Reverse from the visible position so direction changes take
    * effect immediately, even during a long fling. */
   /* Rubber-band displacement must not consume part of a notch. */
   base = materialui_clamp_scroll(mui->scroll_y, scroll_y_max);
   if ((mui->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE) &&
       mui->scroll_type == MUI_SCROLL_WHEEL &&
       ((notches > 0 && mui->scroll_target > base) ||
        (notches < 0 && mui->scroll_target < base)))
      base = mui->scroll_target;

   target = materialui_clamp_scroll(base + (float)notches * mui->dip_base_unit_size,
         scroll_y_max);
   /* Consume outward notches at rest without searching the animation
    * queue. A reversal at the edge must still stop pending motion. */
   if (target == mui->scroll_y
         && !(mui->flags & (MUI_FLAG_SCROLL_ANIMATION_ACTIVE | MUI_FLAG_OVERSCROLL_ACTIVE))
         && menu_state_get_ptr()->input_state.pointer.y_accel == 0.0f)
      return true;

   if (!(mui->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE) ||
       mui->scroll_type != MUI_SCROLL_WHEEL || target != mui->scroll_target)
      materialui_animate_scroll(mui, target, MUI_ANIM_DURATION_SCROLL, MUI_SCROLL_WHEEL);
   return true;
}

/* Both list population and navigation can change the counter.
 * Measure lazily on the draw thread with the current hint font. */
static void materialui_update_entry_index(materialui_handle_t *mui,
      size_t selection, size_t count)
{
   size_t offset = (mui->flags & MUI_FLAG_IS_EXPLORE_LIST)
         ? mui->entry_index_offset : 0;

   mui->sys_bar_cache.entry_index_width = 0;
   if (selection >= count || selection < offset
         || ((mui->flags & MUI_FLAG_IS_EXPLORE_LIST) && !offset))
   {
      mui->entry_index_str[0] = 0;
      return;
   }

   snprintf(mui->entry_index_str, sizeof(mui->entry_index_str),
         "%lu/%lu", (unsigned long)(selection - offset + 1),
         (unsigned long)(count - offset));
}

static void materialui_update_selected_entry(materialui_handle_t *mui)
{
   settings_t *settings       = config_get_ptr();
   gfx_display_t *p_disp      = disp_get_ptr();
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection           = menu_st->selection_ptr;
   bool show_sublabels        = settings->bools.menu_show_sublabels;
   bool current_sel_only      = settings->bools.menu_show_sublabels_current_selection_only;

   if (mui->flags & MUI_FLAG_IS_PLAYLIST)
   {
      /* Bound playlist_selection_ptr against the cache size:
       * users with > MUI_PLAYLIST_SELECTION_MAX playlists would
       * otherwise OOB-write into adjacent struct fields when
       * navigating any deep playlist. */
      if (mui->playlist_selection_ptr < MUI_PLAYLIST_SELECTION_MAX)
         mui->playlist_selection[mui->playlist_selection_ptr] = selection;
   }
   else if (mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
      mui->playlist_selection_ptr = selection;
   else if (string_is_equal(mui->menu_title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAIN_MENU)))
      mui->mainmenu_selection_ptr = selection;
   else if (string_is_equal(mui->menu_title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS)))
      mui->settings_selection_ptr = selection;

   /* Update savestate thumbnail */
   if (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
   {
      materialui_update_savestate_thumbnail_path(mui, (unsigned)selection);
      materialui_update_savestate_thumbnail_image(mui);
   }
   else if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
   {
      if ((mui->flags & MUI_FLAG_IS_PLAYLIST) && !*mui->browser_path
            && settings->bools.playlist_show_entry_idx
            && selection != mui->fullscreen_thumbnail_selection)
      {
         mui->fullscreen_thumbnail_selection = selection;
         mui->artwork_position_until = menu_driver_get_current_time() + 1200000;
      }
      materialui_update_fullscreen_thumbnail_label(mui);
   }

   if (show_sublabels && current_sel_only)
      materialui_compute_entries_box(mui, materialui_settings_list_dims(mui, mui->last_dims),
            p_disp->header_height);

   if (settings->bools.playlist_show_entry_idx
         && (mui->flags & (MUI_FLAG_IS_PLAYLIST | MUI_FLAG_IS_EXPLORE_LIST))
         && materialui_empty_message_icon(MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)) == MUI_TEXTURE_LAST)
      materialui_update_entry_index(mui, selection,
            MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size);
   else
      mui->entry_index_str[0] = 0;
}

static void materialui_navigation_set(void *data, bool scroll)
{
   materialui_handle_t *mui = (materialui_handle_t*)data;
   if (!mui)
      return;
   if (mui->popup.rows)
   {
      size_t focus = menu_state_get_ptr()->selection_ptr;
      if (focus < mui->popup.first)
         mui->popup.first = focus;
      else if (focus >= mui->popup.first + mui->popup.slots)
         mui->popup.first = focus + 1 - mui->popup.slots;
      return;
   }
   materialui_update_selected_entry(mui);
   materialui_animate_scroll(
         mui,
         materialui_get_scroll(mui, disp_get_ptr(),
               !(mui->flags & MUI_FLAG_NEED_COMPUTE)
                     && mui->font_data.list.font && mui->font_data.hint.font),
         (scroll) ? MUI_ANIM_DURATION_SCROLL : 0, MUI_SCROLL_SELECTION);
}

static void materialui_list_set_selection(void *data, menu_rows_t *list)
{
   /* This is called upon MENU_ACTION_CANCEL
    * Have to set 'scroll' to false, otherwise
    * navigating backwards in the menu is absolutely
    * horrendous... */
   materialui_navigation_set(data, false);
}

/* The navigation pointer is set back to zero */
static void materialui_navigation_clear(void *data, bool pending_push)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   materialui_handle_t *mui   = (materialui_handle_t*)data;
   if (!mui)
      return;
   menu_st->entries.begin     = 0;
   materialui_animate_scroll(mui, 0.0f, MUI_ANIM_DURATION_SCROLL_RESET, MUI_SCROLL_SELECTION);
}

static void materialui_navigation_set_last(void *data)
{
   materialui_navigation_set(data, true);
}

static void materialui_navigation_alphabet(void *data, size_t *unused)
{
   materialui_navigation_set(data, true);
}

static void materialui_populate_nav_bar(materialui_handle_t *mui,
      struct menu_state *menu_st, const char *label, settings_t *settings)
{
   size_t menu_tab_index                   = 0;
   bool menu_content_show_playlists        =
      settings->bools.menu_content_show_playlist_tabs;
   /* Cache last active menu tab index */
   mui->nav_bar.last_active_menu_tab_index = mui->nav_bar.active_menu_tab_index;

   /* Back tab */
   mui->nav_bar.back_tab.enabled           = menu_st->entries.list
      ? (MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) > 1)
      : false;

   /* Resume tab
    * > Menu driver must be alive at this point, and retroarch
    *   must be initialised, so all we have to do (or can do)
    *   is check whether a non-dummy core is loaded) */
   mui->nav_bar.resume_tab.enabled         = !retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL);

   /* Menu tabs */

   /* > Main menu */
   mui->nav_bar.menu_tabs[menu_tab_index].type          =
         MUI_NAV_BAR_MENU_TAB_MAIN;
   mui->nav_bar.menu_tabs[menu_tab_index].texture_index =
         MUI_TEXTURE_TAB_MAIN;
   mui->nav_bar.menu_tabs[menu_tab_index].active        =
         string_is_equal(label, MENU_ENUM_LABEL_MAIN_MENU_STR);

   if (mui->nav_bar.menu_tabs[menu_tab_index].active)
      mui->nav_bar.active_menu_tab_index = menu_tab_index;

   menu_tab_index++;

   /* > Playlists */
   if (menu_content_show_playlists)
   {
      mui->nav_bar.menu_tabs[menu_tab_index].type          =
            MUI_NAV_BAR_MENU_TAB_PLAYLISTS;
      mui->nav_bar.menu_tabs[menu_tab_index].texture_index =
            MUI_TEXTURE_TAB_PLAYLISTS;
      mui->nav_bar.menu_tabs[menu_tab_index].active        =
            string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);

      if (mui->nav_bar.menu_tabs[menu_tab_index].active)
         mui->nav_bar.active_menu_tab_index = menu_tab_index;

      menu_tab_index++;
   }

   /* > Settings */
   if (!settings->bools.kiosk_mode_enable)
   {
      mui->nav_bar.menu_tabs[menu_tab_index].type          =
            MUI_NAV_BAR_MENU_TAB_SETTINGS;
      mui->nav_bar.menu_tabs[menu_tab_index].texture_index =
            MUI_TEXTURE_TAB_SETTINGS;
      mui->nav_bar.menu_tabs[menu_tab_index].active        =
            string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR);

      if (mui->nav_bar.menu_tabs[menu_tab_index].active)
         mui->nav_bar.active_menu_tab_index = menu_tab_index;

      menu_tab_index++;
   }

   /* Cache current number of menu tabs */
   mui->nav_bar.num_menu_tabs = menu_tab_index;
}

static void materialui_init_transition_animation(materialui_handle_t *mui,
      settings_t *settings)
{
   gfx_animation_ctx_entry_t alpha_entry;
   gfx_animation_ctx_entry_t x_offset_entry;
   size_t stack_size                   =
      materialui_list_get_size(mui, MENU_LIST_PLAIN);
   uintptr_t             alpha_tag     = (uintptr_t)&mui->transition_alpha;
   uintptr_t             x_offset_tag  = (uintptr_t)&mui->transition_x_offset;
   unsigned transition_animation       = settings->uints.menu_materialui_transition_animation;

   /* Cancel in-flight motion even when the new list appears instantly. */
   mui->animate_tab_indicator = false;
   gfx_animation_kill_by_tag(&alpha_tag);
   gfx_animation_kill_by_tag(&x_offset_tag);
   mui->transition_x_offset = 0.0f;

   /* The first frame has no previous menu to transition from. */
   if (   (mui->flags & MUI_FLAG_FIRST_FRAME)
       || transition_animation == MATERIALUI_TRANSITION_ANIM_NONE)
   {
      mui->transition_alpha = 1.0f;
      mui->last_stack_size  = stack_size;
      return;
   }

   /* Fade in for all animated transitions. */
   mui->transition_alpha = 0.0f;

   /* > Configure animation */
   alpha_entry.easing_enum  = EASING_OUT_QUAD;
   alpha_entry.tag          = alpha_tag;
   alpha_entry.duration     = MUI_ANIM_DURATION_MENU_FADE;
   alpha_entry.target_value = 1.0f;
   alpha_entry.subject      = &mui->transition_alpha;
   alpha_entry.cb           = NULL;
   alpha_entry.userdata     = NULL;

   if (!gfx_animation_push(&alpha_entry))
      mui->transition_alpha = 1.0f;

   /* >> Menu tab 'reset' action - using navigation
    *    bar to switch directly from low level menu
    *    to a top level menu
    *    - We apply a standard 'back' animation here */
   if (mui->flags & MUI_FLAG_MENU_STACK_FLUSHED)
   {
      if (transition_animation != MATERIALUI_TRANSITION_ANIM_FADE)
         mui->transition_x_offset = -1.0f;
   }
   /* >> Menu 'forward' action */
   else if (stack_size > mui->last_stack_size)
   {
      if (transition_animation == MATERIALUI_TRANSITION_ANIM_SLIDE)
         mui->transition_x_offset = 1.0f;
   }
   /* >> Menu 'back' action */
   else if (stack_size < mui->last_stack_size)
   {
      if (transition_animation == MATERIALUI_TRANSITION_ANIM_SLIDE)
         mui->transition_x_offset = -1.0f;
   }
   /* >> Menu tab 'switch' action - using navigation
    *    bar to switch between top level menus */
   else if ((stack_size == 1) &&
            (transition_animation != MATERIALUI_TRANSITION_ANIM_FADE))
   {
      /* We're not changing menu levels here, so set
       * slide to match horizontal list 'movement'
       * direction */
      mui->animate_tab_indicator = transition_animation == MATERIALUI_TRANSITION_ANIM_AUTO;
      if (    mui->nav_bar.active_menu_tab_index
            < mui->nav_bar.last_active_menu_tab_index)
      {
         if (mui->flags & MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED)
            mui->transition_x_offset = 1.0f;
         else
            mui->transition_x_offset = -1.0f;
      }
      else if (mui->nav_bar.active_menu_tab_index
             > mui->nav_bar.last_active_menu_tab_index)
      {
         if (mui->flags & MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED)
            mui->transition_x_offset = -1.0f;
         else
            mui->transition_x_offset = 1.0f;
      }
   }

   mui->last_stack_size = stack_size;

   if (mui->transition_x_offset != 0.0f)
   {
      /* > Configure animation */
      x_offset_entry.easing_enum  = EASING_OUT_CUBIC;
      x_offset_entry.tag          = x_offset_tag;
      x_offset_entry.duration     = MUI_ANIM_DURATION_MENU_TRANSITION;
      x_offset_entry.target_value = 0.0f;
      x_offset_entry.subject      = &mui->transition_x_offset;
      x_offset_entry.cb           = NULL;
      x_offset_entry.userdata     = NULL;

      /* > Push animation */
      if (!gfx_animation_push(&x_offset_entry))
         mui->transition_x_offset = 0.0f;
   }
}

#if defined(HAVE_LIBRETRODB)
static bool materialui_is_explore_list(const char *label, const struct menu_row *first)
{
   if (!string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR)
         && !string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
      return false;

   /* Quick Menu and intermediary lists can share the Explore title. */
   return !first || (first->type <= MENU_SETTINGS_LAST
         && !string_is_equal(first->label, MENU_ENUM_LABEL_RUN_STR)
         && !string_is_equal(first->label, MENU_ENUM_LABEL_RESUME_CONTENT_STR)
         && !string_is_equal(first->label, MENU_ENUM_LABEL_STATE_SLOT_STR)
         && !string_is_equal(first->label, MENU_ENUM_LABEL_EXPLORE_INITIALISING_LIST_STR));
}
#endif

/* A new list has been pushed */
static void materialui_populate_entries(void *data, const char *path,
      const char *label, unsigned i)
{
   materialui_handle_t *mui   = (materialui_handle_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   const menu_rows_t *rows;
   const struct menu_row *first;
   unsigned first_type;
   uint8_t remember_selection = settings->uints.menu_remember_selection;

   if (!mui || !settings)
      return;

   if (mui->core_art.pending && settings->bools.menu_materialui_icons_enable)
      menu_core_art_bind(&mui->core_art,
            MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0),
            materialui_set_core_platform, MENU_ART_MATERIAL);

   /* A replacement list can put a different action under the same
    * coordinates before release, even when its preview is identical. */
   if (mui->pointer_press_active && !(menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE))
      materialui_cancel_pointer_press(mui);

   /* Set menu title */
   menu_entries_get_title(mui->menu_title, sizeof(mui->menu_title));
   if (mui->popup.rows)
   {
      menu_rows_t *choices = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      bool dropdown = string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL_STR);
      bool shader = string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER_STR);
      dropdown = dropdown || shader;
      if (!dropdown || !choices || !choices->size || (!shader && choices->size > 128))
      {
         if (!dropdown)
         {
            mui->reset_setting = mui->popup.rows[mui->popup.anchor].entry.enum_idx;
            mui->reset_scroll_y = mui->popup.parent_scroll;
         }
         materialui_popup_close(mui);
      }
      else
      {
         unsigned slots = MIN(mui->popup.slots, choices->size);
         materialui_popup_t *popup = &mui->popup;
         int right = popup->x + popup->width;
         int reserve = 2 * mui->margin + popup->row_height * 3 / 4 + MAX(1U, mui->margin / 3);
         size_t i;
         if (popup->rows[popup->anchor].entry.enum_idx == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME)
            reserve += popup->row_height + MAX(1U, mui->margin / 3);
         for (i = 0; i < choices->size && popup->width < popup->max_width; i++)
         {
            const char *name = choices->list[i].path;
            if (name)
            {
               int measured = font_driver_get_message_width(mui->font_data.list.font,
                     name, strlen(name), 1.0f);
               popup->width = MAX(popup->width, MIN(popup->max_width, measured + reserve));
            }
         }
         popup->x = right - popup->width;
         if (mui->popup.opens_above)
            mui->popup.y += (mui->popup.slots - slots) * mui->popup.row_height;
         mui->popup.slots = slots;
         mui->popup.first = MIN(menu_st->selection_ptr > mui->popup.slots / 2
               ? menu_st->selection_ptr - mui->popup.slots / 2 : 0,
               choices->size - mui->popup.slots);
      }
   }
   mui->settings_results = menu_settings_search_active();
   mui->settings_page = mui->settings_results || menu_settings_search_enabled(label);

   /* Check whether this is the playlists tab
    * (this requires special handling when
    * scrolling via an alphabet search) */
   if (string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
      mui->flags |=  MUI_FLAG_IS_PLAYLISTS_TAB;
   else
      mui->flags &= ~MUI_FLAG_IS_PLAYLISTS_TAB;

   /* Check whether this is the core updater menu
    * (this requires special handling when long
    * pressing an entry) */
   if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST_STR))
      mui->flags        |=  MUI_FLAG_IS_CORE_UPDATER_LIST;
   else
      mui->flags        &= ~MUI_FLAG_IS_CORE_UPDATER_LIST;

   /* Check whether we are currently viewing a playlist,
    * file-browser-type list or dropdown list
    * (each of these is regarded as a 'plain' list,
    * and potentially a 'long' list, with special
    * gesture-based navigation shortcuts)  */
   mui->flags           &= ~(MUI_FLAG_IS_PLAYLIST
                           | MUI_FLAG_IS_FILE_LIST
                           | MUI_FLAG_IS_DROPDOWN_LIST);

   if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR)
      )
   {
      mui->flags |= MUI_FLAG_IS_PLAYLIST;
      mui->flags &= ~(MUI_FLAG_PRIMARY_THUMBNAIL_BLOCKED
                    | MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED);

      /* Image playlist must block secondary thumbnail
       * or the same image will be shown twice */
      if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR))
         mui->flags |= MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED;

      /* Music and video playlists must block both thumbnails
       * since there is nothing to show */
      if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR))
         mui->flags |= MUI_FLAG_PRIMARY_THUMBNAIL_BLOCKED | MUI_FLAG_SECONDARY_THUMBNAIL_BLOCKED;
   }
   else
   {
      /* > All of the following count as a 'file list'
       *   Note: MENU_ENUM_LABEL_FAVORITES is always set
       *   as the 'label' when navigating directories after
       *   selecting load content */
      if (        string_is_equal(label, MENU_ENUM_LABEL_SCAN_DIRECTORY_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_SCAN_FILE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PASS_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_INPUT_OVERLAY_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_LIST_STR))
         mui->flags |= MUI_FLAG_IS_FILE_LIST;
      else
      {
         if (     string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_SPECIAL_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_RESOLUTION_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_CRT_SUPER_RESOLUTION_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_HEADSET_REFRESH_RATE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_DEFAULT_CORE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LABEL_DISPLAY_MODE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_RIGHT_THUMBNAIL_MODE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_LEFT_THUMBNAIL_MODE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_PLAYLIST_SORT_MODE_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_SYSTEM_NAME_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_MANUAL_CONTENT_SCAN_CORE_NAME_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_DISK_INDEX_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_STR)
               || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_DESCRIPTION_KBD_STR))
            mui->flags |=  MUI_FLAG_IS_DROPDOWN_LIST;
         else
            mui->flags &= ~MUI_FLAG_IS_DROPDOWN_LIST;
      }
   }

   /* If this is a *valid* playlist, then cache it
    * Note: Empty playlists have a 'no entries available'
    * message as the first item - thus a playlist is
    * valid if the first item is of the correct
    * FILE_TYPE_RPL_ENTRY type */
   rows  = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   first = rows && rows->size ? &rows->list[0] : NULL;
   /* A video reset can rebuild the same settings list a frame after
    * context_reset. Only restore the offset for the tapped setting. */
   mui->restore_reset_scroll = false;
   if (mui->reset_setting != MSG_UNKNOWN && rows && menu_st->selection_ptr < rows->size)
   {
      const menu_file_list_cbs_t *item = (const menu_file_list_cbs_t*)
            rows->list[menu_st->selection_ptr].actiondata;
      mui->restore_reset_scroll = item && item->enum_idx == mui->reset_setting;
   }
   mui->reset_setting = MSG_UNKNOWN;
   first_type = first ? first->type : 0;
   mui->playlist = ((mui->flags & MUI_FLAG_IS_PLAYLIST)
         && first && first_type == FILE_TYPE_RPL_ENTRY)
         ? playlist_get_cached() : NULL;

#if defined(HAVE_LIBRETRODB)
   if (materialui_is_explore_list(label, first))
      mui->flags |= MUI_FLAG_IS_EXPLORE_LIST;
   else
      mui->flags &= ~MUI_FLAG_IS_EXPLORE_LIST;
#endif

   if (     mui->flags & MUI_FLAG_IS_PLAYLIST
         && !string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR))
   {
      if (     (remember_selection == MENU_REMEMBER_SELECTION_ALWAYS
            || remember_selection == MENU_REMEMBER_SELECTION_PLAYLISTS)
            && mui->playlist_selection_ptr < MUI_PLAYLIST_SELECTION_MAX)
         menu_st->selection_ptr = mui->playlist_selection[mui->playlist_selection_ptr];
   }
   else if (mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
   {
      if (     remember_selection == MENU_REMEMBER_SELECTION_ALWAYS
            || remember_selection == MENU_REMEMBER_SELECTION_PLAYLISTS)
         menu_st->selection_ptr = mui->playlist_selection_ptr;
   }
   else if (string_is_equal(mui->menu_title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAIN_MENU)))
   {
      if (     remember_selection == MENU_REMEMBER_SELECTION_ALWAYS
            || remember_selection == MENU_REMEMBER_SELECTION_MAIN)
         menu_st->selection_ptr = mui->mainmenu_selection_ptr;
   }
   else if (string_is_equal(mui->menu_title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS)))
   {
      if (     remember_selection == MENU_REMEMBER_SELECTION_ALWAYS
            || remember_selection == MENU_REMEMBER_SELECTION_MAIN)
         menu_st->selection_ptr = mui->settings_selection_ptr;
   }

   if (     settings->bools.savestate_thumbnail_enable
         && (  string_is_equal(label, MENU_ENUM_LABEL_SAVESTATE_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR)
            || string_to_unsigned(path) == MENU_ENUM_LABEL_STATE_SLOT))
   {
      mui->flags |= MUI_FLAG_IS_SAVESTATE_LIST;
      materialui_update_savestate_thumbnail_path(mui,
         (unsigned)menu_st->selection_ptr);
      materialui_update_savestate_thumbnail_image(mui);
   }
   else
      mui->flags &= ~MUI_FLAG_IS_SAVESTATE_LIST;

   /* Explore headers are excluded from both position and total. */
   mui->entry_index_offset = 0;
   if ((mui->flags & MUI_FLAG_IS_EXPLORE_LIST)
         && !string_is_equal(path, MENU_ENUM_LABEL_GOTO_EXPLORE_STR))
   {
      if (first_type == MENU_SETTINGS_LAST + 1 || first_type == FILE_TYPE_PLAIN)
         mui->entry_index_offset = 1;
      else if (first_type == FILE_TYPE_RDB)
         mui->entry_index_offset = 2;
   }

   if (settings->bools.playlist_show_entry_idx
         && (mui->flags & (MUI_FLAG_IS_PLAYLIST | MUI_FLAG_IS_EXPLORE_LIST))
         && materialui_empty_message_icon(MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)) == MUI_TEXTURE_LAST)
      materialui_update_entry_index(mui, menu_st->selection_ptr,
            MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size);
   else
      mui->entry_index_str[0] = 0;

   /* Update navigation bar tabs
    * > Note: We do this regardless of whether
    *   the navigation bar is currently shown.
    *   Since the visibility may change at any
    *   point, we must always keep track of the
    *   current navigation bar status */
   materialui_populate_nav_bar(mui, menu_st, label, settings);

   /* Update list view/thumbnail parameters */
   materialui_update_list_view(mui, menu_st, settings);

   /* Reset touch feedback parameters
    * (i.e. there should be no leftover highlight
    * animations when switching to a new list) */
   materialui_clear_touch_feedback(mui);
   mui->flags &= ~MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION;

   /* Initialise menu transition animation */
   materialui_init_transition_animation(mui, settings);

   /* Ensure that fullscreen thumbnail view
    * is disabled */
   materialui_hide_fullscreen_thumbnails(mui, false);

   /* Reset 'menu stack flushed' state */
   mui->flags &= ~MUI_FLAG_MENU_STACK_FLUSHED;

   /* At this point, the first and last on screen
    * entry indices are set based on the *previous*
    * menu list. The new updated (correct) values
    * cannot be determined until the next call of
    * materialui_render(). Normally this isn't an
    * issue, but we have an annoying edge case:
    * if the menu scale (or anything else that
    * affects layout) changes in-between a call
    * of materialui_populate_entries() and a call
    * of materialui_render(), we can end up auto
    * selecting an on screen entry using the old
    * (wrong) first and last entry indices. A
    * simple fix (workaround) for this is to just
    * reset the first and last entry indices to zero
    * whenever materialui_populate_entries() is called
    * > ADDENDUM: If 'prevent populate' is currently
    *   set, then we are to assume that this is the
    *   same menu list as the previous populate_entries()
    *   invocation. In this very specific case we must
    *   not reset the first and last entry indices,
    *   since this may in fact correspond to an option
    *   value toggle that simultaneously refreshes the
    *   existing menu list *and* causes a layout change
    *   (i.e. if we *did* reset the entry indices, the
    *   selection pointer would incorrectly 'jump' from
    *   the current selection to the top of the list) */
   if ((menu_st->flags & MENU_ST_FLAG_PREVENT_POPULATE) > 0)
      menu_st->flags           &=  ~MENU_ST_FLAG_PREVENT_POPULATE;
   else
   {
      mui->first_onscreen_entry = 0;
      mui->last_onscreen_entry  = 0;
   }

   /* Note: mui->scroll_y position needs to be set here,
    * but we can't do this until materialui_compute_entries_box()
    * has been called. We therefore delegate it until MUI_FLAG_NEED_COMPUTE
    * is acted upon */
   mui->flags |= MUI_FLAG_NEED_COMPUTE;
}

struct materialui_reset_work
{
   materialui_handle_t *mui;
   uint32_t *icon_scratch;
   menu_icon_batch_t *icon_batch;
   bool is_threaded;
};

static void materialui_reset_layout_and_masks(void *data)
{
   struct materialui_reset_work *work = (struct materialui_reset_work*)data;
   materialui_handle_t *mui           = work->mui;

   uint32_t *scratch = work->icon_scratch;

   materialui_layout(mui, menu_state_get_ptr(), disp_get_ptr(),
         config_get_ptr(), work->is_threaded);
   mui->restore_reset_scroll = mui->reset_setting != MSG_UNKNOWN;
   materialui_context_bg_destroy(mui);
   menu_quick_icons_defer(&mui->tile_theme, &mui->media, false);

   /* Reuse the direct batch canvas for round masks and keycaps.
    * Queued uploads retain their own pixels until completion. */
   if (!video_driver_thread_wrapper_active())
   {
      unsigned area = MUI_BUILTIN_ICON_SIZE * MUI_BUILTIN_ICON_SIZE;
      if (!work->is_threaded && video_state_get_ptr()->poke
            && video_state_get_ptr()->poke->load_menu_masks)
         work->icon_batch = menu_icon_batch_begin(area, false, true);
      if (work->icon_batch)
         scratch = menu_icon_batch_pixels(work->icon_batch, NULL);
      else
      {
         scratch = (uint32_t*)malloc(area * sizeof(*scratch));
         work->icon_scratch = scratch;
      }
   }
   materialui_init_round_mask(&mui->textures.tile_disc, 128, 64, scratch);
   materialui_init_selection_mask(&mui->textures.selection, 1, scratch);
   materialui_init_selection_mask(&mui->textures.selection_medium, MUI_MEDIUM_MASK_SCALE, scratch);
   materialui_init_selection_mask(&mui->textures.selection_large, MUI_LARGE_MASK_SCALE, scratch);
   materialui_init_browser_icons(mui, scratch, work->icon_batch);
   menu_icon_batch_flush(work->icon_batch);
}

#include "materialui_builtin.h"

/* Context reset is called on launch or when a core is launched */
static void materialui_context_reset(void *data, bool is_threaded)
{
   materialui_handle_t *mui        = (materialui_handle_t*)data;
   settings_t *settings            = config_get_ptr();
   const char *path_menu_wallpaper = settings ? settings->paths.path_menu_wallpaper : NULL;
   struct materialui_reset_work work;
   enum texture_filter_type filter;
   bool rgba;

   if (!mui)
      return;
   menu_button_textures_init();
   menu_media_icons_init(&mui->media);
   work.mui         = mui;
   work.is_threaded = is_threaded;
   work.icon_batch   = NULL;
   work.icon_scratch = NULL;

   filter = gfx_display_texture_filter();
   rgba   = gfx_surface_wants_rgba();
   if (settings && settings->bools.menu_materialui_custom_icons)
   {
      materialui_icon_prefix_t prefix;
      materialui_icon_prefix(&prefix, settings->paths.directory_assets);
      gfx_surface_submit_named_with_work(mui->textures.list, MUI_TEXTURE_QR_FIRST,
            filter, materialui_texture_file_path, &prefix, rgba,
            materialui_reset_layout_and_masks, &work);
   }
   else
      materialui_reset_layout_and_masks(&work);

#ifdef HAVE_RQR
   menu_qr_icons_load(mui->textures.list + MUI_TEXTURE_QR_FIRST);
#endif
   materialui_builtin_icons(&work, filter, rgba);
   menu_icon_batch_end(work.icon_batch);
   free(work.icon_scratch);

   if (path_is_valid(path_menu_wallpaper))
      task_push_image_load(path_menu_wallpaper,
            gfx_surface_wants_rgba(), 0,
            menu_display_wallpaper_cap(),
            menu_display_handle_wallpaper_upload, NULL);

   if (settings && settings->bools.menu_materialui_icons_enable)
      menu_core_art_bind(&mui->core_art,
            MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0),
            materialui_set_core_platform, MENU_ART_MATERIAL);
   materialui_context_reset_playlist_icons(mui);
   menu_screensaver_context_destroy(mui->screensaver);

   if (path_is_valid(mui->savestate_thumbnail_file_path))
      materialui_update_savestate_thumbnail_image(mui);

   video_driver_monitor_reset();
}

static int materialui_drop_playlist_image(materialui_handle_t *mui,
      const struct menu_file_drop *drop)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *list = menu->entries.list ? MENU_LIST_GET_SELECTION(menu->entries.list, 0) : NULL;
   unsigned header = disp_get_ptr()->header_height;
   bool desktop = mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP;
   bool dual = mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON;
   bool secondary = (mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED) != 0;
   unsigned w = mui->thumbnail_width_max, h = mui->thumbnail_height_max;
   size_t first = desktop ? menu->selection_ptr : mui->first_onscreen_entry;
   size_t last = desktop ? first : mui->last_onscreen_entry;
   size_t i;
   if (!list || !mui->playlist || !menu->thumbnail_path_data
         || (!desktop && !dual && !materialui_is_thumbnail_list(mui))
         || mui->transition_x_offset || menu_input_dialog_get_display_kb()
         || mui->flags & (MUI_FLAG_SHOW_SCREENSAVER | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         || drop->y < (int)header || drop->y >= (int)VIDEO_SCALE_H(mui->last_dims)
            - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height)
      return -1;
   if (!desktop && first)
      first--;
   for (i = first; i <= last && i < list->size; i++)
   {
      size_t row = i;
      materialui_node_t *node = (materialui_node_t*)list->list[row].userdata;
      float x, y;
      unsigned slot;
      if (!node || !node->thumbnails)
         continue;
      if (desktop)
      {
         if (node->thumbnails->primary.status == GFX_THUMBNAIL_STATUS_UNKNOWN
               && node->thumbnails->secondary.status == GFX_THUMBNAIL_STATUS_UNKNOWN
               && mui->desktop_thumbnail_last_selection < list->size)
         {
            row = mui->desktop_thumbnail_last_selection;
            node = (materialui_node_t*)list->list[row].userdata;
            if (!node || !node->thumbnails)
               continue;
         }
         x = mui->landscape_optimization.border_width + mui->margin
               + (mui->landscape_optimization.enabled ? mui->entry_divider_width : 0);
         y = header + mui->margin;
      }
      else
      {
         x = node->layout.x + mui->margin;
         y = header - mui->scroll_y + node->layout.y;
         if (dual)
         {
            if (!secondary)
               x += w * 0.5f;
            y += mui->dip_base_unit_size / 10.0f;
         }
         else
            y += (node->layout.entry_height - h) * 0.5f;
      }
      for (slot = 0; slot < (secondary ? 2u : 1u); slot++)
      {
         gfx_thumbnail_path_data_t *path = menu->thumbnail_path_data;
         enum gfx_thumbnail_id id = slot ? GFX_THUMBNAIL_LEFT : GFX_THUMBNAIL_RIGHT;
         if (slot && desktop)
            y += h + mui->margin;
         else if (slot)
            x = node->layout.x + node->layout.entry_width - mui->margin - w;
         if (!menu_drop_hits_thumbnail(drop, slot ? &node->thumbnails->secondary
                  : &node->thumbnails->primary, x, y, VIDEO_SCALE_PACK(w, h),
                  GFX_THUMBNAIL_ALIGN_CENTRE))
            continue;
         /* Use the same per-row scratch as the thumbnail streams.
          * The system is already set and the drop consumes the path
          * synchronously or copies it for the HTTP task. */
         if (path->system[0] && gfx_thumbnail_set_content_playlist(
                  path, mui->playlist, list->list[row].entry_idx)
               && gfx_thumbnail_update_path(path, id)
               && menu_thumbnail_replace(drop, slot ? path->left_path : path->right_path, path))
            gfx_thumbnail_reset(slot ? &node->thumbnails->secondary : &node->thumbnails->primary);
         return 0;
      }
   }
   return -1;
}

static int materialui_environ(enum menu_environ_cb type, void *data,
      void *userdata)
{
   materialui_handle_t *mui = (materialui_handle_t*)userdata;

   if (!mui)
      return -1;

   switch (type)
   {
      case MENU_ENVIRON_DROP_HIT_ENTRY:
         {
            const struct menu_drop_row *row = (const struct menu_drop_row*)data;
            materialui_node_t *node = (materialui_node_t*)row->node;
            unsigned header = disp_get_ptr()->header_height;
            float y;
            if (!node || mui->transition_x_offset
                  || mui->flags & (MUI_FLAG_SHOW_SCREENSAVER | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS))
               return -1;
            y = header - mui->scroll_y + node->layout.y;
            return row->x >= node->layout.x && row->x < node->layout.x + node->layout.entry_width
                  && row->y >= (int)header && row->y < (int)VIDEO_SCALE_H(mui->last_dims)
                     - (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height
                  && row->y >= y && row->y < y + node->layout.entry_height ? 0 : -1;
         }
      case MENU_ENVIRON_DROP_THUMBNAIL:
         return materialui_drop_playlist_image(mui, (const struct menu_file_drop*)data);
      case MENU_ENVIRON_HAS_HTTP_MOVIE:
         return gfx_thumbnail_has_file(mui->browser_thumbnail, (const char*)data)
               && mui->browser_thumbnail->http_movie ? 0 : -1;
#ifdef HAVE_AUDIOMIXER
      case MENU_ENVIRON_OPEN_MUSIC:
#endif
      case MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE:
#ifdef HAVE_NETWORKING
      case MENU_ENVIRON_OPEN_HTTP_MOVIE:
#endif
         materialui_hide_fullscreen_thumbnails(mui, false);
#ifdef HAVE_NETWORKING
         if (type == MENU_ENVIRON_OPEN_HTTP_MOVIE)
         {
            if (!gfx_thumbnail_request_http_movie((const char*)data, mui->browser_thumbnail))
               return -1;
         }
         else
#endif
#ifdef HAVE_AUDIOMIXER
         if (type == MENU_ENVIRON_OPEN_MUSIC)
         {
            if (!gfx_thumbnail_request_music_file((const char*)data, mui->browser_thumbnail))
               return -1;
         }
         else
#endif
         if (!gfx_thumbnail_show_image(mui->browser_thumbnail, (struct texture_image*)data))
            return -1;
         mui->clipboard_image_open = true;
         mui->fullscreen_thumbnail_selection = menu_state_get_ptr()->selection_ptr;
         mui->fullscreen_thumbnail_alpha = 1.0f;
         mui->flags |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
         strlcpy(mui->fullscreen_thumbnail_label, type != MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE
               ? path_basename((const char*)data) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE),
               sizeof(mui->fullscreen_thumbnail_label));
         return 0;
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      case MENU_ENVIRON_COPY_VIEWER_IMAGE:
         return menu_media_copy_thumbnail(&mui->media, (const struct texture_image*)data) ? 0 : -1;
#endif
      case MENU_ENVIRON_QUERY_FULLSCREEN_THUMBNAILS:
         return (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_PRESET_APPLIED:
         return menu_media_controls_preset_applied(&mui->media) ? 0 : -1;
      case MENU_ENVIRON_FULLSCREEN_SHADERS:
         return menu_media_controls_toggle_shaders(&mui->media) ? 0 : -1;
      case MENU_ENVIRON_ENABLE_MOUSE_CURSOR:
         mui->flags     |=  MUI_FLAG_SHOW_MOUSE;
         break;
      case MENU_ENVIRON_DISABLE_MOUSE_CURSOR:
         mui->flags     &= ~MUI_FLAG_SHOW_MOUSE;
         break;
      case MENU_ENVIRON_RESET_HORIZONTAL_LIST:
         {
            settings_t *settings        = config_get_ptr();
            struct menu_state *menu_st  = menu_state_get_ptr();
            const menu_rows_t *stack    = menu_st->entries.list
                  ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;

            /* Reset playlist icon list */
            materialui_refresh_playlist_icon_list(mui,
                  settings->paths.directory_playlist,
                  settings->bools.menu_materialui_icons_enable,
                  settings->bools.menu_materialui_playlist_icons_enable);
            materialui_context_reset_playlist_icons(mui);

            /* Collection picker rows also store sorted icon indices
             * when browsing below the Playlists tab. */
            if ((mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
                  || ((mui->flags & MUI_FLAG_IS_FILE_LIST)
                     && filebrowser_get_type() == FILEBROWSER_SELECT_COLLECTION)
                  || (stack && stack->size
                     && string_is_equal(stack->list[stack->size - 1].label,
                        msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST))))
               menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                                          |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         }
         break;
      case MENU_ENVIRON_ENABLE_SCREENSAVER:
         /* Wake input is intercepted, so the active gesture may
          * never receive its release. Restore thumbnail timing now. */
         materialui_cancel_pointer_press(mui);
         mui->flags |=  MUI_FLAG_SHOW_SCREENSAVER;
         break;
      case MENU_ENVIRON_DISABLE_SCREENSAVER:
         mui->flags &= ~MUI_FLAG_SHOW_SCREENSAVER;
         break;
      default:
         return -1;
   }

   return 0;
}

/* Called before we push the new list after:
 * - Clicking a menu-type tab on the navigation bar
 * - Using left/right to navigate between top level menus */
static bool materialui_preswitch_tabs(materialui_handle_t *mui,
      materialui_nav_bar_menu_tab_t *target_tab)
{
   size_t stack_size              = 0;
   menu_rows_t *menu_stack        = NULL;
   bool stack_flushed             = false;
   struct menu_state   *menu_st   = menu_state_get_ptr();
   menu_list_t *menu_list         = menu_st->entries.list;

   /* Pressing a navigation menu tab always returns us to
    * one of the top level menus. There are two ways to
    * implement this:
    * 1) Push a new menu list
    * 2) Reset the current menu stack, then switch
    *    to new menu
    * Option 1 seems like a good idea, since it means the
    * user's last menu position is remembered (so a back
    * action still works as expected after switching to the
    * new top level menu) - but the issue here is that the
    * menu stack can easily balloon to 'infinite' size,
    * which we simply cannot allow.
    * So we choose option 2 instead.
    * Thus, if the current menu stack size is greater than
    * 1, flush it all away...
    * Note: As far as I can tell, this if functionally
    * identical to just triggering multiple 'back' actions,
    * and so should be 'safe' */
   if (materialui_list_get_size(mui, MENU_LIST_PLAIN) > 1)
   {
      stack_flushed = true;
      menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
      /* Clear this, just in case... */
      filebrowser_clear_type();
   }

   /* Get current stack
    * (stack size should be zero here, but account
    * for unknown errors)  */
   menu_stack = MENU_LIST_GET(menu_list, 0);
   stack_size = menu_stack->size;

   /* Sanity check
    * Note: if this fails, then 'stack flushed'
    * status is irrelevant... */
   if (stack_size < 1)
      return false;

   /* Assign new label/type */
   switch (target_tab->type)
   {
      case MUI_NAV_BAR_MENU_TAB_PLAYLISTS:
         menu_rows_set_label_at_offset(menu_stack, stack_size - 1,
            MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);
         menu_stack->list[stack_size - 1].type =
            MENU_PLAYLISTS_TAB;
         break;
      case MUI_NAV_BAR_MENU_TAB_SETTINGS:
         menu_rows_set_label_at_offset(menu_stack, stack_size - 1,
            MENU_ENUM_LABEL_SETTINGS_TAB_STR);
         menu_stack->list[stack_size - 1].type =
            MENU_SETTINGS;
         break;
      case MUI_NAV_BAR_MENU_TAB_MAIN:
      default:
         menu_rows_set_label_at_offset(menu_stack, stack_size - 1,
            MENU_ENUM_LABEL_MAIN_MENU_STR);
         menu_stack->list[stack_size - 1].type =
            MENU_SETTINGS;
         break;
   }

   return stack_flushed;
}

/* Navigates to a top level menu tab
 * > If tab != NULL, switches directly to tab
 * > If tab == NULL, this is a left/right navigation
 *   event - in this case, 'action' is used to determine
 *   target tab */
static int materialui_switch_tabs(materialui_handle_t *mui,
      materialui_nav_bar_menu_tab_t *tab, enum menu_action action)
{
   materialui_nav_bar_menu_tab_t *target_tab = tab;

   /* Reset status parameters to default values
    * > Saves checks later */
   mui->flags &= ~(MUI_FLAG_MENU_STACK_FLUSHED
                 | MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED
                  );

   /* If target tab is NULL, interpret menu action */
   if (!target_tab)
   {
      int target_tab_index = 0;

      switch (action)
      {
         case MENU_ACTION_LEFT:
            {
               target_tab_index = (int)mui->nav_bar.active_menu_tab_index - 1;

               if (target_tab_index < 0)
               {
                  target_tab_index  = (int)mui->nav_bar.num_menu_tabs - 1;
                  mui->flags       |= MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED;
               }
            }
            break;
         case MENU_ACTION_RIGHT:
            {
               target_tab_index = (int)mui->nav_bar.active_menu_tab_index + 1;

               if (target_tab_index >= (int)mui->nav_bar.num_menu_tabs)
               {
                  target_tab_index  = 0;
                  mui->flags       |= MUI_FLAG_NAVBAR_MENU_NAVIGATION_WRAPPED;
               }
            }
            break;
         default:
            /* Error condition */
            return -1;
      }

      target_tab = &mui->nav_bar.menu_tabs[target_tab_index];
   }

   /* Cannot switch to a tab that is already active */
   if (!target_tab->active)
   {
      struct menu_state   *menu_st = menu_state_get_ptr();
      menu_list_t *menu_list       = menu_st->entries.list;
      menu_rows_t *selection_buf   = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
      bool stack_flushed           = false;
      int ret                      = 0;

      /* Sanity check */
      if (!selection_buf)
         return -1;

      /* Perform pre-switch operations */
      stack_flushed = materialui_preswitch_tabs(mui, target_tab);

      /* Perform switch */
      ret           = menu_driver_deferred_push_content_list(
            selection_buf);

      /* Note: If materialui_preswitch_tabs() flushes
       * the stack, then both materialui_preswitch_tabs()
       * AND action_content_list_switch() will cause the
       * menu to refresh
       * > For animation purposes, we therefore cannot
       *   register MUI_FLAG_MENU_STACK_FLUSHED status until
       *   AFTER action_content_list_switch() has been
       *   called */
      if (stack_flushed)
         mui->flags |=  MUI_FLAG_MENU_STACK_FLUSHED;
      else
         mui->flags &= ~MUI_FLAG_MENU_STACK_FLUSHED;

      return ret;
   }

   return 0;
}

/* If viewing a playlist with thumbnails enabled,
 * cycles current thumbnail view mode */
static void materialui_switch_list_view(materialui_handle_t *mui,
      struct menu_state *menu_st, settings_t *settings)
{
   bool secondary_thumbnail_enabled_prev = mui->flags &
      MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED;

   /* Only enable view switching if we are currently viewing
    * a playlist with thumbnails enabled */
   if (     ((mui->list_view_type == MUI_LIST_VIEW_DEFAULT) && !(mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
         || (!(mui->flags & MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE)))
      return;

   /* If currently selected item is off screen, then
    * changing the view mode will throw the user to
    * an unexpected off screen location...
    * To prevent this, must immediately select the
    * 'middle' on screen entry */
   materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);

   /* Update setting based upon current display orientation */
   if (mui->flags & MUI_FLAG_IS_PORTRAIT)
   {
      configuration_set_uint(
            settings,
            settings->uints.menu_materialui_thumbnail_view_portrait,
            settings->uints.menu_materialui_thumbnail_view_portrait + 1);

      if (settings->uints.menu_materialui_thumbnail_view_portrait >=
            MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_LAST)
         configuration_set_uint(settings,
               settings->uints.menu_materialui_thumbnail_view_portrait, 0);
   }
   else
   {
      configuration_set_uint(settings,
            settings->uints.menu_materialui_thumbnail_view_landscape,
            settings->uints.menu_materialui_thumbnail_view_landscape + 1);

      if (settings->uints.menu_materialui_thumbnail_view_landscape >=
            MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LAST)
         configuration_set_uint(settings,
               settings->uints.menu_materialui_thumbnail_view_landscape, 0);
   }

   /* Update list view parameters */
   materialui_update_list_view(mui, menu_st, settings);

   /* If the new list view does not have thumbnails
    * enabled, or last view had dual thumbnails and
    * current does not, reset all existing thumbnails
    * (this would happen automatically at the next
    * menu level change - or destroy context, etc.
    * - but it's cleanest to do it here) */
   if (     (mui->list_view_type == MUI_LIST_VIEW_DEFAULT)
         || (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST)
         || (  (secondary_thumbnail_enabled_prev)
            && (!(mui->flags & MUI_FLAG_SECONDARY_THUMBNAIL_ENABLED))))
      materialui_reset_thumbnails(mui);

   /* We want to 'fade in' when switching views, so
    * trigger normal transition animation */
   materialui_init_transition_animation(mui, settings);

   mui->flags |= MUI_FLAG_NEED_COMPUTE;
   /* The list itself changed; scroll must be re-derived. */
   mui->preserve_scroll_on_compute = false;
}

/* Material UI requires special handling of certain
 * menu input functions, due to the fact that navigation
 * controls are relative to the currently selected item,
 * but with Material UI it is common for the currently
 * selected item to be off screen (so normal up/down/left/
 * right input can send the user to unexpected menu
 * locations).
 * This function pre-processes a menu action, performing
 * internal navigation adjustments.
 * The returned menu action will in most cases be the same
 * as the provided function argument, but may be
 * MENU_ACTION_NOOP if the current selection position
 * requires input to be inhibited */
static enum menu_action materialui_parse_menu_entry_action(
      materialui_handle_t *mui, enum menu_action action)
{
   enum menu_action new_action = action;
   struct menu_state *menu_st  = menu_state_get_ptr();

   /* A second activation must not launch again or extend the hold.
    * Keep fullscreen media controls available during startup. */
   if (mui->transition_alpha_lock
         && !(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT))
      return MENU_ACTION_NOOP;

   /* Settings pickers retain the viewer's browser_path for the inset.
    * It cannot identify the row being activated in the picker. */
   if (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && !menu_media_controls_settings_active(&mui->media)
         && (((mui->flags & MUI_FLAG_IS_FILE_LIST)
               && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT || action == MENU_ACTION_START)
               && menu_media_selected_is_viewable(menu_st))
            || ((mui->flags & MUI_FLAG_IS_PLAYLIST)
               && action == MENU_ACTION_OK
               && menu_media_selected_in_history(menu_st))))
   {
      /* Media activation runs before the normal list action checks.
       * Direct launches can precede the first browser layout. */
      if (!menu_tiles_activation_visible(menu_st->selection_ptr,
               materialui_entry_onscreen(mui, menu_st->selection_ptr))
            && !menu_driver_media_startup_token())
         return MENU_ACTION_NOOP;

      materialui_browser_update(mui, menu_st, true);
      if (*mui->browser_path)
      {
         materialui_show_fullscreen_thumbnails(mui, menu_st, menu_st->selection_ptr);
         return MENU_ACTION_NOOP;
      }
   }

   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_media_controls_action(&mui->media, action,
            menu_driver_get_current_time()))
      return MENU_ACTION_NOOP;
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && *mui->browser_path && !menu_media_controls_settings_active(&mui->media)
         && menu_media_step_viewer(&mui->media, menu_st, action,
               config_get_ptr()->bools.menu_navigation_wraparound_enable))
   {
      mui->fullscreen_thumbnail_selection = menu_st->selection_ptr;
      materialui_browser_update(mui, menu_st, false);
      return MENU_ACTION_NOOP;
   }
   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && action == MENU_ACTION_OK
         && (((mui->flags & MUI_FLAG_IS_FILE_LIST)
               && menu_media_selected_is_viewable(menu_st))
            || ((mui->flags & MUI_FLAG_IS_PLAYLIST) && *mui->browser_path)))
      return MENU_ACTION_NOOP;

   /* Interrupt the launch before navigation can change the selection
    * or switch tabs while the list is hidden. */
   if (mui->transition_alpha_lock)
   {
      switch (action)
      {
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
         case MENU_ACTION_LEFT:
         case MENU_ACTION_RIGHT:
         case MENU_ACTION_SCROLL_UP:
         case MENU_ACTION_SCROLL_DOWN:
         case MENU_ACTION_SCAN:
         case MENU_ACTION_CANCEL:
            materialui_restore_list_alpha(mui, true);
            return MENU_ACTION_NOOP;
         default:
            break;
      }
   }

   /* Pointer scrolling can leave the selected search result offscreen.
    * Restore visible focus before allowing a value change or reset. */
   if (mui->settings_results &&
       (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT ||
        action == MENU_ACTION_OK || action == MENU_ACTION_SELECT ||
        action == MENU_ACTION_START) &&
       !materialui_entry_onscreen(mui, menu_st->selection_ptr))
   {
      menu_list_t *list = menu_st->entries.list;
      menu_rows_t *rows = list ? MENU_LIST_GET_SELECTION(list, 0) : NULL;
      if (rows && mui->first_onscreen_entry <= mui->last_onscreen_entry &&
          mui->last_onscreen_entry < rows->size)
         materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);
      return MENU_ACTION_NOOP;
   }

   /* Scan user inputs */
   switch (action)
   {
      case MENU_ACTION_UP:
      case MENU_ACTION_DOWN:
         /* A refreshed browser has no current visible range until layout.
          * Keep moving from the selected file when input beats that frame. */
         if (!(mui->flags & MUI_FLAG_IS_FILE_LIST)
               || !(mui->flags & MUI_FLAG_NEED_COMPUTE))
            materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);

         if (     (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
               && (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
               && !materialui_is_savestate_slot(mui))
            return MENU_ACTION_NOOP;

         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         if (menu_settings_search_active())
            break;
         /* Navigate left/right
          * > If this is a top level menu *and* the navigation
          *   bar is shown, left/right is used to switch tabs */
         if ((mui->nav_bar.location != MUI_NAV_BAR_LOCATION_HIDDEN) &&
             (materialui_list_get_size(mui, MENU_LIST_PLAIN) == 1))
         {
            retro_time_t current_time = menu_driver_get_current_time();
            /* Determine whether in put repeat is
             * currently active
             * > This is always true when scroll
             *   acceleration is greater than zero */
            size_t scroll_accel       = menu_st->scroll.acceleration;
#ifdef HAVE_AUDIOMIXER
            if ((current_time - mui->last_tab_switch_time) >= MUI_TAB_SWITCH_REPEAT_DELAY ||
                  scroll_accel <= 0)
               audio_driver_mixer_play_scroll_sound(action == MENU_ACTION_RIGHT);
#endif
            if (scroll_accel > 0)
            {
               /* Ignore input action if tab switch period
                * is less than defined limit */
               if ((current_time - mui->last_tab_switch_time) <
                     MUI_TAB_SWITCH_REPEAT_DELAY)
               {
                  new_action = MENU_ACTION_NOOP;
                  break;
               }
            }
            mui->last_tab_switch_time = current_time;

            /* Perform tab switch */
            materialui_switch_tabs(mui, NULL, action);
            new_action = MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE_LABEL;
         }
         else
         {
            /* If this is a playlist, file list or drop down
             * list, left/right are used for fast navigation
             * > If current selection is off screen, auto select
             *  'middle' item */
            if (     (mui->flags & MUI_FLAG_IS_PLAYLIST)
                  || (mui->flags & MUI_FLAG_IS_FILE_LIST)
                  || (mui->flags & MUI_FLAG_IS_DROPDOWN_LIST))
               materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);
            else
            {
               size_t selection           = menu_st->selection_ptr;

               /* In all other cases, if current selection is off
                * screen, have to disable input - otherwise user can
                * inadvertently change the value of settings they
                * cannot see... */
               if (!materialui_entry_onscreen(mui, selection))
                  new_action = MENU_ACTION_NOOP;
            }
         }
         break;
      case MENU_ACTION_SCROLL_UP:
         /* Descend alphabet (Z towards A)
          * > If this is the playlists tab, an alphabet
          *   search is highly ineffective - instead,
          *   interpret this as a 'left' scroll action */
         if (mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
         {
            materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);
            new_action = MENU_ACTION_LEFT;
         }
         /* > ...otherwise, if current selection is off
          *   screen, auto select *last* item */
         else
            materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_LAST);

         break;
      case MENU_ACTION_SCROLL_DOWN:
         /* Ascend alphabet (A towards Z)
          * > If this is the playlists tab, an alphabet
          *   search is highly ineffective - instead,
          *   interpret this as a 'right' scroll action */
         if (mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
         {
            materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_CENTRE);
            new_action = MENU_ACTION_RIGHT;
         }
         /* > ...otherwise, if current selection is off
          *   screen, auto select *first* item */
         else
            materialui_auto_select_onscreen_entry(mui, MUI_ONSCREEN_ENTRY_FIRST);

         break;
      case MENU_ACTION_SCAN:
         /* - If this is a playlist, 'scan' command is used
          *   to randomize current selection
          * - If this is not a playlist, perform default
          *   'scan' action *if* current selection is
          *   on screen */
         {
            size_t selection           = menu_st->selection_ptr;

            if (mui->flags & MUI_FLAG_IS_PLAYLISTS_TAB)
            {
               size_t new_selection = menu_playlists_tab_random_selection(selection);

               if (new_selection != selection)
               {
                  menu_st->selection_ptr = new_selection;
                  if (menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, false);
               }

               new_action = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
               if (new_selection != selection)
                  audio_driver_mixer_play_scroll_sound(true);
#endif
               break;
            }
            else if ((mui->flags & MUI_FLAG_IS_PLAYLIST)
                  || (mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
            {
               size_t new_selection = menu_playlist_random_selection(selection, mui->flags & MUI_FLAG_IS_EXPLORE_LIST);

               if (new_selection != selection)
               {
                  menu_st->selection_ptr = new_selection;
                  if (menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, false);
               }

               new_action = MENU_ACTION_NOOP;

#ifdef HAVE_AUDIOMIXER
               if (new_selection != selection)
                  audio_driver_mixer_play_scroll_sound(true);
#endif
            }
            /* Save state delete */
            else if (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
            {
               action_delete_savestate(NULL, NULL, 0, 0);
               new_action = MENU_ACTION_NOOP;
            }
            else if (!materialui_entry_onscreen(mui, selection))
               new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_START:
         if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         {
            materialui_hide_fullscreen_thumbnails(mui, true);
            new_action     = MENU_ACTION_NOOP;
            break;
         }
         /* - If this is a playlist, attempt to show
          *   fullscreen thumbnail view
          * - If this is not a playlist, perform default
          *   'start' action *if* current selection is
          *   on screen */
         {
            size_t selection           = menu_st->selection_ptr;

            if (     (mui->flags & MUI_FLAG_IS_PLAYLIST)
                  || (mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
            {
               materialui_show_fullscreen_thumbnails(mui, menu_st, selection);
               new_action = MENU_ACTION_NOOP;
            }
            else if (!materialui_entry_onscreen(mui, selection))
               new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SEARCH:
         /* Save state slot fullscreen toggle */
         if (mui->flags & MUI_FLAG_IS_SAVESTATE_LIST)
         {
            if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
               materialui_hide_fullscreen_thumbnails(mui, true);
            else
            {
               materialui_update_savestate_thumbnail_image(mui);
               materialui_show_fullscreen_thumbnails(mui, menu_st, menu_st->selection_ptr);
            }
            new_action = MENU_ACTION_NOOP;
         }
         /* Playlist thumbnail cycle */
         else if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         {
            action_switch_thumbnail(NULL, NULL, 0, 0);
            new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_INFO:
         /* Well here's a fine piece of nonsense...
          * > Whenever an 'info' action is performed,
          *   materialui_list_insert() gets called, which
          *   in turn causes materialui_compute_entries_box()
          *   to be called
          * > For node sizes to be determined correctly by
          *   materialui_compute_entries_box(), we need
          *   complete menu entry sublabel text
          * > When viewing a playlist, sublabel text is
          *   determined by action_bind_sublabel_playlist_entry()
          * > action_bind_sublabel_playlist_entry() skips content
          *   runtime info if the input 'label' argument does not
          *   correspond to a valid playlist type
          * > ...and guess what: when showing an info box, the
          *   'label' argument passed to action_bind_sublabel_playlist_entry()
          *   gets changed to 'info_screen' - which isn't a valid
          *   playlist type (obviously...)
          * The net result is that an info action on a playlist
          * entry completely screws up the node dimensions,
          * because we end up measuring the height of the wrong
          * sublabel text...
          * Since playlist entries have no info data anyway, we
          * avoid this foolishness by simply disabling the 'info'
          * action when viewing playlists...
          * In addition, an 'info' action is only valid in general
          * if the currently selected entry is on screen */
         {
            size_t selection           = menu_st->selection_ptr;

            /* - If this is a playlist, 'info' command is used
             *   to cycle current thumbnail view
             * - If this is not a playlist, perform default
             *   'info' action *if* current selection is
             *   on screen */

            if (     (mui->flags & MUI_FLAG_IS_PLAYLIST)
                  || (mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
            {
               settings_t *settings = config_get_ptr();
               if (settings)
                  materialui_switch_list_view(mui, menu_st, settings);
               new_action = MENU_ACTION_NOOP;
            }
            else if (!menu_tiles_activation_visible(selection,
                     materialui_entry_onscreen(mui, selection)))
               new_action = MENU_ACTION_NOOP;
         }
         break;
      case MENU_ACTION_SELECT:
      case MENU_ACTION_OK:
         /* An ignored activation must not arm the single-click
          * launch transition and consume the next navigation action. */
         if (!menu_core_grid_selection_visible()
               && !menu_tiles_activation_visible(menu_st->selection_ptr,
                  materialui_entry_onscreen(mui, menu_st->selection_ptr)))
            return MENU_ACTION_NOOP;

         /* Make transition smoother for single-click playlist launching */
         if (     config_get_ptr()->bools.input_menu_singleclick_playlists
               && (  mui->flags & MUI_FLAG_IS_PLAYLIST
                  || mui->flags & MUI_FLAG_IS_EXPLORE_LIST))
         {
            if (mui->flags & MUI_FLAG_IS_EXPLORE_LIST)
            {
#if defined(HAVE_LIBRETRODB)
               const menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
               size_t selection = menu_st->selection_ptr;
               unsigned type;
               /* The visible range can outlive a shortened Explore list. */
               if (!rows || selection >= rows->size)
                  return MENU_ACTION_NOOP;

               type = rows->list[selection].type;
               if (     type == FILE_TYPE_RDB
                     || type == FILE_TYPE_PLAIN
                     || !menu_explore_is_content_list())
                  break;
#endif
            }
            mui->transition_alpha_lock = true;
            mui->draw_entry_hold_until = menu_driver_get_current_time()
                  + MENU_DRAW_ENTRY_DELAY;
         }
         break;
      case MENU_ACTION_CANCEL:
         if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         {
            materialui_hide_fullscreen_thumbnails(mui, true);
            new_action     = MENU_ACTION_NOOP;
            break;
         }

         if (menu_settings_search_active())
            break;
         /* If user hides navigation bar via the settings
          * tab, pressing cancel (several times) will return
          * them to the top level settings menu - but since
          * left/right does not switch tabs when the navigation
          * bar is hidden, they will get 'stuck' (i.e. cannot
          * return to the main menu)
          * > We therefore have to handle this special case
          *   by switching to the main menu tab whenever the
          *   user instigates a cancel action from any top
          *   level menu other than main *if* the navigation
          *   bar is hidden */
         if (materialui_list_get_size(mui, MENU_LIST_PLAIN) == 1)
         {
            size_t i;
            size_t main_menu_tab_index                   = 0;
            materialui_nav_bar_menu_tab_t *main_menu_tab = NULL;

            /* Find index of main menu tab */
            for (i = 0; i < mui->nav_bar.num_menu_tabs; i++)
            {
               if (mui->nav_bar.menu_tabs[i].type == MUI_NAV_BAR_MENU_TAB_MAIN)
               {
                  main_menu_tab       = &mui->nav_bar.menu_tabs[i];
                  main_menu_tab_index = i;
               }
            }

            /* If current tab is not main, switch to main */
            if (     main_menu_tab
                  && main_menu_tab_index != mui->nav_bar.active_menu_tab_index
                  && config_get_ptr()->bools.input_menu_allow_tabs_back)
            {
               materialui_switch_tabs(mui, main_menu_tab, MENU_ACTION_NOOP);
               new_action = MENU_ACTION_NOOP;
#ifdef HAVE_AUDIOMIXER
               audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_CANCEL);
#endif
            }
            else if (main_menu_tab_index == mui->nav_bar.active_menu_tab_index)
            {
               /* Jump to first item on Main Menu */
               menu_st->selection_ptr = 0;
               materialui_navigation_set(mui, true);
            }
         }
         break;
      default:
         /* In all other cases, pass through input
          * menu action without intervention */
         break;
   }

   return new_action;
}

/* Menu entry action callback
 * > Performs required Material UI menu
 *   input handling/pre-processing */
static int materialui_menu_entry_action(
      void *userdata, struct menu_row_view *entry,
      size_t i, enum menu_action action)
{
   size_t new_selection;
   struct menu_state *menu_st  = menu_state_get_ptr();
   materialui_handle_t *mui    = (materialui_handle_t*)userdata;
   struct menu_row_view *entry_ptr     = entry;
   size_t selection            = i;
   enum menu_action new_action;
   if (mui->popup.rows)
   {
      materialui_popup_t *popup = &mui->popup;
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      int step = 0;
      switch (action)
      {
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
            return generic_menu_entry_action(userdata, entry, i, action);
         case MENU_ACTION_SCROLL_UP: step = -(int)popup->slots; break;
         case MENU_ACTION_SCROLL_DOWN: step = (int)popup->slots; break;
         case MENU_ACTION_CANCEL:
         case MENU_ACTION_OK:
         case MENU_ACTION_SELECT:
         case MENU_ACTION_NOOP:
            return generic_menu_entry_action(userdata, entry, i, action);
         default: return 0;
      }
      menu_st->selection_ptr = (size_t)MAX(0, MIN((int)list->size - 1, (int)i + step));
      materialui_navigation_set(mui, true);
      return 0;
   }
   /* Process input action */
   new_action = materialui_parse_menu_entry_action(mui, action);

   /* NOTE: It would make sense to stop here if the
    * resultant action is a NOOP (MENU_ACTION_NOOP),
    * but the underlying menu code requires us to call
    * generic_menu_entry_action() even in this case.
    * If we don't, internal breakage will occur - so
    * ignore new_action type, and just continue
    * regardless... */

   /* Check whether current selection has changed
    * (due to automatic on screen entry selection...) */
   new_selection = menu_st->selection_ptr;

   if (new_selection != selection) /* Changed? */
   {
      static struct menu_row_view new_entry;

      /* Selection has changed - must update entry
       * pointer (we could probably get away without
       * doing this, but it would break the API...) */
      MENU_ENTRY_INITIALIZE(new_entry);
      new_entry.flags &= ~(MENU_ENTRY_FLAG_PATH_ENABLED
                         | MENU_ENTRY_FLAG_LABEL_ENABLED
                         | MENU_ENTRY_FLAG_VALUE_ENABLED);
      menu_entry_get(&new_entry, 0, new_selection, NULL, true);
      entry_ptr                    = &new_entry;
   }

   /* Call standard generic_menu_entry_action() function */
   return generic_menu_entry_action(userdata, entry_ptr, new_selection, new_action);
}

/* A new list has been pushed. We use this callback to customize a few lists for
   this menu driver */
static int materialui_list_push(void *data, void *userdata,
      menu_displaylist_info_t *info, unsigned type)
{
   materialui_handle_t *mui = (materialui_handle_t*)userdata;
   menu_rows_t *list = info->list;
   size_t i, begin, end, anchor, count, bytes;
   const settings_t *settings;
   char *text;
   bool show_help, selected_only;
   enum msg_hash_enums setting_id;
   int top, bottom, above, below, left, right, gap;
   unsigned row;
   materialui_popup_t *popup;
   bool shader = type == DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PARAMETER
         || type == DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PRESET_PARAMETER;
   if (!mui || (!shader && (type != DISPLAYLIST_DROPDOWN_LIST && type != DISPLAYLIST_DROPDOWN_LIST_SPECIAL))
         || (!shader && (!mui->settings_page || !info->path))
         || mui->settings_results || mui->popup.rows || !list
         || !disp_get_ptr()->dispctx || !disp_get_ptr()->dispctx->scissor_begin
         || !disp_get_ptr()->dispctx->scissor_end
         || list != MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0)
         || mui->list_view_type != MUI_LIST_VIEW_DEFAULT)
      return -1;
   setting_id = shader ? MSG_UNKNOWN : (enum msg_hash_enums)atoi(info->path);
   begin = mui->first_onscreen_entry;
   end = MIN(list->size, mui->last_onscreen_entry + 1);
   for (anchor = begin; anchor < end; anchor++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[anchor].actiondata;
      if (shader ? list->list[anchor].type == info->type
                 : cbs && cbs->setting && cbs->setting->enum_idx == setting_id)
         break;
   }
   if (anchor >= end || !list->list[anchor].userdata)
      return -1;
   {
      materialui_node_t *node = (materialui_node_t*)list->list[anchor].userdata;
      gap = (int)mui->margin / 2;
      top = disp_get_ptr()->header_height + gap;
      bottom = VIDEO_SCALE_H(mui->last_dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - gap;
      above = (int)(disp_get_ptr()->header_height + node->layout.y - mui->scroll_y) - top - gap;
      below = bottom - (top + above + gap + (int)node->layout.entry_height) - gap;
      left = (int)node->layout.x + mui->landscape_optimization.entry_margin + gap;
      right = (int)(node->layout.x + node->layout.entry_width) - mui->landscape_optimization.entry_margin - gap;
   }
   row = MAX(1U, mui->icon_size * 4 / 5);
   if (MAX(above, below) < (int)row || right - left < (int)(mui->margin * 5 + row * 2))
      return -1;
   popup = &mui->popup;
   settings = config_get_ptr();
   show_help = settings->bools.menu_show_sublabels;
   selected_only = settings->bools.menu_show_sublabels_current_selection_only;
   count = end - begin;
   if (count > SIZE_MAX / sizeof(*popup->rows))
      return -1;
   bytes = count * sizeof(*popup->rows);
   for (i = begin; i < end; i++)
   {
      size_t extra = menu_entry_snapshot_text(&list->list[i],
            show_help && (!selected_only || i == anchor), i == anchor, NULL, NULL);
      if (!list->list[i].userdata || extra > SIZE_MAX - bytes)
         return -1;
      bytes += extra;
   }
   popup->rows = (materialui_popup_row_t*)calloc(1, bytes);
   if (!popup->rows)
      return -1;
   text = (char*)(popup->rows + count);
   popup->count = count;
   popup->anchor = anchor - begin;
   popup->dims = mui->last_dims;
   popup->parent_scroll = mui->scroll_y;
   popup->parent_settings = mui->settings_page && !mui->settings_results;
   popup->parent_grouped = menu_has_settings_groups(
         MENU_LIST_GET(menu_state_get_ptr()->entries.list, 0), MENU_SETTINGS);
   popup->row_height = row;
   popup->slots = MIN(8U, (unsigned)MAX(above, below) / row);
   popup->max_width = right - left;
   popup->width = MIN(right - left, (int)(mui->font_data.list.glyph_width * 32));
   popup->x = right - popup->width;
   popup->opens_above = above > below;
   popup->y = below >= above ? bottom - below : top + above - (int)(row * popup->slots);
   strlcpy(popup->title, mui->menu_title, sizeof(popup->title));
   for (i = begin; i < end; i++)
   {
      materialui_popup_row_t *r = &popup->rows[i - begin];
      /* Freeze the visible geometry and icon IDs. Start fresh switch
       * animations for the popup. */
      {
         const materialui_node_t *node = (const materialui_node_t*)list->list[i].userdata;
         r->node.x = node->layout.x;
         r->node.y = node->layout.y - mui->scroll_y;
         r->node.entry_width = node->layout.entry_width;
         r->node.entry_height = node->layout.entry_height;
         r->node.text_height = node->layout.text_height;
         r->node.icon_type = node->layout.icon_type;
         r->node.icon_texture_index = node->layout.icon_texture_index;
         r->node.choice_list = node->layout.choice_list;
         r->node.stacked_slider = node->layout.stacked_slider;
         r->node.switch_progress = -1.0f;
      }
      MENU_ENTRY_INITIALIZE(r->entry);
      r->entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED
            | MENU_ENTRY_FLAG_VALUE_ENABLED | MENU_ENTRY_FLAG_BASELINE_ENABLED;
      text += menu_entry_snapshot_text(&list->list[i],
            show_help && (!selected_only || i == anchor), i == anchor, &r->entry, text);
   }
   /* Bind the entire tail before running callbacks on the source list. */
   for (i = begin; i < end; i++)
      menu_entry_get(&popup->rows[i - begin].entry, 0, i, list, true);
   if (popup->parent_grouped)
   {
      menu_settings_span_t span = {0};
      for (i = begin; i < end; i = span.end)
      {
         const materialui_node_t *first, *last;
         menu_settings_group_span(list, begin, end, i, &span);
         first = (const materialui_node_t*)list->list[i - span.above].userdata;
         last = (const materialui_node_t*)list->list[span.end - 1 + span.below].userdata;
         if (first && last)
         {
            popup->rows[i - begin].group_top = first->layout.y - mui->scroll_y;
            popup->rows[i - begin].group_height = last->layout.y + last->layout.entry_height - first->layout.y;
         }
      }
   }
   /* The ordinary dropdown builder owns the choices and applies the setting. */
   return -1;
}

/* Returns the active tab id */
static size_t materialui_list_get_selection(void *data)
{
   materialui_handle_t *mui   = (materialui_handle_t*)data;
   if (mui)
      return mui->nav_bar.active_menu_tab_index;
   return 0;
}

static bool materialui_hidden_list_at(const materialui_handle_t *mui,
      unsigned x, unsigned y)
{
   return mui->transition_alpha_lock
         && !(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && y >= disp_get_ptr()->header_height
         && y < VIDEO_SCALE_H(mui->last_dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims)
         && x < VIDEO_SCALE_W(mui->last_dims) - VIDEO_SCALE_W(mui->nav_bar_layout_dims);
}

static enum materialui_header_action materialui_header_action_at(
      const materialui_handle_t *mui, unsigned x, unsigned y)
{
   int right = (int)VIDEO_SCALE_W(mui->last_dims) - VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   int size  = mui->icon_size;

   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         || y < mui->sys_bar_height || y >= disp_get_ptr()->header_height
         || (int)x >= right)
      return MUI_HEADER_NONE;
   if (materialui_header_has_search(mui))
   {
      right -= size;
      if ((int)x >= right)
         return MUI_HEADER_SEARCH;
      if ((mui->flags & MUI_FLAG_IS_PLAYLIST)
            && (mui->flags & MUI_FLAG_PRIMARY_THUMBNAIL_AVAILABLE))
      {
         right -= size;
         if ((int)x >= right)
            return MUI_HEADER_SWITCH_VIEW;
      }

      /* Keep a gap beside the touch Back target. */
      if (!mui->settings_page && mui->pointer.type != MENU_POINTER_MOUSE)
         return (int)x <= right - size ? MUI_HEADER_BACK : MUI_HEADER_NONE;
   }

   /* Settings uses the same visible Back target for mouse and touch. */
   if ((mui->settings_page || mui->pointer.type == MENU_POINTER_MOUSE) && (int)x >= size)
      return MUI_HEADER_NONE;
   {
      menu_list_t *list = menu_state_get_ptr()->entries.list;
      return (mui->settings_results || (list && MENU_LIST_GET_STACK_SIZE(list, 0) > 1))
            ? MUI_HEADER_BACK : MUI_HEADER_NONE;
   }
}

static int materialui_nav_tab_at(const materialui_handle_t *mui,
      unsigned x, unsigned y)
{
   unsigned width  = VIDEO_SCALE_W(mui->last_dims);
   unsigned height = VIDEO_SCALE_H(mui->last_dims);
   size_t num_tabs = mui->nav_bar.num_menu_tabs + MUI_NAV_BAR_NUM_ACTION_TABS;

   if (mui->nav_bar.location == MUI_NAV_BAR_LOCATION_HIDDEN
         || x >= width || y >= height)
      return -1;

   /* Match the evenly spaced tab centres drawn by both layouts.
    * Dividing the bar length first loses pixels at each boundary. */
   if (mui->nav_bar.location == MUI_NAV_BAR_LOCATION_RIGHT)
      return x >= width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)
            ? (int)((y * num_tabs) / height) : -1;
   return y >= height - VIDEO_SCALE_H(mui->nav_bar_layout_dims)
         ? (int)((x * num_tabs) / width) : -1;
}

static bool materialui_outside_list(const materialui_handle_t *mui,
      unsigned x, unsigned y)
{
   return y < disp_get_ptr()->header_height
      || y >= VIDEO_SCALE_H(mui->last_dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims)
            - mui->status_bar.height - mui->pad_height
      || x >= VIDEO_SCALE_W(mui->last_dims) - VIDEO_SCALE_W(mui->nav_bar_layout_dims)
            - mui->browser_pane_width;
}

/* Navigation can change the selection before the pane redraws.
 * Require the displayed file at both ends of a preview tap. */
static bool materialui_preview_matches_selection(const materialui_handle_t *mui,
      const struct menu_state *menu_st)
{
   menu_list_t *lists = menu_st->entries.list;
   const menu_rows_t *rows = lists ? MENU_LIST_GET_SELECTION(lists, 0) : NULL;
   const menu_rows_t *stack = lists ? MENU_LIST_GET(lists, 0) : NULL;
   size_t selection = menu_st->selection_ptr;

   return rows && selection < rows->size && stack && stack->size
         && rows->list[selection].type != FILE_TYPE_DIRECTORY
         && string_is_equal(rows->list[selection].path, materialui_browser_name(mui))
         && materialui_browser_directory_matches(mui, stack->list[stack->size - 1].path);
}

static bool materialui_in_preview_pane(const materialui_handle_t *mui,
      unsigned x, unsigned y)
{
   int right = (int)VIDEO_SCALE_W(mui->last_dims) - VIDEO_SCALE_W(mui->nav_bar_layout_dims);
   int bottom = (int)VIDEO_SCALE_H(mui->last_dims) - VIDEO_SCALE_H(mui->nav_bar_layout_dims);
   return mui->browser_pane_width && (int)x < right
      && (int)x >= right - (int)mui->browser_pane_width
      && y >= disp_get_ptr()->header_height && (int)y < bottom;
}

/* Pointer down event - used to:
 * > Cache the initial pointer x/y position
 * > Initialise touch feedback animations
 * > Activate scrollbar 'dragging' */
static int materialui_pointer_down(void *userdata,
      unsigned x, unsigned y,
      unsigned ptr, menu_file_list_cbs_t *cbs,
      struct menu_row_view *entry, unsigned action)
{
   materialui_handle_t *mui    = (materialui_handle_t*)userdata;
   struct menu_state *menu_st  = menu_state_get_ptr();

   if (!mui)
      return -1;

   if (mui->popup.rows)
   {
      mui->popup.pressed_row = materialui_popup_hit(&mui->popup, x, y) + 1;
      mui->popup.press_y = y;
      mui->popup.press_first = mui->popup.first;
      return 0;
   }
   mui->viewer_reveal_pressed = false;
   mui->viewer_toolbar_pressed = false;
   mui->pointer_press_active = false;
   /* The previous release may have happened outside the window. */
   materialui_end_scrollbar_drag(mui);

   /* A press on a hidden list must stay inert even if the launch
    * hold expires before the finger lifts. */
   mui->ignore_launch_press = materialui_hidden_list_at(mui, x, y);
   if (mui->ignore_launch_press)
      return 0;

   /* Header feedback uses the press origin in both views. */
   mui->pointer_start_pos = VIDEO_POS_PACK(x, y);
   mui->pointer_press_row = 0;
   mui->pointer_press_nav_tab = materialui_nav_tab_at(mui, x, y);
   mui->pointer_press_header = materialui_header_action_at(mui, x, y);
   mui->pointer_press_active = true;

   if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
   {
      mui->pointer_press_in_preview = false;
      mui->pointer_press_cancelled = false;
      /* Remember visibility at touch-down. The inactivity timer can
       * reveal the bars before this gesture reaches pointer-up. */
      mui->viewer_reveal_pressed = mui->media.statusbars_auto_hidden
            && menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
      mui->viewer_back_pressed = !mui->media.controls.statusbars_hidden
            && x < mui->icon_size && y >= mui->sys_bar_height
            && y < mui->sys_bar_height + mui->icon_size;
      if (mui->viewer_back_pressed)
         return 0;
      if (mui->media.controls.target.user)
      {
         gfx_media_controls_t *controls = &mui->media.controls;
         menu_media_controls_press(&mui->media, (int)x, (int)y,
               menu_driver_get_current_time());
         /* Only a timeline scrub should commit on drag release.
          * Capture toolbar buttons and padding before hover changes. */
         mui->viewer_toolbar_pressed = controls->held
               && !controls->dragging && controls->hover >= 0;
      }
      return 0;
   }

   /* Any active scroll animation would otherwise fight
    * direct list dragging */
   materialui_kill_scroll_animation(mui, menu_st);

   /* Record the list drag origin */
   mui->pointer_press_in_preview = materialui_in_preview_pane(mui, x, y);
   mui->pointer_preview_selection = menu_st->selection_ptr;
   mui->pointer_press_cancelled = mui->pointer_press_in_preview
         && (!mui->browser_preview || !materialui_preview_matches_selection(mui, menu_st));
   mui->pointer_start_scroll_y = mui->scroll_y;

   /* Wait for a row hit before showing feedback. The hover index
    * can still refer to the previous row when pressing empty space. */
   materialui_clear_touch_feedback(mui);
   mui->flags |=  MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION;

   /* Enable scrollbar dragging, if required */

   mui->pointer_outside_list = materialui_outside_list(mui, x, y);
   if (mui->pointer_outside_list)
      return 0;

   /* > Check if scrollbar is enabled
    *   (note: dragging is disabled when showing
    *   fullscreen thumbnails) */
   if (       (mui->flags & MUI_FLAG_SCROLLBAR_ACTIVE)
         && (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)))
   {
      int drag_margin_horz;
      int drag_margin_vert;

      if (menu_st->input_state.pointer.type == MENU_POINTER_MOUSE)
      {
         /* Leave nearby row controls clickable with a precision pointer. */
         drag_margin_horz = MAX(1, (int)mui->scrollbar.width / 2);
         drag_margin_vert = drag_margin_horz;
      }
      else
      {
         /* Determine horizontal width of scrollbar
          * 'grab box' */
         drag_margin_horz = 2 * (int)mui->margin;
         /* > If this is a landscape layout with navigation
          *   bar on the right, and landscape optimisations
          *   are disabled (or inhibited due to insufficient
          *   screen width), need to increase 'grab box' size
          *   (otherwise the active region is too close to the
          *   navigation bar) */
         if (     (!(mui->flags & MUI_FLAG_IS_PORTRAIT))
               &&   (mui->flags & MUI_FLAG_LAST_AUTO_ROTATE_NAVBAR))
         {
            if (mui->landscape_optimization.border_width <= mui->margin)
               drag_margin_horz += (int)mui->margin;
            else if (mui->landscape_optimization.border_width <= 2 * mui->margin)
               drag_margin_horz += (int)((2 * mui->margin) - mui->landscape_optimization.entry_margin);
         }

         /* Leave the trailing Settings control outside the thumb's hit box. */
         if (mui->settings_page)
            drag_margin_horz = MAX(0, (int)mui->margin - (int)mui->scrollbar.width);

         /* Determine vertical height of scrollbar
          * 'grab box' */
         drag_margin_vert = 2 * (int)mui->margin;
         /* > If scrollbar is very short, increase 'grab
          *   box' size */
         if (mui->scrollbar.height < mui->margin)
            drag_margin_vert += (int)(mui->margin - mui->scrollbar.height);
      }

      /* Check whether pointer X position is within
       * scrollbar 'grab box' */
      if (   ((int)x < mui->scrollbar.x - drag_margin_horz)
          || ((int)x > mui->scrollbar.x + (int)mui->scrollbar.width))
         return 0;

      /* Check whether pointer Y position is within
       * scrollbar 'grab box' */
      if (   ((int)y < mui->scrollbar.y - drag_margin_vert)
          || ((int)y > mui->scrollbar.y + (int)mui->scrollbar.height + drag_margin_vert))
         return 0;

      /* User has 'selected' scrollbar */

      /* Only the thumb scales. Keep presses in the expanded touch
       * target at a fixed pixel distance from the nearest edge. */
      {
         int offset = (int)y - mui->scrollbar.y;
         int grip = MAX(0, MIN(offset, (int)mui->scrollbar.height));
         mui->scrollbar.grab_fraction = (float)grip / mui->scrollbar.height;
         mui->scrollbar.grab_margin = offset - grip;
      }
      mui->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;

      /* Increase thumbnail stream delay
       * (prevents overloading the system with
       * hundreds of image requests...) */
      gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
   }

   return 0;
}

static int materialui_pointer_up_swipe_horz_plain_list(
      materialui_handle_t *mui, struct menu_row_view *entry,
      unsigned height, unsigned header_height,
      size_t selection, bool scroll_up)
{
   /* Choose the shortcut at press time so slight vertical drift
    * across the midpoint cannot turn a letter jump into a page. */
   if (VIDEO_POS_Y(mui->pointer_start_pos) < (int)(height >> 1))
      return materialui_menu_entry_action(
            mui, entry, selection,
            scroll_up ? MENU_ACTION_SCROLL_UP : MENU_ACTION_SCROLL_DOWN);

   /* A swipe in the bottom half of the screen scrolls
    * by 10% of the list size or one 'page', whichever
    * is largest */
   {
      float content_height_fraction = mui->content_height * 0.1f;
      float display_height          = (int)height - (int)header_height -
            (int)VIDEO_SCALE_H(mui->nav_bar_layout_dims) - (int)mui->status_bar.height;
      float scroll_offset           = (display_height > content_height_fraction) ?
            display_height : content_height_fraction;

      float target = mui->scroll_y + (scroll_up ? -scroll_offset : scroll_offset);
      float limit  = materialui_get_scroll_y_max(mui, height, header_height);

      materialui_animate_scroll(mui, materialui_clamp_scroll(target, limit),
            MUI_ANIM_DURATION_SCROLL, MUI_SCROLL_PAGE);
   }

   return 0;
}

static int materialui_pointer_up_swipe_horz_default(
      materialui_handle_t *mui, struct menu_row_view *entry,
      unsigned ptr, size_t selection, size_t entries_end,
      enum menu_action action)
{
   if ((ptr < entries_end) && (ptr == selection))
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      int ret                    = materialui_menu_entry_action(
            mui, entry, selection, action);

      /* If we are changing a settings value, want to scroll
       * back to the 'pointer down' position. In all other cases
       * we do not. An entry is of the 'settings' type if:
       * - Selection pointer remains the same after MENU_ACTION event
       * - Entry value type is:
       *   > MUI_ENTRY_VALUE_TEXT
       *   > MUI_ENTRY_VALUE_SWITCH_ON
       *   > MUI_ENTRY_VALUE_SWITCH_OFF
       * Note: cannot use input (argument) entry, since this
       * will always have a blank value component */
      if (selection == menu_st->selection_ptr)
      {
         struct menu_row_view last_entry;
         char last_value[NAME_MAX_LENGTH];
         const char *entry_value                           = NULL;
         unsigned entry_type                               = 0;
         enum msg_file_type entry_file_type                = FILE_TYPE_NONE;
         enum materialui_entry_value_type entry_value_type = MUI_ENTRY_VALUE_NONE;

         /* Get entry */
         MENU_ENTRY_INITIALIZE(last_entry);
         last_entry.value_buffer = last_value;
         last_entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;

         menu_entry_get(&last_entry, 0, selection, NULL, true);

         /* Parse entry */
         entry_value = last_entry.value;
         entry_type                     = last_entry.type;
         entry_file_type                = msg_hash_to_file_type(entry_value);
         entry_value_type               = materialui_get_entry_value_type(
               mui, entry_value, last_entry.flags & MENU_ENTRY_FLAG_CHECKED,
               entry_type, entry_file_type, entry->setting_type);

         /* If entry has a 'settings' type, reset scroll position */
         if (   (entry_value_type == MUI_ENTRY_VALUE_TEXT)
             || (entry_value_type == MUI_ENTRY_VALUE_SWITCH_ON)
             || (entry_value_type == MUI_ENTRY_VALUE_SWITCH_OFF))
            materialui_animate_scroll(
                  mui,
                  mui->pointer_start_scroll_y,
                  MUI_ANIM_DURATION_SCROLL_RESET, MUI_SCROLL_SELECTION);
      }

      return ret;
   }

   return 0;
}

static int materialui_pointer_up_nav_bar(
      materialui_handle_t *mui,
      unsigned tab_index, size_t selection, struct menu_row_view *entry)
{
   size_t num_tabs = mui->nav_bar.num_menu_tabs + MUI_NAV_BAR_NUM_ACTION_TABS;

   /* Check if this is an action tab */
   if ((tab_index == 0) || (tab_index >= num_tabs - 1))
   {
      materialui_nav_bar_action_tab_t *target_tab = NULL;

      if (mui->nav_bar.location == MUI_NAV_BAR_LOCATION_RIGHT)
         target_tab = (tab_index == 0) ?
               &mui->nav_bar.resume_tab : &mui->nav_bar.back_tab;
      else
         target_tab = (tab_index == 0) ?
               &mui->nav_bar.back_tab : &mui->nav_bar.resume_tab;

      switch (target_tab->type)
      {
         case MUI_NAV_BAR_ACTION_TAB_BACK:
            if (target_tab->enabled)
               return materialui_menu_entry_action(mui, entry, selection, MENU_ACTION_CANCEL);
            break;
         case MUI_NAV_BAR_ACTION_TAB_RESUME:
            if (target_tab->enabled)
               return command_event(CMD_EVENT_MENU_TOGGLE, NULL) ? 0 : -1;
            break;
         default:
            break;
      }
   }
   /* Tab is a menu tab */
   else
      return materialui_switch_tabs(
            mui, &mui->nav_bar.menu_tabs[tab_index - 1], MENU_ACTION_NOOP);

   return 0;
}

/* Check the row at the scroll position associated with the gesture. */
static bool materialui_pointer_on_row(float scroll_y,
      const menu_rows_t *list, unsigned ptr, unsigned x, unsigned y,
      unsigned header_height)
{
   const materialui_node_t *node;
   int left, top;
   if (!list || ptr >= list->size || !list->list[ptr].userdata
         || materialui_empty_message_icon(list) != MUI_TEXTURE_LAST)
      return false;

   node = (const materialui_node_t*)list->list[ptr].userdata;
   left = (int)node->layout.x;
   top  = (int)((float)header_height - scroll_y + node->layout.y);
   return (int)x >= left && (int)x < left + node->layout.entry_width
       && (int)y >= top  && (int)y < top + node->layout.entry_height;
}

/* The hover index at release may belong to a different row. Use the
 * scroll offset from each end of the gesture to check the same entry. */
static bool materialui_press_on_row(const materialui_handle_t *mui,
      const menu_rows_t *rows, unsigned ptr, unsigned x, unsigned y,
      unsigned header_height, bool had_press)
{
   if (!materialui_pointer_on_row(mui->scroll_y, rows, ptr, x, y, header_height))
      return false;
   if (!had_press)
      return true;
   if (mui->pointer_press_row
         && mui->pointer_press_row != (uintptr_t)rows->list[ptr].userdata)
      return false;
   return materialui_pointer_on_row(mui->pointer_start_scroll_y, rows, ptr,
         VIDEO_POS_X(mui->pointer_start_pos), VIDEO_POS_Y(mui->pointer_start_pos),
         header_height);
}

static int materialui_pointer_setting_action(materialui_handle_t *mui,
      struct menu_row_view *entry, size_t selection,
      const menu_file_list_cbs_t *item, enum menu_action action)
{
   bool toggle = item && item->setting && item->setting->type == ST_BOOL;
   bool reinit = toggle && item->setting->cmd_trigger_idx == CMD_EVENT_REINIT;
   int ret;

   mui->reset_setting = MSG_UNKNOWN;
   if (toggle)
   {
      mui->reset_setting = (enum msg_hash_enums)item->enum_idx;
      mui->reset_scroll_y = mui->scroll_y;
   }
   materialui_update_selected_entry(mui);
   ret = materialui_menu_entry_action(mui, entry, selection, action);
   if (toggle && !reinit && !MENU_ENTRIES_NEEDS_REFRESH(menu_state_get_ptr()))
      mui->reset_setting = MSG_UNKNOWN;
   return ret;
}

static int materialui_pointer_up(void *userdata,
      unsigned x, unsigned y, unsigned ptr,
      enum menu_input_pointer_gesture gesture,
      menu_file_list_cbs_t *cbs,
      struct menu_row_view *entry, unsigned action)
{
   unsigned width;
   unsigned height;
   gfx_display_t *p_disp      = disp_get_ptr();
   unsigned header_height     = p_disp->header_height;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_input_t *menu_input   = &menu_st->input_state;
   size_t selection           = menu_st->selection_ptr;
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *rows          = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   size_t entries_end         = rows ? rows->size : 0;
   materialui_handle_t *mui   = (materialui_handle_t*)userdata;
   float scroll_y_max;
   float scroll_y_target;
   int nav_tab = -1;
   enum materialui_header_action header = MUI_HEADER_NONE;
   bool had_press;
   bool press = gesture == MENU_INPUT_GESTURE_TAP
         || gesture == MENU_INPUT_GESTURE_SHORT_PRESS
         || gesture == MENU_INPUT_GESTURE_LONG_PRESS;

   (void)cbs;
   (void)action;

   if (!mui)
      return -1;

   if (mui->popup.rows)
   {
      int hit = materialui_popup_hit(&mui->popup, x, y);
      size_t origin = mui->popup.pressed_row;
      mui->popup.pressed_row = 0;
      if (press && hit < 0 && !origin)
         return generic_menu_entry_action(mui, entry, selection, MENU_ACTION_CANCEL);
      if (press && hit >= 0 && (size_t)hit + 1 == origin && (size_t)hit < entries_end)
      {
         struct menu_row_view choice;
         char action_label[MENU_LABEL_MAX_LENGTH];
         char action_path[NAME_MAX_LENGTH];
         MENU_ENTRY_INITIALIZE(choice);
         choice.path_buffer = action_path;
         choice.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
         menu_entry_get(&choice, 0, hit, rows, false);
         menu_entry_keep_label(&choice, action_label);
         menu_st->selection_ptr = hit;
         return generic_menu_entry_action(mui, &choice, hit, MENU_ACTION_OK);
      }
      return 0;
   }

   if (press)
   {
      nav_tab = materialui_nav_tab_at(mui, x, y);
      header  = materialui_header_action_at(mui, x, y);
   }

   /* A tap or hold must stay in the region where it started.
    * Crossing a fixed control boundary must not activate a row. */
   had_press = mui->pointer_press_active;
   if (had_press)
   {
      mui->pointer_press_active = false;
      if (mui->pointer_press_cancelled
            || (!(mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
               && press
               && (mui->pointer_outside_list != materialui_outside_list(mui, x, y)
                  || mui->pointer_press_nav_tab != nav_tab
                  || mui->pointer_press_header != header
                  || mui->pointer_press_in_preview != materialui_in_preview_pane(mui, x, y))))
      {
         materialui_end_scrollbar_drag(mui);
         menu_input->pointer.y_accel = 0.0f;
         return 0;
      }
      /* A drag can return to the same button. Cancel it before
       * hit testing, then report pointer-up so the next tap works. */
      if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
            && mui->viewer_toolbar_pressed
            && gesture != MENU_INPUT_GESTURE_TAP
            && gesture != MENU_INPUT_GESTURE_SHORT_PRESS
            && gesture != MENU_INPUT_GESTURE_LONG_PRESS)
      {
         gfx_media_controls_cancel_pointer(&mui->media.controls);
         gfx_media_controls_pointer(&mui->media.controls, x, y,
               false, true, menu_driver_get_current_time());
         menu_input->pointer.y_accel = 0.0f;
         return 0;
      }
      if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
            && mui->viewer_back_pressed)
      {
         menu_input->pointer.y_accel = 0.0f;
         if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
            materialui_parse_menu_entry_action(mui, MENU_ACTION_CANCEL);
         return 0;
      }
   }

   if (mui->ignore_launch_press)
   {
      mui->ignore_launch_press = false;
      menu_input->pointer.y_accel = 0.0f;
      return 0;
   }

   /* Read cached size from mui rather than locking video_st via
    * video_driver_get_output_dims: mui->last_{width,height} is updated
    * every frame in materialui_render. */

   if ((mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
         && menu_media_controls_release(&mui->media, x, y,
            menu_driver_get_current_time()))
   {
      menu_input->pointer.y_accel = 0.0f;
      return 0;
   }

   /* Consume the release and prevent drift in the drag direction. */
   if (materialui_end_scrollbar_drag(mui))
   {
      menu_input->pointer.y_accel = 0.0f;
      return 0;
   }

   /* Browse playlist artwork with the same actions as controller Up/Down.
    * Keep list inertia out of both paging and dismissal. */
   if (mui->flags & MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)
   {
      menu_input->pointer.y_accel = 0.0f;
      if (had_press && press && mui->viewer_reveal_pressed)
      {
         mui->media.statusbars_activity = menu_driver_get_current_time();
         return 0;
      }
      if (had_press && (mui->flags & MUI_FLAG_IS_PLAYLIST)
            && !*mui->browser_path && selection < entries_end
            && (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT
               || gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT)
            && !materialui_outside_list(mui, VIDEO_POS_X(mui->pointer_start_pos),
                  VIDEO_POS_Y(mui->pointer_start_pos)))
         return materialui_menu_entry_action(mui, entry, selection,
               gesture == MENU_INPUT_GESTURE_SWIPE_LEFT
               ? MENU_ACTION_DOWN : MENU_ACTION_UP);

      materialui_hide_fullscreen_thumbnails(mui, true);
      return 0;
   }

   /* Do not transfer a drag on fixed controls to list inertia. */
   if (mui->pointer_outside_list)
      menu_input->pointer.y_accel = 0.0f;

   width  = VIDEO_SCALE_W(mui->last_dims);
   height = VIDEO_SCALE_H(mui->last_dims);

   /* Row gestures can change selection before action dispatch.
    * Keep the header and navigation bar available during launch. */
   if (materialui_hidden_list_at(mui, x, y))
   {
      menu_input->pointer.y_accel = 0.0f;
      return 0;
   }

   scroll_y_max    = materialui_get_scroll_y_max(mui, height, header_height);
   scroll_y_target = materialui_clamp_scroll(mui->scroll_y, scroll_y_max);

   if (mui->scroll_y != scroll_y_target)
   {
      gfx_animation_t *p_anim     = anim_get_ptr();
      /* y_accel is measured per frame; the overscroll spring
       * integrates px/s, so convert with the measured frame
       * time (fall back to 16.667 ms when no delta is known
       * yet, i.e. on the very first frame) */
      float frame_ms              = (p_anim->delta_time > 0.01f)
            ? p_anim->delta_time : 16.667f;
      mui->overscroll_velocity    = -mui->pointer.y_accel
            * (1000.0f / frame_ms);
      mui->overscroll_target      = scroll_y_target;
      menu_input->pointer.y_accel = 0.0f;
      mui->flags                 |= MUI_FLAG_OVERSCROLL_ACTIVE;
      return 0;
   }

   /* A swipe starting on fixed controls must not change tabs,
    * adjust the selected setting or jump through the list. */
   if (mui->pointer_outside_list &&
       (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT ||
        gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT))
      return 0;

   switch (gesture)
   {
      case MENU_INPUT_GESTURE_TAP:
      case MENU_INPUT_GESTURE_SHORT_PRESS:
         {
            /* Tap/press navigation bar: perform tab-specific action */
            if (x >= width || y >= height)
               return 0;
            if (nav_tab >= 0)
               return materialui_pointer_up_nav_bar(mui, (unsigned)nav_tab, selection, entry);
            if (y < header_height)
            {
               if (header == MUI_HEADER_SEARCH)
                  return menu_input_dialog_start_search() ? 0 : -1;
               if (header == MUI_HEADER_BACK)
                  return materialui_menu_entry_action(mui, entry, selection, MENU_ACTION_CANCEL);
               if (header == MUI_HEADER_SWITCH_VIEW)
               {
                  settings_t *settings = config_get_ptr();
                  if (settings)
                     materialui_switch_list_view(mui, menu_st, settings);
               }
               return 0;
            }
            else if (!menu_media_controls_settings_active(&mui->media)
                  && mui->browser_pane_width && x >= width
                  - VIDEO_SCALE_W(mui->nav_bar_layout_dims) - mui->browser_pane_width)
            {
               if (gesture == MENU_INPUT_GESTURE_TAP && mui->browser_preview)
               {
                  if (!materialui_preview_matches_selection(mui, menu_st))
                     return 0;
                  /* A tap is an explicit open, even while the preview
                   * is waiting for its stream delay or first frame. */
                  materialui_browser_update(mui, menu_st, true);
                  if (mui->browser_preview &&
                      mui->browser_thumbnail->status != GFX_THUMBNAIL_STATUS_MISSING)
                     materialui_show_fullscreen_thumbnails(mui, menu_st, selection);
               }
               return 0;
            }
            /* Tap/press menu item: Activate and/or select item */
            else if ((y   < height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height) &&
                     (ptr < entries_end) &&
                     (x   > mui->landscape_optimization.border_width) &&
                     (x   < width - mui->landscape_optimization.border_width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)))
            {
               /* Special case: If we are currently viewing
                * a 'desktop'-layout playlist, pressing the
                * sidebar toggles fullscreen thumbnails */
               if ((mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP) &&
                   (x < mui->landscape_optimization.border_width + mui->thumbnail_width_max + (mui->margin * 2)))
               {
                  materialui_show_fullscreen_thumbnails(mui, menu_st, selection);
                  break;
               }

               if (!materialui_press_on_row(mui, rows, ptr, x, y, header_height, had_press))
                  break;

               /* Only the Categories half switches away from All Cores. */
               if (rows->list[ptr].type == FILE_TYPE_CORE_VIEW
                     && x >= (width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)) / 2)
                  return 0;

               /* Pointer input is valid - perform action */
               if (gesture == MENU_INPUT_GESTURE_TAP)
               {
                  const menu_file_list_cbs_t *item = (const menu_file_list_cbs_t*)
                        rows->list[ptr].actiondata;
                  /* If current 'pointer' item is not active,
                   * activate it immediately */
                  if (ptr != selection)
                     menu_st->selection_ptr = ptr;

                  /* Perform a MENU_ACTION_SELECT on currently
                   * active item
                   * > Note that we still use 'selection'
                   *   (i.e. old selection value) here. This
                   *   ensures that materialui_menu_entry_action()
                   *   registers any change due to the above automatic
                   *   'pointer item' activation, and thus operates
                   *   on the correct target entry */
                  return materialui_pointer_setting_action(mui, entry, selection, item, MENU_ACTION_SELECT);
               }

               /* A 'short' press is used only to activate (highlight)
                * an item - it does not invoke a MENU_ACTION_SELECT
                * action (this is intended for use in activating a
                * settings-type entry, prior to swiping)
                * Note: If everything is working correctly, the
                * ptr item should already by selected at this stage
                * - but menu_navigation_set_selection() just sets a
                * variable, so there's no real point in performing
                * a (selection != ptr) check here */
               menu_st->selection_ptr      = ptr;
               menu_input->pointer.y_accel = 0.0f;
            }
         }
         break;
      case MENU_INPUT_GESTURE_LONG_PRESS:
         if (   ptr == selection
             && y >= header_height
             && y < height - VIDEO_SCALE_H(mui->nav_bar_layout_dims) - mui->status_bar.height
             && x > mui->landscape_optimization.border_width
             && x < width - VIDEO_SCALE_W(mui->nav_bar_layout_dims)
                  - mui->browser_pane_width - mui->landscape_optimization.border_width
             && materialui_press_on_row(mui, rows, ptr, x, y, header_height, had_press))
         {
            if (mui->settings_page)
               return materialui_pointer_setting_action(mui, entry, selection,
                     (const menu_file_list_cbs_t*)rows->list[ptr].actiondata, MENU_ACTION_START);
            materialui_navigation_set(mui, false);

            /* If this is the core updater list, show info
             * message box for current entry.
             * In all other cases, perform 'reset to default'
             * action */
            if (mui->flags & MUI_FLAG_IS_CORE_UPDATER_LIST)
               return materialui_menu_entry_action(mui, entry, selection, MENU_ACTION_INFO);
            return materialui_menu_entry_action(mui, entry, selection, MENU_ACTION_START);
         }
         break;
      case MENU_INPUT_GESTURE_SWIPE_LEFT:
      case MENU_INPUT_GESTURE_SWIPE_RIGHT:
         {
            bool left = gesture == MENU_INPUT_GESTURE_SWIPE_LEFT;

            /* Search results use left/right to edit values even at
             * tab depth. Require a swipe within the selected row. */
            if (mui->settings_results)
            {
               if (!had_press || ptr != selection ||
                   materialui_outside_list(mui, x, y) ||
                   !materialui_press_on_row(mui, rows, ptr, x, y,
                        header_height, had_press))
                  return 0;

               return materialui_pointer_up_swipe_horz_default(
                     mui, entry, ptr, selection, entries_end,
                     left ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
            }

            /* Tab and list navigation do not target individual rows. */
            if (mui->nav_bar.location != MUI_NAV_BAR_LOCATION_HIDDEN &&
                materialui_list_get_size(mui, MENU_LIST_PLAIN) == 1)
               return materialui_menu_entry_action(mui, entry, selection,
                     left ? MENU_ACTION_RIGHT : MENU_ACTION_LEFT);
            if (mui->flags & (MUI_FLAG_IS_PLAYLIST | MUI_FLAG_IS_FILE_LIST |
                  MUI_FLAG_IS_DROPDOWN_LIST))
               return materialui_pointer_up_swipe_horz_plain_list(
                     mui, entry, height, header_height, selection, left);

            /* The hover index may have changed during the swipe or
             * stayed on a previous row when pressing empty space. */
            if (ptr != selection ||
                !materialui_pointer_on_row(mui->pointer_start_scroll_y, rows, ptr,
                     VIDEO_POS_X(mui->pointer_start_pos),
                     VIDEO_POS_Y(mui->pointer_start_pos), header_height))
               return 0;

            if (mui->flags & MUI_FLAG_IS_CORE_UPDATER_LIST)
               return materialui_menu_entry_action(mui, entry, selection, MENU_ACTION_START);

            return materialui_pointer_up_swipe_horz_default(
                  mui, entry, ptr, selection, entries_end,
                  left ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT);
         }
      default:
         /* Ignore input */
         break;
   }

   return 0;
}

static void materialui_update_press_on_insert(materialui_handle_t *mui,
      const menu_rows_t *list, size_t index)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *lists = menu_st->entries.list;
   size_t idx;

   if (!lists || list != MENU_LIST_GET_SELECTION(lists, 0))
      return;

   /* An in-place refresh can reuse both the node and its index. */
   if (mui->touch_feedback_selection == index)
      materialui_clear_touch_feedback(mui);

   if (!mui->pointer_press_active || mui->pointer_press_cancelled
         || (mui->flags & (MUI_FLAG_SCROLLBAR_DRAGGED
                         | MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)))
      return;

   if (mui->pointer_outside_list && !mui->pointer_press_in_preview)
      return;

   /* A new entry inserted before the end can shift existing rows. */
   if (!list->list[index].userdata && index + 1 != list->size)
   {
      materialui_cancel_pointer_press(mui);
      return;
   }

   if (mui->pointer_press_in_preview)
   {
      /* Selection may move away and back before the next redraw.
       * Release also checks the displayed directory and filename. */
      if (index == mui->pointer_preview_selection)
         materialui_cancel_pointer_press(mui);
      return;
   }

   /* Remember the original row once, before sorting or layout changes.
    * A press on empty space must not activate a newly appended row. */
   if (!mui->pointer_press_row)
      for (idx = mui->first_onscreen_entry;
            idx <= mui->last_onscreen_entry && idx < list->size; idx++)
         if (materialui_pointer_on_row(mui->pointer_start_scroll_y,
                  list, idx, VIDEO_POS_X(mui->pointer_start_pos),
                  VIDEO_POS_Y(mui->pointer_start_pos), disp_get_ptr()->header_height))
         {
            mui->pointer_press_row = (uintptr_t)list->list[idx].userdata;
            break;
         }

   if (!mui->pointer_press_row
         || mui->pointer_press_row == (uintptr_t)list->list[index].userdata)
      materialui_cancel_pointer_press(mui);
}

/* The menu system can insert menu entries on the fly.
 * It is used in the shaders UI, the wifi UI,
 * the netplay lobby, etc.
 *
 * This function allocates the materialui_node_t
 * for the new entry. */
static void materialui_list_insert(void *userdata,
      menu_rows_t *list,
      const char *path, const char *fullpath,
      const char *label, size_t list_size, unsigned type)
{
   int i                    = (int)list_size;
   materialui_node_t *node  = NULL;
   settings_t *settings     = config_get_ptr();
   materialui_handle_t *mui = (materialui_handle_t*)userdata;
   bool menu_materialui_icons_enable = settings->bools.menu_materialui_icons_enable;

   if (!mui || !list)
      return;

   if (mui->pointer_press_active || mui->touch_feedback_selection == list_size)
      materialui_update_press_on_insert(mui, list, list_size);

   mui->flags              |= MUI_FLAG_NEED_COMPUTE;
   /* The list itself changed; scroll must be re-derived. */
   mui->preserve_scroll_on_compute = false;
   node                     = (materialui_node_t*)list->list[i].userdata;

   if (!node)
   {
      if (!materialui_nodes.block_size)
         mempool_init(&materialui_nodes, sizeof(*node), 64);
      node = (materialui_node_t*)mempool_alloc(&materialui_nodes);
      if (!node)
         return;
      materialui_release_pools = false;
      list->userdata_free = materialui_free_node;
      node->thumbnails = NULL;
   }
   else if (node->thumbnails)
   {
      gfx_thumbnail_reset(&node->thumbnails->primary);
      gfx_thumbnail_reset(&node->thumbnails->secondary);
   }

   memset(&node->layout, 0, sizeof(node->layout));
   if (menu_core_art_row(type))
      mui->core_art.pending = true;
   node->layout.icon_type       = MUI_ICON_TYPE_NONE;
   node->layout.switch_progress = -1.0f;

   /* Never show icons in certain lists */
   if (string_is_equal(fullpath, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_HOTKEY_BINDS)))
      menu_materialui_icons_enable = false;

   if (menu_materialui_icons_enable && menu_directory_settings_active())
   {
      node->layout.icon_texture_index = MUI_TEXTURE_FOLDER;
      node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
   }
#ifdef HAVE_AUDIOMIXER
   else if (menu_materialui_icons_enable &&
         type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN &&
         type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_END)
   {
      /* Each action occupies a contiguous range, one type per slot. */
      node->layout.icon_type = MUI_ICON_TYPE_INTERNAL;
      if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_END)
         node->layout.icon_texture_index = MUI_TEXTURE_MIXER;
      else if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_STOP_END)
         node->layout.icon_texture_index = MUI_TEXTURE_STOP;
      else if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_REMOVE_END)
         node->layout.icon_texture_index = MUI_TEXTURE_REMOVE;
      else if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_END)
         node->layout.icon_texture_index = MUI_TEXTURE_RESUME;
      else if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_LOOPED_END)
         node->layout.icon_texture_index = MUI_TEXTURE_RESTART;
      else if (type <= MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_PLAY_SEQUENTIAL_END)
         node->layout.icon_texture_index = MUI_TEXTURE_PLAY_NEXT;
      else
         node->layout.icon_texture_index = MUI_TEXTURE_SPEAKER;
   }
#endif
   else if (menu_materialui_icons_enable)
   {
      switch (type)
      {
         case MENU_SET_CDROM_INFO:
         case MENU_SET_CDROM_LIST:
#ifdef HAVE_LAKKA
         case MENU_SET_EJECT_DISC:
#endif
         case MENU_SET_LOAD_CDROM_LIST:
            node->layout.icon_texture_index = MUI_TEXTURE_DISK;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_DOWNLOAD_CORE:
         case FILE_TYPE_CORE:
         case MENU_SETTING_ACTION_CORE_MANAGER_OPTIONS:
         case MENU_SETTING_ACTION_CORE_LOCK:
         case MENU_SETTING_ACTION_CORE_SET_STANDALONE_EXEMPT:
         case MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK:
         case MENU_SETTING_ACTION_CORE_TRUST:
         case MENU_CONTENTLESS_CORES_TAB:
            node->layout.icon_texture_index = MUI_TEXTURE_CORES;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_OPTIONS:
            node->layout.icon_texture_index = MUI_TEXTURE_CORE_OPTIONS;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
#ifdef HAVE_RQR
         case MENU_SETTING_QR_SHARE:
         case MENU_SETTING_QR_PASTE:
         case MENU_SETTING_QR_SCAN:
         case MENU_SETTING_QR_UNDO:
            node->layout.icon_texture_index = MUI_TEXTURE_QR_FIRST + type - MENU_SETTING_QR_SHARE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
#endif
         case MENU_SETTING_ACTION_CORE_OPTION_OVERRIDE_LIST:
         case MENU_SETTING_ACTION_REMAP_FILE_MANAGER_LIST:
            node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_DOWNLOAD_PL_THUMBNAIL_CONTENT:
            node->layout.icon_texture_index = MUI_TEXTURE_IMAGE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_PARENT_DIRECTORY:
            node->layout.icon_texture_index = MUI_TEXTURE_PARENT_DIRECTORY;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_USE_DIRECTORY:
         case FILE_TYPE_VULKAN_DRIVER_SYSTEM:
            node->layout.icon_texture_index = MUI_TEXTURE_CHECKMARK;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_PLAYLIST_COLLECTION:
            /* Set defaults */
            node->layout.icon_texture_index = MUI_TEXTURE_PLAYLIST;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            if (mui->textures.playlist.size && path && *path)
               materialui_set_playlist_icon_by_name(mui, node,
                     path_basename_nocompression(path));
            break;
         case FILE_TYPE_RDB:
            node->layout.icon_texture_index = MUI_TEXTURE_DATABASE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_EXPLORE_TAB:
            if (!string_is_equal(label, MENU_ENUM_LABEL_GOTO_EXPLORE_STR))
               node->layout.icon_texture_index = MUI_TEXTURE_FOLDER;
            else
               node->layout.icon_texture_index = MUI_TEXTURE_DATABASE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_RDB_ENTRY:
            if (string_is_equal(fullpath, MENU_ENUM_LABEL_INFORMATION_STR))
               node->layout.icon_texture_index = MUI_TEXTURE_DATABASE;
            else
               node->layout.icon_texture_index = MUI_TEXTURE_FILE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_SHADER:
         case FILE_TYPE_SHADER_PRESET:
            node->layout.icon_texture_index = MUI_TEXTURE_SHADERS;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_IN_CARCHIVE:
         case FILE_TYPE_DOWNLOAD_CORE_CONTENT:
         case FILE_TYPE_DOWNLOAD_CORE_SYSTEM_FILES:
            node->layout.icon_texture_index = MUI_TEXTURE_FILE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_PLAIN:
            if (string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_ITEM_STR))
            {
               if (string_is_equal(path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_SAVE_VIEW)))
                  node->layout.icon_texture_index = MUI_TEXTURE_SAVE_STATE;
               else if (string_is_equal(path, msg_hash_to_str(MENU_ENUM_LABEL_EXPLORE_DELETE_VIEW)))
                  node->layout.icon_texture_index = MUI_TEXTURE_CLOSE;
            }
            else
            {
               enum image_type_enum media = image_texture_get_type(path);
               node->layout.icon_texture_index = (image_type_is_movie(media))
                  ? MUI_TEXTURE_VIDEO : MUI_TEXTURE_FILE;
            }
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_MUSIC:
            node->layout.icon_texture_index = MUI_TEXTURE_MUSIC;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_MOVIE:
            node->layout.icon_texture_index = MUI_TEXTURE_VIDEO;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case FILE_TYPE_DIRECTORY:
         case FILE_TYPE_DOWNLOAD_URL:
            node->layout.icon_texture_index = MUI_TEXTURE_FOLDER;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_ROOM_LAN:
         case MENU_ROOM_RELAY:
         case MENU_ROOM:
            node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_DELETE:
         case MENU_SETTING_ACTION_CORE_DELETE_BACKUP:
         case MENU_SETTING_ACTION_VIDEO_FILTER_REMOVE:
         case MENU_SETTING_ACTION_AUDIO_DSP_PLUGIN_REMOVE:
         case MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_REMOVE:
         case MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_REMOVE:
         case MENU_SETTING_ACTION_REMAP_FILE_REMOVE_CORE:
         case MENU_SETTING_ACTION_REMAP_FILE_REMOVE_CONTENT_DIR:
         case MENU_SETTING_ACTION_REMAP_FILE_REMOVE_GAME:
         case MENU_SETTING_ACTION_VIDEO_GAME_LAYOUTS_REMOVE:
            node->layout.icon_texture_index = MUI_TEXTURE_REMOVE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_CREATE_BACKUP:
         case MENU_SETTING_ACTION_GAME_SPECIFIC_CORE_OPTIONS_CREATE:
         case MENU_SETTING_ACTION_FOLDER_SPECIFIC_CORE_OPTIONS_CREATE:
         case MENU_SETTING_ACTION_REMAP_FILE_SAVE_AS:
         case MENU_SETTING_ACTION_REMAP_FILE_SAVE_CORE:
         case MENU_SETTING_ACTION_REMAP_FILE_SAVE_CONTENT_DIR:
         case MENU_SETTING_ACTION_REMAP_FILE_SAVE_GAME:
         case MENU_SETTING_ACTION_VIDEO_GAME_LAYOUTS_SAVE:
            node->layout.icon_texture_index = MUI_TEXTURE_SAVE_STATE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_RESTORE_BACKUP:
         case MENU_SETTING_ACTION_REMAP_FILE_LOAD:
            node->layout.icon_texture_index = MUI_TEXTURE_LOAD_STATE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_OPTIONS_RESET:
         case MENU_SETTING_ACTION_REMAP_FILE_RESET:
            node->layout.icon_texture_index = MUI_TEXTURE_UNDO_SAVE_STATE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CORE_OPTIONS_FLUSH:
         case MENU_SETTING_ACTION_REMAP_FILE_FLUSH:
            node->layout.icon_texture_index = MUI_TEXTURE_FILE;
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            break;
         case MENU_SETTING_ACTION_CONTENTLESS_CORE_RUN:
            node->layout.icon_type          = MUI_ICON_TYPE_MENU_CONTENTLESS_CORE;
            break;
         case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM:
            if (atoi(fullpath) == MENU_ENUM_LABEL_APPICON_SETTINGS)
            {
               node->layout.icon_type       = MUI_ICON_TYPE_APPICON;
            }
            /* for other types we don't have an icon */
            break;
         case MENU_SETTINGS_CORE_INFO_NONE:
            node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            if (strstr(path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_REQUIRED)))
               node->layout.icon_texture_index = MUI_TEXTURE_CLOSE;
            else if (strstr(path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_OPTIONAL)))
               node->layout.icon_texture_index = MUI_TEXTURE_INFO;
            else if (strstr(path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_REQUIRED))
                  || strstr(path, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_OPTIONAL)))
               node->layout.icon_texture_index = MUI_TEXTURE_CHECKMARK;
            else
               node->layout.icon_type          = MUI_ICON_TYPE_NONE;
            break;
         case FILE_TYPE_RPL_ENTRY:
         case MENU_SETTING_DROPDOWN_ITEM:
         case MENU_SETTING_DROPDOWN_ITEM_RESOLUTION:
         case MENU_SETTING_DROPDOWN_ITEM_CRT_SUPER_RESOLUTION:
         case MENU_SETTING_DROPDOWN_ITEM_HEADSET_REFRESH_RATE:
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SCREEN_SHADER:
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM:
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PRESET_PARAM:
         case MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_NUM_PASS:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_DEFAULT_CORE:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LABEL_DISPLAY_MODE:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_RIGHT_THUMBNAIL_MODE:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_LEFT_THUMBNAIL_MODE:
         case MENU_SETTING_DROPDOWN_ITEM_PLAYLIST_SORT_MODE:
         case MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
         case MENU_SETTING_DROPDOWN_ITEM_MANUAL_CONTENT_SCAN_CORE_NAME:
         case MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX:
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION:
         case MENU_SETTING_DROPDOWN_ITEM_INPUT_DESCRIPTION_KBD:
         case MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM:
         case MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM_SPECIAL:
         case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL:
         case MENU_SETTING_ITEM_CORE_RESTORE_BACKUP:
         case MENU_SETTING_ITEM_CORE_DELETE_BACKUP:
            /* None of these entries have icons - catch them
             * here (and leave icon_texture_index/icon_type
             * set to the default 'disabled' state) to avoid
             * having to process the 'default' case of this
             * switch */
            break;
         default:
            if (string_starts_with_size(label, "null",
                     STRLEN_CONST("null")))
               break;
#ifdef HAVE_CHEEVOS
            if (type >= MENU_SETTINGS_CHEEVOS_START &&
               type < MENU_SETTINGS_NETPLAY_ROOMS_START)
            {
               node->layout.icon_texture_index = type - MENU_SETTINGS_CHEEVOS_START;
               node->layout.icon_type          = MUI_ICON_TYPE_ACHIEVEMENT;
            }
            else
#endif
            if (
                     string_is_equal(label, MENU_ENUM_LABEL_INFORMATION_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SYSTEM_INFORMATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_CORE_INFORMATION_AVAILABLE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_ITEMS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_CORE_OPTIONS_AVAILABLE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INFORMATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_SETTINGS_FOUND_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_PRESETS_FOUND_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NO_NETPLAY_CLIENTS_FOUND_STR)
               )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_INFO;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_DATABASE_MANAGER_LIST_STR)
                  || string_is_equal(label, "cursor_manager_list")
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_DATABASE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_MENU_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_APPEARANCE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_GOTO_IMAGES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DISPLAY_INFORMATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DOWNLOAD_PL_ENTRY_THUMBNAILS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_IMAGE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_GOTO_MUSIC_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_AUDIO_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_MENU_SOUNDS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_MIDI_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_MUSIC;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#ifdef HAVE_PYROWAVE
            else if (string_is_equal(label, MENU_ENUM_LABEL_PYROWAVE_DEVICES_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_MONITOR;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#endif
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_GOTO_VIDEO_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_START_VIDEO_PROCESSOR_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_VIDEO;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_SCAN_THIS_DIRECTORY_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SCAN;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_LATENCY_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_LATENCY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_HISTORY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_RESTART_CONTENT_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_RESTART;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_RESUME_CONTENT_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_RESUME;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_CLOSE_CONTENT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_STOP_RECORDING_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_STOP_STREAMING_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_CLOSE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_CORE_CHEAT_OPTIONS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_START_NET_RETROPAD_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_MENU_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_CONTROLLERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_PLAYS_AS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_CONTROLS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_SHADER_OPTIONS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SHADERS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (   string_is_equal(label, MENU_ENUM_LABEL_CORE_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CORE_SETTINGS_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CORE_INFORMATION_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CONTENT_INFO_CORE_NAME_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_SESSION_CORE_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_CORES;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_RUN_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_START_OR_CONT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_MEDIA_PLAYER_SETTINGS_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_RUN;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_FAVORITES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_GOTO_FAVORITES_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ADD_TO_FAVORITES;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_MENU_VIEWS_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_VISIBILITY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_PLAYLIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_PLAYLIST_QUICKMENU_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_PLAYLIST;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (   string_is_equal(label, MENU_ENUM_LABEL_RENAME_ENTRY_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_RESET_CORE_ASSOCIATION_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_MANAGER_RESET_CORES_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_MANAGER_CLEAN_PLAYLIST_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_SHADER_APPLY_CHANGES_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES_STR)
                     )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_RENAME;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_MIXER_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_MIXER_AND_PLAY_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_MIXER_AND_COLLECTION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ADD_TO_MIXER_AND_COLLECTION_AND_PLAY_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ADD_TO_MIXER;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_START_CORE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_RUN_MUSIC_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SUBSYSTEM_LOAD_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SESSION_START_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SESSION_START_WITH_CONTENT_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_START_CORE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_PLAY_REPLAY_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_LOAD_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_RECORD_REPLAY_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_RECORDING_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SAVE_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_HALT_REPLAY_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_REMOVE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_DISK_TRAY_EJECT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DISK_TRAY_INSERT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CORE_LIST_UNLOAD_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_EJECT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_LOAD_DISC_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DUMP_DISC_STR)
#ifdef HAVE_LAKKA
                  || string_is_equal(label, MENU_ENUM_LABEL_EJECT_DISC_STR)
#endif
                  || string_is_equal(label, MENU_ENUM_LABEL_DISC_INFORMATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DISK_OPTIONS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DISK_INDEX_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_DISK;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (   string_is_equal(label, MENU_ENUM_LABEL_LOAD_STATE_STR)
                     || (string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR) && type != MENU_SETTING_ACTION_STATE_SLOT_RUN)
                     || string_is_equal(label, MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_SWITCH_INSTALLED_CORES_PFD_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_LOAD_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_SAVESTATE_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_STATE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_SAVE_AS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CURRENT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CORE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_PARENT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GAME_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_NEW_CONFIG_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_AS_CONFIG_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_MAIN_CONFIG_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CORE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CONTENT_DIR_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_GAME_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SAVING_SETTINGS_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SAVE_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_UNDO_LOAD_STATE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_XMB_MAIN_MENU_ENABLE_SETTINGS_STR)
            )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_UNDO_LOAD_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_UNDO_SAVE_STATE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERRIDE_UNLOAD_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_RELOAD_CHEATS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_MENU_DISABLE_KIOSK_MODE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_RESET_TO_DEFAULT_CONFIG_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SESSION_CLEAR_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_UNDO_SAVE_STATE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_STATE_SLOT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_REPLAY_SLOT_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_STATE_SLOT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_TAKE_SCREENSHOT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CAMERA_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_TAKE_SCREENSHOT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_CONFIGURATIONS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CONFIGURATION_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CONFIGURATIONS_LIST_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_CONFIGURATIONS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SUBSYSTEM_ADD_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SESSION_SETUP_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SESSION_ADD_ROM_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_LOAD_CONTENT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_DELETE_ENTRY_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DELETE_PLAYLIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_CORE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_CONTENT_DIR_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_REMOVE_CURRENT_CONFIG_OVERRIDE_GAME_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GLOBAL_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_CORE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_PARENT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GAME_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_DELETE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_DELETE_ALL_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_REMOVE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#ifdef HAVE_NETWORKING
            else if (string_is_equal(label, MENU_ENUM_LABEL_NETWORK_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_NETWORK;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#endif
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETWORK_HOSTING_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETWORK_INFORMATION_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_NETPLAY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_CONTENT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_QUICKMENU;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_ONLINE_UPDATER_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_INSTALLED_CORES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_ASSETS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_CHEATS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_DATABASES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_OVERLAYS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_CG_SHADERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_ALL_PLAYLISTS_STR)
                  )
                  {
                     node->layout.icon_texture_index = MUI_TEXTURE_UPDATER;
                     node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
                  }
            else if (   string_is_equal(label, MENU_ENUM_LABEL_SCAN_DIRECTORY_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_SCAN_FILE_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_LIST_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_ADD_CONTENT_LIST_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CREATE_NEW_PLAYLIST_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_ADD_NEW_TOP_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_ADD_NEW_BOTTOM_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_ADD_NEW_AFTER_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_ADD_NEW_BEFORE_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_COPY_AFTER_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_COPY_BEFORE_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_DISK_IMAGE_APPEND_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_INPUT_PLAYS_AS_ADD_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ADD;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (   string_is_equal(label, MENU_ENUM_LABEL_QUIT_RETROARCH_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_RESTART_RETROARCH_STR)
                     || string_is_equal(label, MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_NOW_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_QUIT;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS_STR)
                  && type < MENU_SETTINGS_SHADER_PARAMETER_0)
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SHADERS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            /* TODO/FIXME - all this should go away and be refactored so that we don't have to do
             * all this manually inside this menu driver */
            else if (string_is_equal(label, MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_USER_INTERFACE;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_ONSCREEN_DISPLAY_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ONSCREEN_DISPLAY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ONSCREEN_NOTIFICATIONS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERLAY_EDITOR_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_ONSCREEN_OVERLAY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_DRIVER_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_DRIVERS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_HEADSET_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_DLSS_NR_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS_STR)
#ifdef HAVE_MICROPHONE
                  || string_is_equal(label, MENU_ENUM_LABEL_MICROPHONE_SETTINGS_STR)
#endif
                  || string_is_equal(label, MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_INFORMATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_HEADSET_CONTROLS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SIDELOAD_CORE_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CLOUD_SYNC_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_LOGGING_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_AI_SERVICE_SETTINGS_STR)
#ifdef HAVE_SMBCLIENT
                  || string_is_equal(label, MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS_STR)
#endif
#ifdef HAVE_NFSCLIENT
                  || string_is_equal(label, MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS_STR)
#endif
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACHIEVEMENT_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_YOUTUBE_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_TWITCH_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_FACEBOOK_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_KICK_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_BLUETOOTH_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_WIFI_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_LAKKA_SERVICES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_USER_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PRIVACY_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERLAY_PARAMETERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_REWIND_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_ACCOUNTS_RETRO_ACHIEVEMENTS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CORE_UPDATER_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PL_THUMBNAILS_UPDATER_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_UPDATER_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DOWNLOAD_CORE_SYSTEM_FILES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SET_CORE_ASSOCIATION_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_MANAGER_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SHADER_APPLY_CHANGES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_LOBBY_FILTERS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_ENABLE_CLIENT_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_KICK_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_BAN_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_SEARCH_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_CORE_MANAGER_LIST_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_SHOW_WIMP_STR)
                  )
                  {
                     node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
                     node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
                  }
            else if (type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
                  && type <= MENU_SETTINGS_REMAPPING_PORT_END)
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_DIRECTORY_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_DIRECTORY;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_FILE_BROWSER_SETTINGS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (
                     string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
                  || string_is_equal(label, MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST_STR)
                  )
            {
               node->layout.icon_texture_index = MUI_TEXTURE_FOLDER;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_PLAYLIST;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
            else if (string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_ITEM_STR))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_DATABASE;
               node->layout.icon_type          = MUI_ICON_TYPE_MENU_EXPLORE;
            }
            else if (string_ends_with_size(label, "_input_binds_list",
                     strlen(label), STRLEN_CONST("_input_binds_list")))
            {
               int i;

               for (i = 0; i < MAX_USERS; i++)
               {
                  char val[NAME_MAX_LENGTH];
                  unsigned user_value = i + 1;
                  size_t _len = snprintf(val, sizeof(val), "%d", user_value);
                  strlcpy_lit(val       + _len,
                        "_input_binds_list",
                        sizeof(val) - _len);

                  if (string_is_equal(label, val))
                  {
                     node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
                     node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
                  }
               }
            }
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
            else if (string_starts_with_size(label, "video_screen",
                     STRLEN_CONST("video_screen"))
                  && menu_setting_video_screen_page(label)
                  < RETRO_VIDEO_VIEWS_MAX)
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#endif
#ifdef HAVE_VIDEO_WINDOWS
            else if ((  string_starts_with_size(label, "video_hdr_display",
                        STRLEN_CONST("video_hdr_display"))
                     || string_starts_with_size(label, "video_layout_display",
                        STRLEN_CONST("video_layout_display")))
                  && string_ends_with_size(label, "_settings",
                     strlen(label), STRLEN_CONST("_settings")))
            {
               node->layout.icon_texture_index = MUI_TEXTURE_SETTINGS;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
            }
#endif
            /* Playlist manager icons */
            else if (string_is_equal(fullpath, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LIST)))
            {
               const char *name = path && *path ? path_basename_nocompression(path) : NULL;
               /* Set defaults */
               node->layout.icon_texture_index = MUI_TEXTURE_PLAYLIST;
               node->layout.icon_type          = MUI_ICON_TYPE_INTERNAL;
               /* Built-in icons do not depend on custom playlist artwork. */
               if (name && *name)
               {
                  size_t len = strlen(name);
                  if (string_ends_with_size(name, "_history.lpl",
                        len, STRLEN_CONST("_history.lpl")))
                  {
                     /* Match the media suffix used by Playlist Manager. */
                     if (string_ends_with_size(name, "_image_history.lpl",
                           len, STRLEN_CONST("_image_history.lpl")))
                        node->layout.icon_texture_index = MUI_TEXTURE_IMAGE;
                     else if (string_ends_with_size(name, "_music_history.lpl",
                           len, STRLEN_CONST("_music_history.lpl")))
                        node->layout.icon_texture_index = MUI_TEXTURE_MUSIC;
                     else if (string_ends_with_size(name, "_video_history.lpl",
                           len, STRLEN_CONST("_video_history.lpl")))
                        node->layout.icon_texture_index = MUI_TEXTURE_VIDEO;
                     else
                        node->layout.icon_texture_index = MUI_TEXTURE_HISTORY;
                  }
                  else if (string_is_equal(name, FILE_PATH_CONTENT_FAVORITES))
                     node->layout.icon_texture_index = MUI_TEXTURE_ADD_TO_FAVORITES;
                  else if (mui->textures.playlist.size)
                     materialui_set_playlist_icon_by_name(mui, node, name);
               }
            }
            break;
      }
   }

   list->list[i].userdata = node;
}

/* Clears the current menu list */
static void materialui_list_clear(menu_rows_t *list)
{
   size_t i;
   size_t _len = list ? list->size : 0;

   /* Must cancel pending thumbnail requests before
    * freeing node->thumbnails objects */
   gfx_thumbnail_cancel_pending_requests();

   for (i = 0; i < _len; i++)
      menu_rows_free_userdata(list, i);
}

static void materialui_refresh_thumbnail_image(void *userdata, size_t i,
      enum menu_thumbnail_refresh_reason reason)
{
   materialui_handle_t *mui           = (materialui_handle_t*)userdata;
   struct menu_state *menu_st         = menu_state_get_ptr();
   menu_list_t *menu_list             = menu_st->entries.list;
   size_t selection                   = menu_st->selection_ptr;
   bool refresh_enabled               = false;

   if (!mui || !menu_list)
      return;

   /* Only refresh thumbnails if we are currently viewing
    * a playlist with thumbnails enabled */
   if (     (mui->list_view_type == MUI_LIST_VIEW_DEFAULT)
         || (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST))
      return;

   /* Only refresh thumbnails if:
    * - This is *not* a 'desktop'-layout playlist and
    *   the current entry is on-screen
    * - This *is* a 'desktop'-layout playlist and current
    *   entry is selected */
   refresh_enabled = (mui->list_view_type == MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP)
         ? (i == selection)
         : materialui_entry_onscreen(mui, (size_t)i);

   if (refresh_enabled)
   {
      /* Must reset also partially visible items */
      size_t j                = (mui->first_onscreen_entry) ? mui->first_onscreen_entry - 1 : 0;
      size_t j_max;
      materialui_node_t *node = NULL;
      menu_rows_t *list       = MENU_LIST_GET_SELECTION(menu_list, 0);
      float stream_delay      = gfx_thumb_get_ptr()->stream_delay;

      /* A download may finish after the list shrinks but before the
       * next layout updates the visible range. */
      if (!list || i >= list->size)
         return;
      j_max = MIN(mui->last_onscreen_entry, list->size - 1) + 1;

      materialui_update_list_view(mui, menu_st, config_get_ptr());

      /* A thumbnail arriving changes entry geometry but not the list
       * itself, so the pending compute must not re-derive scroll from
       * the selection. Under touch the selection is decoupled from the
       * scroll position, so doing that snaps the user back to wherever
       * the selection happens to be - the top of the list, if they have
       * scrolled without tapping an entry. */
      mui->preserve_scroll_on_compute = true;

      for (; j < j_max; j++)
      {
         if (!(node = (materialui_node_t*)list->list[(size_t)j].userdata))
            continue;

         if (!node->thumbnails)
            continue;
         gfx_thumbnail_reset(&node->thumbnails->primary);
         gfx_thumbnail_reset(&node->thumbnails->secondary);
      }

      if (node && materialui_ensure_thumbnails(node))
      {
         /* No need to actually request thumbnails here
          * > Just set delay timer to the current maximum
          *   value, and thumbnails will be processed via
          *   regular means on the next frame */
         node->thumbnails->primary.delay_timer   = stream_delay;
         node->thumbnails->secondary.delay_timer = stream_delay;
      }
   }
}

static void materialui_update_thumbnail_image(void *userdata)
{
   struct menu_state *menu_st         = menu_state_get_ptr();
   materialui_refresh_thumbnail_image(userdata, menu_st->selection_ptr, MENU_THUMBNAIL_REFRESH_CONTENT);
}

static void materialui_toggle(void *userdata, bool menu_on)
{
   materialui_handle_t *mui          = (materialui_handle_t*)userdata;

   if (!mui)
      return;

   /* A release outside the menu never reaches materialui_pointer_up(). */
   if (!menu_on)
   {
      materialui_stop_pointer_scroll(mui, menu_state_get_ptr());
      menu_state_get_ptr()->input_state.pointer.y_accel = 0.0f;
      mui->pointer.y_accel = 0.0f;

      materialui_cancel_pointer_press(mui);
   }

   if (mui->transition_alpha_lock)
      materialui_restore_list_alpha(mui, false);

   /* Have to reset this, otherwise savestate
    * thumbnail won't update after selecting
    * 'save state' option */
   if (*mui->savestate_thumbnail_file_path)
      gfx_thumbnail_reset(&mui->thumbnails.savestate);
}

menu_ctx_driver_t menu_ctx_mui = {
   NULL,
   NULL,                         /* render_messagebox */
   materialui_render,
   materialui_frame,
   materialui_init,
   materialui_free,
   materialui_context_reset,
   materialui_context_destroy,
   materialui_populate_entries,
   materialui_toggle,
   materialui_navigation_clear,
   NULL,
   NULL,
   materialui_navigation_set,
   materialui_navigation_set_last,
   materialui_navigation_alphabet,
   materialui_navigation_alphabet,
   NULL,
   materialui_list_insert,
   NULL,
   NULL,
   materialui_list_clear,
   NULL,
   materialui_list_push,
   materialui_list_get_selection,
   materialui_list_get_size,
   NULL,
   materialui_list_set_selection,
   NULL,
   materialui_load_image,
   "glui",
   materialui_environ,
   NULL,
   materialui_update_thumbnail_image,
   materialui_refresh_thumbnail_image,
   NULL,
   gfx_display_osk_ptr_at_pos,
   materialui_osk_pointer_over_textbox,
   materialui_update_savestate_thumbnail_path,
   materialui_update_savestate_thumbnail_image,
   materialui_pointer_down,
   materialui_pointer_up,
   materialui_menu_entry_action,
   materialui_wheel_scroll
};
