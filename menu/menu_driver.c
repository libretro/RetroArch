/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2021 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-AndrÃ© Santoni
 *  Copyright (C) 2016-2019 - AndrÃ©s SuÃ¡rez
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

#if defined(HAVE_CONFIG_H)
#include "../config.h"
#endif
#include "../retroarch.h"

#include <retro_timers.h>
#include <features/features_cpu.h>
#include <math.h>
#include <retro_math.h>
#include <file/file_path.h>
#include <file/archive_mount.h>
#include <vfs/vfs_mtp.h>
#include <ctype.h>
#include <limits.h>
#include <string/stdstring.h>
#include <compat/strcasestr.h>
#include <encodings/utf.h>
#include <streams/file_stream.h>
#include <time/rtime.h>
#include <memory/mempool.h>
#include <retro_atomic.h>
#include <formats/image.h>
#include <formats/rpng.h>
#include <lrc_hash.h>

#include "menu_str.h"

#ifdef WIIU
#include <wiiu/os/energy.h>
#endif

#ifdef HAVE_ACCESSIBILITY
#include "../accessibility.h"
#endif

#ifdef HAVE_NETWORKING
#include "../network/netplay/netplay.h"
#endif

#include "../audio/audio_driver.h"
#include "../configuration_baseline.h"
#include "../ui/ui_companion_driver.h"
#ifdef HAVE_AUDIOMIXER
#include "../gfx/gfx_music_player.h"
#endif
#ifdef HAVE_MENU_DVD
#include "../gfx/gfx_dvd_player.h"
#endif
#ifdef HAVE_PYROWAVE
#include "../record/record_pyrowave_lan.h"
#endif

#include "menu_driver.h"
#include "menu_media_browser.h"
#if defined(HAVE_RGUI) || defined(HAVE_PIX16) || defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
#define HAVE_CORE_GRID
#include "drivers/menu_core_platform.h"
#endif
#include "menu_bind_trigger.h"
#include "menu_dirwalk.h"
#include "menu_timedate.h"
#include "menu_cbs.h"
#include "menu_setting.h"
#include "../frontend/clipboard.h"
#ifdef HAVE_RQR
#include "menu_qr.h"
#endif
#include "../driver.h"
#include "../file_path_special.h"
#include "../list_special.h"
#include "../msg_hash_lbl_str.h"
#include "../camera/camera_driver.h"
#include <formats/image_yuv_blit.h>
#include "../paths.h"
#include "../tasks/task_content.h"
#include "../tasks/task_powerstate.h"
#include "../tasks/tasks_internal.h"
#ifdef HAVE_AUDIOMIXER
#include "../tasks/task_audio_mixer.h"
#endif
#ifdef HAVE_NETWORKING
#include "../tasks/task_file_transfer.h"
#include <vfs/vfs_implementation.h>
#endif
#include "../verbosity.h"

#include "../frontend/frontend_driver.h"

#ifdef HAVE_LANGEXTRA
/* This file has a UTF8 BOM, we assume HAVE_LANGEXTRA
 * is only enabled for compilers that can support this. */
#include "../input/input_osk_utf8_pages.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos_menu.h"
#endif

#include "../gfx/gfx_animation.h"
#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.h"
#endif
#include "../gfx/gfx_thumbnail_results.h"
#include "../gfx/gfx_thumbnail.h"
#include "../gfx/gfx_media_controls.h"
#if defined(HAVE_NETWORKING) && defined(HAVE_THREADS) && !defined(__EMSCRIPTEN__)
#include "../gfx/gfx_anim_preview.h"
#include <rthreads/rthreads.h>
#define MENU_ASYNC_MOVIE
#endif
#include <streams/image_texture_file.h>
#include "../gfx/gfx_surface.h"
#include "../input/input_driver.h"
#include "../input/input_osk.h"
#include "../input/input_remapping.h"
#ifdef HAVE_OVERLAY
#include "../input/common/overlay_contact.h"
#endif
#ifdef HAVE_OPENXR
#include "../input/common/input_openxr.h"
#endif
#include "../performance_counters.h"
#include "../version.h"
#include "../os/lakka/cpufreq/cpufreq.h"

#ifdef HAVE_LIBNX
#include <switch.h>
#include "../os/libnx/switch_performance_profiles.h"
#endif

#ifdef HAVE_MIST
#include "../steam/steam.h"
#endif

#ifdef HAVE_CORE_SIGNATURES
#include "../core_trust_runtime.h"
#endif

#ifdef HAVE_COCOATOUCH
#include "../ui/drivers/cocoa/apple_platform.h"
#include <compat/strl.h>
#endif

enum menu_entry_resolve_mode
{
   MENU_ENTRY_RESOLVE_COPY = 0,
   MENU_ENTRY_RESOLVE_DRAW,
   MENU_ENTRY_RESOLVE_CAPTION
};

typedef struct menu_input_ctx_bind
{
   char *s;
   size_t len;
} menu_input_ctx_bind_t;

/* Force a helper out of line even though it has a single call site.
 * Follows the RXML_NOINLINE precedent in
 * libretro-common/formats/xml/rxml.c.  Under -Os the compiler already
 * optimises for size and the outlining only adds call overhead, so it
 * is disabled there. */
#if defined(__OPTIMIZE_SIZE__)
#define MENU_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define MENU_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define MENU_NOINLINE __declspec(noinline)
#else
#define MENU_NOINLINE
#endif

#ifdef HAVE_LIBNX
#define LIBNX_SWKBD_LIMIT 500 /* enforced by HOS */

/* TODO/FIXME - public global variable */
extern u32 __nx_applet_type;
#endif

/* Accelerated and latched navigation buttons */
#define NAVIGATION_BUTTONS 12

struct key_desc key_descriptors[RARCH_MAX_KEYS] =
{
   {RETROK_FIRST,         "Unmapped"},
   {RETROK_BACKSPACE,     "Backspace"},
   {RETROK_TAB,           "Tab"},
   {RETROK_CLEAR,         "Clear"},
   {RETROK_RETURN,        "Return"},
   {RETROK_PAUSE,         "Pause"},
   {RETROK_ESCAPE,        "Escape"},
   {RETROK_SPACE,         "Space"},
   {RETROK_EXCLAIM,       "!"},
   {RETROK_QUOTEDBL,      "\""},
   {RETROK_HASH,          "#"},
   {RETROK_DOLLAR,        "$"},
   {RETROK_AMPERSAND,     "&"},
   {RETROK_QUOTE,         "\'"},
   {RETROK_LEFTPAREN,     "("},
   {RETROK_RIGHTPAREN,    ")"},
   {RETROK_ASTERISK,      "*"},
   {RETROK_PLUS,          "+"},
   {RETROK_COMMA,         ","},
   {RETROK_MINUS,         "-"},
   {RETROK_PERIOD,        "."},
   {RETROK_SLASH,         "/"},
   {RETROK_0,             "0"},
   {RETROK_1,             "1"},
   {RETROK_2,             "2"},
   {RETROK_3,             "3"},
   {RETROK_4,             "4"},
   {RETROK_5,             "5"},
   {RETROK_6,             "6"},
   {RETROK_7,             "7"},
   {RETROK_8,             "8"},
   {RETROK_9,             "9"},
   {RETROK_COLON,         ":"},
   {RETROK_SEMICOLON,     ";"},
   {RETROK_LESS,          "<"},
   {RETROK_EQUALS,        "="},
   {RETROK_GREATER,       ">"},
   {RETROK_QUESTION,      "?"},
   {RETROK_AT,            "@"},
   {RETROK_LEFTBRACKET,   "["},
   {RETROK_BACKSLASH,     "\\"},
   {RETROK_RIGHTBRACKET,  "]"},
   {RETROK_CARET,         "^"},
   {RETROK_UNDERSCORE,    "_"},
   {RETROK_BACKQUOTE,     "`"},
   {RETROK_a,             "A"},
   {RETROK_b,             "B"},
   {RETROK_c,             "C"},
   {RETROK_d,             "D"},
   {RETROK_e,             "E"},
   {RETROK_f,             "F"},
   {RETROK_g,             "G"},
   {RETROK_h,             "H"},
   {RETROK_i,             "I"},
   {RETROK_j,             "J"},
   {RETROK_k,             "K"},
   {RETROK_l,             "L"},
   {RETROK_m,             "M"},
   {RETROK_n,             "N"},
   {RETROK_o,             "O"},
   {RETROK_p,             "P"},
   {RETROK_q,             "Q"},
   {RETROK_r,             "R"},
   {RETROK_s,             "S"},
   {RETROK_t,             "T"},
   {RETROK_u,             "U"},
   {RETROK_v,             "V"},
   {RETROK_w,             "W"},
   {RETROK_x,             "X"},
   {RETROK_y,             "Y"},
   {RETROK_z,             "Z"},
   {RETROK_DELETE,        "Delete"},

   {RETROK_KP0,           "Numpad 0"},
   {RETROK_KP1,           "Numpad 1"},
   {RETROK_KP2,           "Numpad 2"},
   {RETROK_KP3,           "Numpad 3"},
   {RETROK_KP4,           "Numpad 4"},
   {RETROK_KP5,           "Numpad 5"},
   {RETROK_KP6,           "Numpad 6"},
   {RETROK_KP7,           "Numpad 7"},
   {RETROK_KP8,           "Numpad 8"},
   {RETROK_KP9,           "Numpad 9"},
   {RETROK_KP_PERIOD,     "Numpad ."},
   {RETROK_KP_DIVIDE,     "Numpad /"},
   {RETROK_KP_MULTIPLY,   "Numpad *"},
   {RETROK_KP_MINUS,      "Numpad -"},
   {RETROK_KP_PLUS,       "Numpad +"},
   {RETROK_KP_ENTER,      "Numpad Enter"},
   {RETROK_KP_EQUALS,     "Numpad ="},

   {RETROK_UP,            "Up"},
   {RETROK_DOWN,          "Down"},
   {RETROK_RIGHT,         "Right"},
   {RETROK_LEFT,          "Left"},
   {RETROK_INSERT,        "Insert"},
   {RETROK_HOME,          "Home"},
   {RETROK_END,           "End"},
   {RETROK_PAGEUP,        "Page Up"},
   {RETROK_PAGEDOWN,      "Page Down"},

   {RETROK_F1,            "F1"},
   {RETROK_F2,            "F2"},
   {RETROK_F3,            "F3"},
   {RETROK_F4,            "F4"},
   {RETROK_F5,            "F5"},
   {RETROK_F6,            "F6"},
   {RETROK_F7,            "F7"},
   {RETROK_F8,            "F8"},
   {RETROK_F9,            "F9"},
   {RETROK_F10,           "F10"},
   {RETROK_F11,           "F11"},
   {RETROK_F12,           "F12"},
   {RETROK_F13,           "F13"},
   {RETROK_F14,           "F14"},
   {RETROK_F15,           "F15"},

   {RETROK_NUMLOCK,       "Num Lock"},
   {RETROK_CAPSLOCK,      "Caps Lock"},
   {RETROK_SCROLLOCK,     "Scroll Lock"},
   {RETROK_RSHIFT,        "Right Shift"},
   {RETROK_LSHIFT,        "Left Shift"},
   {RETROK_RCTRL,         "Right Control"},
   {RETROK_LCTRL,         "Left Control"},
   {RETROK_RALT,          "Right Alt"},
   {RETROK_LALT,          "Left Alt"},
   {RETROK_RMETA,         "Right Meta"},
   {RETROK_LMETA,         "Left Meta"},
   {RETROK_RSUPER,        "Right Super"},
   {RETROK_LSUPER,        "Left Super"},
   {RETROK_MODE,          "Mode"},
   {RETROK_COMPOSE,       "Compose"},

   {RETROK_HELP,          "Help"},
   {RETROK_PRINT,         "Print"},
   {RETROK_SYSREQ,        "Sys Req"},
   {RETROK_BREAK,         "Break"},
   {RETROK_MENU,          "Menu"},
   {RETROK_POWER,         "Power"},
   {RETROK_EURO,          {-30, -126, -84, 0}}, /* " " */
   {RETROK_UNDO,          "Undo"},
   {RETROK_OEM_102,       "OEM-102"},

   {RETROK_BROWSER_BACK,      "Back"},
   {RETROK_BROWSER_FORWARD,   "Forward"},
   {RETROK_BROWSER_REFRESH,   "Refresh"},
   {RETROK_BROWSER_STOP,      "Stop"},
   {RETROK_BROWSER_SEARCH,    "Search"},
   {RETROK_BROWSER_FAVORITES, "Favorites"},
   {RETROK_BROWSER_HOME,      "Home Page"},
   {RETROK_VOLUME_MUTE,       "Mute"},
   {RETROK_VOLUME_DOWN,       "Volume Up"},
   {RETROK_VOLUME_UP,         "Volume Down"},
   {RETROK_MEDIA_NEXT,        "Next Track"},
   {RETROK_MEDIA_PREV,        "Previous Track"},
   {RETROK_MEDIA_STOP,        "Media Stop"},
   {RETROK_MEDIA_PLAY_PAUSE,  "Media Play"},
   {RETROK_LAUNCH_MAIL,       "Launch Email"},
   {RETROK_LAUNCH_MEDIA,      "Launch Media"},
   {RETROK_LAUNCH_APP1,       "Launch App1"},
   {RETROK_LAUNCH_APP2,       "Launch App2"}

};

static void *null_menu_init(void **userdata, bool video_is_threaded)
{
   menu_handle_t *menu = (menu_handle_t*)calloc(1, sizeof(*menu));
   if (!menu)
      return NULL;
   return menu;
}

static int null_menu_list_bind_init(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx) { return 0; }

static menu_ctx_driver_t menu_ctx_null = {
  NULL,  /* set_texture */
  NULL,  /* render_messagebox */
  NULL,  /* render */
  NULL,  /* frame */
  null_menu_init,
  NULL,  /* free */
  NULL,  /* context_reset */
  NULL,  /* context_destroy */
  NULL,  /* populate_entries */
  NULL,  /* toggle */
  NULL,  /* navigation_clear */
  NULL,  /* navigation_decrement */
  NULL,  /* navigation_increment */
  NULL,  /* navigation_set */
  NULL,  /* navigation_set_last */
  NULL,  /* navigation_descend_alphabet */
  NULL,  /* navigation_ascend_alphabet */
  NULL,  /* lists_init */
  NULL,  /* list_insert */
  NULL,  /* list_prepend */
  NULL,  /* list_delete */
  NULL,  /* list_clear */
  NULL,  /* list_cache */
  NULL,  /* list_push */
  NULL,  /* list_get_selection */
  NULL,  /* list_get_size */
  NULL,  /* list_get_entry */
  NULL,  /* list_set_selection */
  null_menu_list_bind_init,
  NULL,  /* load_image */
  "null",
  NULL,  /* environ */
  NULL,  /* update_thumbnail_path */
  NULL,  /* update_thumbnail_image */
  NULL,  /* refresh_thumbnail_image */
  NULL,  /* set_thumbnail_content */
  NULL,  /* osk_ptr_at_pos */
  NULL,  /* osk_pointer_over_textbox */
  NULL,  /* update_savestate_thumbnail_path */
  NULL,  /* update_savestate_thumbnail_image */
  NULL,  /* pointer_down */
  NULL,  /* pointer_up   */
  NULL   /* entry_action */
};

/* Menu drivers */
const menu_ctx_driver_t *menu_ctx_drivers[] = {
#if defined(HAVE_MATERIALUI)
   &menu_ctx_mui,
#endif
#if defined(HAVE_OZONE)
   &menu_ctx_ozone,
#endif
#if defined(HAVE_RGUI)
   &menu_ctx_rgui,
#endif
#if defined(HAVE_XMB)
   &menu_ctx_xmb,
#endif
#if defined(HAVE_PIX16)
   &menu_ctx_pix16,
#endif
   &menu_ctx_null,
   NULL
};

static struct menu_state menu_driver_state = { 0 };
/* The updater grid and native lists alternate handling pointer input.
 * A held Back press must only be consumed by the first screen. */
static bool menu_pointer_cancel_held;

#ifdef HAVE_CORE_GRID
struct core_grid_layout
{
   int width, height, bar, columns, rows, pitch, left, top;
   int rail, grip, travel, limit;
   int sidebar, step, slots;
   bool split, portrait;
   size_t first;
};

struct core_grid_icon
{
   gfx_surface_t *surface;
   unsigned platform;
   uint32_t mask[32];
};

static struct
{
   /* Up to six full rows plus the partial row during scrolling. */
   struct core_grid_icon icons[56];
   size_t first[3];
   retro_time_t scroll_time;
   float scroll_offset;
   int grip_offset;
   bool scrolling;
   retro_time_t zoom_time;
   float zoom, zoom_target;
   int thumb_offset;
#ifdef HAVE_HOME_PLACEMENT
   retro_time_t slider_contact;
#endif
   int press_x, press_y;
   uint32_t pointer;
   enum menu_pointer_type press_device;
   bool pressed, dragged, closing, sliding, switch_held;
} core_grid;
#endif
static gfx_surface_t *pad_disc;
static gfx_surface_t *pad_zone;
#ifdef HAVE_REMOTE_RETROPAD
static struct
{
   gfx_surface_t *shell;
   gfx_surface_t *touch[4];
   uint32_t *mask;
   unsigned mask_model;
   unsigned model;
   unsigned factor;
   int16_t axes[4];
   uint16_t triggers[2];
   uint16_t buttons;
   unsigned family;
   bool dualsense;
   unsigned switch_buttons;
   bool switch2;
   unsigned ps_buttons;
   bool visible;
   bool column;
   uint16_t focus;
   uint16_t dim;
   unsigned direction;
   uint32_t accent;
   unsigned bind_phase;
   bool binding;
   unsigned accepted_frames;
   uint16_t accepted;
   unsigned accepted_direction;
   float progress;
   char hold[128];
   char assignment[128];
   char step[32];
   const char *target;
   const char *prompt;
   retro_time_t back_start_us;
   bool testing;
   bool back_held;
   bool pointer_pressed;
   bool sensors;
   unsigned sensor_slot;
   bool sensor_enabled[3];
   char sensor_text[3][64];
} pad_preview;
#endif
static bool menu_pointer_outside_press;
static gfx_thumbnail_t *menu_camera_thumb;
static enum camera_preview_state menu_camera_state;
static bool menu_camera_full;
static char *menu_media_launch_path;
static bool menu_media_launch_browsing;
static bool menu_media_launch_external_image;
static bool menu_media_launch_activate;
static unsigned menu_media_launch_serial;
#ifdef MENU_ASYNC_MOVIE
static void menu_movie_cancel(void);
#endif
/* 1 while opening, then the matching first-frame token. */
static retro_atomic_int_t menu_movie_loading = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t menu_media_startup = RETRO_ATOMIC_INT_INITIALIZER(0);

/* menu_file_list_cbs_t is fixed-size and allocated once per appended
 * entry, so a playlist of any size used to cost one malloc() and one
 * free() per row on top of the two strdup()s menu_rows_append() already
 * does.  A pool turns that into a free-list pop, and turns a rebuild of
 * a list of the same size into no calls into libc at all.
 *
 * One pool serves every menu list.  It is lazily grown, so a build
 * without HAVE_MENU reaching this file costs nothing, and it is torn
 * down in RARCH_MENU_CTL_DEINIT once every entry is back in it. */
static mempool_t menu_cbs_pool;
static bool      menu_cbs_pool_ready = false;

static menu_file_list_cbs_t *menu_cbs_alloc(void)
{
   if (!menu_cbs_pool_ready)
   {
      /* 256 blocks is ~34 KiB for the first chunk, which covers an
       * ordinary settings page outright; chunks double from there, so
       * a 100k-row playlist still reaches libc a couple of dozen
       * times rather than 100k. */
      mempool_init(&menu_cbs_pool, sizeof(menu_file_list_cbs_t), 256);
      menu_cbs_pool_ready = true;
   }
   {
      menu_file_list_cbs_t *cbs =
            (menu_file_list_cbs_t*)mempool_alloc(&menu_cbs_pool);
      /* Pool blocks retain their previous contents. */
      if (cbs)
      {
         cbs->shared_binding = false;
         cbs->file_unit = 0;
         cbs->file_stem_len = 0;
         cbs->file_extension_state = MENU_FILE_BROWSER_EXTENSION_STATE_FULL;
      }
      return cbs;
   }
}

static void menu_cbs_pool_deinit(void)
{
   /* A desktop companion's lists outlive the menu: their rows stay, and
    * the next menu driver goes on with the pool */
   if (!menu_cbs_pool_ready || menu_cbs_pool.live)
      return;
   mempool_deinit(&menu_cbs_pool);
   menu_cbs_pool_ready = false;
}

void menu_driver_request_entries_refresh(void)
{
   menu_driver_state.flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

struct menu_state *menu_state_get_ptr(void)
{
   return &menu_driver_state;
}

static void menu_dialog_press(struct menu_state *menu_st, int idx);
#ifdef HAVE_CORE_SIGNATURES
static const char *menu_core_warning_text(void);
#endif

static bool menu_should_pop_stack(const char *label)
{
   /* > Info box */
   if (string_is_equal(label, MENU_ENUM_LABEL_INFO_SCREEN_STR))
      return true;
   /* > Help box */
   if (string_starts_with_size(label, "help", STRLEN_CONST("help")))
      if (
               string_is_equal(label, MENU_ENUM_LABEL_HELP_STR)
            || string_is_equal(label, msg_hash_to_str(MENU_ENUM_LABEL_CHEEVOS_DESCRIPTION)))
         return true;
   if (
         string_is_equal(label, msg_hash_to_str(MENU_ENUM_LABEL_CHEEVOS_DESCRIPTION)))
      return true;
   return false;
}

/**
 * menu_file_browser_stem_length:
 *
 * Length of @path up to (not including) the dot that starts its
 * extension, or strlen(@path) when there is no extension.  A sole
 * leading dot in the basename (".gitignore") is part of the name.
 **/
size_t menu_file_browser_stem_length(const char *path, menu_file_list_cbs_t *cbs)
{
   const char *dot;
   size_t len;
   if (cbs->file_stem_len)
      return cbs->file_stem_len;

   /* Only a dot immediately after a possible separator needs a
    * basename check to distinguish hidden files from extensions. */
   dot = path_get_extension_mutable(path);
   if (dot && dot > path && dot[1]
         && ((!PATH_CHAR_IS_SLASH(dot[-1]) && dot[-1] != '#')
            || dot > path_basename(path)))
      len = (size_t)(dot - path);
   else
      len = strlen(path);
   if (len <= UINT16_MAX)
      cbs->file_stem_len = (unsigned)len;
   return len;
}

/* Rewrites the drawn label only; the entry path is left alone. */
static void menu_file_browser_format_display_name(const char *path,
      menu_file_list_cbs_t *cbs, char *s, size_t len, bool borrowed)
{
   size_t _len;
   size_t stem_len = menu_file_browser_stem_length(path, cbs);
   /* An extensionless name is already ready to draw unless it needs
    * a disambiguating hint. Other callers still need the owned label. */
   if (borrowed && !path[stem_len]
         && cbs->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HIDDEN)
   {
      s[0] = '\0';
      return;
   }
   _len     = (stem_len < len) ? stem_len : len - 1;
   memcpy(s, path, _len);
   s[_len] = '\0';

   if (cbs->file_extension_state != MENU_FILE_BROWSER_EXTENSION_STATE_HINT)
      return;

   _len += strlcpy_lit(s + _len, " (", len - _len);
   if (_len >= len)
      return;
   _len += strlcpy(s + _len, path[stem_len]
         ? path + stem_len + 1
         : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_EXTENSION),
         len - _len);
   if (_len >= len)
      return;
   strlcpy_lit(s + _len, ")", len - _len);
}

size_t menu_entries_restorable_selection(const menu_rows_t *list,
      size_t selection)
{
   size_t      i;
   const char *loading;

   if (!list || selection < list->size)
      return selection;
   loading = msg_hash_to_str(MSG_LOADING);
   for (i = 0; i < list->size; i++)
   {
      if (     (     list->list[i].type == MENU_SETTING_NO_ITEM
                  && string_is_equal(list->list[i].path, loading))
            || string_is_equal(list->list[i].label,
                  MENU_ENUM_LABEL_EXPLORE_INITIALISING_LIST_STR))
         return selection;
   }
   return list->size ? list->size - 1 : 0;
}

static INLINE void menu_file_browser_write_pair(char *dst, unsigned pair)
{
   static const char digits[] =
         "00010203040506070809101112131415161718192021222324"
         "25262728293031323334353637383940414243444546474849"
         "50515253545556575859606162636465666768697071727374"
         "75767778798081828384858687888990919293949596979899";
   memcpy(dst, digits + pair * 2, 2);
}

/* The directory walk supplies YYYYMMDD or tenths of a binary unit.
 * Both formats fit in ten characters plus NUL. Write directly to the
 * entry buffer and return the exact number of display columns. */
static unsigned menu_file_browser_write_value(char *dst,
      const menu_file_list_cbs_t *cbs)
{
   unsigned v = cbs->data.file_value;
   unsigned n = 0;
   if (cbs->file_unit == 1)
   {
      /* The sort key already holds YYYYMMDD. Write each pair
       * directly into its final position in the row value. */
      menu_file_browser_write_pair(dst,     v / 1000000 % 100);
      menu_file_browser_write_pair(dst + 2, v / 10000 % 100);
      dst[4] = '-';
      menu_file_browser_write_pair(dst + 5, v / 100 % 100);
      dst[7] = '-';
      menu_file_browser_write_pair(dst + 8, v % 100);
      dst[10] = '\0';
      return 10;
   }
   else
   {
      unsigned whole = v / 10;
      if (whole >= 1000)
         dst[n++] = (char)('0' + whole / 1000);
      if (whole >= 100)
         dst[n++] = (char)('0' + whole / 100 % 10);
      if (whole >= 10)
      {
         menu_file_browser_write_pair(dst + n, whole % 100);
         n += 2;
      }
      else
         dst[n++] = (char)('0' + whole);
      if (v % 10)
      {
         dst[n++] = '.';
         dst[n++] = (char)('0' + v % 10);
      }
      dst[n++] = ' ';
      if (cbs->file_unit > 2)
      {
         dst[n++] = "KMGTPE"[cbs->file_unit - 3];
         dst[n++] = 'i';
      }
      dst[n++] = 'B';
      dst[n] = '\0';
      return n;
   }
}

/* These checks only need list metadata. Avoid resolving a display
 * path or invoking value callbacks during Explore navigation. */
unsigned menu_entries_get_type(size_t index)
{
   const menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
   return list && index < list->size ? list->list[index].type : 0;
}

#ifdef HAVE_LIBRETRODB
bool menu_entries_explore_is_quick_menu(void)
{
   const menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
   const char *label = list && list->size ? list->list[0].label : NULL;
   return label && (string_is_equal(label, MENU_ENUM_LABEL_RUN_STR)
         || menu_is_running_quick_menu());
}
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static unsigned menu_shader_index(unsigned type)
{
   return type - (type >= MENU_SETTINGS_SHADER_PRESET_PARAMETER_0
         ? MENU_SETTINGS_SHADER_PRESET_PARAMETER_0 : MENU_SETTINGS_SHADER_PARAMETER_0);
}

/* Read the value and thumb from the same atomic sample. */
static void menu_shader_row(struct menu_row_view *entry)
{
   video_shader_ctx_t live = {0};
   unsigned index = menu_shader_index(entry->type);
   entry->value_buffer[0] = '\0';
   video_shader_driver_get_current_shader(&live);
   if (live.data && index < live.data->num_parameters)
   {
      const struct video_shader_parameter *p = &live.data->parameters[index];
      float v = video_shader_param_get(p);
      if (p->maximum > p->minimum && p->step > 0.0f)
      {
         float f = (v - p->minimum) / (p->maximum - p->minimum);
         entry->shader_fraction = MAX(0.0f, MIN(f, 1.0f));
         entry->spacing = 7;
         snprintf(entry->value_buffer, NAME_MAX_LENGTH, menu_shader_value_format(v), v);
      }
   }
}
#endif

#ifdef HAVE_CONFIGFILE
static VIDEO_NOINLINE bool menu_entry_baseline_differs(
      const settings_t *settings, const rarch_setting_t *setting)
{
   rarch_setting_t draw;
   video_layout_values_t values;
   bool differs = false;
   if (menu_setting_video_layout_draw_value(setting, &draw, &values))
      setting = &draw;
   return config_baseline_compare_setting(settings, setting,
         settings->ints.menu_changed_setting_source, &differs) && differs;
}
#endif

static const char *menu_entry_resolve(struct menu_row_view *entry, size_t stack_idx,
      size_t i, void *userdata, bool use_representation,
      enum menu_entry_resolve_mode mode)
{
   bool path_enabled;
   bool draw                  = mode != MENU_ENTRY_RESOLVE_COPY;
   const char *display_path;
   /* Some value callbacks clear the first byte even with zero capacity. */
   char unused_value = 0, unused_path = 0;
   char *value_out = entry->value_buffer ? entry->value_buffer : &unused_value;
   char *path_out = entry->path_buffer ? entry->path_buffer : &unused_path;
   const char *path            = NULL;
   const char *entry_label     = NULL;
   const struct core_option *option = NULL;
   menu_file_list_cbs_t *cbs   = NULL;
   struct menu_state *menu_st  = &menu_driver_state;
   menu_rows_t *list           = userdata ? (menu_rows_t*)userdata
         : MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, stack_idx);
   uint8_t entry_flags         = entry->flags;

   *path_out = *value_out = 0;
   entry->path = entry->path_buffer ? entry->path_buffer : "";
   entry->value = entry->value_buffer ? entry->value_buffer : "";
   display_path = entry->path;
   if (!entry->value_buffer)
      entry_flags &= ~MENU_ENTRY_FLAG_VALUE_ENABLED;
   if (entry->rich_label)
      entry->rich_label[0] = 0;
   entry->sublabel = "";
   if (entry->sublabel_buffer)
   {
      entry->sublabel_buffer[0] = 0;
      entry->sublabel = entry->sublabel_buffer;
   }
   /* i is usually selection_ptr, which can run past a list rebuilt
    * shorter before the selection is re-clamped (cf. #18797). */
   if (!list || i >= list->size)
      return display_path;

   path_enabled = entry->path_buffer && (entry_flags & MENU_ENTRY_FLAG_PATH_ENABLED);

   path                       = list->list[i].path;
   /* Caption-only draws consume the list's path in place. */
   if (mode == MENU_ENTRY_RESOLVE_CAPTION && !path_enabled && path)
      display_path = path;
   entry_label                = list->list[i].label;
   entry->type                = list->list[i].type;
   entry->shader_fraction     = -1.0f;
   entry->entry_idx           = list->list[i].entry_idx;
   entry->file_metadata       = false;
   entry->bind_key            = 0;
   entry->setting_type        = 0;
   entry->flags              &= ~MENU_ENTRY_FLAG_BASELINE_DIFFERS;

   cbs                        = (menu_file_list_cbs_t*)list->list[i].actiondata;
   entry->idx                 = (unsigned)i;

   if (     entry->type >= MENU_SETTINGS_CORE_OPTION_START
         && entry->type < MENU_SETTINGS_CHEEVOS_START)
   {
      core_option_manager_t *coreopts = NULL;
      size_t option_index             = entry->type - MENU_SETTINGS_CORE_OPTION_START;
      retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts);
      if (coreopts && option_index < coreopts->size)
         option                       = &coreopts->opts[option_index];
   }

   if (    (entry_flags & MENU_ENTRY_FLAG_LABEL_ENABLED)
         && entry_label && *entry_label)
      entry->label = entry_label;

   if (cbs)
   {
      const char *label             = NULL;
      const char *option_value      = NULL;
      menu_rows_t *menu_stack       = MENU_LIST_GET(menu_st->entries.list, 0);

      entry->enum_idx               = (enum msg_hash_enums)cbs->enum_idx;

      if (cbs->setting && cbs->setting->type)
         entry->setting_type        = cbs->setting->type;

      /* Exceptions without cbs->setting->type */
      if (!entry->setting_type)
      {
         switch (entry->type)
         {
            case MENU_SETTING_ACTION_CORE_LOCK:
            case MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK:
               entry->setting_type  = ST_BOOL;
               break;
            default:
               break;
         }
      }

      if (cbs->checked)
         entry->flags |= MENU_ENTRY_FLAG_CHECKED;

      if (menu_stack && menu_stack->size)
         label = menu_stack->list[menu_stack->size - 1].label;

      /* Borrow unchanged browser paths for this draw only. The value
       * callback still supplies the badge. iOS abbreviates directories. */
      if (draw && (list->browser_sortable || list->browser_preview)
            && path && !cbs->setting
            && (menu_entry_is_filename(entry->type)
#if !TARGET_OS_IPHONE
               || entry->type == FILE_TYPE_DIRECTORY
#endif
               || entry->type == FILE_TYPE_PARENT_DIRECTORY))
      {
         display_path = path;
         path_enabled = false;
      }

      /* Extension formatting and the represented path fallback also
       * apply to rows without a custom label callback. */
      if (entry->rich_label)
      {
         if (cbs->file_extension_state != MENU_FILE_BROWSER_EXTENSION_STATE_FULL
               && path && *path)
            menu_file_browser_format_display_name(path, cbs,
                  entry->rich_label, MENU_LABEL_MAX_LENGTH, display_path == path);
         else if (cbs->action_label)
            cbs->action_label(list, entry->type, (unsigned)i,
                  label, path, entry->rich_label, MENU_LABEL_MAX_LENGTH);

         if (entry->path_buffer && !path_enabled && display_path == entry->path && !*entry->rich_label)
            path_enabled = true;
      }

      /* The catalog name takes precedence over any callback path.
       * Keep snapshots independent and let draws use the catalog. */
      if (path_enabled && cbs->setting
            && (use_representation || !path || !*path)
            && cbs->setting->enum_value_idx != MSG_UNKNOWN
            && !(cbs->setting->flags & SD_FLAG_DONT_USE_ENUM_IDX_REPRESENTATION))
      {
         display_path = msg_hash_to_str((enum msg_hash_enums)cbs->setting->enum_value_idx);
         path_enabled = false;
      }

      if (   (path_enabled
          || (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED))
          && cbs->action_get_value
          && use_representation)
      {
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         if (menu_shader_parameter_type(entry->type)
               && (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED))
         {
            if (path_enabled && path)
               display_path = path;
            menu_shader_row(entry);
         }
         else
#endif
         if (cbs->file_unit)
         {
            if (path_enabled && path)
               display_path = path;
            if (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
            {
               entry->file_metadata = true;
               entry->spacing = menu_file_browser_write_value(value_out, cbs);
            }
         }
#ifndef RARCH_CONSOLE
         else if (mode == MENU_ENTRY_RESOLVE_DRAW && entry->setting_type == ST_BIND
               && (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
               && menu_setting_bind_draw(cbs->setting, value_out,
                  NAME_MAX_LENGTH, &entry->bind_key))
         {
            entry->spacing = 19;
            if (path_enabled && path)
               display_path = path;
         }
#endif
         else if (mode == MENU_ENTRY_RESOLVE_DRAW
               && entry->type == FILE_TYPE_RPL_ENTRY && path && *path
               && menu_cbs_plain_playlist_value(cbs, &entry->spacing, value_out,
                  (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED) ? NAME_MAX_LENGTH : 0))
            display_path = path;
         else if (mode == MENU_ENTRY_RESOLVE_DRAW && option && path
               && (option_value = menu_cbs_core_option_value(cbs, option))
               && strlen(path) < NAME_MAX_LENGTH)
         {
            entry->spacing = 19;
            if (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
               entry->value = option_value;
            if (path_enabled)
               display_path = path;
         }
         else
            cbs->action_get_value(list,
               &entry->spacing, entry->type,
               (unsigned)i, label,
               value_out,
               (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
               ? NAME_MAX_LENGTH
               : 0,
               path,
               path_out,
               path_enabled ? NAME_MAX_LENGTH : 0);

         /* Keep the downloader's textual marker for non-drawing callers.
          * Locked cores have a distinct value and must remain identifiable. */
         if (entry->enum_idx == MENU_ENUM_LABEL_CORE_UPDATER_ENTRY
               && mode == MENU_ENTRY_RESOLVE_DRAW
               && (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
               && string_is_equal(value_out, "[#]"))
         {
            entry->bind_key = MENU_SYMBOL_INSTALLED;
            entry->spacing  = 0;
            *value_out   = '\0';
         }

         if (entry->setting_type == ST_DIR && !*value_out
               && (entry_flags & MENU_ENTRY_FLAG_VALUE_ENABLED)
               && cbs->setting->value.target.string && !*cbs->setting->value.target.string
               && menu_directory_settings_active())
            strlcpy(value_out, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DIRECTORY_NONE),
                  NAME_MAX_LENGTH);

         /* Mask once before any display, command or speech consumer
          * sees the value. The setting owns the original text. */
         if (entry->enum_idx == MENU_ENUM_LABEL_CHEEVOS_PASSWORD)
            memset(value_out, '*', strlen(value_out));
      }

      if (entry->sublabel_buffer)
      {
         const char *section = list->list[i].alt;
         char *out = entry->sublabel_buffer;
         size_t prefix = 0;
         const char *borrowed = draw ? menu_cbs_borrow_sublabel(cbs, option) : NULL;
         /* Search owns the alternate text on its result rows. Keep
          * dynamic help intact and leave the actual setting label alone. */
         if (cbs->setting && section && *section && menu_settings_search_active())
         {
            utf8cpy(out, MENU_LABEL_MAX_LENGTH, section,
                  MENU_LABEL_MAX_LENGTH);
            prefix = strlen(out);
         }
         if (borrowed && !prefix)
            entry->sublabel = borrowed;
         else if (cbs->action_sublabel && prefix + 3 < MENU_LABEL_MAX_LENGTH)
         {
            size_t offset = prefix ? prefix + 3 : 0;
            out[offset] = 0;
            cbs->action_sublabel(list, entry->type, (unsigned)i,
                  label, path, out + offset,
                  MENU_LABEL_MAX_LENGTH - offset);
            if (prefix && out[offset])
               memcpy(out + prefix, " - ", 3);
         }
      }
   }

#ifdef HAVE_CONFIGFILE
   if ((entry_flags & MENU_ENTRY_FLAG_BASELINE_ENABLED) && cbs && cbs->setting)
   {
      settings_t *settings = config_get_ptr();
      /* Nothing to tint with the highlight off: no comparison either */
      if (     settings->uints.menu_changed_setting_color
                  != MENU_CHANGED_SETTING_COLOR_OFF
            && menu_entry_baseline_differs(settings, cbs->setting))
         entry->flags |= MENU_ENTRY_FLAG_BASELINE_DIFFERS;
   }
#endif

   /* Inspect core options and set entries with only 2 options as
    * boolean for accurate graphical switch icons */
   if (option)
   {
      if (option->vals && option->num_values == 2)
         entry->setting_type = ST_BOOL;

      /* The configuration of a core option is its options file */
      if (entry_flags & MENU_ENTRY_FLAG_BASELINE_ENABLED)
      {
         settings_t *settings = config_get_ptr();
         size_t baseline      = settings->ints.menu_changed_setting_source
                  == MENU_CHANGED_SETTING_SOURCE_DEFAULT
               ? option->default_index : option->saved_index;
         if (     option->index != baseline
               && settings->uints.menu_changed_setting_color
                     != MENU_CHANGED_SETTING_COLOR_OFF)
            entry->flags |= MENU_ENTRY_FLAG_BASELINE_DIFFERS;
      }
   }

   if (!draw)
   {
      if (path_enabled && !use_representation && path && *path)
         display_path = path;
      if (display_path != entry->path)
         strlcpy(path_out, display_path, NAME_MAX_LENGTH);
      return entry->path;
   }
   return display_path;
}

void menu_entry_keep_label(struct menu_row_view *entry,
      char storage[MENU_LABEL_MAX_LENGTH])
{
   if (entry->label && *entry->label)
   {
      strlcpy(storage, entry->label, MENU_LABEL_MAX_LENGTH);
      entry->label = storage;
   }
}

void menu_entry_get(struct menu_row_view *entry, size_t stack_idx,
      size_t i, void *userdata, bool use_representation)
{
   menu_entry_resolve(entry, stack_idx, i, userdata, use_representation,
         MENU_ENTRY_RESOLVE_COPY);
}

/* A 30-unit preview fits ten two-unit marks with one-unit gaps. */
#define MENU_CHOICE_MAX 10
static enum msg_hash_enums menu_dropdown_id(unsigned type, const char *label, size_t count);

enum menu_resampler_shape
{
   MENU_KERNEL_BYPASS,
   MENU_KERNEL_NEAREST,
   MENU_KERNEL_CC,
   MENU_KERNEL_SINC
};

static unsigned menu_resampler_shape_for(const char *name)
{
   if (name && string_is_equal(name, "sinc"))
      return MENU_KERNEL_SINC;
   if (name && string_is_equal_noncase(name, "cc"))
      return MENU_KERNEL_CC;
   if (name && string_is_equal(name, "nearest"))
      return MENU_KERNEL_NEAREST;
   return MENU_KERNEL_BYPASS;
}

void menu_entry_get_dropdown_preview(struct menu_row_view *entry, size_t i, const menu_rows_t *list)
{
   entry->dropdown_id = MSG_UNKNOWN;
   if (list && i < list->size
         && entry->type >= MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM
         && entry->type <= MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL)
   {
      entry->dropdown_id = menu_dropdown_id(entry->type, list->list[i].label, list->size);
      entry->dropdown_count = list->size <= MENU_CHOICE_MAX ? (uint8_t)list->size : 0;
      if (menu_setting_has_fixed_diagram_for(entry->dropdown_id, ST_STRING_OPTIONS))
         entry->dropdown_value = menu_resampler_shape_for(list->list[i].path);
      else
         entry->dropdown_value = (unsigned)list->list[i].directory_ptr;
   }
   else if (list && i < list->size
         && entry->type == MENU_SETTING_DROPDOWN_ITEM_INPUT_RETROPAD_BIND)
   {
      entry->dropdown_id = (enum msg_hash_enums)list->list[i].directory_ptr;
      entry->dropdown_value = entry->entry_idx < ARRAY_SIZE(input_config_bind_order)
            ? input_config_bind_order[entry->entry_idx] : (unsigned)-1;
   }
}

const char *menu_entry_get_draw(struct menu_row_view *entry, size_t i, menu_rows_t *list)
{
   const char *path = menu_entry_resolve(entry, 0, i, list, true, MENU_ENTRY_RESOLVE_DRAW);
   menu_entry_get_dropdown_preview(entry, i, list);
   return path;
}

const char *menu_entry_get_caption(struct menu_row_view *entry, size_t i, menu_rows_t *list)
{
   return menu_entry_resolve(entry, 0, i, list, true, MENU_ENTRY_RESOLVE_CAPTION);
}

static menu_search_terms_t *menu_entries_search_get_terms_internal(void)
{
   struct menu_state *menu_st   = &menu_driver_state;
   menu_rows_t *list            = MENU_LIST_GET(menu_st->entries.list, 0);
   if (list && (list->size >= 1))
   {
      menu_file_list_cbs_t *cbs = NULL;
      if ((cbs = (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata))
      {
         /* Root tabs reuse one stack entry. A Settings query must never
          * become a playlist filter, or vice versa. */
         if (list->size == 1 && cbs->data.search && cbs->data.search->size &&
               cbs->data.search->settings_scope !=
               menu_settings_search_enabled(list->list[0].label))
            cbs->data.search->size = 0;
         return cbs->data.search;
      }
   }
   return NULL;
}

/* As above, but allocates the block on first use.  Only
 * menu_entries_search_push() needs this; every other caller is happy
 * to see NULL and treat it as "no search active". */
static menu_search_terms_t *menu_entries_search_get_terms_alloc(void)
{
   struct menu_state *menu_st   = &menu_driver_state;
   menu_rows_t *list            = MENU_LIST_GET(menu_st->entries.list, 0);
   if (list && (list->size >= 1))
   {
      menu_file_list_cbs_t *cbs = NULL;
      if ((cbs = (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata))
      {
         if (!cbs->data.search)
            cbs->data.search = (menu_search_terms_t*)
               calloc(1, sizeof(*cbs->data.search));
         return cbs->data.search;
      }
   }
   return NULL;
}

/* Duplicate detection can revisit an earlier row after its binding
 * has been shared with unrelated names of the same stem length. */
static void menu_entries_file_hint(struct menu_row *item, struct menu_row *peer)
{
   unsigned refs = peer ? 2 : 1;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)item->actiondata;
   if (cbs->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HINT)
      return;
   if (cbs->shared_binding && (cbs->file_unit
            ? cbs->file_refs > refs : cbs->data.binding_refs > refs))
   {
      menu_file_list_cbs_t *copy = menu_cbs_alloc();
      if (copy)
      {
         *copy = *cbs;
         if (cbs->file_unit)
         {
            copy->file_refs = refs;
            cbs->file_refs -= refs;
         }
         else
         {
            copy->data.binding_refs = refs;
            cbs->data.binding_refs -= refs;
         }
         if (peer)
            peer->actiondata = copy;
         item->actiondata = cbs = copy;
      }
      /* On exhaustion show extra hints rather than ambiguous names. */
   }
   cbs->file_extension_state = MENU_FILE_BROWSER_EXTENSION_STATE_HINT;
}

/* Only rows already sharing a binding are known to have identical
 * actions and displayed metadata. Keep that pair together. */
void menu_entries_file_hint_pair(struct menu_row *item, struct menu_row *first)
{
   if (item->actiondata == first->actiondata)
      menu_entries_file_hint(item, first);
   else
   {
      menu_entries_file_hint(item, NULL);
      menu_entries_file_hint(first, NULL);
   }
}

/* menu_rows_t::actiondata_free hook for every list the menu owns.
 * menu_file_list_cbs_t owns a further allocation now, so it can no
 * longer be torn down with a plain free(); routing it through the
 * hook means the seven call sites that can destroy a menu list --
 * menu_list_free_list(), menu_entries_clear(), the two append paths,
 * menu_driver_list_free(), xmb_list_free() and ozone_list_free() --
 * do not each have to know that. */
void menu_entries_cbs_free(void *actiondata)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)actiondata;

   if (!cbs)
      return;

   if (cbs->shared_binding)
   {
      if (cbs->file_unit ? --cbs->file_refs : --cbs->data.binding_refs)
         return;
   }
   else if (!cbs->file_unit && cbs->data.search)
      free(cbs->data.search);
   cbs->data.search = NULL;

   mempool_free(&menu_cbs_pool, cbs);
}

const char *menu_entry_title(struct menu_row_view *entry,
      size_t i, menu_rows_t *list, char title[MENU_LABEL_MAX_LENGTH],
      char fallback[NAME_MAX_LENGTH])
{
   const char *path;
   MENU_ENTRY_INITIALIZE((*entry));
   entry->rich_label = title;
   entry->path_buffer = fallback;
   path = menu_entry_resolve(entry, 0, i, list, true, MENU_ENTRY_RESOLVE_DRAW);
   return *entry->rich_label ? entry->rich_label : path;
}

/* Searches current menu list for specified 'needle'
 * string. If string is found, returns true and sets
 * 'idx' to the matching list entry index. */
bool menu_entries_list_search(const char *needle, size_t *idx)
{
   size_t i, needle_len;
   struct menu_state *menu_st  = &menu_driver_state;
   menu_list_t *menu_list      = menu_st->entries.list;
   menu_rows_t *list           = MENU_LIST_GET_SELECTION(menu_list, (unsigned)0);
   bool match_found            = false;
   bool char_search            = false;
   char needle_char            = 0;

   if (   !list
       || (!needle || !*needle)
       || !idx)
      return false;

   /* Check if we are searching for a single
    * Latin alphabet character */
   char_search    = ((needle[1] == '\0') && (ISALPHA(needle[0])));
   needle_len     = char_search ? 1 : strlen(needle);
   if (char_search)
      needle_char = TOLOWER(needle[0]);

   for (i = 0; i < list->size; i++)
   {
      const char *entry_label;
      char title[MENU_LABEL_MAX_LENGTH];
      char fallback[NAME_MAX_LENGTH];
      struct menu_row_view entry;
      unsigned type = list->list[i].type;

      /* When using the file browser, one or more
       * 'utility' entries will be added to the top
       * of the list (e.g. 'Parent Directory'). These
       * have no bearing on the actual content of the
       * list, and should be excluded from the search */
      if (   (type == FILE_TYPE_SCAN_DIRECTORY)
          || (type == FILE_TYPE_MANUAL_SCAN_DIRECTORY)
          || (type == FILE_TYPE_USE_DIRECTORY)
          || (type == FILE_TYPE_VULKAN_DRIVER_SYSTEM)
          || (type == FILE_TYPE_PARENT_DIRECTORY))
         continue;

      entry_label = menu_entry_title(&entry, i, list, title, fallback);
      if (!entry_label || !*entry_label)
         continue;

      /* If we are performing a single character
       * search, jump to the first entry whose
       * first character matches */
      if (char_search)
      {
         if (needle_char == TOLOWER(entry_label[0]))
         {
            *idx        = i;
            match_found = true;
            break;
         }
      }
      /* Otherwise perform an exhaustive string
       * comparison */
      else
      {
         const char *found_str = compat_strcasestr_len(entry_label,
               needle, needle_len);

         /* Found a match with the first characters
          * of the label -> best possible match,
          * so quit immediately */
         if (found_str == entry_label)
         {
            *idx        = i;
            match_found = true;
            break;
         }
         /* Found a mid-string match; this is a valid
          * result, but keep searching for the best
          * possible match */
         else if (found_str)
         {
            *idx        = i;
            match_found = true;
         }
      }
   }

   return match_found;
}

const char *menu_display_timedate(unsigned style, unsigned separator,
      size_t *len, unsigned *gen)
{
   /* Two strings: the next is written beside the shown one and taken
    * only when it reads differently, which is when the generation
    * moves */
   static char datetime_cache[2][64];
   static size_t datetime_len[2];
   static unsigned datetime_shown;
   static unsigned datetime_gen       = 1;
   static retro_time_t datetime_last_time_us;
   static unsigned datetime_style     = MENU_TIMEDATE_STYLE_LAST;
   static unsigned datetime_separator = MENU_TIMEDATE_DATE_SEPARATOR_LAST;
   struct menu_state *menu_st         = &menu_driver_state;

   if (      menu_st->current_time_us - datetime_last_time_us
                >= DATETIME_CHECK_INTERVAL
         || !datetime_last_time_us
         ||  style     != datetime_style
         ||  separator != datetime_separator)
   {
      time_t time_;
      struct tm tm_;
      unsigned next         = datetime_shown ^ 1;
      datetime_last_time_us = menu_st->current_time_us;
      datetime_style        = style;
      datetime_separator    = separator;
      time(&time_);
      rtime_localtime(&time_, &tm_);
      datetime_len[next]    = menu_timedate_format(datetime_cache[next],
            sizeof(datetime_cache[next]), style, separator, &tm_);
      if (     datetime_len[next] != datetime_len[datetime_shown]
            || memcmp(datetime_cache[next], datetime_cache[datetime_shown],
                  datetime_len[next]))
      {
         datetime_shown = next;
         /* Zero is left for a cache that holds nothing */
         if (!++datetime_gen)
            datetime_gen = 1;
      }
   }
   if (len)
      *len = datetime_len[datetime_shown];
   if (gen)
      *gen = datetime_gen;
   return datetime_cache[datetime_shown];
}

void menu_get_powerstate(gfx_display_ctx_powerstate_t *powerstate)
{
   static retro_time_t powerstate_last_time_us;
   int percent                    = 0;
   struct menu_state    *menu_st  = &menu_driver_state;
   enum frontend_powerstate state = FRONTEND_POWERSTATE_NONE;

   /* Trigger an update, if required */
   if (   menu_st->current_time_us - powerstate_last_time_us >=
          POWERSTATE_CHECK_INTERVAL
       || powerstate_last_time_us == 0)
   {
      powerstate_last_time_us = menu_st->current_time_us;
      task_push_get_powerstate();
   }

   /* Get last recorded state */
   state                       = get_last_powerstate(&percent);

   /* Populate gfx_display_ctx_powerstate_t */
   powerstate->battery_enabled = (state != FRONTEND_POWERSTATE_NONE) &&
                                 (state != FRONTEND_POWERSTATE_NO_SOURCE);
   powerstate->percent         = 0;
   powerstate->charging        = false;

   if (powerstate->battery_enabled)
   {
      if (state == FRONTEND_POWERSTATE_CHARGING)
         powerstate->charging  = true;
      if (percent > 0)
         powerstate->percent   = (unsigned)percent;
   }
}

/* Display current (battery) power state */
size_t menu_display_powerstate(gfx_display_ctx_powerstate_t *powerstate,
      char *s, size_t len)
{
   menu_get_powerstate(powerstate);
   if (powerstate->battery_enabled)
      return snprintf(s, len, "%u%%", powerstate->percent);
   return 0;
}


/* Keep the mutable filename buffer off the stack for named entries. */
MENU_NOINLINE static size_t menu_title_from_path(char *s, size_t len,
      const char *path)
{
   char filename[NAME_MAX_LENGTH];
   strlcpy(filename, path, sizeof(filename));
   path_remove_extension(filename);
   return strlcpy(s, path_basename(filename), len);
}

/* Return the displayed byte count, including any partial final term. */
static size_t menu_search_append_terms(char *s, size_t len, size_t used,
      const menu_search_terms_t *search)
{
   size_t i;
   for (i = 0; i < search->size; i++)
   {
      /* Stop after a term that cannot fit: carrying its full length
       * into the next append would wrap len - used. Eight terms of
       * MENU_SEARCH_FILTER_MAX_LENGTH do not fit a title. */
      size_t tlen = search->term_bytes[i];

      if (used + 3 >= len)
         break;

      used += strlcpy_lit(s + used, " > ", len - used);

      if (used + tlen >= len)
      {
         used += utf8cpy(s + used, len - used, search->terms[i], len - used);
         break;
      }

      memcpy(s + used, search->terms[i], tlen + 1);
      used += tlen;
   }
   return used;
}

/* Sets title to what the name of the current menu should be. */
size_t menu_entries_get_title(char *s, size_t len)
{
   struct menu_state *menu_st = &menu_driver_state;
   menu_handle_t *menu        = menu_st->driver_data;
   const menu_rows_t *list    = menu_st->entries.list
      ? MENU_LIST_GET(menu_st->entries.list, 0)
      : NULL;
   /* The stack is there but empty until the first list is pushed: a
    * menu driver drawing its first frame before then has no title */
   menu_file_list_cbs_t *cbs  = (list && list->size)
      ? (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata
      : NULL;
   if (cbs && cbs->data.search && menu_settings_search_active())
   {
      size_t used;
      if (!s || !len)
         return 0;
      used = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS_TAB), len);
      if (used >= len)
         return len - 1;
      return menu_search_append_terms(s, len, used, cbs->data.search);
   }
   if (cbs && cbs->action_get_title)
   {
      const char *label       = list->list[list->size - 1].label;

      /* Show playlist entry instead of "Quick Menu" */
      if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR))
      {
         playlist_t *playlist  = playlist_get_cached();
         if (playlist)
         {
            const struct playlist_entry *entry = NULL;
            playlist_get_index(playlist, menu->rpl_entry_selection_ptr, &entry);

            if (entry)
            {
               if (entry->label && *entry->label)
                  return strlcpy(s, entry->label, len);
               return menu_title_from_path(s, len, entry->path);
            }
         }
      }
      else
      {
         const char *path      = NULL;
         unsigned menu_type    = 0;

         if (     string_is_equal(label, MENU_ENUM_LABEL_CONTENT_SETTINGS_STR)
               && !path_is_empty(RARCH_PATH_CONTENT))
            return menu_title_from_path(s, len, path_get(RARCH_PATH_CONTENT));

         if (list->size)
         {
            path               = list->list[list->size - 1].path;
            menu_type          = list->list[list->size - 1].type;
         }
         cbs->action_get_title(path, label, menu_type, s, len);
      }
   }
   return 0;
}

/* Used to close an active message box (help or info)
 * TODO/FIXME: The way that message boxes are handled
 * is complete garbage. generic_menu_iterate() and
 * message boxes in general need a total rewrite.
 * I consider this current 'close_messagebox' a hack,
 * but at least it prevents undefined/dangerous
 * behaviour... */
static void menu_input_pointer_close_messagebox(struct menu_state *menu_st)
{
   const menu_rows_t *list          = MENU_LIST_GET(menu_st->entries.list, 0);
   const char *label                = (list && list->size)
      ? list->list[list->size - 1].label : NULL;

#ifdef HAVE_AUDIOMIXER
   /* Determine whether this is a help or info
    * message box */
   if (list && list->size)
   {
      /* Play sound for closing the info box */
      settings_t *settings          = config_get_ptr();
      bool        audio_enable_menu = settings->bools.audio_enable_menu;
      bool audio_enable_menu_notice = settings->bools.audio_enable_menu_notice;
      if (audio_enable_menu && audio_enable_menu_notice)
         audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_NOTICE_BACK);
   }
#endif

   /* Pop stack, if required */
   if (menu_should_pop_stack(label))
   {
      size_t selection              = menu_st->selection_ptr;
      size_t new_selection          = selection;

      menu_entries_pop_stack(&new_selection, 0, 0);
      menu_st->selection_ptr        = selection;
   }
}

static float menu_input_get_dpi(
      menu_handle_t *menu,
      gfx_display_t *p_disp,
      unsigned video_dims)
{
   static unsigned last_video_dims   = 0;
   static float dpi                  = 0.0f;
   static bool dpi_cached            = false;

   /* Regardless of menu driver, need 'actual' screen DPI
    * Note: DPI is a fixed hardware property. To minimise performance
    * overheads we therefore only call video_context_driver_get_metrics()
    * on first run, or when the current video resolution changes */
   if (   (!dpi_cached)
       || (video_dims != last_video_dims))
   {
      gfx_ctx_metrics_t mets;
      /* Note: If video_context_driver_get_metrics() fails,
       * we don't know what happened to dpi - so ensure it
       * is reset to a sane value */

      mets.type         = DISPLAY_METRIC_DPI;
      mets.value        = &dpi;
      if (!video_context_driver_get_metrics(&mets))
#ifdef VITA
         dpi            = 220.0f;
#else
         dpi            = 0.0f;
#endif

      dpi_cached        = true;
      last_video_dims   = video_dims;
   }

   /* Without display metrics the gesture detector otherwise treats a
    * drag as a tap at its starting point. Use 96 DPI at 720p, scaled
    * to the pointer coordinate space. Keep the hardware cache intact. */
   if (dpi <= 0.0f)
   {
      if (menu_tiles_grid_active())
      {
         unsigned height = VIDEO_SCALE_H(video_dims);
         /* Use the short display edge in both orientations. A software
          * menu may keep its old framebuffer shape after rotation, so
          * convert to pointer units just as for reported DPI below. */
         float fallback = MIN(VIDEO_SCALE_W(video_dims), height) * (96.0f / 720.0f);
         if (height && menu->driver_ctx && menu->driver_ctx->set_texture
               && !menu_tiles_touch_active())
            fallback *= (float)VIDEO_SCALE_H(p_disp->framebuf_dims) / height;
         return fallback;
      }
#ifdef HAVE_PIX16
      /* Pix16 grows the framebuffer vertically in portrait. Use the
       * short edge so the same motion still counts as a drag on rotation. */
      if (menu->driver_ctx == &menu_ctx_pix16)
      {
         unsigned dims = p_disp->framebuf_dims;
         return MIN(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims)) * (96.0f / 720.0f);
      }
#endif
   }

   /* RGUI uses a framebuffer texture, which means we
    * operate in menu space, not screen space.
    * DPI in a traditional sense is therefore meaningless,
    * so generate a substitute value based upon framebuffer
    * dimensions */
   if (dpi > 0.0f)
   {
      bool menu_has_fb =
            menu->driver_ctx
         && menu->driver_ctx->set_texture;

      /* Read framebuffer info? */
      if (menu_has_fb && !menu_tiles_touch_active())
      {
         unsigned fb_height         = VIDEO_SCALE_H(p_disp->framebuf_dims);
         /* Rationale for current 'DPI' determination method:
          * - Divide screen height by DPI, to get number of vertical
          *   '1 inch' squares
          * - Divide RGUI framebuffer height by number of vertical
          *   '1 inch' squares to get number of menu space pixels
          *   per inch
          * This is crude, but should be sufficient... */
         return ((float)fb_height / (float)VIDEO_SCALE_H(video_dims)) * dpi;
      }
   }

   return dpi;
}

MENU_NOINLINE static bool input_event_osk_show_symbol_pages(
      menu_handle_t *menu)
{
#if defined(HAVE_LANGEXTRA)
#if defined(HAVE_RGUI)
   bool menu_has_fb      = (menu &&
         menu->driver_ctx &&
         menu->driver_ctx->set_texture);
   unsigned language     = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE);
   return    (!menu_has_fb)
          || ((language == RETRO_LANGUAGE_JAPANESE)
          ||  (language == RETRO_LANGUAGE_KOREAN)
          ||  (language == RETRO_LANGUAGE_CHINESE_SIMPLIFIED)
          ||  (language == RETRO_LANGUAGE_CHINESE_TRADITIONAL));
#else  /* HAVE_RGUI */
   return true;
#endif /* HAVE_RGUI */
#else  /* HAVE_LANGEXTRA */
   return false;
#endif /* HAVE_LANGEXTRA */
}

static void menu_driver_list_free(
      const menu_ctx_driver_t *menu_driver_ctx,
      menu_ctx_list_t *list)
{
   if (menu_driver_ctx)
      if (menu_driver_ctx->list_free)
         menu_driver_ctx->list_free(
               list->list, list->idx, list->list_size);

   if (list->list)
   {
      menu_rows_free_userdata  (list->list, list->idx);
      menu_rows_free_actiondata(list->list, list->idx);
   }
}

static void menu_list_free_list(
      const menu_ctx_driver_t *menu_driver_ctx,
      menu_rows_t *list)
{
   unsigned i;

   for (i = 0; i < list->size; i++)
   {
      menu_ctx_list_t list_info;

      list_info.list      = list;
      list_info.idx       = i;
      list_info.list_size = list->size;

      menu_driver_list_free(menu_driver_ctx, &list_info);
   }

   menu_rows_deinitialize(list);
}

static void menu_list_pop_stack(const menu_ctx_driver_t *menu_driver_ctx,
      void *menu_userdata, menu_list_t *list,
      size_t idx, size_t *directory_ptr)
{
   menu_rows_t *menu_list = MENU_LIST_GET(list, (unsigned)idx);

   if (menu_list)
   {
      bool leaving_session_picker =
            filebrowser_get_type() == FILEBROWSER_SELECT_FILE_SESSION
         && menu_list->size > 1
         && string_is_equal(menu_list->list[menu_list->size - 1].label,
               MENU_ENUM_LABEL_SESSION_ADD_ROM_STR)
         && string_is_equal(menu_list->list[menu_list->size - 2].label,
               MENU_ENUM_LABEL_DEFERRED_SESSION_SETUP_STR);
      if (menu_list->size != 0)
      {
         menu_ctx_list_t list_info;

         list_info.list      = menu_list;
         list_info.idx       = menu_list->size - 1;
         list_info.list_size = menu_list->size - 1;

         menu_driver_list_free(menu_driver_ctx, &list_info);
      }

      menu_rows_pop(menu_list, directory_ptr);
      if (leaving_session_picker)
         filebrowser_clear_type();
      if (  menu_driver_ctx &&
            menu_driver_ctx->list_set_selection)
         menu_driver_ctx->list_set_selection(menu_userdata,
               menu_list);
   }
}

static int menu_list_flush_stack_type(const char *needle, const char *label,
      unsigned type, unsigned final_type)
{
   return needle ? !string_is_equal(needle, label) : (type != final_type);
}

static void menu_list_flush_stack(
      const menu_ctx_driver_t *menu_driver_ctx,
      void *menu_userdata, struct menu_state *menu_st,
      menu_list_t *list,
      size_t idx, const char *needle, unsigned final_type)
{
   const char *label           = NULL;
   unsigned type               = 0;
   menu_rows_t *menu_list      = MENU_LIST_GET(list, (unsigned)idx);

   menu_st->flags             |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   menu_contentless_cores_flush_runtime();

   if (menu_list && menu_list->size)
   {
      label     = menu_list->list[menu_list->size - 1].label;
      type      = menu_list->list[menu_list->size - 1].type;
   }

   while (menu_list_flush_stack_type(
            needle, label, type, final_type) != 0)
   {
      size_t new_selection_ptr = menu_st->selection_ptr;
      bool wont_pop_stack      = (MENU_LIST_GET_STACK_SIZE(list, idx) <= 1);
      if (wont_pop_stack)
         break;

      if (menu_driver_ctx->list_cache)
         menu_driver_ctx->list_cache(menu_userdata,
               MENU_LIST_PLAIN, 0);

      menu_list_pop_stack(menu_driver_ctx,
            menu_userdata,
            list, idx, &new_selection_ptr);

      menu_st->flags          |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;

      menu_st->selection_ptr   = new_selection_ptr;
      menu_list                = MENU_LIST_GET(list, (unsigned)idx);

      if (menu_list && menu_list->size)
      {
         label     = menu_list->list[menu_list->size - 1].label;
         type      = menu_list->list[menu_list->size - 1].type;
      }
   }
}

static void menu_list_free(const menu_ctx_driver_t *menu_driver_ctx,
      menu_list_t *menu_list)
{
   if (!menu_list)
      return;

   menu_list_free_list(menu_driver_ctx, menu_list->menu_stack[0]);
   menu_list_free_list(menu_driver_ctx, menu_list->selection_buf[0]);
   free(menu_list);
}

static menu_list_t *menu_list_new(void)
{
   /* The frontend has one stack and one selection buffer. Keep the
    * indexed views used by drivers alongside the rows they reference. */
   struct menu_list_storage
   {
      menu_list_t view;
      menu_rows_t *stack_ptr;
      menu_rows_t *selection_ptr;
      menu_rows_t stack;
      menu_rows_t selection;
   };
   struct menu_list_storage *storage = (struct menu_list_storage*)
         calloc(1, sizeof(*storage));
   if (!storage)
      return NULL;
   storage->stack.actiondata_free     = menu_entries_cbs_free;
   storage->selection.actiondata_free = menu_entries_cbs_free;
   storage->stack_ptr                 = &storage->stack;
   storage->selection_ptr             = &storage->selection;
   storage->view.menu_stack           = &storage->stack_ptr;
   storage->view.selection_buf        = &storage->selection_ptr;
   storage->view.menu_stack_size      = 1;
   storage->view.selection_buf_size   = 1;
   return &storage->view;
}

static int menu_input_key_bind_set_mode_common(struct menu_state *menu_st,
      struct menu_bind_state *binds, enum menu_input_binds_ctl_state state,
      rarch_setting_t  *setting, settings_t *settings)
{
   switch (state)
   {
      case MENU_INPUT_BINDS_CTL_BIND_SINGLE:
         {
            unsigned bind_type;
            menu_displaylist_info_t info;
            menu_list_t *menu_list   = menu_st->entries.list;
            menu_rows_t *menu_stack  = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;
            size_t selection         = menu_st->selection_ptr;

            menu_displaylist_info_init(&info);

            bind_type                = setting->detail.bind_type;

            binds->order             = 0;
            binds->begin             = bind_type;
            binds->last              = bind_type;
            binds->out_user          = setting->index_offset;
            binds->out_id            = bind_type - MENU_SETTINGS_BIND_BEGIN;
            binds->buffer            = *input_config_bind(
                  binds->out_user, binds->out_id);
            binds->user              = setting->index_offset;

            info.list                = menu_stack;
            info.type                = MENU_SETTINGS_CUSTOM_BIND_KEYBOARD;
            info.directory_ptr       = selection;
            info.enum_idx            = MENU_ENUM_LABEL_CUSTOM_BIND;
            info.label               = strdup(MENU_ENUM_LABEL_CUSTOM_BIND_STR);
            if (menu_displaylist_ctl(DISPLAYLIST_INFO, &info, settings))
               menu_displaylist_process(&info);
            menu_displaylist_info_free(&info);
         }
         break;
      case MENU_INPUT_BINDS_CTL_BIND_ALL:
         {
            menu_displaylist_info_t info;
            menu_list_t *menu_list   = menu_st->entries.list;
            menu_rows_t *menu_stack  = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;
            size_t selection         = menu_st->selection_ptr;

            menu_displaylist_info_init(&info);

            binds->order             = 0;
            binds->begin             = MENU_SETTINGS_BIND_BEGIN
                  + input_config_bind_order[0];
            binds->last              = MENU_SETTINGS_BIND_LAST;
            binds->out_user          = setting->index_offset;
            binds->out_id            = input_config_bind_order[0];
            binds->buffer            = *input_config_bind(
                  binds->out_user, binds->out_id);
            /* whose binds these are: the keyboard's capture asks for
             * the next one by user and number */
            binds->user              = setting->index_offset;

            info.list                = menu_stack;
            info.type                = MENU_SETTINGS_CUSTOM_BIND_KEYBOARD;
            info.directory_ptr       = selection;
            info.enum_idx            = MENU_ENUM_LABEL_CUSTOM_BIND_ALL;
            info.label               = strdup(MENU_ENUM_LABEL_CUSTOM_BIND_ALL_STR);
            if (menu_displaylist_ctl(DISPLAYLIST_INFO, &info, settings))
               menu_displaylist_process(&info);
            menu_displaylist_info_free(&info);
         }
         break;
      default:
      case MENU_INPUT_BINDS_CTL_BIND_NONE:
         break;
   }

   return 0;
}

/* Whether the control being bound is L2 or R2. */
static bool menu_bind_is_trigger(const struct menu_bind_state *state)
{
   unsigned id = state->begin - MENU_SETTINGS_BIND_BEGIN;
   return id == RETRO_DEVICE_ID_JOYPAD_L2 || id == RETRO_DEVICE_ID_JOYPAD_R2;
}

/* The lowest bit of @now not in @before (NULL: none), or @count bits
 * past the end for none. */
static unsigned menu_bind_first_bit(const uint32_t *now,
      const uint32_t *before, unsigned words)
{
   unsigned w;
   for (w = 0; w < words; w++)
   {
      uint32_t bits = before ? (now[w] & ~before[w]) : now[w];
      if (bits)
      {
         unsigned b = w * 32;
         while (!(bits & 1))
         {
            bits >>= 1;
            b++;
         }
         return b;
      }
   }
   return words * 32;
}

static bool menu_bind_find_key_or_mouse(
      const struct menu_bind_state_frame *n,
      const struct menu_bind_state_frame *o,
      struct retro_keybind *output)
{
   unsigned b;
   b = menu_bind_first_bit(n->keys, o ? o->keys : NULL, ARRAY_SIZE(n->keys));
   if (b < RETROK_LAST)
   {
      RETRO_KEYBIND_SET_KEY(output, (enum retro_key)b);
      return true;
   }

   for (b = 0; b < MENU_MAX_MBUTTONS; b++)
   {
      bool found = BIT32_GET(n->mouse_buttons, b)
            && (!o || !BIT32_GET(o->mouse_buttons, b));

      if (!found)
         continue;

      switch (b)
      {
         case RETRO_DEVICE_ID_MOUSE_LEFT:
         case RETRO_DEVICE_ID_MOUSE_RIGHT:
         case RETRO_DEVICE_ID_MOUSE_MIDDLE:
         case RETRO_DEVICE_ID_MOUSE_BUTTON_4:
         case RETRO_DEVICE_ID_MOUSE_BUTTON_5:
         case RETRO_DEVICE_ID_MOUSE_WHEELUP:
         case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
         case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP:
         case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN:
            RETRO_KEYBIND_SET_MBUTTON(output, b);
            return true;
      }
   }

   return false;
}

static bool menu_input_key_bind_poll_find_hold_pad(
      struct menu_bind_state *new_state,
      struct retro_keybind *output,
      unsigned p)
{
   unsigned a, b, h;
   const struct menu_bind_state_port *n =
      &new_state->state[new_state->now].ports[p];

   if (p == new_state->port && menu_bind_find_key_or_mouse(
            &new_state->state[new_state->now], NULL, output))
   {
      new_state->from_keys = true;
      return true;
   }

   b = menu_bind_first_bit(n->buttons.data, NULL,
         ARRAY_SIZE(n->buttons.data));
   if (b < MENU_MAX_BUTTONS)
   {
      /* L2 and R2: a trigger that is a button and an axis is bound
       * to its axis, which is analog */
      if (menu_bind_is_trigger(new_state))
      {
         uint32_t joyaxis = menu_bind_trigger_axis(n->axes,
               new_state->axis_state[p].rested_axes, MENU_MAX_AXES);
         if (joyaxis != AXIS_NONE)
         {
            output->joyaxis = joyaxis;
            output->joykey  = NO_BTN;
            return true;
         }
      }

      output->joykey = b;
      output->joyaxis = AXIS_NONE;
      return true;
   }

   /* Axes are a bit tricky ... */
   for (a = 0; a < MENU_MAX_AXES; a++)
   {
      if (     abs(n->axes[a]) >= 20000
            && n->axes[a] != new_state->axis_state[p].rested_axes[a])
      {
         /* Take care of case where axis rests on +/- 0x7fff
          * (e.g. 360 controller on Linux) */
         output->joyaxis = n->axes[a] > 0 ? AXIS_POS(a) : AXIS_NEG(a);
         output->joykey = NO_BTN;
         return true;
      }
   }

   for (h = 0; h < MENU_MAX_HATS; h++)
   {
      uint16_t      trigged = n->hats[h];
      uint16_t sane_trigger = 0;

      if (trigged & HAT_UP_MASK)
         sane_trigger = HAT_UP_MASK;
      else if (trigged & HAT_DOWN_MASK)
         sane_trigger = HAT_DOWN_MASK;
      else if (trigged & HAT_LEFT_MASK)
         sane_trigger = HAT_LEFT_MASK;
      else if (trigged & HAT_RIGHT_MASK)
         sane_trigger = HAT_RIGHT_MASK;

      if (sane_trigger)
      {
         output->joykey  = HAT_MAP(h, sane_trigger);
         output->joyaxis = AXIS_NONE;
         return true;
      }
   }

   return false;
}

static bool menu_input_key_bind_poll_find_hold(
      struct menu_bind_state *new_state,
      struct retro_keybind *output)
{
   if (new_state)
   {
      unsigned i;

      /* only the slots polled can have anything held */
      for (i = 0; i < MAX_USERS; i++)
      {
         if (     (i == new_state->port || ((new_state->listen >> i) & 1))
               && menu_input_key_bind_poll_find_hold_pad(new_state, output, i))
         {
            new_state->from = i;
            return true;
         }
      }
   }

   return false;
}

static bool menu_input_key_bind_poll_find_trigger_pad(
      struct menu_bind_state *new_state,
      struct retro_keybind *output,
      unsigned p)
{
   unsigned a, b, h;
   const struct menu_bind_state_port *n =
      &new_state->state[new_state->now].ports[p];
   const struct menu_bind_state_port *o =
      &new_state->state[!new_state->now].ports[p];

   if (p == new_state->port && menu_bind_find_key_or_mouse(
            &new_state->state[new_state->now],
            &new_state->state[!new_state->now], output))
   {
      new_state->from_keys = true;
      return true;
   }

   b = menu_bind_first_bit(n->buttons.data, o->buttons.data,
         ARRAY_SIZE(n->buttons.data));
   if (b < MENU_MAX_BUTTONS)
   {
      /* L2 and R2: a trigger that is a button and an axis is bound
       * to its axis, which is analog */
      if (menu_bind_is_trigger(new_state))
      {
         uint32_t joyaxis = menu_bind_trigger_axis(n->axes,
               new_state->axis_state[p].rested_axes, MENU_MAX_AXES);
         if (joyaxis != AXIS_NONE)
         {
            unsigned axis   = (AXIS_NEG_GET(joyaxis) < MENU_MAX_AXES)
               ? AXIS_NEG_GET(joyaxis) : AXIS_POS_GET(joyaxis);
            output->joyaxis = joyaxis;
            output->joykey  = NO_BTN;
            /* the rest of this pull is not the next bind's press */
            new_state->axis_state[p].trigger_pulled |= (1U << axis);
            return true;
         }
      }

      output->joykey = b;
      output->joyaxis = AXIS_NONE;
      return true;
   }

   /* Axes are a bit tricky ... */
   for (a = 0; a < MENU_MAX_AXES; a++)
   {
      int locked_distance = abs(n->axes[a] -
            new_state->axis_state[p].locked_axes[a]);
      int rested_distance = abs(n->axes[a] -
            new_state->axis_state[p].rested_axes[a]);

      /* a trigger bound at the start of its pull: nothing more of
       * that pull, until it is back at rest */
      if (new_state->axis_state[p].trigger_pulled & (1U << a))
      {
         if (rested_distance < MENU_BIND_TRIGGER_MOVED)
            new_state->axis_state[p].trigger_pulled &= ~(1U << a);
         continue;
      }

      if (     (abs(n->axes[a]) >= 20000)
            && (locked_distance >= 20000)
            && (rested_distance >= 20000))
      {
         /* Take care of case where axis rests on +/- 0x7fff
          * (e.g. 360 controller on Linux) */
         output->joyaxis = (n->axes[a] > 0) ? AXIS_POS(a) : AXIS_NEG(a);
         output->joykey  = NO_BTN;

         /* Lock the current axis */
         new_state->axis_state[p].locked_axes[a] = n->axes[a] > 0
               ? 0x7fff : -0x7fff;
         return true;
      }

      if (locked_distance >= 20000) /* Unlock the axis. */
         new_state->axis_state[p].locked_axes[a] = 0;
   }

   for (h = 0; h < MENU_MAX_HATS; h++)
   {
      uint16_t      trigged = n->hats[h] & (~o->hats[h]);
      uint16_t sane_trigger = 0;

      if (trigged & HAT_UP_MASK)
         sane_trigger = HAT_UP_MASK;
      else if (trigged & HAT_DOWN_MASK)
         sane_trigger = HAT_DOWN_MASK;
      else if (trigged & HAT_LEFT_MASK)
         sane_trigger = HAT_LEFT_MASK;
      else if (trigged & HAT_RIGHT_MASK)
         sane_trigger = HAT_RIGHT_MASK;

      if (sane_trigger)
      {
         output->joykey = HAT_MAP(h, sane_trigger);
         output->joyaxis = AXIS_NONE;
         return true;
      }
   }

   return false;
}

static bool menu_input_key_bind_poll_find_trigger(
      struct menu_bind_state *new_state,
      struct retro_keybind *output)
{
   if (new_state)
   {
      unsigned i;

      /* only the slots polled can have anything pressed */
      for (i = 0; i < MAX_USERS; i++)
      {
         if (     (i == new_state->port || ((new_state->listen >> i) & 1))
               && menu_input_key_bind_poll_find_trigger_pad(
                  new_state, output, i))
         {
            new_state->from = i;
            return true;
         }
      }
   }

   return false;
}


/* Where each of the controller's axes rests, read as the capture of a
 * bind starts. */
static void menu_input_key_bind_poll_bind_get_rested_axes(
      struct menu_bind_state *state)
{
   unsigned s;
   input_driver_capture_pad(state->port, false,
         NULL, 0,
         state->axis_state[state->port].rested_axes, MENU_MAX_AXES,
         NULL, 0);
   for (s = 0; s < MAX_USERS; s++)
      if ((state->listen >> s) & 1)
         input_driver_capture_pad(s, false, NULL, 0,
               state->axis_state[s].rested_axes, MENU_MAX_AXES, NULL, 0);
}

MENU_NOINLINE static void input_event_osk_iterate(void *osk_grid, enum osk_type osk_idx)
{
#ifndef HAVE_LANGEXTRA
   /* If HAVE_LANGEXTRA is not defined, define some ASCII-friendly pages. */
   static const char *uppercase_grid[] = {
      "Copy","Paste","3","4","5","6","7","8","9","0","Bksp",
      "Q","W","E","R","T","Y","U","I","O","P","Enter",
      "A","S","D","F","G","H","J","K","L","+","Lower",
      "Z","X","C","V","B","N","M"," ","_","/","Next"};
   static const char *lowercase_grid[] = {
      "1","2","3","4","5","6","7","8","9","0","Bksp",
      "q","w","e","r","t","y","u","i","o","p","Enter",
      "a","s","d","f","g","h","j","k","l","@","Upper",
      "z","x","c","v","b","n","m"," ","-",".","Next"};
   static const char *symbols_page1_grid[] = {
      "1","2","3","4","5","6","7","8","9","0","Bksp",
      "!","\"","#","$","%","&","'","*","(",")","Enter",
      "+",",","-","~","/",":",";","=","<",">","Lower",
      "?","@","[","\\","]","^","_","|","{","}","Next"};
#endif
   switch (osk_idx)
   {
#ifdef HAVE_LANGEXTRA
      case OSK_HIRAGANA_PAGE1:
         memcpy(osk_grid,
               hiragana_page1_grid,
               sizeof(hiragana_page1_grid));
         break;
      case OSK_HIRAGANA_PAGE2:
         memcpy(osk_grid,
               hiragana_page2_grid,
               sizeof(hiragana_page2_grid));
         break;
      case OSK_KATAKANA_PAGE1:
         memcpy(osk_grid,
               katakana_page1_grid,
               sizeof(katakana_page1_grid));
         break;
      case OSK_KATAKANA_PAGE2:
         memcpy(osk_grid,
               katakana_page2_grid,
               sizeof(katakana_page2_grid));
         break;
      case OSK_KOREAN_PAGE1:
         memcpy(osk_grid,
               korean_page1_grid,
               sizeof(korean_page1_grid));
         break;
      case OSK_CHINESE_INDEX:
         input_osk_chinese_grid((char**)osk_grid, osk_idx);
         break;
#endif
      case OSK_SYMBOLS_PAGE1:
         memcpy(osk_grid,
               symbols_page1_grid,
               sizeof(uppercase_grid));
         break;
      case OSK_UPPERCASE_LATIN:
         memcpy(osk_grid,
               uppercase_grid,
               sizeof(uppercase_grid));
         break;
      case OSK_LOWERCASE_LATIN:
      default:
#ifdef HAVE_LANGEXTRA
         /* the Chinese pages of characters: laid out from the table */
         if (osk_idx > OSK_CHINESE_INDEX && osk_idx < OSK_TYPE_LAST)
         {
            input_osk_chinese_grid((char**)osk_grid, osk_idx);
            break;
         }
#endif
         memcpy(osk_grid,
               lowercase_grid,
               sizeof(lowercase_grid));
         break;
   }
}

/* The mouse has not been seen to move yet. */
#define MENU_MOUSE_POS_NONE VIDEO_POS_PACK(-0x7fff, -0x7fff)

/* A window point in a framebuffer menu's own pixels, clamped: RGUI
 * uses a framebuffer texture + custom viewports, which means we have to
 * convert from screen space to menu space. */
static void menu_input_fb_point(const gfx_display_t *p_disp,
      const struct video_viewport *vp, float wx, float wy,
      int *x, int *y)
{
   unsigned fb_width  = VIDEO_SCALE_W(p_disp->framebuf_dims);
   unsigned fb_height = VIDEO_SCALE_H(p_disp->framebuf_dims);

   *x = (int16_t)(((wx - (float)VIDEO_POS_X(vp->pos))
            / (float)VIDEO_SCALE_W(vp->dims)) * (float)fb_width);
   if (*x < 0)
      *x = 0;
   else if (*x >= (int)fb_width)
      *x = (fb_width - 1);

   *y = (int16_t)(((wy - (float)VIDEO_POS_Y(vp->pos))
            / (float)VIDEO_SCALE_H(vp->dims)) * (float)fb_height);
   if (*y < 0)
      *y = 0;
   else if (*y >= (int)fb_height)
      *y = (fb_height - 1);
}

/* A point in the UI's coordinates to RGUI's framebuffer while views are
 * presented: the driver fits that to the UI, while the viewport it
 * reports is the whole window. False, with nothing written, when the
 * fit is empty. */
static bool menu_input_views_fb_point(const gfx_display_t *p_disp,
      const video_views_layout_t *layout, float ui_x, float ui_y,
      int *x, int *y)
{
   struct video_viewport vp = {0};

   /* Drivers keep the aspect once content has loaded. A window that
    * shows no screen has no ui_dims: the UI is the whole window. */
   vp.full_dims             = layout->num_placements
      ? layout->ui_dims : video_driver_get_output_dims();
   video_driver_update_viewport(&vp, false, true, true);

   if (!VIDEO_SCALE_W(vp.dims) || !VIDEO_SCALE_H(vp.dims))
      return false;
   menu_input_fb_point(p_disp, &vp, ui_x, ui_y, x, y);
   return true;
}

/* A window point to where the menu has it while views are presented. */
static void menu_input_views_point(
      gfx_display_t *p_disp,
      const video_views_layout_t *layout,
      bool menu_has_fb,
      int *x, int *y)
{
   int ui_x, ui_y;

   video_views_ui_point(layout, *x, *y, &ui_x, &ui_y);

   if (     !menu_has_fb
         || !menu_input_views_fb_point(p_disp, layout,
               (float)ui_x, (float)ui_y, x, y))
   {
      *x = ui_x;
      *y = ui_y;
   }
}

/* A point in the menu's own window, which its UI layer of @width x
 * @height fills, to RGUI's framebuffer as the driver fits it there */
static void menu_input_window_fb_point(const gfx_display_t *p_disp,
      unsigned width, unsigned height, int *x, int *y)
{
   struct video_viewport vp = {0};
   vp.full_dims             = VIDEO_SCALE_PACK(width, height);
   video_driver_update_viewport(&vp, false, true, true);
   if (VIDEO_SCALE_W(vp.dims) && VIDEO_SCALE_H(vp.dims))
      menu_input_fb_point(p_disp, &vp, (float)*x, (float)*y, x, y);
}

#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
static unsigned media_mouse_position(unsigned pos, bool down);
#endif

MENU_NOINLINE static void menu_input_get_mouse_hw_state(
      gfx_display_t *p_disp,
      menu_handle_t *menu,
      bool mouse_poll_paused,
      bool menu_mouse_enable,
      bool input_overlay_enable,
      bool overlay_active,
      menu_input_pointer_hw_state_t *hw_state)
{
   struct menu_state *menu_st      = &menu_driver_state;
   /* where the mouse last was: one word, one compare */
   static uint32_t last_pos        = MENU_MOUSE_POS_NONE;
   static unsigned ignored_buttons = 0;
   uint32_t now_pos                = 0;
   int x                           = 0;
   int y                           = 0;
   bool ignore_position            = false;
   bool is_select_pressed          = false;
   bool is_cancel_pressed          = false;
   static bool last_select_pressed = false;
   static bool last_cancel_pressed = false;
   bool menu_has_fb                =
      (menu &&
       menu->driver_ctx &&
       menu->driver_ctx->set_texture);
   const input_pointer_view_t *view = input_driver_pointer_view();
   bool state_inited               = (view->flags & INPUT_PTR_VIEW_VALID) != 0;
   const video_views_layout_t *layout = video_driver_get_views_layout();
#ifdef HAVE_OVERLAY
   /* Menu pointer controls are ignored when overlays are enabled. */
   if (overlay_active)
      menu_mouse_enable            = false;
#endif

   /* Ignore initial mouse position also after reinit */
   if (menu_st->input_pointer_hw_state.flags & MENU_INP_PTR_FLG_RESET)
   {
      menu_st->input_pointer_hw_state.flags &= ~MENU_INP_PTR_FLG_RESET;
      last_pos = MENU_MOUSE_POS_NONE;
   }

   /* Easiest to set inactive by default, and toggle
    * when input is detected */
   hw_state->pos                   = 0;
   hw_state->flags                 = 0;

   if (!menu_mouse_enable)
   {
      /* 'hw_state->flags' has just been zeroed, but the button
       * edge detectors below are not reached on this path. Reset
       * them to match, otherwise they retain the state from the
       * last enabled frame and report a spurious change - and so
       * a spurious MENU_INP_PTR_FLG_ACTIVE - once mouse input is
       * re-enabled (e.g. when an overlay is dismissed) */
      last_select_pressed = false;
      last_cancel_pressed = false;
      return;
   }

   /* X/Y position */
   if (state_inited)
   {
      now_pos = view->mouse_pos;
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
      now_pos = media_mouse_position(now_pos, (view->flags & INPUT_PTR_VIEW_MOUSE_LEFT) != 0);
#endif
      x       = VIDEO_POS_X(now_pos);
      y       = VIDEO_POS_Y(now_pos);
      /* Rebase after a polling gap. Motion while disabled must
       * not take focus from the current input device. */
      if (!mouse_poll_paused && now_pos != last_pos)
         hw_state->flags |= MENU_INP_PTR_FLG_ACTIVE;
   }

   /* Start reading mouse position after moving it once */
   if (last_pos == MENU_MOUSE_POS_NONE)
      ignore_position = true;

   last_pos                        = now_pos;

   /* Keep offscreen mouse positions out of Tiles. Framebuffer mapping
    * would otherwise clamp them onto a live corner of the grid. */
   if (menu_has_fb && menu_tiles_grid_active() &&
         ((unsigned)x >= VIDEO_SCALE_W(video_driver_get_output_dims()) ||
          (unsigned)y >= VIDEO_SCALE_H(video_driver_get_output_dims())))
      x = y = -1;
   else if (layout)
      menu_input_views_point(p_disp, layout, menu_has_fb, &x, &y);
   else if (menu_has_fb)
   {
      struct video_viewport vp     = {0};
      video_driver_get_viewport_info(&vp);
#if defined(RARCH_MOBILE) && defined(HAVE_PIX16)
      if (menu->driver_ctx == &menu_ctx_pix16 && vp.full_dims)
      {
         vp.pos  = 0;
         vp.dims = vp.full_dims;
      }
#endif
      menu_input_fb_point(p_disp, &vp, (float)x, (float)y, &x, &y);
   }
   hw_state->pos                   = VIDEO_POS_PACK(x, y);

   if (state_inited)
   {
      /* Select (LMB)
       * Note that releasing select also counts as activity */
      if (view->flags & INPUT_PTR_VIEW_MOUSE_LEFT)
         hw_state->flags |=  MENU_INP_PTR_FLG_PRESS_SELECT;

      /* Cancel (RMB)
       * Note that releasing cancel also counts as activity */
      if (view->flags & INPUT_PTR_VIEW_MOUSE_RIGHT)
         hw_state->flags |=  MENU_INP_PTR_FLG_PRESS_CANCEL;

      /* Up (mouse wheel up) */
      if (view->flags & INPUT_PTR_VIEW_WHEEL_UP)
         hw_state->flags |=  (MENU_INP_PTR_FLG_PRESS_UP
                            | MENU_INP_PTR_FLG_ACTIVE
                             );

      /* Down (mouse wheel down) */
      if (view->flags & INPUT_PTR_VIEW_WHEEL_DOWN)
         hw_state->flags |=  (MENU_INP_PTR_FLG_PRESS_DOWN
                            | MENU_INP_PTR_FLG_ACTIVE
                             );

      /* Left (mouse wheel horizontal left) */
      if (view->flags & INPUT_PTR_VIEW_HWHEEL_DOWN)
         hw_state->flags |=  (MENU_INP_PTR_FLG_PRESS_LEFT
                            | MENU_INP_PTR_FLG_ACTIVE
                             );

      /* Right (mouse wheel horizontal right) */
      if (view->flags & INPUT_PTR_VIEW_HWHEEL_UP)
         hw_state->flags |=  (MENU_INP_PTR_FLG_PRESS_RIGHT
                            | MENU_INP_PTR_FLG_ACTIVE
                             );
   }

   /* Filter held buttons before detecting activity so neither the
    * hold nor its release takes focus from touch. Motion and wheel
    * activity remain independent. */
   if (mouse_poll_paused)
   {
      ignored_buttons = MENU_INP_PTR_FLG_PRESS_SELECT | MENU_INP_PTR_FLG_PRESS_CANCEL;
      last_select_pressed = false;
      last_cancel_pressed = false;
   }
   ignored_buttons &= hw_state->flags;
   hw_state->flags &= ~ignored_buttons;

   is_select_pressed    = ((hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT) > 0);
   is_cancel_pressed    = ((hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) > 0);
   if (is_select_pressed || (is_select_pressed != last_select_pressed))
      hw_state->flags  |= MENU_INP_PTR_FLG_ACTIVE;
   if (is_cancel_pressed || (is_cancel_pressed != last_cancel_pressed))
      hw_state->flags  |= MENU_INP_PTR_FLG_ACTIVE;
   last_select_pressed  = (hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT) > 0;
   last_cancel_pressed  = (hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) > 0;

   if (ignore_position)
      hw_state->flags &= ~MENU_INP_PTR_FLG_ACTIVE;
}

/* Both contacts must use the same menu viewport and input scale. */
static uint32_t menu_input_touch_point(gfx_display_t *disp,
      const video_views_layout_t *layout, bool has_fb, unsigned window,
      unsigned width, unsigned height, unsigned scale, uint32_t pos)
{
   int x = ((VIDEO_POS_X(pos) + 0x7fff) * (int)width) / 0xFFFF;
   int y = ((VIDEO_POS_Y(pos) + 0x7fff) * (int)height) / 0xFFFF;
   x *= scale;
   y *= scale;
   if (layout)
      menu_input_views_point(disp, layout, has_fb, &x, &y);
   else if (window && has_fb)
      menu_input_window_fb_point(disp, width, height, &x, &y);
   return VIDEO_POS_PACK(x, y);
}

#ifdef HAVE_OVERLAY
static bool overlay_canvas_two_touches(void);
#endif

/* Report a second contact for Tiles or the overlay editor previews. */
MENU_NOINLINE static bool menu_input_get_touchscreen_hw_state(
      gfx_display_t *p_disp,
      menu_handle_t *menu,
      bool overlay_active,
      bool pointer_enabled,
      unsigned input_touch_scale,
      menu_input_pointer_hw_state_t *hw_state, uint32_t *second)
{
   unsigned fb_width, fb_height;
   uint32_t raw = 0;
   const input_pointer_view_t *view             = input_driver_pointer_view();
   bool state_inited                            = (view->flags & INPUT_PTR_VIEW_VALID) != 0;
   /* The menu's own window, which it fills: no views to map through */
   unsigned window                              =
         video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU);
   const video_views_layout_t *layout           = window
         ? NULL : video_driver_get_views_layout();
   /* Is a background texture set for the current menu driver?
    * Checks if the menu framebuffer is set.
    * This would usually only return true
    * for framebuffer-based menu drivers, like RGUI. */
   bool menu_has_fb                             =
         (menu && menu->driver_ctx && menu->driver_ctx->set_texture);
   bool tiles_touch                             = menu_tiles_grid_active();
   /* With views the window's point is mapped here: the pointer
    * device's is in the core's packed frame. */
   int pointer_device                           =
         (menu_has_fb && !layout && !window
#if defined(RARCH_MOBILE) && defined(HAVE_PIX16)
          && menu->driver_ctx != &menu_ctx_pix16
#endif
         ) ? RETRO_DEVICE_POINTER : RARCH_DEVICE_POINTER_SCREEN;
   static uint32_t last_pos                     = 0;
   uint32_t now_pos;
   static bool last_select_pressed              = false;
   static bool last_cancel_pressed              = false;

   /* Easiest to set inactive by default, and toggle
    * when input is detected */
   /* Touch screens don't have mouse wheels,
    * so up/down/left/right are always disabled */
   hw_state->flags  &= ~(MENU_INP_PTR_FLG_ACTIVE
                       | MENU_INP_PTR_FLG_PRESS_UP
                       | MENU_INP_PTR_FLG_PRESS_DOWN
                       | MENU_INP_PTR_FLG_PRESS_LEFT
                       | MENU_INP_PTR_FLG_PRESS_RIGHT
                        );

#ifdef HAVE_OVERLAY
   /* Menu pointer controls are ignored when overlays are enabled,
    * unless the menu has a window of its own: the overlay is the main
    * window's */
   if (overlay_active && !window)
      pointer_enabled   = false;
#endif

   /* If touchscreen is disabled, ignore all input */
   if (!pointer_enabled)
   {
      hw_state->pos     = 0;
      hw_state->flags  &= ~(MENU_INP_PTR_FLG_PRESS_SELECT
                          | MENU_INP_PTR_FLG_PRESS_CANCEL);
      /* Keep the edge detectors in step with the cleared flags,
       * otherwise they retain the state from the last enabled
       * frame and report a spurious change once touch input is
       * re-enabled (e.g. when an overlay is dismissed) */
      last_select_pressed = false;
      last_cancel_pressed = false;
      return false;
   }

   /* TODO/FIXME - this should only be used for framebuffer-based
    * menu drivers like RGUI. Touchscreen input as a whole should
    * NOT be dependent on this */
   fb_width             = VIDEO_SCALE_W(p_disp->framebuf_dims);
   fb_height            = VIDEO_SCALE_H(p_disp->framebuf_dims);
   /* Tiles can return before the list refreshes framebuf_dims on
    * rotation. Map both contacts to the current grid's UI layer on
    * every driver, preserving the pointer device and view mapping. */
   if (tiles_touch)
      menu_has_fb = false;
   if (window || (tiles_touch && !layout))
   {
      unsigned dims     = video_driver_get_ui_layer_dims(
            VIDEO_WINDOW_UI_MENU);
      fb_width          = VIDEO_SCALE_W(dims);
      fb_height         = VIDEO_SCALE_H(dims);
   }
   else if (layout)
   {
      /* The window: the canvas, unless that is offscreen. One that
       * shows no screen has neither. */
      unsigned dims     = layout->offscreen
         ? layout->ui_dims : layout->canvas_dims;
      if (!layout->num_placements)
         dims           = video_driver_get_output_dims();
      fb_width          = VIDEO_SCALE_W(dims);
      fb_height         = VIDEO_SCALE_H(dims);
   }

   if (state_inited)
      raw = pointer_device == RETRO_DEVICE_POINTER ? view->ptr_pos : view->scr_pos;
   hw_state->pos = menu_input_touch_point(p_disp, layout, menu_has_fb, window,
         fb_width, fb_height, input_touch_scale, raw);

   /* Whether it moved, both axes in one compare.
    * > An annoyance - we get different starting positions
    *   depending upon whether pointer_device is
    *   RETRO_DEVICE_POINTER or RARCH_DEVICE_POINTER_SCREEN,
    *   so different 'activity' checks are required to prevent
    *   false positives on first run */
   now_pos       = (pointer_device == RARCH_DEVICE_POINTER_SCREEN)
      ? hw_state->pos : raw;
   if (now_pos != last_pos)
      hw_state->flags |= MENU_INP_PTR_FLG_ACTIVE;
   last_pos      = now_pos;

   /* Select (touch screen contact)
    * Note that releasing select also counts as activity */
   if (state_inited)
   {
      if (view->flags & ((pointer_device == RETRO_DEVICE_POINTER)
               ? INPUT_PTR_VIEW_PTR_PRESSED : INPUT_PTR_VIEW_SCR_PRESSED))
         hw_state->flags |=  MENU_INP_PTR_FLG_PRESS_SELECT;
      else
         hw_state->flags &= ~MENU_INP_PTR_FLG_PRESS_SELECT;
   }

   {
      bool select_pressed = ((hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT) > 0);
      if (select_pressed || (select_pressed != last_select_pressed))
         hw_state->flags |= MENU_INP_PTR_FLG_ACTIVE;
      last_select_pressed = select_pressed;
   }

   /* Cancel (touch screen 'back' - don't know what is this, but whatever...)
    * Note that releasing cancel also counts as activity */
   if (state_inited)
   {
      if (view->flags & ((pointer_device == RETRO_DEVICE_POINTER)
               ? INPUT_PTR_VIEW_PTR_BACK : INPUT_PTR_VIEW_SCR_BACK))
         hw_state->flags |=  MENU_INP_PTR_FLG_PRESS_CANCEL;
      else
         hw_state->flags &= ~MENU_INP_PTR_FLG_PRESS_CANCEL;
   }

   {
      bool cancel_pressed = ((hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) > 0);
      if (cancel_pressed || (cancel_pressed != last_cancel_pressed))
         hw_state->flags |= MENU_INP_PTR_FLG_ACTIVE;
      last_cancel_pressed = cancel_pressed;
   }

   /* A second finger cancels the pending Tiles tap. Count contacts
    * on the same display as the first, before either finger lifts. */
   if ((hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT) && (tiles_touch
#ifdef HAVE_OVERLAY
         || overlay_canvas_two_touches()
#endif
         ))
   {
      uint32_t pos;
#ifdef HAVE_VIDEO_WINDOWS
      if (window)
      {
         bool down;
         uint32_t extra;
         if (!input_driver_window_touch(window, 1, &pos, &down) || !down)
            return false;
         if (input_driver_window_touch(window, 2, &extra, &down) && down)
            return true;
      }
      else
#endif
      {
         bool has_pos;
         if (!input_driver_additional_touch(pointer_device, &pos, &has_pos))
            return false;
         if (!has_pos)
            return true;
      }
      *second = menu_input_touch_point(p_disp, layout, menu_has_fb, window,
            fb_width, fb_height, input_touch_scale, pos);
      return true;
   }
   return false;
}

#ifdef HAVE_OPENXR
/* The laser drives the menu's pointer: since it last read on the menu
 * quad, no mouse or touch has moved. */
static bool menu_input_headset_drives = false;

/* The headset's laser on the menu quad, read as a mouse. The quad shows
 * the UI, where a framebuffer menu (RGUI) fills the viewport it is
 * fitted to. A press that leaves the quad is released where it left.
 * True while the laser is on the quad, and once more for that release. */
MENU_NOINLINE static bool menu_input_get_headset_hw_state(
      gfx_display_t *p_disp,
      menu_handle_t *menu,
      menu_input_pointer_hw_state_t *hw_state)
{
   float u, v;
   bool pressed, changed;
   static int16_t last_x        = -1;
   static int16_t last_y        = -1;
   static bool last_pressed     = false;
   static size_t last_selection = (size_t)-1;
   int x                        = 0;
   int y                        = 0;
   struct menu_state *menu_st   = &menu_driver_state;
   unsigned fb_width            = VIDEO_SCALE_W(p_disp->framebuf_dims);
   unsigned fb_height           = VIDEO_SCALE_H(p_disp->framebuf_dims);
   bool menu_has_fb             = menu && menu->driver_ctx
      && menu->driver_ctx->set_texture;

   hw_state->pos   = 0;
   hw_state->flags = 0;

   if (!input_openxr_menu_pointer(&u, &v, &pressed))
   {
      bool release = last_pressed;
      if (release)
      {
         hw_state->pos   = VIDEO_POS_PACK(last_x, last_y);
         hw_state->flags = MENU_INP_PTR_FLG_ACTIVE;
      }
      last_x         = -1;
      last_y         = -1;
      last_pressed   = false;
      last_selection = (size_t)-1;
      return release;
   }

   if (menu_has_fb)
   {
      const video_views_layout_t *layout = video_driver_get_views_layout();
      /* With views the quad is the UI, one eye's when that is drawn
       * per eye; without, the whole window. */
      if (layout)
      {
         /* A window that shows no screen has no ui_dims */
         unsigned ui_dims = layout->num_placements
            ? layout->ui_dims : video_driver_get_output_dims();
         menu_input_views_fb_point(p_disp, layout,
               u * (float)VIDEO_SCALE_W(ui_dims),
               v * (float)VIDEO_SCALE_H(ui_dims),
               &x, &y);
      }
      else
      {
         struct video_viewport vp = {0};
         video_driver_get_viewport_info(&vp);
         if (VIDEO_SCALE_W(vp.dims) && VIDEO_SCALE_H(vp.dims))
            menu_input_fb_point(p_disp, &vp,
                  u * (float)VIDEO_SCALE_W(vp.full_dims),
                  v * (float)VIDEO_SCALE_H(vp.full_dims),
                  &x, &y);
      }
   }
   else
   {
      x = (int16_t)(u * (float)fb_width);
      y = (int16_t)(v * (float)fb_height);
      if (fb_width && x >= (int)fb_width)
         x = (int)fb_width - 1;
      if (fb_height && y >= (int)fb_height)
         y = (int)fb_height - 1;
   }
   hw_state->pos = VIDEO_POS_PACK(x, y);

   changed = x != last_x || y != last_y
      || pressed != last_pressed;
   if (pressed)
      hw_state->flags |= MENU_INP_PTR_FLG_PRESS_SELECT;
   /* Active while pressed too, as the mouse is: menu_event() then
    * leaves the press to the pointer, so a click acts once, at
    * pointer-up. */
   if (changed || pressed)
      hw_state->flags |= MENU_INP_PTR_FLG_ACTIVE;
   if (changed || menu_st->selection_ptr != last_selection)
      RARCH_DBG("[Menu] Headset pointer x=%d y=%d pressed=%d selection=%u.\n",
            x, y, pressed ? 1 : 0,
            (unsigned)menu_st->selection_ptr);
   last_x         = x;
   last_y         = y;
   last_pressed   = pressed;
   last_selection = menu_st->selection_ptr;
   return true;
}
#endif

static void menu_entries_settings_deinit(struct menu_state *menu_st)
{
   menu_setting_free(menu_st->entries.list_settings);
   if (menu_st->entries.list_settings)
      free(menu_st->entries.list_settings);
   menu_st->entries.list_settings = NULL;
}

#if defined(_MSC_VER) && _MSC_VER == 1400 && defined(HAVE_GRIFFIN)
/* VC8 P2 hits C1001 at the playlist label assignment under /O2. */
#pragma optimize("", off)
#endif
static bool menu_driver_displaylist_push_internal(
      const char *path, const char *label,
      menu_displaylist_info_t *info,
      settings_t *settings)
{
   enum menu_displaylist_ctl_state tab = DISPLAYLIST_NONE;
   if (string_is_equal(label, MENU_ENUM_LABEL_MUSIC_TAB_STR))
      tab = DISPLAYLIST_MUSIC_HISTORY;
   else if (string_is_equal(label, MENU_ENUM_LABEL_VIDEO_TAB_STR))
      tab = DISPLAYLIST_VIDEO_HISTORY;
   else if (string_is_equal(label, MENU_ENUM_LABEL_IMAGES_TAB_STR))
      tab = DISPLAYLIST_IMAGES_HISTORY;
   else if (string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
      tab = DISPLAYLIST_DATABASE_PLAYLISTS;

   /* Build the owned strings once, after resolving tab overrides. */
   if (tab == DISPLAYLIST_DATABASE_PLAYLISTS && *settings->paths.directory_playlist)
      path = settings->paths.directory_playlist;
   if (path && *path)
      info->path = strdup(path);
   if (tab != DISPLAYLIST_NONE)
   {
      filebrowser_clear_type();
      info->type  = 42;
      info->exts  = strldup("lpl", sizeof("lpl"));
      info->label = strdup(MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);
      if (tab != DISPLAYLIST_DATABASE_PLAYLISTS)
         menu_entries_clear(info->list);
      else if (!*settings->paths.directory_playlist)
      {
         menu_entries_clear(info->list);
         info->flags |= MD_FLAG_NEED_REFRESH
                      | MD_FLAG_NEED_PUSH_NO_PLAYLIST_ENTRIES
                      | MD_FLAG_NEED_PUSH;
         return true;
      }
      return menu_displaylist_ctl(tab, info, settings);
   }
   if (label && *label)
      info->label = strdup(label);

   if (string_is_equal(label, MENU_ENUM_LABEL_HISTORY_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_HISTORY, info, settings);
   else if (string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_FAVORITES, info, settings);
   else if (string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_SETTINGS_ALL, info, settings);
#ifdef HAVE_CHEATS
   else if (string_is_equal(label, MENU_ENUM_LABEL_CHEAT_SEARCH_SETTINGS_STR))
      return menu_displaylist_ctl(DISPLAYLIST_CHEAT_SEARCH_SETTINGS_LIST, info, settings);
#endif
   else if (string_is_equal(label, MENU_ENUM_LABEL_ADD_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_SCAN_DIRECTORY_LIST, info, settings);
#if defined(HAVE_LIBRETRODB)
   else if (string_is_equal(label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_EXPLORE, info, settings);
#endif
   else if (string_is_equal(label, MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR))
      return menu_displaylist_ctl(DISPLAYLIST_CONTENTLESS_CORES, info, settings);
   else if (string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_TAB_STR))
      return menu_displaylist_ctl(string_is_equal(menu_driver_ident(), "ozone")
            ? DISPLAYLIST_NETPLAY_HUB : DISPLAYLIST_NETPLAY_ROOM_LIST, info, settings);
   else if (string_is_equal(label, MENU_ENUM_LABEL_HORIZONTAL_MENU_STR))
      return menu_displaylist_ctl(DISPLAYLIST_HORIZONTAL, info, settings);
   return false;
}
#if defined(_MSC_VER) && _MSC_VER == 1400 && defined(HAVE_GRIFFIN)
#pragma optimize("", on)
#endif

static bool menu_playlist_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

static bool menu_driver_displaylist_push(
      struct menu_state *menu_st,
      settings_t *settings,
      menu_rows_t *entry_list,
      menu_rows_t *entry_stack)
{
   menu_displaylist_info_t info;
   const char *path               = NULL;
   const char *label              = NULL;
   unsigned type                  = 0;
   bool ret                       = false;
   enum msg_hash_enums enum_idx   = MSG_UNKNOWN;
   menu_list_t *menu_list         = menu_st->entries.list;
   menu_rows_t *list              = menu_list
      ? MENU_LIST_GET(menu_list, 0) : NULL;
   menu_file_list_cbs_t *cbs      = NULL;

   menu_displaylist_info_init(&info);

   if (list && list->size)
   {
      cbs       = (menu_file_list_cbs_t*)
         list->list[list->size - 1].actiondata;
      path      = list->list[list->size - 1].path;
      label     = list->list[list->size - 1].label;
      type      = list->list[list->size - 1].type;

      info.directory_ptr = list->list[list->size - 1].directory_ptr;
   }

   if (cbs)
      enum_idx    = (enum msg_hash_enums)cbs->enum_idx;

   info.list      = entry_list;
   info.type      = type;
   info.enum_idx  = enum_idx;

   if (!info.list)
      goto error;

   if (menu_driver_displaylist_push_internal(path, label, &info, settings))
   {
      ret = menu_displaylist_process(&info);
      goto end;
   }

   /* push_internal is free to tear the menu down and build it again:
    * a driver switch, a language change or a video reinit all reach
    * RARCH_MENU_CTL_DEINIT, which menu_list_free()s every
    * menu_stack[i] before menu_list_new() allocates replacements. The
    * stack captured on entry is dangling in that case, so re-derive it
    * before reading an entry back out. Matches the re-fetch in
    * generic_menu_entry_action(). */
   menu_list = menu_st->entries.list;
   list      = menu_list ? MENU_LIST_GET(menu_list, 0) : NULL;

   cbs = (list && list->size)
      ? (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata
      : NULL;

   if (cbs && cbs->action_deferred_push)
      if (cbs->action_deferred_push(&info) != 0)
         goto error;

   ret = true;

end:
   menu_displaylist_info_free(&info);

   return ret;

error:
   menu_displaylist_info_free(&info);
   return false;
}

/* This sets up all the callback functions for a menu entry.
 *
 * OK     : When we press the 'OK' button on an entry.
 * Cancel : When we press the 'Cancel' button on an entry.
 * Scan   : When we press the 'Scan' button on an entry.
 * Start  : When we press the 'Start' button on an entry.
 * Select : When we press the 'Select' button on an entry.
 * Info   : When we press the 'Info' button on an entry.
 * Left   : when we press 'Left' on the D-pad while this entry is selected.
 * Right  : when we press 'Right' on the D-pad while this entry is selected.
 * Deferred push : When pressing an entry results in spawning a new list, it waits until the next
 * frame to push this onto the stack. This function callback will then be invoked.
 * Get value: Each entry has associated 'text', which we call the value. This function callback
 * lets us render that text.
 * Title: Each entry can have a custom 'title'.
 * Label: Each entry has a label name. This function callback lets us render that label text.
 * Sublabel: each entry has a sublabel, which consists of one or more lines of additional information.
 * This function callback lets us render that text.
 */
static uint32_t menu_label_index_hash(const char *s)
{
   uint32_t hash = 2166136261u;
   while (*s)
      hash = (hash ^ (uint8_t)*s++) * 16777619u;
   return hash;
}

int menu_label_index_find(menu_label_index_t *ix,
      const void *rows, size_t count,
      enum msg_hash_enums (*row_id)(const void *rows, size_t i),
      const char *label)
{
   size_t i, b, mask = ix->cap - 1;
   unsigned generation = msg_hash_get_generation();

   if (!label)
      return -1;

   /* Too many rows for the slots: the plain scan stays exact. */
   if (count > ix->cap / 2 || count > 0xFFFF)
   {
      for (i = 0; i < count; i++)
         if (string_is_equal(label, msg_hash_to_str(row_id(rows, i))))
            return (int)i;
      return -1;
   }

   if (ix->generation != generation)
   {
      memset(ix->buckets, 0, ix->cap * sizeof(*ix->buckets));
      for (i = 0; i < count; i++)
      {
         const char *s = msg_hash_to_str(row_id(rows, i));
         b = menu_label_index_hash(s) & mask;
         while (ix->buckets[b])
         {
            /* An equal string already holds the earlier row. */
            if (string_is_equal(s,
                     msg_hash_to_str(row_id(rows, ix->buckets[b] - 1))))
               break;
            b = (b + 1) & mask;
         }
         if (!ix->buckets[b])
            ix->buckets[b] = (uint16_t)(i + 1);
      }
      ix->generation = generation;
   }

   b = menu_label_index_hash(label) & mask;
   while (ix->buckets[b])
   {
      size_t row = ix->buckets[b] - 1;
      if (string_is_equal(label, msg_hash_to_str(row_id(rows, row))))
         return (int)row;
      b = (b + 1) & mask;
   }
   return -1;
}

static size_t menu_enum_index_bucket(enum msg_hash_enums id, size_t mask)
{
   /* Fibonacci hashing spreads the consecutive ids of a table. */
   return (size_t)(((uint32_t)id * 2654435769u) >> 16) & mask;
}

int menu_enum_index_find(menu_label_index_t *ix,
      const void *rows, size_t count,
      enum msg_hash_enums (*row_id)(const void *rows, size_t i),
      enum msg_hash_enums id)
{
   size_t i, b, mask = ix->cap - 1;

   if (count > ix->cap / 2 || count > 0xFFFF)
   {
      for (i = 0; i < count; i++)
         if (row_id(rows, i) == id)
            return (int)i;
      return -1;
   }

   if (!ix->generation)
   {
      memset(ix->buckets, 0, ix->cap * sizeof(*ix->buckets));
      for (i = 0; i < count; i++)
      {
         enum msg_hash_enums row = row_id(rows, i);
         b = menu_enum_index_bucket(row, mask);
         while (ix->buckets[b])
         {
            /* The earlier row of an id keeps it. */
            if (row_id(rows, ix->buckets[b] - 1) == row)
               break;
            b = (b + 1) & mask;
         }
         if (!ix->buckets[b])
            ix->buckets[b] = (uint16_t)(i + 1);
      }
      ix->generation = 1;
   }

   b = menu_enum_index_bucket(id, mask);
   while (ix->buckets[b])
   {
      size_t row = ix->buckets[b] - 1;
      if (row_id(rows, row) == id)
         return (int)row;
      b = (b + 1) & mask;
   }
   return -1;
}

enum menu_cbs_cache_state
{
   MENU_CBS_CACHE_EMPTY,
   MENU_CBS_CACHE_PENDING,
   MENU_CBS_CACHE_READY
};

/* The last row bound, for the next one appended to the same list.
 * The binders read neither a row's path nor its index, so a row of
 * the same type, entry, setting and label as the row before it, under
 * the same menu, is bound the way that one was: a folder's rows are
 * nearly all alike; a playlist's rows are bound with no label (see
 * menu_cbs_init), so they are all alike. Main thread, as every bind
 * is. */
static struct
{
   const menu_rows_t *list;
   const menu_ctx_driver_t *driver;
   menu_file_list_cbs_t bound;
   /* One row per type and stem-length bucket under the same parent.
    * Indices survive row array growth and hint copy-on-write. */
   uint32_t stem_rows[16];
   uint16_t stem_valid;
   size_t idx;
   unsigned type;
   char menu_lbl[64];
   uint8_t menu_lbl_len;
   uint8_t parent;
   uint8_t state;
} menu_cbs_last;

static INLINE unsigned menu_cbs_file_slot(unsigned type, unsigned stem_len)
{
   return (stem_len + type * 6u) & 15u;
}

static bool menu_cbs_match(const menu_ctx_driver_t *menu_driver_ctx,
      const menu_rows_t *list, enum msg_hash_enums enum_idx,
      const rarch_setting_t *setting,
      const char *label, unsigned type, size_t idx)
{
   const menu_file_list_cbs_t *b = &menu_cbs_last.bound;
   if (     menu_cbs_last.list     != list
         || menu_cbs_last.idx + 1  != idx
         || menu_cbs_last.driver   != menu_driver_ctx
         || menu_cbs_last.type     != type
         || b->enum_idx            != enum_idx
         || b->setting             != setting
         || (   enum_idx != MENU_ENUM_LABEL_PLAYLIST_ENTRY
             && list->list[idx - 1].label != label
             && (   !list->list[idx - 1].label
                 || strcmp(list->list[idx - 1].label, label))))
      return false;
   return true;
}

/* Browser rows with matching stem lengths and badges can share bindings
 * like playlist entries and unchecked options.
 * Check before taking a pool block, without advancing the cache on
 * allocation failure. Callers pass no explicit setting. */
static menu_file_list_cbs_t *menu_cbs_shared_row(
      const struct menu_state *menu_st, const menu_rows_t *stack,
      const menu_rows_t *list, const char *label,
      enum msg_hash_enums enum_idx, unsigned type, unsigned stem_len,
      unsigned badge)
{
   menu_file_list_cbs_t *prev;
   const char *parent;
   if (!list->size || list->actiondata_free != menu_entries_cbs_free
         || !stack || !stack->size
         || menu_cbs_last.state != MENU_CBS_CACHE_READY)
      return NULL;
   prev = (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata;
   if (!prev || !prev->shared_binding)
      return NULL;
   parent = stack->list[stack->size - 1].label;
   if (!parent || strcmp(menu_cbs_last.menu_lbl, parent))
      return NULL;
   if (menu_cbs_last.type != type || prev->file_stem_len != stem_len
         || prev->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HINT)
   {
      unsigned slot = menu_cbs_file_slot(type, stem_len);
      uint32_t row;
      if (!(menu_cbs_last.stem_valid & (1u << slot)) || !label || *label
            || (!stem_len && !menu_entry_is_filename(type))
            || menu_cbs_last.list != list || menu_cbs_last.idx + 1 != list->size
            || menu_cbs_last.driver != menu_st->driver_ctx)
         return NULL;
      row = menu_cbs_last.stem_rows[slot];
      if (row >= list->size || list->list[row].type != type
            || !list->list[row].label || *list->list[row].label)
         return NULL;
      prev = (menu_file_list_cbs_t*)list->list[row].actiondata;
      if (!prev || !prev->shared_binding || prev->file_stem_len != stem_len
            || prev->file_extension_state == MENU_FILE_BROWSER_EXTENSION_STATE_HINT
            || prev->enum_idx != enum_idx
            || prev->setting != (enum_idx == MSG_UNKNOWN
               ? NULL : menu_setting_find_enum(enum_idx)))
         return NULL;
   }
   else if (!menu_cbs_match(menu_st->driver_ctx, list, enum_idx,
            enum_idx == MSG_UNKNOWN || enum_idx == MENU_ENUM_LABEL_NO_ITEMS
               || enum_idx == MENU_ENUM_LABEL_PLAYLIST_ENTRY
               ? NULL : menu_setting_find_enum(enum_idx),
            label, type, list->size))
      return NULL;
   if (prev->file_unit != (badge >> 28)
         || (badge && (prev->file_refs == 127
               || prev->data.file_value != (badge & 0x0fffffffu))))
      return NULL;
   return prev;
}

static void menu_cbs_copy_binding(menu_file_list_cbs_t *cbs)
{
   const menu_file_list_cbs_t *b = &menu_cbs_last.bound;
   cbs->action_deferred_push = b->action_deferred_push;
   cbs->action_select        = b->action_select;
   cbs->action_get_title     = b->action_get_title;
   cbs->action_ok            = b->action_ok;
   cbs->action_ok_full_path  = b->action_ok_full_path;
   cbs->action_cancel        = b->action_cancel;
   cbs->action_scan          = b->action_scan;
   cbs->action_start         = b->action_start;
   cbs->action_drag          = b->action_drag;
   cbs->action_drop          = b->action_drop;
   cbs->action_info          = b->action_info;
   cbs->action_left          = b->action_left;
   cbs->action_right         = b->action_right;
   cbs->action_label         = b->action_label;
   cbs->action_sublabel      = b->action_sublabel;
   cbs->action_get_value     = b->action_get_value;
   cbs->sublabel_enum        = b->sublabel_enum;
}

static void menu_cbs_remember(const menu_ctx_driver_t *menu_driver_ctx,
      const menu_rows_t *list, const menu_file_list_cbs_t *cbs,
      unsigned type, size_t idx)
{
   /* A nested bind may already have consumed the pending snapshot. */
   if (menu_cbs_last.state != MENU_CBS_CACHE_PENDING)
      return;
   menu_cbs_last.state    = MENU_CBS_CACHE_READY;
   menu_cbs_last.list     = list;
   menu_cbs_last.driver   = menu_driver_ctx;
   menu_cbs_last.bound    = *cbs;
   menu_cbs_last.idx      = idx;
   menu_cbs_last.type     = type;
}

static enum menu_cbs_parent menu_cbs_parent_type(const char *label, size_t len)
{
#define PARENT_IS(str) (len == STRLEN_CONST(str) && !memcmp(label, str, len))
   if (PARENT_IS(MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
      return MENU_CBS_PARENT_PLAYLISTS;
   if (PARENT_IS(MENU_ENUM_LABEL_MAIN_MENU_STR))
      return MENU_CBS_PARENT_MAIN;
   if (PARENT_IS(MENU_ENUM_LABEL_HORIZONTAL_MENU_STR)
         || string_ends_with_size(label, "_tab", len, STRLEN_CONST("_tab")))
      return MENU_CBS_PARENT_TAB;
   if (PARENT_IS(MENU_ENUM_LABEL_DEFERRED_CORE_INFORMATION_LIST_STR)
         || PARENT_IS(MENU_ENUM_LABEL_DEFERRED_CORE_OPTION_OVERRIDE_LIST_STR)
         || PARENT_IS(MENU_ENUM_LABEL_DEFERRED_REMAP_FILE_MANAGER_LIST_STR)
         || PARENT_IS(MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS_STR))
      return MENU_CBS_PARENT_CORE;
#undef PARENT_IS
   return MENU_CBS_PARENT_OTHER;
}

static void menu_cbs_init(
      struct menu_state *menu_st,
      const menu_ctx_driver_t *menu_driver_ctx,
      menu_rows_t *list,
      menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label,
      unsigned type, size_t idx)
{
   size_t menu_lbl_len;
   enum menu_cbs_parent parent;
   enum menu_cbs_navigation nav;
   bool same_parent;
   const char *menu_lbl           = NULL;
   menu_rows_t *menu_list         = MENU_LIST_GET(menu_st->entries.list, 0);
#ifdef DEBUG_LOG
   menu_file_list_cbs_t *menu_cbs = (menu_list && menu_list->size)
      ? (menu_file_list_cbs_t*)menu_list->list[menu_list->size - 1].actiondata
      : NULL;
   enum msg_hash_enums enum_idx   = menu_cbs ? menu_cbs->enum_idx : MSG_UNKNOWN;
#endif

   if (menu_list && menu_list->size)
      menu_lbl = menu_list->list[menu_list->size - 1].label;

   /* Different settings can still share the same parent. Compare the
    * saved text, since a menu may reuse its label buffer. */
   same_parent = label && menu_lbl
         && menu_cbs_last.state == MENU_CBS_CACHE_READY
         && !strcmp(menu_cbs_last.menu_lbl, menu_lbl);
   if (same_parent && menu_cbs_match(menu_driver_ctx, list,
            (enum msg_hash_enums)cbs->enum_idx, cbs->setting, label, type, idx))
   {
      menu_cbs_last.idx = idx;
      menu_cbs_copy_binding(cbs);
      return;
   }

   /* A type change alone does not invalidate other file bindings. */
   if (!same_parent || menu_cbs_last.list != list
         || menu_cbs_last.idx + 1 != idx || menu_cbs_last.driver != menu_driver_ctx)
      menu_cbs_last.stem_valid = 0;

   /* A cache hit already filled every action. Clear recycled pool
    * entries only on a miss, including rows without a menu label. */
   cbs->action_deferred_push       = NULL;
   cbs->action_select              = NULL;
   cbs->action_get_title           = NULL;
   cbs->action_ok                  = NULL;
   cbs->action_cancel              = NULL;
   cbs->action_scan                = NULL;
   cbs->action_start               = NULL;
   cbs->action_drag                = NULL;
   cbs->action_drop                = NULL;
   cbs->action_info                = NULL;
   cbs->action_left                = NULL;
   cbs->action_right               = NULL;
   cbs->action_label               = NULL;
   cbs->action_sublabel            = NULL;
   cbs->action_get_value           = NULL;

   if (!label || !menu_lbl)
      return;

   /* Keep the parent snapshot across rows, but do not expose the old
    * actions while binding a new row. */
   menu_cbs_last.state = MENU_CBS_CACHE_PENDING;
   if (same_parent)
   {
      menu_lbl_len = menu_cbs_last.menu_lbl_len;
      parent       = (enum menu_cbs_parent)menu_cbs_last.parent;
   }
   else
   {
      menu_lbl_len = strlen(menu_lbl);
      parent       = menu_cbs_parent_type(menu_lbl, menu_lbl_len);
      if (menu_lbl_len < sizeof(menu_cbs_last.menu_lbl))
      {
         memcpy(menu_cbs_last.menu_lbl, menu_lbl, menu_lbl_len + 1);
         menu_cbs_last.menu_lbl_len = (uint8_t)menu_lbl_len;
         menu_cbs_last.parent       = (uint8_t)parent;
      }
      else
         menu_cbs_last.state = MENU_CBS_CACHE_EMPTY;
   }

   /* A playlist row's label is its content path, never a menu label:
    * the binders are given none, so a path that happens to spell a
    * menu label ("history", say) binds no handler of that label, and
    * every row of a playlist binds alike. */
   if (cbs->enum_idx == MENU_ENUM_LABEL_PLAYLIST_ENTRY)
      label = "";

#ifdef DEBUG_LOG
   if (cbs && cbs->enum_idx != MSG_UNKNOWN)
      RARCH_LOG("\t\t\tenum_idx %d [%s]\n", cbs->enum_idx, msg_hash_to_str(cbs->enum_idx));
#endif

   /* It will try to find a corresponding callback function inside
    * menu_cbs_ok.c, then map this callback to the entry. */
   menu_cbs_init_bind_ok(cbs, path, label, type, idx, menu_lbl, menu_lbl_len);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_cancel.c, then map this callback to the entry. */
   menu_cbs_init_bind_cancel(cbs, path, label, type, idx, menu_lbl, menu_lbl_len);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_scan.c, then map this callback to the entry. */
   menu_cbs_init_bind_scan(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_start.c, then map this callback to the entry. */
   menu_cbs_init_bind_start(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_drag.c, then map this callback to the entry. */
   menu_cbs_init_bind_drag(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_drop.c, then map this callback to the entry. */
   menu_cbs_init_bind_drop(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_select.c, then map this callback to the entry. */
   menu_cbs_init_bind_select(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_info.c, then map this callback to the entry. */
   menu_cbs_init_bind_info(cbs, path, label, type, idx);

   /* Resolve common overrides once. Main menu groups use different
    * actions for left and right, before playlist or label matching. */
   if (type == MENU_SETTING_NO_ITEM && (parent == MENU_CBS_PARENT_TAB
            || parent == MENU_CBS_PARENT_PLAYLISTS || parent == MENU_CBS_PARENT_MAIN))
      nav = MENU_CBS_NAV_MAIN;
   else if (cbs->setting && (cbs->setting->free_flags & SD_FREE_FLAG_MAIN_MENU_GROUP))
      nav = MENU_CBS_NAV_GROUP;
   else if (parent == MENU_CBS_PARENT_PLAYLISTS)
      nav = MENU_CBS_NAV_MAIN;
   else if (parent == MENU_CBS_PARENT_CORE
         || string_starts_with_size(label, MENU_ENUM_LABEL_RDB_ENTRY_STR,
               STRLEN_CONST(MENU_ENUM_LABEL_RDB_ENTRY_STR))
         || string_starts_with_size(label, MENU_ENUM_LABEL_CONTENT_INFO_STR,
               STRLEN_CONST(MENU_ENUM_LABEL_CONTENT_INFO_STR)))
      nav = MENU_CBS_NAV_SCROLL;
   else
      nav = MENU_CBS_NAV_DEFAULT;
   menu_cbs_init_bind_left(cbs, type, parent, nav);
   menu_cbs_init_bind_right(cbs, type, parent, nav);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_deferred_push.c, then map this callback to the entry. */
   menu_cbs_init_bind_deferred_push(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_get_string_representation.c, then map this callback to the entry. */
   menu_cbs_init_bind_get_string_representation(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_title.c, then map this callback to the entry. */
   menu_cbs_init_bind_title(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_label.c, then map this callback to the entry. */
   menu_cbs_init_bind_label(cbs, path, label, type, idx);

   /* It will try to find a corresponding callback function inside
    * menu_cbs_sublabel.c, then map this callback to the entry. */
   menu_cbs_init_bind_sublabel(cbs, path, label, type, idx);

   if (menu_driver_ctx && menu_driver_ctx->bind_init)
      menu_driver_ctx->bind_init(cbs, path, label, type, idx);

   menu_cbs_remember(menu_driver_ctx, list, cbs, type, idx);
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static void menu_driver_set_last_shader_path_int(
      const char *shader_path,
      enum rarch_shader_type *type,
      char *shader_dir, size_t dir_len,
      char *shader_file, size_t file_len)
{
   const char *file_name = NULL;

   if (   !type
       || !shader_dir
       || (dir_len < 1)
       || !shader_file
       || (file_len < 1))
      return;

   /* Reset existing cache */
   *type          = RARCH_SHADER_NONE;
   shader_dir[0]  = '\0';
   shader_file[0] = '\0';

   /* If path is empty, do nothing */
   if (!shader_path || !*shader_path)
      return;

   /* Get shader type */
   /* If type is invalid, do nothing */
   if ((*type = video_shader_parse_type(shader_path)) == RARCH_SHADER_NONE)
      return;

   /* Cache parent directory */
   fill_pathname_parent_dir(shader_dir, shader_path, dir_len);

   /* If parent directory is empty, then file name
    * is only valid if 'shader_path' refers to an
    * existing file in the root of the file system */
   if (    (!shader_dir || !*shader_dir)
       && !path_is_valid(shader_path))
      return;

   /* Cache file name */
   file_name = path_basename_nocompression(shader_path);
   if (file_name && *file_name)
      strlcpy(shader_file, file_name, file_len);
}

void menu_driver_set_last_shader_preset_path(const char *path)
{
   menu_handle_t *menu         = menu_driver_state.driver_data;
   if (menu)
      menu_driver_set_last_shader_path_int(
            path,
            &menu->last_shader_selection.preset_type,
            menu->last_shader_selection.preset_dir,
            sizeof(menu->last_shader_selection.preset_dir),
            menu->last_shader_selection.preset_file_name,
            sizeof(menu->last_shader_selection.preset_file_name));
}

void menu_driver_set_last_shader_pass_path(const char *path)
{
   menu_handle_t *menu         = menu_driver_state.driver_data;
   if (menu)
      menu_driver_set_last_shader_path_int(
            path,
            &menu->last_shader_selection.pass_type,
            menu->last_shader_selection.pass_dir,
            sizeof(menu->last_shader_selection.pass_dir),
            menu->last_shader_selection.pass_file_name,
            sizeof(menu->last_shader_selection.pass_file_name));
}

enum rarch_shader_type menu_driver_get_last_shader_preset_type(void)
{
   menu_handle_t *menu         = menu_driver_state.driver_data;
   if (!menu)
      return RARCH_SHADER_NONE;
   return menu->last_shader_selection.preset_type;
}

static void menu_driver_get_last_shader_path_int(
      bool remember_last_dir,
      const char *video_shader_dir,
      enum rarch_shader_type type,
      const char *shader_dir,
      const char *shader_file_name,
      const char **dir_out,
      const char **file_name_out)
{
   gfx_ctx_flags_t flags;

   /* File name is NULL by default */
   if (file_name_out)
      *file_name_out = NULL;

   flags.flags     = 0;
   video_context_driver_get_flags(&flags);

   /* If any of the following are true:
    * - Directory caching is disabled
    * - No directory has been cached
    * - Cached directory is invalid
    * - Last selected shader is incompatible with
    *   the current video driver
    * ...use default settings */
   if (   (!remember_last_dir)
       || (type == RARCH_SHADER_NONE)
       || (!shader_dir || !*shader_dir)
       || !path_is_directory(shader_dir)
       || !BIT32_GET(flags.flags, video_shader_type_to_flag(type)))
   {
      if (dir_out)
         *dir_out = video_shader_dir;
      return;
   }

   /* Assign last set directory */
   if (dir_out)
      *dir_out = shader_dir;

   /* Assign file name */
   if (    file_name_out
       && (shader_file_name && *shader_file_name))
      *file_name_out = shader_file_name;
}


void menu_driver_get_last_shader_preset_path(
      const char **directory, const char **file_name)
{
   settings_t *settings         = config_get_ptr();
   menu_handle_t *menu          = menu_driver_state.driver_data;
   enum rarch_shader_type type  = RARCH_SHADER_NONE;
   const char *shader_dir       = NULL;
   const char *shader_file_name = NULL;

   if (menu)
   {
      type                      = menu->last_shader_selection.preset_type;
      shader_dir                = menu->last_shader_selection.preset_dir;
      shader_file_name          = menu->last_shader_selection.preset_file_name;
   }

   menu_driver_get_last_shader_path_int(
         settings->bools.video_shader_remember_last_dir,
         settings->paths.directory_video_shader,
         type, shader_dir, shader_file_name,
         directory, file_name);
}

void menu_driver_get_last_shader_pass_path(
      const char **directory, const char **file_name)
{
   menu_handle_t *menu          = menu_driver_state.driver_data;
   settings_t *settings         = config_get_ptr();
   enum rarch_shader_type type  = RARCH_SHADER_NONE;
   const char *shader_dir       = NULL;
   const char *shader_file_name = NULL;

   if (menu)
   {
      type                      = menu->last_shader_selection.pass_type;
      shader_dir                = menu->last_shader_selection.pass_dir;
      shader_file_name          = menu->last_shader_selection.pass_file_name;
   }

   menu_driver_get_last_shader_path_int(
         settings->bools.video_shader_remember_last_dir,
         settings->paths.directory_video_shader,
         type, shader_dir, shader_file_name,
         directory, file_name);
}

bool menu_shader_manager_refresh(void)
{
   const char *label = NULL;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   /* External preset changes do not change a browser's entries or media. */
   if (!(label && (
            string_is_equal(label, MENU_ENUM_LABEL_SHADER_OPTIONS_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PARAMETERS_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PARAMETER_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_PRESET_PARAMETER_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_VIDEO_SHADER_NUM_PASSES_STR))))
      return false;
   menu_driver_state.flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   return true;
}

static int menu_shader_manager_clear_num_passes_internal(
      struct video_shader *shader, bool apply_changes)
{
   if (shader)
   {
      shader->passes              = 0;
      menu_shader_manager_refresh();
      video_shader_resolve_parameters(shader);
      shader->flags              |= SHDR_FLAG_MODIFIED;
      if (apply_changes)
         command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
   }

   return 0;
}

int menu_shader_manager_clear_num_passes(struct video_shader *shader)
{
   return menu_shader_manager_clear_num_passes_internal(shader, true);
}

int menu_shader_manager_clear_parameter(struct video_shader *shader,
      unsigned i)
{
   struct video_shader_parameter *param = shader ?
      &shader->parameters[i] : NULL;

   if (param)
   {
      video_shader_param_set(param, MIN(MAX(param->minimum,
               param->initial), param->maximum));

      shader->flags |= SHDR_FLAG_MODIFIED;
   }

   return 0;
}

int menu_shader_manager_clear_pass_filter(struct video_shader *shader,
      unsigned i)
{
   struct video_shader_pass *shader_pass = shader ?
      &shader->pass[i] : NULL;

   if (!shader_pass)
      return -1;

   shader_pass->filter = RARCH_FILTER_UNSPEC;
   shader->flags      |= SHDR_FLAG_MODIFIED;

   return 0;
}

void menu_shader_manager_clear_pass_scale(struct video_shader *shader,
      unsigned i)
{
   struct video_shader_pass *shader_pass = shader ?
      &shader->pass[i] : NULL;

   if (!shader_pass)
      return;

   shader_pass->fbo.scale_x = 0;
   shader_pass->fbo.scale_y = 0;
   shader_pass->fbo.flags  &= ~FBO_SCALE_FLAG_VALID;

   shader->flags           |=  SHDR_FLAG_MODIFIED;
}

void menu_shader_manager_clear_pass_path(struct video_shader *shader,
      unsigned i)
{
   struct video_shader_pass
      *shader_pass              = shader
      ? &shader->pass[i]
      : NULL;

   if (shader_pass)
      *shader_pass->source.path = '\0';

   if (shader)
      shader->flags            |= SHDR_FLAG_MODIFIED;
}

/**
 * menu_shader_manager_get_type:
 * @shader                   : shader handle
 *
 * Gets type of shader.
 *
 * Returns: type of shader.
 **/
static enum rarch_shader_type menu_shader_manager_get_type(
      const struct video_shader *shader)
{
   enum rarch_shader_type type = RARCH_SHADER_NONE;
   /* All shader types must be the same, or we cannot use it. */

   if (shader)
   {
      type = video_shader_parse_type(shader->path);

      if (shader->passes)
      {
         size_t i                 = 0;
         if (type == RARCH_SHADER_NONE)
         {
            type = video_shader_parse_type(shader->pass[0].source.path);
            i    = 1;
         }

         for (; i < shader->passes; i++)
         {
            enum rarch_shader_type pass_type =
               video_shader_parse_type(shader->pass[i].source.path);

            switch (pass_type)
            {
               case RARCH_SHADER_CG:
               case RARCH_SHADER_GLSL:
               case RARCH_SHADER_SLANG:
                  if (type != pass_type)
                     return RARCH_SHADER_NONE;
                  break;
               default:
                  break;
            }
         }
      }
   }

   return type;
}

/**
 * menu_shader_manager_apply_changes:
 *
 * Apply shader state changes.
 **/
void menu_shader_manager_apply_changes(
      struct video_shader *shader,
      const char *dir_video_shader,
      const char *dir_menu_config)
{
   enum rarch_shader_type type = RARCH_SHADER_NONE;
   settings_t *settings        = config_get_ptr();

   if (!shader)
      return;

   type = menu_shader_manager_get_type(shader);

   /* Allow cold start from hotkey */
   if (     type == RARCH_SHADER_NONE
         && settings->bools.video_shader_enable
         && !(shader->flags & SHDR_FLAG_DISABLED))
   {
      const char *preset          = video_shader_get_current_shader_preset();
      enum rarch_shader_type type = video_shader_parse_type(preset);
      video_shader_apply_shader(settings, type, preset, false);
      return;
   }

   /* Temporary state does not save anything */
   if (shader->flags & SHDR_FLAG_TEMPORARY)
      return;

   if (     shader->passes
         && type != RARCH_SHADER_NONE
         && !(shader->flags & SHDR_FLAG_DISABLED))
   {
      menu_shader_manager_save_preset(shader, NULL,
            dir_video_shader, dir_menu_config, true);
      return;
   }

   menu_shader_manager_set_preset(NULL, type, NULL, true);
}

static bool menu_shader_manager_save_preset_internal(
      bool save_reference,
      const struct video_shader *shader,
      const char *basename,
      const char *dir_video_shader,
      bool apply,
      const char **target_dirs,
      size_t num_target_dirs)
{
   size_t _len;
   char fullname[NAME_MAX_LENGTH];
   char buffer[DIR_MAX_LENGTH];
   bool ret                       = false;
   enum rarch_shader_type type    = RARCH_SHADER_NONE;
   char *preset_path              = NULL;
   size_t i                       = 0;
   if (!shader || !shader->passes)
      return false;
   if ((type = menu_shader_manager_get_type(shader)) == RARCH_SHADER_NONE)
      return false;

   if (basename && *basename)
      _len = strlcpy(fullname, basename, sizeof(fullname));
   else
      _len = strlcpy_lit(fullname, "retroarch", sizeof(fullname));
   strlcpy(fullname + _len,
         video_shader_get_preset_extension(type),
         sizeof(fullname) - _len);

   if (path_is_absolute(fullname))
   {
      preset_path = fullname;
      if ((ret    = video_shader_write_preset(preset_path, shader, save_reference)))
         RARCH_LOG("[Shaders] Saved shader preset to \"%s\".\n", preset_path);
      else
         RARCH_ERR("[Shaders] Failed writing shader preset to \"%s\".\n", preset_path);
   }
   else
   {
      char basedir[DIR_MAX_LENGTH];

      for (i = 0; i < num_target_dirs; i++)
      {
         if (!target_dirs[i] || !*target_dirs[i])
            continue;

         fill_pathname_join(buffer, target_dirs[i],
               fullname, sizeof(buffer));
         /* Nor beside it, where it would be found second */
         if (config_file_is_missed(buffer))
            return false;

         fill_pathname_basedir(basedir, buffer, sizeof(basedir));

         if (     !path_is_directory(basedir)
               && !(ret = !path_dir_is_away(target_dirs[i])
                  && path_mkdir(basedir)))
         {
            RARCH_WARN("[Shaders] Failed to create preset directory \"%s\".\n", basedir);
            continue;
         }

         preset_path = buffer;

         if ((ret = video_shader_write_preset(preset_path,
               shader, save_reference)))
         {
            RARCH_LOG("[Shaders] Saved shader preset to \"%s\".\n", preset_path);
            break;
         }
         else
            RARCH_WARN("[Shaders] Failed writing shader preset to \"%s\".\n", preset_path);
      }

      if (!ret)
         RARCH_ERR("[Shaders] Failed to write shader preset. Make sure shader directory "
               "and/or config directory are writable.\n");
   }

   if (ret && apply)
      menu_shader_manager_set_preset(NULL, type, preset_path, true);

   return ret;
}


/**
 * menu_shader_manager_save_preset:
 * @shader                   : shader to save
 * @type                     : type of shader preset which determines save path
 * @basename                 : basename of preset
 * @apply                    : immediately set preset after saving
 *
 * Save a shader preset to disk.
 **/
bool menu_shader_manager_save_preset(const struct video_shader *shader,
      const char *basename,
      const char *dir_video_shader,
      const char *dir_menu_config,
      bool apply)
{
   char config_directory[DIR_MAX_LENGTH];
   const char *preset_dirs[3]  = {0};
   bool preset_save_ref_enable = config_get_ptr()->
      bools.video_shader_preset_save_reference_enable;

   if (path_is_empty(RARCH_PATH_CONFIG))
      config_directory[0]      = '\0';
   else
      fill_pathname_basedir(config_directory,
            path_get(RARCH_PATH_CONFIG),
            sizeof(config_directory));

   preset_dirs[0] = dir_video_shader;
   preset_dirs[1] = dir_menu_config;
   preset_dirs[2] = config_directory;

   return menu_shader_manager_save_preset_internal(
         preset_save_ref_enable,
         shader, basename,
         dir_video_shader,
         apply,
         preset_dirs,
         ARRAY_SIZE(preset_dirs));
}

static bool menu_shader_manager_operate_auto_preset(
      enum auto_shader_operation op,
      const struct video_shader *shader,
      const char *dir_video_shader,
      const char *dir_menu_config,
      enum auto_shader_type type, bool apply)
{
   char file[PATH_MAX_LENGTH];
   char old_presets_directory[DIR_MAX_LENGTH];
   char config_directory[DIR_MAX_LENGTH];
   bool video_shader_preset_save_reference_enable = config_get_ptr()->
      bools.video_shader_preset_save_reference_enable;
   struct retro_system_info *sysinfo              = &runloop_state_get_ptr()->system.info;
   static enum rarch_shader_type shader_types[]   =
   {
      RARCH_SHADER_GLSL, RARCH_SHADER_SLANG, RARCH_SHADER_CG
   };
   static enum display_flags shader_types_flags[] =
   {
      GFX_CTX_FLAGS_SHADERS_GLSL, GFX_CTX_FLAGS_SHADERS_SLANG, GFX_CTX_FLAGS_SHADERS_CG
   };
   const char *core_name              = sysinfo ? sysinfo->library_name : NULL;
   const char *rarch_path_basename    = path_get(RARCH_PATH_BASENAME);
   const char *auto_preset_dirs[3]    = {0};
   bool has_content                   = rarch_path_basename && *rarch_path_basename;

   if (type != SHADER_PRESET_GLOBAL && (!core_name || !*core_name))
      return false;

   if (    !has_content
       && ((type == SHADER_PRESET_GAME)
       ||  (type == SHADER_PRESET_PARENT)))
      return false;

   if (path_is_empty(RARCH_PATH_CONFIG))
      config_directory[0]      = '\0';
   else
      fill_pathname_basedir(
            config_directory,
            path_get(RARCH_PATH_CONFIG),
            sizeof(config_directory));

   /* We are only including this directory for compatibility purposes with
    * versions 1.8.7 and older. */
   if (op != AUTO_SHADER_OP_SAVE && dir_video_shader && *dir_video_shader)
      fill_pathname_join_special(
            old_presets_directory,
            dir_video_shader,
            "presets",
            sizeof(old_presets_directory));
   else
      old_presets_directory[0] = '\0';

   auto_preset_dirs[0] = dir_menu_config;
   auto_preset_dirs[1] = config_directory;
   auto_preset_dirs[2] = old_presets_directory;

   switch (type)
   {
      case SHADER_PRESET_GLOBAL:
         strlcpy_lit(file, "global", sizeof(file));
         break;
      case SHADER_PRESET_CORE:
         fill_pathname_join_special(file, core_name, core_name, sizeof(file));
         break;
      case SHADER_PRESET_PARENT:
         {
            char tmp_dir[DIR_MAX_LENGTH];
            fill_pathname_parent_dir_name(tmp_dir,
                  rarch_path_basename, sizeof(tmp_dir));
            fill_pathname_join_special(file, core_name, tmp_dir, sizeof(file));
         }
         break;
      case SHADER_PRESET_GAME:
         {
            const char *game_name = path_basename(rarch_path_basename);
            if (!game_name || !*game_name)
               return false;
            fill_pathname_join_special(file, core_name, game_name, sizeof(file));
            break;
         }
      case SHADER_PRESET_CURRENT:
         {
            const char *current = video_shader_get_current_shader_preset();
            if (!current || !*current)
               return false;
            strlcpy(file, current, sizeof(file));
            path_remove_extension(file);
         }
         break;
      default:
         return false;
   }

   switch (op)
   {
      case AUTO_SHADER_OP_SAVE:
         return menu_shader_manager_save_preset_internal(
               video_shader_preset_save_reference_enable,
               shader, file,
               dir_video_shader,
               apply,
               auto_preset_dirs,
               ARRAY_SIZE(auto_preset_dirs));
      case AUTO_SHADER_OP_REMOVE:
         {
            /* remove all supported auto-shaders of given type */
            char *end;
            size_t i, j, m;
            char preset_path[PATH_MAX_LENGTH];
            gfx_ctx_flags_t flags;
            /* n = amount of relevant shader presets found
             * m = amount of successfully deleted shader presets */
            size_t n = m    = 0;

            flags.flags     = 0;
            video_context_driver_get_flags(&flags);

            for (i = 0; i < ARRAY_SIZE(auto_preset_dirs); i++)
            {
               size_t _len2;
               if (!auto_preset_dirs[i] || !*auto_preset_dirs[i])
                  continue;

               _len2 = fill_pathname_join(preset_path,
                     auto_preset_dirs[i], file, sizeof(preset_path));
               end = preset_path + _len2;

               for (j = 0; j < ARRAY_SIZE(shader_types); j++)
               {
                  if (!(BIT32_GET(flags.flags, shader_types_flags[j])))
                     continue;

                  strlcpy(end, video_shader_get_preset_extension(shader_types[j]),
                        sizeof(preset_path) - (end - preset_path));

                  if (path_is_valid(preset_path))
                  {
                     n++;

                     if (!filestream_delete(preset_path))
                     {
                        m++;
                        RARCH_LOG("[Shaders] Deleted shader preset from \"%s\".\n", preset_path);
                     }
                     else
                        RARCH_WARN("[Shaders] Failed to remove shader preset at \"%s\".\n", preset_path);
                  }
               }
            }

            return n == m;
         }
      case AUTO_SHADER_OP_EXISTS:
         {
            /* test if any supported auto-shaders of given type exists */
            char *end;
            size_t i, j;
            gfx_ctx_flags_t flags;
            char preset_path[PATH_MAX_LENGTH];

            flags.flags     = 0;
            video_context_driver_get_flags(&flags);


            for (i = 0; i < ARRAY_SIZE(auto_preset_dirs); i++)
            {
               size_t _len2;
               if (!auto_preset_dirs[i] || !*auto_preset_dirs[i])
                  continue;

               _len2 = fill_pathname_join(preset_path,
                     auto_preset_dirs[i], file, sizeof(preset_path));
               end = preset_path + _len2;

               for (j = 0; j < ARRAY_SIZE(shader_types); j++)
               {
                  if (!(BIT32_GET(flags.flags, shader_types_flags[j])))
                     continue;

                  strlcpy(end, video_shader_get_preset_extension(shader_types[j]),
                        sizeof(preset_path) - (end - preset_path));

                  if (path_is_valid(preset_path))
                     return true;
               }
            }
         }
         break;
   }

   return false;
}

/**
 * menu_shader_manager_remove_auto_preset:
 * @type                     : type of shader preset to delete
 *
 * Deletes an auto-shader.
 **/
bool menu_shader_manager_remove_auto_preset(
      enum auto_shader_type type,
      const char *dir_video_shader,
      const char *dir_menu_config)
{
   return menu_shader_manager_operate_auto_preset(
         AUTO_SHADER_OP_REMOVE, NULL,
         dir_video_shader,
         dir_menu_config,
         type, false);
}

/**
 * menu_shader_manager_auto_preset_exists:
 * @type                     : type of shader preset
 *
 * Tests if an auto-shader of the given type exists.
 **/
bool menu_shader_manager_auto_preset_exists(
      enum auto_shader_type type,
      const char *dir_video_shader,
      const char *dir_menu_config)
{
   return menu_shader_manager_operate_auto_preset(
         AUTO_SHADER_OP_EXISTS, NULL,
         dir_video_shader,
         dir_menu_config,
         type, false);
}

/**
 * menu_shader_manager_save_auto_preset:
 * @shader                   : shader to save
 * @type                     : type of shader preset which determines save path
 * @apply                    : immediately set preset after saving
 *
 * Save a shader as an auto-shader to it's appropriate path:
 *    SHADER_PRESET_GLOBAL: <target dir>/global
 *    SHADER_PRESET_CORE:   <target dir>/<core name>/<core name>
 *    SHADER_PRESET_PARENT: <target dir>/<core name>/<parent>
 *    SHADER_PRESET_GAME:   <target dir>/<core name>/<game name>
 * Needs to be consistent with video_shader_load_auto_shader_preset()
 * Auto-shaders will be saved as a reference if possible
 **/
bool menu_shader_manager_save_auto_preset(
      const struct video_shader *shader,
      enum auto_shader_type type,
      const char *dir_video_shader,
      const char *dir_menu_config,
      bool apply)
{
   return menu_shader_manager_operate_auto_preset(
         AUTO_SHADER_OP_SAVE, shader,
         dir_video_shader,
         dir_menu_config,
         type, apply);
}
#endif

/* "Find a Button by Pressing It", in a port's controls: the menu waits
 * for a button or a stick of that port's controller and puts the
 * selection on its entry. The devices are read for it here, while the screen
 * is up, and nowhere else. */
#define MENU_REMAP_FIND_SCREEN       "input_remap_find_listen"
#define MENU_REMAP_FIND_TIMEOUT_US   5000000

static struct
{
   retro_time_t deadline;
   unsigned port;
   int      found;        /* the button pressed or the stick's
                           * direction pushed, or -1 */
   bool     released;     /* every one has been seen let go */
} menu_remap_find;

void menu_input_remap_find_begin(unsigned port)
{
   menu_displaylist_info_t info;
   struct menu_state *menu_st = &menu_driver_state;
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *menu_stack    = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;

   if (!menu_stack)
      return;

   menu_remap_find.port       = port;
   menu_remap_find.found      = -1;
   menu_remap_find.released   = false;
   menu_remap_find.deadline   = cpu_features_get_time_usec()
      + MENU_REMAP_FIND_TIMEOUT_US;

   menu_displaylist_info_init(&info);
   info.list                  = menu_stack;
   info.type                  = MENU_SETTING_ACTION;
   info.directory_ptr         = menu_st->selection_ptr;
   info.enum_idx              = MENU_ENUM_LABEL_INPUT_REMAP_FIND;
   info.label                 = strdup(MENU_REMAP_FIND_SCREEN);
   if (menu_displaylist_ctl(DISPLAYLIST_INFO, &info, config_get_ptr()))
      menu_displaylist_process(&info);
   menu_displaylist_info_free(&info);
}

/* A combination's buttons set by holding them (input_entry_capture_start()).
 * While it runs the menu is in the state "find a button by pressing it"
 * puts it in - the list faded behind a message, and no input taken by
 * the menu, OK and Back being pressed for the combination like any
 * other button - for as long as it runs, whatever list is up. Nothing
 * is pushed onto the menu's stack for it: a list pushed from inside a
 * row's action came up as a file browser, and stayed. */
static unsigned menu_entry_capture_number;

bool menu_input_entry_capture_begin(unsigned number)
{
   if (!input_entry_capture_start(number))
      return false;
   menu_entry_capture_number = number;
   return true;
}

/* One pass while it is up; true when it is over. */
static bool menu_input_entry_capture_iterate(char *s, size_t len)
{
   unsigned left;
   if (!input_entry_capture_running())
      return true;
   left = input_entry_capture_seconds_left();
   if (left)
      snprintf(s, len, "Combination %u: hold its buttons together, then"
            " let go. (%u)", menu_entry_capture_number, left);
   else
      snprintf(s, len, "Combination %u: let go of all of them to set"
            " it.", menu_entry_capture_number);
   return false;
}

/* One pass while the screen is up. Returns true when it is over: a
 * button was pressed and let go again, or the time ran out. The first
 * press counts only once everything has been seen released - the
 * button that opened this screen is still down when it comes up - and
 * the screen stays until the button found is let go, so that it does
 * not act on the list it lands on. */
static bool menu_input_remap_find_iterate(char *s, size_t len,
      retro_time_t current_time)
{
   uint32_t held = input_driver_user_controls_bound(menu_remap_find.port);

   if (menu_remap_find.found >= 0)
      return held == 0;

   if (!menu_remap_find.released)
   {
      if (!held)
         menu_remap_find.released = true;
   }
   else if (held)
   {
      unsigned id;
      /* a button before a stick, when both answer */
      for (id = 0; id < RARCH_ANALOG_BIND_LIST_END; id++)
         if (held & (1U << id))
            break;
      menu_remap_find.found = (int)id;
      return false;
   }

   if (current_time >= menu_remap_find.deadline)
      return true;

   snprintf(s, len, msg_hash_to_str(MSG_INPUT_REMAP_FIND_PRESS),
         menu_remap_find.port + 1,
         (unsigned)((menu_remap_find.deadline - current_time) / 1000000) + 1);
   return false;
}

static enum action_iterate_type action_iterate_type(const char *label, struct menu_state *menu_st)
{
   /* a combination being set by holding its buttons: over any list */
   if (input_entry_capture_running())
      return ITERATE_TYPE_ENTRY_CAPTURE;
   if (     (menu_st->dialog_st.confirm_msg && menu_st->dialog_st.confirm_cmd)
         || menu_st->dialog_st.button_count)
      return ITERATE_TYPE_CONFIRM;
   if (!strcmp(label, "info_screen"))
      return ITERATE_TYPE_INFO;
   if (string_starts_with_size(label, "help", STRLEN_CONST("help")))
      if (!strcmp(label, "help"))
         return ITERATE_TYPE_HELP;
   if (!strcmp(label, "cheevos_description"))
      return ITERATE_TYPE_HELP;
   if (string_starts_with_size(label, "custom_bind", STRLEN_CONST("custom_bind")))
      if (   !strcmp(label, "custom_bind")
          || !strcmp(label, "custom_bind_all")
          || !strcmp(label, "custom_bind_defaults"))
         return ITERATE_TYPE_BIND;
   if (!strcmp(label, MENU_REMAP_FIND_SCREEN))
      return ITERATE_TYPE_REMAP_FIND;
   return ITERATE_TYPE_DEFAULT;
}

/* Returns true if search filter is enabled
 * for the specified menu list */
bool menu_driver_disk_index_selectable(void)
{
   const char *_msg;
   if (   config_get_ptr()->bools.menu_auto_insert_disk
       || disk_control_get_eject_state(
            &runloop_state_get_ptr()->system.disk_control))
      return true;
   _msg = msg_hash_to_str(MSG_DISK_EJECT_BEFORE_SELECTING);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 120, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   return false;
}

bool menu_has_settings_groups(const menu_rows_t *stack, unsigned root_type)
{
   return stack && stack->size && stack->list[0].type == root_type
       && menu_settings_groups_at_root(stack, 0);
}

#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
static bool menu_share_settings_groups(const char *label)
{
#ifdef HAVE_SMBCLIENT
   if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_SMB_CLIENT_SETTINGS_LIST_STR))
      return config_get_ptr()->bools.smb_client_enable;
#endif
#ifdef HAVE_NFSCLIENT
   if (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_NFS_CLIENT_SETTINGS_LIST_STR))
      return true;
#endif
   return false;
}
#endif

/* RGUI keeps Main Menu below Settings on its stack. */
bool menu_settings_groups_at_root(const menu_rows_t *stack, size_t root)
{
   const char *page;
   if (!stack || root >= stack->size)
      return false;
   if (stack->size == root + 1)
      return true;
   if (stack->size > root + 4 || !(page = stack->list[root + 1].label))
      return false;
   if (stack->size == root + 4)
   {
      const char *child = stack->list[root + 2].label;
      const char *view  = stack->list[root + 3].label;
      if (!child || !view)
         return false;
#if defined(HAVE_CLOUDSYNC) && (defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT))
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST_STR)
            && string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST_STR))
         return menu_share_settings_groups(view);
#endif
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST_STR)
             && string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_SETTINGS_STR);
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST_STR)
             && (string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_NEXT_SETTINGS_LIST_STR)
              || string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_VIDEO_LAYOUT_DISPLAY_SETTINGS_LIST_STR));
      if (!string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST_STR))
         return false;
      if (string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST_STR))
         return string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS_LIST_STR);
#ifdef HAVE_OVERLAY
      if (string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR))
         return string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_OVERLAY_LIGHTGUN_SETTINGS_LIST_STR)
             || string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_OVERLAY_MOUSE_SETTINGS_LIST_STR)
             || string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_OSK_OVERLAY_SETTINGS_LIST_STR);
#endif
      return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MENU_VIEWS_SETTINGS_LIST_STR)
          && (string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST_STR)
              || string_is_equal(view, MENU_ENUM_LABEL_DEFERRED_SETTINGS_VIEWS_SETTINGS_LIST_STR));
   }
   if (stack->size == root + 3)
   {
      const char *child = stack->list[root + 2].label;
      if (!child)
         return false;
#ifdef HAVE_CHEEVOS
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_CHEEVOS_APPEARANCE_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_CHEEVOS_VISIBILITY_SETTINGS_LIST_STR);
#endif
#ifdef HAVE_ONLINE_UPDATER
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_UPDATER_SETTINGS_LIST_STR);
#endif
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST_STR))
      {
#ifdef HAVE_REWIND
         if (string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_REWIND_SETTINGS_LIST_STR))
            return config_get_ptr()->bools.rewind_enable;
#endif
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_FRAME_TIME_COUNTER_SETTINGS_LIST_STR);
      }
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MENU_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_INPUT_MENU_SETTINGS_LIST_STR)
#ifdef HAVE_OVERLAY
             || (string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_ONSCREEN_OVERLAY_SETTINGS_LIST_STR)
                 && config_get_ptr()->bools.input_overlay_enable)
#endif
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_ONSCREEN_NOTIFICATIONS_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MENU_VIEWS_SETTINGS_LIST_STR);
#ifdef HAVE_TRANSLATE
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_ACCESSIBILITY_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_AI_SERVICE_SETTINGS_LIST_STR)
             && config_get_ptr()->bools.ai_service_enable;
#endif
#if defined(HAVE_SMBCLIENT) || defined(HAVE_NFSCLIENT)
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST_STR))
         return menu_share_settings_groups(child);
#endif
#ifdef HAVE_CLOUDSYNC
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST_STR);
#endif
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_INPUT_SENSOR_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_INPUT_TURBO_FIRE_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_INPUT_MENU_SETTINGS_LIST_STR);
      if (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST_STR))
         return string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_AUDIO_OUTPUT_SETTINGS_LIST_STR)
#ifdef HAVE_MICROPHONE
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MICROPHONE_SETTINGS_LIST_STR)
#endif
#ifdef HAVE_AUDIOMIXER
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MENU_SOUNDS_LIST_STR)
#endif
#ifdef HAVE_THREADS
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_AUDIO_THREADING_SETTINGS_LIST_STR)
#endif
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_MIDI_SETTINGS_LIST_STR)
             || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_AUDIO_SYNCHRONIZATION_SETTINGS_LIST_STR);
      return string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST_STR)
          && (string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_OUTPUT_SETTINGS_LIST_STR)
#if defined(HAVE_THREADS) && !defined(__PSL1GHT__) && !defined(__PS3__)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_THREADING_SETTINGS_LIST_STR)
#endif
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_HDR_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_GAME_SCREENS_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_CRT_SWITCHRES_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_WINDOWED_MODE_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_FULLSCREEN_MODE_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST_STR)
              || string_is_equal(child, MENU_ENUM_LABEL_DEFERRED_VIDEO_SYNCHRONIZATION_SETTINGS_LIST_STR));
   }

   return string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_AUDIO_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_VIDEO_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_INPUT_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_LATENCY_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_FRAME_THROTTLE_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_DRIVER_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_CORE_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_CONFIGURATION_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_SAVING_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_NETWORK_SETTINGS_LIST_STR)
#ifdef HAVE_CHEEVOS
       || (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_RETRO_ACHIEVEMENTS_SETTINGS_LIST_STR)
           && config_get_ptr()->bools.cheevos_enable)
#endif
       || (string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_ACCESSIBILITY_SETTINGS_LIST_STR)
           && config_get_ptr()->bools.accessibility_enable)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_USER_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_CAMERA_SETTINGS_LIST_STR)
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_POWER_MANAGEMENT_SETTINGS_LIST_STR)
#endif
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_LOGGING_SETTINGS_LIST_STR)
       || string_is_equal(page, MENU_ENUM_LABEL_DEFERRED_USER_INTERFACE_SETTINGS_LIST_STR);
}

/* Group adjacent Settings categories by identity so hiding a category
 * never moves an unrelated row into its group. */
unsigned menu_settings_group(const menu_rows_t *list, size_t i)
{
   const menu_file_list_cbs_t *cbs =
         (const menu_file_list_cbs_t*)list->list[i].actiondata;
   switch (cbs ? cbs->enum_idx : MSG_UNKNOWN)
   {
      case MENU_ENUM_LABEL_USER_INTERFACE_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER_INTERFACE:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ONSCREEN_DISPLAY:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_VIDEO:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AUDIO:
         return 1;
      case MENU_ENUM_LABEL_INPUT_SETTINGS:
      case MENU_ENUM_LABEL_LATENCY_SETTINGS:
      case MENU_ENUM_LABEL_FRAME_THROTTLE_SETTINGS:
      case MENU_ENUM_LABEL_DRIVER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_INPUT:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LATENCY:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_FRAME_THROTTLE:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DRIVERS:
         return 2;
      case MENU_ENUM_LABEL_PLAYLIST_SETTINGS:
      case MENU_ENUM_LABEL_CORE_SETTINGS:
      case MENU_ENUM_LABEL_SAVING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CORE:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_SAVING:
         return 3;
      case MENU_ENUM_LABEL_RECORDING_SETTINGS:
      case MENU_ENUM_LABEL_CAMERA_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_RECORDING:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CAMERA:
         return 4;
      case MENU_ENUM_LABEL_CONFIGURATION_SETTINGS:
      case MENU_ENUM_LABEL_ACCESSIBILITY_SETTINGS:
      case MENU_ENUM_LABEL_POWER_MANAGEMENT_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_CONFIGURATION:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACCESSIBILITY:
#ifdef HAVE_TRANSLATE
      case MENU_ENUM_LABEL_SETTINGS_SHOW_AI_SERVICE:
#endif
      case MENU_ENUM_LABEL_SETTINGS_SHOW_POWER_MANAGEMENT:
         return 5;
      case MENU_ENUM_LABEL_BLUETOOTH_SETTINGS:
      case MENU_ENUM_LABEL_WIFI_SETTINGS:
      case MENU_ENUM_LABEL_NETWORK_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_BLUETOOTH:
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_SETTINGS_SHOW_NETWORK:
#endif
         return 6;
#ifdef HAVE_CHEEVOS
      case MENU_ENUM_LABEL_RETRO_ACHIEVEMENTS_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_ACHIEVEMENTS:
#endif
      case MENU_ENUM_LABEL_USER_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_USER:
         return 286;
      case MENU_ENUM_LABEL_DIRECTORY_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_DIRECTORY:
      case MENU_ENUM_LABEL_LOGGING_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_SHOW_LOGGING:
         return 287;

      /* Audio */
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_THREADING_SETTINGS:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_SETTINGS:
#endif
      case MENU_ENUM_LABEL_AUDIO_SYNCHRONIZATION_SETTINGS:
         return 8;
      case MENU_ENUM_LABEL_MIDI_SETTINGS:
      case MENU_ENUM_LABEL_AUDIO_MIXER_SETTINGS:
      case MENU_ENUM_LABEL_MENU_SOUNDS:
         return 9;
      case MENU_ENUM_LABEL_AUDIO_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_MUTE:
      case MENU_ENUM_LABEL_AUDIO_MIXER_MUTE:
      case MENU_ENUM_LABEL_AUDIO_RESPECT_SILENT_MODE:
      case MENU_ENUM_LABEL_SYSTEM_BGM_ENABLE:
         return 10;
      case MENU_ENUM_LABEL_FASTFORWARD_RATIO:
      case MENU_ENUM_LABEL_FASTFORWARD_FRAMESKIP:
      case MENU_ENUM_LABEL_AUDIO_REWIND_MUTE:
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_MUTE:
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_SPEEDUP:
      case MENU_ENUM_LABEL_AUDIO_FASTFORWARD_CALLBACK:
         return 11;

      /* Video */
      case MENU_ENUM_LABEL_VIDEO_OUTPUT_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_THREADING_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SYNCHRONIZATION_SETTINGS:
         return 12;
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_MODE_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_MODE_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_HEADSET_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_STEREO_SETTINGS:
      case MENU_ENUM_LABEL_CRT_SWITCHRES_SETTINGS:
         return 13;

      /* User Interface */
      case MENU_ENUM_LABEL_MENU_SETTINGS:
      case MENU_ENUM_LABEL_MENU_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS:
      case MENU_ENUM_LABEL_INPUT_MENU_SETTINGS:
         return 14;
      case MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_SETTINGS:
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS:
#endif
      case MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS:
         return 15;
      case MENU_ENUM_LABEL_MENU_QUICK_CLASSIC:
      case MENU_ENUM_LABEL_PAUSE_LIBRETRO:
      case MENU_ENUM_LABEL_PAUSE_NONACTIVE:
      case MENU_ENUM_LABEL_PAUSE_ON_DISCONNECT:
      case MENU_ENUM_LABEL_MENU_SAVESTATE_RESUME:
         return 16;
      case MENU_ENUM_LABEL_MENU_AUTO_INSERT_DISK:
      case MENU_ENUM_LABEL_MENU_INSERT_DISK_RESUME:
         return 300;
      case MENU_ENUM_LABEL_QUIT_ON_CLOSE_CONTENT:
         return 301;
      case MENU_ENUM_LABEL_MENU_REMEMBER_SELECTION:
      case MENU_ENUM_LABEL_MENU_STARTUP_PAGE:
      case MENU_ENUM_LABEL_NAVIGATION_WRAPAROUND:
         return 17;
      case MENU_ENUM_LABEL_CONFIRM_QUIT:
      case MENU_ENUM_LABEL_CONFIRM_CLOSE:
      case MENU_ENUM_LABEL_CONFIRM_RESET:
         return 302;
      case MENU_ENUM_LABEL_SHOW_ADVANCED_SETTINGS:
      case MENU_ENUM_LABEL_MENU_ENABLE_KIOSK_MODE:
      case MENU_ENUM_LABEL_MENU_KIOSK_MODE_PASSWORD:
         return 18;
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED:
         return 19;
#ifdef HAVE_COMPANION_WIMP
      /* Desktop companion launch, presentation and library limits. */
      case MENU_ENUM_LABEL_UI_COMPANION_ENABLE:
      case MENU_ENUM_LABEL_UI_COMPANION_START_ON_BOOT:
      case MENU_ENUM_LABEL_UI_COMPANION_TOGGLE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ENABLE:
         return 303;
      case MENU_ENUM_LABEL_DESKTOP_MENU_VIEW_TYPE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_TYPE:
         return 304;
      case MENU_ENUM_LABEL_DESKTOP_MENU_SUGGEST_LOADED_CORE_FIRST:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SAVE_LAST_TAB:
      case MENU_ENUM_LABEL_DESKTOP_MENU_TOGGLE_CYCLE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_QUICK_MENU_OPACITY:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SAVE_GEOMETRY:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SHOW_WELCOME_SCREEN:
      case MENU_ENUM_LABEL_DESKTOP_MENU_SCAN_FINISH_CONFIRM:
         return 305;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_CACHE_LIMIT:
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_MAX_SIZE:
      case MENU_ENUM_LABEL_DESKTOP_MENU_THUMBNAIL_QUALITY:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ICON_VIEW_ZOOM:
         return 306;
      case MENU_ENUM_LABEL_DESKTOP_MENU_ALL_PLAYLISTS_LIST_MAX_COUNT:
      case MENU_ENUM_LABEL_DESKTOP_MENU_ALL_PLAYLISTS_GRID_MAX_COUNT:
         return 307;
      case MENU_ENUM_LABEL_DESKTOP_MENU_THEME:
         return 308;
#endif

      /* Video > Synchronization and Latency */
      case MENU_ENUM_LABEL_VIDEO_VSYNC:
      case MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL:
         return 20;
      case MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES:
      case MENU_ENUM_LABEL_VIDEO_SCAN_SUBFRAMES:
         return 114;
      case MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION:
      case MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES:
         return 115;
      case MENU_ENUM_LABEL_VIDEO_ADAPTIVE_VSYNC:
         return 333;
      case MENU_ENUM_LABEL_VIDEO_HARD_SYNC:
      case MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES:
         return 116;
      case MENU_ENUM_LABEL_VIDEO_D3D9EX_PRESENT:
      case MENU_ENUM_LABEL_VIDEO_WAITABLE_SWAPCHAINS:
      case MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES:
      case MENU_ENUM_LABEL_VIDEO_MAX_FRAME_LATENCY:
      case MENU_ENUM_LABEL_VIDEO_MAX_SWAPCHAIN_IMAGES:
         return 117;
      case MENU_ENUM_LABEL_VIDEO_SCANLINE_SYNC:
      case MENU_ENUM_LABEL_VIDEO_SCANLINE_SYNC_OFFSET:
         return 118;
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO:
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY:
         return 21;
      case MENU_ENUM_LABEL_RUNAHEAD_MODE:
      case MENU_ENUM_LABEL_RUN_AHEAD_FRAMES:
      case MENU_ENUM_LABEL_PREEMPT_FRAMES:
      case MENU_ENUM_LABEL_RUN_AHEAD_HIDE_WARNINGS:
      case MENU_ENUM_LABEL_RUN_AHEAD_UNSUPPORTED:
         return 22;
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
      case MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE:
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
#endif
         return 23;

      /* Frame Throttle shares the playback audio controls in group 11. */
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_SETTINGS:
#endif
      case MENU_ENUM_LABEL_FRAME_TIME_COUNTER_SETTINGS:
         return 24;
      case MENU_ENUM_LABEL_SLOWMOTION_RATIO:
         return 25;
      case MENU_ENUM_LABEL_VIDEO_DRIVER_PACING:
      case MENU_ENUM_LABEL_VRR_RUNLOOP_ENABLE:
      case MENU_ENUM_LABEL_MENU_FRAME_RATE:
         return 26;

      /* Drivers */
      case MENU_ENUM_LABEL_MENU_DRIVER:
      case MENU_ENUM_LABEL_VIDEO_DRIVER:
      case MENU_ENUM_LABEL_VIDEO_GPU_INDEX:
      case MENU_ENUM_LABEL_VIDEO_MONITOR_INDEX:
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
      case MENU_ENUM_LABEL_VIDEO_VULKAN_DRIVER_PATH:
#endif
         return 27;
      case MENU_ENUM_LABEL_AUDIO_ENABLE:
      case MENU_ENUM_LABEL_AUDIO_DRIVER:
      case MENU_ENUM_LABEL_AUDIO_DEVICE:
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_ENABLE:
      case MENU_ENUM_LABEL_MICROPHONE_DRIVER:
      case MENU_ENUM_LABEL_MICROPHONE_DEVICE:
#endif
         return 28;
      case MENU_ENUM_LABEL_INPUT_DRIVER:
      case MENU_ENUM_LABEL_JOYPAD_DRIVER:
         return 29;
      case MENU_ENUM_LABEL_RECORD_DRIVER:
      case MENU_ENUM_LABEL_MIDI_DRIVER:
         return 30;
      case MENU_ENUM_LABEL_UI_COMPANION_DRIVER:
         return 31;
      case MENU_ENUM_LABEL_BLUETOOTH_DRIVER:
      case MENU_ENUM_LABEL_WIFI_DRIVER:
         return 32;
      case MENU_ENUM_LABEL_CAMERA_DEVICE:
      case MENU_ENUM_LABEL_CAMERA_DRIVER:
      case MENU_ENUM_LABEL_LOCATION_DRIVER:
         return 33;

      /* Logging */
      case MENU_ENUM_LABEL_LOG_VERBOSITY:
      case MENU_ENUM_LABEL_FRONTEND_LOG_LEVEL:
      case MENU_ENUM_LABEL_LIBRETRO_LOG_LEVEL:
         return 34;
      case MENU_ENUM_LABEL_LOG_TO_FILE:
      case MENU_ENUM_LABEL_LOG_TO_FILE_TIMESTAMP:
         return 35;
      case MENU_ENUM_LABEL_PERFCNT_ENABLE:
         return 36;

      /* Saving */
      case MENU_ENUM_LABEL_SORT_SAVEFILES_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_PRECEDENCE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_SUBFOLDERS_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVEFILES_BY_CONTENT_PARENT_LOOKUP_ENABLE:
      case MENU_ENUM_LABEL_SAVEFILES_IN_CONTENT_DIR_ENABLE:
         return 37;
#ifdef HAVE_COMPRESSION
      case MENU_ENUM_LABEL_SAVE_FILE_COMPRESSION:
#endif
      case MENU_ENUM_LABEL_AUTOSAVE_INTERVAL:
      case MENU_ENUM_LABEL_BLOCK_SRAM_OVERWRITE:
         return 38;
      case MENU_ENUM_LABEL_SORT_SAVESTATES_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_PRECEDENCE:
      case MENU_ENUM_LABEL_SORT_SAVESTATES_BY_CONTENT_SUBFOLDERS_ENABLE:
      case MENU_ENUM_LABEL_SAVESTATES_IN_CONTENT_DIR_ENABLE:
         return 39;
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_SAVE:
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_LOAD:
         return 40;
      case MENU_ENUM_LABEL_SAVESTATE_SLOT_SIZE:
      case MENU_ENUM_LABEL_SAVESTATE_THUMBNAIL_ENABLE:
#ifdef HAVE_COMPRESSION
      case MENU_ENUM_LABEL_SAVESTATE_FILE_COMPRESSION:
#endif
         return 41;
      case MENU_ENUM_LABEL_SAVESTATE_AUTOMATIC_INTERVAL:
         return 312;
      case MENU_ENUM_LABEL_SAVESTATE_AUTO_INDEX:
      case MENU_ENUM_LABEL_SAVESTATE_MAX_KEEP:
         return 42;
      case MENU_ENUM_LABEL_REPLAY_AUTO_INDEX:
      case MENU_ENUM_LABEL_REPLAY_MAX_KEEP:
         return 313;
      case MENU_ENUM_LABEL_REPLAY_CHECKPOINT_INTERVAL:
      case MENU_ENUM_LABEL_REPLAY_CHECKPOINT_DESERIALIZE:
         return 43;
      case MENU_ENUM_LABEL_SORT_SCREENSHOTS_BY_CONTENT_ENABLE:
      case MENU_ENUM_LABEL_SCREENSHOTS_IN_CONTENT_DIR_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_GPU_SCREENSHOT:
         return 44;
      case MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG:
      case MENU_ENUM_LABEL_CONTENT_RUNTIME_LOG_AGGREGATE:
         return 45;
#if defined(HAVE_COMPRESSION) && defined(HAVE_RZSTD)
      case MENU_ENUM_LABEL_SAVE_COMPRESSION_CODEC:
         return 46;
#endif

      /* Playlists (runtime log settings are shared with Saving). */
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_NETWORK_ON_DEMAND_THUMBNAILS:
#endif
      case MENU_ENUM_LABEL_PLAYLIST_USE_FILENAME:
      case MENU_ENUM_LABEL_PLAYLIST_ALLOW_NON_PNG:
      case MENU_ENUM_LABEL_PLAYLIST_THUMBNAIL_OTHER_REGIONS:
         return 47;
      case MENU_ENUM_LABEL_PLAYLIST_ENTRY_ACTION:
      case MENU_ENUM_LABEL_MENU_SINGLECLICK_PLAYLISTS:
      case MENU_ENUM_LABEL_MENU_ALLOW_TABS_BACK:
         return 48;
      case MENU_ENUM_LABEL_HISTORY_LIST_ENABLE:
      case MENU_ENUM_LABEL_CONTENT_HISTORY_SIZE:
         return 49;
      case MENU_ENUM_LABEL_CONTENT_FAVORITES_SIZE:
         return 314;
      case MENU_ENUM_LABEL_OZONE_TRUNCATE_PLAYLIST_NAME:
      case MENU_ENUM_LABEL_OZONE_SORT_AFTER_TRUNCATE_PLAYLIST_NAME:
      case MENU_ENUM_LABEL_PLAYLIST_SORT_ALPHABETICAL:
         return 50;
      case MENU_ENUM_LABEL_PLAYLIST_PORTABLE_PATHS:
         return 315;
      case MENU_ENUM_LABEL_PLAYLIST_ENTRY_RENAME:
      case MENU_ENUM_LABEL_PLAYLIST_ENTRY_REMOVE:
         return 51;
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_INLINE_CORE_NAME:
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_HISTORY_ICONS:
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_ENTRY_IDX:
         return 52;
      case MENU_ENUM_LABEL_PLAYLIST_SHOW_SUBLABELS:
      case MENU_ENUM_LABEL_PLAYLIST_SUBLABEL_RUNTIME_TYPE:
      case MENU_ENUM_LABEL_PLAYLIST_SUBLABEL_LAST_PLAYED_STYLE:
         return 53;
      case MENU_ENUM_LABEL_PLAYLIST_FUZZY_ARCHIVE_MATCH:
         return 316;
      case MENU_ENUM_LABEL_SCAN_WITHOUT_CORE_MATCH:
      case MENU_ENUM_LABEL_SCAN_SERIAL_AND_CRC:
         return 54;
      case MENU_ENUM_LABEL_PLAYLIST_USE_OLD_FORMAT:
      case MENU_ENUM_LABEL_PLAYLIST_COMPRESSION:
         return 55;

      /* Core */
      case MENU_ENUM_LABEL_CORE_MANAGER_LIST:
#ifdef HAVE_CORE_SIGNATURES
      case MENU_ENUM_LABEL_CORE_SIGNATURE_CHECK:
#endif
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_UPDATER_SETTINGS:
#endif
         return 56;
      case MENU_ENUM_LABEL_CORE_FIRMWARE_NOTIFICATION_ENABLE:
         return 328;
      case MENU_ENUM_LABEL_CORE_INFO_CACHE_ENABLE:
      case MENU_ENUM_LABEL_CORE_INFO_SAVESTATE_BYPASS:
         return 57;
      case MENU_ENUM_LABEL_SYSTEMFILES_IN_CONTENT_DIR_ENABLE:
         return 329;
      case MENU_ENUM_LABEL_CORE_OPTION_CATEGORY_ENABLE:
         return 58;
      case MENU_ENUM_LABEL_DRIVER_SWITCH_ENABLE:
         return 330;
      case MENU_ENUM_LABEL_VIDEO_ALLOW_ROTATE:
      case MENU_ENUM_LABEL_VIDEO_SHARED_CONTEXT:
         return 59;
      case MENU_ENUM_LABEL_DUMMY_ON_CORE_SHUTDOWN:
#ifndef HAVE_DYNAMIC
      case MENU_ENUM_LABEL_ALWAYS_RELOAD_CORE_ON_RUN_CONTENT:
#endif
         return 60;

      /* Configuration */
      case MENU_ENUM_LABEL_CONFIG_SAVE_ON_EXIT:
      case MENU_ENUM_LABEL_REMAP_SAVE_ON_EXIT:
         return 61;
      case MENU_ENUM_LABEL_GAME_SPECIFIC_OPTIONS:
      case MENU_ENUM_LABEL_AUTO_OVERRIDES_ENABLE:
      case MENU_ENUM_LABEL_AUTO_REMAPS_ENABLE:
      case MENU_ENUM_LABEL_INITIAL_DISK_CHANGE_ENABLE:
         return 62;
      case MENU_ENUM_LABEL_CONFIG_SAVE_MINIMAL:
         return 317;
      case MENU_ENUM_LABEL_GLOBAL_CORE_OPTIONS:
         return 63;

      /* Recording */
      case MENU_ENUM_LABEL_VIDEO_RECORD_QUALITY:
      case MENU_ENUM_LABEL_RECORD_CONFIG:
         return 318;
      case MENU_ENUM_LABEL_VIDEO_RECORD_THREADS:
         return 64;
      case MENU_ENUM_LABEL_VIDEO_POST_FILTER_RECORD:
      case MENU_ENUM_LABEL_VIDEO_GPU_RECORD:
      case MENU_ENUM_LABEL_VIDEO_RECORD_GAME_ONLY:
         return 65;
      case MENU_ENUM_LABEL_VIDEO_RECORD_ALLOW_FRAME_DROP:
      case MENU_ENUM_LABEL_VIDEO_RECORD_HW_ENCODER:
      case MENU_ENUM_LABEL_VIDEO_RECORD_FIFO_FRAMES:
         return 66;
      case MENU_ENUM_LABEL_STREAMING_MODE:
         return 319;
      case MENU_ENUM_LABEL_VIDEO_STREAM_QUALITY:
      case MENU_ENUM_LABEL_STREAM_CONFIG:
         return 67;
      case MENU_ENUM_LABEL_STREAMING_TITLE:
      case MENU_ENUM_LABEL_STREAMING_URL:
      case MENU_ENUM_LABEL_UDP_STREAM_PORT:
         return 68;
#ifdef HAVE_PYROWAVE
      case MENU_ENUM_LABEL_PYROWAVE_DISCOVERY_ENABLE:
      case MENU_ENUM_LABEL_PYROWAVE_FULL_OUTPUT:
      case MENU_ENUM_LABEL_PYROWAVE_DEVICE_NAME:
      case MENU_ENUM_LABEL_PYROWAVE_SHADER_DIRECTORY:
         return 69;
      case MENU_ENUM_LABEL_PYROWAVE_ACCEPT:
      case MENU_ENUM_LABEL_PYROWAVE_DECLINE:
      case MENU_ENUM_LABEL_PYROWAVE_STOP:
      case MENU_ENUM_LABEL_PYROWAVE_SEND:
         return 70;
#endif

      /* Network */
      case MENU_ENUM_LABEL_NETPLAY_PUBLIC_ANNOUNCE:
         return 320;
      case MENU_ENUM_LABEL_NETPLAY_USE_MITM_SERVER:
      case MENU_ENUM_LABEL_NETPLAY_MITM_SERVER:
      case MENU_ENUM_LABEL_NETPLAY_CUSTOM_MITM_SERVER:
         return 71;
      case MENU_ENUM_LABEL_NETPLAY_IP_ADDRESS:
      case MENU_ENUM_LABEL_NETPLAY_TCP_UDP_PORT:
         return 321;
      case MENU_ENUM_LABEL_NETPLAY_MAX_CONNECTIONS:
      case MENU_ENUM_LABEL_NETPLAY_MAX_PING:
         return 72;
      case MENU_ENUM_LABEL_NETPLAY_PASSWORD:
      case MENU_ENUM_LABEL_NETPLAY_SPECTATE_PASSWORD:
         return 322;
      case MENU_ENUM_LABEL_NETPLAY_START_AS_SPECTATOR:
         return 73;
      case MENU_ENUM_LABEL_NETPLAY_FADE_CHAT:
      case MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_NAME:
      case MENU_ENUM_LABEL_NETPLAY_CHAT_COLOR_MSG:
         return 74;
      case MENU_ENUM_LABEL_NETPLAY_ALLOW_PAUSING:
      case MENU_ENUM_LABEL_NETPLAY_ANALOG_JOYPADS:
         return 75;
      case MENU_ENUM_LABEL_NETPLAY_LOCKSTEP:
      case MENU_ENUM_LABEL_NETPLAY_LINK:
      case MENU_ENUM_LABEL_NETPLAY_ALLOW_SLAVES:
      case MENU_ENUM_LABEL_NETPLAY_REQUIRE_SLAVES:
         return 76;
      case MENU_ENUM_LABEL_NETPLAY_CHECK_FRAMES:
         return 323;
      case MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_MIN:
      case MENU_ENUM_LABEL_NETPLAY_INPUT_LATENCY_FRAMES_RANGE:
         return 77;
      case MENU_ENUM_LABEL_NETPLAY_NAT_TRAVERSAL:
         return 78;
      case MENU_ENUM_LABEL_NETPLAY_SHARE_DIGITAL:
      case MENU_ENUM_LABEL_NETPLAY_SHARE_ANALOG:
         return 324;
      case MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES:
         return 79;
      case MENU_ENUM_LABEL_NETWORK_CMD_ENABLE:
      case MENU_ENUM_LABEL_NETWORK_CMD_PORT:
         return 80;
#ifdef HAVE_MCP
      case MENU_ENUM_LABEL_MCP_SERVER_ENABLE:
      case MENU_ENUM_LABEL_MCP_SERVER_PORT:
      case MENU_ENUM_LABEL_MCP_SERVER_TOKEN:
         return 81;
#endif
      case MENU_ENUM_LABEL_NETWORK_REMOTE_ENABLE:
      case MENU_ENUM_LABEL_NETWORK_REMOTE_PORT:
#ifdef HAVE_NETWORKGAMEPAD
      case MENU_ENUM_LABEL_NETWORK_REMOTE_FIRST_SENDER:
#endif
      case MENU_ENUM_LABEL_NETWORK_REMOTE_USERS:
         return 82;
      case MENU_ENUM_LABEL_STDIN_CMD_ENABLE:
         return 83;

#ifdef HAVE_CHEEVOS
      /* Achievements */
      case MENU_ENUM_LABEL_CHEEVOS_ENABLE:
         return 331;
      case MENU_ENUM_LABEL_CHEEVOS_USERNAME:
      case MENU_ENUM_LABEL_CHEEVOS_PASSWORD:
         return 84;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_SETTINGS:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SETTINGS:
         return 85;
      case MENU_ENUM_LABEL_CHEEVOS_HARDCORE_MODE_ENABLE:
      case MENU_ENUM_LABEL_CHEEVOS_LEADERBOARDS_ENABLE:
         return 86;
      case MENU_ENUM_LABEL_CHEEVOS_RICHPRESENCE_ENABLE:
      case MENU_ENUM_LABEL_CHEEVOS_BADGES_ENABLE:
         return 87;
      case MENU_ENUM_LABEL_CHEEVOS_TEST_UNOFFICIAL:
         return 88;
#ifdef HAVE_AUDIOMIXER
      case MENU_ENUM_LABEL_CHEEVOS_UNLOCK_SOUND_ENABLE:
#endif
#ifdef HAVE_SCREENSHOTS
      case MENU_ENUM_LABEL_CHEEVOS_AUTO_SCREENSHOT:
#endif
#if defined(HAVE_AUDIOMIXER) || defined(HAVE_SCREENSHOTS)
         return 89;
#endif
#endif

      /* Accessibility */
      case MENU_ENUM_LABEL_ACCESSIBILITY_ENABLED:
      case MENU_ENUM_LABEL_ACCESSIBILITY_NARRATOR_SPEECH_SPEED:
         return 90;

      /* User */
      case MENU_ENUM_LABEL_PRIVACY_SETTINGS:
      case MENU_ENUM_LABEL_ACCOUNTS_LIST:
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
      case MENU_ENUM_LABEL_KEYCHAIN_PASSPHRASE:
#endif
         return 91;

      /* Directory */
      case MENU_ENUM_LABEL_RGUI_BROWSER_DIRECTORY:
      case MENU_ENUM_LABEL_CACHE_DIRECTORY:
      case MENU_ENUM_LABEL_SYSTEM_DIRECTORY:
         return 92;
      case MENU_ENUM_LABEL_SAVEFILE_DIRECTORY:
      case MENU_ENUM_LABEL_SAVESTATE_DIRECTORY:
         return 93;
      case MENU_ENUM_LABEL_LIBRETRO_DIR_PATH:
      case MENU_ENUM_LABEL_LIBRETRO_INFO_PATH:
         return 325;
      case MENU_ENUM_LABEL_RGUI_CONFIG_DIRECTORY:
         return 94;
      case MENU_ENUM_LABEL_CORE_ASSETS_DIRECTORY:
         return 326;
      case MENU_ENUM_LABEL_ASSETS_DIRECTORY:
      case MENU_ENUM_LABEL_THUMBNAILS_DIRECTORY:
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPERS_DIRECTORY:
         return 95;
#ifdef HAVE_CHEATS
      case MENU_ENUM_LABEL_CHEAT_DATABASE_PATH:
      case MENU_ENUM_LABEL_CHEAT_USER_PATH:
#endif
      case MENU_ENUM_LABEL_CONTENT_DATABASE_DIRECTORY:
         return 96;
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_DIR:
#endif
#ifdef HAVE_DSP_FILTER
      case MENU_ENUM_LABEL_AUDIO_FILTER_DIR:
#endif
      case MENU_ENUM_LABEL_VIDEO_SHADER_DIR:
         return 97;
      case MENU_ENUM_LABEL_RECORDING_OUTPUT_DIRECTORY:
      case MENU_ENUM_LABEL_RECORDING_CONFIG_DIRECTORY:
         return 98;
      case MENU_ENUM_LABEL_OVERLAY_DIRECTORY:
      case MENU_ENUM_LABEL_OSK_OVERLAY_DIRECTORY:
         return 99;
      case MENU_ENUM_LABEL_JOYPAD_AUTOCONFIG_DIR:
      case MENU_ENUM_LABEL_INPUT_REMAPPING_DIRECTORY:
         return 100;
      case MENU_ENUM_LABEL_PLAYLIST_DIRECTORY:
      case MENU_ENUM_LABEL_CONTENT_FAVORITES_DIRECTORY:
         return 327;
      case MENU_ENUM_LABEL_CONTENT_HISTORY_DIRECTORY:
      case MENU_ENUM_LABEL_CONTENT_IMAGE_HISTORY_DIRECTORY:
      case MENU_ENUM_LABEL_CONTENT_MUSIC_HISTORY_DIRECTORY:
      case MENU_ENUM_LABEL_CONTENT_VIDEO_HISTORY_DIRECTORY:
         return 101;
      case MENU_ENUM_LABEL_RUNTIME_LOG_DIRECTORY:
      case MENU_ENUM_LABEL_LOG_DIR:
         return 102;

      /* Camera */
      case MENU_ENUM_LABEL_CAMERA_ALLOW:
      case MENU_ENUM_LABEL_CAMERA_PREVIEW:
         return 103;
#ifdef HAVE_GFX_WIDGETS
      case MENU_ENUM_LABEL_CAMERA_PIP:
      case MENU_ENUM_LABEL_CAMERA_PIP_CORNER:
      case MENU_ENUM_LABEL_CAMERA_PIP_SIZE:
         return 104;
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN:
      case MENU_ENUM_LABEL_WIN32_POWER_PLAN_IDLE_DISABLE:
         return 105;
#endif

      /* Video > Scaling */
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_AXIS:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_SCALING:
         return 106;
      case MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX:
      case MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO:
         return 332;
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT:
         return 107;
#ifdef HAVE_COCOATOUCH
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_LEFT:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_RIGHT:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_TOP:
      case MENU_ENUM_LABEL_VIDEO_IOS_MARGIN_BOTTOM:
         return 108;
#endif
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_X:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_Y:
#ifdef RARCH_MOBILE
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_X:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_Y:
#endif
         return 109;
#ifdef HAVE_TEMPORAL_UPSCALER
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_QUALITY:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_SHARPNESS:
      case MENU_ENUM_LABEL_VIDEO_DLSS_NR_SETTINGS:
         return 110;
      case MENU_ENUM_LABEL_VIDEO_DLSS_DIRECTORY:
      case MENU_ENUM_LABEL_VIDEO_FSR_DIRECTORY:
      case MENU_ENUM_LABEL_VIDEO_XESS_DIRECTORY:
         return 111;
#endif
      case MENU_ENUM_LABEL_VIDEO_VI_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_VFILTER:
      case MENU_ENUM_LABEL_VIDEO_SMOOTH:
         return 112;
      case MENU_ENUM_LABEL_VIDEO_CROP_OVERSCAN:
      case MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_TOP:
      case MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_BOTTOM:
         return 113;

      /* Video > Output */
      case MENU_ENUM_LABEL_VIDEO_SWAPCHAIN_BIT_DEPTH:
      case MENU_ENUM_LABEL_VIDEO_HW_DECODE:
#if defined(_WIN32) && !defined(__WINRT__)
      case MENU_ENUM_LABEL_VIDEO_DXGI_PRESENT:
#endif
         return 119;
#ifdef WIIU
      case MENU_ENUM_LABEL_VIDEO_WIIU_PREFER_DRC:
#endif
      case MENU_ENUM_LABEL_VIDEO_ROTATION:
      case MENU_ENUM_LABEL_SCREEN_ORIENTATION:
      case MENU_ENUM_LABEL_SCREEN_RESOLUTION:
         return 120;
#ifdef HAVE_WINDOW_OFFSET
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OFFSET_X:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OFFSET_Y:
         return 121;
#endif
      case MENU_ENUM_LABEL_PAL60_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_GAMMA:
      case MENU_ENUM_LABEL_VIDEO_SOFT_FILTER:
      case MENU_ENUM_LABEL_VIDEO_FILTER_FLICKER:
         return 122;
#if defined(DINGUX) && defined(DINGUX_BETA)
      case MENU_ENUM_LABEL_VIDEO_DINGUX_REFRESH_RATE:
#endif
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE:
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_POLLED:
      case MENU_ENUM_LABEL_VIDEO_REFRESH_RATE_AUTO:
      case MENU_ENUM_LABEL_VIDEO_FRAME_TIME_SAMPLE_FROM_DISPLAY:
         return 123;
      case MENU_ENUM_LABEL_VIDEO_AUTOSWITCH_REFRESH_RATE:
      case MENU_ENUM_LABEL_VIDEO_AUTOSWITCH_PAL_THRESHOLD:
         return 124;

      /* Video > Windowed Mode */
      case MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN:
         return 125;
      case MENU_ENUM_LABEL_VIDEO_SCALE:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX:
         return 126;
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_VRR_WORKAROUND:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_SHOW_DECORATIONS:
      case MENU_ENUM_LABEL_UI_MENUBAR_ENABLE:
         return 127;

      /* Video > Fullscreen Mode */
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN:
      case MENU_ENUM_LABEL_VIDEO_WINDOWED_FULLSCREEN:
      case MENU_ENUM_LABEL_VIDEO_FSE_NEGOTIATION:
         return 128;
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X:
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y:
#ifdef __WINRT__
      case MENU_ENUM_LABEL_VIDEO_FORCE_RESOLUTION:
#endif
         return 129;

      /* Audio > Output */
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY:
      case MENU_ENUM_LABEL_AUDIO_RESAMPLER_HQ_OVERSAMPLING:
         return 130;
      case MENU_ENUM_LABEL_AUDIO_FASTPATH_S16:
      case MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION:
         return 131;
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_LAYOUT:
      case MENU_ENUM_LABEL_AUDIO_HEADPHONE_VIRTUAL_SURROUND:
         return 132;
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_AUDIO_WASAPI_EXCLUSIVE_MODE:
      case MENU_ENUM_LABEL_AUDIO_WASAPI_SH_BUFFER_LENGTH:
         return 133;
#endif
#ifdef HAVE_ASIO
      case MENU_ENUM_LABEL_AUDIO_ASIO_OUTPUT_CHANNEL:
      case MENU_ENUM_LABEL_AUDIO_ASIO_CONTROL_PANEL:
         return 134;
#endif

      /* Audio > Synchronization */
      case MENU_ENUM_LABEL_AUDIO_SYNC:
      case MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW:
      case MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA:
      case MENU_ENUM_LABEL_AUDIO_SINK_RATE_ESTIMATION:
         return 135;
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_TIME_STRETCH:
      case MENU_ENUM_LABEL_AUDIO_TIME_STRETCH_LOWPASS:
         return 136;
#endif

#ifdef HAVE_MICROPHONE
      /* Audio > Microphone */
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_DRIVER:
      case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_QUALITY:
         return 137;
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_EXCLUSIVE_MODE:
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_FLOAT_FORMAT:
      case MENU_ENUM_LABEL_MICROPHONE_WASAPI_SH_BUFFER_LENGTH:
         return 138;
#endif
#endif

#ifdef HAVE_AUDIOMIXER
      /* Audio > Menu Sounds */
      case MENU_ENUM_LABEL_AUDIO_ENABLE_MENU:
         return 139;
      case MENU_ENUM_LABEL_MENU_SOUND_OK:
      case MENU_ENUM_LABEL_MENU_SOUND_CANCEL:
      case MENU_ENUM_LABEL_MENU_SOUND_NOTICE:
         return 140;
      case MENU_ENUM_LABEL_MENU_SOUND_BGM:
         return 141;
      case MENU_ENUM_LABEL_MENU_SOUND_SCROLL:
         return 142;
#endif

      /* User Interface > Appearance */
      case MENU_ENUM_LABEL_MENU_SCALE_FACTOR:
      case MENU_ENUM_LABEL_OZONE_PADDING_FACTOR:
      case MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY:
      case MENU_ENUM_LABEL_MENU_HDR_BRIGHTNESS_NITS:
#ifndef RARCH_MOBILE
      case MENU_ENUM_LABEL_MENU_PIX16_LAYOUT:
#endif
         return 143;
      case MENU_ENUM_LABEL_XMB_RIBBON_ENABLE:
      case MENU_ENUM_LABEL_XMB_RIBBON_OPACITY:
      case MENU_ENUM_LABEL_XMB_RIBBON_BLOOM_ENABLE:
      case MENU_ENUM_LABEL_XMB_RIBBON_PARTICLES_ENABLE:
         return 144;
      case MENU_ENUM_LABEL_XMB_THEME:
      case MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME:
      case MENU_ENUM_LABEL_XMB_ALPHA_FACTOR:
      case MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME:
      case MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME:
      case MENU_ENUM_LABEL_MATERIALUI_CUTIE_HIGHLIGHT:
      case MENU_ENUM_LABEL_RGUI_MENU_COLOR_THEME:
      case MENU_ENUM_LABEL_RGUI_MENU_THEME_PRESET:
      case MENU_ENUM_LABEL_MENU_USE_PREFERRED_SYSTEM_COLOR_THEME:
         return 145;
      case MENU_ENUM_LABEL_MENU_PIX16_BOOT_SCREEN:
      case MENU_ENUM_LABEL_MENU_PIX16_START_SCREEN:
         return 146;
      case MENU_ENUM_LABEL_MENU_PIX16_BUTTON_STYLE:
         return 359;
      case MENU_ENUM_LABEL_MENU_PIX16_TRANSITION:
         return 147;
      case MENU_ENUM_LABEL_MENU_PIX16_BACKGROUND:
      case MENU_ENUM_LABEL_MENU_PIX16_PALETTE:
         return 148;
      case MENU_ENUM_LABEL_MENU_PIX16_REDUCED_MOTION:
         return 149;
      case MENU_ENUM_LABEL_MENU_WALLPAPER:
      case MENU_ENUM_LABEL_DYNAMIC_WALLPAPER:
      case MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY:
         return 150;
      case MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT:
      case MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT_SPEED:
      case MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT_SCREENSAVER:
         return 151;
      case MENU_ENUM_LABEL_MENU_RGUI_BACKGROUND_FILLER_THICKNESS_ENABLE:
      case MENU_ENUM_LABEL_MENU_RGUI_BORDER_FILLER_ENABLE:
      case MENU_ENUM_LABEL_MENU_RGUI_BORDER_FILLER_THICKNESS_ENABLE:
         return 152;
      case MENU_ENUM_LABEL_MENU_RGUI_FULL_WIDTH_LAYOUT:
      case MENU_ENUM_LABEL_MENU_RGUI_TRANSPARENCY:
      case MENU_ENUM_LABEL_MENU_LINEAR_FILTER:
      case MENU_ENUM_LABEL_MENU_RGUI_INTERNAL_UPSCALE_LEVEL:
         return 334;
      case MENU_ENUM_LABEL_MENU_RGUI_ASPECT_RATIO:
      case MENU_ENUM_LABEL_MENU_RGUI_ASPECT_RATIO_LOCK:
         return 153;
      case MENU_ENUM_LABEL_MENU_XMB_VERTICAL_FADE_FACTOR:
      case MENU_ENUM_LABEL_MENU_XMB_SHOW_HORIZONTAL_LIST:
         return 335;
      case MENU_ENUM_LABEL_MENU_XMB_SHOW_TITLE_HEADER:
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN:
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET:
         return 154;
      case MENU_ENUM_LABEL_XMB_CONTROLS_AUTO:
      case MENU_ENUM_LABEL_XMB_CONTROLS:
         return 336;
      case MENU_ENUM_LABEL_XMB_LAYOUT:
         return 155;
      case MENU_ENUM_LABEL_MENU_RGUI_SHADOWS:
      case MENU_ENUM_LABEL_XMB_SHADOWS_ENABLE:
      case MENU_ENUM_LABEL_XMB_SELECTION_GLOW:
      case MENU_ENUM_LABEL_XMB_PLASTIC_EFFECT_ENABLE:
      case MENU_ENUM_LABEL_MENU_BACKDROP_BLUR:
      case MENU_ENUM_LABEL_MENU_TEXTURE_MIPMAPPING:
      case MENU_ENUM_LABEL_MENU_ICON_RESOLUTION:
         return 156;
      case MENU_ENUM_LABEL_MATERIALUI_ICONS_ENABLE:
      case MENU_ENUM_LABEL_MATERIALUI_PLAYLIST_ICONS_ENABLE:
      case MENU_ENUM_LABEL_XMB_TITLE_ICONS:
      case MENU_ENUM_LABEL_XMB_ENTRY_ICONS:
      case MENU_ENUM_LABEL_XMB_SWITCH_ICONS:
      case MENU_ENUM_LABEL_XMB_CURRENT_MENU_ICON:
      case MENU_ENUM_LABEL_MENU_RGUI_SWITCH_ICONS:
      case MENU_ENUM_LABEL_MATERIALUI_SWITCH_ICONS:
      case MENU_ENUM_LABEL_OZONE_CUSTOM_ICONS:
      case MENU_ENUM_LABEL_MATERIALUI_CUSTOM_ICONS:
         return 157;
      case MENU_ENUM_LABEL_OZONE_MAIN_MENU_LAYOUT:
      case MENU_ENUM_LABEL_OZONE_HEADER_ICON:
      case MENU_ENUM_LABEL_OZONE_HEADER_SEPARATOR:
         return 158;
      case MENU_ENUM_LABEL_OZONE_SHOW_SIDEBAR:
      case MENU_ENUM_LABEL_OZONE_COLLAPSE_SIDEBAR:
         return 337;
      case MENU_ENUM_LABEL_OZONE_PLAYLIST_COVER_LIST:
         return 159;
      case MENU_ENUM_LABEL_OZONE_REDUCE_MOTION:
      case MENU_ENUM_LABEL_MATERIALUI_MENU_TRANSITION_ANIMATION:
      case MENU_ENUM_LABEL_MENU_HORIZONTAL_ANIMATION:
      case MENU_ENUM_LABEL_MENU_XMB_ANIMATION_HORIZONTAL_HIGHLIGHT:
      case MENU_ENUM_LABEL_MENU_XMB_ANIMATION_OPENING_MAIN_MENU:
      case MENU_ENUM_LABEL_MENU_XMB_ANIMATION_MOVE_UP_DOWN:
         return 160;
      case MENU_ENUM_LABEL_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION:
         return 338;
      case MENU_ENUM_LABEL_MATERIALUI_SHOW_NAV_BAR:
      case MENU_ENUM_LABEL_MATERIALUI_AUTO_ROTATE_NAV_BAR:
         return 161;
      case MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT:
      case MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_LANDSCAPE:
         return 339;
      case MENU_ENUM_LABEL_MATERIALUI_DUAL_THUMBNAIL_LIST_VIEW_ENABLE:
      case MENU_ENUM_LABEL_MATERIALUI_THUMBNAIL_BACKGROUND_ENABLE:
         return 162;
      case MENU_ENUM_LABEL_MENU_RGUI_INLINE_THUMBNAILS:
      case MENU_ENUM_LABEL_THUMBNAILS:
      case MENU_ENUM_LABEL_LEFT_THUMBNAILS:
      case MENU_ENUM_LABEL_ICON_THUMBNAILS:
      case MENU_ENUM_LABEL_XMB_VERTICAL_THUMBNAILS:
         return 163;
      case MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_OZONE_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD:
         return 164;
      case MENU_ENUM_LABEL_MENU_RGUI_SWAP_THUMBNAILS:
      case MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DOWNSCALER:
      case MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DITHER:
      case MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DELAY:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_BACKGROUND_ENABLE:
         return 165;
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_AUDIO:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_THREADS:
         return 166;
      case MENU_ENUM_LABEL_XMB_FONT:
      case MENU_ENUM_LABEL_OZONE_FONT:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_GLOBAL:
         return 340;
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_TITLE:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_SIDEBAR:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_LABEL:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_SUBLABEL:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_TIME:
      case MENU_ENUM_LABEL_OZONE_FONT_SCALE_FACTOR_FOOTER:
         return 167;
      case MENU_ENUM_LABEL_MENU_FONT_COLOR_RED:
      case MENU_ENUM_LABEL_MENU_FONT_COLOR_GREEN:
      case MENU_ENUM_LABEL_MENU_FONT_COLOR_BLUE:
         return 168;
      case MENU_ENUM_LABEL_MENU_CHANGED_SETTING_SOURCE:
      case MENU_ENUM_LABEL_MENU_CHANGED_SETTING_COLOR:
         return 169;
      case MENU_ENUM_LABEL_MENU_TICKER_TYPE:
      case MENU_ENUM_LABEL_MENU_TICKER_SPEED:
      case MENU_ENUM_LABEL_MENU_TICKER_SMOOTH:
         return 341;
      case MENU_ENUM_LABEL_MENU_SHOW_FULL_PATHS:
      case MENU_ENUM_LABEL_OZONE_SCROLL_CONTENT_METADATA:
      case MENU_ENUM_LABEL_MENU_RGUI_EXTENDED_ASCII:
         return 170;
      case MENU_ENUM_LABEL_TIMEDATE_MODE:
      case MENU_ENUM_LABEL_TIMEDATE_12HOUR:
      case MENU_ENUM_LABEL_TIMEDATE_STYLE:
      case MENU_ENUM_LABEL_TIMEDATE_DATE_SEPARATOR:
         return 171;

      /* User Interface > Menu Item Visibility */
      case MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS:
      case MENU_ENUM_LABEL_SETTINGS_VIEWS_SETTINGS:
         return 172;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CORE:
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT:
      case MENU_ENUM_LABEL_MENU_SHOW_START_SESSION:
         return 342;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_DISC:
      case MENU_ENUM_LABEL_MENU_SHOW_DUMP_DISC:
#if defined(HAVE_CDROM) && defined(HAVE_LAKKA)
      case MENU_ENUM_LABEL_MENU_SHOW_EJECT_DISC:
#endif
         return 173;
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLISTS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_PLAYLIST_TABS:
         return 343;
      case MENU_ENUM_LABEL_CONTENT_SHOW_HISTORY:
         return 344;
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_FAVORITES_FIRST:
         return 174;
      case MENU_ENUM_LABEL_CONTENT_SHOW_IMAGES:
      case MENU_ENUM_LABEL_CONTENT_SHOW_MUSIC:
      case MENU_ENUM_LABEL_CONTENT_SHOW_VIDEO:
         return 175;
      case MENU_ENUM_LABEL_CONTENT_SHOW_NETPLAY:
      case MENU_ENUM_LABEL_CONTENT_SHOW_ADD_ENTRY:
#ifdef HAVE_DYNAMIC
      case MENU_ENUM_LABEL_CONTENT_SHOW_CONTENTLESS_CORES:
#endif
      case MENU_ENUM_LABEL_CONTENT_SHOW_EXPLORE:
         return 176;
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_SETTINGS_PASSWORD:
         return 177;
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_MENU_SHOW_ONLINE_UPDATER:
      case MENU_ENUM_LABEL_MENU_SHOW_CORE_UPDATER:
#endif
#ifdef HAVE_MIST
      case MENU_ENUM_LABEL_MENU_SHOW_CORE_MANAGER_STEAM:
#endif
      case MENU_ENUM_LABEL_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_MENU_SHOW_CONFIGURATIONS:
      case MENU_ENUM_LABEL_SHOW_WIMP:
         return 178;
#if !TARGET_OS_IPHONE
      case MENU_ENUM_LABEL_MENU_SHOW_QUIT_RETROARCH:
      case MENU_ENUM_LABEL_MENU_SHOW_RESTART_RETROARCH:
#endif
      case MENU_ENUM_LABEL_MENU_SHOW_REBOOT:
      case MENU_ENUM_LABEL_MENU_SHOW_SHUTDOWN:
         return 179;
      case MENU_ENUM_LABEL_TIMEDATE_ENABLE:
      case MENU_ENUM_LABEL_BATTERY_LEVEL_ENABLE:
      case MENU_ENUM_LABEL_CORE_ENABLE:
         return 180;
      case MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS:
      case MENU_ENUM_LABEL_MENU_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY:
         return 181;
      case MENU_ENUM_LABEL_MENU_SHOW_CONFIRM:
      case MENU_ENUM_LABEL_RGUI_SHOW_START_SCREEN:
         return 182;

      /* Menu Item Visibility > Quick Menu */
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESUME_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESTART_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CLOSE_CONTENT:
         return 183;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE:
         return 345;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
         return 184;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CORE_OPTIONS_FLUSH:
         return 346;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CONTROLS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SCALING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_HDR:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_SCREENS:
         return 185;
#ifdef HAVE_SCREENSHOTS
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_TAKE_SCREENSHOT:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_RECORDING:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_STREAMING:
         return 186;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_FAVORITES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_PLAYLIST:
         return 187;
      case MENU_ENUM_LABEL_CONTENT_SHOW_OVERLAYS:
      case MENU_ENUM_LABEL_CONTENT_SHOW_LATENCY:
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_CONTENT_SHOW_REWIND:
#endif
         return 188;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES:
         return 189;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CHEATS:
#ifdef HAVE_GAME_AI
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_AI:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SHADERS:
         return 190;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SET_CORE_ASSOCIATION:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESET_CORE_ASSOCIATION:
         return 191;
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_DOWNLOAD_THUMBNAILS:
#endif
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_INFORMATION:
         return 192;

      /* On-Screen Notifications */
      case MENU_ENUM_LABEL_ONSCREEN_NOTIFICATIONS_VIEWS_SETTINGS:
         return 347;
      case MENU_ENUM_LABEL_VIDEO_FONT_ENABLE:
         return 193;
      case MENU_ENUM_LABEL_MENU_WIDGETS_ENABLE:
         return 348;
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_AUTO:
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR:
#if !(defined(RARCH_CONSOLE) || defined(RARCH_MOBILE))
      case MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR_WINDOWED:
#endif
         return 194;
      case MENU_ENUM_LABEL_VIDEO_FONT_PATH:
      case MENU_ENUM_LABEL_VIDEO_FONT_SIZE:
         return 195;
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_X:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y:
         return 196;
      case MENU_ENUM_LABEL_VALUE_PICKER_NOTIFICATION:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_RED:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_GREEN:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_COLOR_BLUE:
         return 197;
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_ENABLE:
      case MENU_ENUM_LABEL_VALUE_PICKER_BACKGROUND:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_RED:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_GREEN:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_BLUE:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY:
         return 198;

      /* Notification Visibility */
      case MENU_ENUM_LABEL_FPS_SHOW:
      case MENU_ENUM_LABEL_FPS_UPDATE_INTERVAL:
         return 349;
      case MENU_ENUM_LABEL_FRAMECOUNT_SHOW:
         return 199;
      case MENU_ENUM_LABEL_MEMORY_SHOW:
      case MENU_ENUM_LABEL_MEMORY_UPDATE_INTERVAL:
         return 200;
      case MENU_ENUM_LABEL_TIME_SHOW:
         return 350;
      case MENU_ENUM_LABEL_STATISTICS_SHOW:
      case MENU_ENUM_LABEL_STATISTICS_HIDE_IN_MENU:
         return 201;
      case MENU_ENUM_LABEL_MENU_SHOW_LOAD_CONTENT_ANIMATION:
         return 351;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_WHEN_MENU_IS_ALIVE:
         return 202;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_AUTOCONFIG_FAILS:
         return 203;
#ifdef HAVE_CHEATS
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CHEATS_APPLIED:
#endif
#ifdef HAVE_PATCH
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_PATCH_APPLIED:
#endif
#ifdef HAVE_CORE_SIGNING_TEST_KEY
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CORE_SIGNING_TEST_KEY:
#endif
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_REMAP_LOAD:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_CONFIG_OVERRIDE_LOAD:
         return 204;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SET_INITIAL_DISK:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_DISK_CONTROL:
         return 205;
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SAVE_STATE:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_FAST_FORWARD:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_REFRESH_RATE:
         return 206;
#ifdef HAVE_SCREENSHOTS
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT:
#ifdef HAVE_GFX_WIDGETS
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_DURATION:
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_FLASH:
#endif
         return 208;
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_GFX_WIDGETS)
      case MENU_ENUM_LABEL_NETPLAY_PING_SHOW:
#endif
#ifdef HAVE_NETWORKING
      case MENU_ENUM_LABEL_NOTIFICATION_SHOW_NETPLAY_EXTRA:
         return 207;
#endif

#ifdef HAVE_OVERLAY
      /* User Interface > On-Screen Overlay */
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ENABLE:
      case MENU_ENUM_LABEL_OVERLAY_AUTOLOAD_PREFERRED:
      case MENU_ENUM_LABEL_OVERLAY_PRESET:
      case MENU_ENUM_LABEL_OVERLAY_OPACITY:
         return 209;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_BEHIND_MENU:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_TOUCH_SCREEN:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_IN_MENU:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_HIDE_WHEN_GAMEPAD_CONNECTED:
         return 210;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS_PORT:
         return 352;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_MOUSE_CURSOR:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ALLOW_ANIMATED_IMAGES:
         return 211;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY:
         return 353;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_METHOD:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD:
         return 354;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE:
         return 212;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_ROTATE:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_AUTO_SCALE:
         return 213;
      case MENU_ENUM_LABEL_OVERLAY_SCALE_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE:
         return 355;
      case MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE:
         return 356;
      case MENU_ENUM_LABEL_OVERLAY_X_OFFSET_LANDSCAPE:
      case MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE:
         return 214;
      case MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT:
         return 357;
      case MENU_ENUM_LABEL_OVERLAY_X_SEPARATION_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT:
         return 358;
      case MENU_ENUM_LABEL_OVERLAY_X_OFFSET_PORTRAIT:
      case MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT:
         return 215;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_POINTER_ENABLE:
      case MENU_ENUM_LABEL_OVERLAY_LIGHTGUN_SETTINGS:
      case MENU_ENUM_LABEL_OVERLAY_MOUSE_SETTINGS:
         return 216;
      case MENU_ENUM_LABEL_OSK_OVERLAY_SETTINGS:
         return 217;

      /* Overlay Lightgun */
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_PORT:
         return 218;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_ON_TOUCH:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_DELAY:
         return 219;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TWO_TOUCH_INPUT:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_THREE_TOUCH_INPUT:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_FOUR_TOUCH_INPUT:
         return 220;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_ALLOW_OFFSCREEN:
         return 221;

      /* Overlay Mouse */
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SPEED:
         return 222;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_TO_DRAG:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC:
         return 223;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_TO_DRAG:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC:
         return 224;
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_ALT_TWO_TOUCH_INPUT:
         return 225;

      /* Keyboard Overlay */
      case MENU_ENUM_LABEL_OSK_OVERLAY_PRESET:
         return 226;
      case MENU_ENUM_LABEL_OSK_OVERLAY_THEME:
      case MENU_ENUM_LABEL_INPUT_OSK_OVERLAY_AUTO_SCALE:
      case MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY:
         return 227;
#endif

#ifdef HAVE_CHEEVOS
      /* Achievements > Appearance */
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_ANCHOR:
         return 228;
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_AUTO:
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_H:
      case MENU_ENUM_LABEL_CHEEVOS_APPEARANCE_PADDING_V:
         return 229;

      /* Achievements > Visibility */
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_SUMMARY:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_UNLOCK:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_MASTERY:
         return 230;
      case MENU_ENUM_LABEL_CHEEVOS_CHALLENGE_INDICATORS:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_PROGRESS_TRACKER:
         return 231;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_START:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_SUBMIT:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_CANCEL:
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_LBOARD_TRACKERS:
         return 232;
      case MENU_ENUM_LABEL_CHEEVOS_VISIBILITY_ACCOUNT:
      case MENU_ENUM_LABEL_CHEEVOS_VERBOSE_ENABLE:
         return 233;
#endif

      /* Frame Throttle > Rewind and Frame Time Counter */
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_ENABLE:
      case MENU_ENUM_LABEL_REWIND_GRANULARITY:
         return 234;
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE:
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE_STEP:
         return 235;
#endif
      case MENU_ENUM_LABEL_VIDEO_FRAME_TIME_SAMPLE_GATED:
      case MENU_ENUM_LABEL_FRAME_TIME_COUNTER_AUTO_RESET:
         return 236;
      case MENU_ENUM_LABEL_MIDI_OUTPUT:
      case MENU_ENUM_LABEL_MIDI_INPUT:
         return 240;
#ifdef HAVE_THREADS
      case MENU_ENUM_LABEL_AUDIO_THREADED_PIPELINE:
      case MENU_ENUM_LABEL_AUDIO_PIPELINE_FILL_CAP:
         return 241;
      case MENU_ENUM_LABEL_AUDIO_THREAD_PRIORITY:
#ifdef HAVE_WASAPI
      case MENU_ENUM_LABEL_AUDIO_WASAPI_MMCSS:
#endif
         return 242;
#endif
#ifdef HAVE_ONLINE_UPDATER
      case MENU_ENUM_LABEL_CORE_UPDATER_BUILDBOT_URL:
      case MENU_ENUM_LABEL_BUILDBOT_ASSETS_URL:
         return 237;
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_EXTRACT_ARCHIVE:
#ifdef HAVE_ASSET_MOUNTS
      case MENU_ENUM_LABEL_KEEP_ASSETS_IN_ZIP:
#endif
         return 238;
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP:
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP_HISTORY_SIZE:
      case MENU_ENUM_LABEL_CORE_UPDATER_AUTO_BACKUP_COMPRESS:
         return 239;
#endif
#ifdef HAVE_TRANSLATE
      case MENU_ENUM_LABEL_AI_SERVICE_ENABLE:
      case MENU_ENUM_LABEL_AI_SERVICE_MODE:
         return 243;
      case MENU_ENUM_LABEL_AI_SERVICE_URL:
      case MENU_ENUM_LABEL_AI_SERVICE_BACKEND:
         return 244;
      case MENU_ENUM_LABEL_AI_SERVICE_SOURCE_LANG:
      case MENU_ENUM_LABEL_AI_SERVICE_TARGET_LANG:
         return 245;
#endif
#ifdef HAVE_SMBCLIENT
      case MENU_ENUM_LABEL_SMB_CLIENT_SERVER:
      case MENU_ENUM_LABEL_SMB_CLIENT_SHARE:
      case MENU_ENUM_LABEL_SMB_CLIENT_SUBDIR:
         return 246;
      case MENU_ENUM_LABEL_SMB_CLIENT_USERNAME:
      case MENU_ENUM_LABEL_SMB_CLIENT_PASSWORD:
      case MENU_ENUM_LABEL_SMB_CLIENT_WORKGROUP:
      case MENU_ENUM_LABEL_SMB_CLIENT_AUTH_MODE:
         return 247;
      case MENU_ENUM_LABEL_SMB_CLIENT_NUM_CONTEXTS:
      case MENU_ENUM_LABEL_SMB_CLIENT_TIMEOUT:
      case MENU_ENUM_LABEL_SMB_CLIENT_READAHEAD:
         return 248;
#endif
#ifdef HAVE_NFSCLIENT
      case MENU_ENUM_LABEL_NFS_CLIENT_SERVER:
      case MENU_ENUM_LABEL_NFS_CLIENT_EXPORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_SUBDIR:
         return 249;
      case MENU_ENUM_LABEL_NFS_CLIENT_TIMEOUT:
      case MENU_ENUM_LABEL_NFS_CLIENT_NUM_CONTEXTS:
         return 250;
      case MENU_ENUM_LABEL_NFS_CLIENT_PORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_MOUNT_PORT:
      case MENU_ENUM_LABEL_NFS_CLIENT_VERSION:
         return 251;
#endif
#ifdef HAVE_CLOUDSYNC
      case MENU_ENUM_LABEL_CLOUD_SYNC_ENABLE:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_MODE:
      case MENU_ENUM_LABEL_CLOUD_SYNC_DESTRUCTIVE:
         return 252;
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SAVE_FILES:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SAVE_STATES:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_CONFIGS:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_THUMBS:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_SYSTEM:
         return 253;
      case MENU_ENUM_LABEL_CLOUD_SYNC_DRIVER:
      case MENU_ENUM_LABEL_CLOUD_SYNC_URL:
      case MENU_ENUM_LABEL_CLOUD_SYNC_USERNAME:
      case MENU_ENUM_LABEL_CLOUD_SYNC_PASSWORD:
#ifdef HAVE_S3
      case MENU_ENUM_LABEL_CLOUD_SYNC_S3_URL:
      case MENU_ENUM_LABEL_CLOUD_SYNC_ACCESS_KEY_ID:
      case MENU_ENUM_LABEL_CLOUD_SYNC_SECRET_ACCESS_KEY:
#endif
#ifdef HAVE_SMBCLIENT
      case MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS:
#endif
#ifdef HAVE_NFSCLIENT
      case MENU_ENUM_LABEL_NFS_CLIENT_SETTINGS:
      case MENU_ENUM_LABEL_CLOUD_SYNC_NFS_SUBDIR:
#endif
         return 254;
#endif
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE:
         return 255;
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RESET_CORES:
         return 256;
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_CLEAN_PLAYLIST:
         return 257;

      /* Turbo Fire and Menu Controls */
      case MENU_ENUM_LABEL_INPUT_TURBO_ENABLE:
      case MENU_ENUM_LABEL_INPUT_TURBO_MODE:
         return 258;
      case MENU_ENUM_LABEL_INPUT_TURBO_BIND:
      case MENU_ENUM_LABEL_INPUT_TURBO_BUTTON:
      case MENU_ENUM_LABEL_INPUT_TURBO_ALLOW_DPAD:
         return 259;
      case MENU_ENUM_LABEL_INPUT_TURBO_PERIOD:
      case MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE:
         return 260;
      case MENU_ENUM_LABEL_MOUSE_ENABLE:
      case MENU_ENUM_LABEL_POINTER_ENABLE:
         return 261;
      case MENU_ENUM_LABEL_MENU_INPUT_SWAP_OK_CANCEL:
      case MENU_ENUM_LABEL_MENU_INPUT_SWAP_SCROLL:
         return 262;
      case MENU_ENUM_LABEL_INPUT_UNIFIED_MENU_CONTROLS:
      case MENU_ENUM_LABEL_INPUT_ALL_USERS_CONTROL_MENU:
         return 263;
      case MENU_ENUM_LABEL_MENU_SCROLL_QUICK:
      case MENU_ENUM_LABEL_MENU_SCROLL_FAST:
      case MENU_ENUM_LABEL_MENU_SCROLL_DELAY:
         return 264;
      case MENU_ENUM_LABEL_INPUT_DISABLE_INFO_BUTTON:
      case MENU_ENUM_LABEL_INPUT_DISABLE_SEARCH_BUTTON:
         return 265;
      case MENU_ENUM_LABEL_INPUT_DISABLE_LEFT_ANALOG_IN_MENU:
      case MENU_ENUM_LABEL_INPUT_DISABLE_RIGHT_ANALOG_IN_MENU:
         return 266;

      /* Input */
      case MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS:
      case MENU_ENUM_LABEL_INPUT_CONTROLLERS:
         return 267;
      case MENU_ENUM_LABEL_INPUT_SENSOR_SETTINGS:
      case MENU_ENUM_LABEL_INPUT_HAPTIC_FEEDBACK_SETTINGS:
         return 268;
      case MENU_ENUM_LABEL_INPUT_AUTO_MOUSE_GRAB:
      case MENU_ENUM_LABEL_INPUT_AUTO_GAME_FOCUS:
         return 269;
      case MENU_ENUM_LABEL_INPUT_AUTODETECT_ENABLE:
         return 309;
      case MENU_ENUM_LABEL_INPUT_REMAP_BINDS_ENABLE:
      case MENU_ENUM_LABEL_INPUT_REMAP_SORT_BY_CONTROLLER_ENABLE:
         return 270;
      case MENU_ENUM_LABEL_INPUT_ASSIGN_PORTS_ON_BUTTON_PRESS:
      case MENU_ENUM_LABEL_INPUT_ASSIGN_PORTS_KEYBOARD:
         return 310;
      case MENU_ENUM_LABEL_INPUT_ROTATION:
         return 311;
      case MENU_ENUM_LABEL_INPUT_SOCD_HORIZONTAL:
      case MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL:
         return 271;
      case MENU_ENUM_LABEL_INPUT_ICADE_ENABLE:
      case MENU_ENUM_LABEL_INPUT_SMALL_KEYBOARD_ENABLE:
      case MENU_ENUM_LABEL_INPUT_KEYBOARD_GAMEPAD_MAPPING_TYPE:
         return 272;
      case MENU_ENUM_LABEL_INPUT_DESCRIPTOR_LABEL_SHOW:
      case MENU_ENUM_LABEL_INPUT_DESCRIPTOR_HIDE_UNBOUND:
         return 273;
      case MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD:
      case MENU_ENUM_LABEL_INPUT_TRIGGER_FULL_RANGE:
         return 274;
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE:
         return 275;
      case MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY:
         return 276;
      case MENU_ENUM_LABEL_INPUT_TOUCH_ENABLE:
      case MENU_ENUM_LABEL_INPUT_PREFER_FRONT_TOUCH:
      case MENU_ENUM_LABEL_INPUT_TOUCH_SCALE:
         return 277;
#ifdef UDEV_TOUCH_SUPPORT
      case MENU_ENUM_LABEL_INPUT_TOUCH_VMOUSE_POINTER:
      case MENU_ENUM_LABEL_INPUT_TOUCH_VMOUSE_MOUSE:
      case MENU_ENUM_LABEL_INPUT_TOUCH_VMOUSE_TOUCHPAD:
      case MENU_ENUM_LABEL_INPUT_TOUCH_VMOUSE_TRACKBALL:
      case MENU_ENUM_LABEL_INPUT_TOUCH_VMOUSE_GESTURE:
         return 278;
#endif
      case MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT:
      case MENU_ENUM_LABEL_INPUT_BIND_HOLD:
         return 279;
#if defined(_WIN32) && defined(HAVE_WINRAWINPUT)
      case MENU_ENUM_LABEL_INPUT_WINRAW_XINPUT_ENABLE:
      case MENU_ENUM_LABEL_INPUT_WINRAW_PLAYER_LIGHTS:
         return 280;
#endif
#ifdef ANDROID
      case MENU_ENUM_LABEL_INPUT_STYLUS_ENABLE:
      case MENU_ENUM_LABEL_INPUT_STYLUS_REQUIRE_CONTACT_FOR_CLICK:
      case MENU_ENUM_LABEL_INPUT_STYLUS_HOVER_MOVES_POINTER:
      case MENU_ENUM_LABEL_INPUT_STYLUS_HIDE_OVERLAY:
      case MENU_ENUM_LABEL_INPUT_STYLUS_PRESSURE_SENSITIVITY:
         return 281;
#endif
      case MENU_ENUM_LABEL_INPUT_JOYPAD_BACKGROUND:
#if defined(_WIN32) && defined(HAVE_WINRAWINPUT)
      case MENU_ENUM_LABEL_INPUT_KEYBOARD_BACKGROUND:
#endif
         return 282;
#ifdef ANDROID
      case MENU_ENUM_LABEL_INPUT_SELECT_PHYSICAL_KEYBOARD:
      case MENU_ENUM_LABEL_INPUT_ANDROID_SYSTEM_KEYBOARD:
         return 283;
#endif
      case MENU_ENUM_LABEL_INPUT_SENSORS_ENABLE:
#ifndef HAVE_COCOATOUCH
      case MENU_ENUM_LABEL_INPUT_SENSOR_ORIENTATION:
#endif
         return 284;
      case MENU_ENUM_LABEL_INPUT_SENSOR_ACCELEROMETER_SENSITIVITY:
      case MENU_ENUM_LABEL_INPUT_SENSOR_GYROSCOPE_SENSITIVITY:
         return 285;

#if defined(HAVE_THREADS) && !defined(__PSL1GHT__) && !defined(__PS3__)
      /* Video > Threading. Keep dependent options with their switches. */
      case MENU_ENUM_LABEL_VIDEO_THREADED:
         return 286;
      case MENU_ENUM_LABEL_VIDEO_THREADED_DISPLAY_PACING:
      case MENU_ENUM_LABEL_VIDEO_THREADED_PACING_VBLANK:
         return 287;
      case MENU_ENUM_LABEL_VIDEO_THREADED_PRESENT_REPEAT:
      case MENU_ENUM_LABEL_VIDEO_PRESENT_TIMING_FROM_DISPLAY:
         return 288;
#ifdef HAVE_VIDEO_FILTER
      case MENU_ENUM_LABEL_VIDEO_FILTER_THREADS:
         return 289;
#endif
#endif

      /* Game Screens: leave the indexed display rows together. */
      case MENU_ENUM_LABEL_VIDEO_SCREEN_LAYOUT:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SWAP:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_RATIO:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_POSITION:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_SMALL_SIZE:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_GAP:
      case MENU_ENUM_LABEL_VIDEO_SCREEN_ROTATION:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_NEXT_SETTINGS:
         return 290;
      case MENU_ENUM_LABEL_VIDEO_SPLIT_SCREENS:
      case MENU_ENUM_LABEL_VIDEO_SPLIT_GAP:
         return 291;
#ifdef HAVE_VIDEO_WINDOWS
      case MENU_ENUM_LABEL_VIDEO_WINDOWS_ENABLE:
         return 292;
#ifdef VIDEO_WINDOWS_PLACED
      case MENU_ENUM_LABEL_VIDEO_MENU_FOLLOWS:
      case MENU_ENUM_LABEL_VIDEO_MENU_DISPLAY:
      case MENU_ENUM_LABEL_VIDEO_NOTIFICATIONS_WINDOW:
#else
      case MENU_ENUM_LABEL_VIDEO_SCREEN_WINDOWS_RESTORE:
#endif
         return 293;
#endif

      /* HDR output, luminance and image processing. */
      case MENU_ENUM_LABEL_VIDEO_HDR_ENABLE:
         return 294;
      case MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_MAX_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_USE_DISPLAY_PEAK:
#ifdef HAVE_WAYLAND
      case MENU_ENUM_LABEL_VIDEO_HDR_SEND_LUMINANCE:
#endif
         return 295;
      case MENU_ENUM_LABEL_VIDEO_HDR_EXPAND_GAMUT:
      case MENU_ENUM_LABEL_VIDEO_HDR_SCANLINES:
      case MENU_ENUM_LABEL_VIDEO_HDR_SUBPIXEL_LAYOUT:
         return 296;

      /* CRT SwitchRes: separate mode selection, geometry and EDID. */
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION:
      case MENU_ENUM_LABEL_CRT_SWITCH_HIRES_MENU:
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_USE_CUSTOM_REFRESH_RATE:
      case MENU_ENUM_LABEL_CRT_SWITCH_RESOLUTION_SUPER:
         return 297;
      case MENU_ENUM_LABEL_CRT_SWITCH_PORCH_ADJUST:
      case MENU_ENUM_LABEL_CRT_SWITCH_X_AXIS_CENTERING:
      case MENU_ENUM_LABEL_CRT_SWITCH_VERTICAL_ADJUST:
         return 298;
#ifdef HAVE_MODELINE
      case MENU_ENUM_LABEL_CRT_SWITCH_WRITE_EDID:
         return 299;
#endif
      default:
         return 7;
   }
}

/* [begin, limit) is the visible part of the list. Read at most one
 * neighbour past either edge to distinguish clipping from a real gap. */
void menu_settings_group_span(const menu_rows_t *list, size_t begin,
      size_t limit, size_t row, menu_settings_span_t *span)
{
   bool advance = span->end && row == span->end;
   unsigned group = advance ? span->next_group : menu_settings_group(list, row);
   size_t first = row;
   size_t end = row + 1;

   if (!advance)
      while (first > begin && menu_settings_group(list, first - 1) == group)
         first--;
   while (end < limit)
   {
      unsigned next = menu_settings_group(list, end);
      if (next != group)
      {
         span->next_group = next;
         break;
      }
      end++;
   }
   span->first = first;
   span->end   = end;
   span->above = !advance && first == begin && first && menu_settings_group(list, first - 1) == group;
   span->below = end == limit && end < list->size && menu_settings_group(list, end) == group;
}

/* Only replace the generic More marker on settings pages. Other actions
 * (including those that open a file picker) keep their own presentation. */
bool menu_entry_is_settings_link(const struct menu_row_view *entry)
{
   const char *label;
   bool action = entry->setting_type == ST_ACTION;
   /* Manager links are appended directly, without a setting descriptor. */
   if (!action && (entry->type != MENU_SETTING_ACTION
         || (entry->enum_idx != MENU_ENUM_LABEL_CORE_MANAGER_LIST
          && entry->enum_idx != MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST)))
      return false;
   if (entry->enum_idx == MSG_UNKNOWN || (entry->flags & MENU_ENTRY_FLAG_CHECKED)
         || !string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE)))
      return false;
   switch (entry->enum_idx)
   {
      case MENU_ENUM_LABEL_CORE_MANAGER_LIST:
      case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST:
      case MENU_ENUM_LABEL_ACCOUNTS_LIST:
      case MENU_ENUM_LABEL_ACCOUNTS_RETRO_ACHIEVEMENTS:
      case MENU_ENUM_LABEL_ACCOUNTS_YOUTUBE:
      case MENU_ENUM_LABEL_ACCOUNTS_TWITCH:
      case MENU_ENUM_LABEL_ACCOUNTS_FACEBOOK:
      case MENU_ENUM_LABEL_ACCOUNTS_KICK:
      case MENU_ENUM_LABEL_CPU_PERFPOWER:
      case MENU_ENUM_LABEL_LAKKA_SERVICES:
      case MENU_ENUM_LABEL_MENU_SOUNDS:
      case MENU_ENUM_LABEL_INPUT_RETROPAD_BINDS:
      case MENU_ENUM_LABEL_INPUT_CONTROLLERS:
      case MENU_ENUM_LABEL_INPUT_HOTKEY_BINDS:
         return true;
      default:
         break;
   }
   label = msg_hash_to_str(entry->enum_idx);
   return label && string_ends_with_size(label, "_settings",
         strlen(label), STRLEN_CONST("_settings"));
}

#ifdef HAVE_MATERIALUI
static const enum msg_hash_enums materialui_slider_ids[] = {
   MENU_ENUM_LABEL_MENU_SCALE_FACTOR,
   MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY,
   MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY,
   MENU_ENUM_LABEL_MENU_TICKER_SPEED,
   MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT,
   MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED,
   MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY,
#ifdef HAVE_OVERLAY
   MENU_ENUM_LABEL_OVERLAY_OPACITY,
   MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY,
#endif
};
#endif

/* Record only visible tracks. A drag retains its starting geometry even
 * if moving focus causes the list to animate underneath the pointer. */
struct picker_track
{
   int x, y, width, radius;
   int marker, thumb;
   unsigned stream_type;
   unsigned shader_type;
   unsigned track_row;
   enum msg_hash_enums setting_id;
};

static struct
{
   struct picker_track rows[3];
   /* Visible slider rows share one drag capture. No shader pointers survive
    * a frame, and the slot is checked against the active list on each move. */
   struct picker_track visible_tracks[64];
   unsigned track_count;
#ifdef HAVE_MATERIALUI
   struct picker_track appearance[ARRAY_SIZE(materialui_slider_ids)];
   unsigned appearance_rows[ARRAY_SIZE(materialui_slider_ids)];
   unsigned appearance_visible;
#endif
   size_t pending_row;
   bool touch_pending;
   int grab_y;
   struct picker_track slider;
   enum msg_hash_enums slider_id;
   enum msg_hash_enums drag_id;
   bool slider_visible;
   bool sliding;
   bool percent;
   bool released;
   struct picker_track drag;
   int grab_x;
   int shader_x;
   float overlay_start;
   bool on_thumb;
   unsigned row;
   unsigned visible;
   enum menu_pointer_type device;
} picker_tracks;

void menu_picker_tracks_clear(void)
{
#ifdef HAVE_MATERIALUI
   picker_tracks.appearance_visible = 0;
   picker_tracks.slider.width = 0;
#endif
   picker_tracks.track_count = 0;
   picker_tracks.visible = 0;
   picker_tracks.slider_visible = false;
}

void menu_picker_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int marker, int thumb)
{
   unsigned i = entry->enum_idx - MENU_ENUM_LABEL_VALUE_PICKER_RED;
   struct picker_track *track;
   if (i >= 3 || width < 2)
      return;
   track = &picker_tracks.rows[i];
   track->x = x;
   track->y = y;
   track->width = width;
   track->radius = radius;
   track->marker = marker;
   track->thumb = thumb;
   picker_tracks.visible |= 1u << i;
}


/* A single menu owns the draft. The grid borrows it only until OK/Back. */
#define GRID_COLS 12
#define GRID_ROWS 7
static struct
{
   unsigned *draft;
   uint32_t pointer_pos;
   char hex[2][8];
   unsigned cell;
   bool pressed;
   bool closing;
} color_grid;

/* Drivers hit-test rows separately from action dispatch. Keep the
 * release that dismisses the grid out of that frame of list input. */
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
static retro_atomic_int_t widget_anchor;
static bool widget_latched;
#endif

#ifdef HAVE_CORE_GRID
static const menu_rows_t *core_grid_rows(void)
{
   menu_list_t *lists = menu_driver_state.entries.list;
   const menu_rows_t *rows = lists ? MENU_LIST_GET_SELECTION(lists, 0) : NULL;
   if (rows && rows->size
         && (rows->list[0].type == FILE_TYPE_CORE_CATEGORY
            || rows->list[0].type == FILE_TYPE_CORE_BACK
            || (rows->list[0].type == FILE_TYPE_CORE_EMPTY
               && !string_is_equal(menu_driver_ident(), "ozone")))
         && !menu_input_dialog_get_display_kb())
   {
      const menu_rows_t *stack = MENU_LIST_GET(lists, 0);
      if (stack && stack->size
            && (string_is_equal(stack->list[stack->size - 1].label,
                     MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST_STR)
               || string_is_equal(stack->list[stack->size - 1].label,
                     MENU_ENUM_LABEL_CORE_LIST_STR)))
         return rows;
   }
   return NULL;
}

/* The core grid scrolls independently of the driver's underlying list.
 * Its layout always brings the current selection into view. */
bool menu_core_grid_selection_visible(void)
{
   const menu_rows_t *rows = core_grid_rows();
   return rows && menu_driver_state.selection_ptr < rows->size
         && rows->list[0].type != FILE_TYPE_CORE_EMPTY;
}
#endif

bool menu_grid_captures_pointer(void)
{
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (retro_atomic_load_acquire_int(&widget_anchor))
      return true;
#endif
#ifdef HAVE_CORE_GRID
   if (core_grid.closing || core_grid_rows())
      return true;
#endif
   return color_grid.draft || color_grid.closing
       || picker_tracks.sliding || picker_tracks.released;
}

static bool settings_redraw;

/* The picker has a fixed palette. Keep the same ARGB values for
 * drawing, nearest-colour selection and the hexadecimal readout.
 * Rows mix the twelve hues with 3/4, 1/2 and 1/4 white, then show
 * full, 2/3 and 1/3 intensity, followed by the grey ramp. */
static uint32_t grid_color(unsigned cell)
{
   static const uint32_t palette[GRID_COLS * GRID_ROWS] = {
      0xffffc0c0u, 0xffffe0c0u, 0xffffffc0u, 0xffe0ffc0u, 0xffc0ffc0u, 0xffc0ffe0u,
      0xffc0ffffu, 0xffc0e0ffu, 0xffc0c0ffu, 0xffe0c0ffu, 0xffffc0ffu, 0xffffc0e0u,
      0xffff8080u, 0xffffc080u, 0xffffff80u, 0xffc0ff80u, 0xff80ff80u, 0xff80ffc0u,
      0xff80ffffu, 0xff80c0ffu, 0xff8080ffu, 0xffc080ffu, 0xffff80ffu, 0xffff80c0u,
      0xffff4040u, 0xffffa040u, 0xffffff40u, 0xffa0ff40u, 0xff40ff40u, 0xff40ffa0u,
      0xff40ffffu, 0xff40a0ffu, 0xff4040ffu, 0xffa040ffu, 0xffff40ffu, 0xffff40a0u,
      0xffff0000u, 0xffff8000u, 0xffffff00u, 0xff80ff00u, 0xff00ff00u, 0xff00ff80u,
      0xff00ffffu, 0xff0080ffu, 0xff0000ffu, 0xff8000ffu, 0xffff00ffu, 0xffff0080u,
      0xffaa0000u, 0xffaa5500u, 0xffaaaa00u, 0xff55aa00u, 0xff00aa00u, 0xff00aa55u,
      0xff00aaaau, 0xff0055aau, 0xff0000aau, 0xff5500aau, 0xffaa00aau, 0xffaa0055u,
      0xff550000u, 0xff552a00u, 0xff555500u, 0xff2a5500u, 0xff005500u, 0xff00552au,
      0xff005555u, 0xff002a55u, 0xff000055u, 0xff2a0055u, 0xff550055u, 0xff55002au,
      0xff000000u, 0xff171717u, 0xff2e2e2eu, 0xff454545u, 0xff5c5c5cu, 0xff737373u,
      0xff8b8b8bu, 0xffa2a2a2u, 0xffb9b9b9u, 0xffd0d0d0u, 0xffe7e7e7u, 0xffffffffu
   };
   return palette[cell];
}

unsigned menu_grid_preview(const unsigned *draft)
{
   return color_grid.draft == draft
         ? grid_color(color_grid.cell) & 0xffffff : *draft;
}

bool menu_grid_supported(void)
{
   const char *driver = menu_driver_ident();
   return string_is_equal(driver, "glui") || string_is_equal(driver, "ozone")
       || string_is_equal(driver, "xmb") || string_is_equal(driver, "pix16")
       || string_is_equal(driver, "rgui");
}

bool menu_grid_open(unsigned *draft)
{
   unsigned i, best = ~0u;
   if (!menu_grid_supported())
      return false;
   for (i = 0; i < GRID_COLS * GRID_ROWS; i++)
   {
      unsigned shift, distance = 0;
      uint32_t rgb = grid_color(i);
      for (shift = 0; shift < 24; shift += 8)
      {
         int d = (int)((rgb >> shift) & 255) - (int)((*draft >> shift) & 255);
         distance += d * d;
      }
      if (distance < best)
      {
         best = distance;
         color_grid.cell = i;
         if (!distance)
            break;
      }
   }
   snprintf(color_grid.hex[0], sizeof(color_grid.hex[0]), "#%06X", *draft & 0xffffff);
   snprintf(color_grid.hex[1], sizeof(color_grid.hex[1]), "#%06X",
         (unsigned)(grid_color(color_grid.cell) & 0xffffff));
   color_grid.draft = draft;
   color_grid.pointer_pos = menu_state_get_ptr()->input_pointer_hw_state.pos;
   color_grid.pressed = false;
   settings_redraw = true;
   return true;
}

bool menu_picker_active(void)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *stack;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || !menu->entries.list)
      return false;
   stack = MENU_LIST_GET(menu->entries.list, 0);
   return stack && stack->size &&
         string_is_equal(stack->list[stack->size - 1].label, "color_picker");
}

/* Dispatch the same actions as the visible picker rows. Platforms
 * without clipboard support omit those rows altogether. */
bool menu_picker_clipboard_shortcut(bool paste)
{
   struct menu_state *menu = &menu_driver_state;
   enum msg_hash_enums target = paste ? MENU_ENUM_LABEL_VALUE_PICKER_PASTE
                                     : MENU_ENUM_LABEL_VALUE_PICKER_COPY;
   menu_rows_t *list;
   size_t i;
   if (!menu_picker_active() || color_grid.draft || picker_tracks.row ||
         menu_input_dialog_get_display_kb())
      return false;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   for (i = 0; list && i < list->size; i++)
   {
      struct menu_row *item = &list->list[i];
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)item->actiondata;
      if (cbs && cbs->enum_idx == target && cbs->action_ok)
      {
         cbs->action_ok(item->path, item->label, item->type, i, item->entry_idx);
         settings_redraw = true;
         return true;
      }
   }
   return false;
}

bool menu_settings_take_redraw(void)
{
   bool dirty = settings_redraw;
   settings_redraw = false;
   /* Bitmap menus otherwise skip frames without a navigation action. */
   return dirty || menu_setting_has_input_preview(menu_state_get_ptr()->stick_preview.id);
}

static int grid_layout(unsigned dims, int *x, int *y)
{
   int w = VIDEO_SCALE_W(dims);
   int h = VIDEO_SCALE_H(dims);
   int step = MIN(w / (GRID_COLS + 2), h / (GRID_ROWS + 5));
   *x = (w - GRID_COLS * step) / 2;
   *y = (h - (GRID_ROWS - 1) * step) / 2;
   return step;
}

static void grid_input(struct menu_state *menu_st, enum menu_action action,
      unsigned dims)
{
   menu_input_pointer_hw_state_t *hw = &menu_st->input_pointer_hw_state;
   unsigned cell = color_grid.cell;
   bool enabled = menu_st->input_state.pointer.type != MENU_POINTER_DISABLED;
   bool pressed = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
   bool hover = menu_st->input_state.pointer.type == MENU_POINTER_MOUSE
         && hw->pos != color_grid.pointer_pos && action == MENU_ACTION_NOOP;
   color_grid.pointer_pos = hw->pos;
   if (enabled && (pressed || color_grid.pressed || hover))
   {
      int x, y;
      int step = grid_layout(dims, &x, &y);
      int dx = (int)VIDEO_POS_X(hw->pos) - x;
      int dy = (int)VIDEO_POS_Y(hw->pos) - y;
      if (dx >= 0 && dy >= 0 && dx < GRID_COLS * step && dy < GRID_ROWS * step)
      {
         cell = dy / step * GRID_COLS + dx / step;
         if (!pressed && color_grid.pressed)
            action = MENU_ACTION_OK;
      }
      else if (!pressed && color_grid.pressed)
         action = MENU_ACTION_CANCEL;
   }
   color_grid.pressed = pressed;
   if (enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
   {
      menu_st->input_state.cancel_inhibit = true;
      action = MENU_ACTION_CANCEL;
   }
   switch (action)
   {
      case MENU_ACTION_LEFT:
         if (cell % GRID_COLS)
            cell--;
         break;
      case MENU_ACTION_RIGHT:
         if (cell % GRID_COLS != GRID_COLS - 1)
            cell++;
         break;
      case MENU_ACTION_UP:
         if (cell >= GRID_COLS)
            cell -= GRID_COLS;
         break;
      case MENU_ACTION_DOWN:
         if (cell < GRID_COLS * (GRID_ROWS - 1))
            cell += GRID_COLS;
         break;
      case MENU_ACTION_OK:
         *color_grid.draft = grid_color(cell) & 0xffffff;
         /* fall through */
      case MENU_ACTION_CANCEL:
         color_grid.closing = true;
         color_grid.draft = NULL;
         break;
      default:
         break;
   }
   if (cell != color_grid.cell || !color_grid.draft)
      settings_redraw = true;
   if (cell != color_grid.cell && color_grid.draft)
      snprintf(color_grid.hex[1], sizeof(color_grid.hex[1]), "#%06X",
            (unsigned)(grid_color(cell) & 0xffffff));
   color_grid.cell = cell;
}

struct grid_gpu_ctx
{
   font_data_t *font;
   gfx_display_t *disp;
   void *userdata;
};

#ifdef HAVE_OVERLAY
#ifdef HAVE_RPNG
static enum image_type_enum menu_drop_image_type(const char *src, size_t len);
#endif
#include "menu_overlay_canvas.inc"
#ifdef HAVE_GFX_WIDGETS
#include "menu_widget_placement.inc"
#endif
#endif

static void menu_grid_rgba(float *rgba, uint32_t argb)
{
   unsigned i;
   for (i = 0; i < 16; i += 4)
   {
      rgba[i]   = ((argb >> 16) & 255) / 255.0f;
      rgba[i+1] = ((argb >> 8) & 255) / 255.0f;
      rgba[i+2] = (argb & 255) / 255.0f;
      rgba[i+3] = (argb >> 24) / 255.0f;
   }
}

#ifdef HAVE_CORE_GRID
#include "menu_core_grid.inc"
#endif

void menu_grid_draw(void *ctx, unsigned dims, enum menu_grid_style style,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend,
      const menu_grid_palette_t *palette)
{
   static const uint32_t surface[] = {0xff282533, 0xff282828, 0xe818304e, 0xff162570, 0xff111111};
   static const uint32_t accent[] = {0xffddc6ff, 0xff28f4de, 0xffffffff, 0xffffda58, 0xffffffff};
   int x, y, step, pad, gap, width, height, top;
   unsigned i;
#ifdef HAVE_OVERLAY
#ifdef HAVE_GFX_WIDGETS
#if defined(HAVE_HOME_PLACEMENT) && defined(HAVE_CORE_GRID)
   if (retro_atomic_load_acquire_int(&widget_anchor) == WIDGET_GRID_TARGET)
   {
      core_grid_draw(ctx, dims, style, rect, label, palette);
      if (style == MENU_GRID_XMB)
         label = core_grid_xmb_edit_label;
   }
#endif
   if (widget_placement_draw(ctx, dims, rect, label, blend))
      return;
#endif
   if (overlay_canvas_try_draw(ctx, dims, rect, label, blend))
      return;
#endif
#ifdef HAVE_CORE_GRID
   if (core_grid_draw(ctx, dims, style, rect, label, palette))
      return;
#endif
   if (!color_grid.draft)
      return;
   step = grid_layout(dims, &x, &y);
   if (step < 6)
      return;
   pad = step / 2;
   gap = style == MENU_GRID_XMB ? 1 : MAX(1, step / 12);
   width = GRID_COLS * step;
   height = (GRID_ROWS + 1) * step + 2 * pad;
   top = y - step - pad;
   if (style <= MENU_GRID_XMB)
      rect(ctx, dims, 0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 0x88000000);
   if (style == MENU_GRID_RGUI)
      rect(ctx, dims, x-pad-2, top-2, width+2*pad+4, height+4, 0xffffffff);
   if (style == MENU_GRID_PIX16)
      rect(ctx, dims, x-pad-2, top-2, width+2*pad+4, height+4, 0);
   else if (style == MENU_GRID_MATERIAL)
   {
      rect(ctx, dims, x-pad, top+gap, width+2*pad, height, 0x66000000);
      rect(ctx, dims, x-pad+gap, top, width+2*pad-2*gap, height, surface[style]);
      rect(ctx, dims, x-pad, top+gap, width+2*pad, height-2*gap, surface[style]);
   }
   else
      rect(ctx, dims, x-pad, top, width+2*pad, height, surface[style]);

   /* Original and proposed colors remain side by side while browsing. */
   for (i = 0; i < 2; i++)
   {
      uint32_t rgb = i ? grid_color(color_grid.cell) : 0xff000000u | *color_grid.draft;
      unsigned light = 299 * ((rgb >> 16) & 255) + 587 * ((rgb >> 8) & 255)
            + 114 * (rgb & 255);
      int left = x + (int)i * width / 2;
      int bar = step - 3 * gap;
      rect(ctx, dims, left + gap, y - step, width / 2 - 2 * gap, bar, rgb);
      label(ctx, dims, left + width / 4, y - step + bar / 2, bar, color_grid.hex[i],
            light >= 135000 ? 0xff000000u : 0xffffffffu);
   }
   for (i = 0; i < GRID_COLS * GRID_ROWS; i++)
   {
      int left = x + (i % GRID_COLS) * step;
      int row = y + (i / GRID_COLS) * step;
      int inset = gap;
      if (i == color_grid.cell)
      {
         int rim = MAX(1, step / 10);
         rect(ctx, dims, left, row, step, step, accent[style]);
         rect(ctx, dims, left+rim, row+rim, step-2*rim, step-2*rim, 0xff000000);
         inset = 2 * rim;
      }
      rect(ctx, dims, left+inset, row+inset, step-2*inset, step-2*inset, grid_color(i));
   }
}


static void grid_gpu_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t argb)
{
   struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
   float rgba[16];
   menu_grid_rgba(rgba, argb);
   gfx_display_draw_quad(gpu->disp, gpu->userdata, dims, x, y,
         VIDEO_SCALE_PACK(w, h), dims, rgba, NULL);
}

static void grid_gpu_label(void *ctx, unsigned dims, int x, int y, int height,
      const char *hex, uint32_t argb)
{
   font_data_t *font = ((struct grid_gpu_ctx*)ctx)->font;
   float scale;
   if (!font || font->metrics.height <= 0)
      return;
   scale = MIN(1.0f, height * 0.88f / font->metrics.height);
   gfx_display_draw_text_len(font, hex, strlen(hex), x,
         y + (font->metrics.ascender - font->metrics.descender) * scale * 0.5f,
         dims, (argb << 8) | 255, TEXT_ALIGN_CENTER, scale, false, 0, false);
}

#if defined(HAVE_OVERLAY) && defined(HAVE_OZONE)
/* Borrow the same published frame as the normal grid pass, but before
 * the menu covers the game. A solid canvas stays on the normal path. */
bool menu_overlay_canvas_game_frame(gfx_display_t *disp, void *userdata,
      unsigned dims, font_data_t *font)
{
   bool drawn = false;
   if (!menu_overlay_canvas_visible())
      return false;
   if (retro_atomic_fetch_add_int(&canvas_visible, 2) & 1)
   {
      const struct canvas_frame *frame = (const struct canvas_frame*)
            retro_triple_buffer_front(&canvas_exchange);
      if (frame->game)
      {
         struct grid_gpu_ctx ctx;
         ctx.font     = font;
         ctx.disp     = disp;
         ctx.userdata = userdata;
         if (font)
            font_driver_bind_block(font, NULL);
         overlay_canvas_draw(&ctx, dims, grid_gpu_rect, grid_gpu_label, NULL, frame, true);
         drawn = true;
      }
   }
   retro_atomic_fetch_sub_int(&canvas_visible, 2);
   return drawn;
}
#endif

void menu_grid_gpu(gfx_display_t *disp, void *userdata, unsigned dims,
      enum menu_grid_style style, font_data_t *font,
      const menu_grid_palette_t *palette)
{
   struct grid_gpu_ctx ctx;
   if (!color_grid.draft
#ifdef HAVE_CORE_GRID
         && !core_grid_rows()
#endif
#ifdef HAVE_OVERLAY
#ifdef HAVE_GFX_WIDGETS
         && !retro_atomic_load_acquire_int(&widget_anchor)
#endif
         && !menu_overlay_canvas_visible()
#endif
      )
      return;
   ctx.disp = disp;
   ctx.userdata = userdata;
   ctx.font = font;
   if (font)
      font_driver_bind_block(font, NULL);
   menu_grid_draw(&ctx, dims, style, grid_gpu_rect, grid_gpu_label, NULL, palette);
}

/* A render pass may lend its last resolved row. Every use still runs
 * the setting's read callback before consuming its value. */
static rarch_setting_t *menu_setting_read_row(enum msg_hash_enums id,
      rarch_setting_t **row)
{
   rarch_setting_t *s;
   if (row && (s = *row) && s->enum_idx == id)
   {
      if (!s->short_description || !*s->short_description)
         return NULL;
      if (s->actions->read)
         s->actions->read(s);
   }
   else
   {
      s = menu_setting_find_enum(id);
      if (row)
         *row = s;
   }
   return s;
}

/* Read contiguous numeric choices directly. String options can have
 * custom storage, so match their borrowed display value instead. */
static unsigned menu_setting_choice_count_row(const struct menu_row_view *entry,
      unsigned *index, rarch_setting_t **row)
{
   rarch_setting_t *s;
   const char *p;
   size_t value_len;
   unsigned count = 0, match = 0;
   if (!menu_setting_is_choice(entry) || !*entry->value)
      return 0;
   s = menu_setting_read_row(entry->enum_idx, row);
   if (entry->setting_type == ST_UINT)
   {
      unsigned value;
      if (!s || s->type != ST_UINT || !s->value.target.unsigned_integer
            || !(s->flags & SD_FLAG_HAS_RANGE) || s->data.number.step != 1
            || !(s->aux.range.min >= 0 && s->aux.range.max > s->aux.range.min && s->aux.range.max <= 6)
            || s->aux.range.max - s->aux.range.min > 5)
         return 0;
      value = setting_uint_get(s);
      if (value < (unsigned)s->aux.range.min || value > (unsigned)s->aux.range.max)
         return 0;
      *index = value - (unsigned)s->aux.range.min;
      return (unsigned)(s->aux.range.max - s->aux.range.min) + 1;
   }
   if (!s || s->type != ST_STRING_OPTIONS || !(p = s->aux.values))
      return 0;
   value_len = strlen(entry->value);
   for (;;)
   {
      const char *end = strchr(p, '|');
      size_t len = end ? (size_t)(end - p) : strlen(p);
      if (!len || ++count > MENU_CHOICE_MAX)
         return 0;
      if (len == value_len && !memcmp(p, entry->value, len))
      {
         if (match)
            return 0;
         match = count;
      }
      if (!end)
         break;
      p = end + 1;
   }
   if (!match || count < 2)
      return 0;
   *index = match - 1;
   return count;
}

unsigned menu_setting_choice_count(const struct menu_row_view *entry, unsigned *index)
{
   return menu_setting_choice_count_row(entry, index, NULL);
}

/* Only continuous settings belong here. Numeric device identifiers and
 * modes can have bounds too, but do not describe a scale. */
static bool menu_setting_is_range_for(enum msg_hash_enums id, unsigned type)
{
   if (menu_hdr_luminance(id))
      return type == ST_FLOAT;
   id = menu_analog_label(id);
#ifdef HAVE_REWIND
   if (type == ST_SIZE)
      return id == MENU_ENUM_LABEL_REWIND_BUFFER_SIZE;
#endif
   if (type == ST_INT)
      return id == MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN
          || id == MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET;
   if (type != ST_FLOAT && type != ST_UINT)
      return false;
   switch (id)
   {
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE_STEP:
#endif
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC:
#endif
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN:
      case MENU_ENUM_LABEL_MIDI_VOLUME:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
      case MENU_ENUM_LABEL_XMB_ALPHA_FACTOR:
      case MENU_ENUM_LABEL_XMB_RIBBON_OPACITY:
      case MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD:
      case MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DELAY:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT:
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
      case MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR:
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE:
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
#endif
         return type == ST_UINT;
      case MENU_ENUM_LABEL_AUDIO_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA:
      case MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW:
      case MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD:
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY:
      case MENU_ENUM_LABEL_MENU_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_TICKER_SPEED:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED:
      case MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT_SPEED:
      case MENU_ENUM_LABEL_OZONE_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY:
      case MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY:
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SPEED:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD:
      case MENU_ENUM_LABEL_OVERLAY_OPACITY:
      case MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY:
#endif
         return type == ST_FLOAT;
      default:
         return false;
   }
}

static INLINE bool menu_setting_is_range(const struct menu_row_view *entry)
{
   return menu_setting_is_range_for(entry->enum_idx, entry->setting_type);
}

static INLINE float menu_response_sample(unsigned i, float curve, float anti)
{
   float x;
   if (!i)
      return anti;
   if (i == MENU_RESPONSE_SAMPLES - 1)
      return 1.0f;
   x = (float)i / (MENU_RESPONSE_SAMPLES - 1);
   return anti + (1.0f - anti) * (curve == 1.0f ? x : powf(x, curve));
}

/* Sample the usable part of stick travel, from just outside the
 * deadzone to full tilt. Match input_stick_axis_shaped before sensitivity.
 * Borrowed until the next sample request on the menu thread. */
const float *menu_setting_response_samples(enum msg_hash_enums id)
{
   static float samples[MENU_RESPONSE_SAMPLES];
   static float last_curve, last_anti;
   const settings_t *settings = config_get_ptr();
   float curve = settings->floats.input_player_analog_response_curve[menu_analog_port(id)];
   float anti  = settings->floats.input_player_analog_anti_deadzone[menu_analog_port(id)];
   if (!(curve >= 0.5f && curve <= 3.0f))
      curve = 1.0f;
   if (!(anti >= 0.0f && anti <= 0.9f))
      anti = 0.0f;
   if (curve != last_curve || anti != last_anti)
   {
      unsigned i;
      for (i = 0; i < MENU_RESPONSE_SAMPLES; i++)
         samples[i] = menu_response_sample(i, curve, anti);
      last_curve = curve;
      last_anti  = anti;
   }
   return samples;
}

/* Show one turbo cycle. Keep the two phases visible even when the
 * period is too long to draw a separate block for every frame. */
static void menu_turbo_draw(unsigned period, unsigned held, void *ctx,
      unsigned dims, int x, int y,
      unsigned unit, uint32_t color, menu_grid_rect_t rect)
{
   unsigned width  = 30 * unit;
   int left        = x - (int)width / 2;
   int top         = y - (int)(3 * unit);
   int low         = y + (int)unit;
   if (period < 2 || period > 100)
      return;
   if (!held)
      held = period / 2;
   if (period <= 10)
   {
      unsigned i;
      for (i = 0; i < period; i++)
      {
         unsigned start = i * width / period;
         unsigned end   = (i + 1) * width / period;
         rect(ctx, dims, left + (int)start, i < held ? top : low,
               end - start - unit, (i < held ? 3 : 2) * unit, color);
      }
   }
   else if (held >= period)
      rect(ctx, dims, left, top, width, 3 * unit, color);
   else
   {
      unsigned edge = MAX(1u, MIN(width - 1, (held * width + period / 2) / period));
      unsigned stroke = MIN(unit, edge);
      rect(ctx, dims, left, top, edge, 3 * unit, color);
      rect(ctx, dims, left + (int)(edge - stroke), y, stroke, 3 * unit, color);
      rect(ctx, dims, left + (int)edge, low, width - edge, 2 * unit, color);
   }
}

static void menu_diagram_arrow(void *ctx, unsigned dims, int x, int y,
      int u, uint32_t color, menu_grid_rect_t rect)
{
   unsigned i;
   rect(ctx, dims, x - 2 * u, y, 5 * u, u, color);
   for (i = 0; i < 2; i++)
   {
      int dy = (2 - (int)i) * u;
      rect(ctx, dims, x + (int)i * u, y - dy, u, u, color);
      rect(ctx, dims, x + (int)i * u, y + dy, u, u, color);
   }
}

static void menu_diagram_frame(void *ctx, unsigned dims, int x, int y,
      int w, int h, int u, uint32_t color, menu_grid_rect_t rect)
{
   rect(ctx, dims, x, y, w, u, color);
   rect(ctx, dims, x, y + h - u, w, u, color);
   rect(ctx, dims, x, y + u, u, h - 2 * u, color);
   rect(ctx, dims, x + w - u, y + u, u, h - 2 * u, color);
}

/* The inset marks the original top edge. Show the added quarter turns,
 * independent of any rotation already requested by the core. */
static void menu_rotation_frame(void *ctx, unsigned dims, int x, int y,
      int u, unsigned turns, uint32_t color, menu_grid_rect_t rect)
{
   int w = (turns & 1) ? 2 * u : 3 * u;
   int h = (turns & 1) ? 3 * u : 2 * u;
   menu_diagram_frame(ctx, dims, x - w, y - h, 2 * w + u, 2 * h + u, u, color, rect);
   if (turns & 1)
      rect(ctx, dims, x + (turns == 1 ? -u : u), y - u, u, 3 * u, color);
   else
      rect(ctx, dims, x - u, y + (turns == 0 ? -u : u), 3 * u, u, color);
}

static void menu_aspect_frame(void *ctx, unsigned dims, int x, int y, int u,
      float ratio, int max_width, uint32_t color, menu_grid_rect_t rect)
{
   int w, h = 7 * u;
   if (!(ratio > 0.0f))
      return;
   /* Limit the frame to the space left beside the axis marker.
    * Keep a one-pixel opening even at extreme custom ratios. */
   if (ratio > max_width / 7.0f)
   {
      w = max_width * u;
      h = MAX(2 * u + 1, (int)(w / ratio + 0.5f));
   }
   else
      w = MAX(2 * u + 1, (int)(h * ratio + 0.5f));
   menu_diagram_frame(ctx, dims, x - w / 2, y - h / 2, w, h, u, color, rect);
}

/* Position within one display refresh, saturating at its right edge. */
static int menu_delay_offset(float fraction, int width)
{
   if (!(fraction > 0.0f))
      return 0;
   if (fraction >= 1.0f)
      return width;
   return MAX(1, (int)(fraction * width + 0.5f));
}

static void menu_diagram_infinity(void *ctx, unsigned dims, int x, int y,
      int u, uint32_t color, menu_grid_rect_t rect)
{
   unsigned i;
   /* Uncapped. Draw the loops without relying on a font glyph. */
   for (i = 0; i < 2; i++)
   {
      int side = i ? u : -u;
      int edge = x + 7 * side;
      int start = x + (i ? 3 : -6) * u;
      rect(ctx, dims, start, y - 3 * u, 4 * u, u, color);
      rect(ctx, dims, start, y + 3 * u, 4 * u, u, color);
      rect(ctx, dims, edge, y - 2 * u, u, 5 * u, color);
      rect(ctx, dims, x + 2 * side, y - 2 * u, u, u, color);
      rect(ctx, dims, x + 2 * side, y + 2 * u, u, u, color);
      rect(ctx, dims, x + side, y - u, u, u, color);
      rect(ctx, dims, x + side, y + u, u, u, color);
   }
   rect(ctx, dims, x, y, u, u, color);
}

static int menu_offset_axis(void *ctx, unsigned dims, int x, int y, int u,
      bool vertical, float offset, uint32_t color, uint32_t idle, menu_grid_rect_t rect)
{
   int span = (vertical ? 3 : 12) * u;
   int delta;

   /* Reserve the center tick for exactly zero on coarse displays. */
   delta = (int)(offset * span + (offset < 0 ? -0.5f : 0.5f));
   if (!delta && offset != 0.0f)
      delta = offset < 0 ? -1 : 1;
   if (vertical)
   {
      rect(ctx, dims, x, y - span, u, 2 * span + u, idle);
      rect(ctx, dims, x - 2 * u, y, 5 * u, u, idle);
      rect(ctx, dims, x - 4 * u, y + delta, 9 * u, u, color);
   }
   else
   {
      rect(ctx, dims, x - span, y, 2 * span + u, u, idle);
      rect(ctx, dims, x, y - u, u, 3 * u, idle);
      rect(ctx, dims, x + delta, y - 3 * u, u, 7 * u, color);
   }
   return delta;
}

static void menu_slot_grid(void *ctx, unsigned dims, int x, int y, int u,
      unsigned count, unsigned start, unsigned end,
      uint32_t color, uint32_t idle, menu_grid_rect_t rect)
{
   unsigned i;
   /* Two rows of eight, grouped in fours. Size also distinguishes
    * active positions on single-colour bitmap menus. */
   for (i = 0; i < count; i++)
   {
      int col = (int)(i % 8);
      int px = x + (3 * col - 12 + (col >= 4 ? 2 : 0)) * u;
      int py = y + (i < 8 ? -3 : 1) * u;
      if (i >= start && i < end)
         rect(ctx, dims, px, py, 2 * u, 3 * u, color);
      else
         rect(ctx, dims, px, py + u, u, u, idle);
   }
}

static INLINE bool menu_overlay_frame(enum msg_hash_enums id)
{
#ifdef HAVE_OVERLAY
   return id == MENU_ENUM_LABEL_OVERLAY_SCALE_LANDSCAPE
         || id == MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT
         || id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE
         || id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT;
#else
   (void)id;
   return false;
#endif
}

#ifdef HAVE_REWIND
/* Preserve single-frame control at low speeds, then double up to the
 * maximum. Keyboard and controller adjustment retain the full range. */
static const uint16_t menu_rewind_steps[] = {
   1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
   32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768
};
#endif

static void menu_frame_track(const struct menu_row_view *entry, void *ctx, unsigned dims,
      int x, int y, int view_x, int view_y, int u, uint32_t color, uint32_t idle,
      menu_grid_rect_t rect, float frame_fraction)
{
   int span = 28 * u;
   int handle = (int)(span * frame_fraction + 0.5f);
   int left = x - 15 * u;
   menu_input_meter_track(entry, left - view_x, y - view_y,
         span + 2 * u, 7 * u, handle, 2 * u);
   rect(ctx, dims, left, y + 5 * u, span + 2 * u, u, idle);
   rect(ctx, dims, left + handle, y + 5 * u, 2 * u, 2 * u, color);
}

/* Only a live settings row supplies an entry for pointer tracking.
 * Both paths pass the value to draw without writing to the target. */
static void menu_diagram_draw(const struct menu_row_view *entry,
      const rarch_setting_t *s, unsigned value, float scalar,
      void *ctx, unsigned dims, int x, int y,
      int view_x, int view_y,
      unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect)
{
   const settings_t *settings = config_get_ptr();
   enum msg_hash_enums id = (enum msg_hash_enums)s->enum_idx;
   unsigned first = 0, held, result;
   unsigned pad, i;
   int u = (int)unit;
   if (id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X
         || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y)
   {
      bool vertical = id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_Y;
      unsigned size = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings)->dims;
      int pixels = (int)scalar;
      unsigned extent = vertical ? VIDEO_SCALE_H(size) : VIDEO_SCALE_W(size);
      /* Each half of the ruler represents one viewport dimension. */
      if (extent)
      {
         float offset = (float)pixels / extent;
         menu_offset_axis(ctx, dims, x, y, u, vertical,
               MAX(-1.0f, MIN(offset, 1.0f)), color, idle, rect);
      }
      return;
   }
#ifdef HAVE_OVERLAY
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS)
   {
      /* An empty screen, a touch point, or a physical pad. */
      if (value >= OVERLAY_SHOW_INPUT_LAST)
         return;
      menu_diagram_frame(ctx, dims, x - 8 * u, y - 3 * u,
            17 * u, 7 * u, u, color, rect);
      if (value == OVERLAY_SHOW_INPUT_TOUCHED)
         rect(ctx, dims, x + 2 * u, y - u, 3 * u, 3 * u, color);
      else if (value == OVERLAY_SHOW_INPUT_PHYSICAL)
      {
         rect(ctx, dims, x - 6 * u, y, 5 * u, u, color);
         rect(ctx, dims, x - 4 * u, y - 2 * u, u, 5 * u, color);
         rect(ctx, dims, x + 2 * u, y, 2 * u, 2 * u, color);
         rect(ctx, dims, x + 5 * u, y - 2 * u, 2 * u, 2 * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_PORT
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_SHOW_INPUTS_PORT)
   {
      bool any = s->type == ST_INT && scalar < 0;
      unsigned port = s->type == ST_INT ? (unsigned)(int)scalar : value;
      if (!any && port >= MAX_USERS)
         return;

      menu_slot_grid(ctx, dims, x, y, u, MAX_USERS, any ? 0 : port,
            any ? MAX_USERS : port + 1, color, idle, rect);
      return;
   }

   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TRIGGER_DELAY)
   {
      unsigned delay = value;
      int left = x - 14 * u;
      int span = 28 * u;
      int mark;
      if (delay > OVERLAY_LIGHTGUN_TRIG_MAX_DELAY)
         return;

      /* Mark five-frame intervals and keep frame zero visible. */
      mark = left + (int)delay * span / OVERLAY_LIGHTGUN_TRIG_MAX_DELAY;
      if (entry)
         menu_input_meter_track(entry, left - view_x, y - view_y,
               span + u, 7 * u, mark - left, u);
      rect(ctx, dims, left, y, span + u, u, idle);
      for (i = 0; i <= OVERLAY_LIGHTGUN_TRIG_MAX_DELAY; i += 5)
         rect(ctx, dims, left + (int)i * span / OVERLAY_LIGHTGUN_TRIG_MAX_DELAY,
               y - 2 * u, u, 2 * u, idle);
      rect(ctx, dims, left, y, mark - left + u, 2 * u, color);
      rect(ctx, dims, mark, y - 3 * u, u, 7 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TWO_TOUCH_INPUT
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_THREE_TOUCH_INPUT
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_FOUR_TOUCH_INPUT)
   {
      unsigned action = value;
      unsigned touches = id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_TWO_TOUCH_INPUT
            ? 2 : id == MENU_ENUM_LABEL_INPUT_OVERLAY_LIGHTGUN_THREE_TOUCH_INPUT ? 3 : 4;
      x -= ((int)touches - 1) * 3 * u + 2 * u;
      for (i = 0; i < touches; i++, x += 6 * u)
      {
         if (action == OVERLAY_LIGHTGUN_ACTION_NONE)
            menu_diagram_frame(ctx, dims, x, y - 2 * u, 5 * u, 5 * u, u, idle, rect);
         else
            rect(ctx, dims, x, y - 2 * u, 5 * u, 5 * u, color);
      }
      return;
   }

   if (menu_overlay_frame(id))
   {
      bool portrait = id == MENU_ENUM_LABEL_OVERLAY_SCALE_PORTRAIT
                   || id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT;
      bool aspect = id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_LANDSCAPE
                 || id == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT;
      int w = portrait ? 3 * u : 6 * u;
      int h = portrait ? 5 * u : 3 * u;
      float factor = scalar;
      if (!(factor >= (aspect ? -2.0f : 0.0f) && factor <= 2.0f))
         return;

      /* Grab either frame. Keep the hit area stable even at zero scale. */
      if (entry)
      {
         bool vertical = portrait && aspect;
         int axis = vertical ? y - view_y : x - view_x;
         int cross = vertical ? x - view_x : y - view_y;
         int reach = (vertical ? 4 : 14) * u;
         menu_input_meter_track(entry, axis - reach, cross,
               2 * reach, (vertical ? 14 : 6) * u, 0, 2 * reach);
      }
      menu_diagram_frame(ctx, dims, x - 7 * u - w / 2, y - h / 2,
            w, h, u, idle, rect);
      x += 6 * u;
      if (aspect)
         factor = factor < 0 ? 1.0f / (1.0f - factor) : 1.0f + factor * 0.5f;
      if (portrait && factor > 1.0f)
         factor = 1.0f + (factor - 1.0f) * 0.4f;
      if (!aspect || !portrait)
         w = (int)(w * factor + 0.5f);
      if (!aspect || portrait)
         h = (int)(h * factor + 0.5f);
      if (w > 2 * u && h > 2 * u)
         menu_diagram_frame(ctx, dims, x - w / 2, y - h / 2, w, h, u, color, rect);
      else if (w && h)
         rect(ctx, dims, x - w / 2, y - h / 2, w, h, color);
      return;
   }

   if (menu_setting_is_overlay_separation(id))
   {
      bool vertical = id == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE
                   || id == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT;
      int span = vertical ? u : 6 * u;
      int gap;
      float separation = scalar;
      if (!(separation >= -2.0f && separation <= 2.0f))
         return;

      /* Move both halves symmetrically. Keep a pixel of travel on
       * either side of neutral even in a seven-pixel bitmap row. */
      gap = (int)(separation * 0.5f * span + (separation < 0 ? -0.5f : 0.5f));
      if (!gap && separation != 0.0f)
         gap = separation < 0 ? -1 : 1;
      gap += span + u;
      if (entry)
      {
         int axis = vertical ? y - view_y : x - view_x;
         int cross = vertical ? x - view_x : y - view_y;
         int reach = (vertical ? 3 : 14) * u;
         menu_input_meter_track(entry, axis - reach, cross + u / 2,
               2 * reach + u, MAX(6, 6 * u), 0, 2 * reach + u);
      }
      if (vertical)
      {
         rect(ctx, dims, x - u, y, 3 * u, u, idle);
         rect(ctx, dims, x - 5 * u, y - gap, 11 * u, u, color);
         rect(ctx, dims, x - 5 * u, y + gap, 11 * u, u, color);
      }
      else
      {
         rect(ctx, dims, x, y - u, u, 3 * u, idle);
         rect(ctx, dims, x - gap - u, y - 3 * u, 2 * u, 7 * u, color);
         rect(ctx, dims, x + gap, y - 3 * u, 2 * u, 7 * u, color);
      }
      return;
   }

   if (menu_setting_is_overlay_position(id))
   {
      bool vertical = id == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE
                   || id == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT;
      /* Overlay Y increases upwards, opposite to screen coordinates. */
      float offset = vertical ? -scalar : scalar;
      int delta;
      if (!(offset >= -1.0f && offset <= 1.0f))
         return;

      delta = menu_offset_axis(ctx, dims, x, y, u, vertical, offset, color, idle, rect);
      if (entry)
      {
         int span = (vertical ? 3 : 12) * u;
         int axis = vertical ? y - view_y : x - view_x;
         int cross = vertical ? x - view_x : y - view_y;
         menu_input_meter_track(entry, axis - span, cross + u / 2,
               2 * span + u, MAX(6, 5 * u), span + delta, u);
      }
      return;
   }

   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_METHOD
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD)
   {
      /* A centre near Up, with a contact patch extending to Right.
       * The dot and outline identify which measurements are used. */
      bool area = value != OVERLAY_CONTACT_METHOD_VECTOR;
      bool face = id == MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_METHOD;
      int cx = x + 9 * u;
      if (value >= OVERLAY_CONTACT_METHOD_LAST)
         return;
      if (area)
         menu_diagram_frame(ctx, dims, x - 14 * u, y - 3 * u,
               11 * u, 7 * u, u, color, rect);
      if (value != OVERLAY_CONTACT_METHOD_AREA)
         rect(ctx, dims, x - 10 * u, y - u, 3 * u, 3 * u, color);
      menu_diagram_arrow(ctx, dims, x, y, u, color, rect);
      for (i = 0; i < 4; i++)
      {
         bool active = i == 0 || (i == 1 && area);
         int thick = active ? 2 : 1;
         int wide = face ? thick : 3;
         int dx = i == 1 ? 4 - thick : i == 3 ? -3 : -wide / 2;
         int dy = i == 2 ? 4 - thick : i == 0 ? -3 : -wide / 2;
         rect(ctx, dims, cx + dx * u, y + dy * u,
               (i & 1 ? thick : wide) * u, (i & 1 ? wide : thick) * u,
               active ? color : idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_CONTACT_SCALE)
   {
      /* Show the scaled footprint about the same touch centre. */
      int radius;
      if (value < 50 || value > 300)
         return;
      radius = (int)((value * 5 * unit + 50) / 100);
      menu_diagram_frame(ctx, dims, x - radius, y - 3 * u,
            2 * radius, 7 * u, u, color, rect);
      rect(ctx, dims, x - u, y - u, 2 * u, 3 * u, color);
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               (value - s->aux.range.min) / (s->aux.range.max - s->aux.range.min));
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_OVERLAY_DPAD_DIAGONAL_SENSITIVITY
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ABXY_DIAGONAL_SENSITIVITY
         || id == MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE)
   {
      bool analog = id == MENU_ENUM_LABEL_INPUT_OVERLAY_ANALOG_RECENTER_ZONE;
      unsigned percent = value, divisor;
      int span = 15 * u;
      int radius, handle;
      if (percent > 100)
         return;

      /* A diameter through the stick, or a 90-degree sweep between
       * cardinals. The diagonal occupies p / (100 + p) of the sweep,
       * matching input_overlay_get_eightway_slope_limits(). */
      divisor = analog ? 100 : 100 + percent;
      radius = (span * percent + divisor / 2) / divisor;
      if (percent && !radius)
         radius = 1;
      if (analog && percent < 100 && radius == span)
         radius--;
      if (radius < span)
      {
         rect(ctx, dims, x - span, y - u, span - radius, 2 * u, idle);
         rect(ctx, dims, x + radius, y - u, span - radius, 2 * u, idle);
      }
      if (radius)
         rect(ctx, dims, x - radius, y - 2 * u, 2 * radius, 5 * u, color);

      /* The zone grows in both directions. Give the percentage its
       * own linear handle so either end of the range is reachable. */
      if (!entry)
         return;
      handle = (28 * u * percent + 50) / 100;
      menu_input_meter_track(entry, x - span - view_x, y - view_y,
            2 * span, 7 * u, handle, 2 * u);
      rect(ctx, dims, x - span, y + 5 * u, 2 * span, u, idle);
      rect(ctx, dims, x - span + handle, y + 4 * u, 2 * u, 3 * u, color);
      return;
   }
#endif
#ifdef HAVE_REWIND
   if (id == MENU_ENUM_LABEL_REWIND_GRANULARITY || id == MENU_ENUM_LABEL_REWIND_ENABLE)
   {
      /* Read from the current frame at right into the past. Tall
       * ticks are snapshots, short ticks are intervening frames. */
      bool toggle = id == MENU_ENUM_LABEL_REWIND_ENABLE;
      unsigned interval = toggle ? MAX(1u, settings->uints.rewind_granularity) : MAX(1u, value);
      for (i = 0; i < 15; i++)
      {
         bool saved = (!toggle || value) && i % interval == 0;
         rect(ctx, dims, x + (14 - 2 * (int)i) * u, saved ? y - 3 * u : y + u,
               u, saved ? 6 * u : 2 * u, saved ? color : idle);
      }
      if (entry && !toggle)
      {
         unsigned stop = 0;
         while (stop + 1 < ARRAY_SIZE(menu_rewind_steps)
               && interval > (unsigned)(menu_rewind_steps[stop]
                     + menu_rewind_steps[stop + 1]) / 2)
            stop++;
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               (float)stop / (ARRAY_SIZE(menu_rewind_steps) - 1));
      }
      return;
   }
#endif
#ifdef HAVE_RUNAHEAD
   if (menu_setting_is_runahead_count(id))
   {
      /* Outline the current frame. Run-ahead advances past it, while
       * preemptive frames replay the preceding input history. */
      bool replay = id == MENU_ENUM_LABEL_PREEMPT_FRAMES;
      unsigned count = value;
      int step, left;
      if (!count || count > 12)
         return;
      step = count <= 6 ? 4 * u : 2 * u;
      left = x - (5 * u + (int)count * step) / 2;
      menu_diagram_frame(ctx, dims, replay ? left + (int)count * step : left,
            y - 3 * u, 5 * u, 7 * u, u, color, rect);
      if (!replay)
         left += 6 * u;
      for (i = 0; i < count; i++, left += step)
         rect(ctx, dims, left, y - 2 * u, step - u, 5 * u, color);

      if (entry && s->aux.range.max > s->aux.range.min)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               (count - s->aux.range.min) / (s->aux.range.max - s->aux.range.min));
      return;
   }
#endif
   if (s->type == ST_STRING_OPTIONS)
   {
      /* Schematic symmetric kernels, independent of quality and ratio. */
      int base = y + 2 * u;
      rect(ctx, dims, x - 15 * u, base, 31 * u, u, idle);
      if (value == MENU_KERNEL_BYPASS)
         return;
      if (value == MENU_KERNEL_NEAREST)
      {
         rect(ctx, dims, x - 4 * u, base - 5 * u, 9 * u, 5 * u, color);
         return;
      }
      for (i = 0; i < 9; i++)
      {
         static const int8_t sinc[] = {6, 5, 3, 1, -1, -1, 0, 1, 1};
         static const int8_t cc[]   = {6, 6, 5, 4, 3, 2, 1, 0, 0};
         int h = value == MENU_KERNEL_SINC ? sinc[i] : cc[i];
         int top = h > 0 ? base - h * u : base + u;
         if (!h)
            continue;
         rect(ctx, dims, x + (int)i * u, top, u, abs(h) * u, color);
         if (i)
            rect(ctx, dims, x - (int)i * u, top, u, abs(h) * u, color);
      }
      return;
   }
#if defined(HAVE_SCREENSHOTS) && defined(HAVE_GFX_WIDGETS)
   if (id == MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_DURATION)
   {
      /* Widget hold times: 5 s, 2 s, 500 ms and a minimum visible tick. */
      int width = value == NOTIFICATION_SHOW_SCREENSHOT_DURATION_NORMAL ? 30
                : value == NOTIFICATION_SHOW_SCREENSHOT_DURATION_FAST ? 12
                : value == NOTIFICATION_SHOW_SCREENSHOT_DURATION_VERY_FAST ? 3 : 1;
      rect(ctx, dims, x - 15 * u, y, 30 * u, u, idle);
      rect(ctx, dims, x - 15 * u, y - 2 * u, width * u, 5 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_NOTIFICATION_SHOW_SCREENSHOT_FLASH)
   {
      /* Static pulse. Fast halves both the rise and the fade time. */
      int step = value == NOTIFICATION_SHOW_SCREENSHOT_FLASH_FAST ? 2 : 4;
      int left = x - 15 * u;
      rect(ctx, dims, left, y + 3 * u, 30 * u, u, idle);
      if (value != NOTIFICATION_SHOW_SCREENSHOT_FLASH_OFF)
         for (i = 0; i < 7; i++)
            rect(ctx, dims, left + (int)i * step * u, y + ((int)i - 4) * u,
                  step * u, (7 - i) * u, color);
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_X
         || id == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y)
   {
      bool vertical = id == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y;
      float px = vertical ? settings->floats.video_msg_pos_x : scalar;
      float py = vertical ? scalar : settings->floats.video_msg_pos_y;
      int dx, dy;
      if (!(px >= 0 && px <= 1 && py >= 0 && py <= 1))
         return;
      /* The OSD origin is bottom left. Keep the entire marker inside
       * the screen even at the extremes of either axis. */
      dx = (int)(20 * u * px + 0.5f);
      dy = (int)(10 * u * (1.0f - py) + 0.5f);
      rect(ctx, dims, x - 13 * u, y - 7 * u, 26 * u, u, idle);
      rect(ctx, dims, x - 13 * u, y + 6 * u, 26 * u, u, idle);
      rect(ctx, dims, x - 13 * u, y - 6 * u, u, 12 * u, idle);
      rect(ctx, dims, x + 12 * u, y - 6 * u, u, 12 * u, idle);
      rect(ctx, dims, x - 12 * u + dx, y - 6 * u + dy, 4 * u, 2 * u, color);
      if (entry && vertical)
         menu_input_meter_track(entry, y - 6 * u - view_y, x - view_x,
               12 * u, 13 * u, dy, 2 * u);
      else if (entry)
         menu_input_meter_track(entry, x - 12 * u - view_x, y - view_y,
               24 * u, 7 * u, dx, 4 * u);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY)
   {
      /* Blend once per shade, including for opaque bitmap backends. */
      unsigned opacity, shade;
      uint32_t dark, light;
      if (!(scalar >= 0 && scalar <= 1))
         return;
      opacity = (unsigned)(scalar * 255 + 0.5f);
      shade   = 255 - opacity;
      /* Bitmap callbacks accept opaque ARGB alongside native 16-bit ink. */
      dark    = rect == grid_gpu_rect ? color & 0xff000000 : 0xff000000;
      dark   |= (((settings->uints.video_msg_bgcolor_red & 255) * opacity + 64 * shade + 127) / 255) << 16;
      dark   |= (((settings->uints.video_msg_bgcolor_green & 255) * opacity + 64 * shade + 127) / 255) << 8;
      dark   |= ((settings->uints.video_msg_bgcolor_blue & 255) * opacity + 64 * shade + 127) / 255;
      light   = dark + ((160 * shade + 127) / 255) * 0x010101;
      if (light == dark)
         rect(ctx, dims, x - 14 * u, y - 4 * u, 28 * u, 8 * u, dark);
      else
      {
         for (i = 0; i < 7; i++)
         {
            int left = x + ((int)i * 4 - 14) * u;
            rect(ctx, dims, left, y - 4 * u, 4 * u, 4 * u, i & 1 ? light : dark);
            rect(ctx, dims, left, y, 4 * u, 4 * u, i & 1 ? dark : light);
         }
      }
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect, scalar);
      return;
   }
#ifdef HAVE_GFX_WIDGETS
   if (id == MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR
#if !defined(RARCH_CONSOLE) && !defined(RARCH_MOBILE)
         || id == MENU_ENUM_LABEL_MENU_WIDGET_SCALE_FACTOR_WINDOWED
#endif
      )
   {
      /* Scale a notification icon and two text lines together. Keep the
       * smallest sample legible and anchor it to the same lower edge. */
      int h, left, top, stroke;
      if (!(scalar >= 0.2f && scalar <= 5.01f))
         return;
      h      = 4 * u + (int)(scalar * 1.2f * u + 0.5f);
      left   = x - 15 * u;
      top    = y + 5 * u - h;
      stroke = (h + 1) / 4;
      rect(ctx, dims, left, top, h, h, color);
      rect(ctx, dims, left + h + u, top + stroke, 2 * h - u, stroke, color);
      rect(ctx, dims, left + h + u, top + h - stroke, h, stroke, idle);
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_VIDEO_FONT_SIZE)
   {
      /* Draw type samples without loading fonts at each candidate size.
       * Changing the actual setting can reinitialise the video driver. */
      int height, stroke, top;
      if (!(scalar >= s->aux.range.min && scalar <= s->aux.range.max && s->aux.range.max > s->aux.range.min))
         return;
      height = 5 * u + (int)(6 * u * (scalar - s->aux.range.min) / (s->aux.range.max - s->aux.range.min) + 0.5f);
      stroke = (height + 2) / 5;
      top    = y + 5 * u - height;
      rect(ctx, dims, x - 9 * u - height / 2, top, height, stroke, color);
      rect(ctx, dims, x - 9 * u - stroke / 2, top + stroke, stroke, height - stroke, color);
      rect(ctx, dims, x, top, 15 * u, stroke, idle);
      rect(ctx, dims, x, top + height - stroke, 10 * u, stroke, idle);
      return;
   }
   if (menu_setting_is_interval(id))
   {
      /* Separate the first few frames or seconds, then widen the gap
       * once per doubling. Only frame intervals have a slider range. */
      unsigned gap = 2 + MIN(value, 4u);
      if (entry && s->aux.range.max > s->aux.range.min && value >= s->aux.range.min && value <= s->aux.range.max)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               (value - s->aux.range.min) / (s->aux.range.max - s->aux.range.min));
      rect(ctx, dims, x - 15 * u, y, 31 * u, u, idle);
      if (!value)
         return;
      while (value >= 8 && gap < 14)
      {
         gap++;
         value >>= 1;
      }
      for (i = 0; i <= 28; i += gap)
         rect(ctx, dims, x + ((int)i - 15) * u, y - 3 * u, 2 * u, 7 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_MIDI_VOLUME)
   {
      unsigned level = MIN(value, 100u);
      for (i = 0; i < 10; i++)
      {
         int height = (int)(i + 1) * u;
         int left = x + ((int)i * 3 - 15) * u;
         int bottom = y + 4 * u;
         int fill = (height * (int)MIN(level, 10u) + 9) / 10;
         if (fill < height)
            rect(ctx, dims, left, bottom - height, 2 * u, height - fill, idle);
         if (fill)
            rect(ctx, dims, left, bottom - fill, 2 * u, fill, color);
         level -= MIN(level, 10u);
      }
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               MIN(value, 100u) / 100.0f);
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE
#ifdef HAVE_MICROPHONE
         || id == MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE
#endif
      )
   {
      /* Sample instants in 1/12000 second. At 192 kHz each tick
       * still has one unit of clear space before the next. */
      int left = x - 15 * u;
      rect(ctx, dims, left, y, 31 * u, u, idle);
      for (i = 0; i < 16 && i * 12000 < value; i++)
      {
         int offset = (int)((i * 384000 + value / 2) / value);
         if (offset > 30)
            break;
         rect(ctx, dims, left + offset * u, y - 2 * u, u, 5 * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR)
   {
      /* One tick per millisecond, with a taller stop at the floor. */
      for (i = 1; i <= 16; i++)
      {
         int h = i == value ? 3 : i < value ? 1 : 0;
         rect(ctx, dims, x + (2 * (int)i - 17) * u, y - h * u,
               u, (2 * h + 1) * u, i <= value ? color : idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_LATENCY
#ifdef HAVE_MICROPHONE
         || id == MENU_ENUM_LABEL_MICROPHONE_LATENCY
#endif
      )
   {
      /* Configured delay above the resulting driver request. Give
       * the first 16 ms half the width, then mark 64 and 512 ms. */
      unsigned request = menu_setting_latency_request(id, value);
      int left = x - 15 * u;
      for (i = 0; i < 2; i++)
      {
         unsigned ms = i ? request : value;
         int top = y + (i ? 1 : -3) * u;
         float units = ms <= 16 ? ms * (15.0f / 16.0f)
               : ms <= 64 ? 15.0f + (ms - 16) / 6.0f
               : 23.0f + (MIN(ms, 512u) - 64) / 64.0f;
         int w = (int)(units * u + 0.5f);
         if (w)
            rect(ctx, dims, left, top, w, 3 * u, color);
         if (w < 30 * u)
            rect(ctx, dims, left + w, top + u, 30 * u - w, u, idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_RESAMPLER_QUALITY
#ifdef HAVE_MICROPHONE
         || id == MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_QUALITY
#endif
      )
   {
      /* Each pair of samples represents one requested quality level.
       * Keep an unranked baseline for the resampler's own choice. */
      static const uint8_t peaks[] = {1, 2, 1, 3, 2, 3, 1, 2, 3, 1};
      if (value > RESAMPLER_QUALITY_HIGHEST)
         return;
      for (i = 0; i < ARRAY_SIZE(peaks); i++)
      {
         bool active = i < 2 * value;
         int h = active ? peaks[i] * u : 0;
         rect(ctx, dims, x + ((int)i * 3 - 15) * u, y - h,
               2 * u, 2 * h + u,
               active || value == RESAMPLER_QUALITY_DONTCARE ? color : idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_FORMAT_NEGOTIATION)
   {
      /* Requested sample width in bits, followed by one tile per byte.
       * Draw horizontal runs so bitmap menus need no extra font. */
      static const uint8_t bits[][5] = {
         {0x27, 0x64, 0x27, 0x25, 0x77}, /* 16 */
         {0x77, 0x11, 0x77, 0x14, 0x77}  /* 32 */
      };
      unsigned fp = value == AUDIO_FORMAT_NEGOTIATION_FLOAT;
      if (!fp && value != AUDIO_FORMAT_NEGOTIATION_INT16)
         return;
      for (i = 0; i < 5; i++)
      {
         unsigned row = bits[fp][i];
         int col = 0;
         while (col < 7)
         {
            int start = col;
            while (col < 7 && (row & (0x40 >> col)))
               col++;
            if (col > start)
               rect(ctx, dims, x + (start - 14) * u, y + ((int)i - 2) * u,
                     (col - start) * u, u, color);
            col++;
         }
      }
      for (i = 0; i < (fp ? 4u : 2u); i++)
         rect(ctx, dims, x + ((int)i * 5 - 4) * u, y - 2 * u, 4 * u, 5 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_OUTPUT_LAYOUT)
   {
      /* Top view of the requested layout. Keep the non-directional
       * LFE channel separate from the positioned speaker pairs. */
      uint32_t layout = audio_driver_layout_of_setting(value);
      int cx = (layout & AUDIO_SPEAKER_LOW_FREQUENCY) ? x - 4 * u : x;
      for (i = 0; i < 2; i++)
      {
         int col = cx + (i ? 5 : -7) * u;
         rect(ctx, dims, col, y - 3 * u, 3 * u, 2 * u, color);
         if (layout & AUDIO_SPEAKER_BACK_LEFT)
            rect(ctx, dims, col, y + 2 * u, 3 * u, 2 * u, color);
         if (layout & AUDIO_SPEAKER_SIDE_LEFT)
            rect(ctx, dims, cx + (i ? 9 : -11) * u, y - u, 2 * u, 3 * u, color);
      }
      if (layout & AUDIO_SPEAKER_FRONT_CENTER)
         rect(ctx, dims, cx - u, y - 3 * u, 3 * u, 2 * u, color);
      if (layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         menu_diagram_frame(ctx, dims, x + 9 * u, y - 2 * u, 5 * u, 5 * u, u, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_SAVESTATE_SLOT_SIZE
         || id == MENU_ENUM_LABEL_SAVESTATE_MAX_KEEP
         || id == MENU_ENUM_LABEL_REPLAY_MAX_KEEP)
   {
      unsigned count = value;
      if (!count)
         menu_diagram_infinity(ctx, dims, x, y, u, color, rect);
      else
      {
         /* Leave room for an ellipsis when the whole set cannot fit. */
         unsigned visible = count > 10 ? 8 : count;
         int left = x - (count > 10 ? 15 : (int)visible * 3 / 2) * u;
         for (i = 0; i < visible; i++, left += 3 * u)
            rect(ctx, dims, left, y - 2 * u, 2 * u, 5 * u, color);
         if (count > visible)
            for (i = 0; i < 3; i++, left += 2 * u)
               rect(ctx, dims, left, y + 2 * u, u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_MENU_FRAME_RATE)
   {
      /* Identify the selected timing source even without a loaded core. */
      if (value == MENU_FRAME_RATE_CONTENT)
      {
         int dy;
         menu_diagram_frame(ctx, dims, x - 5 * u, y - 3 * u, 11 * u, 7 * u, u, color, rect);
         for (dy = -2; dy <= 2; dy += 2)
         {
            rect(ctx, dims, x - 7 * u, y + dy * u, u, u, color);
            rect(ctx, dims, x + 7 * u, y + dy * u, u, u, color);
         }
         rect(ctx, dims, x - u, y - u, 2 * u, 3 * u, color);
         rect(ctx, dims, x + u, y, u, u, color);
      }
      else
      {
         menu_diagram_frame(ctx, dims, x - 5 * u, y - 3 * u, 11 * u, 5 * u, u, color, rect);
         rect(ctx, dims, x - u, y + 2 * u, 3 * u, u, color);
         rect(ctx, dims, x - 3 * u, y + 3 * u, 7 * u, u, color);
      }
      return;
   }
#ifdef HAVE_VIDEO_FILTER
   if (id == MENU_ENUM_LABEL_VIDEO_FILTER_THREADS)
   {
      unsigned threads = value;
      /* Automatic selects workers per filter, not a fixed count. */
      if (!threads)
      {
         menu_diagram_frame(ctx, dims, x - 7 * u, y - 3 * u, 15 * u, 7 * u, u, idle, rect);
         for (i = 0; i < 3; i++)
            rect(ctx, dims, x + ((int)i - 1) * 4 * u, y, u, u, color);
      }
      else
         menu_slot_grid(ctx, dims, x, y, u, 16, 0, threads, color, idle, rect);
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_VIDEO_MAX_FRAME_LATENCY || id == MENU_ENUM_LABEL_VIDEO_WAITABLE_SWAPCHAINS)
   {
      int latency = (int)scalar;
      unsigned frames;
      if (id == MENU_ENUM_LABEL_VIDEO_WAITABLE_SWAPCHAINS)
      {
         if (!value)
         {
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            return;
         }
         latency = settings->ints.video_max_frame_latency;
      }
      /* Show the requested queue depth. For -1 and 0, the extra bar
       * places the requested vblank wait before or after Present. */
      frames = (unsigned)MAX(1, MIN(4, latency));
      for (i = 0; i < frames; i++)
         menu_diagram_frame(ctx, dims, x + ((int)(2 * i + 1) - (int)frames) * 4 * u - 3 * u,
               y - 2 * u, 6 * u, 5 * u, u, color, rect);
      if (latency <= 0)
         rect(ctx, dims, x + (latency < 0 ? -6 : 5) * u, y - 3 * u, u, 7 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES || id == MENU_ENUM_LABEL_VIDEO_HARD_SYNC)
   {
      unsigned lead = value;
      if (id == MENU_ENUM_LABEL_VIDEO_HARD_SYNC)
      {
         if (!value)
         {
            /* No hard-sync limit is requested. */
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            return;
         }
         lead = settings->uints.video_hard_sync_frames;
      }
      lead = MIN(lead, 3u);
      /* Align the first CPU and GPU frames, then extend the CPU row. */
      for (i = 0; i <= lead; i++)
         rect(ctx, dims, x + (7 * (int)i - 13) * u, y - 3 * u, 5 * u, 3 * u, color);
      rect(ctx, dims, x - 13 * u, y + u, 5 * u, 3 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_FASTFORWARD_FRAMESKIP || id == MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES)
   {
      /* One example of an omitted presentation, independent of cadence. */
      for (i = 0; i < 4; i++)
      {
         int left = x + ((int)i * 8 - 15) * u;
         if (value && i == 2)
            rect(ctx, dims, left + u, y, 4 * u, u, idle);
         else
         {
            menu_diagram_frame(ctx, dims, left, y - 2 * u,
                  6 * u, 5 * u, u, color, rect);
            /* The core repeats the second frame. Matching marks show
             * the repeated content even on a single-colour display. */
            if (id == MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES)
               rect(ctx, dims, left + (i ? (i == 3 ? 4 : 2) : 1) * u,
                     y, u, u, color);
         }
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY || id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO)
   {
      unsigned delay = id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY ? value : settings->uints.video_frame_delay;
      bool automatic = id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY_AUTO ? value != 0 : settings->bools.video_frame_delay_auto;
      float rate = settings->floats.video_refresh_rate;
      int left = x - 15 * u;
      int width = 28 * u;
      int target;
      if (!(rate > 0.0f))
         return;
      /* Values below 20 are milliseconds. Auto starts at 3/4 of a
       * refresh when no explicit target is set. */
      target = menu_delay_offset(delay >= 20 ? delay / 100.0f
            : (!delay && automatic ? 0.75f : delay * rate / 1000.0f), width);
      if (entry && id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY)
         menu_slider_track(entry, left - view_x, y - view_y, width + 2 * u,
               7 * u, (float)target / width);
      rect(ctx, dims, left, y - u, width + 2 * u, u, idle);
      rect(ctx, dims, left + target, y - 3 * u, 2 * u, 4 * u, color);
      if (automatic && entry)
      {
         int effective = menu_delay_offset(
               video_state_get_ptr()->frame_delay_effective * rate / 1000.0f, width);
         rect(ctx, dims, left + effective, y + 2 * u, 2 * u, 2 * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_MAX_SWAPCHAIN_IMAGES)
   {
      unsigned images = value;
      if (!images || images > 4)
         return;
      /* Show the requested image count, independent of the number
       * the presentation backend can actually provide. */
      x -= ((int)images * 7 - 2) * u / 2;
      for (i = 0; i < images; i++, x += 7 * u)
         menu_diagram_frame(ctx, dims, x, y - 2 * u, 6 * u, 5 * u, u, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SHADER_SUBFRAMES)
   {
      unsigned passes = value;
      int left = x - 15 * u;
      int width = (passes == 16 ? 31 : 30) * u;
      if (!passes || passes > 16)
         return;

      /* One source frame above its equal time slices. Distribute
       * rounding across the row so the last slice ends at the edge. */
      rect(ctx, dims, left, y - 3 * u, width, u, idle);
      if (passes == 1)
         menu_diagram_frame(ctx, dims, left, y - u, width, 5 * u, u, color, rect);
      else
      {
         int step = width + u;
         for (i = 0; i < passes; i++)
         {
            int start = (int)i * step / (int)passes;
            int end = (int)(i + 1) * step / (int)passes;
            rect(ctx, dims, left + start, y - u, end - start - u, 5 * u, color);
         }
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL
         || id == MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION
         || id == MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES)
   {
      bool swap = id == MENU_ENUM_LABEL_VIDEO_SWAP_INTERVAL;
      unsigned period = swap ? value
                             : (id == MENU_ENUM_LABEL_VIDEO_BLACK_FRAME_INSERTION
                                   ? value : settings->uints.video_black_frame_insertion) + 1;
      unsigned count;
      int step;
      /* Auto has no fixed cadence. BFI starts with the original frame,
       * then any lit duplicates, then the clamped number of dark frames. */
      if (!period || period > 16)
         return;
      held = swap ? 1 : period - MIN(period - 1,
            id == MENU_ENUM_LABEL_VIDEO_BFI_DARK_FRAMES
               ? value : settings->uints.video_bfi_dark_frames);
      /* Show whole cycles. Use wider marks for common short periods. */
      count = (period <= 8 ? 8 : 16) / period * period;
      step  = period <= 8 ? 4 * u : 2 * u;
      x -= ((int)count * step - u) / 2;
      for (i = 0; i < count; i++, x += step)
      {
         bool lit = i % period < held;
         rect(ctx, dims, x, lit ? y - 3 * u : y + u, step - u,
               lit ? 6 * u : 2 * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_AUDIO_RATE_CONTROL_DELTA
         || id == MENU_ENUM_LABEL_AUDIO_MAX_TIMING_SKEW)
   {
      /* Both tolerances extend either side of the nominal rate.
       * Keep zero distinct even at the smallest bitmap scale. */
      int reach;
      if (!(scalar >= 0.0f && scalar <= s->aux.range.max && s->aux.range.max > 0.0f))
         return;

      rect(ctx, dims, x - 14 * u, y, 29 * u, u, idle);
      if (scalar > 0.0f)
      {
         reach = 2 * u + (int)(12 * u * scalar / s->aux.range.max + 0.5f);
         rect(ctx, dims, x - reach, y, 2 * reach + u, u, color);
         rect(ctx, dims, x - reach, y - 2 * u, u, 5 * u, color);
         rect(ctx, dims, x + reach, y - 2 * u, u, 5 * u, color);
      }
      rect(ctx, dims, x, y - 3 * u, u, 7 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_FASTFORWARD_RATIO
         || id == MENU_ENUM_LABEL_SLOWMOTION_RATIO)
   {
      bool slow = id == MENU_ENUM_LABEL_SLOWMOTION_RATIO;
      float ratio = scalar;
      int normal = 30 * u, speed = normal;
      if (!(ratio >= 0.0f))
         return;
      if (entry && ratio >= s->aux.range.min && ratio <= s->aux.range.max)
      {
         /* Reserve 20 of 28 units for 0-10x, leaving eight for
          * higher caps. Zero retains the unlimited setting. */
         float fraction = slow ? (ratio - s->aux.range.min) / (s->aux.range.max - s->aux.range.min)
               : ratio <= 10.0f ? ratio * 2.0f / 28.0f
               : (20.0f + 8.0f * (ratio - 10.0f) / (s->aux.range.max - 10.0f)) / 28.0f;
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               fraction);
      }
      if (!slow && ratio < 0.1f)
      {
         menu_diagram_infinity(ctx, dims, x, y, u, color, rect);
         return;
      }
      /* Normal speed above, configured speed below. Scale both by
       * the faster rate so sub-unity fast-forward caps work too. */
      if (slow && ratio > 1.0f)
         speed = MAX(1, (int)(normal / ratio + 0.5f));
      else if (!slow && ratio > 1.0f)
         normal = MAX(1, (int)(speed / ratio + 0.5f));
      else if (!slow)
         speed = MAX(1, (int)(normal * ratio + 0.5f));
      rect(ctx, dims, x - 15 * u, y - 3 * u, normal, 2 * u, idle);
      rect(ctx, dims, x - 15 * u, y + u, speed, 3 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO)
   {
      float ratio = scalar;
      /* Negative values use the aspect calculated from core geometry. */
      if (ratio < 0.0f)
         ratio = aspectratio_lut[ASPECT_RATIO_CONFIG].value;
      menu_aspect_frame(ctx, dims, x, y, u, ratio, 30, color, rect);
      return;
   }
   if (s->type == ST_FLOAT)
   {
      bool vertical = id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_Y;
      float bias = scalar;
#ifdef RARCH_MOBILE
      vertical = vertical || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_BIAS_PORTRAIT_Y;
#endif
      if (!(bias >= 0.0f && bias <= 1.0f))
         return;
      /* Show the spare space on the selected axis only. */
      menu_diagram_frame(ctx, dims, x - 8 * u, y - 3 * u, 17 * u, 7 * u, u, idle, rect);
      if (vertical)
         rect(ctx, dims, x - 6 * u, y - u + (int)(bias * 2 * u + 0.5f),
               13 * u, u, color);
      else
         rect(ctx, dims, x - 6 * u + (int)(bias * 6 * u + 0.5f), y - u,
               7 * u, 3 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN)
   {
      /* Schematic display and usable area. Keep a gap around any
       * nonzero margin, even at the bitmap drivers' smallest scale. */
      float fraction = MIN((float)value, s->aux.range.max) / s->aux.range.max;
      int inset = value ? MAX(u, (int)(3 * u * fraction + 0.5f)) : 0;
      menu_diagram_frame(ctx, dims, x - 12 * u, y - 4 * u,
            24 * u, 9 * u, u, idle, rect);
      rect(ctx, dims, x - 11 * u + inset, y - 3 * u + inset,
            22 * u - 2 * inset, 7 * u - 2 * inset, color);
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y,
               u, color, idle, rect, fraction);
      return;
   }
#ifdef GEKKO
   if (id == MENU_ENUM_LABEL_VIDEO_VFILTER)
   {
      /* Bar height is the GX copy filter weight at each vertical tap. */
      static const uint8_t weights[2][7] = {
         { 0, 0, 21, 22, 21, 0, 0 },
         { 8, 8, 10, 12, 10, 8, 8 }
      };
      for (i = 0; i < 7; i++)
      {
         int height = (weights[value != 0][i] * 7 * u + 11) / 22;
         if (height)
            rect(ctx, dims, x + ((int)i * 4 - 13) * u, y + 4 * u - height,
                  3 * u, height, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_VI_WIDTH)
   {
      unsigned width = MAX(640u, MIN(value, 720u));
      int half = (int)((width * 15 * u + 360) / 720);
      /* Show horizontal coverage independently of the system X offset. */
      rect(ctx, dims, x - 15 * u, y - 3 * u, 30 * u, u, idle);
      rect(ctx, dims, x - half, y - u, 2 * half, 4 * u, color);
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u,
               color, idle, rect, (width - 640) / 80.0f);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_TOP
         || id == MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_BOTTOM)
   {
      bool top = id == MENU_ENUM_LABEL_VIDEO_OVERSCAN_CORRECTION_TOP;
      unsigned upper = top ? value : settings->uints.video_overscan_correction_top;
      unsigned lower = top ? settings->uints.video_overscan_correction_bottom : value;
      /* Keep both corrected edges visible at bitmap resolution. */
      int dy = (MIN(upper, 24u) * 3 * u + 23) / 24;
      int dh = (MIN(lower, 24u) * 3 * u + 23) / 24;
      menu_diagram_frame(ctx, dims, x - 11 * u, y - 4 * u,
            22 * u, 9 * u, u, idle, rect);
      rect(ctx, dims, x - 10 * u, y - 3 * u + dy,
            20 * u, 7 * u - dy - dh, color);
      if (entry)
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u,
               color, idle, rect, MIN(value, 24u) / 24.0f);
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_VIDEO_GPU_SCREENSHOT)
   {
      /* Mark the preferred capture stage: core frame or rendered viewport.
       * Actual readback depends on the core and video driver. */
      int selected_x = value ? x + 5 * u : x - 14 * u;
      menu_diagram_frame(ctx, dims, x - 14 * u, y - 3 * u,
            9 * u, 6 * u, u, value ? idle : color, rect);
      menu_diagram_arrow(ctx, dims, x, y, u, idle, rect);
      menu_diagram_frame(ctx, dims, x + 5 * u, y - 3 * u,
            9 * u, 6 * u, u, value ? color : idle, rect);
      rect(ctx, dims, selected_x, y + 4 * u, 9 * u, u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_CROP_OVERSCAN)
   {
      /* The core chooses the actual crop. Outline the overscan area
       * around the same central picture when the full image is requested. */
      if (!value)
         menu_diagram_frame(ctx, dims, x - 10 * u, y - 4 * u,
               21 * u, 9 * u, u, idle, rect);
      rect(ctx, dims, x - 8 * u, y - 2 * u, 17 * u, 5 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_MONITOR_INDEX)
   {
      /* Slots represent selectable indices, independent of connected
       * outputs. Auto leaves every slot unselected. */
      menu_slot_grid(ctx, dims, x, y, u, 15, value ? value - 1 : 0,
            value, color, idle, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_FSE_NEGOTIATION)
   {
      /* A broken line denotes permission; a solid line denotes an
       * explicit acquisition request. Neither reports the driver result. */
      if (value >= VIDEO_FSE_LAST)
         return;
      if (value == VIDEO_FSE_FORCED)
         rect(ctx, dims, x - 13 * u, y, 11 * u, u, color);
      else
         for (i = 0; i < 3; i++)
            rect(ctx, dims, x + ((int)i * 4 - 13) * u, y, 2 * u, u, color);
      menu_diagram_arrow(ctx, dims, x, y, u, color, rect);
      menu_diagram_frame(ctx, dims, x + 5 * u, y - 3 * u,
            10 * u, 7 * u, u, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_WINDOWED_FULLSCREEN)
   {
      /* A fullscreen window uses the desktop mode. Draw the desktop
       * behind it as an exploded view so both layers remain visible. */
      int left = x - 8 * u;
      if (value)
      {
         left += 2 * u;
         rect(ctx, dims, left - 4 * u, y - 4 * u, 16 * u, u, idle);
         rect(ctx, dims, left - 4 * u, y - 3 * u, u, 6 * u, idle);
      }
      menu_diagram_frame(ctx, dims, left, y - 2 * u, 16 * u, 7 * u, u, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN)
   {
      /* The outline is the display. Show the requested window mode
       * independently of content aspect and viewport scaling. */
      int w = value ? 18 * u : 10 * u;
      int h = value ? 7 * u : 3 * u;
      menu_diagram_frame(ctx, dims, x - 10 * u, y - 4 * u,
            20 * u, 9 * u, u, idle, rect);
      rect(ctx, dims, x - w / 2, y + u / 2 - h / 2, w, h, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_WINDOW_SHOW_DECORATIONS)
   {
      /* Keep the same content rectangle inside the optional window chrome. */
      if (value)
      {
         menu_diagram_frame(ctx, dims, x - 10 * u, y - 4 * u, 20 * u, 8 * u,
               u, color, rect);
         rect(ctx, dims, x - 9 * u, y - 3 * u, 18 * u, u, color);
      }
      rect(ctx, dims, x - 8 * u, y - u, 16 * u, 3 * u, idle);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SMOOTH)
   {
      /* Sample across a dark and a bright texel. Height represents
       * brightness so the transition also reads in one colour. */
      for (i = 0; i < 7; i++)
      {
         int height = value ? (int)i + 1 : (i < 3 ? 1 : 7);
         rect(ctx, dims, x + ((int)i * 4 - 13) * u, y + (4 - height) * u,
               3 * u, height * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_AXIS)
   {
      unsigned axis = value;
      /* Full steps span six units. Insert a midpoint for half steps. */
      if (axis != VIDEO_SCALE_INTEGER_AXIS_Y)
      {
         int step = (axis == VIDEO_SCALE_INTEGER_AXIS_XHALF
                  || axis == VIDEO_SCALE_INTEGER_AXIS_Y_XHALF
                  || axis == VIDEO_SCALE_INTEGER_AXIS_YHALF_XHALF) ? 3 : 6;
         int col;
         for (col = -6; col <= 6; col += step)
            rect(ctx, dims, x + col * u, y - 3 * u, u, 7 * u, color);
      }
      if (axis != VIDEO_SCALE_INTEGER_AXIS_X && axis != VIDEO_SCALE_INTEGER_AXIS_XHALF)
      {
         rect(ctx, dims, x - 6 * u, y - 3 * u, 13 * u, u, color);
         rect(ctx, dims, x - 6 * u, y + 3 * u, 13 * u, u, color);
         if (axis == VIDEO_SCALE_INTEGER_AXIS_YHALF_XHALF)
            rect(ctx, dims, x - 6 * u, y, 13 * u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_SCALING || id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER)
   {
      unsigned mode = value;
      bool smart;
      if (id == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER)
      {
         if (!value)
         {
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            return;
         }
         mode = settings->uints.video_scale_integer_scaling;
      }
      smart = mode == VIDEO_SCALE_INTEGER_SCALING_SMART;
      /* Smart may fit or crop. Show both outcomes side by side. */
      for (i = 0; i < (smart ? 2u : 1u); i++)
      {
         bool crop = smart ? i != 0 : mode == VIDEO_SCALE_INTEGER_SCALING_OVERSCALE;
         int cx = smart ? x + (i ? 7 : -7) * u : x;
         int half = crop ? 6 * u : 2 * u;
         menu_diagram_frame(ctx, dims, cx - 4 * u, y - 3 * u, 9 * u, 7 * u, u, idle, rect);
         rect(ctx, dims, cx - half, y - u, 2 * half + u, 3 * u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_SCALE
         || id == MENU_ENUM_LABEL_VIDEO_WINDOW_CUSTOM_SIZE_ENABLE
         || id == MENU_ENUM_LABEL_VIDEO_WINDOW_SAVE_POSITION)
   {
      if (id != MENU_ENUM_LABEL_VIDEO_SCALE)
      {
         unsigned size = settings->uints.window_position_dims;
         if (settings->bools.video_window_fit_display)
            return;
         if (value && VIDEO_SCALE_W(size) && VIDEO_SCALE_H(size))
         {
            menu_aspect_frame(ctx, dims, x, y, u,
                  (float)VIDEO_SCALE_W(size) / VIDEO_SCALE_H(size), 30, color, rect);
            return;
         }
         value = settings->uints.video_scale;
      }
      /* One block per whole multiple, including the first at 1x. */
      for (i = 0; i < 10; i++)
      {
         bool lit = i < value;
         rect(ctx, dims, x + (3 * (int)i - 14) * u, lit ? y - 2 * u : y + 2 * u,
               2 * u, lit ? 5 * u : u, lit ? color : idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX
         || id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_ASPECT_RATIO_INDEX
         || id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY)
   {
      bool window = id != MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX;
      unsigned idx = value;
      float ratio;
      if (id == MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_DISPLAY)
      {
         if (!value)
         {
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            return;
         }
         idx = settings->uints.video_window_fit_aspect_ratio_idx;
      }
      if (idx >= ASPECT_RATIO_END)
         return;
      /* Full fills the available area regardless of the content aspect. */
      if (window && idx == ASPECT_RATIO_FULL)
      {
         rect(ctx, dims, x - 6 * u, y - 3 * u, 13 * u, 7 * u, color);
         return;
      }
      ratio = (!entry || window || idx < ASPECT_RATIO_CONFIG)
            ? aspectratio_lut[idx].value : video_driver_get_aspect_ratio();
      if (!entry && idx == ASPECT_RATIO_FULL)
      {
         unsigned output = VIDEO_DRIVER_OUTPUT_DIMS(video_state_get_ptr());
         if (VIDEO_SCALE_W(output) && VIDEO_SCALE_H(output))
            ratio = (float)VIDEO_SCALE_W(output) / VIDEO_SCALE_H(output);
      }
      if (idx == ASPECT_RATIO_CUSTOM)
      {
         unsigned vp = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings)->dims;
         if (VIDEO_SCALE_W(vp) && VIDEO_SCALE_H(vp))
            ratio = (float)VIDEO_SCALE_W(vp) / VIDEO_SCALE_H(vp);
         else if (window || !entry)
            ratio = aspectratio_lut[ASPECT_RATIO_CORE].value;
      }
      menu_aspect_frame(ctx, dims, x, y, u, ratio, 30, color, rect);
      return;
   }
   switch (id)
   {
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_HEIGHT:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX:
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X:
      case MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y:
      {
         unsigned size = settings->uints.window_position_dims;
         bool horizontal = id == MENU_ENUM_LABEL_VIDEO_WINDOW_WIDTH
               || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH
               || id == MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX
               || id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X;
         if (id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_WIDTH
               || id == MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT)
            size = VIDEO_ACTIVE_CUSTOM_VIEWPORT(settings)->dims;
         else if (id == MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_WIDTH_MAX
               || id == MENU_ENUM_LABEL_VIDEO_WINDOW_AUTO_HEIGHT_MAX)
            size = settings->uints.window_auto_dims_max;
         else if (id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN_X
               || id == MENU_ENUM_LABEL_VIDEO_FULLSCREEN_Y)
            size = VIDEO_SCALE_PACK(settings->uints.video_fullscreen_x,
                  settings->uints.video_fullscreen_y);

         if (!entry)
            size = horizontal ? VIDEO_SCALE_PACK(value, VIDEO_SCALE_H(size))
                              : VIDEO_SCALE_PACK(VIDEO_SCALE_W(size), value);
         /* Separate the ruler from the frame even on monochrome menus.
          * An automatic dimension has no fixed aspect. */
         if (horizontal)
            rect(ctx, dims, x - 14 * u, y, 7 * u, u, color);
         else
            rect(ctx, dims, x - 11 * u, y - 3 * u, u, 7 * u, color);
         if (VIDEO_SCALE_W(size) && VIDEO_SCALE_H(size))
            menu_aspect_frame(ctx, dims, x + 5 * u, y, u,
                  (float)VIDEO_SCALE_W(size) / VIDEO_SCALE_H(size), 20, color, rect);
         return;
      }
      default:
         break;
   }
   if (id == MENU_ENUM_LABEL_SCREEN_ORIENTATION)
   {
      /* Mark the display's original top edge. Screen orientation takes
       * clockwise quarter turns; menu_rotation_frame counts the other way. */
      if (value < ORIENTATION_END)
         menu_rotation_frame(ctx, dims, x, y, u, (4 - value) & 3, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_VIDEO_ROTATION || id == MENU_ENUM_LABEL_VIDEO_ALLOW_ROTATE)
   {
      unsigned base = 0;
      unsigned turns = value;
      if (id == MENU_ENUM_LABEL_VIDEO_ALLOW_ROTATE)
      {
         base = settings->uints.video_rotation & 3;
         turns = base + (value ? retroarch_get_core_requested_rotation() : 0);
      }
      menu_rotation_frame(ctx, dims, x - 8 * u, y, u, base, color, rect);
      menu_diagram_arrow(ctx, dims, x, y, u, color, rect);
      menu_rotation_frame(ctx, dims, x + 8 * u, y, u,
            turns & 3, color, rect);
      return;
   }
   if (id == MENU_ENUM_LABEL_MENU_THUMBNAIL_PREVIEW_THREADS)
   {
      int left = x - 15 * u;
      if (value < 1 || value > 8)
         return;
      /* Each bar represents one configured worker. The eight centres
       * coincide with the eight steps of the pointer track. */
      if (entry)
         menu_input_meter_track(entry, left - view_x, y - view_y,
               31 * u, 7 * u, (value - 1) * 4 * u, 3 * u);
      for (i = 0; i < 8; i++)
         rect(ctx, dims, left + (int)i * 4 * u, y - (i < value ? 3 : 1) * u,
               3 * u, (i < value ? 7 : 3) * u, i < value ? color : idle);
      return;
   }
#ifdef HAVE_XMB
   if (id == MENU_ENUM_LABEL_XMB_CONTROLS)
   {
      /* Show the configured placement even when the active input
       * temporarily overrides it via Auto-Switch Controls. */
      menu_diagram_frame(ctx, dims, x - 8 * u, y - 3 * u,
            17 * u, 7 * u, u, idle, rect);
      if (value == 1)
      {
         for (i = 0; i < 3; i++)
            rect(ctx, dims, x + (5 * (int)i - 6) * u, y + u, 4 * u, 2 * u, color);
      }
      else
      {
         rect(ctx, dims, x + 2 * u, y - 2 * u, u, 5 * u, color);
         for (i = 0; i < 3; i++)
            rect(ctx, dims, x + 4 * u, y + (2 * (int)i - 2) * u, 4 * u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_XMB_LAYOUT)
   {
      /* Auto adapts to the display, so show both silhouettes. */
      if (value == 0 || value == 1)
      {
         int cx = value ? x : x - 7 * u;
         menu_diagram_frame(ctx, dims, cx - 5 * u, y - 3 * u,
               11 * u, 6 * u, u, color, rect);
         rect(ctx, dims, cx - 2 * u, y + 3 * u, 5 * u, u, color);
      }
      if (value == 0 || value == 2)
      {
         int cx = value ? x : x + 7 * u;
         menu_diagram_frame(ctx, dims, cx - 6 * u, y - 2 * u,
               13 * u, 5 * u, u, color, rect);
         rect(ctx, dims, cx - 4 * u, y, u, u, color);
         rect(ctx, dims, cx + 4 * u, y, u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_XMB_CURRENT_MENU_ICON)
   {
      int title = value == XMB_CURRENT_MENU_ICON_TITLE ? 4 : 8;
      rect(ctx, dims, x - title * u, y - 2 * u, 7 * u, u, idle);
      rect(ctx, dims, x, y + 2 * u, 9 * u, u, idle);
      if (value == XMB_CURRENT_MENU_ICON_TITLE)
         rect(ctx, dims, x - 8 * u, y - 3 * u, 3 * u, 3 * u, color);
      else if (value == XMB_CURRENT_MENU_ICON_NORMAL)
         rect(ctx, dims, x - 5 * u, y + u, 3 * u, 3 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_XMB_RIBBON_ENABLE)
   {
      switch (value)
      {
         case XMB_SHADER_PIPELINE_SIMPLE_RIBBON:
         case XMB_SHADER_PIPELINE_RIBBON:
         {
            static const int8_t wave[] = {0, -1, -2, -2, -1, 0, 1, 2, 2, 1, 0};
            for (i = 0; i < ARRAY_SIZE(wave); i++)
            {
               int left = x + (2 * (int)i - 10) * u;
               if (value == XMB_SHADER_PIPELINE_RIBBON)
                  rect(ctx, dims, left, y - wave[i] * u, 2 * u, u, idle);
               rect(ctx, dims, left, y + wave[i] * u, 2 * u, u, color);
            }
            return;
         }
         case XMB_SHADER_PIPELINE_BOKEH:
            for (i = 0; i < 3; i++)
            {
               int cx = x + ((int)i - 1) * 7 * u;
               int cy = y + (i == 1 ? -1 : 1) * u;
               uint32_t tint = i == 1 ? color : idle;
               rect(ctx, dims, cx - u, cy - 2 * u, 3 * u, 5 * u, tint);
               rect(ctx, dims, cx - 2 * u, cy - u, u, 3 * u, tint);
               rect(ctx, dims, cx + 2 * u, cy - u, u, 3 * u, tint);
            }
            return;
         case XMB_SHADER_PIPELINE_SIMPLE_SNOW:
         case XMB_SHADER_PIPELINE_SNOW:
            /* Reuse the two particle densities without running a shader. */
            id = MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT;
            value = value == XMB_SHADER_PIPELINE_SIMPLE_SNOW
                  ? RGUI_PARTICLE_EFFECT_SNOW : RGUI_PARTICLE_EFFECT_SNOW_ALT;
            break;
         case XMB_SHADER_PIPELINE_SNOWFLAKE:
         case XMB_SHADER_PIPELINE_WALLPAPER:
            id = MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION;
            value = value == XMB_SHADER_PIPELINE_SNOWFLAKE
                  ? MENU_SCREENSAVER_SNOW : MENU_SCREENSAVER_BLANK;
            break;
         default:
            return;
      }
   }
#endif
#ifdef HAVE_OZONE
   if (id == MENU_ENUM_LABEL_OZONE_FONT_SCALE)
   {
      /* Compare three text sizes on a common baseline. */
      for (i = 0; i < 3; i++)
      {
         int height = value == OZONE_FONT_SCALE_SEPARATE ? 7 - 2 * (int)i
               : value == OZONE_FONT_SCALE_GLOBAL ? 7 : 5;
         int cx = x + ((int)i - 1) * 7 * u;
         int top = y + (4 - height) * u;
         int half = height == 3 ? 1 : 2;
         uint32_t tint = value == OZONE_FONT_SCALE_NONE ? idle : color;
         rect(ctx, dims, cx - half * u, top, (2 * half + 1) * u, u, tint);
         rect(ctx, dims, cx, top + u, u, (height - 1) * u, tint);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_OZONE_HEADER_SEPARATOR)
   {
      int half = value == OZONE_HEADER_SEPARATOR_NORMAL ? 6 : 9;
      rect(ctx, dims, x - 9 * u, y, 5 * u, u, idle);
      rect(ctx, dims, x + 7 * u, y, 3 * u, u, idle);
      if (value != OZONE_HEADER_SEPARATOR_NONE)
      {
         rect(ctx, dims, x - half * u, y - 2 * u, (2 * half + 1) * u, u, color);
         rect(ctx, dims, x - half * u, y + 2 * u, (2 * half + 1) * u, u, color);
      }
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT)
   {
      if (value == RGUI_PARTICLE_EFFECT_RAIN)
      {
         for (i = 0; i < 5; i++)
            rect(ctx, dims, x + ((int)i - 2) * 4 * u,
                  y + ((i & 1) ? -3 : -1) * u, u, 5 * u, color);
         return;
      }
      if (value == RGUI_PARTICLE_EFFECT_SNOW || value == RGUI_PARTICLE_EFFECT_SNOW_ALT)
      {
         /* Alternate snow mixes one-, two- and three-pixel flakes. */
         for (i = 0; i < 7; i++)
         {
            int side = value == RGUI_PARTICLE_EFFECT_SNOW ? u : (1 + (int)i % 3) * u;
            rect(ctx, dims, x + ((int)i - 3) * 3 * u,
                  y + ((i & 1) ? -3 : 1) * u, side, side, color);
         }
         return;
      }
      if (value == RGUI_PARTICLE_EFFECT_VORTEX)
         value = MENU_SCREENSAVER_VORTEX;
      else if (value == RGUI_PARTICLE_EFFECT_STARFIELD)
         value = MENU_SCREENSAVER_STARFIELD;
      else
         value = MENU_SCREENSAVER_BLANK;
   }
   if (id == MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION
         || id == MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT)
   {
      switch (value)
      {
         case MENU_SCREENSAVER_BLANK:
            menu_diagram_frame(ctx, dims, x - 6 * u, y - 3 * u,
                  13 * u, 7 * u, u, idle, rect);
            break;
         case MENU_SCREENSAVER_SNOW:
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, color);
            rect(ctx, dims, x, y - 3 * u, u, 7 * u, color);
            for (i = 0; i < 4; i++)
            {
               int dx = (i & 1) ? u : -u;
               int dy = (i & 2) ? u : -u;
               rect(ctx, dims, x + dx, y + dy, u, u, color);
               rect(ctx, dims, x + 2 * dx, y + 2 * dy, u, u, color);
               rect(ctx, dims, x + 8 * dx, y + 2 * dy, u, u, idle);
            }
            break;
         case MENU_SCREENSAVER_STARFIELD:
            rect(ctx, dims, x, y, u, u, color);
            for (i = 0; i < 2; i++)
            {
               int d = i ? u : -u;
               rect(ctx, dims, x + 5 * d - u, y - 2 * u, 3 * u, u, color);
               rect(ctx, dims, x + 9 * d - 2 * u, y + 2 * u, 5 * u, u, color);
               rect(ctx, dims, x + 12 * d - u, y - u, 3 * u, u, idle);
            }
            break;
         case MENU_SCREENSAVER_VORTEX:
            rect(ctx, dims, x - 5 * u, y - 3 * u, 11 * u, u, color);
            rect(ctx, dims, x + 5 * u, y - 2 * u, u, 6 * u, color);
            rect(ctx, dims, x - 3 * u, y + 3 * u, 8 * u, u, color);
            rect(ctx, dims, x - 3 * u, y - u, u, 4 * u, color);
            rect(ctx, dims, x - 2 * u, y - u, 5 * u, u, color);
            rect(ctx, dims, x + 2 * u, y, u, 2 * u, color);
            rect(ctx, dims, x, y + u, 2 * u, u, color);
            break;
      }
      return;
   }
#ifdef HAVE_MATERIALUI
   if (id == MENU_ENUM_LABEL_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION)
   {
      /* Top row is a plain list, bottom row includes artwork. */
      int list = value == MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_DISABLED ? 9 : 5;
      int art = value == MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION_ALWAYS ? 5 : 9;
      rect(ctx, dims, x - list * u, y - 3 * u, (2 * list + 1) * u, u, color);
      rect(ctx, dims, x - list * u, y - u, (2 * list - 2) * u, u, color);
      rect(ctx, dims, x - art * u, y + u, 3 * u, 3 * u, color);
      rect(ctx, dims, x - (art - 4) * u, y + 2 * u, (2 * art - 3) * u, u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_MATERIALUI_MENU_TRANSITION_ANIMATION)
   {
      switch (value)
      {
         case MATERIALUI_TRANSITION_ANIM_AUTO:
            menu_diagram_arrow(ctx, dims, x - 3 * u, y, u, idle, rect);
            menu_diagram_arrow(ctx, dims, x + 3 * u, y, u, color, rect);
            break;
         case MATERIALUI_TRANSITION_ANIM_FADE:
            for (i = 0; i < 3; i++)
               rect(ctx, dims, x + (4 * (int)i - 5) * u, y - 2 * u,
                     (i + 1) * u, 5 * u, i ? color : idle);
            break;
         case MATERIALUI_TRANSITION_ANIM_SLIDE:
            menu_diagram_frame(ctx, dims, x - 6 * u, y - 3 * u,
                  6 * u, 7 * u, u, color, rect);
            menu_diagram_arrow(ctx, dims, x + 4 * u, y, u, color, rect);
            break;
         case MATERIALUI_TRANSITION_ANIM_NONE:
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            break;
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT
         || id == MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_LANDSCAPE)
   {
      bool portrait = id == MENU_ENUM_LABEL_MATERIALUI_MENU_THUMBNAIL_VIEW_PORTRAIT;
      int left = x - 6 * u;
      if (portrait && value == MATERIALUI_THUMBNAIL_VIEW_PORTRAIT_DUAL_ICON)
      {
         rect(ctx, dims, left, y - 3 * u, 6 * u, 5 * u, color);
         rect(ctx, dims, x + u, y - 3 * u, 6 * u, 5 * u, color);
         rect(ctx, dims, x - 4 * u, y + 3 * u, 9 * u, u, color);
      }
      else if (!portrait && value == MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_DESKTOP)
      {
         for (i = 0; i < 2; i++)
            rect(ctx, dims, left, y + (4 * (int)i - 3) * u, 5 * u, 3 * u, color);
         for (i = 0; i < 4; i++)
            rect(ctx, dims, x + u, y + (2 * (int)i - 3) * u, 6 * u, u, color);
      }
      else if (value == 0)
      {
         for (i = 0; i < 3; i++)
            rect(ctx, dims, left, y + (2 * (int)i - 2) * u, 13 * u, u, color);
      }
      else if (value <= MATERIALUI_THUMBNAIL_VIEW_LANDSCAPE_LIST_LARGE)
      {
         /* Both orientations start with the same small and medium lists. */
         int size = (2 * (int)value + 1) * u;
         rect(ctx, dims, left, y - (int)value * u, size, size, color);
         rect(ctx, dims, left + size + 2 * u, y - u, 11 * u - size, u, color);
         rect(ctx, dims, left + size + 2 * u, y + u, 9 * u - size, u, color);
      }
      return;
   }
#endif
#ifdef HAVE_XMB
   if (id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_HORIZONTAL_HIGHLIGHT
         || id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_OPENING_MAIN_MENU
         || id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_MOVE_UP_DOWN)
   {
      /* Samples on a 13 x 7 grid. The three selectors order their
       * curves differently. Join steep steps in the same column. */
      static const uint8_t quad[]   = {0,1,2,3,3,4,5,5,5,6,6,6,6};
      static const uint8_t circ[]   = {0,2,3,4,4,5,5,5,6,6,6,6,6};
      static const uint8_t expo[]   = {0,3,4,5,5,6,6,6,6,6,6,6,6};
      static const uint8_t sine[]   = {0,0,0,0,1,1,2,2,3,4,4,5,6};
      static const uint8_t bounce[] = {0,0,1,3,5,6,5,4,5,6,5,6,6};
      const uint8_t *curve = quad;
      if (value && id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_MOVE_UP_DOWN)
      {
         if (value == 2)
         {
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            return;
         }
         curve = expo;
      }
      else if (value && id == MENU_ENUM_LABEL_MENU_XMB_ANIMATION_HORIZONTAL_HIGHLIGHT)
         curve = value == 1 ? sine : bounce;
      else if (value)
         curve = value == 1 ? circ : value == 2 ? expo : bounce;
      for (i = 0; i < 13; i++)
      {
         int prev = i ? curve[i - 1] : 0;
         int rise = curve[i] - prev;
         rect(ctx, dims, x + ((int)i - 6) * u, y + (3 - curve[i]) * u,
               u, rise > 1 ? rise * u : u, color);
      }
      return;
   }
#endif
   if (id == MENU_ENUM_LABEL_THUMBNAILS
         || id == MENU_ENUM_LABEL_LEFT_THUMBNAILS
         || id == MENU_ENUM_LABEL_ICON_THUMBNAILS)
   {
      /* Global thumbnail choices omit the per-playlist Default entry. */
      switch (value + PLAYLIST_THUMBNAIL_MODE_OFF)
      {
         case PLAYLIST_THUMBNAIL_MODE_OFF:
            rect(ctx, dims, x - 3 * u, y, 7 * u, u, idle);
            break;
         case PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS:
            menu_diagram_frame(ctx, dims, x - 6 * u, y - 3 * u,
                  13 * u, 7 * u, u, color, rect);
            rect(ctx, dims, x - 4 * u, y - u, u, u, color);
            rect(ctx, dims, x - u, y + u, 5 * u, u, color);
            rect(ctx, dims, x, y, 3 * u, u, color);
            rect(ctx, dims, x + u, y - u, u, u, color);
            break;
         case PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS:
            menu_diagram_frame(ctx, dims, x - 6 * u, y - 3 * u,
                  13 * u, 7 * u, u, color, rect);
            rect(ctx, dims, x - 3 * u, y - u, 7 * u, u, color);
            rect(ctx, dims, x - u, y + u, 3 * u, u, color);
            break;
         case PLAYLIST_THUMBNAIL_MODE_BOXARTS:
            menu_diagram_frame(ctx, dims, x - 2 * u, y - 3 * u,
                  5 * u, 7 * u, u, color, rect);
            rect(ctx, dims, x - u, y - u, 3 * u, u, color);
            break;
         case PLAYLIST_THUMBNAIL_MODE_LOGOS:
            /* Pixel star */
            rect(ctx, dims, x - 4 * u, y - u, 9 * u, u, color);
            rect(ctx, dims, x, y - 3 * u, u, 2 * u, color);
            rect(ctx, dims, x - 2 * u, y, 5 * u, 2 * u, color);
            rect(ctx, dims, x - 2 * u, y + 2 * u, u, u, color);
            rect(ctx, dims, x + 2 * u, y + 2 * u, u, u, color);
            break;
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_MENU_TICKER_TYPE)
   {
      /* Text always travels left. Bounce also travels back to the right. */
      rect(ctx, dims, x - 9 * u, y, 19 * u, u, color);
      for (i = 1; i <= 3; i++)
      {
         int d = (int)i * u;
         rect(ctx, dims, x - 9 * u + d, y - d, u, u, color);
         rect(ctx, dims, x - 9 * u + d, y + d, u, u, color);
         if (value == TICKER_TYPE_BOUNCE)
         {
            rect(ctx, dims, x + 9 * u - d, y - d, u, u, color);
            rect(ctx, dims, x + 9 * u - d, y + d, u, u, color);
         }
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_MENU_SCROLL_DELAY)
   {
      /* A single press, the adjustable pause and a fixed repeat cadence. */
      unsigned delay = MIN(value, 999u);
      int left = x - 15 * u;
      int repeat = left + 4 * u + (int)((delay * 18 * unit + 500) / 1000);
      rect(ctx, dims, left, y - 3 * u, 2 * u, 7 * u, color);
      rect(ctx, dims, left + 2 * u, y, repeat - left - 2 * u, u, idle);
      for (i = 0; i < 3; i++)
         rect(ctx, dims, repeat + (int)i * 3 * u, y - 2 * u, u, 5 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_POLL_TYPE_BEHAVIOR)
   {
      /* A pulse between frame boundaries shows the polling order.
       * Positions are schematic, not measured input latency. */
      int left = x - 15 * u;
      int pulse;
      if (value > POLL_TYPE_LATE)
         return;
      pulse = x + ((int)value - POLL_TYPE_NORMAL) * 9 * u;
      rect(ctx, dims, left, y - 3 * u, u, 7 * u, idle);
      rect(ctx, dims, x + 14 * u, y - 3 * u, u, 7 * u, idle);
      rect(ctx, dims, left + u, y + 2 * u, pulse - 2 * u - left - u, u, color);
      rect(ctx, dims, pulse - 2 * u, y - 3 * u, u, 6 * u, color);
      rect(ctx, dims, pulse - u, y - 3 * u, 2 * u, u, color);
      rect(ctx, dims, pulse + u, y - 3 * u, u, 6 * u, color);
      rect(ctx, dims, pulse + 2 * u, y + 2 * u, x + 12 * u - pulse, u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY
         || id == MENU_ENUM_LABEL_INPUT_HOTKEY_TAP_DELAY)
   {
      /* A linear millisecond ruler has a tick every 100 ms. Give
       * the first ten frames half the frame ruler for fine control. */
      bool frames = id == MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY;
      int left = x - 15 * u;
      int span = 28 * u;
      float fraction;
      int mark;
      if (value > s->aux.range.max)
         return;
      fraction = frames ? (value <= 10 ? value / 20.0f
            : 0.5f + 0.5f * (value - 10) / (s->aux.range.max - 10.0f)) : value / s->aux.range.max;
      mark = (int)(span * fraction + 0.5f);
      if (entry)
         menu_input_meter_track(entry, left - view_x, y - view_y,
               span + 2 * u, 7 * u, mark, 2 * u);
      rect(ctx, dims, left, y, span + 2 * u, u, idle);
      for (i = 0; i <= 10; i++)
      {
         int tick = ((int)i * span + (frames ? 10 : 5)) / (frames ? 20 : 10);
         int h = i % 5 ? u : 3 * u;
         rect(ctx, dims, left + tick, y - h, u, h, idle);
      }
      if (mark)
         rect(ctx, dims, left, y, mark, 2 * u, color);
      rect(ctx, dims, left + mark, y - 3 * u, 2 * u, 7 * u, color);
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_TOUCH_SCALE)
   {
      /* Equal hit cells for both axes of the scale. Underline the
       * selected square even on single-colour bitmap menus. */
      int left = x - 14 * u;
      if (value < 1 || value > 4)
         return;
      if (entry)
         menu_input_meter_track(entry, left - view_x, y - view_y,
               28 * u, 6 * u, (value - 1) * 7 * u, 7 * u);
      for (i = 1; i <= 4; i++, left += 7 * u)
      {
         int size = (int)(i + 1) * u;
         rect(ctx, dims, left + (7 * u - size) / 2, y + 2 * u - size,
               size, size, i == value ? color : idle);
         if (i == value)
            rect(ctx, dims, left + u, y + 3 * u, 5 * u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_BIND_HOLD
         || id == MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT)
   {
      /* Five one-second blocks for a hold, six five-second blocks
       * for the timeout. A partial block shows the remaining seconds. */
      bool hold = id == MENU_ENUM_LABEL_INPUT_BIND_HOLD;
      unsigned seconds = value;
      unsigned count = hold ? 5 : 6;
      unsigned step = 30 * unit / count;
      unsigned span = hold ? 1 : 5;
      if (entry)
         menu_slider_track(entry, x - 15 * u - view_x, y - view_y,
               30 * u, 6 * u, (float)seconds / (count * span));
      for (i = 0; i < count; i++)
      {
         int left = x - 15 * u + (int)(i * step);
         unsigned fill = seconds > i * span ? MIN(seconds - i * span, span) : 0;
         if (fill < span)
            rect(ctx, dims, left, y + 2 * u, step - unit, unit, idle);
         if (fill)
            rect(ctx, dims, left, y - 3 * u, (fill * (step - unit) + span / 2) / span,
                  6 * unit, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN)
   {
      /* Ten centered bars. A half-height bar represents the 5% step
       * between whole bars. Keep empty positions visible in one color. */
      unsigned gain = value;
      if (entry)
         menu_slider_track(entry, x - 15 * u - view_x, y - view_y,
               30 * u, 6 * u, gain / 100.0f);
      for (i = 0; i < 10; i++)
      {
         int radius = gain >= (i + 1) * 10 ? 3 : gain > i * 10 ? 1 : 0;
         rect(ctx, dims, x + ((int)i * 3 - 15) * u, y - radius * u,
               2 * u, (2 * radius + 1) * u, radius ? color : idle);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_TURBO_BIND
         || id == MENU_ENUM_LABEL_INPUT_TURBO_BUTTON)
   {
      /* RetroPad IDs run B, Y, Select, Start, directions, A, X.
       * Enlarge the active position for single-colour bitmap menus. */
      static const int8_t pos[][2] = {
         {10, 2}, {7, 0}, {-3, 0}, {3, 0}, {-10, -2},
         {-10, 2}, {-13, 0}, {-7, 0}, {13, 0}, {10, -2}
      };
      int button = id == MENU_ENUM_LABEL_INPUT_TURBO_BIND ? (int)scalar : (int)value;
      if (button < 0)
         return;
      if (button < 10)
      {
         for (i = 0; i < ARRAY_SIZE(pos); i++)
         {
            bool active = (int)i == button;
            int w = i == RETRO_DEVICE_ID_JOYPAD_SELECT
                  || i == RETRO_DEVICE_ID_JOYPAD_START ? u : 0;
            int r = active ? u : w ? 0 : u / 2;
            rect(ctx, dims, x + pos[i][0] * u - r - w,
                  y + pos[i][1] * u - r, 2 * (r + w) + u,
                  2 * r + u, active ? color : idle);
         }
      }
      else if (button <= RETRO_DEVICE_ID_JOYPAD_R2)
      {
         for (i = 0; i < 4; i++)
         {
            bool active = button == (int)i + RETRO_DEVICE_ID_JOYPAD_L;
            rect(ctx, dims, x + (i & 1 ? 4 : -14) * u,
                  y + (i < 2 ? 1 : -3) * u, 10 * u,
                  (active ? 3 : 1) * u, active ? color : idle);
         }
      }
      else if (button < RARCH_ANALOG_BIND_LIST_END)
      {
         bool right = button == RETRO_DEVICE_ID_JOYPAD_R3
                   || button >= RARCH_ANALOG_RIGHT_X_PLUS;
         int dx = 0, dy = 0;
         if (button >= RARCH_ANALOG_LEFT_X_PLUS)
         {
            static const int8_t axis[][2] = {{1,0}, {-1,0}, {0,1}, {0,-1}};
            unsigned dir = (button - RARCH_ANALOG_LEFT_X_PLUS) & 3;
            dx = axis[dir][0];
            dy = axis[dir][1];
         }
         for (i = 0; i < 2; i++)
         {
            int cx = x + (i ? 7 : -7) * u;
            bool active = right == (i != 0);
            menu_diagram_frame(ctx, dims, cx - 3 * u, y - 3 * u,
                  7 * u, 7 * u, u, active ? color : idle, rect);
            if (active)
               rect(ctx, dims, cx + (dx - 1) * u, y + (dy - 1) * u,
                     3 * u, 3 * u, color);
         }
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_TURBO_MODE)
   {
      /* Classic combines the turbo bind with a target button. Pair
       * the button count with a latched switch or a held press. */
      bool classic = value == INPUT_TURBO_MODE_CLASSIC
                  || value == INPUT_TURBO_MODE_CLASSIC_TOGGLE;
      bool toggle = value == INPUT_TURBO_MODE_CLASSIC_TOGGLE
                 || value == INPUT_TURBO_MODE_SINGLEBUTTON;
      int key = x - (classic ? 14 : 10) * u;
      if (value >= INPUT_TURBO_MODE_LAST)
         return;
      menu_diagram_frame(ctx, dims, key, y - 2 * u, 6 * u, 6 * u, u, color, rect);
      if (classic)
         menu_diagram_frame(ctx, dims, key + 8 * u, y - 2 * u,
               6 * u, 6 * u, u, color, rect);
      if (toggle)
      {
         menu_diagram_frame(ctx, dims, x + 3 * u, y - 3 * u,
               12 * u, 7 * u, u, color, rect);
         rect(ctx, dims, x + 9 * u, y - u, 4 * u, 3 * u, color);
      }
      else
      {
         rect(ctx, dims, x + 8 * u, y - 3 * u, u, 5 * u, color);
         for (i = 1; i <= 2; i++)
         {
            int dx = (int)i * u;
            rect(ctx, dims, x + 8 * u - dx, y + u - dx, u, u, color);
            rect(ctx, dims, x + 8 * u + dx, y + u - dx, u, u, color);
         }
         rect(ctx, dims, x + 4 * u, y + 3 * u, 9 * u, u, color);
      }
      return;
   }
   if (id == MENU_ENUM_LABEL_INPUT_TURBO_PERIOD
         || id == MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE)
   {
      /* Give short cycles half the travel. Zero duty follows half
       * the current period and remains a separate stop. */
      if (entry && value >= s->aux.range.min && value <= s->aux.range.max)
      {
         float fraction = value <= 10 ? (value - s->aux.range.min) / (10.0f - s->aux.range.min)
               : 1.0f + (value - 10.0f) / (s->aux.range.max - 10.0f);
         menu_frame_track(entry, ctx, dims, x, y, view_x, view_y, u, color, idle, rect,
               fraction * 0.5f);
      }
      menu_turbo_draw(id == MENU_ENUM_LABEL_INPUT_TURBO_PERIOD
            ? value : settings->uints.input_turbo_period,
            id == MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE
            ? value : settings->uints.input_turbo_duty_cycle,
            ctx, dims, x, y, unit, color, rect);
      return;
   }
   /* Each mask uses clockwise bits starting at Up. Priority modes show
    * one direction held before the other arrives. A simultaneous press
    * would instead give neutral for both (see input_socd_axis). */
   if (id == MENU_ENUM_LABEL_INPUT_ROTATION)
   {
      unsigned turns = value;
      if (turns == INPUT_ROTATION_AUTO)
         turns = settings->uints.video_rotation;
      held   = 1u << 3;
      result = 1u << ((3 + turns) & 3);
   }
   else
   {
      bool vertical = id == MENU_ENUM_LABEL_INPUT_SOCD_VERTICAL;
      unsigned mode = value;
      unsigned earlier = vertical ? 1u << 2 : 1u << 3;
      unsigned later   = vertical ? 1u : 1u << 1;
      held = earlier | later;
      switch (mode)
      {
         case INPUT_SOCD_NEUTRAL:
            result = 0;
            break;
         case INPUT_SOCD_FIRST:
         case INPUT_SOCD_LAST:
            first = earlier;
            result = mode == INPUT_SOCD_FIRST ? earlier : later;
            break;
         case INPUT_SOCD_UP:
            result = 1u;
            break;
         default:
            result = held;
            break;
      }
   }

   for (pad = first ? 0 : 1; pad < 3; pad++)
   {
      unsigned mask = pad == 0 ? first : pad == 1 ? held : result;
      int cx = first ? x + ((int)pad - 1) * 11 * u
                     : x + (pad == 1 ? -8 : 8) * u;
      for (i = 0; i < 4; i++)
      {
         bool active = (mask & (1u << i)) != 0;
         /* Use shorter idle arms on single-color bitmap displays. */
         int size = !active && idle == color ? 1 : 2;
         int dx = i == 1 ? 4 - size : i == 3 ? -3 : -1;
         int dy = i == 2 ? 4 - size : i == 0 ? -3 : -1;
         rect(ctx, dims, cx + dx * u, y + dy * u,
               (i & 1 ? size : 3) * u, (i & 1 ? 3 : size) * u,
               active ? color : idle);
      }
      if (first && pad < 2)
      {
         rect(ctx, dims, cx + 5 * u, y - u, u, u, color);
         rect(ctx, dims, cx + 6 * u, y, u, u, color);
         rect(ctx, dims, cx + 5 * u, y + u, u, u, color);
      }
   }
   if (first)
      return;
   menu_diagram_arrow(ctx, dims, x, y, u, color, rect);
}

void menu_fixed_diagram_draw(const struct menu_row_view *entry, void *ctx, unsigned dims, int x, int y,
      int view_x, int view_y,
      unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect)
{
   const rarch_setting_t *s = menu_setting_find_enum(entry->enum_idx);
   unsigned value = 0;
   float scalar = 0;
   if (!s || s->type != entry->setting_type)
      return;
   if (s->type == ST_STRING_OPTIONS)
      value = menu_resampler_shape_for(s->value.target.string);
   else if (s->type == ST_BOOL && s->value.target.boolean)
      value = *s->value.target.boolean;
   else if (s->type == ST_UINT && s->value.target.unsigned_integer)
      value = setting_uint_get(s);
   else if (s->type == ST_INT && s->value.target.integer)
      scalar = (float)setting_int_get(s);
   else if (s->type == ST_FLOAT && s->value.target.fraction)
      scalar = *s->value.target.fraction;
   else
      return;
   menu_diagram_draw(entry, s, value, scalar, ctx, dims, x, y, view_x, view_y,
         unit, color, idle, rect);
}

/* Borrow a width sample so the meter stays put when the value
 * gains digits or shows the effective latency requested by a core. */
const char *menu_setting_meter_sample(enum msg_hash_enums id)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_TURBO_DUTY_CYCLE_HALF);
      case MENU_ENUM_LABEL_INPUT_TURBO_PERIOD:
         return "100";
      case MENU_ENUM_LABEL_VIDEO_WINDOW_FIT_MARGIN:
         return "512";
#ifdef HAVE_XMB
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN:
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET:
         return "-12";
#endif
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC:
         return "1000";
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC:
         return "500";
#endif
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD:
         return "1024";
      case MENU_ENUM_LABEL_AUDIO_OUTPUT_RATE:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_INPUT_RATE:
#endif
         return "192000";
      case MENU_ENUM_LABEL_AUDIO_LATENCY:
#ifdef HAVE_MICROPHONE
      case MENU_ENUM_LABEL_MICROPHONE_LATENCY:
#endif
      {
         unsigned minimum = menu_setting_latency_request(id, 0);
         if (!minimum)
            return "512";
         /* The longest pair is the last value below the minimum. */
         if (minimum <= 10)
            return minimum == 10 ? "9 -> 10" : "7 -> 8";
         if (minimum <= 100)
            return minimum == 100 ? "99 -> 100" : "15 -> 16";
         return "511 -> 512";
      }
      case MENU_ENUM_LABEL_AUDIO_LATENCY_FLOOR:
         return "16";
      case MENU_ENUM_LABEL_MIDI_VOLUME:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
         return "100%";
      default:
         return NULL;
   }
}

bool menu_setting_has_diagram_row(const struct menu_row_view *entry, rarch_setting_t **row)
{
   unsigned index;
   /* Reserve label space only when the current value maps to a mark. */
   return menu_setting_has_fixed_diagram(entry) || menu_setting_is_range(entry)
         || menu_setting_choice_count_row(entry, &index, row)
         || menu_setting_is_stream_gain(entry) || menu_shader_slider(entry);
}

bool menu_setting_has_diagram(const struct menu_row_view *entry)
{
   return menu_setting_has_diagram_row(entry, NULL);
}

bool menu_setting_has_scale(const struct menu_row_view *entry)
{
   /* Only inline layout needs the exact count before drawing. */
   return menu_setting_is_choice(entry) || menu_setting_has_diagram(entry)
         || (entry->enum_idx >= MENU_ENUM_LABEL_VALUE_PICKER_NOTIFICATION
            && entry->enum_idx <= MENU_ENUM_LABEL_VALUE_PICKER_BLUE);
}

/* Zero projects above the track and the handle below it. At zero
 * they coincide, even on a bitmap track with an odd travel span. */
void menu_sensitivity_draw(const menu_input_travel_t *travel, void *ctx,
      unsigned dims, int x, int y, unsigned width, unsigned thumb, int unit,
      uint32_t color, menu_grid_rect_t rect)
{
   unsigned center = (width - thumb) / 2;
   rect(ctx, dims, x + (int)center, y - 3 * unit, thumb, 2 * unit, color);
   rect(ctx, dims, x + (int)travel->start, y - unit,
         travel->end - travel->start, 3 * unit, color);
   rect(ctx, dims, x + (int)travel->marker, y + 2 * unit, thumb, 2 * unit, color);
}

/* The vertical edge stays on the slider thumb, including at both ends. */
void menu_axis_threshold_draw(void *ctx, unsigned dims, int x, int y,
      unsigned width, unsigned marker, unsigned thumb, int unit,
      uint32_t color, menu_grid_rect_t rect)
{
   unsigned right = marker + thumb;
   if (marker)
      rect(ctx, dims, x, y + 2 * unit, marker, unit, color);
   rect(ctx, dims, x + (int)marker, y - 3 * unit, thumb, 7 * unit, color);
   if (right < width)
      rect(ctx, dims, x + (int)right, y - 2 * unit, width - right, unit, color);
}

/* The active interval is half-open. Deadzones use physical travel,
 * while signed sensitivity extends in either direction from zero. */
static bool menu_input_travel_for(enum msg_hash_enums id, const struct menu_row_view *entry,
      float value, float fraction, unsigned width,
      unsigned marker_width, menu_input_travel_t *travel)
{
   float start, end = 1.0f;
   const settings_t *settings;
   unsigned port = menu_analog_port(id);
   if (width <= marker_width)
      return false;
   if (menu_setting_is_player_threshold(id))
   {
      if (entry)
         value = config_get_ptr()->floats.input_player_axis_threshold[
               id - MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD];
      entry = NULL;
   }
   id = menu_analog_label(id);
   switch (id)
   {
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN:
      case MENU_ENUM_LABEL_MENU_XMB_TITLE_MARGIN_HORIZONTAL_OFFSET:
      case MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY:
         {
            unsigned half = (width - marker_width) / 2;
            unsigned length;
            float distance;
            if (entry)
               fraction = menu_setting_meter_fraction(entry);
            if (!(fraction >= 0.0f && fraction <= 1.0f))
               return false;
            /* Reserve the zero tick before splitting the track so that
             * neither direction loses its first step under the marker. */
            distance = fabsf(fraction - 0.5f);
            length = (unsigned)(distance * 2 * half + 0.5f);
            if (!length && distance >= 0.005f && half)
               length = 1;
            travel->marker = fraction == 1.0f ? width - marker_width
                  : (fraction < 0.5f ? half - length : half + length);
            travel->start  = MIN(half, travel->marker);
            travel->end    = MAX(half, travel->marker) + marker_width;
            return true;
         }
      case MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE:
      case MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE:
         settings = config_get_ptr();
         start = !entry && id == MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE
               ? value : settings->floats.input_player_analog_deadzone[port];
         end = 1.0f - (!entry && id == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE
               ? value : settings->floats.input_player_analog_outer_deadzone[port]);
         break;
      case MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE:
         start = entry ? config_get_ptr()->floats.input_player_analog_trigger_deadzone[port] : value;
         break;
      case MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD:
         start = entry ? config_get_ptr()->floats.input_axis_threshold : value;
         break;
      default:
         return false;
   }
   if (!(start >= 0 && start <= 1 && end >= 0 && end <= 1))
      return false;
   travel->start = (unsigned)(start * width + 0.5f);
   travel->end   = (unsigned)(end * width + 0.5f);
   travel->marker = (unsigned)((width - marker_width) *
         (id == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE
          ? end : start) + 0.5f);
   return true;
}

bool menu_setting_input_travel(const struct menu_row_view *entry, unsigned width,
      unsigned marker_width, menu_input_travel_t *travel)
{
   return (entry->setting_type == ST_FLOAT || entry->setting_type == ST_INT)
         && menu_input_travel_for(entry->enum_idx, entry, 0, 0, width, marker_width, travel);
}

/* Reserve the last quarter of the track for gain above unity. */
static float menu_gain_fraction(float value, float low, float high)
{
   return value <= 0 ? 0.75f * ((value - low) / -low)
                     : 0.75f + 0.25f * (value / high);
}

/* Generic dropdowns borrow the parent setting's numeric label. Keep
 * the action identity intact, including for checked and filtered rows. */
static enum msg_hash_enums menu_dropdown_id(unsigned type, const char *label, size_t count)
{
   enum msg_hash_enums id;
   unsigned setting_type, value;
   const char *digit;
   switch (type)
   {
      case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM_SPECIAL:
         setting_type = ST_UINT;
         break;
      case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM_SPECIAL:
         setting_type = ST_FLOAT;
         break;
      case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM_SPECIAL:
         setting_type = ST_INT;
         break;
      case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_STRING_OPTIONS_ITEM_SPECIAL:
         setting_type = ST_STRING_OPTIONS;
         break;
      default:
         return MSG_UNKNOWN;
   }
   if (!label || *label < '0' || *label > '9')
      return MSG_UNKNOWN;
   /* Generated labels are short decimal IDs. Leave long prefixes to
    * strtoul so overflow keeps the platform's unsigned-long semantics. */
   digit = label;
   value = 0;
   do
   {
      value = value * 10 + (unsigned)(*digit++ - '0');
   } while (*digit >= '0' && *digit <= '9' && digit - label < 9);
   if (*digit >= '0' && *digit <= '9')
      id = (enum msg_hash_enums)strtoul(label, NULL, 10);
   else
      id = (enum msg_hash_enums)value;
   if (id == MENU_ENUM_LABEL_MATERIALUI_MENU_COLOR_THEME
         || id == MENU_ENUM_LABEL_OZONE_MENU_COLOR_THEME
         || id == MENU_ENUM_LABEL_OZONE_HEADER_ICON
         || id == MENU_ENUM_LABEL_RGUI_MENU_COLOR_THEME
         || id == MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME
         || id == MENU_ENUM_LABEL_MENU_PIX16_PALETTE
         || id == MENU_ENUM_LABEL_MENU_PIX16_BACKGROUND
         || id == MENU_ENUM_LABEL_MENU_PIX16_TRANSITION
         || id == MENU_ENUM_LABEL_MENU_PIX16_BUTTON_STYLE
         || menu_setting_has_fixed_diagram_for(id, setting_type)
         || menu_setting_is_range_for(id, setting_type)
         || (count >= 2 && count <= MENU_CHOICE_MAX && menu_setting_is_choice_for(id, setting_type)))
      return id;
   return MSG_UNKNOWN;
}

/* A preview never changes a setting or registers a pointer target.
 * Integer lists can omit unavailable choices, so use their stored value.
 * Float rows follow the setting's step, independent of translated text. */
void menu_dropdown_draw_row(const struct menu_row_view *entry, void *ctx, unsigned dims,
      int x, int y, unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect,
      rarch_setting_t **row)
{
   enum msg_hash_enums id = entry->dropdown_id;
   const rarch_setting_t *s = menu_setting_read_row(id, row);
   int u = (int)unit;
   unsigned value = entry->dropdown_value;
   float scalar = 0;
   id = menu_analog_label(id);
   if (!s || !u)
      return;
   if (s->type == ST_FLOAT)
      scalar = ((s->flags & SD_FLAG_ENFORCE_MINRANGE) ? s->aux.range.min : 0.0f)
            + entry->idx * s->data.number.step;
   else if (s->type == ST_INT)
      scalar = (float)(int)value;
   if (s->type == ST_FLOAT && (s->flags & SD_FLAG_ENFORCE_MAXRANGE))
      scalar = MIN(scalar, s->aux.range.max);
   if (menu_setting_has_fixed_diagram_for(id, s->type))
      menu_diagram_draw(NULL, s, value, scalar, ctx, dims, x, y,
            0, 0, unit, color, idle, rect);
   else if (menu_setting_is_choice_for(id, s->type))
   {
      unsigned i, count = entry->dropdown_count, index = entry->idx;
      int pitch = count <= 6 ? 5 : count == 7 ? 4 : 3;
      if (index >= count || count > MENU_CHOICE_MAX)
         return;
      x -= ((int)count * pitch - 1) * u / 2;
      for (i = 0; i < count; i++, x += pitch * u)
      {
         /* Bitmap drivers use the same ink for both states. */
         int radius = i == index ? 3 : color == idle ? 0 : 1;
         rect(ctx, dims, x, y - radius * u, (pitch - 1) * u,
               (2 * radius + 1) * u, i == index ? color : idle);
      }
   }
   else if (id == MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE
         || id == MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE)
   {
      const settings_t *settings = config_get_ptr();
      float curve = id == MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE
            ? scalar : settings->floats.input_player_analog_response_curve[menu_analog_port(entry->dropdown_id)];
      float anti = id == MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE
            ? scalar : settings->floats.input_player_analog_anti_deadzone[menu_analog_port(entry->dropdown_id)];
      unsigned i, previous = 0;
      int left = x - 15 * u;
      if (!(curve >= 0.5f && curve <= 3.0f))
         curve = 1.0f;
      if (!(anti >= 0.0f && anti <= 0.9f))
         anti = 0.0f;
      for (i = 0; i < MENU_RESPONSE_SAMPLES; i++)
      {
         float v = menu_response_sample(i, curve, anti);
         unsigned level = (unsigned)(5 * u * v + 0.5f);
         rect(ctx, dims, left + 3 * (int)i * u, y + 2 * u - (int)level,
               3 * u, menu_response_stroke(level, previous, unit), color);
         previous = level;
      }
      if (s->aux.range.max > s->aux.range.min && scalar >= s->aux.range.min && scalar <= s->aux.range.max)
      {
         float fraction = (scalar - s->aux.range.min) / (s->aux.range.max - s->aux.range.min);
         rect(ctx, dims, left + (int)(27 * u * fraction + 0.5f),
               y + 4 * u, 3 * u, u, color);
      }
   }
   else if (s->aux.range.max > s->aux.range.min)
   {
      float v = s->type == ST_UINT ? (float)value : scalar;
      float f = (v - s->aux.range.min) / (s->aux.range.max - s->aux.range.min);
      menu_input_travel_t travel;
      unsigned mark;
      int left = x - 15 * u;
      int span = 28 * u;
      bool gain = id == MENU_ENUM_LABEL_AUDIO_VOLUME || id == MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME;
      if (gain)
      {
         /* Adjacent dB steps can round to the same pixel. Show the sign
          * and mark unity at three quarters of the slider travel. */
         rect(ctx, dims, left, v == 0 ? y - u : y, 5 * u, u, color);
         if (v == 0)
            rect(ctx, dims, left, y + u, 5 * u, u, color);
         else if (v > 0)
            rect(ctx, dims, left + 2 * u, y - 2 * u, u, 5 * u, color);
         left += 8 * u;
         span -= 8 * u;
         rect(ctx, dims, left + span * 3 / 4, y - 5 * u, 2 * u, u, color);
      }
      if (id != MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD)
         rect(ctx, dims, left, y, span + 2 * u, u, idle);
      if (!gain && menu_input_travel_for(entry->dropdown_id, NULL, v, f, 30 * u, 2 * u, &travel))
      {
         mark = travel.marker;
         if (id == MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD)
         {
            menu_axis_threshold_draw(ctx, dims, left, y, 30 * u, mark, 2 * u,
                  u, color, rect);
            return;
         }
         if (id == MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY)
         {
            menu_sensitivity_draw(&travel, ctx, dims, left, y, 30 * u, 2 * u,
                  u, color, rect);
            return;
         }
         if (menu_setting_is_deadzone(id))
            menu_deadzone_tick(id, &travel, ctx, dims, left, y, u, color, rect);
         if (menu_setting_has_zero_center(id))
            rect(ctx, dims, x, y - 2 * u, u, 5 * u, color);
         if (travel.end > travel.start)
            rect(ctx, dims, left + (int)travel.start, y - u,
                  travel.end - travel.start, 3 * u, color);
      }
      else
      {
         if (gain)
            f = menu_gain_fraction(v, s->aux.range.min, s->aux.range.max);
         else if (id == MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY)
            f = v / 100.0f;
         mark = (unsigned)(MAX(0.0f, MIN(f, 1.0f)) * span + 0.5f);
         if (mark)
            rect(ctx, dims, left, y - u, mark, 3 * u, color);
      }
      rect(ctx, dims, left + (int)mark, y - 3 * u, 2 * u, 7 * u, color);
   }
}

void menu_dropdown_draw(const struct menu_row_view *entry, void *ctx, unsigned dims,
      int x, int y, unsigned unit, uint32_t color, uint32_t idle, menu_grid_rect_t rect)
{
   menu_dropdown_draw_row(entry, ctx, dims, x, y, unit, color, idle, rect, NULL);
}

void menu_dropdown_swatches(gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, unsigned width, unsigned alpha, uint32_t bg, uint32_t panel,
      uint32_t accent, uint32_t text)
{
   struct grid_gpu_ctx ctx;
   unsigned w = width / 4;
   ctx.disp = disp;
   ctx.userdata = userdata;
   ctx.font = NULL;
   y -= (int)w / 2;
   alpha <<= 24;
   grid_gpu_rect(&ctx, dims, x, y, w, w, alpha | bg);
   grid_gpu_rect(&ctx, dims, x + w, y, w, w, alpha | panel);
   grid_gpu_rect(&ctx, dims, x + 2 * w, y, w, w, alpha | accent);
   grid_gpu_rect(&ctx, dims, x + 3 * w, y, w, w, alpha | text);
}

void menu_dropdown_gpu_row(gfx_display_t *disp, void *userdata, unsigned dims,
      const struct menu_row_view *entry, int x, int y, unsigned width, uint32_t color,
      rarch_setting_t **row)
{
   struct grid_gpu_ctx ctx;
   if (width < 32 || !(color & 255))
      return;
   ctx.disp = disp;
   ctx.userdata = userdata;
   ctx.font = NULL;
   menu_dropdown_draw_row(entry, &ctx, dims, x + (int)width / 2, y, width / 32,
         (color >> 8) | (color << 24),
         (color >> 8) | ((color & 255) / 3 << 24), grid_gpu_rect, row);
}

void menu_dropdown_gpu(gfx_display_t *disp, void *userdata, unsigned dims,
      const struct menu_row_view *entry, int x, int y, unsigned width, uint32_t color)
{
   menu_dropdown_gpu_row(disp, userdata, dims, entry, x, y, width, color, NULL);
}

/* A colour meter uses the same draft for its gradient and marker. */
/* Allocate three quarters of the track to fine adjustment, retaining
 * the complete 10,000 nit range at the bright end. */
static float menu_hdr_knee(enum msg_hash_enums id)
{
   return id == MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS ? 400.0f : 1500.0f;
}

/* A relative luminance scale, independent of the menu's own HDR level. */
void menu_hdr_ramp(gfx_display_t *disp, void *userdata, unsigned dims,
      int x, int y, int width, int height, float alpha)
{
   float rgba[16];
   int i;
   for (i = 0; i < 16; i += 4)
   {
      rgba[i] = rgba[i+1] = rgba[i+2] = (i & 4) ? 1.0f : 0.12f;
      rgba[i+3] = alpha;
   }
   gfx_display_draw_quad(disp, userdata, dims, x, y - height/2,
         VIDEO_SCALE_PACK(width,height), dims, rgba, NULL);
   /* Mark the transition to the extended range. */
   for (i = 0; i < 16; i += 4)
      rgba[i] = rgba[i+1] = rgba[i+2] = 0.15f;
   gfx_display_draw_quad(disp, userdata, dims, x + width*3/4, y - height/2,
         VIDEO_SCALE_PACK(MAX(1,height/6),height), dims, rgba, NULL);
}

float menu_setting_meter_preview(const struct menu_row_view *entry, uint32_t *preview)
{
   const rarch_setting_t *s;
   float value;
   if (preview)
      *preview = 0;
   if (menu_shader_slider(entry))
      return entry->shader_fraction;
#ifdef HAVE_AUDIOMIXER
   if (menu_setting_is_stream_gain(entry))
   {
      /* Stream actions have no setting descriptor or bounds. Saturate
       * only the preview at the master mixer scale endpoints. */
      value = audio_driver_mixer_get_stream_volume(
            entry->type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN);
      return menu_gain_fraction(MAX(-80.0f, MIN(value, 12.0f)), -80.0f, 12.0f);
   }
#endif
   if (entry->enum_idx >= MENU_ENUM_LABEL_VALUE_PICKER_NOTIFICATION
         && entry->enum_idx <= MENU_ENUM_LABEL_VALUE_PICKER_BLUE)
   {
      unsigned shift;
      uint32_t rgb;
      if (!preview && entry->enum_idx < MENU_ENUM_LABEL_VALUE_PICKER_RED)
         return 0.0f;
      rgb = menu_setting_color_preview(entry);
      if (preview)
         *preview = rgb;
      if (entry->enum_idx < MENU_ENUM_LABEL_VALUE_PICKER_RED)
         return 0.0f;
      shift = 8 * (MENU_ENUM_LABEL_VALUE_PICKER_BLUE - entry->enum_idx);
      return ((rgb >> shift) & 255) / 255.0f;
   }
   if (!menu_setting_is_range(entry))
      return -1.0f;
   s = menu_setting_find_enum(entry->enum_idx);
   if (!s || s->type != entry->setting_type || !(s->flags & SD_FLAG_HAS_RANGE)
         || !(s->aux.range.max > s->aux.range.min))
      return -1.0f;
   if (s->type == ST_UINT)
   {
      if (!s->value.target.unsigned_integer)
         return -1.0f;
      value = (float)setting_uint_get(s);
      /* The minimum opacity is 1%, not transparent. */
      if (entry->enum_idx == MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY)
         return value / 100.0f;
   }
   else if (s->type == ST_INT)
   {
      if (!s->value.target.integer)
         return -1.0f;
      value = (float)setting_int_get(s);
   }
#ifdef HAVE_REWIND
   else if (s->type == ST_SIZE)
   {
      if (!s->value.target.sizet)
         return -1.0f;
      value = (float)*s->value.target.sizet;
   }
#endif
   else
   {
      if (!s->value.target.fraction)
         return -1.0f;
      value = *s->value.target.fraction;
   }
   if (!(value >= s->aux.range.min && value <= s->aux.range.max))
      return -1.0f;
   if (menu_hdr_luminance(entry->enum_idx))
   {
      float knee = menu_hdr_knee(entry->enum_idx);
      return value <= knee ? 0.75f * (value - s->aux.range.min) / (knee - s->aux.range.min)
            : 0.75f + 0.25f * (value - knee) / (s->aux.range.max - knee);
   }
   if (menu_setting_is_gain(entry) && s->aux.range.min < 0 && s->aux.range.max > 0)
      return menu_gain_fraction(value, s->aux.range.min, s->aux.range.max);
   return (value - s->aux.range.min) / (s->aux.range.max - s->aux.range.min);
}

float menu_setting_meter_fraction(const struct menu_row_view *entry)
{
   return menu_setting_meter_preview(entry, NULL);
}

void menu_setting_meter_draw_row(gfx_display_t *disp, void *userdata,
      unsigned dims, const struct menu_row_view *entry, int x, int y,
      unsigned width, uint32_t color, enum menu_meter_style style,
      rarch_setting_t *row)
{
   float rgba[16];
   float fraction;
   float alpha = FONT_COLOR_GET_ALPHA(color) / 255.0f;
   uint32_t preview = 0;
   unsigned i, fill, h, index, thumb;
   int handle;
   unsigned choices;
   menu_input_travel_t travel;
   bool input_travel;
   if (width < menu_setting_meter_min_width(entry) || alpha <= 0)
      return;
   if (menu_setting_has_fixed_diagram(entry))
   {
      struct grid_gpu_ctx ctx;
      ctx.disp = disp;
      ctx.userdata = userdata;
      ctx.font = NULL;
      menu_fixed_diagram_draw(entry, &ctx, dims, x + (int)width / 2, y, 0, 0,
            MAX(1u, width / ((entry->enum_idx == MENU_ENUM_LABEL_INPUT_ROTATION
               || entry->enum_idx == MENU_ENUM_LABEL_VIDEO_ROTATION) ? 24 : 30)),
            (color >> 8) | (color << 24),
            (color >> 8) | ((uint32_t)(alpha * 85) << 24), grid_gpu_rect);
      return;
   }
   if (menu_setting_is_response(entry))
   {
      const float *samples = menu_setting_response_samples(entry->enum_idx);
      unsigned previous = 0;
      unsigned height = width / 4;
      unsigned gap = MAX(1u, width / 48);
      int bottom = y + (int)height / 2;
      int marker = menu_response_track(entry, x, y, width, height / 2 + gap,
            4 * gap);
      if (marker >= 0)
      {
         bottom -= 3 * gap;
         height -= 3 * gap;
      }
      for (i = 0; i < 16; i += 4)
      {
         rgba[i]     = FONT_COLOR_GET_RED(color)   / 255.0f;
         rgba[i + 1] = FONT_COLOR_GET_GREEN(color) / 255.0f;
         rgba[i + 2] = FONT_COLOR_GET_BLUE(color)  / 255.0f;
         rgba[i + 3] = alpha;
      }
      if (marker >= 0)
      {
         gfx_display_set_alpha(rgba, alpha * 0.3f);
         gfx_display_draw_quad(disp, userdata, dims, x, bottom + (int)(2 * gap),
               VIDEO_SCALE_PACK(width, gap), dims, rgba, NULL);
         gfx_display_set_alpha(rgba, alpha);
      }
      for (i = 0; i < MENU_RESPONSE_SAMPLES; i++)
      {
         unsigned left = width * i / MENU_RESPONSE_SAMPLES;
         unsigned right = width * (i + 1) / MENU_RESPONSE_SAMPLES;
         unsigned level = (unsigned)(samples[i] * (height - 2 * gap) + 0.5f);
         unsigned bar = menu_response_stroke(level, previous, 2 * gap);
         gfx_display_draw_quad(disp, userdata, dims, x + (int)left,
               bottom - (int)(level + 2 * gap),
               VIDEO_SCALE_PACK(right - left, bar), dims, rgba, NULL);
         previous = level;
      }
      if (marker >= 0)
         gfx_display_draw_quad(disp, userdata, dims, x + marker,
               bottom + (int)(2 * gap), VIDEO_SCALE_PACK(4 * gap, 2 * gap),
               dims, rgba, NULL);
      return;
   }
   choices = menu_setting_choice_count_row(entry, &index, &row);
   h = MAX(1u, width / 48);
   thumb = style == MENU_METER_THUMB ? 2 * h : h;
   input_travel = menu_setting_input_travel(entry, width, thumb, &travel);
   fraction = choices || input_travel ? 0.0f : menu_setting_meter_preview(entry, &preview);
   if (!(fraction >= 0.0f && fraction <= 1.0f))
      return;

   if (menu_hdr_luminance(entry->enum_idx))
   {
      int pos = (int)(fraction * (width - 2*h) + 0.5f);
      menu_input_meter_track(entry,x,y,width,MAX(6u,5*h),pos,2*h);
      menu_hdr_ramp(disp,userdata,dims,x+h,y,width-2*h,4*h,alpha);
      for (i = 0; i < 16; i += 4)
      {
         rgba[i] = rgba[i+1] = rgba[i+2] = fraction > 0.5f ? 0.0f : 1.0f;
         rgba[i+3] = alpha;
      }
      gfx_display_draw_quad(disp,userdata,dims,x+pos,y-(int)(3*h),
            VIDEO_SCALE_PACK(2*h,6*h),dims,rgba,NULL);
      return;
   }

   if (menu_picker_channel(entry))
   {
      bool centered = style == MENU_METER_PALETTE || style == MENU_METER_SEGMENTS;
      unsigned radius = centered ? 3 * h : h;
      int marker = x + (int)(fraction * (width - 2 * h) + 0.5f);
      menu_picker_track(entry, x, y, width, centered ? 6 * h : 3 * h,
            marker - x, 2 * h);
      /* The strip alternates left/right vertices. Interpolate the
       * endpoints in one quad, without a gradient texture. */
      for (i = 0; i < 16; i += 4)
      {
         uint32_t sample = menu_picker_sample(entry, preview, (i & 4) ? 255 : 0);
         rgba[i]     = ((sample >> 16) & 255) / 255.0f;
         rgba[i + 1] = ((sample >> 8) & 255) / 255.0f;
         rgba[i + 2] = (sample & 255) / 255.0f;
         rgba[i + 3] = alpha;
      }
      gfx_display_draw_quad(disp, userdata, dims, x, y - (int)radius,
            VIDEO_SCALE_PACK(width, 2 * radius), dims, rgba, NULL);
      for (i = 0; i < 16; i += 4)
         rgba[i] = rgba[i + 1] = rgba[i + 2] = 0;
      gfx_display_draw_quad(disp, userdata, dims, marker - (int)h, y - (int)(radius + h),
            VIDEO_SCALE_PACK(4 * h, 2 * (radius + h)), dims, rgba, NULL);
      for (i = 0; i < 16; i += 4)
         rgba[i] = rgba[i + 1] = rgba[i + 2] = 1;
      gfx_display_draw_quad(disp, userdata, dims, marker, y - (int)(radius + h),
            VIDEO_SCALE_PACK(2 * h, 2 * (radius + h)), dims, rgba, NULL);
      return;
   }
   if (!choices && !input_travel)
   {
      if (preview)
      {
         bool palette = entry->enum_idx == MENU_ENUM_LABEL_VALUE_PICKER_PALETTE;
         unsigned w = palette ? width / 5 : width;
         int j;
         for (j = palette ? -2 : 0; j <= (palette ? 2 : 0); j++)
         {
            uint32_t rgb = j ? menu_picker_neighbor(j) : preview;
            bool large = palette && (style == MENU_METER_PALETTE || style == MENU_METER_SEGMENTS);
            unsigned height = large ? (j ? w * 2 / 3 : w) : (j ? 2 * h : 3 * h);
            for (i = 0; i < 16; i += 4)
            {
               rgba[i]     = ((rgb >> 16) & 255) / 255.0f;
               rgba[i + 1] = ((rgb >> 8) & 255) / 255.0f;
               rgba[i + 2] = (rgb & 255) / 255.0f;
               rgba[i + 3] = alpha;
            }
            gfx_display_draw_quad(disp, userdata, dims,
                  x + (palette ? (j + 2) * (int)w : 0),
                  large ? y - (int)height / 2 : (j ? y : y - (int)h),
                  VIDEO_SCALE_PACK(palette ? w - h : w, height), dims, rgba, NULL);
         }
         return;
      }
   }
   fill = (unsigned)(fraction * width + 0.5f);
   for (i = 0; i < 16; i += 4)
   {
      rgba[i]     = FONT_COLOR_GET_RED(color)   / 255.0f;
      rgba[i + 1] = FONT_COLOR_GET_GREEN(color) / 255.0f;
      rgba[i + 2] = FONT_COLOR_GET_BLUE(color)  / 255.0f;
      rgba[i + 3] = alpha * 0.25f;
   }
   if (input_travel)
   {
      unsigned pos = travel.marker;
      bool zone = menu_setting_is_deadzone(entry->enum_idx);
      menu_input_meter_track(entry, x, y, width, MAX(6u, 5 * h), pos, thumb);
      if (menu_setting_is_player_threshold(entry->enum_idx))
      {
         struct grid_gpu_ctx ctx;
         ctx.disp = disp;
         ctx.userdata = userdata;
         ctx.font = NULL;
         menu_axis_threshold_draw(&ctx, dims, x, y, width, pos, thumb, h,
               (color >> 8) | (color << 24), grid_gpu_rect);
         return;
      }
      gfx_display_draw_quad(disp, userdata, dims, x, y,
            VIDEO_SCALE_PACK(width, h), dims, rgba, NULL);
      gfx_display_set_alpha(rgba, alpha);
      if (zone || menu_analog_label(entry->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY)
      {
         struct grid_gpu_ctx ctx;
         ctx.disp = disp;
         ctx.userdata = userdata;
         ctx.font = NULL;
         if (!zone)
         {
            menu_sensitivity_draw(&travel, &ctx, dims, x, y, width, thumb, h,
                  (color >> 8) | (color << 24), grid_gpu_rect);
            return;
         }
         menu_deadzone_tick(entry->enum_idx, &travel, &ctx, dims, x, y, h,
               (color >> 8) | (color << 24), grid_gpu_rect);
      }
      if (menu_setting_has_zero_center(entry->enum_idx))
         gfx_display_draw_quad(disp, userdata, dims, x + (int)((width - thumb) / 2),
               y - (int)h, VIDEO_SCALE_PACK(h, 2 * h), dims, rgba, NULL);
      if (travel.end > travel.start)
      {
         if (style == MENU_METER_SEGMENTS)
         {
            unsigned step = width / 12;
            for (i = travel.start; i < travel.end; i += step)
               gfx_display_draw_quad(disp, userdata, dims, x + (int)i, y,
                     VIDEO_SCALE_PACK(MIN(step - h, travel.end - i), 2 * h), dims, rgba, NULL);
         }
         else
            gfx_display_draw_quad(disp, userdata, dims, x + (int)travel.start,
                  zone ? y - (int)h : y,
                  VIDEO_SCALE_PACK(travel.end - travel.start, zone ? 3 * h : h), dims, rgba, NULL);
      }
      gfx_display_draw_quad(disp, userdata, dims, x + (int)pos,
            y - (zone ? 3 : 1) * (int)h,
            VIDEO_SCALE_PACK(thumb, (zone ? 7 : 3) * h), dims, rgba, NULL);
      return;
   }
   if (choices)
   {
      for (i = 0; i < choices; i++)
      {
         unsigned left = width * i / choices;
         unsigned step = width * (i + 1) / choices - left;
         unsigned w = style == MENU_METER_THUMB ? step - MIN(2 * h, step / 2) :
               style == MENU_METER_LINE && i == index ? step - h : MIN(step - h, 4 * h);
         unsigned height = (i == index ? 7 : 3) * h;
         gfx_display_set_alpha(rgba, i == index ? alpha : alpha * 0.5f);
         gfx_display_draw_quad(disp, userdata, dims,
               x + (int)(left + (step - w) / 2), y - (int)height / 2,
               VIDEO_SCALE_PACK(w, height), dims, rgba, NULL);
      }
      return;
   }
   handle = menu_slider_track(entry, x, y, width, MAX(6u, 5 * h), fraction);
   if (style == MENU_METER_SEGMENTS)
   {
      unsigned lit = menu_setting_meter_steps(entry, fraction, 12);
      unsigned step = width / 12;
      if (menu_setting_is_gain(entry))
      {
         gfx_display_set_alpha(rgba, alpha);
         gfx_display_draw_quad(disp, userdata, dims, x + (int)(9 * step - h),
               y - (int)(3 * h), VIDEO_SCALE_PACK(h, 2 * h), dims, rgba, NULL);
      }
      for (i = 0; i < 12; i++)
      {
         gfx_display_set_alpha(rgba, i < lit ? alpha : alpha * 0.25f);
         gfx_display_draw_quad(disp, userdata, dims, x + (int)(i * step), y,
               VIDEO_SCALE_PACK(step - h, 2 * h), dims, rgba, NULL);
      }
      if (handle >= 0)
      {
         gfx_display_set_alpha(rgba, alpha);
         gfx_display_draw_quad(disp, userdata, dims, x + handle, y + (int)(3 * h),
               VIDEO_SCALE_PACK(menu_slider_thumb_width(width), h), dims, rgba, NULL);
      }
      return;
   }
   gfx_display_draw_quad(disp, userdata, dims, x, y,
         VIDEO_SCALE_PACK(width, h), dims, rgba, NULL);
   gfx_display_set_alpha(rgba, alpha);
   if (fill)
      gfx_display_draw_quad(disp, userdata, dims, x, y - (int)h,
            VIDEO_SCALE_PACK(fill, 3 * h), dims, rgba, NULL);
   if (menu_setting_is_gain(entry))
      gfx_display_draw_quad(disp, userdata, dims, x + (int)(width * 3 / 4 - h),
            y - (int)(4 * h), VIDEO_SCALE_PACK(2 * h, 2 * h), dims, rgba, NULL);
   if (handle >= 0)
      gfx_display_draw_quad(disp, userdata, dims, x + handle, y - (int)(2 * h),
            VIDEO_SCALE_PACK(menu_slider_thumb_width(width), 6 * h), dims, rgba, NULL);
}

void menu_setting_meter_draw(gfx_display_t *disp, void *userdata,
      unsigned dims, const struct menu_row_view *entry, int x, int y,
      unsigned width, uint32_t color, enum menu_meter_style style)
{
   menu_setting_meter_draw_row(disp, userdata, dims, entry, x, y, width, color,
         style, NULL);
}

#include "menu_settings_search.inc"

bool menu_driver_search_filter_enabled(const char *label, unsigned type)
{
   bool filter_enabled = false;

   /* > Check for playlists */
   filter_enabled =    menu_settings_search_enabled(label)
                    || (type == MENU_SETTING_HORIZONTAL_MENU)
                    || (type == MENU_HISTORY_TAB)
                    || (type == MENU_FAVORITES_TAB)
                    || (type == MENU_IMAGES_TAB)
                    || (type == MENU_MUSIC_TAB)
                    || (type == MENU_VIDEO_TAB)
                    || (type == FILE_TYPE_PLAYLIST_COLLECTION);

   if (!filter_enabled && label && *label)
      filter_enabled =    string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_FAVORITES_LIST_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_IMAGES_LIST_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_MUSIC_LIST_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_LIST_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_FOLDER_STR)
                       /* > Load Core and Core Downloader */
                       || string_is_equal(label, MENU_ENUM_LABEL_CORE_LIST_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST_STR)
                       /* > File browser (Load Content) */
                       || string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
                       /* > Shader presets/passes */
                       || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_VIDEO_SHADER_PASS_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_SCREEN_SHADER_LIST_STR)
                       /* > Cheat files */
                       || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_STR)
                       || string_is_equal(label, MENU_ENUM_LABEL_CHEAT_FILE_LOAD_APPEND_STR)
                       /* > Cheats */
                       || string_is_equal(label, MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS_STR)
                       /* > Overlays */
                       || string_is_equal(label, MENU_ENUM_LABEL_INPUT_OVERLAY_STR)
                       /* > Manage Cores */
                       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_MANAGER_LIST_STR);

   return filter_enabled;
}

static void menu_input_key_bind_poll_bind_state(
      unsigned joy_idx,
      struct menu_bind_state *state,
      bool timed_out)
{
   unsigned b;
   bool state_inited                       = input_driver_has_device_state();
   unsigned port                           = state->port;
   struct menu_bind_state_frame *frame;

   /* last frame's stays as it is, to be compared with */
   state->now                              = !state->now;
   frame                                   = &state->state[state->now];
   frame->mouse_buttons                    = 0;
   memset(frame->keys, 0, sizeof(frame->keys));
   for (b = 0; b < MAX_USERS; b++)
      if (b == port || ((state->listen >> b) & 1))
         memset(&frame->ports[b], 0, sizeof(frame->ports[b]));

   if (state_inited)
   {
      /* Poll mouse (on the relevant port)
       *
       * Check if key was being pressed by
       * the mouse of the user being bound
       *
       * NOTE: We start iterating on 2 (RETRO_DEVICE_ID_MOUSE_LEFT),
       * because we want to skip the axes
       */
      for (b = 2; b < MENU_MAX_MBUTTONS; b++)
      {
         if (input_driver_bind_capture_state(
                  joy_idx,
                  state->user,
                  RETRO_DEVICE_MOUSE, 0, b))
            BIT32_SET(frame->mouse_buttons, b);
      }

      input_driver_bind_capture_keys(joy_idx, frame->keys);
   }

   state->skip                = timed_out;

   /* the controller itself: polled, then read as it has it */
   input_driver_capture_pad(port, true,
         &frame->ports[port].buttons, MENU_MAX_BUTTONS,
         frame->ports[port].axes,    MENU_MAX_AXES,
         frame->ports[port].hats,    MENU_MAX_HATS);
   /* and for a hotkey, the controllers sharing its core port */
   for (b = 0; b < MAX_USERS; b++)
      if (b != port && ((state->listen >> b) & 1))
         input_driver_capture_pad(b, false,
               &frame->ports[b].buttons, MENU_MAX_BUTTONS,
               frame->ports[b].axes,    MENU_MAX_AXES,
               frame->ports[b].hats,    MENU_MAX_HATS);
}

MENU_NOINLINE static int menu_dialog_iterate(
      menu_dialog_t *p_dialog,
      settings_t *settings,
      char *s, size_t len,
      retro_time_t current_time
)
{
   switch (p_dialog->current_type)
   {
      case MENU_DIALOG_WELCOME:
         {
            static rarch_timer_t timer;

            if (!timer.timer_begin)
            {
               timer.timeout_us  = 3 * 1000000;
               timer.current     = cpu_features_get_time_usec();
               timer.timeout_end = timer.current + timer.timeout_us;
               timer.timer_begin = true;
               timer.timer_end   = false;
            }

            timer.current    = current_time;
            timer.timeout_us = (timer.timeout_end = timer.current);

            msg_hash_get_help_enum(
                  MENU_ENUM_LABEL_WELCOME_TO_RETROARCH,
                  s, len);

            if (!timer.timer_end && (timer.timeout_us <= 0))
            {
               timer.timer_end        = true;
               timer.timer_begin      = false;
               timer.timeout_end      = 0;
               p_dialog->current_type = MENU_DIALOG_NONE;
               return 1;
            }
         }
         break;

#ifdef HAVE_CHEEVOS
      case MENU_DIALOG_HELP_CHEEVOS_DESCRIPTION:
         if (!rcheevos_menu_get_help_text(p_dialog->current_id, s, len))
            return 1;
         break;
#endif

      case MENU_DIALOG_HELP_EXTRACT:
         {
            bool bundle_finished = settings->bools.bundle_finished;

            msg_hash_get_help_enum(
                  MENU_ENUM_LABEL_VALUE_EXTRACTING_PLEASE_WAIT,
                  s, len);

            if (bundle_finished)
            {
               configuration_set_bool(settings,
                     settings->bools.bundle_finished, false);
               p_dialog->current_type = MENU_DIALOG_NONE;
               return 1;
            }
         }
         break;
      case MENU_DIALOG_QUIT_CONFIRM:
      case MENU_DIALOG_INFORMATION:
      case MENU_DIALOG_QUESTION:
      case MENU_DIALOG_WARNING:
      case MENU_DIALOG_ERROR:
         msg_hash_get_help_enum(MSG_UNKNOWN,
               s, len);
         break;
      case MENU_DIALOG_NONE:
      default:
         break;
   }

   return 0;
}

static bool menu_entries_init(
      struct menu_state *menu_st,
      const menu_ctx_driver_t *menu_driver_ctx)
{
   if (!(menu_st->entries.list = menu_list_new()))
      return false;
   if (!(menu_st->entries.list_settings = menu_setting_new()))
      return false;
   return true;
}

static void generic_menu_init_list(struct menu_state *menu_st,
      settings_t *settings)
{
   menu_displaylist_info_t info;
   menu_list_t *menu_list       = menu_st->entries.list;
   menu_rows_t *menu_stack      = NULL;
   menu_rows_t *selection_buf   = NULL;

   if (menu_list)
   {
      menu_stack                = MENU_LIST_GET(menu_list, (unsigned)0);
      selection_buf             = MENU_LIST_GET_SELECTION(menu_list, (unsigned)0);
   }

   menu_displaylist_info_init(&info);

   info.label                   = strdup(
         MENU_ENUM_LABEL_MAIN_MENU_STR);
   info.enum_idx                = MENU_ENUM_LABEL_MAIN_MENU;

   menu_entries_append(menu_stack,
         info.path,
         info.label,
         MENU_ENUM_LABEL_MAIN_MENU,
         info.type, info.flags, 0, NULL);

   info.list                    = selection_buf;

   if (menu_displaylist_ctl(DISPLAYLIST_MAIN_MENU, &info, settings))
      menu_displaylist_process(&info);

   menu_displaylist_info_free(&info);
}

/* This function gets called at first startup on Android/iOS
 * when we need to extract the APK contents/zip file. This
 * file contains assets which then get extracted to the
 * user's asset directories. */
static void bundle_decompressed(retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   settings_t        *settings = config_get_ptr();
   if (err)
      RARCH_ERR("[Bundle] %s\n", err);
   else if (task_data)
      command_event(CMD_EVENT_REINIT, NULL);

   /* What did not all get there, as on a full disk, is extracted again
    * with the next start: no version is 0 */
   configuration_set_uint(settings,
         settings->uints.bundle_assets_extract_last_version,
         err ? 0 : settings->uints.bundle_assets_extract_version_current);

   configuration_set_bool(settings, settings->bools.bundle_finished, true);

   command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);
}

#if defined(HAVE_ONLINE_UPDATER) && defined(HAVE_NETWORKING) && defined(HAVE_COMPRESSION) && defined(HAVE_CONFIGFILE)
enum menu_first_run_dl
{
   MENU_FIRST_RUN_DL_ASSETS     = (1 << 0),
   MENU_FIRST_RUN_DL_AUTOCONFIG = (1 << 1),
   MENU_FIRST_RUN_DL_CORE_INFO  = (1 << 2),
   MENU_FIRST_RUN_DL_DATABASES  = (1 << 3),
   MENU_FIRST_RUN_DL_OVERLAYS   = (1 << 4)
};

/* A directory that is configured but missing or empty */
static bool menu_first_run_dir_missing(const char *dir)
{
   return *dir && (!path_is_directory(dir) || path_is_empty_directory(dir));
}

#ifdef HAVE_UPDATE_ASSETS
/* Optional artwork stays available from the updater. Only include it
 * in first-run downloads when the active menu can use missing files. */
static bool menu_first_run_needs_assets(const settings_t *settings, const char *driver)
{
   if (string_is_equal(driver, "rgui") || string_is_equal(driver, "pix16"))
   {
#if defined(HAVE_LANGEXTRA) && defined(HAVE_STROKE_FALLBACK) && !defined(WIIU)
      return false;
#else
      /* Without the built-in masks both menus need external sheets. */
      unsigned lang = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE);
      return lang == RETRO_LANGUAGE_CHINESE_SIMPLIFIED
          || lang == RETRO_LANGUAGE_CHINESE_TRADITIONAL
          || lang == RETRO_LANGUAGE_JAPANESE
          || lang == RETRO_LANGUAGE_KOREAN;
#endif
   }
#if defined(HAVE_STROKE_FALLBACK) && !defined(WIIU)
   if (string_is_equal(driver, "ozone"))
      return settings->bools.ozone_custom_icons;
   if (string_is_equal(driver, "glui"))
      return settings->bools.menu_materialui_custom_icons;
   if (string_is_equal(driver, "xmb"))
      return settings->uints.menu_xmb_theme != XMB_ICON_THEME_MONOCHROME
          && settings->uints.menu_xmb_theme != XMB_ICON_THEME_MONOCHROME_INVERTED;
#endif
   return true;
}

/* A UWP install holds an assets directory with only an empty
 * wallpapers folder in it, so a look at the top level alone calls
 * it complete.  Where Ozone is built in, its own folder is the one
 * to ask: when that has files the parent has them too, so the
 * parent needs no look of its own. */
static bool menu_first_run_assets_missing(const char *dir)
{
#ifdef HAVE_OZONE
   char ozone[PATH_MAX_LENGTH];

   if (!*dir)
      return false;

   fill_pathname_join_special(ozone, dir, "ozone", sizeof(ozone));
   return menu_first_run_dir_missing(ozone);
#else
   return menu_first_run_dir_missing(dir);
#endif
}
#endif

/* On a first run the directory usually does not exist yet, so ask the
 * nearest existing parent.  An unknown answer (-1) does not hold the
 * download back; only a known shortfall does. */
static bool menu_first_run_has_space(const char *dir, int64_t need)
{
   char tmp[PATH_MAX_LENGTH];
   strlcpy(tmp, dir, sizeof(tmp));
   while (*tmp && !path_is_directory(tmp))
      path_parent_dir(tmp, strlen(tmp));
   if (*tmp)
   {
      int64_t avail = path_get_free_space(tmp);
      if (avail >= 0 && avail < need)
         return false;
   }
   return true;
}

/* Which bundles are missing; scanned once, at menu init */
static uint8_t menu_first_run_scan(settings_t *settings)
{
   uint8_t mask = 0;
#ifdef HAVE_UPDATE_ASSETS
   if (     menu_first_run_needs_assets(settings, menu_driver_ident())
         && menu_first_run_assets_missing(settings->paths.directory_assets)
         && menu_first_run_has_space(settings->paths.directory_assets,
            ASSETS_ZIP_PLUS_DECOMPRESSION_SIZE))
      mask |= MENU_FIRST_RUN_DL_ASSETS;
#endif
   if (menu_first_run_dir_missing(settings->paths.directory_autoconfig))
      mask |= MENU_FIRST_RUN_DL_AUTOCONFIG;
#ifdef HAVE_UPDATE_CORE_INFO
   if (menu_first_run_dir_missing(settings->paths.path_libretro_info))
      mask |= MENU_FIRST_RUN_DL_CORE_INFO;
#endif
#ifdef HAVE_LIBRETRODB
   if (     menu_first_run_dir_missing(settings->paths.path_content_database)
         && menu_first_run_has_space(settings->paths.path_content_database,
            DATABASE_RDB_ZIP_PLUS_DECOMPRESSION_SIZE))
      mask |= MENU_FIRST_RUN_DL_DATABASES;
#endif
#if defined(RARCH_MOBILE) && defined(HAVE_OVERLAY)
   if (menu_first_run_dir_missing(settings->paths.directory_overlay))
      mask |= MENU_FIRST_RUN_DL_OVERLAYS;
#endif
   return mask;
}

/* Confirmed: push the downloads found at init, through the same path
 * as the Online Updater entries (streamed straight to disk) */
void menu_first_run_download_start(void)
{
   uint8_t mask = menu_driver_state.dialog_st.first_run_downloads;

   menu_driver_state.dialog_st.first_run_downloads = 0;

   if (mask & MENU_FIRST_RUN_DL_ASSETS)
      action_ok_download_bundle(MENU_ENUM_LABEL_CB_UPDATE_ASSETS);
   if (mask & MENU_FIRST_RUN_DL_AUTOCONFIG)
      action_ok_download_bundle(MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES);
   if (mask & MENU_FIRST_RUN_DL_CORE_INFO)
      action_ok_download_bundle(MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES);
   if (mask & MENU_FIRST_RUN_DL_DATABASES)
      action_ok_download_bundle(MENU_ENUM_LABEL_CB_UPDATE_DATABASES);
   if (mask & MENU_FIRST_RUN_DL_OVERLAYS)
      action_ok_download_bundle(MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS);
}
#endif

static bool rarch_menu_init(
      struct menu_state *menu_st,
      menu_dialog_t        *p_dialog,
      const menu_ctx_driver_t *menu_driver_ctx,
      menu_input_t *menu_input,
      menu_input_pointer_hw_state_t *pointer_hw_state,
      settings_t *settings
      )
{
#ifdef HAVE_CONFIGFILE
   /* A media launch covers the menu, which would hide the first start's
    * dialogs and the prompt it waits on: they keep for a start that
    * shows the menu */
   bool menu_show_start_screen = settings->bools.menu_show_start_screen
      && !menu_driver_media_startup_token();
   bool config_save_on_exit    = settings->bools.config_save_on_exit;
#endif

   /* thumbnail initialization */
   if (!(menu_st->thumbnail_path_data = gfx_thumbnail_path_init()))
      return false;

   /* Ensure that menu pointer input is correctly
    * initialised */
   memset(menu_input, 0, sizeof(menu_input_t));
   memset(pointer_hw_state, 0, sizeof(menu_input_pointer_hw_state_t));

   if (!menu_entries_init(menu_st, menu_driver_ctx))
   {
      menu_entries_settings_deinit(menu_st);
      if (menu_st->entries.list)
         menu_list_free(menu_driver_ctx, menu_st->entries.list);
      menu_st->entries.list          = NULL;
      return false;
   }

#ifdef HAVE_CONFIGFILE
   if (menu_show_start_screen)
   {
      /* We don't want the welcome dialog screen to show up
       * again after the first startup, so we save to config
       * file immediately. */
      p_dialog->current_type         = MENU_DIALOG_WELCOME;

      configuration_set_bool(settings,
            settings->bools.menu_show_start_screen, false);
      if (config_save_on_exit)
         command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);
   }
#endif

#ifdef HAVE_COMPRESSION
   if (      settings->bools.bundle_assets_extract_enable
         && *settings->paths.bundle_assets_src
         && *settings->paths.bundle_assets_dst
         && (settings->uints.bundle_assets_extract_version_current
            != settings->uints.bundle_assets_extract_last_version)
      )
   {
      p_dialog->current_type         = MENU_DIALOG_HELP_EXTRACT;
      task_push_decompress(
            settings->paths.bundle_assets_src,
            settings->paths.bundle_assets_dst,
            NULL,
            settings->paths.bundle_assets_dst_subdir,
            NULL,
            bundle_decompressed,
            NULL,
            NULL,
            false);
      /* Support only 1 version - setting this would prevent
       * the assets from being extracted every time */
      configuration_set_int(settings,
            settings->uints.bundle_assets_extract_last_version, 1);
   }
#if defined(HAVE_ONLINE_UPDATER) && defined(HAVE_NETWORKING) && defined(HAVE_CONFIGFILE)
   /* First run with nothing bundled: offer what is missing */
   else if (menu_show_start_screen)
   {
      p_dialog->first_run_downloads = menu_first_run_scan(settings);
      if (p_dialog->first_run_downloads)
         menu_dialog_confirm_set(menu_st,
               MSG_FIRST_RUN_DOWNLOAD_PROMPT,
               CMD_EVENT_MENU_FIRST_RUN_DOWNLOAD);
   }
#endif
#endif

   return true;
}

MENU_NOINLINE static void menu_input_set_pointer_visibility(
      menu_input_pointer_hw_state_t *pointer_hw_state,
      menu_input_t *menu_input,
      retro_time_t current_time)
{
   static bool cursor_shown          = false;
   static bool cursor_hidden         = false;
   static retro_time_t end_time      = 0;
   struct menu_state       *menu_st  = &menu_driver_state;

#ifdef HAVE_OPENXR
   /* The laser's dot is its cursor. */
   if (menu_input_headset_drives)
   {
      if (!cursor_hidden)
      {
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_MOUSE_CURSOR,
                  NULL, menu_st->userdata);
         cursor_shown  = false;
         cursor_hidden = true;
      }
      /* So a mouse taking over shows it at once. */
      end_time = 0;
      return;
   }
#endif

   /* Ensure that mouse cursor is hidden when not in use */
   if (     (menu_input->pointer.type == MENU_POINTER_MOUSE)
         && ((pointer_hw_state->flags & MENU_INP_PTR_FLG_ACTIVE) > 0))
   {
      /* Show cursor */
      if ((current_time > end_time) && !cursor_shown)
      {
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_ENABLE_MOUSE_CURSOR,
                     NULL, menu_st->userdata);
         cursor_shown  = true;
         cursor_hidden = false;
      }

      end_time = current_time + MENU_INPUT_HIDE_CURSOR_DELAY;
   }
   else
   {
      /* Hide cursor */
      if ((current_time > end_time) && !cursor_hidden)
      {
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_MOUSE_CURSOR,
                  NULL, menu_st->userdata);
         cursor_shown  = false;
         cursor_hidden = true;
      }
   }
}

void menu_entries_build_scroll_indices(
      struct menu_state *menu_st,
      menu_rows_t *list)
{
   bool current_is_dir             = false;
   size_t i                        = 0;
   const char *path                = list->list[0].alt
                                   ? list->list[0].alt
                                   : list->list[0].path;
   int ret                         = path ? TOLOWER((int)*path) : 0;
   int current                     = ELEM_GET_FIRST_CHAR(ret);
   unsigned type                   = list->list[0].type;

   menu_st->scroll.index_list[0]   = 0;
   menu_st->scroll.index_size      = 1;

   if (type == FILE_TYPE_DIRECTORY)
      current_is_dir               = true;

   for (i = 1; i < list->size; i++)
   {
      int first;
      bool is_dir  = false;
      unsigned idx = (unsigned)i;
      path         = list->list[i].alt
                   ? list->list[i].alt
                   : list->list[i].path;
      ret          = path ? TOLOWER((int)*path) : 0;
      first        = ELEM_GET_FIRST_CHAR(ret);
      type         = list->list[idx].type;

      if (type == FILE_TYPE_DIRECTORY)
         is_dir    = true;

      if ((current_is_dir && !is_dir) || (first != current))
      {
         /* Add scroll index */
         menu_st->scroll.index_list[menu_st->scroll.index_size]   = i;
         if (!((menu_st->scroll.index_size + 1) >= SCROLL_INDEX_SIZE))
            menu_st->scroll.index_size++;
      }

      current        = first;
      current_is_dir = is_dir;
   }

   /* Add scroll index */
   menu_st->scroll.index_list[menu_st->scroll.index_size]   = list->size - 1;
   if (!((menu_st->scroll.index_size + 1) >= SCROLL_INDEX_SIZE))
      menu_st->scroll.index_size++;
}

void menu_display_common_image_upload(void *data, void *user_data, unsigned type)
{
   struct texture_image                *img = (struct texture_image*)data;
   struct menu_state               *menu_st = &menu_driver_state;
   const menu_ctx_driver_t *menu_driver_ctx = menu_st->driver_ctx;
   void                      *menu_userdata = menu_st->userdata;
   if (     menu_driver_ctx
         && menu_driver_ctx->load_image)
      menu_driver_ctx->load_image(menu_userdata,
            img, (enum menu_image_type)type);

   image_texture_free(img);
   free(img);
   free(user_data);
}

static bool menu_entries_search_push(const char *search_term,
      size_t selection, bool settings_scope)
{
   size_t i;
   char *slot;
   menu_search_terms_t *search = menu_entries_search_get_terms_alloc();

   /* Sanity check + verify whether we have reached
    * the maximum number of allowed search terms */
   if (    !search
       || (!search_term || !*search_term)
       || (search->size >= MENU_SEARCH_FILTER_MAX_TERMS))
      return false;

   /* The term is clipped straight into the next free slot, and only
    * counted if no existing term matches it as clipped */
   slot = search->terms[search->size];
   menu_search_set_term(search, search->size, search_term);

   for (i = 0; i < search->size; i++)
   {
      if (string_is_equal(slot, search->terms[i]))
      {
         slot[0] = '\0';
         return false;
      }
   }

   search->settings_scope = settings_scope;
   search->selection[search->size] = selection;
   search->size++;

   return true;
}

/* Removes the last search term; @selection receives the
 * selection the list had when that term was entered */
bool menu_entries_search_pop(size_t *selection)
{
   menu_search_terms_t *search = menu_entries_search_get_terms_internal();

   /* Do nothing if list of search terms is empty */
   if (   !search
       || (search->size == 0))
      return false;

   /* Remove last item from the list */
   search->size--;
   search->terms[search->size][0] = '\0';
   *selection                     = search->selection[search->size];

   return true;
}

menu_search_terms_t *menu_entries_search_get_terms(void)
{
   menu_search_terms_t *search = menu_entries_search_get_terms_internal();

   if (   !search
       || (search->size == 0))
      return NULL;

   return search;
}

void menu_entries_search_append_terms_len(char *s, size_t len, size_t used)
{
   menu_search_terms_t *search = menu_entries_search_get_terms_internal();
   if (search && search->size && s && used < len)
      menu_search_append_terms(s, len, used, search);
}

void menu_entries_search_append_terms_string(char *s, size_t len)
{
   menu_search_terms_t *search = menu_entries_search_get_terms_internal();
   if (search && search->size && s)
   {
      size_t used = strlen(s);
      if (used < len)
         menu_search_append_terms(s, len, used, search);
   }
}

#ifdef HAVE_ACCESSIBILITY
static size_t get_current_menu_value(
      struct menu_state *menu_st, char *s, size_t len)
{
   struct menu_row_view     entry;
   char value_text[NAME_MAX_LENGTH];
   MENU_ENTRY_INITIALIZE(entry);
   entry.value_buffer = value_text;
   entry.flags    |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
   return strlcpy(s, entry.value, len);
}

static size_t menu_driver_get_current_menu_label(struct menu_state *menu_st,
      char *s, size_t len)
{
   struct menu_row_view entry;
   char title[MENU_LABEL_MAX_LENGTH];
   char fallback[NAME_MAX_LENGTH];
   return strlcpy(s, menu_entry_title(&entry, menu_st->selection_ptr, NULL, title, fallback), len);
}
#endif

static void menu_driver_get_current_menu_sublabel(
      struct menu_state *menu_st, char *s, size_t len)
{
   struct menu_row_view     entry;
   char sublabel[MENU_LABEL_MAX_LENGTH];
   MENU_ENTRY_INITIALIZE(entry);
   /* The help dialog already has room for a full sublabel. Only the
    * smaller speech buffer needs a bounded copy. */
   entry.sublabel_buffer = len >= sizeof(sublabel) ? s : sublabel;
   menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
   if (entry.sublabel != s)
      strlcpy(s, entry.sublabel, len);
}

void menu_entries_get_last_stack(const char **path, const char **label,
      unsigned *file_type, enum msg_hash_enums *enum_idx, size_t *entry_idx)
{
   menu_rows_t *list              = NULL;
   struct menu_state    *menu_st  = &menu_driver_state;
   if (!menu_st->entries.list)
      return;

   list                           = MENU_LIST_GET(menu_st->entries.list, 0);

   if (list && list->size)
   {
      if (path)
         *path      = list->list[list->size - 1].path;
      if (label)
         *label     = list->list[list->size - 1].label;
      if (file_type)
         *file_type = list->list[list->size - 1].type;
      if (entry_idx)
         *entry_idx = list->list[list->size - 1].entry_idx;
   }

   if (enum_idx && list && list->size)
   {
      menu_file_list_cbs_t *cbs  = (menu_file_list_cbs_t*)
         list->list[list->size - 1].actiondata;

      if (cbs)
         *enum_idx = (enum msg_hash_enums)cbs->enum_idx;
   }
}

int menu_driver_deferred_push_content_list(menu_rows_t *list)
{
   settings_t *settings           = config_get_ptr();
   struct menu_state    *menu_st  = &menu_driver_state;
   menu_list_t *menu_list         = menu_st->entries.list;
   menu_rows_t *selection_buf     = MENU_LIST_GET_SELECTION(menu_list, (unsigned)0);

   menu_st->selection_ptr         = 0;
   menu_st->contentless_core_ptr  = 0;

   menu_contentless_cores_flush_runtime();

   if (!menu_driver_displaylist_push(
            menu_st,
            settings,
            list,
            selection_buf))
      return -1;
   return 0;
}

retro_time_t menu_driver_get_current_time(void)
{
   struct menu_state    *menu_st  = &menu_driver_state;
   return menu_st->current_time_us;
}

void menu_driver_set_pending_selection(const char *pending_selection)
{
   struct menu_state *menu_st  = &menu_driver_state;
   char *selection             = menu_st->pending_selection;

   /* Reset existing cache */
   selection[0] = '\0';
   if (pending_selection && *pending_selection)
      strlcpy(selection, pending_selection,
            sizeof(menu_st->pending_selection));
}

static void menu_input_search_cb(void *userdata, const char *str)
{
   const char *label           = NULL;
   unsigned type               = MENU_SETTINGS_NONE;
   struct menu_state *menu_st  = &menu_driver_state;
   const menu_rows_t *list     = MENU_LIST_GET(menu_st->entries.list, 0);

   if (!str || !*str)
      goto end;

   /* Determine whether we are currently
    * viewing a menu list with 'search
    * filter' support */
   if (list && list->size)
   {
      label     = list->list[list->size - 1].label;
      type      = list->list[list->size - 1].type;
   }

   /* Do not apply search filter if string
    * consists of a single Latin alphabet
    * character */
   if ( ((str[1] != '\0') || (!ISALPHA(str[0])) || menu_settings_search_enabled(label))
       && menu_driver_search_filter_enabled(label, type))
   {
      /* Add search term */
      if (menu_entries_search_push(str, menu_st->selection_ptr,
               menu_settings_search_enabled(label)))
      {
         /* Reset navigation pointer */
         menu_st->selection_ptr     = 0;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, false);
         /* Refresh menu */
         menu_st->flags            |=  MENU_ST_FLAG_PREVENT_POPULATE
                                    |  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
   }
   /* Perform a regular search: jump to the
    * first matching entry */
   else
   {
      size_t idx = 0;

      if (menu_entries_list_search(str, &idx))
      {
         menu_st->selection_ptr = idx;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
      }
   }

end:
   menu_input_dialog_end();
}

#ifdef HAVE_REMOTE_RETROPAD
static void menu_pad_stop_sensors(void)
{
   unsigned slot = pad_preview.sensor_slot;
   if (!pad_preview.sensors)
      return;
   if (pad_preview.sensor_enabled[0])
      input_driver_set_sensor(slot, false, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
   if (pad_preview.sensor_enabled[1])
      input_driver_set_sensor(slot, false, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
   if (pad_preview.sensor_enabled[2])
      input_driver_set_sensor(slot, false, RETRO_SENSOR_ILLUMINANCE_DISABLE, 0);
   pad_preview.sensors = false;
}

static void menu_pad_sensors(unsigned slot, bool enabled)
{
   unsigned i;
   /* Leave a running core's sensor requests alone. */
   if (!pad_preview.testing || !enabled || slot >= MAX_INPUT_DEVICES
         || ((runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING)
            && !retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL)))
   {
      menu_pad_stop_sensors();
      return;
   }
   if (!pad_preview.sensors || slot != pad_preview.sensor_slot)
   {
      menu_pad_stop_sensors();
      pad_preview.sensor_slot = slot;
      pad_preview.sensor_enabled[0] = input_driver_set_sensor(slot, true,
            RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
      pad_preview.sensor_enabled[1] = input_driver_set_sensor(slot, true,
            RETRO_SENSOR_GYROSCOPE_ENABLE, 60);
      pad_preview.sensor_enabled[2] = input_driver_set_sensor(slot, true,
            RETRO_SENSOR_ILLUMINANCE_ENABLE, 60);
      pad_preview.sensors = true;
   }
   for (i = 0; i < 2; i++)
   {
      unsigned id = i ? RETRO_SENSOR_GYROSCOPE_X : RETRO_SENSOR_ACCELEROMETER_X;
      const char *name = i ? "Gyro" : "Accel";
      char *text = pad_preview.sensor_text[i];
      if (pad_preview.sensor_enabled[i])
         snprintf(text, sizeof(pad_preview.sensor_text[i]),
               "%s  X %+.3f  Y %+.3f  Z %+.3f", name,
               input_driver_get_sensor(slot, true, id),
               input_driver_get_sensor(slot, true, id + 1),
               input_driver_get_sensor(slot, true, id + 2));
      else
         snprintf(text, sizeof(pad_preview.sensor_text[i]), "%s  --", name);
   }
   if (pad_preview.sensor_enabled[2])
      snprintf(pad_preview.sensor_text[2], sizeof(pad_preview.sensor_text[2]),
            "%.1f lx", input_driver_get_sensor(slot, true, RETRO_SENSOR_ILLUMINANCE));
   else
      strlcpy(pad_preview.sensor_text[2], "-- lx", sizeof(pad_preview.sensor_text[2]));
}

static bool menu_pad_action(const struct menu_row_view *entry, enum menu_action action)
{
   if (pad_preview.testing)
      return true;
   if (action != MENU_ACTION_OK || !entry
         || (entry->enum_idx != MSG_REMOTE_PAD_TEST && entry->enum_idx != MSG_INPUT_PORT_TEST))
      return false;
   pad_preview.testing = true;
   pad_preview.back_held = false;
   pad_preview.pointer_pressed = false;
   return true;
}
#endif

int menu_entry_action(struct menu_row_view *entry, size_t i, enum menu_action action)
{
   struct menu_state *menu_st     = &menu_driver_state;
#ifdef HAVE_REMOTE_RETROPAD
   /* Let Ozone's layout editor consume OK before the underlying test
    * shortcut. Generic dispatch still starts the test outside the editor. */
#ifdef HAVE_OZONE
   if (pad_preview.testing || menu_st->driver_ctx != &menu_ctx_ozone ||
         !entry || entry->enum_idx != MSG_REMOTE_PAD_TEST)
#endif
      if (menu_pad_action(entry, action))
         return 0;
#endif
   if (menu_quick_active())
   {
      if (menu_quick_edit_action(&action))
         return 0;
      /* Delete works even when the driver has no thumbnail path.
       * Fullscreen transitions still belong to the native driver. */
      if ((action == MENU_ACTION_SCAN || action == MENU_ACTION_SEARCH)
            && menu_st->driver_ctx && menu_st->driver_ctx->entry_action)
      {
         bool dropdown;
         if (menu_savestate_row_slot(i, config_get_ptr()->ints.state_slot,
                  &dropdown) != MENU_SAVESTATE_ROW_NONE)
         {
            if (action == MENU_ACTION_SCAN)
            {
               action_delete_savestate(NULL, NULL, 0, 0);
               return 0;
            }
            /* The compact view maintains a separate preview. Refresh the
             * native driver's slot before it checks the thumbnail path. */
            if (menu_st->driver_ctx->update_savestate_thumbnail_path)
               menu_st->driver_ctx->update_savestate_thumbnail_path(
                     menu_st->userdata, (unsigned)i);
            return menu_st->driver_ctx->entry_action(
                  menu_st->userdata, entry, i, action);
         }
      }
      return generic_menu_entry_action(menu_st->userdata, entry, i, action);
   }
   if (menu_tiles_action(action))
      return 0;
   /* A filtered archive can have no rows at all. Back still belongs
    * to the browser even when there is no entry callback to invoke. */
   if (action == MENU_ACTION_CANCEL)
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      if (list && list->browser_status && !list->size)
         return generic_menu_entry_action(menu_st->userdata, entry, i, action);
   }
   if (     menu_st->driver_ctx
         && menu_st->driver_ctx->entry_action)
      return menu_st->driver_ctx->entry_action(
            menu_st->userdata, entry, i, action);
   return -1;
}

static struct menu_row *menu_entry_drag_drop_item(size_t i,
      const char *first_path, size_t count)
{
   menu_list_t *menu_list     = menu_driver_state.entries.list;
   menu_rows_t *selection_buf = menu_list
         ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;

   if (     !selection_buf
         || i >= selection_buf->size
         || !first_path
         || !count
         || !selection_buf->list[i].actiondata)
      return NULL;
   return &selection_buf->list[i];
}

/* Snapshot the single path before opening a browser or loading a core:
 * native clipboard storage is only borrowed for the read callback. */
static bool menu_clipboard_path(const char *text, size_t len, void *userdata)
{
   char *path = (char*)userdata;
   while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
      len--;
   /* Explorer's Copy as path surrounds the filename with quotes. */
   if (len >= 2 && text[0] == '"' && text[len - 1] == '"')
   {
      text++;
      len -= 2;
   }
   if (!len || len >= PATH_MAX_LENGTH ||
         memchr(text, '\r', len) || memchr(text, '\n', len))
      return false;
   memcpy(path, text, len);
   path[len] = '\0';
   return true;
}

bool menu_driver_read_clipboard_path(char *path)
{
   return frontend_clipboard_read_text(menu_clipboard_path, path);
}

bool menu_directory_settings_active(void)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *stack = menu->entries.list ? MENU_LIST_GET(menu->entries.list, 0) : NULL;
   const char *label;
   if (!stack || !stack->size)
      return false;
   label = stack->list[stack->size - 1].label;
   return string_is_equal(label, MENU_ENUM_LABEL_DIRECTORY_SETTINGS_STR)
       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_DIRECTORY_SETTINGS_LIST_STR);
}

/* Match the file filters of the corresponding Settings browsers. */
static const char *menu_setting_file_extension(const rarch_setting_t *setting)
{
   if (!setting || setting->type != ST_PATH)
      return NULL;
   switch (setting->enum_idx)
   {
      case MENU_ENUM_LABEL_MENU_WALLPAPER:
         return "png";
      case MENU_ENUM_LABEL_VIDEO_FONT_PATH:
      case MENU_ENUM_LABEL_XMB_FONT:
      case MENU_ENUM_LABEL_OZONE_FONT:
         return "ttf";
      default:
         return NULL;
   }
}

bool menu_path_setting_supported(const rarch_setting_t *setting)
{
   return setting && (setting->browser_selection_type == ST_DIR
         || menu_setting_file_extension(setting));
}

int menu_path_setting_apply(rarch_setting_t *setting)
{
   settings_redraw = true;
   if (setting->enum_idx == MENU_ENUM_LABEL_MENU_WALLPAPER)
   {
      menu_apply_wallpaper_path(setting->value.target.string);
      return 0;
   }
   return menu_setting_generic(setting, 0, false);
}

static rarch_setting_t *menu_selected_path_setting(void)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || !menu->entries.list
         || menu_input_dialog_get_display_kb())
      return NULL;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   if (!list || menu->selection_ptr >= list->size)
      return NULL;
   cbs = (menu_file_list_cbs_t*)list->list[menu->selection_ptr].actiondata;
   if (!cbs || !cbs->action_drop || !menu_path_setting_supported(cbs->setting)
         || !cbs->setting->value.target.string)
      return NULL;
   if (cbs->setting->type == ST_DIR)
      return menu_directory_settings_active() ? cbs->setting : NULL;
   return cbs->setting->type == ST_PATH ? cbs->setting : NULL;
}

/* Validate before writing the permanent setting storage. The change
 * handler runs only after the clipboard has released its native view. */
bool menu_path_setting_store(rarch_setting_t *setting, const char *path)
{
   size_t len;
   if (!setting || !setting->value.target.string || string_is_empty(path))
      return false;
   len = strlen(path);
   if (len >= setting->size)
      return false;
   if (setting->browser_selection_type == ST_DIR)
   {
      if (!path_is_directory(path))
         return false;
   }
   else
   {
      const char *ext = menu_setting_file_extension(setting);
      if (!ext || !string_is_equal_noncase(path_get_extension(path), ext)
            || !path_is_valid(path) || path_is_directory(path))
         return false;
   }
   memcpy(setting->value.target.string, path, len + 1);
   return true;
}

static bool menu_path_setting_text(const char *text, size_t len, void *userdata)
{
   rarch_setting_t *setting = (rarch_setting_t*)userdata;
   if (menu_selected_path_setting() != setting || !len || len >= PATH_MAX_LENGTH ||
         memchr(text, 0, len))
      return false;
   if (text[0] == '"' || memchr(text, '\n', len) || memchr(text, '\r', len))
   {
      char path[PATH_MAX_LENGTH];
      return menu_clipboard_path(text, len, path) && menu_path_setting_store(setting, path);
   }
   return menu_path_setting_store(setting, text);
}

#ifdef HAVE_RPNG
static bool menu_wallpaper_paste(rarch_setting_t *setting);
#endif

bool menu_path_clipboard_shortcut(bool paste)
{
   rarch_setting_t *setting = menu_selected_path_setting();
   const char *message;
   if (!setting)
      return false;
   if (paste)
   {
      bool directory = setting->type == ST_DIR;
      char *file;
      bool ok;
#ifdef HAVE_RPNG
      if (setting->enum_idx == MENU_ENUM_LABEL_MENU_WALLPAPER)
         return menu_wallpaper_paste(setting);
#endif
      file = frontend_clipboard_get_file();
      ok = file ? menu_selected_path_setting() == setting && menu_path_setting_store(setting, file)
            : frontend_clipboard_read_text(menu_path_setting_text, setting);
      free(file);
      if (ok && menu_selected_path_setting() == setting)
      {
         menu_path_setting_apply(setting);
         return true;
      }
      message = msg_hash_to_str(directory ? MENU_ENUM_LABEL_VALUE_DIRECTORY_NOT_FOUND
            : MSG_FAILED_TO_LOAD);
   }
   else
   {
      const char *path = setting->value.target.string;
      message = msg_hash_to_str(*path && frontend_clipboard_set_text(path)
            ? MSG_TILES_PATH_COPIED : MSG_TILES_COPY_FAILED);
   }
   runloop_msg_queue_push(message, strlen(message), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   return true;
}

static struct menu_row *menu_content_target(size_t i, enum msg_hash_enums target)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || !menu->entries.list ||
         menu_input_dialog_get_display_kb())
      return NULL;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   if (!list || i >= list->size)
      return NULL;
   cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
   return cbs && cbs->enum_idx == target ? &list->list[i] : NULL;
}

static struct menu_row *menu_load_content_row(size_t i)
{
   return menu_content_target(i, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
}

static size_t menu_content_focus_index(void)
{
   struct menu_state *menu = &menu_driver_state;
   size_t index = menu->selection_ptr;
#ifdef HAVE_OZONE
   if ((menu->flags & MENU_ST_FLAG_ALIVE) && menu->driver_ctx == &menu_ctx_ozone)
      menu->driver_ctx->environ_cb(MENU_ENVIRON_HOME_LOAD_CONTENT_INDEX,
            &index, menu->userdata);
#endif
   return index;
}

static struct menu_row *menu_selected_load_content(void)
{
   return menu_load_content_row(menu_content_focus_index());
}

static bool menu_file_uri_path(char *out, const char *uri)
{
   const char *path = uri + STRLEN_CONST("file://");
   int len;
   if (string_starts_with_case_insensitive(path, "localhost/"))
      path += STRLEN_CONST("localhost");
   if (*path != '/' || strpbrk(path, "?#"))
      return false;
   len = string_percent_decode(out, PATH_MAX_LENGTH, path);
   if (len <= 0 || (size_t)len != strlen(out))
      return false;
   /* file:///C:/... has an extra slash before the drive. */
   if (len >= 4 && out[2] == ':' && out[3] == '/' && path_is_absolute(out + 1))
      memmove(out, out + 1, len);
   return true;
}

#if defined(HAVE_NETWORKING)
static void menu_http_movie_deinit(void);
static retro_task_t *menu_content_download;
static size_t menu_content_download_row;
static bool menu_content_download_viewer;

static bool menu_content_url(const char *text, size_t len)
{
   return (len > 7 && string_starts_with_case_insensitive(text, "http://"))
       || (len > 8 && string_starts_with_case_insensitive(text, "https://"));
}

static void menu_downloader_source(const char *source, size_t row);

static void menu_request_content_url(const char *url, bool viewer, size_t row);
#endif

static bool menu_paste_viewer_active(void)
{
   return (menu_driver_state.flags & MENU_ST_FLAG_ALIVE)
         && !menu_input_dialog_get_display_kb() && menu_driver_fullscreen_viewer();
}

#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
/* Keep the owned decode only for an image with no backing file. */
static struct texture_image viewer_image;

void menu_driver_release_viewer_image(void)
{
   image_texture_free(&viewer_image);
}
#endif

static void menu_open_image_texture(struct menu_state *menu, struct texture_image *texture)
{
#ifdef HAVE_NETWORKING
   menu_content_download = NULL;
#endif
   if (!texture->pixels || !menu->driver_ctx || !menu->driver_ctx->environ_cb
         || menu->driver_ctx->environ_cb(MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE,
               texture, menu->userdata) != 0)
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   else
   {
      menu->external_image_row = menu->selection_ptr + 1;
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      image_texture_free(&viewer_image);
      viewer_image = *texture;
      memset(texture, 0, sizeof(*texture));
#endif
   }
}

static void menu_open_image_file(struct menu_state *menu, const char *path)
{
   struct texture_image image = {0};
   if (path_is_media_type(path) != RARCH_CONTENT_IMAGE)
      return;
   image_texture_load(&image, path);
   menu_open_image_texture(menu, &image);
   image_texture_free(&image);
}

bool menu_driver_copy_viewer_image(void)
{
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
   struct menu_state *menu = &menu_driver_state;
   if (menu_paste_viewer_active())
   {
      menu->driver_ctx->environ_cb(MENU_ENVIRON_COPY_VIEWER_IMAGE,
            &viewer_image, menu->userdata);
      return true;
   }
#endif
   return false;
}

#ifdef HAVE_AUDIOMIXER
static void menu_mixer_load_failed(void)
{
   const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

#ifdef HAVE_NETWORKING
static retro_task_t *menu_mixer_downloads[AUDIO_MIXER_MAX_STREAMS];

static void menu_mixer_downloaded(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   audio_mixer_stream_params_t *params = (audio_mixer_stream_params_t*)userdata;
   http_transfer_data_t *response = (http_transfer_data_t*)data;
   unsigned slot = params->slot_selection_idx;
   if (menu_mixer_downloads[slot] == task)
   {
      bool ok = false;
      menu_mixer_downloads[slot] = NULL;
      if (!error && response && response->status >= 200 && response->status < 300
            && response->data && response->len)
      {
         /* The body is handed over, trimmed to its length: the sound
          * reads it in place and frees it. */
         void *body = realloc(response->data, response->len);
         if (!body)
            body = response->data;
         response->data = NULL;
         params->buf = body;
         params->bufsize = response->len;
         params->buf_owner = body;
         params->buf_owner_free = free;
         ok = audio_driver_mixer_add_stream(params);
      }
      if (!ok)
         menu_mixer_load_failed();
   }
   free(params->basename);
   free(params);
}
#endif

bool menu_mixer_load_slot(unsigned slot, const char *source)
{
   if (slot >= AUDIO_MIXER_MAX_STREAMS || string_is_empty(source))
      return false;
#ifdef HAVE_NETWORKING
   if (menu_content_url(source, strlen(source)))
   {
      char path[PATH_MAX_LENGTH];
      size_t len = strcspn(source, "?#");
      audio_mixer_stream_params_t *params;
      enum audio_mixer_type type;
      retro_task_t *task;
      if (len >= sizeof(path))
         goto failed;
      memcpy(path, source, len);
      path[len] = 0;
      type = audio_driver_mixer_type_for_extension(path_get_extension(path));
      if (type == AUDIO_MIXER_TYPE_NONE)
         goto failed;
      params = (audio_mixer_stream_params_t*)calloc(1, sizeof(*params));
      if (!params)
         goto failed;
      params->basename = strdup(path_basename_nocompression(path));
      params->volume = 1.0f;
      params->slot_selection_type = AUDIO_MIXER_SLOT_SELECTION_MANUAL;
      params->slot_selection_idx = slot;
      params->stream_type = AUDIO_STREAM_TYPE_USER;
      params->state = AUDIO_STREAM_STATE_STOPPED;
      params->type = type;
      task = params->basename ? (retro_task_t*)task_push_http_transfer(
            source, true, NULL, menu_mixer_downloaded, params) : NULL;
      if (!task)
      {
         free(params->basename);
         free(params);
         goto failed;
      }
      menu_mixer_downloads[slot] = task;
      return true;
   }
#endif
   if (audio_driver_mixer_extension_supported(path_get_extension(source))
         && path_is_valid(source) && !path_is_directory(source)
         && task_push_audio_mixer_load(source, NULL, NULL, false,
               AUDIO_MIXER_SLOT_SELECTION_MANUAL, slot))
   {
#ifdef HAVE_NETWORKING
      menu_mixer_downloads[slot] = NULL;
#endif
      return true;
   }
#ifdef HAVE_NETWORKING
failed:
#endif
   menu_mixer_load_failed();
   return false;
}

static unsigned menu_selected_mixer_slot(void)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *list;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || !menu->entries.list
         || menu_input_dialog_get_display_kb())
      return AUDIO_MIXER_MAX_STREAMS;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   if (!list || menu->selection_ptr >= list->size)
      return AUDIO_MIXER_MAX_STREAMS;
   return list->list[menu->selection_ptr].type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN;
}
#endif

static unsigned menu_selected_session_target(void)
{
   struct menu_state *menu = &menu_driver_state;
   menu_rows_t *list;
   unsigned type;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || !menu->entries.list
         || menu_input_dialog_get_display_kb())
      return 0;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   if (!list || menu->selection_ptr >= list->size)
      return 0;
   type = list->list[menu->selection_ptr].type;
   if (type == MENU_SETTINGS_SESSION_CORE
         || (type >= MENU_SETTINGS_SESSION_SLOT_BASE && type <= MENU_SETTINGS_SESSION_SLOT_LAST))
      return type;
   return 0;
}

static bool menu_viewer_open_music(const char *path)
{
   if (!menu_media_music_supported(path) || !path_is_valid(path)
         || !menu_paste_viewer_active())
      return false;
#ifdef HAVE_NETWORKING
   menu_content_download = NULL;
#endif
   return menu_driver_state.driver_ctx->environ_cb(MENU_ENVIRON_OPEN_MUSIC,
         (void*)path, menu_driver_state.userdata) == 0;
}

/* A browser may offer a still poster alongside the direct movie URL. */
bool menu_webm_uri(const char *text)
{
#if defined(HAVE_NETWORKING) && defined(HAVE_RWEBM)
   size_t n = strcspn(text, "?#");
   return n >= 12 && (menu_content_url(text, n)
         || string_starts_with_case_insensitive(text, "file://"))
         && string_starts_with_case_insensitive(text + n - 5, ".webm");
#else
   return false;
#endif
}

/* Load Content's drive list is a screen-wide target. Do not intercept
 * drops in subdirectories, directory pickers or the manual scanner. */
static bool menu_bookmark_screen(void)
{
   const char *label = NULL;
   enum msg_hash_enums id = MSG_UNKNOWN;
   if (!(menu_driver_state.flags & MENU_ST_FLAG_ALIVE) ||
         menu_input_dialog_get_display_kb() || config_get_ptr()->bools.kiosk_mode_enable)
      return false;
   menu_entries_get_last_stack(NULL, &label, NULL, &id, NULL);
   return id == MENU_ENUM_LABEL_LOAD_CONTENT_LIST ||
         id == MENU_ENUM_LABEL_LOAD_CONTENT_SPECIAL ||
         string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_LIST_STR);
}

/* Never probe saved paths when building the
 * menu: a disconnected share must still be removable. */
static bool menu_content_list_read(const char *filename, char *file, char **data, size_t *size)
{
   size_t n;
   int64_t len;
   RFILE *stream;
   char *buf;
   *data = NULL;
   *size = 0;
   if (path_is_empty(RARCH_PATH_CONFIG))
      return false;
   n = fill_pathname_basedir(file, path_get(RARCH_PATH_CONFIG), PATH_MAX_LENGTH);
   if (n >= PATH_MAX_LENGTH || strlcpy(file + n, filename,
            PATH_MAX_LENGTH - n) >= PATH_MAX_LENGTH - n)
      return false;
   stream = filestream_open(file, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!stream)
      return path_presence(file) == 0;
   len = filestream_get_size(stream);
   if (len < 0 || len > 1024 * 1024 ||
         !(buf = (char*)malloc((size_t)len + 1)))
   {
      filestream_close(stream);
      return false;
   }
   if (len && (filestream_read(stream, buf, len) != len || memchr(buf, 0, (size_t)len)))
   {
      filestream_close(stream);
      free(buf);
      return false;
   }
   filestream_close(stream);
   buf[len] = 0;
   *data = buf;
   *size = (size_t)len;
   return true;
}

static bool menu_bookmark_equal(const char *a, const char *b)
{
#ifdef _WIN32
   return string_is_equal_noncase(a, b);
#else
   return string_is_equal(a, b);
#endif
}

/* Collect platform rows before binding callbacks, so hidden drives never
 * reach the menu driver. Other file browsers use their normal lists. */
static menu_rows_t drive_scan;
static char drive_edit_path[PATH_MAX_LENGTH];

/* Records are visibility, display name and original path, tab separated.
 * Keep records for disconnected devices when editing another drive. */
static char *menu_drive_find(char *data, const char *path, bool *hidden,
      char *name, size_t capacity)
{
   char *line = data;
   *hidden = false;
   name[0] = '\0';
   while (line && *line)
   {
      char *end = strchr(line, '\n');
      char *sep;
      bool match = false;
      if (end)
         *end = '\0';
      if ((*line == '0' || *line == '1') && line[1] == '\t' &&
            (sep = strchr(line + 2, '\t')) &&
            menu_bookmark_equal(sep + 1, path))
      {
         *hidden = *line == '0';
         *sep = '\0';
         strlcpy(name, line + 2, capacity);
         *sep = '\t';
         match = true;
      }
      if (end)
         *end++ = '\n';
      if (match)
         return line;
      line = end;
   }
   return NULL;
}

static void menu_drive_update(const char *path, const char *rename_to)
{
   char file[PATH_MAX_LENGTH], name[256];
   char *data, *row, *grown;
   size_t size, total;
   bool hidden;
   if (!path || !*path || strpbrk(path, "\t\r\n") ||
         (rename_to && (strlen(rename_to) >= sizeof(name) ||
          strpbrk(rename_to, "\t\r\n"))) ||
         !menu_content_list_read("retroarch-content-drives.txt", file, &data, &size))
      goto error;
   row = menu_drive_find(data, path, &hidden, name, sizeof(name));
   if (row)
   {
      char *end = strchr(row, '\n');
      end = end ? end + 1 : data + size;
      memmove(row, end, size - (end - data) + 1);
      size -= end - row;
   }
   if (rename_to)
      strlcpy(name, rename_to, sizeof(name));
   else
      hidden = !hidden;
   if (hidden || *name)
   {
      bool newline = size && data[size-1] != '\n';
      total = size + newline + strlen(name) + strlen(path) + 4;
      if (total > 1024 * 1024 || !(grown = (char*)realloc(data, total + 1)))
         goto fail;
      data = grown;
      if (newline)
         data[size++] = '\n';
      snprintf(data + size, total + 1 - size, "%d\t%s\t%s\n",
            hidden ? 0 : 1, name, path);
      size = total;
   }
   if (!filestream_write_file_atomic(file, data ? data : "", size))
      goto fail;
   free(data);
   menu_driver_request_entries_refresh();
   return;
fail:
   free(data);
error:
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_SAVE);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
}

static int menu_drive_toggle(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_drive_update(path, NULL);
   return 0;
}

static void menu_drive_rename_cb(void *userdata, const char *line)
{
   if (line)
      menu_drive_update(drive_edit_path, line);
   menu_input_dialog_end();
}

static int menu_drive_rename(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
   menu_input_ctx_line_t line = {0};
   if (!list || idx >= list->size ||
         strlcpy(drive_edit_path, list->list[idx].path,
            sizeof(drive_edit_path)) >= sizeof(drive_edit_path))
      return -1;
   line.label = msg_hash_to_str(MSG_INPUT_RENAME_ENTRY);
   line.label_setting = "no_setting";
   line.cb = menu_drive_rename_cb;
   line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
   line.initial_text = list->list[idx].alt ? list->list[idx].alt : "";
   return menu_input_dialog_start(&line) ? 0 : -1;
}

static int menu_drive_hint(menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
   const char *hint = msg_hash_to_str(MSG_MANAGE_DRIVE_HINT);
   if (list->list[i].alt)
      snprintf(s, len, "%s  %s", list->list[i].path, hint);
   else
      strlcpy(s, hint, len);
   return 1;
}

static size_t menu_drive_value(menu_rows_t *list, unsigned *w,
      unsigned type, unsigned i, const char *label, char *s, size_t len,
      const char *path, char *s2, size_t len2)
{
   const char *name = list->list[i].alt;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
   *w = 19;
   if (len2)
      strlcpy(s2, name && *name ? name : path, len2);
   if (len && cbs->action_ok == menu_drive_toggle)
      return strlcpy(s, msg_hash_to_str(list->list[i].entry_idx ?
               MENU_ENUM_LABEL_VALUE_OFF : MENU_ENUM_LABEL_VALUE_ON), len);
   if (len)
      *s = '\0';
   return 0;
}

unsigned menu_content_drives_append(menu_rows_t *list, bool manage)
{
   char file[PATH_MAX_LENGTH], name[256];
   char *data;
   size_t i, size, before = list->size;
   menu_rows_t *target;
   menu_content_list_read("retroarch-content-drives.txt", file, &data, &size);
   target = (manage || size) ? &drive_scan : list;
   if (frontend_driver_parse_drive_list(target, true) != 0)
      menu_entries_append(target, "/",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR,
            MENU_SETTING_ACTION, 0, 0, NULL);
   if (target == list)
   {
      free(data);
      return (unsigned)(list->size - before);
   }
   for (i = 0; i < drive_scan.size; i++)
   {
      const char *path = drive_scan.list[i].path;
      enum msg_hash_enums id = (enum msg_hash_enums)drive_scan.list[i].entry_idx;
      menu_file_list_cbs_t *cbs;
      bool hidden = false;
      name[0] = '\0';
      if (id == MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR && path && *path)
         menu_drive_find(data, path, &hidden, name, sizeof(name));
      else if (manage)
         continue;
      if ((!manage && hidden) ||
            !menu_entries_append(list, path, drive_scan.list[i].label, id,
               drive_scan.list[i].type, 0, hidden, NULL))
         continue;
      cbs = (menu_file_list_cbs_t*)list->list[list->size-1].actiondata;
      if (*name)
         menu_rows_set_alt_at_offset(list, list->size-1, name);
      if (manage || *name)
      {
         cbs->action_ok_full_path = true;
         cbs->action_get_value = menu_drive_value;
      }
      if (manage)
      {
         cbs->action_ok = menu_drive_toggle;
         cbs->action_start = menu_drive_rename;
         cbs->action_sublabel = menu_drive_hint;
      }
   }
   menu_rows_deinitialize(&drive_scan);
   free(data);
   return (unsigned)(list->size - before);
}

static void menu_bookmark_update(const char *folder, bool remove)
{
   char file[PATH_MAX_LENGTH];
   char *data = NULL, *line;
   size_t size, len = strlen(folder);
   if (!menu_content_list_read("retroarch-content-bookmarks.txt", file, &data, &size))
      goto error;
   for (line = data; line && *line; )
   {
      char *next = strchr(line, '\n');
      size_t n = next ? (size_t)(next - line) : strlen(line);
      char end;
      if (n && line[n-1] == '\r')
         n--;
      end = line[n];
      line[n] = 0;
      if (menu_bookmark_equal(line, folder))
      {
         if (!remove)
            goto done;
         if (next)
         {
            memmove(line, next + 1, size - (next + 1 - data));
            size -= next + 1 - line;
         }
         else
            size = line - data;
         goto save;
      }
      line[n] = end;
      line = next ? next + 1 : NULL;
   }
   if (remove)
      goto done;
   {
      bool newline = size && data[size-1] != '\n';
      size_t total = size + newline + len + 1;
      char *grown;
      if (total > 1024 * 1024 || !(grown = (char*)realloc(data, total)))
         goto error;
      data = grown;
      if (newline)
         data[size++] = '\n';
      memcpy(data + size, folder, len);
      data[total-1] = '\n';
      size = total;
   }
save:
   if (!filestream_write_file_atomic(file, data, size))
      goto error;
   menu_driver_request_entries_refresh();
done:
   free(data);
   return;
error:
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_SAVE);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      free(data);
   }
}

static int menu_bookmark_remove(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   if (menu_bookmark_screen())
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
      if (list && idx < list->size)
         menu_bookmark_update(list->list[idx].path, true);
   }
   return 0;
}

static int menu_bookmark_hint(menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
   snprintf(s, len, "%s: %s", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_START),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DELETE_ENTRY));
   return 1;
}

unsigned menu_content_bookmarks_append(menu_rows_t *list)
{
   char file[PATH_MAX_LENGTH];
   char *data, *line;
   size_t size;
   unsigned count = 0;
   if (!menu_content_list_read("retroarch-content-bookmarks.txt", file, &data, &size))
      return 0;
   for (line = data; line && *line; )
   {
      char *next = strchr(line, '\n');
      if (next)
         *next++ = 0;
      line[strcspn(line, "\r")] = 0;
      if (path_is_absolute(line) && strlen(line) < PATH_MAX_LENGTH &&
            menu_entries_append(list, line, MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
               MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR, FILE_TYPE_DIRECTORY, 0, 0, NULL))
      {
         menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[list->size-1].actiondata;
         if (cbs)
         {
            cbs->action_start = menu_bookmark_remove;
            cbs->action_sublabel = menu_bookmark_hint;
         }
         count++;
      }
      line = next;
   }
   free(data);
   return count;
}

static bool menu_bookmark_pin(char *folder)
{
   size_t n;
   if (!folder || !menu_bookmark_screen())
      return false;
   if (string_starts_with_case_insensitive(folder, "file://") &&
         !menu_file_uri_path(folder, folder))
      return false;
   n = strlen(folder);
   if (!n || n >= PATH_MAX_LENGTH || strpbrk(folder, "\r\n") ||
         !path_is_absolute(folder) || !path_is_directory(folder))
      return false;
#ifdef _WIN32
   if (!strstr(folder, "://"))
   {
      char *p;
      for (p = folder; *p; p++)
         if (*p == '/')
            *p = '\\';
   }
#endif
   while (n > 1 && folder[n-2] != ':' && folder[n-1] == PATH_DEFAULT_SLASH_C())
      folder[--n] = 0;
   /* Already listed roots do not need a second, removable row. */
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
      size_t i;
      for (i = 0; list && i < list->size; i++)
         if (list->list[i].type == FILE_TYPE_DIRECTORY && list->list[i].path &&
               menu_bookmark_equal(list->list[i].path, folder))
            return true;
   }
   menu_bookmark_update(folder, false);
   return true;
}

bool menu_driver_paste_load_content(void)
{
   char path[PATH_MAX_LENGTH];
   struct menu_row *item;
   size_t idx;
   bool file_reference = false;
   bool viewer = menu_paste_viewer_active();

#ifdef HAVE_AUDIOMIXER
   unsigned slot = menu_selected_mixer_slot();
#endif
#if defined(HAVE_OZONE) && defined(HAVE_RPNG)
   if (!viewer && (menu_driver_state.flags & MENU_ST_FLAG_ALIVE)
         && menu_driver_state.driver_ctx == &menu_ctx_ozone
         && menu_driver_state.driver_ctx->environ_cb(MENU_ENVIRON_PASTE_HOME_COVER,
               NULL, menu_driver_state.userdata) == 0)
      return true;
#endif
#ifdef HAVE_AUDIOMIXER
   if (!viewer && slot < AUDIO_MIXER_MAX_STREAMS)
   {
      char *file = frontend_clipboard_get_file();
      if ((file || menu_driver_read_clipboard_path(path))
            && slot == menu_selected_mixer_slot())
         menu_mixer_load_slot(slot, file ? file : path);
      free(file);
      return true;
   }
#endif
   if (!viewer && menu_selected_session_target())
   {
      unsigned target = menu_selected_session_target();
      char *file = frontend_clipboard_get_file();
      /* Clipboard reads can pump native events and change the selection. */
      if ((file || menu_driver_read_clipboard_path(path))
            && target == menu_selected_session_target())
      {
         menu_entry_drop(menu_driver_state.selection_ptr, file ? file : path, 1);
      }
      free(file);
      return true;
   }
#ifdef HAVE_NETWORKING
   idx = menu_driver_state.selection_ptr;
   if (!viewer && menu_content_target(idx, MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS))
   {
      char *file = frontend_clipboard_get_file();
      if ((file || menu_driver_read_clipboard_path(path))
            && idx == menu_driver_state.selection_ptr
            && menu_content_target(idx, MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS))
         menu_downloader_source(file ? file : path, idx);
      free(file);
      return true;
   }
#endif
   if (!viewer && menu_bookmark_screen())
   {
      char *file = frontend_clipboard_get_file();
      bool pinned = (file || menu_driver_read_clipboard_path(path)) &&
            menu_bookmark_pin(file ? file : path);
      free(file);
      return pinned;
   }
   if (!viewer && !menu_selected_load_content())
      return false;
   {
      char *file = frontend_clipboard_get_file();
      if (file)
      {
         size_t len = strlcpy(path, file, sizeof(path));
         file_reference = true;
         free(file);
         if (!len || len >= sizeof(path))
            return true;
      }
      else
      {
         struct clipboard_image image = {0};
         bool have_path = menu_driver_read_clipboard_path(path);
         if ((!have_path || viewer || !menu_webm_uri(path))
               && frontend_clipboard_get_image(&image))
         {
            struct texture_image texture = {0};
            texture.width  = image.width;
            texture.height = image.height;
            texture.pixels = image.pixels;
            if (viewer ? menu_paste_viewer_active() : menu_selected_load_content() != NULL)
            {
               size_t i;
               struct menu_state *menu = &menu_driver_state;
               for (i = 0; i < (size_t)texture.width * texture.height; i++)
                  texture.pixels[i] |= 0xff000000u;
               menu_open_image_texture(menu, &texture);
            }
            image_texture_free(&texture);
            return true;
         }
         if (!have_path)
            return true;
      }
   }
   /* Some native clipboard readers pump events while awaiting a reply. */
#ifdef HAVE_NETWORKING
   if (string_starts_with_case_insensitive(path, "file://")
         && !menu_file_uri_path(path, path))
      return true;
   if (menu_content_url(path, strlen(path)))
   {
      if (viewer ? menu_paste_viewer_active() : menu_selected_load_content() != NULL)
         menu_request_content_url(path, viewer, menu_content_focus_index());
      return true;
   }
#endif
   if (viewer)
   {
      if (menu_paste_viewer_active() && !menu_viewer_open_music(path))
         menu_open_image_file(&menu_driver_state, path);
      return true;
   }
   if (!(item = menu_selected_load_content()))
      return true;
   idx = menu_content_focus_index();
   menu_load_content_file(path, item->path, item->label, item->type,
         idx, item->entry_idx, file_reference);
   return true;
}

int menu_entry_drag(size_t i, const char *first_path, size_t count)
{
   struct menu_row *item    = menu_entry_drag_drop_item(i, first_path, count);
   menu_file_list_cbs_t *cbs = item
         ? (menu_file_list_cbs_t*)item->actiondata : NULL;

   if (!cbs || !cbs->action_drag)
      return -1;
   return cbs->action_drag(item->path, item->label, item->type,
         i, item->entry_idx, first_path, count);
}

int menu_entry_drop(size_t i, const char *first_path, size_t count)
{
   struct menu_row *item    = menu_entry_drag_drop_item(i, first_path, count);
   menu_file_list_cbs_t *cbs = item
         ? (menu_file_list_cbs_t*)item->actiondata : NULL;

   if (!cbs || !cbs->action_drop)
      return -1;
   return cbs->action_drop(item->path, item->label, item->type,
         i, item->entry_idx, first_path, count);
}

#ifdef RETRO_ATOMIC_HAS_PTR
/* Platform drop callbacks may run on the video thread; the menu takes
 * the payload on the main thread in menu_driver_iterate(). */
static retro_atomic_ptr_t menu_drop_pending;
static retro_atomic_int_t menu_drop_accept;
#endif

static retro_atomic_int_t menu_osk_open;

/* Publish a stable selection across the core and window threads. No
 * allocator, native call or core callback runs inside this section. */
#if defined(RETRO_ATOMIC_LOCK_FREE) && defined(RETRO_ATOMIC_HAS_PTR)
static retro_atomic_int_t transfer_busy;

static void transfer_lock(void)
{
   while (!retro_atomic_cas_int(&transfer_busy, 0, 1))
      retro_cpu_relax();
}

static void transfer_unlock(void)
{
   retro_atomic_store_release_int(&transfer_busy, 0);
}

#if defined(HAVE_RQR) && (defined(MENU_QR_SELECTION) || (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)))
#define CORE_NATIVE_DRAG
struct core_drag_source
{
   menu_qr_transfer_t view;
   retro_atomic_int_t refs;
   bool text;
};

static struct core_drag_source *drag_source;
static unsigned drag_serial;
static retro_atomic_int_t drag_ticket;

unsigned menu_core_drag_ticket(void)
{
   int ticket = retro_atomic_load_acquire_int(&drag_ticket);
   return ticket && !retro_atomic_load_acquire_int(&menu_drop_accept)
         ? (unsigned)ticket : 0;
}

const menu_qr_transfer_t *menu_core_drag_acquire(unsigned ticket, bool *text)
{
   struct core_drag_source *source;
   if (retro_atomic_load_acquire_int(&menu_drop_accept))
      return NULL;
   transfer_lock();
   source = ticket == drag_serial ? drag_source : NULL;
   if (source)
   {
      retro_atomic_inc_int(&source->refs);
      *text = source->text;
   }
   transfer_unlock();
   return source ? &source->view : NULL;
}

void menu_core_drag_release(const menu_qr_transfer_t *view)
{
   struct core_drag_source *source = (struct core_drag_source*)view;
   if (source && retro_atomic_fetch_sub_int(&source->refs, 1) == 1)
      free(source);
}

bool menu_core_drag_set(const struct retro_transfer *event)
{
   struct core_drag_source *old, *source = NULL;
   if (event)
   {
      bool text = event->format == RETRO_TRANSFER_TEXT;
      if (!event->data || event->size > 16u * 1024u * 1024u ||
            (text ? (event->size < 2 || memchr(event->data, 0, event->size) !=
                  (const char*)event->data + event->size - 1) :
             (event->format != RETRO_TRANSFER_IMAGE || event->size < 8 ||
                  memcmp(event->data, "\211PNG\r\n\032\n", 8))))
         return false;
      source = (struct core_drag_source*)malloc(sizeof(*source) + event->size);
      if (!source)
         return false;
      retro_atomic_int_init(&source->refs, 1);
      source->text = text;
      source->view.bytes = (const uint8_t*)(source + 1);
      source->view.length = (unsigned)event->size - (text ? 1 : 0);
      memcpy(source + 1, event->data, event->size);
   }
   transfer_lock();
   old = drag_source;
   drag_source = source;
   drag_serial = drag_serial == INT_MAX ? 1 : drag_serial + 1;
   retro_atomic_store_release_int(&drag_ticket, source ? (int)drag_serial : 0);
   transfer_unlock();
   if (old)
      menu_core_drag_release(&old->view);
   return true;
}
#endif
#endif

#ifndef CORE_NATIVE_DRAG
bool menu_core_drag_set(const struct retro_transfer *event)
{
   (void)event;
   return false;
}
#if defined(HAVE_RQR) && defined(MENU_QR_DRAG)
unsigned menu_core_drag_ticket(void) { return 0; }
const menu_qr_transfer_t *menu_core_drag_acquire(unsigned ticket, bool *text)
{
   (void)ticket;
   (void)text;
   return NULL;
}
void menu_core_drag_release(const menu_qr_transfer_t *view) { (void)view; }
#endif
#endif

/* Native events may arrive on the video thread. Only the runloop owns
 * the callback. Tag queued work with its registration to reject stale
 * events after an unload, including a clipboard read still in flight. */
#if defined(RETRO_ATOMIC_LOCK_FREE) && defined(RETRO_ATOMIC_HAS_PTR)
#include <retro_mpsc.h>

struct core_transfer_item
{
   retro_mpsc_node_t node;
   struct retro_transfer event;
   struct menu_file_drop *drop;
   int registration;
};

static retro_mpsc_t transfer_queue;
static retro_atomic_int_t transfer_registration;
static retro_atomic_int_t transfer_count;
static struct retro_transfer_callback transfer_cb;
#ifdef HAVE_CLIPBOARD_BINARY
static char transfer_mime[128];

static bool core_transfer_read_bytes(const char *data, size_t size, void *userdata)
{
   struct retro_transfer *event = (struct retro_transfer*)userdata;
   void *copy;
   if (!data || !size || size > 16u * 1024u * 1024u || !(copy = malloc(size)))
      return false;
   memcpy(copy, data, size);
   event->data = copy;
   event->size = size;
   event->format = RETRO_TRANSFER_BINARY;
   return true;
}
#endif


static int core_transfer_target(int action)
{
   int id = retro_atomic_load_acquire_int(&transfer_registration);
   return (id & action) && !retro_atomic_load_acquire_int(&menu_drop_accept)
         ? id : 0;
}

static void core_transfer_free(struct core_transfer_item *item)
{
   if (item->drop)
      menu_driver_drop_discard(item->drop);
   else if (item->event.action == RETRO_TRANSFER_PASTE)
      free((void*)item->event.data);
   free(item);
   retro_atomic_fetch_add_int(&transfer_count, -1);
}

static struct core_transfer_item *core_transfer_new(int id, unsigned action)
{
   struct core_transfer_item *item;
   if (retro_atomic_fetch_add_int(&transfer_count, 1) >= 8 ||
         !(item = (struct core_transfer_item*)calloc(1, sizeof(*item))))
   {
      retro_atomic_fetch_add_int(&transfer_count, -1);
      return NULL;
   }
   item->registration = id;
   item->event.action = action;
   item->event.x = item->event.y = -1;
   return item;
}

bool menu_core_transfer_register(const struct retro_transfer_callback *cb)
{
   retro_mpsc_node_t *node;
   int id = retro_atomic_load_acquire_int(&transfer_registration);
   if (cb && (!cb->callback || !cb->actions ||
         (cb->actions & ~(RETRO_TRANSFER_DROP | RETRO_TRANSFER_PASTE | RETRO_TRANSFER_COPY))))
      return false;
   /* Low three bits are subscriptions. Keep the generation on unregister. */
   id &= ~7;
   id = id > INT_MAX - 8 ? 0 : id + 8;
   retro_atomic_store_release_int(&transfer_registration, id);
#ifdef HAVE_CLIPBOARD_BINARY
   transfer_lock();
   transfer_mime[0] = 0;
   transfer_unlock();
#endif
   memset(&transfer_cb, 0, sizeof(transfer_cb));
   node = retro_mpsc_take_all(&transfer_queue);
   while (node)
   {
      retro_mpsc_node_t *next = node->next;
      core_transfer_free((struct core_transfer_item*)node);
      node = next;
   }
   if (cb)
   {
      transfer_cb = *cb;
      retro_atomic_store_release_int(&transfer_registration, id | cb->actions);
   }
   return true;
}

bool menu_core_transfer_mime(const char *mime)
{
#ifdef HAVE_CLIPBOARD_BINARY
   struct retro_transfer_callback cb = transfer_cb;
   size_t n = mime ? strlen(mime) : 0;
   if (!(cb.actions & (RETRO_TRANSFER_PASTE | RETRO_TRANSFER_COPY)) ||
         (mime && (n >= sizeof(transfer_mime) ||
         n <= 14 || strncmp(mime, "application/x-", 14) ||
         strspn(mime + 14, "abcdefghijklmnopqrstuvwxyz0123456789.+_-") != n - 14)))
      return false;
   /* Invalidate outstanding requests before changing their interpretation. */
   menu_core_transfer_register(&cb);
   if (mime)
   {
      transfer_lock();
      memcpy(transfer_mime, mime, n + 1);
      transfer_unlock();
   }
   return true;
#else
   (void)mime;
   return false;
#endif
}

static bool core_transfer_drop(struct menu_file_drop *drop, int id)
{
   struct core_transfer_item *item = core_transfer_new(id, RETRO_TRANSFER_DROP);
   if (!item)
      menu_driver_drop_discard(drop);
   else
   {
      struct retro_transfer *event = &item->event;
      item->drop = drop;
      event->x = drop->x;
      event->y = drop->y;
      event->data = drop->data;
      event->format = drop->image_size ? RETRO_TRANSFER_IMAGE :
            (drop->text || drop->url) ? RETRO_TRANSFER_TEXT : RETRO_TRANSFER_FILES;
      event->size = drop->image_size ? drop->image_size :
            drop->paths_size ? drop->paths_size : strlen(drop->data) + 1;
      retro_mpsc_push(&transfer_queue, &item->node);
   }
   /* Never turn queue pressure into a request to replace the core. */
   return true;
}

bool menu_core_transfer_shortcut(bool paste)
{
   unsigned action = paste ? RETRO_TRANSFER_PASTE : RETRO_TRANSFER_COPY;
   int id = core_transfer_target(action);
   struct core_transfer_item *item;
   if (!id)
      return false;
   if (!(item = core_transfer_new(id, action)))
      return true;
   if (paste)
   {
      struct retro_transfer *event = &item->event;
      char *files;
#ifdef HAVE_CLIPBOARD_BINARY
      char mime[sizeof(transfer_mime)];
      transfer_lock();
      memcpy(mime, transfer_mime, sizeof(mime));
      transfer_unlock();
      if (*mime && frontend_clipboard_read_binary(mime, core_transfer_read_bytes, event))
      {
         retro_mpsc_push(&transfer_queue, &item->node);
         return true;
      }
#endif
#ifdef HAVE_CLIPBOARD_FILE_LIST
      files = frontend_clipboard_get_files();
#else
      files = frontend_clipboard_get_file();
#endif
      if (files)
      {
#ifdef HAVE_CLIPBOARD_FILE_LIST
         char *p;
#endif
         event->data = files;
         event->size = strlen(files) + 1;
         event->format = RETRO_TRANSFER_FILES;
#ifdef HAVE_CLIPBOARD_FILE_LIST
         for (p = files; *p; p++)
            if (*p == '\n')
               *p = 0;
#endif
      }
      else if ((event->data = frontend_clipboard_get_text()) != NULL)
      {
         event->format = RETRO_TRANSFER_TEXT;
         event->size = strlen((const char*)event->data) + 1;
      }
      else
      {
         struct clipboard_image image = {0};
         if (!frontend_clipboard_get_image(&image))
         {
            core_transfer_free(item);
            return true;
         }
         event->format = image.has_alpha ? RETRO_TRANSFER_ARGB8888 : RETRO_TRANSFER_XRGB8888;
         event->data = image.pixels;
         event->width = image.width;
         event->height = image.height;
         event->size = (size_t)image.width * image.height * sizeof(uint32_t);
      }
   }
   retro_mpsc_push(&transfer_queue, &item->node);
   return true;
}

static void core_transfer_copy(const struct retro_transfer *event)
{
   if (!event->data || !event->size)
      return;
   if (event->format == RETRO_TRANSFER_TEXT &&
         !((const char*)event->data)[event->size - 1])
      frontend_clipboard_set_text((const char*)event->data);
#ifdef HAVE_CLIPBOARD_BINARY
   else if (event->format == RETRO_TRANSFER_BINARY && *transfer_mime &&
         event->size <= 16u * 1024u * 1024u)
      frontend_clipboard_set_binary(transfer_mime, event->data, event->size);
#endif
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
   else if (event->format == RETRO_TRANSFER_XRGB8888 && event->width &&
         event->height && event->width <= CLIPBOARD_MAX_PIXELS / event->height &&
         event->size == (size_t)event->width * event->height * sizeof(uint32_t))
   {
      struct texture_image image = {0};
      image.width = event->width;
      image.height = event->height;
      image.pixels = (uint32_t*)event->data;
      frontend_clipboard_set_image(&image);
   }
#endif
}

void menu_core_transfer_poll(void)
{
   retro_mpsc_node_t *node;
   if (retro_mpsc_empty(&transfer_queue))
      return;
   node = retro_mpsc_take_all(&transfer_queue);
   while (node)
   {
      struct core_transfer_item *item = (struct core_transfer_item*)node;
      struct retro_transfer event = item->event;
      node = node->next;
      if (item->registration == core_transfer_target(event.action))
      {
         transfer_cb.callback(&event);
         if (item->event.action == RETRO_TRANSFER_COPY &&
               item->registration == core_transfer_target(RETRO_TRANSFER_COPY))
            core_transfer_copy(&event);
      }
      core_transfer_free(item);
   }
}
#else
#define core_transfer_target(action) 0
#define core_transfer_drop(drop, id) false
bool menu_core_transfer_register(const struct retro_transfer_callback *cb)
{
   (void)cb;
   return false;
}
bool menu_core_transfer_shortcut(bool paste) { (void)paste; return false; }
void menu_core_transfer_poll(void) { }
bool menu_core_transfer_mime(const char *mime) { (void)mime; return false; }
#endif


/* Platform drop handlers can run on a different thread. Only the
 * packed RGB crosses threads, never a pointer into native text. */
#define PICKER_DROP_READY 1
#define PICKER_DROP_RGB   0x1000000
static retro_atomic_int_t picker_drop;
static bool picker_drop_screen;

void menu_picker_drop_begin(void)
{
   picker_drop_screen = true;
}

bool menu_driver_accepts_drop_text(void)
{
   return retro_atomic_load_acquire_int(&menu_osk_open) != 0
       || retro_atomic_load_acquire_int(&picker_drop) == PICKER_DROP_READY;
}

static void menu_picker_drop_poll(void)
{
   int state;
   if (!picker_drop_screen)
      return;
   state = retro_atomic_load_acquire_int(&picker_drop);
   picker_drop_screen = menu_picker_active();
   if (!picker_drop_screen || color_grid.draft || picker_tracks.row
         || menu_input_dialog_get_display_kb())
   {
      if (state)
         retro_atomic_store_release_int(&picker_drop, 0);
      return;
   }
   if (!state)
      retro_atomic_store_release_int(&picker_drop, PICKER_DROP_READY);
   else if ((state & PICKER_DROP_RGB)
         && retro_atomic_cas_int(&picker_drop, state, PICKER_DROP_READY))
   {
      menu_picker_stage_rgb((unsigned)state);
      settings_redraw = true;
   }
}

bool menu_drop_hits_thumbnail(const struct menu_file_drop *drop,
      gfx_thumbnail_t *thumb, float x, float y, unsigned box,
      enum gfx_thumbnail_alignment alignment)
{
   float dw, dh;
   if (thumb->status == GFX_THUMBNAIL_STATUS_MISSING)
      return drop->x >= x && drop->x < x + VIDEO_SCALE_W(box)
            && drop->y >= y && drop->y < y + VIDEO_SCALE_H(box);
   if (!box || thumb->status != GFX_THUMBNAIL_STATUS_AVAILABLE || thumb->alpha <= 0.0f)
      return false;
   gfx_thumbnail_get_draw_dimensions(thumb, box, 1.0f, &dw, &dh);
   x += (VIDEO_SCALE_W(box) - dw) * 0.5f;
   if (alignment == GFX_THUMBNAIL_ALIGN_CENTRE)
      y += (VIDEO_SCALE_H(box) - dh) * 0.5f;
   else if (alignment == GFX_THUMBNAIL_ALIGN_BOTTOM)
      y += VIDEO_SCALE_H(box) - dh;
   return drop->x >= x && drop->x < x + dw && drop->y >= y && drop->y < y + dh;
}

#if defined(HAVE_RPNG) || defined(HAVE_IMAGEVIEWER) || defined(HAVE_NETWORKING) || defined(HAVE_RQR)
static enum image_type_enum menu_drop_image_type(const char *src, size_t len)
{
   if (len >= 8 && !memcmp(src, "\x89PNG\r\n\x1a\n", 8))
      return IMAGE_TYPE_PNG;
   if (len >= 3 && !memcmp(src, "\xff\xd8\xff", 3))
      return IMAGE_TYPE_JPEG;
   if (len >= 12 && !memcmp(src, "RIFF", 4) && !memcmp(src + 8, "WEBP", 4))
      return IMAGE_TYPE_WEBP;
   if (len >= 14 && !memcmp(src, "BM", 2))
      return IMAGE_TYPE_BMP;
   if (len >= 6 && (!memcmp(src, "GIF89a", 6) || !memcmp(src, "GIF87a", 6)))
      return IMAGE_TYPE_GIF;
   return IMAGE_TYPE_NONE;
}
#endif

#ifdef HAVE_RPNG
static bool menu_write_dropped_image(const char *dst, enum image_type_enum type,
      const void *bytes, size_t len)
{
   char temp[PATH_MAX_LENGTH];
   struct texture_image image = {0};
   image_texture_request_t request = {0};
   bool ok = false;

   if (len > 0 && image_texture_load_buffer_request(&image, type, bytes,
            (size_t)len, &request, NULL, NULL) && image.pixels)
   {
      fill_pathname_basedir(temp, dst, sizeof(temp));
      if (!path_is_directory(temp) && !path_mkdir(temp))
         goto end;
      if (type == IMAGE_TYPE_PNG)
         ok = filestream_write_file_atomic(dst, bytes, len);
      else if (filestream_atomic_temp_name(temp, sizeof(temp), dst))
      {
         ok = rpng_save_image_argb(temp, image.pixels, image.width,
               image.height, image.width * sizeof(uint32_t));
         ok = filestream_finish_atomic_temp(dst, temp, ok) == 0;
      }
   }
end:
   image_texture_free(&image);
   return ok;
}

/* Keep imported wallpaper beside the configuration so it survives restarts. */
static bool menu_wallpaper_destination(char *dst, size_t size)
{
   size_t used;
   if (path_is_empty(RARCH_PATH_CONFIG))
      return false;
   used = fill_pathname_basedir(dst, path_get(RARCH_PATH_CONFIG), size);
   return used < size && strlcpy(dst + used, "retroarch-imported-wallpaper.png",
         size - used) < size - used;
}

static void menu_wallpaper_failed(void)
{
   const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static bool menu_wallpaper_bytes(const void *bytes, size_t len)
{
   char dst[PATH_MAX_LENGTH];
   enum image_type_enum type = menu_drop_image_type((const char*)bytes, len);
   if (type == IMAGE_TYPE_NONE || !menu_wallpaper_destination(dst, sizeof(dst))
         || !menu_write_dropped_image(dst, type, bytes, len))
      return false;
   menu_apply_wallpaper_path(dst);
   return true;
}

#ifdef HAVE_NETWORKING
static retro_task_t *menu_wallpaper_download;

static void menu_wallpaper_downloaded(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   http_transfer_data_t *response = (http_transfer_data_t*)data;
   if (task == menu_wallpaper_download)
   {
      menu_wallpaper_download = NULL;
      if (string_is_equal((const char*)userdata, config_get_ptr()->paths.path_menu_wallpaper)
            && (error || !response || response->status < 200 || response->status >= 300
               || !response->data || !menu_wallpaper_bytes(response->data, response->len)))
         menu_wallpaper_failed();
   }
   free(userdata);
}
#endif

static bool menu_wallpaper_source(rarch_setting_t *setting, const char *source)
{
   void *bytes = NULL;
   int64_t len = 0;
   bool ok;
#ifdef HAVE_NETWORKING
   menu_wallpaper_download = NULL;
   if (menu_content_url(source, strlen(source)))
   {
      char *previous = strdup(config_get_ptr()->paths.path_menu_wallpaper);
      if (previous)
      {
         menu_wallpaper_download = (retro_task_t*)task_push_http_transfer(source,
               true, NULL, menu_wallpaper_downloaded, previous);
         if (!menu_wallpaper_download)
            free(previous);
      }
      return menu_wallpaper_download != NULL;
   }
#endif
   if (menu_path_setting_store(setting, source))
   {
      menu_path_setting_apply(setting);
      return true;
   }
   if (path_is_media_type(source) != RARCH_CONTENT_IMAGE
         || !filestream_read_file(source, &bytes, &len))
      return false;
   ok = len > 0 && menu_wallpaper_bytes(bytes, (size_t)len);
   free(bytes);
   return ok;
}

static bool menu_wallpaper_paste(rarch_setting_t *setting)
{
   char path[PATH_MAX_LENGTH];
   char *file = frontend_clipboard_get_file();
   bool ok = false;
   if (file)
   {
      if (menu_selected_path_setting() == setting)
         ok = menu_wallpaper_source(setting, file);
      free(file);
   }
   else
   {
      struct clipboard_image image = {0};
      if (frontend_clipboard_get_image(&image))
      {
         char temp[PATH_MAX_LENGTH];
         if (menu_selected_path_setting() == setting
               && menu_wallpaper_destination(path, sizeof(path))
               && filestream_atomic_temp_name(temp, sizeof(temp), path))
         {
            size_t i;
#ifdef HAVE_NETWORKING
            menu_wallpaper_download = NULL;
#endif
            for (i = 0; i < (size_t)image.width * image.height; i++)
               image.pixels[i] |= 0xff000000u;
            ok = rpng_save_image_argb(temp, image.pixels, image.width,
                  image.height, image.width * sizeof(uint32_t));
            ok = filestream_finish_atomic_temp(path, temp, ok) == 0;
            if (ok)
               menu_apply_wallpaper_path(path);
         }
         free(image.pixels);
      }
      else
      if (menu_driver_read_clipboard_path(path) && menu_selected_path_setting() == setting)
         ok = menu_wallpaper_source(setting, path);
   }
   if (!ok)
      menu_wallpaper_failed();
   return true;
}

#ifdef HAVE_NETWORKING
static void menu_thumbnail_url_loaded(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   http_transfer_data_t *response = (http_transfer_data_t*)data;
   struct menu_state *menu = menu_state_get_ptr();
   bool ok = false;
   if (!error && response && response->status >= 200 && response->status < 300
         && response->data && response->len && response->len <= 64u * 1024u * 1024u)
   {
      enum image_type_enum type = menu_drop_image_type(response->data, response->len);
      if (type != IMAGE_TYPE_NONE)
         ok = menu_write_dropped_image((const char*)userdata, type,
               response->data, response->len);
   }
   free(userdata);
   if (ok && (menu->flags & MENU_ST_FLAG_ALIVE) && menu->driver_ctx
         && menu->driver_ctx->refresh_thumbnail_image)
      menu->driver_ctx->refresh_thumbnail_image(menu->userdata,
            menu->selection_ptr, MENU_THUMBNAIL_REFRESH_CONTENT);
   if (!ok)
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
}
#endif
#endif

#ifdef HAVE_RPNG
static bool menu_thumbnail_write(const struct menu_file_drop *drop, const char *dst)
{
   enum image_type_enum type;
   const char *src;
   void *bytes = NULL;
   int64_t len = 0;
   bool ok;

   src = drop->data;
#ifdef HAVE_NETWORKING
   if (drop->url)
   {
      char *target = strdup(dst);
      if (!target || !task_push_http_transfer(src, true, NULL,
               menu_thumbnail_url_loaded, target))
         free(target);
      /* The completion callback refreshes the menu after the write. */
      return false;
   }
#endif
   if (drop->image_size)
   {
      len = drop->image_size;
      bytes = drop->data;
      type = menu_drop_image_type(src, drop->image_size);
      if (type == IMAGE_TYPE_NONE)
         return false;
   }
   else
   {
      type = image_texture_get_type(src);
      if (type == IMAGE_TYPE_NONE || type == IMAGE_TYPE_PDF || image_type_is_movie(type)
            || !filestream_read_file(src, &bytes, &len))
         return false;
   }
   ok = menu_write_dropped_image(dst, type, bytes, len);
   if (!drop->image_size)
      free(bytes);
   return ok;
}
#endif

bool menu_home_cover_replace(const struct menu_file_drop *drop, const char *dst)
{
#ifdef HAVE_RPNG
   char path[PATH_MAX_LENGTH];
   struct menu_file_drop source = {0};
   struct clipboard_image image = {0};
   char *file;
   if (drop)
      return drop->count == 1 && menu_thumbnail_write(drop, dst);

   file = frontend_clipboard_get_file();
   if (file)
   {
      bool ok;
      source.data = file;
      ok = menu_thumbnail_write(&source, dst);
      free(file);
      return ok;
   }
   if (frontend_clipboard_get_image(&image))
   {
      uint64_t len = 0;
      uint8_t *png = rpng_save_image_xrgb_string(image.pixels,
            image.width, image.height, false, &len);
      bool ok = png && len <= SIZE_MAX &&
            menu_write_dropped_image(dst, IMAGE_TYPE_PNG, png, (size_t)len);
      free(png);
      free(image.pixels);
      return ok;
   }
   if (!menu_driver_read_clipboard_path(path))
      return false;
#ifdef HAVE_NETWORKING
   if (string_starts_with_case_insensitive(path, "file://")
         && !menu_file_uri_path(path, path))
      return false;
   source.url = menu_content_url(path, strlen(path));
#endif
   source.data = path;
   return menu_thumbnail_write(&source, dst);
#else
   return false;
#endif
}

/* Only a repository artwork path may be replaced. A driver's preview
 * may also display the content itself, a savestate or a camera frame. */
bool menu_thumbnail_replace(const struct menu_file_drop *drop, const char *shown,
      const gfx_thumbnail_path_data_t *entry)
{
#ifdef HAVE_RPNG
   const char *root = config_get_ptr()->paths.directory_thumbnails;
   char dst[PATH_MAX_LENGTH];
   const char *relative, *category, *end;
   size_t category_len;
   if (!shown || !*shown || !*root || drop->count != 1 || !entry
         || !entry->content_img[0] || strpbrk(entry->content_img, "/\\")
         || string_is_equal(shown, entry->content_path)
         || image_texture_get_type(entry->content_img) != IMAGE_TYPE_PNG)
      return false;
   {
      size_t used = fill_pathname_basedir(dst, shown, sizeof(dst));
      size_t n = strlen(root);
      if (used >= sizeof(dst) || strlcpy(dst + used, entry->content_img,
               sizeof(dst) - used) >= sizeof(dst) - used)
         return false;
      while (n && PATH_CHAR_IS_SLASH(root[n-1]))
         n--;
      if (strncmp(root, dst, n) || !PATH_CHAR_IS_SLASH(dst[n]))
         return false;
      relative = dst + n + 1;
   }
   category = strpbrk(relative, "/\\");
   if (!category || category == relative
         || (relative[0] == '.' && (category == relative + 1
               || (relative[1] == '.' && category == relative + 2))))
      return false;
   category++;
   end = strpbrk(category, "/\\");
   if (!end || !end[1] || strpbrk(end + 1, "/\\"))
      return false;
   category_len = end - category;
#define CATEGORY_IS(str) (category_len == STRLEN_CONST(str) && !memcmp(category, str, category_len))
   if (!CATEGORY_IS("Named_Boxarts") && !CATEGORY_IS("Named_Snaps")
         && !CATEGORY_IS("Named_Titles"))
      return false;
#undef CATEGORY_IS
   return menu_thumbnail_write(drop, dst);
#else
   return false;
#endif
}

static struct menu_file_drop *menu_drop_alloc(size_t bytes, int x, int y)
{
   struct menu_file_drop *drop;
   if (bytes > SIZE_MAX - sizeof(*drop))
      return NULL;
   drop = (struct menu_file_drop*)malloc(sizeof(*drop) + bytes);
   if (!drop)
      return NULL;
   memset(drop, 0, sizeof(*drop));
   drop->transfer_id = core_transfer_target(RETRO_TRANSFER_DROP);
   if (bytes)
   {
      drop->data = (char*)(drop + 1);
      drop->data[bytes - 1] = '\0';
      drop->count = 1;
   }
#ifdef HAVE_RQR
   drop->qr = menu_qr_active();
#endif
   drop->x = x;
   drop->y = y;
   return drop;
}

struct menu_file_drop *menu_driver_drop_files_new(int x, int y)
{
   return menu_drop_alloc(0, x, y);
}

bool menu_driver_drop_add_path(struct menu_file_drop *drop, const char *path)
{
   /* Keep the first path at offset zero for existing drop handlers.
    * The overlay canvas can consume a bounded list of NUL-separated paths. */
#if defined(HAVE_OVERLAY) && defined(HAVE_RPNG)
   size_t limit = OVERLAY_IMPORT_MAX;
#else
   size_t limit = 1;
#endif
   if (drop->transfer_id)
      limit = 256;
   if (drop->count < limit)
   {
      size_t len = strlen(path) + 1;
      char *paths;
      if (len > PATH_MAX_LENGTH || drop->paths_size > SIZE_MAX - len)
         return false;
      paths = (char*)realloc(drop->data, drop->paths_size + len);
      if (!paths)
         return false;
      memcpy(paths + drop->paths_size, path, len);
      drop->data = paths;
      drop->paths_size += len;
   }
   drop->count++;
   return true;
}

void menu_driver_drop_discard(struct menu_file_drop *drop)
{
#ifdef HAVE_RQR
   if (drop && drop->release)
   {
      drop->release(drop);
      return;
   }
#endif
   if (drop && drop->data != (char*)(drop + 1))
      free(drop->data);
   free(drop);
}

bool menu_driver_drop_files(struct menu_file_drop *drop)
{
#ifdef RETRO_ATOMIC_HAS_PTR
   if (drop && drop->transfer_id && drop->count && drop->data)
      return core_transfer_drop(drop, drop->transfer_id);
   if (drop && drop->count && retro_atomic_load_acquire_int(&menu_drop_accept))
   {
      menu_driver_drop_discard((struct menu_file_drop*)
            retro_atomic_exchange_ptr(&menu_drop_pending, drop));
      return true;
   }
#endif
   menu_driver_drop_discard(drop);
   return false;
}

struct menu_file_drop *menu_driver_drop_image_new(size_t size, int x, int y,
      char **bytes)
{
   struct menu_file_drop *drop;
   if (!size || size == SIZE_MAX || !(drop = menu_drop_alloc(size + 1, x, y)))
      return NULL;
   drop->image_size = size;
   *bytes = drop->data;
   return drop;
}

bool menu_driver_drop_image(const void *data, size_t size, int x, int y)
{
   struct menu_file_drop *drop;
   char *bytes;
   if (!data || size > 64u * 1024u * 1024u || x < 0 || y < 0)
      return false;
   if (!(drop = menu_driver_drop_image_new(size, x, y, &bytes)))
      return false;
   memcpy(bytes, data, size);
   return menu_driver_drop_files(drop);
}

#if defined(HAVE_X11) || defined(HAVE_WAYLAND)
#ifdef HAVE_RQR
struct menu_selection_drop
{
   struct menu_file_drop drop;
   void (*release)(void *);
   retro_atomic_int_t busy;
};

static void menu_selection_release(struct menu_file_drop *drop)
{
   struct menu_selection_drop *slot = (struct menu_selection_drop*)drop;
   slot->release(drop->data);
   drop->data = NULL;
   retro_atomic_store_release_int(&slot->busy, 0);
}
#endif

bool menu_driver_drop_take(char *data, size_t size, bool text, int x, int y,
      void (*release)(void *))
{
   bool ok;
#ifdef HAVE_RQR
   if (menu_qr_active() && (!text || !retro_atomic_load_acquire_int(&menu_osk_open)))
   {
      /* One consuming, one queued, one replacing the queued item. */
      static struct menu_selection_drop slots[3];
      unsigned i;
      if (!data || !size || (text ? (size > 2953 || memchr(data, 0, size))
            : (size > 64u * 1024u * 1024u || x < 0 || y < 0)))
      {
         release(data);
         return false;
      }
      for (i = 0; i < ARRAY_SIZE(slots); i++)
      {
         struct menu_selection_drop *slot = &slots[i];
         struct menu_file_drop *drop = &slot->drop;
         if (!retro_atomic_cas_int(&slot->busy, 0, 1))
            continue;
         memset(drop, 0, sizeof(*drop));
         slot->release = release;
         drop->data = data;
         drop->count = 1;
         drop->x = x;
         drop->y = y;
         drop->qr = true;
         drop->text = text;
         drop->image_size = text ? 0 : size;
         drop->release = menu_selection_release;
         return menu_driver_drop_files(drop);
      }
   }
#endif
   /* Other menu consumers retain their existing copy and path rules. */
   ok = text ? menu_driver_drop_text(data, size, x, y)
             : menu_driver_drop_image(data, size, x, y);
   release(data);
   return ok;
}
#endif

bool menu_driver_drop_text(const char *text, size_t len, int x, int y)
{
   struct menu_file_drop *list;
   bool osk = retro_atomic_load_acquire_int(&menu_osk_open) != 0;
   int id = core_transfer_target(RETRO_TRANSFER_DROP);
   if (id)
   {
      if (!text || !len || len == SIZE_MAX || memchr(text, 0, len) ||
            !(list = menu_drop_alloc(len + 1, x, y)))
         return false;
      memcpy(list->data, text, len);
      list->transfer_id = id;
      list->text = true;
      return menu_driver_drop_files(list);
   }
#ifdef HAVE_RQR
   if (menu_qr_active() && !osk)
   {
      /* Native text expires on return. Keep the existing single queue
       * allocation across threads; never interpret this text as a URL. */
      if (!len || len > 2953 || memchr(text, 0, len) ||
            !(list = menu_drop_alloc(len+1, x, y)))
         return false;
      memcpy(list->data, text, len);
      list->qr = true;
      list->text = true;
      return menu_driver_drop_files(list);
   }
#endif
   if (!len)
      return false;
#ifdef HAVE_NETWORKING
#ifdef VFS_HAVE_MTP
   if (!osk && len < PATH_MAX_LENGTH)
   {
      char input[PATH_MAX_LENGTH], path[PATH_MAX_LENGTH];
      if (menu_clipboard_path(text, len, input) && vfs_mtp_shell_path(path, sizeof(path), input))
      {
         list = menu_driver_drop_files_new(x, y);
         if (!list)
            return false;
         if (!menu_driver_drop_add_path(list, path))
         {
            menu_driver_drop_discard(list);
            return false;
         }
         return menu_driver_drop_files(list);
      }
   }
#endif
   if (!osk && (menu_content_url(text, len)
         || (len >= STRLEN_CONST("file://") && string_starts_with_case_insensitive(text, "file://"))))
   {
      while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
         len--;
      if (memchr(text, 0, len) || memchr(text, '\r', len) || memchr(text, '\n', len))
         return false;
   }
   else
#endif
   if (!osk)
   {
      unsigned rgb;
      if (retro_atomic_load_acquire_int(&picker_drop) != PICKER_DROP_READY
            || !menu_picker_parse_hex(text, len, &rgb))
         return false;
      return retro_atomic_cas_int(&picker_drop, PICKER_DROP_READY,
            PICKER_DROP_RGB | (int)rgb);
   }
   if (len == SIZE_MAX || !(list = menu_drop_alloc(len + 1, x, y)))
      return false;
   memcpy(list->data, text, len);
#ifdef HAVE_RQR
   list->qr = false;
#endif
   list->text = osk;
   list->url = !osk;
#ifdef HAVE_NETWORKING
   if (!osk && string_starts_with_case_insensitive(list->data, "file://"))
   {
      char *uri = list->data;
      if (!menu_file_uri_path(uri, uri))
      {
         menu_driver_drop_discard(list);
         return false;
      }
      list->url = false;
   }
#endif
   return menu_driver_drop_files(list);
}

bool menu_driver_drop_uri_list(char *list, int x, int y)
{
   struct menu_file_drop *files = menu_driver_drop_files_new(x, y);
   char *line                = list;

   if (!files)
      return false;

   while (line && *line)
   {
      char *next = strchr(line, '\n');
      if (next)
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';

      if (     *line != '#'
            && string_starts_with_size(line, "file://",
                  STRLEN_CONST("file://")))
      {
         /* Skip the authority, normally empty or "localhost". */
         char *path = strchr(line + STRLEN_CONST("file://"), '/');
         if (     path
               && string_percent_decode(path, strlen(path) + 1, path) > 0
               && !menu_driver_drop_add_path(files, path))
         {
            menu_driver_drop_discard(files);
            return false;
         }
      }
#ifdef HAVE_NETWORKING
      else if (!files->count && menu_content_url(line, strlen(line)))
      {
         bool queued = menu_driver_drop_text(line, strlen(line), x, y);
         menu_driver_drop_discard(files);
         return queued;
      }
#endif
      line = next;
   }
   return menu_driver_drop_files(files);
}

static void menu_driver_drop_accept(bool accept)
{
#ifdef HAVE_RQR
   menu_qr_enable(accept);
#endif
   if (!accept)
   {
      retro_atomic_store_release_int(&picker_drop, 0);
      menu_driver_state.external_image_row = 0;
#ifdef HAVE_NETWORKING
      menu_content_download = NULL;
#endif
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
      image_texture_free(&viewer_image);
#endif
   }
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_store_release_int(&menu_drop_accept, accept ? 1 : 0);
   if (!accept)
      menu_driver_drop_discard((struct menu_file_drop*)
            retro_atomic_exchange_ptr(&menu_drop_pending, NULL));
#endif
}

static bool menu_entries_append_internal(
      menu_rows_t *list,
      const char *path,
      char *owned_path,
      const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type,
      size_t directory_ptr,
      size_t entry_idx,
      rarch_setting_t *setting, bool share_binding, unsigned stem_len, unsigned badge);

bool menu_entries_append_playlist(menu_rows_t *list,
      const char *title, const char *content_path, size_t entry_idx)
{
   return menu_entries_append_internal(list, title, NULL, content_path,
         MENU_ENUM_LABEL_PLAYLIST_ENTRY, FILE_TYPE_RPL_ENTRY, 0, entry_idx,
         NULL, true, 0, 0);
}

bool menu_entries_append_option(menu_rows_t *list,
      const char *path, const char *label, unsigned type,
      size_t directory_ptr, size_t entry_idx, bool selected)
{
   return menu_entries_append_internal(list, path, NULL, label,
         MENU_ENUM_LABEL_NO_ITEMS, type, directory_ptr, entry_idx, NULL, !selected, 0, 0);
}

bool menu_entries_append(
      menu_rows_t *list,
      const char *path,
      const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type,
      size_t directory_ptr,
      size_t entry_idx,
      rarch_setting_t *setting)
{
   if (list == &drive_scan)
      return menu_rows_append(list, path, label, type, 0, (size_t)enum_idx);
   return menu_entries_append_internal(list, path, NULL, label, enum_idx,
         type, directory_ptr, entry_idx, setting, false, 0, 0);
}

/* Only a canonical name lookup can be reused by Settings search:
 * a row passed directly by a caller may share another row's name. */
bool menu_entries_append_named_setting(menu_rows_t *list, const char *path,
      const char *name, unsigned type, rarch_setting_t *resolved)
{
   if (!resolved)
   {
      resolved = menu_setting_find(name);
      if (list == &settings_scan)
      {
         if (!resolved || !menu_rows_append(list, NULL, NULL, type, 0, MSG_UNKNOWN))
            return false;
         list->list[list->size - 1].userdata = resolved;
         return true;
      }
   }
   /* Keep the port ID for analog meters and sublabels. */
   if (resolved && menu_setting_is_player_analog((enum msg_hash_enums)resolved->enum_idx))
      return menu_entries_append(list, path, name, (enum msg_hash_enums)resolved->enum_idx,
            type, 0, 0, resolved);
   return menu_entries_append(list, path, name, MSG_UNKNOWN, type, 0, 0, resolved);
}

unsigned menu_entries_append_action(menu_rows_t *list,
      enum msg_hash_enums value, const char *label, enum msg_hash_enums id)
{
   return menu_entries_append_internal(list, msg_hash_to_str(value), NULL,
         label, id, MENU_SETTING_ACTION, 0, 0, NULL, false, 0, 0);
}

unsigned menu_entries_append_info(menu_rows_t *list, const char *path,
      enum msg_hash_enums id, size_t entry_idx)
{
   return menu_entries_append_internal(list, path, NULL, "", id,
         MENU_SETTINGS_CORE_INFO_NONE, 0, entry_idx, NULL, false, 0, 0);
}

/* Keep the option ID separate from its row. Skipped options and failed
 * appends can leave the two at different indices. */
static unsigned menu_entries_append_dropdown_path(menu_rows_t *list,
      const char *path, const char *label, enum msg_hash_enums id,
      unsigned type, size_t directory_ptr, size_t entry_idx, bool selected, char *stored)
{
   if (!menu_entries_append_internal(list, path, stored, label,
            id, type, directory_ptr, entry_idx, NULL, !selected, 0, 0))
      return 0;

   if (selected)
   {
      size_t index = list->size - 1;
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
            list->list[index].actiondata;
      if (cbs)
         cbs->checked = true;
      menu_driver_state.selection_ptr = index;
   }
   return 1;
}

unsigned menu_entries_append_dropdown(menu_rows_t *list,
      const char *path, const char *label, enum msg_hash_enums id,
      unsigned type, size_t directory_ptr, size_t entry_idx, bool selected)
{
   return menu_entries_append_dropdown_path(list, path, label, id, type, directory_ptr,
         entry_idx, selected, NULL);
}

unsigned menu_entries_append_dropdown_stored(menu_rows_t *list,
      char *path, const char *label, enum msg_hash_enums id,
      unsigned type, size_t directory_ptr, size_t entry_idx, bool selected)
{
   return menu_entries_append_dropdown_path(list, path, label, id, type, directory_ptr,
         entry_idx, selected, path);
}

bool menu_entries_append_file(menu_rows_t *list, const char *path,
      char *owned_path, enum msg_hash_enums id, unsigned type, bool share,
      unsigned stem_len, unsigned badge)
{
   return menu_entries_append_internal(list, path, owned_path, "", id,
         type, 0, 0, NULL, share, stem_len, badge);
}

bool menu_entries_append_owned(
      menu_rows_t *list,
      char *path,
      const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type,
      size_t directory_ptr,
      size_t entry_idx,
      rarch_setting_t *setting)
{
   return menu_entries_append_internal(list, path, path, label, enum_idx,
         type, directory_ptr, entry_idx, setting, false, 0, 0);
}

static bool menu_entries_append_internal(
      menu_rows_t *list,
      const char *path,
      char *owned_path,
      const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type,
      size_t directory_ptr,
      size_t entry_idx,
      rarch_setting_t *setting, bool share_binding, unsigned stem_len, unsigned badge)
{
   menu_ctx_list_t list_info;
   menu_file_list_cbs_t *shared = NULL;
   size_t idx;
   const char *menu_path       = NULL;
   menu_file_list_cbs_t *cbs   = NULL;
   struct menu_state  *menu_st = &menu_driver_state;
   const menu_rows_t *mlist    = MENU_LIST_GET(menu_st->entries.list, 0);

   if (!list || !label)
      return false;

   if (list->quick_sort_scan)
   {
      if (owned_path)
         return menu_rows_append_owned(list, owned_path, label, type, 0, (size_t)enum_idx);
      return menu_rows_append(list, path, label, type, 0, (size_t)enum_idx);
   }

   if (list == &settings_scan)
   {
      /* The search scan consumes only type, enum and (for unnamed
       * enum slots) the lookup label. Honor owned-path transfers. */
      const char *scan_label = enum_idx == MSG_UNKNOWN ? label : NULL;
      if (enum_idx == MSG_UNKNOWN && !setting)
         return false;
      if (owned_path)
         return menu_rows_append_owned(list, owned_path, scan_label, type,
               0, (size_t)enum_idx);
      if (!menu_rows_append(list, NULL, scan_label, type, 0, (size_t)enum_idx))
         return false;
      if (enum_idx != MSG_UNKNOWN)
         list->list[list->size - 1].userdata = menu_setting_cached_enum(enum_idx);
      return true;
   }

   if (share_binding)
      shared = menu_cbs_shared_row(menu_st, mlist, list, label, enum_idx, type, stem_len, badge);
   if (!shared && !(cbs = menu_cbs_alloc()))
      return false;

   /* Bail out on a failed append rather than carrying on with
    * idx = list->size - 1, which underflows to SIZE_MAX when the
    * list is still empty. */
   if (!(owned_path
            ? menu_rows_append_owned(list, owned_path, label, type,
               directory_ptr, entry_idx)
            : menu_rows_append(list, path, label, type, directory_ptr,
               entry_idx)))
   {
      if (cbs)
         mempool_free(&menu_cbs_pool, cbs);
      return false;
   }

   if (mlist && mlist->size)
      menu_path          = mlist->list[mlist->size - 1].path;
   idx                   = list->size - 1;
   if (shared)
   {
      /* The next ordinary append can use the last binding snapshot. */
      if (menu_cbs_last.type != type || menu_cbs_last.bound.enum_idx != enum_idx
            || menu_cbs_last.bound.setting != shared->setting)
      {
         menu_cbs_last.type = type;
         menu_cbs_last.bound = *shared;
      }
      menu_cbs_last.idx = idx;
   }

   /* The menu path is handed to list_insert() by pointer rather than
    * copied.  It is the same string for every entry of a list, so the
    * strdup()/free() pair this replaces ran once per appended entry --
    * tens of thousands of times for a MAME or FBNeo playlist -- to
    * hand each driver a private copy none of them needed.
    *
    * Checked against all three hooks that take it: xmb_list_insert()
    * and ozone_list_insert() strdup() their own copy into the node,
    * materialui_list_insert() only compares and atoi()s it, and rgui
    * has no list_insert at all.  None of them appends to or frees a
    * menu list, so nothing can reallocate mlist->list underneath the
    * pointer while they hold it. */
   list_info.fullpath    = (menu_path && *menu_path) ? menu_path : NULL;
   list_info.list        = list;
   list_info.path        = path;
   list_info.label       = label;
   list_info.idx         = idx;
   list_info.entry_type  = type;

   if (  menu_st->driver_ctx &&
         menu_st->driver_ctx->list_insert)
      menu_st->driver_ctx->list_insert(
            menu_st->userdata,
            list_info.list,
            list_info.path,
            list_info.fullpath,
            list_info.label,
            list_info.idx,
            list_info.entry_type);

   menu_rows_free_actiondata(list, idx);

   /* The cbs comes from a pool, so it cannot be released with the bare
    * free() that menu_rows_free_actiondata() falls back to.  Installing
    * the destructor here rather than at each list's construction is
    * what makes that impossible to get wrong: any list that receives a
    * cbs learns how to release one in the same statement, including a
    * stack-local menu_rows_t that menu_displaylist_build_list() is
    * handed directly. */
   list->actiondata_free           = menu_entries_cbs_free;

   if (shared)
   {
      if (shared->file_unit)
         shared->file_refs++;
      else
         shared->data.binding_refs++;
      list->list[idx].actiondata = shared;
      return true;
   }

   cbs->enum_idx                   = enum_idx;
   cbs->checked                    = false;
   cbs->setting                    = setting;
   cbs->data.search                = NULL;

   if (!cbs->setting && enum_idx != MSG_UNKNOWN)
   {
      if (     enum_idx != MENU_ENUM_LABEL_NO_ITEMS
            && enum_idx != MENU_ENUM_LABEL_PLAYLIST_ENTRY
            && enum_idx != MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY
            && enum_idx != MENU_ENUM_LABEL_EXPLORE_ITEM
            && enum_idx != MENU_ENUM_LABEL_CONTENTLESS_CORE
            && enum_idx != MENU_ENUM_LABEL_RDB_ENTRY)
         cbs->setting                 = menu_setting_find_enum(enum_idx);
   }

   list->list[idx].actiondata      = cbs;
   menu_cbs_init(menu_st, menu_st->driver_ctx,
         list, cbs, path, label, type, idx);

   /* The upper nibble identifies the unit. Calendar dates and rounded
    * sizes both fit in the low 28 bits. */
   if (badge)
   {
      cbs->file_unit = badge >> 28;
      cbs->data.file_value = badge & 0x0fffffffu;
   }

   /* The row keeps its own path, playlist index or option value.
    * Checked options and rows with private data keep their own binding. */
   if (share_binding && (badge || !cbs->data.search) && !cbs->checked)
   {
      cbs->file_stem_len = stem_len;
      cbs->shared_binding = true;
      if (badge)
         cbs->file_refs = 1;
      else
         cbs->data.binding_refs = 1;
      if ((stem_len || menu_entry_is_filename(type)) && idx < UINT32_MAX
            && menu_cbs_last.list == list
            && menu_cbs_last.idx == idx && menu_cbs_last.state == MENU_CBS_CACHE_READY)
      {
         unsigned slot = menu_cbs_file_slot(type, stem_len);
         menu_cbs_last.stem_rows[slot] = (uint32_t)idx;
         menu_cbs_last.stem_valid |= 1u << slot;
      }
   }

   return true;
}

void menu_entries_prepend(menu_rows_t *list,
      const char *path, const char *label,
      enum msg_hash_enums enum_idx,
      unsigned type, size_t directory_ptr, size_t entry_idx)
{
   menu_ctx_list_t list_info;
   size_t idx                  = 0;
   const char *menu_path       = NULL;
   menu_file_list_cbs_t *cbs   = NULL;
   struct menu_state  *menu_st = &menu_driver_state;
   const menu_rows_t *mlist    = MENU_LIST_GET(menu_st->entries.list, 0);
   if (!list || !label)
      return;

   if (!(cbs = menu_cbs_alloc()))
      return;
   if (!menu_rows_insert(list, path, label, type, directory_ptr, entry_idx, 0))
   {
      mempool_free(&menu_cbs_pool, cbs);
      return;
   }
   if (mlist && mlist->size)
      menu_path          = mlist->list[mlist->size - 1].path;

   /* See menu_entries_append(): handed over by pointer, not copied. */
   list_info.fullpath    = (menu_path && *menu_path) ? menu_path : NULL;
   list_info.list        = list;
   list_info.path        = path;
   list_info.label       = label;
   list_info.idx         = idx;
   list_info.entry_type  = type;

   if (  menu_st->driver_ctx &&
         menu_st->driver_ctx->list_insert)
      menu_st->driver_ctx->list_insert(
            menu_st->userdata,
            list_info.list,
            list_info.path,
            list_info.fullpath,
            list_info.label,
            list_info.idx,
            list_info.entry_type);

   menu_rows_free_actiondata(list, idx);

   /* See the matching comment in menu_entries_append(). */
   list->actiondata_free           = menu_entries_cbs_free;
   cbs->enum_idx                   = enum_idx;
   cbs->checked                    = false;
   cbs->setting                    = menu_setting_find_enum((enum msg_hash_enums)cbs->enum_idx);
   cbs->data.search                = NULL;

   list->list[idx].actiondata      = cbs;

   menu_cbs_init(menu_st,
         menu_st->driver_ctx,
         list, cbs, path, label, type, idx);
}

void menu_entries_flush_stack(const char *needle, unsigned final_type)
{
   struct menu_state  *menu_st    = &menu_driver_state;
   menu_list_t *menu_list         = menu_st->entries.list;
   if (menu_list)
      menu_list_flush_stack(
            menu_st->driver_ctx,
            menu_st->userdata,
            menu_st,
            menu_list, 0, needle, final_type);
}

void menu_entries_pop_stack(size_t *ptr, size_t idx, bool animate)
{
   struct menu_state    *menu_st            = &menu_driver_state;
   const menu_ctx_driver_t *menu_driver_ctx = menu_st->driver_ctx;
   menu_list_t *menu_list                   = menu_st->entries.list;
   if (!menu_list)
      return;

   if (MENU_LIST_GET_STACK_SIZE(menu_list, idx) > 1)
   {
      if (animate)
      {
         if (menu_driver_ctx->list_cache)
            menu_driver_ctx->list_cache(menu_st->userdata,
                  MENU_LIST_PLAIN, 0);
      }
      menu_list_pop_stack(menu_driver_ctx,
            menu_st->userdata, menu_list, idx, ptr);

      if (animate)
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
}

bool menu_entries_clear(menu_rows_t *list)
{
   size_t i;
   struct menu_state    *menu_st  = &menu_driver_state;

   if (!list)
      return false;

   /* Clear all the menu lists. */
   if (menu_st->driver_ctx->list_clear)
      menu_st->driver_ctx->list_clear(list);

   menu_displaylist_filebrowser_capture(list);

   /* Menu callbacks own no row strings. Other destructors may
    * inspect earlier rows, so preserve their two-pass cleanup. */
   if (list->actiondata_free == menu_entries_cbs_free)
      menu_rows_clear_with_actiondata(list);
   else
   {
      for (i = 0; i < list->size; i++)
         menu_rows_free_actiondata(list, i);
      menu_rows_clear(list);
   }
   return true;
}

/* Function that gets called when we want to load in a
 * new menu wallpaper.
 */
unsigned menu_display_wallpaper_cap(void)
{
   const menu_ctx_driver_t *drv = menu_driver_state.driver_ctx;
   /* RGUI crops its wallpaper to its framebuffer from the image as it
    * is: it takes the image whole */
   if (drv && drv->ident && string_is_equal(drv->ident, "rgui"))
      return 0;
   return gfx_thumbnail_downscale_cap();
}

bool menu_display_submit_wallpaper_file(struct gfx_surface *s,
      const char *path, bool supports_rgba)
{
   image_texture_request_t req;
   struct texture_image img = {0};
   unsigned cap = menu_display_wallpaper_cap();
   if (!cap)
      return gfx_surface_submit_file(s, path, supports_rgba);
   if (!s || !path || !*path)
      return false;
   gfx_surface_image_request(&req, supports_rgba, GFX_SURFACE_REQ_COMPRESSED);
   if (!image_texture_load_request_sink(&img, path, &req, cap,
            &image_texture_downscale_sink))
      return false;
   /* The formats no decoder streams, reduced the ordinary way; one
    * already at its size is left as it is */
   image_texture_scale(&img, 0, cap);
   if (gfx_surface_take_image(s, &img))
      return true;
   image_texture_free(&img);
   return false;
}

void menu_display_handle_wallpaper_upload(
      retro_task_t *task,
      void *task_data,
      void *user_data, const char *err)
{
   menu_display_common_image_upload(
         (struct texture_image*)task_data,
         user_data,
         MENU_IMAGE_WALLPAPER);
}

static bool menu_driver_frame_wants_stats(const video_frame_info_t *info)
{
   return info->statistics_show && !info->statistics_hide_in_menu
         && info->stat_text_len;
}

/* Software menu drivers upload a texture that the video driver composites
 * after this callback. Defer foreground overlays until that step is done. */
bool menu_driver_frame_before_texture(bool menu_is_alive, video_frame_info_t *video_info)
{
   struct menu_state    *menu_st = &menu_driver_state;
   if (menu_is_alive && menu_st->driver_ctx->frame)
   {
      gfx_display_t *p_disp = disp_get_ptr();
      int startup, loading;
      p_disp->frame_time = video_info->frame_time;
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
      if (video_info->frame_mark)
      {
         retro_perf_tick_t mark = CPU_FEATURES_MARK();
         if (mark > video_info->frame_mark)
            p_disp->frame_time += CPU_FEATURES_MARK_TO_USEC(mark - video_info->frame_mark);
      }
#endif
      p_disp->media_shader_active = video_info->media_shader_active;
      if (!menu_st->driver_ctx->set_texture)
         menu_picker_tracks_clear();
      menu_st->driver_ctx->frame(menu_st->userdata, video_info);
      menu_tiles_button(video_info);
      if (menu_camera_full && menu_camera_thumb)
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         gfx_display_flush_batch(p_disp);
         if (video_st->current_video && video_st->current_video->set_viewport)
            video_st->current_video->set_viewport(video_st->data,
                  video_info->dims, true, false);
         menu_camera_preview_draw(menu_camera_thumb, video_info->userdata,
               video_info->dims, 0, 0, video_info->dims);
         gfx_display_flush_batch(p_disp);
         if (video_st->current_video && video_st->current_video->set_viewport)
            video_st->current_video->set_viewport(video_st->data,
                  video_info->dims, false, true);
      }
      /* Nothing the menu gathered may still be waiting when the frame
       * it belongs to is over */
      gfx_display_flush_batch(p_disp);
      loading = retro_atomic_load_acquire_int(&menu_movie_loading);
      startup = menu_driver_media_startup_token();
      if (startup || loading == 1)
      {
         static float black[16] = {
            0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f
         };
         video_driver_state_t *video_st = video_state_get_ptr();
         /* Menu drivers restore the content viewport before returning.
          * Cover the entire window, including pillar/letterbox areas. */
         if (video_st->current_video && video_st->current_video->set_viewport)
            video_st->current_video->set_viewport(video_st->data,
                  video_info->dims, true, false);
         gfx_display_draw_quad(p_disp, video_info->userdata,
               video_info->dims, 0, 0, video_info->dims,
               video_info->dims, black, NULL);
         if (loading == 1 || loading == startup)
         {
            static float cyan[16] = {
               0,1,1,1, 0,1,1,1, 0,1,1,1, 0,1,1,1
            };
            unsigned w = VIDEO_SCALE_W(video_info->dims);
            unsigned h = VIDEO_SCALE_H(video_info->dims);
            unsigned phase = (unsigned)((cpu_features_get_time_usec() / 1000) % 1600);
            if (phase > 800)
               phase = 1600 - phase;
            gfx_display_draw_quad(p_disp, video_info->userdata, video_info->dims,
                  3 * w / 8 + phase * w / 4000, h / 2,
                  VIDEO_SCALE_PACK(w / 20 + 1, h / 160 + 1),
                  video_info->dims, cyan, NULL);
         }
         gfx_display_flush_batch(p_disp);
         if (video_st->current_video && video_st->current_video->set_viewport)
            video_st->current_video->set_viewport(video_st->data,
                  video_info->dims, false, true);
         gfx_display_stats_latch(p_disp);
         return false;
      }
      gfx_display_stats_latch(p_disp);
#ifdef HAVE_RQR
      if (menu_qr_active())
         return true;
#endif
      return menu_driver_frame_wants_stats(video_info);
   }
   return false;
}

void menu_driver_frame_after_texture(video_frame_info_t *video_info)
{
   if (menu_driver_frame_wants_stats(video_info))
      font_driver_render_msg(video_info->userdata,
            video_info->stat_text, video_info->stat_text_len,
            (const struct font_params*)&video_info->osd_stat_params, NULL);
#ifdef HAVE_RQR
   /* Keep the symbol and its quiet zone clear of menu and status text. */
   menu_qr_draw(video_info);
#endif
}

void menu_driver_frame(bool menu_is_alive, video_frame_info_t *video_info)
{
   if (menu_driver_frame_before_texture(menu_is_alive, video_info))
      menu_driver_frame_after_texture(video_info);
}

/* Teardown function for the menu driver. */
void menu_driver_destroy(
      struct menu_state *menu_st)
{
#ifdef HAVE_REMOTE_RETROPAD
   menu_pad_stop_sensors();
   free(pad_preview.mask);
   pad_preview.mask = NULL;
   pad_preview.visible = pad_preview.testing = false;
   pad_preview.pointer_pressed = false;
#endif
#ifdef HAVE_OVERLAY
   overlay_canvas_free();
#ifdef HAVE_GFX_WIDGETS
   media_edit_free();
   retro_atomic_store_release_int(&widget_anchor, 0);
#endif
   menu_st->overlay_reload_pending = false;
#endif
   color_grid.draft = NULL;
   color_grid.closing = false;
   picker_tracks.row = 0;
   picker_tracks.sliding = picker_tracks.released = false;
   menu_picker_tracks_clear();
   menu_pointer_outside_press = false;
   if (!task_content_load_pending() || (menu_driver_media_startup_token() & 1))
      menu_driver_media_open(NULL);
   menu_st->flags &= ~(MENU_ST_FLAG_PENDING_QUICK_MENU
                     | MENU_ST_FLAG_PREVENT_POPULATE
                     | MENU_ST_FLAG_DATA_OWN
                     | MENU_ST_FLAG_ALIVE);
   menu_st->driver_ctx                  = NULL;
   menu_st->userdata                    = NULL;
   input_driver_hold_clear();
}

void menu_input_get_pointer_state(menu_input_pointer_t *copy_target)
{
   struct menu_state    *menu_st  = &menu_driver_state;
   menu_input_t       *menu_input = &menu_st->input_state;

   /* Copy parameters from global menu_input_state
    * (i.e. don't pass by reference)
    * This is a fast operation */
   if (copy_target)
      memcpy(copy_target, &menu_input->pointer, sizeof(menu_input_pointer_t));
}

/* Whether the menu is up, for code that has no other business with
 * the menu's state. */
bool menu_driver_alive(void)
{
   return (menu_driver_state.flags & MENU_ST_FLAG_ALIVE) != 0;
}

const char *menu_input_dialog_get_buffer(void)
{
   struct menu_state    *menu_st  = &menu_driver_state;
   if (!(*menu_st->input_dialog_keyboard_buffer))
      return "";
   return *menu_st->input_dialog_keyboard_buffer;
}

/* This callback gets triggered by the keyboard whenever
 * we press or release a keyboard key. When a keyboard
 * key is being pressed down, 'down' will be true. If it
 * is being released, 'down' will be false.
 */
static void menu_input_key_event(bool down, unsigned keycode,
      uint32_t character, uint16_t mod)
{
   struct menu_state *menu_st  = &menu_driver_state;
   enum retro_key          key = (enum retro_key)keycode;

   if (key == RETROK_UNKNOWN)
   {
      unsigned i;

      for (i = 0; i < RETROK_LAST; i++)
         menu_st->kb_key_state[i] =
            (menu_st->kb_key_state[(enum retro_key)i] & 1) << 1;
   }
   else
      menu_st->kb_key_state[key]  =
         ((menu_st->kb_key_state[key] & 1) << 1) | down;
}

void menu_input_dialog_end(void)
{
   struct menu_state *menu_st                 = &menu_driver_state;
   retro_atomic_store_release_int(&menu_osk_open, 0);
   menu_st->input_dialog_kb_idx               = 0;
   menu_st->input_dialog_kb_text_type         = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   menu_st->flags                            &= ~MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
   menu_st->input_dialog_kb_label_setting[0]  = '\0';

   /* Avoid triggering states on pressing return. */
   /* Held back until everything held now is let go. */
   input_driver_hold_held_input_late();

#ifdef HAVE_COCOATOUCH
   /* Dismiss iOS/tvOS native keyboard if it's currently open */
   if (ios_keyboard_active())
      ios_keyboard_end();
#endif
#ifdef ANDROID
   /* Dismiss the Android system keyboard if it's currently open */
   if (android_keyboard_active())
      android_keyboard_end();
#endif
}

#if defined(_MSC_VER)
static const char * msvc_vercode_to_str(const unsigned vercode)
{
   switch (vercode)
   {
      case 1200:
         return " msvc6";
      case 1300:
         return " msvc2002";
      case 1310:
         return " msvc2003";
      case 1400:
         return " msvc2005";
      case 1500:
         return " msvc2008";
      case 1600:
         return " msvc2010";
      case 1700:
         return " msvc2012";
      case 1800:
         return " msvc2013";
      case 1900:
         return " msvc2015";
      default:
         if (vercode >= 1910 && vercode < 1920)
            return " msvc2017";
         else if (vercode >= 1920 && vercode < 1930)
            return " msvc2019";
         else if (vercode >= 1930 && vercode < 1950)
            return " msvc2022";
         else if (vercode >= 1950)
            return " msvc2026";
         break;
   }

   return "";
}
#endif

/* Sets 's' to the name of the current core
 * (shown at the top of the UI). */
void menu_entries_get_core_title(char *s, size_t len)
{
   /* A content load in flight swaps the core under the menu over
    * several frames - the next core's library opened, the old one
    * closed, the next one brought up: the title stays what it was
    * until the load is through, and changes once. */
   static char held[NAME_MAX_LENGTH + 64];
   struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;
   const char *core_name             =
       (sysinfo && (sysinfo->library_name && *sysinfo->library_name))
      ? sysinfo->library_name
      : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE);
   const char *core_version          =
      (sysinfo && sysinfo->library_version)
      ? sysinfo->library_version
      : "";
   size_t _len;

   if (runloop_is_content_switching() && *held)
   {
      strlcpy(s, held, len);
      return;
   }

   _len  = strlcpy(s, PACKAGE_VERSION, len);
#if defined(_MSC_VER)
   _len += strlcpy(s + _len, msvc_vercode_to_str(_MSC_VER), len - _len);
#endif
   _len += strlcpy_lit(s + _len, " - ",     len - _len);
   _len += strlcpy(s + _len, core_name, len - _len);
   if (core_version && *core_version)
   {
      _len += strlcpy_lit(s + _len, " (", len - _len);
      _len += strlcpy(s + _len, core_version, len - _len);
      strlcpy_lit(s + _len, ")", len - _len);
   }
   strlcpy(held, s, sizeof(held));
}

static bool menu_driver_init_internal(
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      settings_t *settings,
      bool video_is_threaded)
{
   if (menu_st->driver_ctx)
   {
      p_disp->scale_policy = NULL;

      if (menu_st->driver_ctx->init)
      {
         menu_st->driver_data               = (menu_handle_t*)
            menu_st->driver_ctx->init(&menu_st->userdata,
                  video_is_threaded);
         /* init returns NULL on failure; the check below handles it. */
         if (menu_st->driver_data)
         {
            menu_st->driver_data->userdata   = menu_st->userdata;
            menu_st->driver_data->driver_ctx = menu_st->driver_ctx;
         }
      }
   }

   if (!menu_st->driver_data || !rarch_menu_init(
            menu_st,
            &menu_st->dialog_st,
            menu_st->driver_ctx,
            &menu_st->input_state,
            &menu_st->input_pointer_hw_state,
            settings))
      return false;

   gfx_display_init();

   /* TODO/FIXME - can we get rid of this? Is this needed? */
   configuration_set_string(settings,
         settings->arrays.menu_driver, menu_st->driver_ctx->ident);

   if (menu_st->driver_ctx->lists_init)
   {
      if (!menu_st->driver_ctx->lists_init(menu_st->driver_data))
         return false;
   }
   else
      generic_menu_init_list(menu_st, settings);

   /* Set startup page */
   if (settings->uints.menu_startup_page != MENU_STARTUP_PAGE_MAIN_MENU)
      menu_st->flags |= MENU_ST_FLAG_PENDING_STARTUP_PAGE;

   /* Initialise menu screensaver */
   menu_st->input_last_time_us    = cpu_features_get_time_usec();
   menu_st->flags                &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
   if (     menu_st->driver_ctx->environ_cb
         && (menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
               NULL, menu_st->userdata) == 0))
      menu_st->flags |=  MENU_ST_FLAG_SCREENSAVER_SUPPORTED;
   else
      menu_st->flags &= ~MENU_ST_FLAG_SCREENSAVER_SUPPORTED;

   return true;
}

bool menu_driver_init(bool video_is_threaded)
{
   gfx_display_t            *p_disp  = disp_get_ptr();
   settings_t             *settings  = config_get_ptr();
   struct menu_state       *menu_st  = &menu_driver_state;

   menu_icon_configure();
   command_event(CMD_EVENT_CORE_INFO_INIT, NULL);
   /* With a core up, its system info came from its own handle at
    * init; the probe would only reopen it and replay its
    * retro_set_environment. */
   if (!(runloop_state_get_ptr()->current_core.flags
            & RETRO_CORE_FLAG_SYMBOLS_INITED))
      command_event(CMD_EVENT_LOAD_CORE_PERSIST, NULL);

   if (     menu_st->driver_data
         || menu_driver_init_internal(
            menu_st, p_disp, settings,
            video_is_threaded))
   {
      if (menu_st->driver_ctx && menu_st->driver_ctx->context_reset)
      {
         menu_st->driver_ctx->context_reset(menu_st->userdata,
               video_is_threaded);
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_HLSL) || defined(HAVE_SLANG)
         /* Built-in media can use shaders without loading a content core. */
         if (!video_state_get_ptr()->menu_driver_shader)
            menu_shader_manager_init();
#endif
         return true;
      }
   }

   p_disp->scale_policy = NULL;

   return false;
}

void menu_driver_context_rebuild(void)
{
   struct menu_state *menu_st = &menu_driver_state;

   if (!menu_st->driver_ctx || !menu_st->userdata)
      return;

   if (menu_driver_media_startup_token() & 1)
      menu_driver_media_open(NULL);

   /* context_reset loads every texture into its slot without looking
    * at what the slot held, so on its own it leaks the set already
    * loaded. Release that set first, as on a video driver swap. */
   menu_tiles_reset();
#ifdef HAVE_CORE_GRID
   core_grid_reset();
#endif
   if (menu_st->driver_ctx->context_destroy)
      menu_st->driver_ctx->context_destroy(menu_st->userdata);
   menu_icon_configure();
   if (menu_st->driver_ctx->context_reset)
      menu_st->driver_ctx->context_reset(menu_st->userdata,
            video_driver_is_threaded());
}

bool menu_driver_has_playlist_actions(void)
{
   const char *ident = menu_driver_ident();
   return ident && (!strcmp(ident, "xmb") || !strcmp(ident, "ozone"));
}

bool menu_playlist_direct_launch(const settings_t *settings)
{
   return menu_driver_has_playlist_actions()
         ? !settings->uints.playlist_entry_action
         : settings->bools.input_menu_singleclick_playlists;
}

/* Follow the same native action list as Ozone Home. Never assume
 * Run is first (e.g. audio mixer actions), or even available. */
int menu_playlist_entry_action(void *userdata, size_t i, bool run)
{
   struct menu_state *st = menu_state_get_ptr();
   size_t depth = MENU_LIST_GET_STACK_SIZE(st->entries.list, 0);
   struct menu_row_view target;
   menu_rows_t *rows;
   int ret;
   /* Pointer views may contain only the formatted title. */
   MENU_ENTRY_INITIALIZE(target);
   target.path_buffer = st->iterate_path;
   target.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&target, 0, i, NULL, false);
   menu_entry_keep_label(&target, st->iterate_label);
   ret = generic_menu_entry_action(userdata, &target, i, MENU_ACTION_OK);
   if (!run || ret || !st->entries.list ||
         MENU_LIST_GET_STACK_SIZE(st->entries.list, 0) != depth + 1)
      return ret;
   rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   for (i = 0; rows && i < rows->size; i++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)rows->list[i].actiondata;
      if (cbs && (cbs->enum_idx == MENU_ENUM_LABEL_RUN ||
                  cbs->enum_idx == MENU_ENUM_LABEL_RESUME_CONTENT))
      {
         st->selection_ptr = i;
         MENU_ENTRY_INITIALIZE(target);
         target.path_buffer = st->iterate_path;
         target.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
         menu_entry_get(&target, 0, i, NULL, false);
         menu_entry_keep_label(&target, st->iterate_label);
         return generic_menu_entry_action(userdata, &target, i, MENU_ACTION_OK);
      }
   }
   return ret;
}

const char *menu_driver_ident(void)
{
   struct menu_state    *menu_st  = &menu_driver_state;
   if (menu_st->driver_ctx && menu_st->driver_ctx->ident)
      return menu_st->driver_ctx->ident;
   return NULL;
}

const menu_ctx_driver_t *menu_driver_find_driver(
      settings_t *settings,
      const char *prefix,
      bool verbosity_enabled)
{
   int i = (int)driver_find_index("menu_driver",
         settings->arrays.menu_driver);

   if (i >= 0)
      return (const menu_ctx_driver_t*)menu_ctx_drivers[i];

   if (verbosity_enabled)
   {
      unsigned d;
      RARCH_WARN("Couldn't find any %s named \"%s\".\n", prefix,
            settings->arrays.menu_driver);
      RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
      for (d = 0; menu_ctx_drivers[d]; d++)
      {
         if (menu_ctx_drivers[d])
         {
            RARCH_LOG_OUTPUT("\t%s\n", menu_ctx_drivers[d]->ident);
         }
      }
      RARCH_WARN("Going to default to first %s...\n", prefix);
   }

   return (const menu_ctx_driver_t*)menu_ctx_drivers[0];
}

#ifdef USE_CUSTOM_BIND_KEYBOARD_CB
static bool menu_input_key_bind_custom_bind_keyboard_cb(
      void *data, unsigned code)
{
   settings_t     *settings         = config_get_ptr();
   struct menu_state *menu_st       = &menu_driver_state;
   struct menu_bind_state *binds    = &menu_st->input_binds;
   uint64_t input_bind_hold_us      = settings->uints.input_bind_hold    * 1000000;
   uint64_t input_bind_timeout_us   = settings->uints.input_bind_timeout * 1000000;
   uint64_t current_usec            = cpu_features_get_time_usec();

   /* Clear old mapping bit */
   input_keyboard_mapping_bits(0, RETRO_KEYBIND_KEY(&binds->buffer));

   /* Store key in bind */
   RETRO_KEYBIND_SET_KEY(&binds->buffer, (enum retro_key)code);

   /* Store new mapping bit */
   input_keyboard_mapping_bits(1, RETRO_KEYBIND_KEY(&binds->buffer));

   /* Write out the bind */
   *input_config_bind_edit(binds->out_user, binds->out_id) = binds->buffer;

   /* Next bind: asked for by its number, not found by stepping along
    * the user's row. */
   binds->begin++;
   binds->out_user                  = binds->user;
   binds->out_id                    = binds->begin - MENU_SETTINGS_BIND_BEGIN;
   binds->buffer                    = *input_config_bind(
         binds->out_user, binds->out_id);

   binds->timer_hold.timeout_us     = input_bind_hold_us;
   binds->timer_hold.current        = current_usec;
   binds->timer_hold.timeout_end    = current_usec + input_bind_hold_us;

   binds->timer_timeout.timeout_us  = input_bind_timeout_us;
   binds->timer_timeout.current     = current_usec;
   binds->timer_timeout.timeout_end = current_usec + input_bind_timeout_us;

   return (binds->begin <= binds->last);
}
#endif

void menu_input_plays_as_change(unsigned row, unsigned player)
{
   settings_t *settings       = config_get_ptr();
   struct menu_state *menu_st = &menu_driver_state;
   bool slot                  = row < MAX_INPUT_DEVICES;

   /* gone, or back, since the list was made: the list is made again */
   if (slot
         ? !input_config_get_device_name(row)
         : input_config_plays_as_entry_taken(row - MAX_INPUT_DEVICES))
   {
      menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
      menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return;
   }
   /* the same player: nothing is placed again */
   if (player == (slot
         ? input_config_plays_as_player(row)
         : input_config_plays_as_entry_player(row - MAX_INPUT_DEVICES)))
      return;

   if (slot)
   {
      if (!input_config_plays_as_set(row, player))
      {
         const char *msg = msg_hash_to_str(MSG_INPUT_PLAYS_AS_FULL);
         runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         return;
      }
      input_autoconfigure_reallocate_ports(row);
   }
   else
      input_config_plays_as_set_entry(row - MAX_INPUT_DEVICES, player);
   settings->flags |= SETTINGS_FLG_MODIFIED;
   /* the rows follow the controllers: the list is made again, with
    * the cursor kept on this one */
   if (menu_st->driver_data)
      menu_st->driver_data->plays_as_row = row + 1;
   menu_st->flags  &= ~MENU_ST_FLAG_PREVENT_POPULATE;
   menu_st->flags  |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

bool menu_input_key_bind_set_mode(
      enum menu_input_binds_ctl_state state, void *data)
{
   uint64_t current_usec;
   unsigned index_offset;
   rarch_setting_t  *setting           = (rarch_setting_t*)data;
   struct menu_state *menu_st          = &menu_driver_state;
   menu_handle_t       *menu           = menu_st->driver_data;
   menu_input_t *menu_input            = &menu_st->input_state;
   settings_t     *settings            = config_get_ptr();
   struct menu_bind_state *binds       = &menu_st->input_binds;
   uint64_t input_bind_hold_us         = settings->uints.input_bind_hold
      * 1000000;
   uint64_t input_bind_timeout_us      = settings->uints.input_bind_timeout
      * 1000000;

   if (!setting || !menu)
      return false;

   if (menu_input_key_bind_set_mode_common(menu_st,
            binds, state, setting, settings) == -1)
      return false;

   index_offset                        = setting->index_offset;
   binds->port                         = settings->uints.input_joypad_index[
      index_offset];
   /* a hotkey is bound from user 1's pad or a controller that fires
    * the hotkeys, which keeps the press as its own */
   binds->listen                       = (binds->out_id >= RARCH_FIRST_META_KEY)
      ? input_config_hotkey_listen_slots() : 0;
   binds->from                         = binds->port;
   binds->from_keys                    = false;

   /* neither what was held nor what was locked in the capture before */
   memset(binds->state, 0, sizeof(binds->state));
   memset(binds->axis_state, 0, sizeof(binds->axis_state));
   menu_input_key_bind_poll_bind_get_rested_axes(binds);
   menu_input_key_bind_poll_bind_state(binds->port, binds, false);

   current_usec                        = cpu_features_get_time_usec();

   binds->timer_hold   .timeout_us     = input_bind_hold_us;
   binds->timer_hold   .current        = current_usec;
   binds->timer_hold   .timeout_end    = current_usec + input_bind_hold_us;

   binds->timer_timeout.timeout_us     = input_bind_timeout_us;
   binds->timer_timeout.current        = current_usec;
   binds->timer_timeout.timeout_end    = current_usec + input_bind_timeout_us;

#ifdef USE_CUSTOM_BIND_KEYBOARD_CB
   input_driver_set_keyboard_press_cb(menu_input_key_bind_custom_bind_keyboard_cb, menu);
#endif

   /* While waiting for input, we have to block all hotkeys. */
   input_driver_set_keyboard_mapping_blocked(true);

   /* Wait until keys are released before starting bind timeout. */
   input_driver_set_wait_input_release(true);

   /* Upon triggering an input bind operation,
    * pointer input must be inhibited - otherwise
    * attempting to bind mouse buttons will cause
    * spurious menu actions */
   menu_input->select_inhibit         = true;
   menu_input->cancel_inhibit         = true;

   return true;
}

MENU_NOINLINE static bool menu_input_key_bind_iterate(
      settings_t *settings,
      menu_input_ctx_bind_t *bind,
      retro_time_t current_time)
{
   char heard[128];
   bool               timed_out   = false;
   struct menu_state *menu_st     = &menu_driver_state;
   struct menu_bind_state *_binds = &menu_st->input_binds;
   menu_input_t *menu_input       = &menu_st->input_state;
   uint64_t input_bind_hold_us    = settings->uints.input_bind_hold * 1000000;
   uint64_t input_bind_timeout_us = settings->uints.input_bind_timeout * 1000000;
   unsigned bind_id               = _binds->begin - MENU_SETTINGS_BIND_BEGIN;

   /* An ordered run has more than one target even on the last step. */
   if (_binds->order || _binds->begin != _binds->last)
      snprintf(heard, sizeof(heard), "  %u/%u", (unsigned)_binds->order + 1,
            (unsigned)ARRAY_SIZE(input_config_bind_order));
   else
      heard[0] = '\0';

   /* a hotkey says whose controllers it hears */
   if (bind_id >= RARCH_FIRST_META_KEY && bind_id < RARCH_BIND_LIST_END)
   {
      size_t _len = strlcpy(heard, "\n", sizeof(heard));
      snprintf(heard + _len, sizeof(heard) - _len,
            msg_hash_to_str(MSG_INPUT_BIND_LISTENING_PLAYER),
            input_config_user_player(input_config_hotkey_user()) + 1);
   }

   if (bind_id < RARCH_BIND_LIST_END && strlen(heard) + 2 < sizeof(heard))
   {
      size_t used = strlen(heard);
      heard[used++] = '\n';
      input_config_get_bind_string(settings, heard + used,
            input_config_bind(_binds->out_user, bind_id),
            input_config_get_bind_auto(_binds->out_user, bind_id),
            input_config_bind_names(_binds->out_user, bind_id),
            input_autoconf_bind_names(_binds->out_user, bind_id), true,
            sizeof(heard) - used);
   }
   snprintf(bind->s, bind->len,
         "%s..\n(%s %1.1f %s)\n \n%s%s\n \n",
         msg_hash_to_str(MSG_INPUT_BIND_PRESS),
         msg_hash_to_str(MSG_INPUT_BIND_TIMEOUT),
         ((float)_binds->timer_timeout.timeout_us / 1000000),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SECONDS),
         input_config_bind_map_get_desc(bind_id),
         heard);

   /* Tick main timers */
   _binds->timer_hold   .current    = current_time;
   _binds->timer_hold   .timeout_us = _binds->timer_hold   .timeout_end - current_time;

   _binds->timer_timeout.current    = current_time;
   _binds->timer_timeout.timeout_us = _binds->timer_timeout.timeout_end - current_time;

   if (_binds->timer_timeout.timeout_us <= 0)
   {
      input_driver_set_keyboard_mapping_blocked(false);
      /* Give up on first timeout */
      return true;
   }

   /* binds.begin is updated in keyboard_press callback. */
   if (_binds->begin > _binds->last)
   {
      /* Avoid new binds triggering things right away. */
      /* Held back until everything held now is let go. */
      input_driver_hold_held_input();

      /* We won't be getting any key events, so just cancel early. */
      if (timed_out)
      {
         input_driver_set_keyboard_press_cb(NULL, NULL);
         input_driver_set_keyboard_mapping_blocked(false);
      }

      return true;
   }

   {
      bool complete                         = false;
      bool skipped                          = _binds->skip;
      unsigned bind_index                   = _binds->begin - MENU_SETTINGS_BIND_BEGIN;
      const struct retro_keybind *old_binds = input_config_bind(_binds->out_user, bind_index);
      unsigned old_key                      = RETRO_KEYBIND_KEY(old_binds);

      input_driver_set_keyboard_mapping_blocked(false);

      _binds->from      = _binds->port;
      _binds->from_keys = false;
      menu_input_key_bind_poll_bind_state(_binds->port,
            _binds, timed_out);

      /* Wait until keys and buttons are released */
      if (input_driver_waiting_input_release())
      {
         if (input_bind_hold_us)
         {
            if (!menu_input_key_bind_poll_find_hold(
                  _binds, &(_binds->buffer)))
               input_driver_set_wait_input_release(false);
         }
         else
         {
            if (!menu_input_key_bind_poll_find_trigger(
                  _binds, &(_binds->buffer)))
               input_driver_set_wait_input_release(false);
         }

         if (!input_driver_waiting_input_release())
         {
            /* Reset timeout */
            _binds->timer_timeout.timeout_us  = input_bind_timeout_us;
            _binds->timer_timeout.current     = current_time;
            _binds->timer_timeout.timeout_end = current_time + input_bind_timeout_us;
         }
         else
            snprintf(bind->s, bind->len,
                  "%s..\n(%s %1.1f %s)\n \n--- %s ---%s\n \n",
                  msg_hash_to_str(MSG_INPUT_BIND_PRESS),
                  msg_hash_to_str(MSG_INPUT_BIND_TIMEOUT),
                  ((float)_binds->timer_timeout.timeout_us / 1000000),
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SECONDS),
                  msg_hash_to_str(MSG_INPUT_BIND_RELEASE),
                  heard
                  );
      }
      else if (input_bind_hold_us)
      {
         /* Keep resetting bind during the hold period,
          * or we'll potentially bind joystick and mouse, etc. */
         _binds->buffer                       = *input_config_bind(
               _binds->out_user, _binds->out_id);

         if (menu_input_key_bind_poll_find_hold(
               _binds, &_binds->buffer))
         {
            char hold_label[NAME_MAX_LENGTH];

            hold_label[0]                       = '\0';

            /* Inhibit timeout */
            _binds->timer_timeout.timeout_us  = input_bind_timeout_us;
            _binds->timer_timeout.current     = current_time;
            _binds->timer_timeout.timeout_end = current_time + input_bind_timeout_us;

            /* Run hold timer */
            _binds->timer_hold.current        = current_time;
            _binds->timer_hold.timeout_us     = _binds->timer_hold.timeout_end - current_time;

            /* Transient bind under capture: it lives on the stack and has
             * no entry in the label arrays, so it carries no labels. */
            input_config_get_bind_string(settings, hold_label,
                  &_binds->buffer, NULL, NULL, NULL, true,
                  sizeof(hold_label));

            snprintf(bind->s, bind->len,
                  "%s..\n(%s %1.1f %s)\n \n%s\n   %s%s",
                  msg_hash_to_str(MSG_INPUT_BIND_PRESS),
                  msg_hash_to_str(MSG_INPUT_BIND_HOLD),
                  ((float)_binds->timer_hold.timeout_us / 1000000),
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SECONDS),
                  input_config_bind_map_get_desc(bind_id),
                  hold_label,
                  heard);

#ifdef HAVE_REMOTE_RETROPAD
            strlcpy(pad_preview.hold, hold_label, sizeof(pad_preview.hold));
#endif
            /* Hold complete? */
            if (_binds->timer_hold.timeout_us <= 0)
               complete = true;
         }
         else
         {
            /* Reset hold countdown */
            _binds->timer_hold.timeout_us     = input_bind_hold_us;
            _binds->timer_hold.current        = current_time;
            _binds->timer_hold.timeout_end    = current_time + input_bind_hold_us;
         }
      }
      else if ((_binds->skip && !skipped)
            || menu_input_key_bind_poll_find_trigger(
               _binds, &(_binds->buffer)))
         complete = true;

      if (complete)
      {
         /* Always stop binding when not binding all */
         bool stop_binding                   = _binds->order == 0 && _binds->begin == _binds->last;

         /* Update bind */
         /* a sharing controller's press goes to its own bind, and that
          * of user 1's pad or the hotkey user's does where it has its
          * own for the hotkey; keys, mouse buttons and the rest go to
          * the set */
         if (     !_binds->skip
               && !_binds->from_keys
               && input_config_hotkey_bind_own(_binds->from,
                     _binds->out_id))
         {
            /* refused with the controller still connected only when
             * the list is full */
            if (     !input_config_plays_as_set_hotkey(_binds->from,
                        _binds->out_id, _binds->buffer.joykey,
                        _binds->buffer.joyaxis)
                  && input_config_get_device_name(_binds->from))
            {
               const char *msg = msg_hash_to_str(MSG_INPUT_PLAYS_AS_FULL);
               runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT,
                     MESSAGE_QUEUE_CATEGORY_WARNING);
            }
            settings->flags |= SETTINGS_FLG_MODIFIED;
         }
         else
            /* written where the bind is kept now, which is asked for
             * here: the write is counted as a change when it is made,
             * and no address is carried from the frame the capture
             * began in */
            *input_config_bind_edit(_binds->out_user, _binds->out_id)
                                             = _binds->buffer;

         /* Update keyboard mapping bits */
         if (RETRO_KEYBIND_KEY(&_binds->buffer))
         {
            input_keyboard_mapping_bits(0, old_key);
            input_keyboard_mapping_bits(1, RETRO_KEYBIND_KEY(&_binds->buffer));
         }

         /* Avoid new binds triggering things right away. */
         /* Held back until everything held now is let go. */
         input_driver_hold_held_input();

#ifdef HAVE_REMOTE_RETROPAD
         if (!_binds->skip && pad_preview.column && bind_id < RARCH_ANALOG_BIND_LIST_END)
         {
            pad_preview.accepted = pad_preview.focus;
            pad_preview.accepted_direction = pad_preview.direction;
            pad_preview.accepted_frames = 10;
            pad_preview.hold[0] = '\0';
         }
#endif
         /* Use human readable order instead; past the last, done */
         _binds->order++;
         if (     _binds->order > ARRAY_SIZE(input_config_bind_order) - 1
               || stop_binding)
         {
            input_driver_set_keyboard_press_cb(NULL, NULL);
            input_driver_set_keyboard_mapping_blocked(false);
            return true;
         }
         _binds->begin = MENU_SETTINGS_BIND_BEGIN
               + input_config_bind_order[_binds->order];

         input_driver_set_keyboard_mapping_blocked(false);
         input_driver_set_wait_input_release(true);

         /* Next bind */
         _binds->out_user                  = _binds->user;
         _binds->out_id                    =
            input_config_bind_order[_binds->order];
         _binds->buffer = *input_config_bind(
               _binds->out_user, _binds->out_id);
         _binds->timer_hold   .timeout_us  = input_bind_hold_us;
         _binds->timer_hold   .current     = current_time;
         _binds->timer_hold   .timeout_end = current_time + input_bind_hold_us;
         _binds->timer_timeout.timeout_us  = input_bind_timeout_us;
         _binds->timer_timeout.current     = current_time;
         _binds->timer_timeout.timeout_end = current_time + input_bind_timeout_us;
      }

   }

   /* Pointer input must be inhibited on each
    * frame that the bind operation is active -
    * otherwise attempting to bind mouse buttons
    * will cause spurious menu actions */
   menu_input->select_inhibit     = true;
   menu_input->cancel_inhibit     = true;

   /* Menu screensaver should be inhibited on each
    * frame that the bind operation is active */
   menu_st->input_last_time_us    = menu_st->current_time_us;

   return false;
}


/* input_osk_native_active() is true when a platform-native text-entry
 * panel currently owns the keyboard line.  The built-in on-screen
 * keyboard must not append in that case: both paths write into
 * the frontend's line of text, and input_driver_osk_press() calls
 * input_keyboard_line_append(), which can realloc the buffer out from
 * under state the native path is holding.  Every backend answers
 * through that one function; see input/input_osk.h. */

enum menu_input_dialog_kb_text_type menu_input_dialog_get_kb_text_type(void)
{
   return menu_driver_state.input_dialog_kb_text_type;
}

bool menu_input_dialog_get_display_kb(void)
{
   struct menu_state *menu_st     = &menu_driver_state;
#ifdef HAVE_LIBNX
   SwkbdConfig kbd;
   Result rc;
   /* Indicates that we are "typing" from the swkbd
    * result to RetroArch with repeated calls to input_keyboard_event
    * This prevents input_keyboard_event from calling back
    * menu_input_dialog_get_display_kb, looping indefinintely */
   static bool typing             = false;

   if (typing)
      return false;

   /* swkbd only works on "real" titles */
   if (     __nx_applet_type != AppletType_Application
         && __nx_applet_type != AppletType_SystemApplication)
      return ((menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY) > 0);

   if (!(menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY))
      return false;

   rc = swkbdCreate(&kbd, 0);

   if (R_SUCCEEDED(rc))
   {
      unsigned i;
      char buf[LIBNX_SWKBD_LIMIT] = {'\0'};
      swkbdConfigMakePresetDefault(&kbd);

      swkbdConfigSetGuideText(&kbd,
            input_driver_text_entry_label());

      rc = swkbdShow(&kbd, buf, sizeof(buf));

      swkbdClose(&kbd);

      /* The text goes to the line a run at a time, each run up to a
       * line end typed whole where it lies, and each line end as the
       * Return key. The byte after a run is a NUL while it is typed:
       * the last codepoint is read up to one. */
      buf[LIBNX_SWKBD_LIMIT - 1] = '\0';
      typing = true;
      for (i = 0; i < LIBNX_SWKBD_LIMIT; i++)
      {
         unsigned n = i;
         char end;

         /* In case a previous "Enter" press closed the keyboard */
         if (!(menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY))
            break;

         while (buf[n] != '\n' && buf[n] != '\0')
            n++;
         if (n > i)
         {
            end    = buf[n];
            buf[n] = '\0';
            input_driver_keyboard_line_type(&buf[i], n - i);
            buf[n] = end;
            i      = n;
         }
         input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
      }

      /* fail-safe */
      if (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY)
         input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);

      typing = false;
      libnx_apply_overclock();
      return false;
   }
   libnx_apply_overclock();
#endif /* HAVE_LIBNX */
   return ((menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY) > 0);
}

/* Menu action buttons that need to be processed on key up
 * when toggle combos are active */
static unsigned input_combo_type_onkeyup_lut[INPUT_COMBO_LAST] =
{
   /* INPUT_COMBO_NONE */               0,
   /* INPUT_COMBO_DOWN_Y_L_R */         (1 << RETRO_DEVICE_ID_JOYPAD_Y) | (1 << RETRO_DEVICE_ID_JOYPAD_L) | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_L3_R3 */              (1 << RETRO_DEVICE_ID_JOYPAD_L3) | (1 << RETRO_DEVICE_ID_JOYPAD_R3),
   /* INPUT_COMBO_L1_R1_START_SELECT */ (1 << RETRO_DEVICE_ID_JOYPAD_L) | (1 << RETRO_DEVICE_ID_JOYPAD_R) | (1 << RETRO_DEVICE_ID_JOYPAD_START) | (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_START_SELECT */       (1 << RETRO_DEVICE_ID_JOYPAD_START) | (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_L3_R */               (1 << RETRO_DEVICE_ID_JOYPAD_L3) | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_L_R */                (1 << RETRO_DEVICE_ID_JOYPAD_L) | (1 << RETRO_DEVICE_ID_JOYPAD_R),
   /* INPUT_COMBO_HOLD_START */         (1 << RETRO_DEVICE_ID_JOYPAD_START),
   /* INPUT_COMBO_HOLD_SELECT */        (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_DOWN_SELECT */        (1 << RETRO_DEVICE_ID_JOYPAD_SELECT),
   /* INPUT_COMBO_L2_R2 */              (1 << RETRO_DEVICE_ID_JOYPAD_L2) | (1 << RETRO_DEVICE_ID_JOYPAD_R2)
};

#define MENU_ACTION_RET(id, action) \
{ \
   if (onkeyup & (1 << id)) \
   { \
      if (BIT256_GET_PTR(p_input, id)) \
         keydown[id] = true; \
      else if (keydown[id]) \
      { \
         keydown[id] = false; \
         ret = action; \
      } \
   } \
   else \
   { \
      if (BIT256_GET_PTR(p_trigger_input, id)) \
         ret = action; \
   } \
} \


/* Set as the menu opens or a pointer press is dropped: menu_event()
 * starts its own button memory afresh. Without it, an OK still down
 * when the menu last closed (by its hotkey, say) is remembered as down,
 * and the menu opening later sees it let go - and an entry that acts on
 * release, Resume first of all, acts on the menu's first frame and
 * shuts it again. A dropped press would otherwise act as it lifts. */
static bool menu_event_starts_afresh;
static enum menu_pointer_type menu_press_device = MENU_POINTER_DISABLED;

/* Set as the menu opens, if it was not up: a press held then is dropped
 * as one held across a window change is */
static bool menu_event_opens;

/* A held direction, once Menu Scroll Delay (the user's) has passed:
 * the list moves 20 entries a second to start with - what the menu gave
 * at 60 Hz - and faster as the hold goes on, by real time and not by
 * frames; the steps it moves in are as fine as the display's frames
 * allow. Left, Right and the other buttons repeat 20 times a second.
 * MENU_REPEAT_INTERVAL_US is that repeat's period and the acceleration's
 * step. */
#define MENU_REPEAT_PER_SECOND  20
#define MENU_REPEAT_INTERVAL_US (1000000 / MENU_REPEAT_PER_SECOND)

static INLINE unsigned menu_button_id(enum menu_action action,
      const settings_t *settings)
{
   switch (action)
   {
      case MENU_ACTION_OK:
      case MENU_ACTION_CANCEL:
         return ((action == MENU_ACTION_OK) !=
               settings->bools.input_menu_swap_ok_cancel_buttons)
               ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      case MENU_ACTION_UP:
         return RETRO_DEVICE_ID_JOYPAD_UP;
      case MENU_ACTION_DOWN:
         return RETRO_DEVICE_ID_JOYPAD_DOWN;
      case MENU_ACTION_LEFT:
         return RETRO_DEVICE_ID_JOYPAD_LEFT;
      case MENU_ACTION_RIGHT:
         return RETRO_DEVICE_ID_JOYPAD_RIGHT;
      case MENU_ACTION_SEARCH:
         return RETRO_DEVICE_ID_JOYPAD_X;
      case MENU_ACTION_SCAN:
         return RETRO_DEVICE_ID_JOYPAD_Y;
      case MENU_ACTION_SCROLL_UP:
         return RETRO_DEVICE_ID_JOYPAD_L;
      case MENU_ACTION_SCROLL_DOWN:
         return RETRO_DEVICE_ID_JOYPAD_R;
      case MENU_ACTION_INFO:
         return RETRO_DEVICE_ID_JOYPAD_SELECT;
      case MENU_ACTION_START:
         return RETRO_DEVICE_ID_JOYPAD_START;
      default:
         return RARCH_FIRST_CUSTOM_BIND;
   }
}

static unsigned menu_button_name_family(const char *name)
{
   if (compat_strcasestr(name, "PlayStation") || compat_strcasestr(name, "DualShock")
         || compat_strcasestr(name, "DualSense") || compat_strcasestr(name, "PS4")
         || compat_strcasestr(name, "PS5"))
      return MENU_BUTTONS_PLAYSTATION;
   if (compat_strcasestr(name, "Nintendo") || compat_strcasestr(name, "Switch Pro")
         || compat_strcasestr(name, "Switch 2") || compat_strcasestr(name, "Switch2")
         || compat_strcasestr(name, "Joy-Con"))
      return MENU_BUTTONS_NINTENDO;
   if (compat_strcasestr(name, "Xbox") || compat_strcasestr(name, "XInput"))
      return MENU_BUTTONS_XBOX;
   return MENU_BUTTONS_AUTO;
}

/* Zero disables requests for menus without button textures. A renderer
 * may need the other set (e.g. in the binding editor). Keep the current
 * set visible while the input poll prepares the missing one. */
enum menu_button_texture_flags
{
   MENU_BUTTON_SHAPES = 1,
   MENU_BUTTON_LETTERS = 2,
   MENU_BUTTON_KEYS = 4,
   /* Requests stay set until context teardown. Only missing sets need work. */
   MENU_BUTTON_REQUEST_SHIFT = 3
};
static retro_atomic_int_t menu_button_textures = RETRO_ATOMIC_INT_INITIALIZER(0);

static INLINE int menu_button_texture_set(const struct menu_state *menu, int state)
{
   int active = menu_button_uses_keyboard(menu) ? MENU_BUTTON_KEYS
         : menu->legend_family == MENU_BUTTONS_PLAYSTATION
         ? MENU_BUTTON_SHAPES : MENU_BUTTON_LETTERS;
   return active | (state >> MENU_BUTTON_REQUEST_SHIFT);
}

static INLINE int menu_button_symbol_set(unsigned id)
{
   return id >= MENU_SYMBOL_KEY_SLASH ? MENU_BUTTON_KEYS
         : id >= MENU_SYMBOL_A ? MENU_BUTTON_LETTERS : MENU_BUTTON_SHAPES;
}

/* The name changes with Plays As, while the bind generation advances
 * every menu frame. Don't scan names on a bind edit. */
static void menu_button_update(struct menu_state *menu)
{
   unsigned pad = menu->legend_pad;
   unsigned generation = input_config_plays_as_generation();
   int state = retro_atomic_load_acquire_int(&menu_button_textures);
   if (menu->legend_profile != pad + 1
         || menu->legend_generation != generation)
   {
      menu->legend_profile    = pad + 1;
      menu->legend_generation = generation;
      menu->legend_family = menu_button_pad_family(pad);
   }
   if (state && (menu_button_texture_set(menu, state) & ~state))
      menu_button_textures_init();
}

unsigned menu_button_pad_family(unsigned pad)
{
   const char *name;
   const char *display;
   unsigned family = MENU_BUTTONS_AUTO;
   if (pad >= MAX_USERS)
      return family;
   switch (input_config_get_device_vid(pad))
   {
      case 0x054c:
         return MENU_BUTTONS_PLAYSTATION;
      case 0x057e:
         return MENU_BUTTONS_NINTENDO;
      case 0x045e:
         return MENU_BUTTONS_XBOX;
   }
   name = input_config_get_device_name(pad);
   if (name)
      family = menu_button_name_family(name);
   if (family != MENU_BUTTONS_AUTO)
      return family;
   /* Autoconfig often uses the device name as the display name.
    * Only search a second string when the profile supplied one. */
   display = input_config_get_device_display_name(pad);
   if (display && (!name || !string_is_equal(name, display)))
      family = menu_button_name_family(display);
   return family;
}

unsigned menu_event(
      settings_t *settings,
      input_bits_t *p_input,
      input_bits_t *p_trigger_input,
      bool display_kb)
{
   int i;
   /* the mouse or the touchscreen is in use this frame */
   bool pointer_active                             = false;
   bool tiles_direction                            = false;
   /* Used for key repeat */
   /* The auto-repeat of a held direction, on a clock of real time: the
    * first repeat comes the scroll delay after the press, the next ones
    * every MENU_REPEAT_INTERVAL_US after that, on a schedule that
    * carries over what a frame overshoots - so the rate is the same at
    * any refresh rate. */
   static retro_time_t hold_start_us               = 0;
   static retro_time_t next_repeat_us              = 0;
   /* Up/Down's motion: entries due, in millionths, and when it was
    * last worked out */
   static retro_time_t list_carry                  = 0;
   static retro_time_t list_last_us                = 0;
   static bool list_started                        = false;
   static bool holding                             = false;
   static unsigned ignored_touch_buttons           = 0;
   static bool mouse_poll_paused                   = false;
   static bool touch_overlaps_click                = false;
   static bool touch_poll_paused                   = false;
   static unsigned ok_old                          = 0;
   static uint8_t switch_old                       = 0;
   static size_t ok_enum_idx                       = 0;
   bool tiles_grid                                 = menu_tiles_grid_active();
   bool select_trigger                             = BIT256_GET_PTR(p_trigger_input,
         RETRO_DEVICE_ID_JOYPAD_SELECT) != 0;
   static bool keydown[RARCH_FIRST_CUSTOM_BIND]    = {false};
   static bool navigation_reset_delay              = true;
   unsigned ret                                    = MENU_ACTION_NOOP;
   uint8_t switch_current                          = 0;
   uint8_t switch_trigger                          = 0;
   struct menu_state *menu_st                      = &menu_driver_state;
   menu_input_t *menu_input                        = &menu_st->input_state;
   gfx_display_t *p_disp                           = disp_get_ptr();
   menu_input_pointer_hw_state_t *pointer_hw_state = &menu_st->input_pointer_hw_state;
   menu_handle_t *menu                             = menu_st->driver_data;
   bool menu_mouse_enable                          = settings->bools.menu_mouse_enable;
   bool menu_pointer_enable                        = settings->bools.menu_pointer_enable;
   bool pointer_disabled                           = (!menu_mouse_enable && !menu_pointer_enable)
#ifdef HAVE_COCOATOUCH
         /* Ignore touches from the iOS keyboard while a dialog is open. */
         || (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY)
#endif
         ;
   bool active_pointer_disabled = pointer_disabled
         || (!menu_pointer_enable && menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN)
         || (!menu_mouse_enable && menu_input->pointer.type == MENU_POINTER_MOUSE
#ifdef HAVE_OPENXR
             && !menu_input_headset_drives
#endif
            );
   bool swap_scroll_btns                           = settings->bools.input_menu_swap_scroll_buttons;
   bool menu_scroll_fast                           = settings->bools.menu_scroll_fast;
   bool pointer_enabled                            = settings->bools.menu_pointer_enable;
   unsigned input_touch_scale                      = settings->uints.input_touch_scale;
   unsigned menu_scroll_delay                      = settings->uints.menu_scroll_delay;
#ifdef HAVE_OVERLAY
   bool input_overlay_enable                       = settings->bools.input_overlay_enable;
   /* An overlay takes the menu's pointer only if it can use it: its
    * page has a desc that does something when pressed, or its own
    * pointer (mouse/lightgun) mode is on. A page of "nul" buttons (an
    * LED or decoration overlay) leaves the mouse to the menu. */
   bool overlay_active                             = input_overlay_enable
         && (   input_driver_overlay_takes_input()
             || (   input_driver_overlay_active_page()
                 && settings->bools.input_overlay_pointer_enable));
#else
   bool input_overlay_enable                       = false;
   bool overlay_active                             = false;
#endif
   unsigned menu_ok_btn     = menu_button_id(MENU_ACTION_OK, settings);
   unsigned menu_cancel_btn = menu_button_id(MENU_ACTION_CANCEL, settings);
   unsigned ok_current                             =
            BIT256_GET_PTR(p_input, menu_ok_btn)
         /* Quick Menu taps dispatch on release. A synthetic OK on
          * press would activate the focused row before a drag starts. */
         || (   !active_pointer_disabled
             && !menu_quick_active()
             && menu_input->pointer.type != MENU_POINTER_DISABLED
             && !menu_input->select_inhibit
             && (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT)
             && !menu_driver_state.dialog_st.confirm_cmd
             && !menu_driver_state.dialog_st.button_count);
   unsigned ok_trigger                             = ok_current & ~ok_old;
   unsigned ok_trigger_release                     = !ok_current && ok_old;
   static unsigned navigation_initial              = 0;
   unsigned navigation_current                     = 0;
   unsigned navigation_buttons[NAVIGATION_BUTTONS] =
   {
      RETRO_DEVICE_ID_JOYPAD_UP,
      RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT,
      RETRO_DEVICE_ID_JOYPAD_RIGHT,
      RETRO_DEVICE_ID_JOYPAD_SELECT,
      RETRO_DEVICE_ID_JOYPAD_START,
      RETRO_DEVICE_ID_JOYPAD_L,
      RETRO_DEVICE_ID_JOYPAD_R,
      RETRO_DEVICE_ID_JOYPAD_L2,
      RETRO_DEVICE_ID_JOYPAD_R2,
      RETRO_DEVICE_ID_JOYPAD_X,
      RETRO_DEVICE_ID_JOYPAD_Y
   };

   bool views_navigation = false;
#ifdef HAVE_OZONE
   if (menu_st->driver_ctx == &menu_ctx_ozone && menu_st->entries.list)
   {
      const char *label = NULL;
      menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
      views_navigation = ozone_player_has_focus(menu_st->userdata)
            || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST_STR);
   }
#endif

   if (menu_event_starts_afresh)
   {
      menu_event_starts_afresh = false;
      ok_old                   = ok_current;
      ok_trigger               = 0;
      ok_trigger_release       = 0;
      ok_enum_idx              = 0;
   }

   /* Check if all menu input is blocked
    * > 'ok_old' must be updated before returning, otherwise the
    *   button state is frozen for the duration of the block and a
    *   phantom trigger/release edge is generated against a stale
    *   'ok_enum_idx' once input is unblocked */
   if (menu_st->flags & MENU_ST_FLAG_BLOCK_ALL_INPUT)
   {
      ok_old                                       = ok_current;
      switch_old                                   = BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_LEFT)
                                                   | BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_RIGHT);
      /* The block ends the hold: a hold that spans it would otherwise
       * resume with a repeat already due, at the acceleration it had,
       * and the selection would jump several places as the menu
       * unblocks. The next press starts from the initial delay. */
      holding                                      = false;
      navigation_initial                           = 0;
      menu_st->scroll.acceleration                 = 0;
      menu_st->scroll.steps                        = 0;
      menu_st->action_press_time                   = 0;
#ifdef HAVE_REMOTE_RETROPAD
      pad_preview.back_held = false;
#endif
      return MENU_ACTION_NOOP;
   }

#ifdef HAVE_REMOTE_RETROPAD
   /* Back is a testable button too. Time the actual menu binding so the
    * keyboard and the navigation pad can exit even when testing port 2. */
   if (pad_preview.testing)
   {
      if (!BIT256_GET_PTR(p_input, menu_cancel_btn))
         pad_preview.back_held = false;
      else if (!pad_preview.back_held)
      {
         pad_preview.back_held = true;
         pad_preview.back_start_us = menu_st->input_time_us;
      }
      else if (menu_st->input_time_us - pad_preview.back_start_us >= 1000000)
      {
         pad_preview.testing = false;
         return MENU_ACTION_NOOP;
      }
   }
#endif

   /* Disabled devices skip post-iterate release handling. Drop stale
    * drag state before it can suppress keyboard or controller OK. */
   if (active_pointer_disabled)
   {
      menu_st->legend_pointer = false;
      /* Post-iterate may not run until another device clicks.
       * Forget the old press without inhibiting that fresh click. */
      menu_press_device                   = MENU_POINTER_DISABLED;
      pointer_hw_state->flags             = 0;
      menu_input->pointer.type            = MENU_POINTER_DISABLED;
      menu_input->pointer.flags           = 0;
      menu_input->pointer.press_duration  = 0;
      menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
      menu_input->pointer.delta           = 0;
      menu_input->pointer.y_accel         = 0.0f;
   }
   else if (menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
      ok_current = ok_trigger = ok_trigger_release = 0;

   ok_old = ok_current;
   menu_button_update(menu_st);

   /* Poll pointer devices even when the screensaver is active. */
   if (!pointer_disabled)
   {
      static unsigned last_window                        = 0;
      unsigned window                                    =
         video_driver_get_ui_layer_window(VIDEO_WINDOW_UI_MENU);
      menu_input_pointer_hw_state_t mouse_hw_state       = {0};
      menu_input_pointer_hw_state_t touchscreen_hw_state = {0};
      bool cancel_press;
      bool multiple_touches = false;
      uint32_t second_touch = 0;
      bool reset_pointer = window != last_window || menu_event_opens;
      bool was_pressed                                   =
         (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT) ? true : false;
#ifdef HAVE_OPENXR
      menu_input_pointer_hw_state_t headset_hw_state     = {0};
      bool headset_on                                    = false;
#endif

      /* Read mouse */
      if (menu_mouse_enable)
         menu_input_get_mouse_hw_state(
               p_disp,
               menu,
               mouse_poll_paused,
               menu_mouse_enable,
               input_overlay_enable,
               overlay_active,
               &mouse_hw_state);

      /* Read touchscreen
       * Note: Could forgo this if mouse is currently active,
       * but this is 'cleaner' code... (if performance is a
       * concern - and it isn't - user can just disable touch
       * screen support) */
      if (menu_pointer_enable)
         multiple_touches = menu_input_get_touchscreen_hw_state(
               p_disp,
               menu,
               overlay_active,
               pointer_enabled,
               input_touch_scale,
               &touchscreen_hw_state, &second_touch);

      if (touch_poll_paused)
         ignored_touch_buttons = touchscreen_hw_state.flags
               & (MENU_INP_PTR_FLG_PRESS_SELECT | MENU_INP_PTR_FLG_PRESS_CANCEL);
      if (touch_poll_paused || ignored_touch_buttons)
      {
         /* The first sample may retain coordinates from a tap that
          * ended while polling was paused. Ignore that motion and
          * any held contact through release, but allow new buttons. */
         ignored_touch_buttons &= touchscreen_hw_state.flags;
         touchscreen_hw_state.flags &= ~ignored_touch_buttons;
         if (!(touchscreen_hw_state.flags
               & (MENU_INP_PTR_FLG_PRESS_SELECT | MENU_INP_PTR_FLG_PRESS_CANCEL)))
            touchscreen_hw_state.flags &= ~MENU_INP_PTR_FLG_ACTIVE;
      }

#ifdef HAVE_OPENXR
      headset_on = menu_input_get_headset_hw_state(p_disp, menu,
            &headset_hw_state);
#endif

      /* Switching to the mouse for Back would otherwise deliver
       * a touch release at the mouse position before cancelling. */
      cancel_press = was_pressed
            && menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN
            && (mouse_hw_state.flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
            && (mouse_hw_state.flags & MENU_INP_PTR_FLG_ACTIVE);

      /* A touch overlapping mouse Back or a left-button release
       * must lift before it can tap the destination screen. */
      if (!(touchscreen_hw_state.flags & MENU_INP_PTR_FLG_PRESS_SELECT))
         touch_overlaps_click = false;
      else if ((mouse_hw_state.flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
            || (was_pressed && menu_input->pointer.type == MENU_POINTER_MOUSE
               && (mouse_hw_state.flags & MENU_INP_PTR_FLG_ACTIVE)
               && !(mouse_hw_state.flags & MENU_INP_PTR_FLG_PRESS_SELECT)))
         touch_overlaps_click = true;

      if (touch_overlaps_click)
         touchscreen_hw_state.flags &= ~MENU_INP_PTR_FLG_PRESS_SELECT;

      /* Motion and wheel input must not mask a tap or release it
       * at the mouse position. Preserve a mouse press through its
       * own release, which also reports no buttons down. */
      if (!(mouse_hw_state.flags & (MENU_INP_PTR_FLG_PRESS_SELECT
                                  | MENU_INP_PTR_FLG_PRESS_CANCEL))
            && (was_pressed
               ? menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN
               : (touchscreen_hw_state.flags & MENU_INP_PTR_FLG_PRESS_SELECT)))
         mouse_hw_state.flags = 0;

      /* Mouse buttons still take precedence. */
      if (mouse_hw_state.flags & MENU_INP_PTR_FLG_ACTIVE)
         menu_input->pointer.type = MENU_POINTER_MOUSE;
      else if (touchscreen_hw_state.flags & MENU_INP_PTR_FLG_ACTIVE)
         menu_input->pointer.type = MENU_POINTER_TOUCHSCREEN;

      /* Copy input from the current device */
#ifdef HAVE_OPENXR
      /* The laser, unless the mouse or a touch moves this frame. Off
       * the quad, the pointer stays where the laser left it until one
       * does: the idle mouse's point would read as a move. */
      if (     (mouse_hw_state.flags       & MENU_INP_PTR_FLG_ACTIVE)
            || (touchscreen_hw_state.flags & MENU_INP_PTR_FLG_ACTIVE))
         menu_input_headset_drives = false;
      else if (headset_on)
         menu_input_headset_drives = true;
      if (menu_input_headset_drives)
      {
         menu_input->pointer.type = MENU_POINTER_MOUSE;
         if (headset_on)
            memcpy(pointer_hw_state, &headset_hw_state,
                  sizeof(menu_input_pointer_hw_state_t));
         else
            pointer_hw_state->flags = 0;
      }
      else
#endif
      if (menu_input->pointer.type == MENU_POINTER_MOUSE)
         memcpy(pointer_hw_state, &mouse_hw_state, sizeof(menu_input_pointer_hw_state_t));
      else if (menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN)
         memcpy(pointer_hw_state, &touchscreen_hw_state, sizeof(menu_input_pointer_hw_state_t));

#ifdef HAVE_OVERLAY
      overlay_canvas.second_down = multiple_touches && second_touch &&
            menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN
            && overlay_canvas_two_touches();
      overlay_canvas.second_pos = second_touch;
      if (overlay_canvas.second_down)
         multiple_touches = false;
#endif
      if (multiple_touches && menu_input->pointer.type == MENU_POINTER_TOUCHSCREEN &&
            (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
      {
         unsigned dims = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
         menu_tiles_pinch(pointer_hw_state->pos, second_touch, dims);
         cancel_press = true;
      }
      else
         menu_tiles_pinch(0, 0, 0);

      /* A fresh direction takes over an existing Tiles press. Keep
       * suppressing pointer-bound OK and Cancel through release. */
      if (was_pressed && !reset_pointer && !multiple_touches && !cancel_press &&
            menu_tiles_grid_active() &&
            (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_UP) ||
             BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_DOWN) ||
             BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_LEFT) ||
             BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_RIGHT)))
      {
         tiles_direction = true;
         cancel_press = true;
      }

      /* Tiles dispatches the release before the wheel. Cancel the click
       * even when a notch arrives on release or cannot move past an edge. */
      if ((pointer_hw_state->flags & (MENU_INP_PTR_FLG_PRESS_UP | MENU_INP_PTR_FLG_PRESS_DOWN))
            && (was_pressed || (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
            && menu_input->pointer.type == MENU_POINTER_MOUSE && menu_tiles_grid_active())
         cancel_press = true;

      /* A press held as the menu changes window, down where it goes,
       * down as it opens, or let go while it was closed, is no tap or
       * cancel there: dropped until it lifts */
      if (cancel_press || (reset_pointer
            && (was_pressed || (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))))
      {
         menu_input->select_inhibit          = true;
         menu_input->pointer.flags          &= ~(MENU_INP_PTR_FLG_PRESSED
                                               | MENU_INP_PTR_FLG_DRAGGED);
         menu_input->pointer.press_duration  = 0;
         menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
         menu_input->pointer.delta           = 0;
         menu_input->pointer.y_accel         = 0.0f;
         if (reset_pointer)
            menu_event_starts_afresh = true;
      }
      if (reset_pointer)
      {
         if (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
            menu_input->cancel_inhibit = true;
         last_window      = window;
         menu_event_opens = false;
      }

      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_ACTIVE)
      {
         menu_st->legend_pointer = true;
         menu_st->input_last_time_us = menu_st->current_time_us;
         /* Prevent double trigger when OK/Cancel has mouse binds: the
          * pointer acts through the pointer path this frame, not as a
          * button too, and a button it is bound to stays held back
          * until let go */
#ifdef HAVE_OPENXR
         /* This also keeps a press from firing OK here as well as at
          * pointer-up. The laser skips it only while it merely points:
          * a held hand is never still, and pad input would never
          * pass. */
         if (     !menu_input_headset_drives
               || was_pressed
               || (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
#endif
         {
            pointer_active           = true;
            /* The press edge already held back its button bindings.
             * Rearming every frame would swallow fresh D-pad input. */
            if (!was_pressed || !menu_tiles_grid_active() ||
                  !(pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
               input_driver_hold_held_input();
         }
      }
   }

   mouse_poll_paused = pointer_disabled || !menu_mouse_enable;
   touch_poll_paused = pointer_disabled || !menu_pointer_enable;

   /* Populate menu_input_state
    * Note: dx, dy, ptr, y_accel, etc. entries are set elsewhere */
   menu_input->pointer.pos        = pointer_hw_state->pos;
   if (menu_input->select_inhibit || menu_input->cancel_inhibit)
      menu_input->pointer.flags &= ~(MENU_INP_PTR_FLG_ACTIVE
                                   | MENU_INP_PTR_FLG_PRESS_SELECT);
   else
   {
      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_ACTIVE)
         menu_input->pointer.flags |=  (MENU_INP_PTR_FLG_ACTIVE);
      else
         menu_input->pointer.flags &= ~(MENU_INP_PTR_FLG_ACTIVE);

      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT)
         menu_input->pointer.flags |=  (MENU_INP_PTR_FLG_PRESSED);
      else
         menu_input->pointer.flags &= ~(MENU_INP_PTR_FLG_PRESSED);
   }

   /* If menu screensaver is active, any input
    * is intercepted and used to switch it off */
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      /* Check pointer input */
      bool input_active = ( (menu_input->pointer.type != MENU_POINTER_DISABLED)
                       &&  ((menu_input->pointer.flags & MENU_INP_PTR_FLG_ACTIVE) > 0));

      /* Check regular input */
      if (!input_active)
         input_active = bits_any_set(p_input->data, ARRAY_SIZE(p_input->data));

      if (!input_active)
         input_active = bits_any_set(p_trigger_input->data, ARRAY_SIZE(p_trigger_input->data));

      /* Disable screensaver if required */
      if (input_active)
      {
         menu_st->flags             &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
                     NULL, menu_st->userdata);
      }

      /* Annul received input */
      menu_input->pointer.flags      &= ~(MENU_INP_PTR_FLG_ACTIVE
                                        | MENU_INP_PTR_FLG_PRESSED);
      pointer_hw_state->flags        &= ~(MENU_INP_PTR_FLG_PRESS_UP
                                        | MENU_INP_PTR_FLG_PRESS_DOWN
                                        | MENU_INP_PTR_FLG_PRESS_LEFT
                                        | MENU_INP_PTR_FLG_PRESS_RIGHT);
      menu_input->select_inhibit      = true;
      menu_input->cancel_inhibit      = true;
      switch_old                      = BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_LEFT)
                                      | BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_RIGHT);
      /* End the hold, for the same reason as the BLOCK_ALL_INPUT
       * path above */
      holding                         = false;
      navigation_initial              = 0;
      menu_st->scroll.acceleration    = 0;
      menu_st->scroll.steps           = 0;
      menu_st->action_press_time      = 0;
      return MENU_ACTION_NOOP;
   }

#ifdef HAVE_CORE_GRID
   /* A held trigger must not cycle back as the new list opens. */
   if (!BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_L2)
         && !BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_R2))
      core_grid.switch_held = false;
#endif

   /* Accelerate only navigation buttons */
   for (i = 0; i < NAVIGATION_BUTTONS; i++)
   {
      if (BIT256_GET_PTR(p_input, navigation_buttons[i]))
         navigation_current        |= (1 << navigation_buttons[i]);
   }

   /* In Tiles, Select is a release action, not a direction. It must
    * neither lock the D-pad nor build up navigation repeat speed. */
   if (tiles_grid)
      BIT32_CLEAR(navigation_current, RETRO_DEVICE_ID_JOYPAD_SELECT);

   /* Ignore Start when both Start and OK are pressed
    * by non-unified menu input (Enter) */
   if (     BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_START)
         && BIT256_GET_PTR(p_input, menu_ok_btn))
      navigation_current &= ~(1 << RETRO_DEVICE_ID_JOYPAD_START);

   /* 0: this frame's Up or Down moves as the acceleration says (a
    * press); otherwise it moves this many entries (a repeat) */
   menu_st->scroll.steps            = 0;
   if (navigation_current)
   {
      retro_time_t now              = menu_st->input_time_us;
      retro_time_t repeat_from;
      navigation_reset_delay        = true;

      /* Store first direction in order to block "diagonals" */
      if (views_navigation && navigation_initial != navigation_current
            && !(navigation_current & (navigation_current - 1))
            && (navigation_current & ((1U << RETRO_DEVICE_ID_JOYPAD_UP)
               | (1U << RETRO_DEVICE_ID_JOYPAD_DOWN)
               | (1U << RETRO_DEVICE_ID_JOYPAD_LEFT)
               | (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT))))
      {
         /* Rolling the D-pad through a diagonal can consume the edge
          * of the new direction while the previous one is still held.
          * Step once when the direction settles, then start its delay. */
         if (holding && navigation_initial)
            p_trigger_input->data[0] |= navigation_current;
         navigation_initial = navigation_current;
         holding = false;
      }
      else if (!navigation_initial)
         navigation_initial         = navigation_current;

      if (!holding)
      {
         /* The press itself acts through the edge; what follows is the
          * repeat, from Menu Scroll Delay on */
         holding                    = true;
         hold_start_us              = now;
         list_started               = false;
         list_carry                 = 0;
         next_repeat_us             = now + (retro_time_t)menu_scroll_delay * 1000;
      }
      repeat_from                   = hold_start_us
         + (retro_time_t)menu_scroll_delay * 1000;

      /* Acceleration and the number speed-up go by how long the
       * direction has been repeating, not by frames: one step of
       * acceleration per MENU_REPEAT_INTERVAL_US */
      if (now >= repeat_from)
      {
         retro_time_t repeating     = now - repeat_from;
         unsigned accel             = (unsigned)MIN(1 + repeating
               / MENU_REPEAT_INTERVAL_US, 1000);
         menu_st->scroll.acceleration = MIN(accel, menu_scroll_fast ? 25U : 5U);
         menu_st->action_press_time   = repeating;
      }
      else
      {
         menu_st->scroll.acceleration = 0;
         menu_st->action_press_time   = 0;
      }

      if (now > hold_start_us)
      {
         uint32_t input_repeat      = 0;

         /* Left, Right and the other buttons: a repeat each
          * MENU_REPEAT_INTERVAL_US, on a schedule that carries over
          * what a frame overshoots */
         if (now >= next_repeat_us)
         {
            unsigned due            = (unsigned)(1
                  + (now - next_repeat_us) / MENU_REPEAT_INTERVAL_US);
            next_repeat_us         += (retro_time_t)due * MENU_REPEAT_INTERVAL_US;
            for (i = 0; i < NAVIGATION_BUTTONS; i++)
               BIT32_SET(input_repeat, navigation_buttons[i]);
         }

         /* Up and Down: the list moves at a speed in entries a second,
          * which the acceleration raises, and as often as frames come:
          * each frame moves the entries due since the last one, and
          * carries the fraction. A faster display moves the same
          * distance in more, smaller steps. */
         if (now >= repeat_from)
         {
            retro_time_t speed      = MENU_REPEAT_PER_SECOND
               * (retro_time_t)((MAX(menu_st->scroll.acceleration, 2) - 2) / 4 + 1);
            unsigned moves;
            if (!list_started)
            {
               /* the first repeat is due at repeat_from itself */
               list_started         = true;
               list_carry           = 1000000 + (now - repeat_from) * speed;
            }
            else
               list_carry          += (now - list_last_us) * speed;
            moves                   = (unsigned)(list_carry / 1000000);
            list_carry             -= (retro_time_t)moves * 1000000;
            BIT32_CLEAR(input_repeat, RETRO_DEVICE_ID_JOYPAD_UP);
            BIT32_CLEAR(input_repeat, RETRO_DEVICE_ID_JOYPAD_DOWN);
            if (moves)
            {
               BIT32_SET(input_repeat, RETRO_DEVICE_ID_JOYPAD_UP);
               BIT32_SET(input_repeat, RETRO_DEVICE_ID_JOYPAD_DOWN);
               menu_st->scroll.steps = moves;
            }
         }
         else
         {
            BIT32_CLEAR(input_repeat, RETRO_DEVICE_ID_JOYPAD_UP);
            BIT32_CLEAR(input_repeat, RETRO_DEVICE_ID_JOYPAD_DOWN);
         }
         p_trigger_input->data[0]  |= p_input->data[0] & input_repeat;
      }
      list_last_us                  = now;
   }
   else
   {
      holding                       = false;
      menu_st->scroll.acceleration  = 0;
      menu_st->action_press_time    = 0;

      /* Buffer for keyboard combo jitter */
      if (navigation_reset_delay)
         navigation_reset_delay     = false;
      else
         navigation_initial         = 0;
   }

   /* Left/Right edge detection
    * > Must be maintained regardless of the on-screen keyboard
    *   state, otherwise 'switch_old' freezes for the duration of
    *   the OSK session and a stale edge is emitted on the first
    *   frame after it closes, bypassing the ST_BOOL debounce */
   switch_current                   = BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_LEFT)
                                    | BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_RIGHT);
   switch_trigger                   = switch_current & ~switch_old;
   switch_old                       = switch_current;

   if (display_kb)
   {
      /* Menu navigation stays suppressed for the whole OSK session
       * (the trigger clear below), but the built-in keyboard only
       * consumes input when no native panel owns the line. */
      bool native_kb = input_osk_native_active();

      if (!native_kb)
      {
      bool show_osk_symbols = input_event_osk_show_symbol_pages(menu_st->driver_data);

      input_event_osk_iterate(menu_st->osk_grid, menu_st->osk_idx);

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_DOWN))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->osk_ptr < 33)
            menu_st->osk_ptr += OSK_CHARS_PER_LINE;
      }

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_UP))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->osk_ptr >= OSK_CHARS_PER_LINE)
            menu_st->osk_ptr -= OSK_CHARS_PER_LINE;
      }

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_RIGHT))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->osk_ptr < 43)
            menu_st->osk_ptr += 1;
      }

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_LEFT))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         if (menu_st->osk_ptr >= 1)
            menu_st->osk_ptr -= 1;
      }

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_L))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         menu_st->osk_idx = input_osk_step(menu_st->osk_idx, -1,
               show_osk_symbols);
      }

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_R))
      {
         menu_st->input_last_time_us = menu_st->current_time_us;
         menu_st->osk_idx = input_osk_step(menu_st->osk_idx, 1,
               show_osk_symbols);
      }

      if (BIT256_GET_PTR(p_trigger_input, menu_ok_btn))
      {
         if (menu_st->osk_ptr >= 0)
            input_driver_osk_press(
                  &menu_st->osk_idx,
                  menu_st->osk_ptr,
                  show_osk_symbols,
                  menu_st->osk_grid[menu_st->osk_ptr],
                  strlen(menu_st->osk_grid[menu_st->osk_ptr]));
      }

      /* Cancel: Send backspace if buffer is not empty, otherwise close window */
      if (BIT256_GET_PTR(p_trigger_input, menu_cancel_btn))
      {
         if (input_driver_keyboard_line_length())
            input_keyboard_event(true, '\x7f', '\x7f', 0, RETRO_DEVICE_KEYBOARD);
         else
            input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
      }

      /* Scan: Clear the keyboard input window */
      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_Y))
         input_driver_keyboard_line_clear();

      }
      /* Cancel closes outright under a native panel: the panel owns
       * the text, so feeding it a backspace here would only desync
       * the two buffers. */
      else if (BIT256_GET_PTR(p_trigger_input, menu_cancel_btn))
         input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);

      /* Closing the dialog stays available whichever keyboard is up.
       * These two end the line through input_keyboard_event() and
       * never reach input_event_osk_append(), so the realloc hazard
       * the guard above exists for does not apply to them - and
       * without them a native panel that emits no Return (webOS) or
       * that the user has dismissed leaves the dialog with no way out
       * from a pad at all. */

      /* Select: Clear and close the keyboard input window */
      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_SELECT))
      {
         input_driver_keyboard_line_clear();
         input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
      }

      /* Start + Search: Send return key to close keyboard input window */
      if (     BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_START)
            || BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_X))
         input_keyboard_event(true, '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);

      BIT256_CLEAR_ALL_PTR(p_trigger_input);
   }
   else
   {
      unsigned onkeyup          =
            input_combo_type_onkeyup_lut[settings->uints.input_menu_toggle_gamepad_combo];

      /* Always process Select and Start on release */
      onkeyup |= (1 << RETRO_DEVICE_ID_JOYPAD_SELECT)
               | (1 << RETRO_DEVICE_ID_JOYPAD_START);

      /* Process scroll keys on release when conflicting with menu toggle */
      if (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING)
      {
         int i;
         const struct retro_keybind menu_toggle_bind = *input_config_bind(0, RARCH_MENU_TOGGLE);

         for (i = RETRO_DEVICE_ID_JOYPAD_L2; i <= RETRO_DEVICE_ID_JOYPAD_R3; i++)
         {
            if (     (menu_toggle_bind.joykey != NO_BTN && menu_toggle_bind.joykey == input_config_bind(0, i)->joykey)
                  || (RETRO_KEYBIND_KEY(&menu_toggle_bind) != RETROK_UNKNOWN && RETRO_KEYBIND_KEY(&menu_toggle_bind) == RETRO_KEYBIND_KEY(input_config_bind(0, i))))
               onkeyup |= (1 << i);
         }
      }

      /* Handle OK on release with specific items */
      if (ok_current || ok_trigger_release)
      {
         struct menu_row_view entry;
         MENU_ENTRY_INITIALIZE(entry);
         menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);

         /* Due to navigation animations changing current entry between
          * keypress, require OK trigger enum match for release action */
         if (ok_trigger)
            ok_enum_idx = entry.enum_idx;

         /* Trigger on release during dialog boxes */
         if (*MENU_STATE_TEXT(menu))
         {
            if (ok_trigger)
               ok_enum_idx = MENU_ENUM_LABEL_MESSAGE;

            if (ok_enum_idx != MENU_ENUM_LABEL_MESSAGE)
               ok_trigger_release = 0;

            ok_trigger = ok_trigger_release;
         }

         /* Single-click playlist entries */
         if (     settings->bools.input_menu_singleclick_playlists
               && (ok_enum_idx == MENU_ENUM_LABEL_EXPLORE_ITEM || !menu_driver_has_playlist_actions())
               && (  entry.enum_idx == MENU_ENUM_LABEL_RUN
                  || entry.enum_idx == MENU_ENUM_LABEL_RESUME_CONTENT)
               && (  ok_enum_idx == MENU_ENUM_LABEL_PLAYLIST_ENTRY
                  || ok_enum_idx == MENU_ENUM_LABEL_EXPLORE_ITEM))
            ok_trigger = ok_trigger_release;

         /* Resume */
         if (    (ok_enum_idx == MENU_ENUM_LABEL_RESUME_CONTENT
               || ok_enum_idx == MENU_ENUM_LABEL_DISK_INSERT_PENDING)
               && ok_enum_idx == entry.enum_idx)
            ok_trigger = ok_trigger_release;

         /* Save state resume */
         if (     settings->bools.menu_savestate_resume
               && (  ok_enum_idx == MENU_ENUM_LABEL_LOAD_STATE
                  || ok_enum_idx == MENU_ENUM_LABEL_SAVE_STATE
                  || ok_enum_idx == MENU_ENUM_LABEL_UNDO_LOAD_STATE
                  || ok_enum_idx == MENU_ENUM_LABEL_UNDO_SAVE_STATE)
               && ok_enum_idx == entry.enum_idx)
            ok_trigger = ok_trigger_release;

         /* Disc insert resume */
         if (     settings->bools.menu_insert_disk_resume
               && (  ok_enum_idx == MENU_SETTING_DROPDOWN_ITEM_DISK_INDEX
                  || ok_enum_idx == MENU_ENUM_LABEL_DISK_TRAY_INSERT
                  || ok_enum_idx == MENU_ENUM_LABEL_DISK_TRAY_EJECT)
               && ok_enum_idx == entry.enum_idx)
            ok_trigger = ok_trigger_release;
      }

      /* The grid and side player own Left/Right independently of
       * the boolean value of the selected menu entry. */
      if (switch_current && views_navigation)
         switch_trigger = 1;
      else if (switch_current)
      {
         uint8_t setting_type   = 0;
         struct menu_row_view     entry;

         char value_text[NAME_MAX_LENGTH];
         MENU_ENTRY_INITIALIZE(entry);
         entry.value_buffer = value_text;
         entry.flags    = MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
         setting_type   = entry.setting_type;

#ifdef HAVE_CHEATS
         /* Treat cheat left/right toggle as bools */
         if (     !setting_type
               && entry.type >= MENU_SETTINGS_CHEAT_BEGIN
               && entry.type <= MENU_SETTINGS_CHEAT_END)
            setting_type = ST_BOOL;
#endif

         if (setting_type == ST_BOOL)
         {
            const char *value = entry.value;

            /* Compare the full translated label for the pressed direction. */
            if (   (BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_RIGHT)
                    && string_is_equal(value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)))
                || (BIT256_GET_PTR(p_input, RETRO_DEVICE_ID_JOYPAD_LEFT)
                    && string_is_equal(value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF))))
               switch_trigger   = 0;
         }
         else
            /* Always allow repeat direction */
            switch_trigger      = 1;
      }

      if (     BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_UP)
            && navigation_initial == (1 << RETRO_DEVICE_ID_JOYPAD_UP))
      {
         ret = MENU_ACTION_UP;
         keydown[RETRO_DEVICE_ID_JOYPAD_UP] = true;
      }
      else if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_DOWN)
            && navigation_initial == (1 << RETRO_DEVICE_ID_JOYPAD_DOWN))
      {
         ret = MENU_ACTION_DOWN;
         keydown[RETRO_DEVICE_ID_JOYPAD_DOWN] = true;
      }
      if (     BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_LEFT)
            && switch_trigger
            && navigation_initial == (1 << RETRO_DEVICE_ID_JOYPAD_LEFT))
      {
         ret = MENU_ACTION_LEFT;
         keydown[RETRO_DEVICE_ID_JOYPAD_LEFT] = true;
      }
      else if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_RIGHT)
            && switch_trigger
            && navigation_initial == (1 << RETRO_DEVICE_ID_JOYPAD_RIGHT))
      {
         ret = MENU_ACTION_RIGHT;
         keydown[RETRO_DEVICE_ID_JOYPAD_RIGHT] = true;
      }

#ifdef HAVE_CORE_GRID
      if ((BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_X_MINUS)
               || BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_X_PLUS))
            && core_grid_rows())
         ret = BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_X_MINUS)
               ? MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY : MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY;
      else
#endif
      if (BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_Y_MINUS))
         ret = MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY;
      else if (BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_Y_PLUS))
         ret = MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY;
      else if (BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_X_MINUS))
         ret = MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY;
      else if (BIT256_GET_PTR(p_trigger_input, RARCH_ANALOG_RIGHT_X_PLUS))
         ret = MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY;

      if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_L))
         menu_st->scroll.mode = (swap_scroll_btns) ? MENU_SCROLL_START_LETTER : MENU_SCROLL_PAGE;
      else if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_R))
         menu_st->scroll.mode = (swap_scroll_btns) ? MENU_SCROLL_START_LETTER : MENU_SCROLL_PAGE;
      else if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_L2))
         menu_st->scroll.mode = (swap_scroll_btns) ? MENU_SCROLL_PAGE : MENU_SCROLL_START_LETTER;
      else if (BIT256_GET_PTR(p_trigger_input, RETRO_DEVICE_ID_JOYPAD_R2))
         menu_st->scroll.mode = (swap_scroll_btns) ? MENU_SCROLL_PAGE : MENU_SCROLL_START_LETTER;

      MENU_ACTION_RET(menu_button_id(MENU_ACTION_SCROLL_UP, settings), MENU_ACTION_SCROLL_UP);
      MENU_ACTION_RET(menu_button_id(MENU_ACTION_SCROLL_DOWN, settings), MENU_ACTION_SCROLL_DOWN);

      MENU_ACTION_RET(RETRO_DEVICE_ID_JOYPAD_L2, MENU_ACTION_SCROLL_UP);
      MENU_ACTION_RET(RETRO_DEVICE_ID_JOYPAD_R2, MENU_ACTION_SCROLL_DOWN);

      MENU_ACTION_RET(RETRO_DEVICE_ID_JOYPAD_L3, MENU_ACTION_SCROLL_HOME);
      MENU_ACTION_RET(RETRO_DEVICE_ID_JOYPAD_R3, MENU_ACTION_SCROLL_END);

      if (ret == MENU_ACTION_NOOP && !ok_trigger && !ok_trigger_release)
      {
         MENU_ACTION_RET(menu_button_id(MENU_ACTION_START, settings), MENU_ACTION_START);
         /* Navigation clears keydown. Only a fresh Select edge (not
          * a generated repeat) can start another hold in Tiles. */
         if (!tiles_grid || (ret == MENU_ACTION_NOOP &&
               (keydown[RETRO_DEVICE_ID_JOYPAD_SELECT] || select_trigger)))
         {
            if (tiles_grid && select_trigger)
               menu_tiles_hold_select(true);
            MENU_ACTION_RET(menu_button_id(MENU_ACTION_INFO, settings), MENU_ACTION_INFO);
            /* Dispatch through the normal hotkey and pointer filters
             * as soon as the hold completes. Consume its release. */
            if (tiles_grid && keydown[RETRO_DEVICE_ID_JOYPAD_SELECT] &&
                  menu_tiles_select_ready())
            {
               keydown[RETRO_DEVICE_ID_JOYPAD_SELECT] = false;
               ret = MENU_ACTION_INFO;
            }
         }
         MENU_ACTION_RET(menu_button_id(MENU_ACTION_SEARCH, settings), MENU_ACTION_SEARCH);
         MENU_ACTION_RET(menu_button_id(MENU_ACTION_SCAN, settings), MENU_ACTION_SCAN);
      }
      else
      {
         /* Ignore OK release if navigation happened while down */
         if (ok_trigger_release)
         {
            if (     keydown[RETRO_DEVICE_ID_JOYPAD_UP]
                  || keydown[RETRO_DEVICE_ID_JOYPAD_DOWN]
                  || keydown[RETRO_DEVICE_ID_JOYPAD_LEFT]
                  || keydown[RETRO_DEVICE_ID_JOYPAD_RIGHT]
                  || keydown[menu_cancel_btn]
               )
               ok_trigger = 0;

            memset(keydown, 0, sizeof(keydown));
         }
      }

      if (ok_trigger)
         ret = MENU_ACTION_OK;
      else if (BIT256_GET_PTR(p_trigger_input, menu_cancel_btn))
      {
         ret = MENU_ACTION_CANCEL;
         keydown[menu_cancel_btn] = true;
      }

      if (BIT256_GET_PTR(p_trigger_input, RARCH_MENU_TOGGLE))
         ret = MENU_ACTION_TOGGLE;

      if (ret != MENU_ACTION_NOOP && !ok_current)
         memset(keydown, 0, sizeof(keydown));

      /* Prevent simultaneous hotkey actions according to hotkey block delay */
      if (input_config_bind(0, RARCH_ENABLE_HOTKEY)->joykey != NO_BTN)
      {
         if (      input_driver_libretro_input_blocked()
               || !input_driver_hotkey_blocked())
            ret = MENU_ACTION_NOOP;
      }

      if (ret != MENU_ACTION_NOOP)
         menu_st->input_last_time_us = menu_st->current_time_us;
   }

   /* Menu must be alive. What was held as it opened is held back by the
    * run loop, button by button, and does not reach here. While the
    * pointer is in use it is the pointer that acts, not a button: the
    * flag that held input back used to make this frame's action
    * nothing, and the mouse's press, wheel and long press are built on
    * that. */
   if (     !(menu_st->flags & MENU_ST_FLAG_ALIVE)
         || (pointer_active && !(tiles_direction &&
               (ret == MENU_ACTION_UP || ret == MENU_ACTION_DOWN ||
                ret == MENU_ACTION_LEFT || ret == MENU_ACTION_RIGHT))))
      ret = MENU_ACTION_NOOP;

   if (ret == MENU_ACTION_INFO && menu_tiles_hold_select(false))
      ret = MENU_ACTION_NOOP;

   return ret;
}

/**
 * menu_input_wheel_scroll:
 *
 * Hands a mouse wheel notch to the menu driver as list movement.
 * A wheel is not a d-pad, and a driver that can move its list
 * under a resting pointer reads far better doing that than
 * stepping the selection one entry per notch.
 *
 * Returns: true when the driver took it, false to fall back to
 * MENU_ACTION_UP/MENU_ACTION_DOWN.
 **/
static bool menu_input_wheel_scroll(struct menu_state *menu_st,
      int notches)
{
   if (menu_tiles_scroll(notches))
      return true;
   if (     menu_st->driver_ctx
         && menu_st->driver_ctx->wheel_scroll)
      return menu_st->driver_ctx->wheel_scroll(
            menu_st->userdata, notches);
   return false;
}

MENU_NOINLINE static int menu_input_post_iterate(
      gfx_display_t *p_disp,
      struct menu_state *menu_st,
      unsigned action,
      retro_time_t current_time)
{
   struct menu_row_view entry;
   char action_label[MENU_LABEL_MAX_LENGTH];
   char action_path[NAME_MAX_LENGTH];
   static retro_time_t start_time                  = 0;
   static uint32_t start_pos                       = 0;   /* VIDEO_POS_PACK */
   static uint32_t last_pos                        = 0;
   static uint16_t dx_start_right_max              = 0;
   static uint16_t dx_start_left_max               = 0;
   static uint16_t dy_start_up_max                 = 0;
   static uint16_t dy_start_down_max               = 0;
   static uint8_t press_epoch                      = 0;
   static bool press_dialog                        = false;
   static bool last_left_pressed                   = false;
   static bool last_right_pressed                  = false;
   static retro_time_t last_left_action_time       = 0;
   static retro_time_t last_right_action_time      = 0;
   static retro_time_t last_press_direction_time   = 0;
   static retro_time_t y_accel_decay_time          = 0;
   static retro_time_t y_accel_decay_carry         = 0;
   bool attenuate_y_accel                          = true;
   bool osk_active                                 = menu_input_dialog_get_display_kb();
   bool messagebox_active                          = false;
   int ret                                         = 0;
   menu_input_pointer_hw_state_t *pointer_hw_state = &menu_st->input_pointer_hw_state;
   menu_input_t *menu_input                        = &menu_st->input_state;
   menu_handle_t *menu                             = menu_st->driver_data;
   menu_list_t *menu_list                          = menu_st->entries.list;
   menu_rows_t *selection_buf                      = menu_list ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
   size_t selection                                = menu_st->selection_ptr;
   menu_file_list_cbs_t *cbs                       = selection_buf && selection_buf->size
      ? (menu_file_list_cbs_t*)selection_buf->list[selection].actiondata
      : NULL;
   unsigned output_size                            =
      video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);

   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = action_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, selection, NULL, false);
   menu_entry_keep_label(&entry, action_label);

   /* Check whether a message box is currently
    * being shown
    * > Note: This ignores input bind dialogs,
    *   since input binding overrides normal input
    *   and must be handled separately... */
   if (menu)
      messagebox_active = BIT64_GET(
            menu->state, MENU_STATE_RENDER_MESSAGEBOX)
            && *MENU_STATE_TEXT(menu);

   /* If onscreen keyboard is shown and we currently have
    * active mouse input, highlight key under mouse cursor */
   if (    osk_active
       && (menu_input->pointer.type == MENU_POINTER_MOUSE)
       && ((pointer_hw_state->flags & MENU_INP_PTR_FLG_ACTIVE) > 0))
   {
      menu_ctx_pointer_t point;

      point.x       = VIDEO_POS_X(pointer_hw_state->pos);
      point.y       = VIDEO_POS_Y(pointer_hw_state->pos);
      point.ptr     = 0;
      point.cbs     = NULL;
      point.entry   = NULL;
      point.action  = 0;
      point.gesture = MENU_INPUT_GESTURE_NONE;
      point.retcode = 0;

      menu_driver_ctl(RARCH_MENU_CTL_OSK_PTR_AT_POS, &point);
      if (point.retcode > -1)
         menu_st->osk_ptr = point.retcode;
   }

   /* Select + X/Y position */
   if (!menu_input->select_inhibit)
   {
      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT)
      {
         int16_t x           = VIDEO_POS_X(pointer_hw_state->pos);
         int16_t y           = VIDEO_POS_Y(pointer_hw_state->pos);
         static float accel0 = 0.0f;
         static float accel1 = 0.0f;

         /* A mouse click taking over from touch starts at its own
          * position and time, even without an intervening release. */
         if (menu_press_device != menu_input->pointer.type)
         {
            menu_ctx_pointer_t point;

            if (menu_press_device != MENU_POINTER_DISABLED)
            {
               menu_input->pointer.flags &= ~MENU_INP_PTR_FLG_DRAGGED;
               menu_input->pointer.press_duration  = 0;
               menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
               menu_input->pointer.delta           = 0;
               menu_input->pointer.y_accel         = 0.0f;
            }

            /* Initialise variables */
            start_time                = current_time;
            start_pos                 = VIDEO_POS_PACK(x, y);
            last_pos                  = start_pos;
            dx_start_right_max        = 0;
            dx_start_left_max         = 0;
            dy_start_up_max           = 0;
            dy_start_down_max         = 0;
            accel0                    = 0.0f;
            accel1                    = 0.0f;
            last_press_direction_time = 0;
            press_epoch               = menu_st->dialog_st.button_epoch;
            press_dialog              = messagebox_active && !osk_active &&
                  (menu_st->dialog_st.confirm_cmd || menu_st->dialog_st.button_count);

            /* If we are not currently showing the onscreen
             * keyboard or a message box, trigger a 'pointer
             * down' event */
            if (!osk_active && !messagebox_active)
            {
               point.x       = x;
               point.y       = y;
               /* Note: menu_input->ptr is meaningless here when
                * using a touchscreen... */
               point.ptr     = menu_input->ptr;
               point.cbs     = cbs;
               point.entry   = &entry;
               point.action  = action;
               point.gesture = MENU_INPUT_GESTURE_NONE;

               menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
               ret = point.retcode;
            }
         }
         else
         {
            /* Pointer is being held down
             * (i.e. for more than one frame) */
            float dpi = menu ? menu_input_get_dpi(menu, p_disp,
                  output_size) : 0.0f;

            /* > Update deltas + acceleration & detect press direction
             *   Note: We only do this if the pointer has moved above
             *   a certain threshold - this requires dpi info */
            if (dpi > 0.0f)
            {
               uint16_t dpi_threshold_drag =
                     (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_DRAG) + 0.5f);

               int16_t dx_start            = x - VIDEO_POS_X(start_pos);
               int16_t dy_start            = y - VIDEO_POS_Y(start_pos);
               uint16_t dx_start_abs       = dx_start < 0 ? dx_start * -1 : dx_start;
               uint16_t dy_start_abs       = dy_start < 0 ? dy_start * -1 : dy_start;

               if (   (dx_start_abs > dpi_threshold_drag)
                   || (dy_start_abs > dpi_threshold_drag))
               {
                  uint16_t dpi_threshold_press_direction_min     =
                        (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_PRESS_DIRECTION_MIN) + 0.5f);
                  uint16_t dpi_threshold_press_direction_max     =
                        (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_PRESS_DIRECTION_MAX) + 0.5f);
                  uint16_t dpi_threshold_press_direction_tangent =
                        (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_PRESS_DIRECTION_TANGENT) + 0.5f);

                  enum menu_input_pointer_press_direction
                        press_direction                  = MENU_INPUT_PRESS_DIRECTION_NONE;
                  float press_direction_amplitude        = 0.0f;
                  retro_time_t press_direction_delay     = MENU_INPUT_PRESS_DIRECTION_DELAY_MAX;

                  /* Pointer has moved a sufficient distance to
                   * trigger a 'dragged' state */
                  menu_input->pointer.flags             |= MENU_INP_PTR_FLG_DRAGGED;

                  /* Here we diverge:
                   * > If onscreen keyboard or a message box is
                   *   active, pointer deltas, acceleration and
                   *   press direction must be inhibited
                   * > If not, input is processed normally */
                  if (osk_active || messagebox_active)
                  {
                     /* Inhibit normal pointer input */
                     menu_input->pointer.delta              = 0;
                     menu_input->pointer.y_accel         = 0.0f;
                     menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
                     accel0                              = 0.0f;
                     accel1                              = 0.0f;
                     attenuate_y_accel                   = false;
                  }
                  else
                  {
                     /* Assign current deltas */
                     menu_input->pointer.delta           = VIDEO_POS_PACK(
                           x - VIDEO_POS_X(last_pos), y - VIDEO_POS_Y(last_pos));

                     /* Update maximum start->current deltas */
                     if (dx_start > 0)
                        dx_start_right_max = (dx_start_abs > dx_start_right_max)
                              ? dx_start_abs : dx_start_right_max;
                     else
                        dx_start_left_max = (dx_start_abs > dx_start_left_max)
                              ? dx_start_abs : dx_start_left_max;

                     if (dy_start > 0)
                        dy_start_down_max = (dy_start_abs > dy_start_down_max)
                              ? dy_start_abs : dy_start_down_max;
                     else
                        dy_start_up_max = (dy_start_abs > dy_start_up_max)
                              ? dy_start_abs : dy_start_up_max;

                     /* Magic numbers... */
                     menu_input->pointer.y_accel = (accel0 + accel1 + (float)VIDEO_POS_Y(menu_input->pointer.delta)) / 3.0f;
                     accel0                      = accel1;
                     accel1                      = menu_input->pointer.y_accel;

                     /* Acceleration decays over time - but if the value
                      * has been set on this frame, attenuation should
                      * be skipped */
                     attenuate_y_accel           = false;

                     /* Check if pointer is being held in a particular
                      * direction */
                     menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;

                     /* > Press directions are actually triggered as a pulse train,
                      *   since a continuous direction prevents fine control in the
                      *   context of menu actions (i.e. it would be the same
                      *   as always holding down a cursor key all the time - too fast
                      *   to control). We therefore apply a low pass filter, with
                      *   a variable frequency based upon the distance the user has
                      *   dragged the pointer */

                     /* > Horizontal */
                     if ((dx_start_abs >= dpi_threshold_press_direction_min) &&
                         (dy_start_abs <  dpi_threshold_press_direction_tangent))
                     {
                        press_direction = (dx_start > 0)
                              ? MENU_INPUT_PRESS_DIRECTION_RIGHT
                              : MENU_INPUT_PRESS_DIRECTION_LEFT;

                        /* Get effective amplitude of press direction offset */
                        press_direction_amplitude =
                              (float)(dx_start_abs - dpi_threshold_press_direction_min) /
                              (float)(dpi_threshold_press_direction_max - dpi_threshold_press_direction_min);
                     }
                     /* > Vertical */
                     else if (   (dy_start_abs >= dpi_threshold_press_direction_min)
                              && (dx_start_abs <  dpi_threshold_press_direction_tangent))
                     {
                        press_direction = (dy_start > 0)
                              ? MENU_INPUT_PRESS_DIRECTION_DOWN
                              : MENU_INPUT_PRESS_DIRECTION_UP;

                        /* Get effective amplitude of press direction offset */
                        press_direction_amplitude =
                              (float)(dy_start_abs - dpi_threshold_press_direction_min) /
                              (float)(dpi_threshold_press_direction_max - dpi_threshold_press_direction_min);
                     }

                     if (press_direction != MENU_INPUT_PRESS_DIRECTION_NONE)
                     {
                        /* > Update low pass filter frequency */
                        if (press_direction_amplitude > 1.0f)
                           press_direction_delay = MENU_INPUT_PRESS_DIRECTION_DELAY_MIN;
                        else
                           press_direction_delay = MENU_INPUT_PRESS_DIRECTION_DELAY_MIN +
                                 ((MENU_INPUT_PRESS_DIRECTION_DELAY_MAX - MENU_INPUT_PRESS_DIRECTION_DELAY_MIN)*
                                  (1.0f - press_direction_amplitude));

                        /* > Apply low pass filter */
                        if (current_time - last_press_direction_time > press_direction_delay)
                        {
                           menu_input->pointer.press_direction = press_direction;
                           last_press_direction_time = current_time;
                        }
                     }
                  }
               }
               else
               {
                  /* Pointer is stationary */
                  menu_input->pointer.delta              = 0;
                  menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;

                  /* Standard behaviour (on Android, at least) is to stop
                   * scrolling when the user touches the screen. We should
                   * therefore 'reset' y acceleration whenever the pointer
                   * is stationary - with two caveats:
                   * - We only disable scrolling if the pointer *remains*
                   *   stationary. If the pointer is held down then
                   *   subsequently moves, normal scrolling should resume
                   * - Halting the scroll immediately produces a very
                   *   unpleasant 'jerky' user experience. To avoid this,
                   *   we add a small delay between detecting a pointer
                   *   down event and forcing y acceleration to zero
                   * NOTE: Of course, we must also 'reset' y acceleration
                   * whenever the onscreen keyboard or a message box is
                   * shown */
                  if (  (!(menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
                      && (menu_input->pointer.press_duration > MENU_INPUT_Y_ACCEL_RESET_DELAY))
                      || (osk_active || messagebox_active))
                  {
                     menu_input->pointer.y_accel = 0.0f;
                     accel0                      = 0.0f;
                     accel1                      = 0.0f;
                     attenuate_y_accel           = false;
                  }
               }
            }
            else
            {
               /* No dpi info - just fallback to zero... */
               menu_input->pointer.delta              = 0;
               menu_input->pointer.y_accel         = 0.0f;
               menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
               accel0                              = 0.0f;
               accel1                              = 0.0f;
               attenuate_y_accel                   = false;
            }

            /* > Update remaining variables */
            menu_input->pointer.press_duration = current_time - start_time;
            last_pos                           = VIDEO_POS_PACK(x, y);
         }
      }
      else if (menu_press_device != MENU_POINTER_DISABLED)
      {
         /* Transition from select pressed to select unpressed */
         int16_t x;
         int16_t y;
         menu_ctx_pointer_t point;

         if (menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
         {
            /* Pointer has moved.
             * When using a touchscreen, releasing a press
             * resets the x/y position - so cannot use
             * current hardware x/y values. Instead, use
             * previous position from last time that a
             * press was active */
            x          = VIDEO_POS_X(last_pos);
            y          = VIDEO_POS_Y(last_pos);
         }
         else
         {
            /* Pointer is considered stationary,
             * so use start position */
            x          = VIDEO_POS_X(start_pos);
            y          = VIDEO_POS_Y(start_pos);
         }

         point.x       = x;
         point.y       = y;
         point.ptr     = menu_input->ptr;
         point.cbs     = cbs;
         point.entry   = &entry;
         point.action  = action;
         point.gesture = MENU_INPUT_GESTURE_NONE;

         /* A dialog owns the entire press, even if another input closes
          * it before release. Never send that release to the picker or
          * let a drag or a press from another screen answer a new box. */
         if (press_dialog || (messagebox_active && !osk_active &&
               (menu_st->dialog_st.confirm_cmd || menu_st->dialog_st.button_count)))
         {
            if (press_dialog && messagebox_active && !osk_active &&
                  press_epoch == menu_st->dialog_st.button_epoch &&
                  !(menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
            {
               if (menu_st->dialog_st.button_count)
               {
                  int hover = menu_st->dialog_st.button_hover;
                  menu_dialog_press(menu_st, hover >= 0 ? hover : 0);
               }
               else if (menu_st->dialog_st.confirm_cmd)
               {
                  bool ok = menu_st->dialog_st.confirm_hover_ok;
                  menu_input_pointer_close_messagebox(menu_st);
                  if (ok)
                     menu_dialog_confirm(menu_st);
                  else
                     menu_dialog_confirm_clear(menu_st);
               }
            }
         }
         else if (osk_active)
         {
            /* If pointer has been 'dragged', then it counts as
             * a miss. Only register 'release' event if pointer
             * has remained stationary.  A native panel owning the
             * line swallows the gesture outright - the enclosing
             * branch still runs so it does not fall through to
             * normal menu input. */
            if (     !input_osk_native_active()
                  && !(menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
            {
               if (     menu_st->driver_ctx
                     && menu_st->driver_ctx->osk_pointer_over_textbox
                     && menu_st->driver_ctx->osk_pointer_over_textbox(
                        menu_st->userdata, x, y, output_size))
                  input_driver_set_keyboard_textbox_focus(true);
               else
               {
                  menu_driver_ctl(RARCH_MENU_CTL_OSK_PTR_AT_POS, &point);
                  if (point.retcode > -1)
                  {
                     bool textbox_focus    = input_driver_keyboard_textbox_focus();
                     menu_st->osk_ptr     = point.retcode;
                     input_driver_set_keyboard_textbox_focus(false);
                     if (!textbox_focus)
                     {
                        bool show_osk_symbols = input_event_osk_show_symbol_pages(menu_st->driver_data);
                        input_driver_osk_press(
                              &menu_st->osk_idx,
                              point.retcode,
                              show_osk_symbols,
                              menu_st->osk_grid[menu_st->osk_ptr],
                              strlen(menu_st->osk_grid[menu_st->osk_ptr]));
                     }
                  }
               }
            }
         }
         /* Any gesture dismisses a plain message. */
         else if (messagebox_active)
            menu_input_pointer_close_messagebox(menu_st);
         /* Normal menu input */
         else
         {
            /* Detect gesture type. A mouse goes through here as well:
             * its left click is the tap. */
            if (!(menu_input->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
            {
               /* Pointer hasn't moved - check press duration */
               if (menu_input->pointer.press_duration
                     < MENU_INPUT_PRESS_TIME_SHORT)
                  point.gesture = MENU_INPUT_GESTURE_TAP;
               else if (menu_input->pointer.press_duration
                     < MENU_INPUT_PRESS_TIME_LONG)
                  point.gesture = MENU_INPUT_GESTURE_SHORT_PRESS;
               else
                  point.gesture = MENU_INPUT_GESTURE_LONG_PRESS;
            }
            else
            {
               /* Pointer has moved - check if this is a swipe */
               float dpi = menu ? menu_input_get_dpi(menu, p_disp,
                     output_size) : 0.0f;

               if (     (dpi > 0.0f)
                     && (menu_input->pointer.press_duration <
                      MENU_INPUT_SWIPE_TIMEOUT))
               {
                  uint16_t dpi_threshold_swipe         =
                        (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_SWIPE) + 0.5f);
                  uint16_t dpi_threshold_swipe_tangent =
                        (uint16_t)((dpi * MENU_INPUT_DPI_THRESHOLD_SWIPE_TANGENT) + 0.5f);

                  int16_t dx_start                     = x - VIDEO_POS_X(start_pos);
                  int16_t dy_start                     = y - VIDEO_POS_Y(start_pos);
                  uint16_t dx_start_right_final        = 0;
                  uint16_t dx_start_left_final         = 0;
                  uint16_t dy_start_up_final           = 0;
                  uint16_t dy_start_down_final         = 0;

                  /* Get final deltas */
                  if (dx_start > 0)
                     dx_start_right_final              = (uint16_t)dx_start;
                  else
                     dx_start_left_final               = (uint16_t)(dx_start * -1);

                  if (dy_start > 0)
                     dy_start_down_final               = (uint16_t)dy_start;
                  else
                     dy_start_up_final                 = (uint16_t)(dy_start * -1);

                  /* Swipe right */
                  if (     (dx_start_right_final > dpi_threshold_swipe)
                        && (dx_start_left_max    < dpi_threshold_swipe_tangent)
                        && (dy_start_up_max      < dpi_threshold_swipe_tangent)
                        && (dy_start_down_max    < dpi_threshold_swipe_tangent)
                     )
                     point.gesture = MENU_INPUT_GESTURE_SWIPE_RIGHT;
                  /* Swipe left */
                  else if (
                           (dx_start_right_max  < dpi_threshold_swipe_tangent)
                        && (dx_start_left_final > dpi_threshold_swipe)
                        && (dy_start_up_max     < dpi_threshold_swipe_tangent)
                        && (dy_start_down_max   < dpi_threshold_swipe_tangent)
                        )
                     point.gesture = MENU_INPUT_GESTURE_SWIPE_LEFT;
                  /* Swipe up */
                  else if (
                           (dx_start_right_max < dpi_threshold_swipe_tangent)
                        && (dx_start_left_max  < dpi_threshold_swipe_tangent)
                        && (dy_start_up_final  > dpi_threshold_swipe)
                        && (dy_start_down_max  < dpi_threshold_swipe_tangent)
                        )
                     point.gesture = MENU_INPUT_GESTURE_SWIPE_UP;
                  /* Swipe down */
                  else if (
                           (dx_start_right_max  < dpi_threshold_swipe_tangent)
                        && (dx_start_left_max   < dpi_threshold_swipe_tangent)
                        && (dy_start_up_max     < dpi_threshold_swipe_tangent)
                        && (dy_start_down_final > dpi_threshold_swipe)
                        )
                     point.gesture = MENU_INPUT_GESTURE_SWIPE_DOWN;
               }
            }

            /* Trigger a 'pointer up' event */
            menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
            ret = point.retcode;
         }

         /* Reset variables */
         start_pos                           = 0;
         last_pos                            = 0;
         dx_start_right_max                  = 0;
         dx_start_left_max                   = 0;
         dy_start_up_max                     = 0;
         dy_start_down_max                   = 0;
         last_press_direction_time           = 0;
         menu_input->pointer.press_duration  = 0;
         menu_input->pointer.press_direction = MENU_INPUT_PRESS_DIRECTION_NONE;
         menu_input->pointer.delta              = 0;
         menu_input->pointer.flags          &= ~(MENU_INP_PTR_FLG_DRAGGED);
      }
   }

   /* Adjust acceleration
    * > If acceleration has not been set on this frame,
    *   apply normal attenuation
    * > Decay steps run on elapsed time, one factor per
    *   MENU_INPUT_Y_ACCEL_DECAY_PERIOD us with the remainder
    *   carried, so a flick travels the same distance at
    *   every refresh rate */
   if (attenuate_y_accel)
   {
      retro_time_t elapsed = (current_time - y_accel_decay_time)
            + y_accel_decay_carry;
      /* Cap the step count so a long gap (menu closed,
       * dropped frames) costs bounded work; the residual
       * acceleration after 64 steps is already negligible */
      if (elapsed > (retro_time_t)MENU_INPUT_Y_ACCEL_DECAY_PERIOD * 64)
         elapsed = (retro_time_t)MENU_INPUT_Y_ACCEL_DECAY_PERIOD * 64;
      while (elapsed >= MENU_INPUT_Y_ACCEL_DECAY_PERIOD)
      {
         menu_input->pointer.y_accel *= MENU_INPUT_Y_ACCEL_DECAY_FACTOR;
         elapsed                     -= MENU_INPUT_Y_ACCEL_DECAY_PERIOD;
      }
      y_accel_decay_carry = elapsed;
   }
   else
      y_accel_decay_carry = 0;
   y_accel_decay_time = current_time;

   /* If select has been released, disable any existing
    * select inhibit */
   if (!(pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
      menu_input->select_inhibit   = false;

   /* Cancel */
   if (   !menu_input->cancel_inhibit
       && (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
       && !menu_pointer_cancel_held)
   {
      /* If currently showing a message box, close it */
      if (messagebox_active)
      {
         if (menu_st->dialog_st.button_count)
            menu_dialog_press(menu_st, 0);
         else
         {
            menu_input_pointer_close_messagebox(menu_st);
            menu_dialog_confirm_clear(menu_st);
         }
      }
      /* If onscreen keyboard is shown, send a 'backspace' */
      else if (osk_active)
         input_keyboard_event(true, '\x7f', '\x7f',
               0, RETRO_DEVICE_KEYBOARD);
#ifdef HAVE_REMOTE_RETROPAD
      else if (pad_preview.testing)
         pad_preview.testing = false;
#endif
      /* A right click on a file browser tile opens its actions. */
      else if (menu_input->pointer.type != MENU_POINTER_MOUSE ||
            !menu_tiles_right_click(pointer_hw_state->pos,
               menu_st->driver_ctx && menu_st->driver_ctx->set_texture
               ? p_disp->framebuf_dims : output_size))
      {
         size_t selection = menu_st->selection_ptr;
         ret = menu_entry_action(&entry, selection, MENU_ACTION_CANCEL);
      }
   }

   /* If cancel has been released, disable any existing
    * cancel inhibit */
   if (!(pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
      menu_input->cancel_inhibit = false;

   /* Block both wheel axes behind overlays, but keep the tilt edge
    * detectors below in sync while the keyboard or dialog is open. */
   if (!messagebox_active && !osk_active)
   {
      /* Each vertical wheel notch counts, even on consecutive frames. */
      /* > Up */
      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_UP)
      {
         if (!menu_input_wheel_scroll(menu_st, -1))
         {
            size_t selection = menu_st->selection_ptr;
            unsigned previous_steps = menu_st->scroll.steps;
            /* A wheel notch is one file/list step, not toolbar focus. */
            menu_st->scroll.steps = 1;
            ret              = menu_entry_action(
                  &entry, selection, MENU_ACTION_UP);
            menu_st->scroll.steps = previous_steps;
         }
      }

      /* > Down */
      if (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_DOWN)
      {
         if (!menu_input_wheel_scroll(menu_st, 1))
         {
            size_t selection = menu_st->selection_ptr;
            unsigned previous_steps = menu_st->scroll.steps;
            /* A wheel notch is one file/list step, not toolbar focus. */
            menu_st->scroll.steps = 1;
            ret              = menu_entry_action(
                  &entry, selection, MENU_ACTION_DOWN);
            menu_st->scroll.steps = previous_steps;
         }
      }

      /* A held wheel tilt can toggle rapidly. Rate-limit its edges. */
      /* > Left */
      if (     (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_LEFT)
            && !last_left_pressed)
      {
         if (current_time - last_left_action_time
               > MENU_INPUT_HORIZ_WHEEL_DELAY)
         {
            size_t selection      = menu_st->selection_ptr;
            last_left_action_time = current_time;
            ret                   = menu_entry_action(
                  &entry, selection, MENU_ACTION_LEFT);
         }
      }

      /* > Right */
      if (
               (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_RIGHT)
            && !last_right_pressed)
      {
         if (current_time - last_right_action_time
               > MENU_INPUT_HORIZ_WHEEL_DELAY)
         {
            size_t selection       = menu_st->selection_ptr;
            last_right_action_time = current_time;
            ret                    = menu_entry_action(
                  &entry, selection, MENU_ACTION_RIGHT);
         }
      }
   }

   menu_press_device = (pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_SELECT)
         ? menu_input->pointer.type : MENU_POINTER_DISABLED;
   menu_pointer_cancel_held = ((pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) > 0);
   last_left_pressed   = ((pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_LEFT)   > 0);
   last_right_pressed  = ((pointer_hw_state->flags & MENU_INP_PTR_FLG_PRESS_RIGHT)  > 0);

   return ret;
}

/* The camera preview: one thumbnail at a time, which the menu driver
 * shows while Settings > Camera > Preview is selected. */
static void menu_camera_preview_planar(void *user,
      const struct retro_camera_planar_frame *f)
{
   unsigned yuv = 0;
   if (f->flags & RETRO_CAMERA_PLANAR_FULL_RANGE)
      yuv |= IMAGE_YUV_FLAG_FULL_RANGE;
   if (f->flags & RETRO_CAMERA_PLANAR_BT709)
      yuv |= IMAGE_YUV_FLAG_BT709;
   if (VIDEO_SCALE_FITS(f->width, f->height))
      gfx_thumbnail_live_planes((gfx_thumbnail_t*)user, f->planes,
            f->strides, (unsigned)f->chroma_step,
            VIDEO_SCALE_PACK(f->width, f->height), yuv, f->rotation);
}

static void menu_camera_preview_raw(void *user, const uint32_t *buf,
      unsigned width, unsigned height, size_t pitch)
{
   if (VIDEO_SCALE_FITS(width, height))
      gfx_thumbnail_live_pixels((gfx_thumbnail_t*)user, buf,
            VIDEO_SCALE_PACK(width, height), pitch);
}

/* The thumbnail reset: the camera goes with it. */
static void menu_camera_preview_end(void *user)
{
   (void)user;
   menu_camera_full = false;
   menu_camera_thumb = NULL;
   menu_camera_state = CAMERA_PREVIEW_OFF;
   camera_driver_preview_close();
}

bool menu_camera_preview_fullscreen(void)
{
   return menu_camera_full;
}

bool menu_camera_preview_selected(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   menu_rows_t *list          = MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(
         menu_st, 0);
   menu_file_list_cbs_t *cbs;
   if (!list || menu_st->selection_ptr >= list->size)
      return false;
   cbs = (menu_file_list_cbs_t*)list->list[menu_st->selection_ptr].actiondata;
   if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_CAMERA_PREVIEW)
      return true;
   menu_camera_full = false;
   return false;
}

enum camera_preview_state menu_camera_preview_frame(gfx_thumbnail_t *thumbnail)
{
   if (menu_camera_thumb != thumbnail)
   {
      camera_preview_sink_t sink;
      sink.planar = menu_camera_preview_planar;
      sink.raw    = menu_camera_preview_raw;
      sink.user   = thumbnail;
      gfx_thumbnail_live_begin(thumbnail, menu_camera_preview_end, NULL);
      menu_camera_thumb = thumbnail;
      menu_camera_state = CAMERA_PREVIEW_OFF;
      camera_driver_preview_open(&sink);
   }

   return menu_camera_preview_poll();
}

enum camera_preview_state menu_camera_preview_poll(void)
{
   enum camera_preview_state state = camera_driver_preview_poll();
   enum msg_hash_enums msg         = MSG_UNKNOWN;
   if (state != CAMERA_PREVIEW_SHARED && state != CAMERA_PREVIEW_OWN)
      menu_camera_full = false;
   if (state != menu_camera_state)
   {
      switch (state)
      {
         case CAMERA_PREVIEW_DISALLOWED:
            msg = MSG_CAMERA_PREVIEW_DISALLOWED;
            break;
         case CAMERA_PREVIEW_FAILED:
            msg = MSG_CAMERA_PREVIEW_FAILED;
            break;
         case CAMERA_PREVIEW_CORE_IDLE:
            msg = MSG_CAMERA_PREVIEW_CORE_IDLE;
            break;
         default:
            break;
      }
      if (msg != MSG_UNKNOWN)
      {
         const char *s = msg_hash_to_str(msg);
         runloop_msg_queue_push(s, strlen(s), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
      menu_camera_state = state;
   }
   return state;
}

bool menu_camera_preview_update(gfx_thumbnail_t *thumbnail)
{
   if (menu_camera_preview_selected())
   {
      menu_camera_preview_frame(thumbnail);
      return !menu_camera_full;
   }
   if (thumbnail->status != GFX_THUMBNAIL_STATUS_UNKNOWN)
      gfx_thumbnail_reset(thumbnail);
   return false;
}

void menu_camera_preview_draw(gfx_thumbnail_t *thumbnail, void *userdata,
      unsigned video_dims, float x, float y, unsigned dims)
{
   static float black[16] = {
      0.0f, 0.0f, 0.0f, 1.0f,
      0.0f, 0.0f, 0.0f, 1.0f,
      0.0f, 0.0f, 0.0f, 1.0f,
      0.0f, 0.0f, 0.0f, 1.0f,
   };
   static const gfx_media_view_t view = {0};
   gfx_display_draw_quad(disp_get_ptr(), userdata, video_dims, x, y, dims,
         video_dims, black, NULL);
   if (thumbnail->status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      return;
   if (menu_camera_full)
      gfx_thumbnail_draw_media(&view, true, userdata, video_dims,
            thumbnail, x, y, dims, 1.0f, NULL);
   else
      gfx_thumbnail_draw(userdata, video_dims, thumbnail, x, y, dims,
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
}

void menu_camera_preview_stop(void)
{
   menu_camera_full = false;
   if (menu_camera_thumb)
      gfx_thumbnail_reset(menu_camera_thumb);
   /* A driver's own sink (RGUI) */
   camera_driver_preview_close();
   menu_camera_state = CAMERA_PREVIEW_OFF;
}

#ifdef HAVE_REMOTE_RETROPAD
static void remote_pad_address_cb(void *userdata, const char *line)
{
   if (line && *line && !input_remote_pad_start(line))
   {
      const char *msg = msg_hash_to_str(MSG_REMOTE_PAD_INVALID);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   menu_input_dialog_end();
}

bool menu_remote_pad_prompt(const char *initial)
{
   menu_input_ctx_line_t line = {0};
   static char prompt[256];
   snprintf(prompt, sizeof(prompt), "%s (IPv4[:55400])",
         msg_hash_to_str(MSG_REMOTE_PAD_ADDRESS));
   line.label         = prompt;
   line.label_setting = "no_setting";
   line.cb            = remote_pad_address_cb;
   if (initial)
   {
      line.dialog_type  = MENU_INPUT_DIALOG_TYPE_EDIT;
      line.initial_text = initial;
   }
   return menu_input_dialog_start(&line);
}

#ifdef HAVE_RQR
static bool remote_pad_qr_open, remote_pad_qr_pressed;
static bool remote_pad_scanning;

static size_t remote_pad_qr_write(char *out, size_t size, void *ctx)
{
   return strlcpy(out, (const char*)ctx, size);
}

static void remote_pad_qr_read(char *text, void *ctx)
{
   if (text && strlen(text) < 32 && !text[strspn(text, "0123456789.:")])
      strlcpy((char*)ctx, text, 32);
}

bool menu_remote_pad_qr(const char *target)
{
   if (!menu_qr_open(target ? remote_pad_qr_write : NULL, (void*)target))
      return false;
   remote_pad_qr_open = true;
   remote_pad_qr_pressed = true;
   remote_pad_scanning = !target;
   if (remote_pad_scanning)
      menu_qr_request_paste(true);
   else
   {
      const char *msg = msg_hash_to_str(MSG_REMOTE_PAD_CLOSE);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   return true;
}

static void remote_pad_qr_close(void)
{
   if (remote_pad_qr_open)
      menu_qr_close();
   remote_pad_qr_open = false;
}

static void remote_pad_qr_input(struct menu_state *menu_st, enum menu_action action)
{
   char address[32] = {0};
   unsigned flags = menu_st->input_pointer_hw_state.flags;
   bool down = (flags & (MENU_INP_PTR_FLG_PRESS_SELECT | MENU_INP_PTR_FLG_PRESS_CANCEL)) != 0;
   bool cancel = action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK
         || (down && !remote_pad_qr_pressed) || !menu_qr_active();
   remote_pad_qr_pressed = down;
   if (cancel)
      remote_pad_qr_close();
   else if (remote_pad_scanning && (menu_qr_consume(remote_pad_qr_read, address)
            || !menu_qr_scan_pending()))
   {
      remote_pad_qr_close();
      /* A scanned address is only a suggestion. The user submits it. */
      menu_remote_pad_prompt(*address ? address : NULL);
   }
}
#endif
#endif

#ifdef HAVE_RQR
#include "menu_profile_qr.inc"
#endif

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
      bool on)
{
   /* TODO/FIXME - retroarch_main_quit calls menu_driver_toggle -
    * we might have to redesign this to avoid EXXC_BAD_ACCESS errors
    * on OSX - for now we work around this by checking if the settings
    * struct is NULL
    */
   video_driver_t *current_video      = (video_driver_t*)curr_video_data;
#ifdef HAVE_MICROPHONE
   bool menu_pause_libretro           = false;
#endif
   runloop_state_t *runloop_st        = runloop_state_get_ptr();
   struct menu_state *menu_st         = &menu_driver_state;
   bool runloop_shutdown_initiated    = (runloop_st->flags &
         RUNLOOP_FLAG_SHUTDOWN_INITIATED) ? true : false;
#ifdef HAVE_OVERLAY
   bool input_overlay_hide_in_menu    = false;
   bool input_overlay_enable          = false;
#endif
   bool video_adaptive_vsync          = false;
   bool video_scanline_sync           = false;
   bool video_vsync                   = false;
   bool video_frame_delay_auto        = false;

   if (!on)
      menu_quick_hide();
#ifdef HAVE_OVERLAY
#ifdef HAVE_GFX_WIDGETS
   if (!on)
   {
      if (widget_palette_open())
         color_grid.draft = NULL;
      retro_atomic_store_release_int(&widget_anchor, 0);
   }
#endif
   if (!on && overlay_canvas.selection)
   {
      bool trial = overlay_canvas.trial;
      overlay_canvas_close();
      if (trial && menu_st->overlay_canvas_direct && !runloop_shutdown_initiated)
      {
         menu_st->overlay_canvas_direct = false;
         menu_entries_pop_stack(&menu_st->selection_ptr, 0, true);
      }
   }
#endif
#ifdef HAVE_RQR
   if (!on)
   {
      profile_qr_close();
      profile_qr_forget();
   }
#endif
#ifdef HAVE_REMOTE_RETROPAD
   if (!on)
   {
#ifdef HAVE_RQR
      remote_pad_qr_close();
#endif
      menu_pad_stop_sensors();
      pad_preview.visible = pad_preview.testing = false;
      input_remote_pad_find_close();
      input_remote_pad_stop(false);
   }
#endif

   if (settings)
   {
#ifdef HAVE_MICROPHONE
#ifdef HAVE_NETWORKING
      menu_pause_libretro             = settings->bools.menu_pause_libretro
            && netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL);
#else
      menu_pause_libretro             = settings->bools.menu_pause_libretro;
#endif
#endif
#ifdef HAVE_OVERLAY
      input_overlay_hide_in_menu      = settings->bools.input_overlay_hide_in_menu;
      input_overlay_enable            = settings->bools.input_overlay_enable;
#endif
      video_adaptive_vsync            = settings->bools.video_adaptive_vsync;
      video_scanline_sync             = settings->bools.video_scanline_sync;
      video_vsync                     = settings->bools.video_vsync;
      video_frame_delay_auto          = settings->bools.video_frame_delay_auto;
   }

   if (on)
   {
#ifdef HAVE_CONFIGFILE
      /* Opening only: closing must not cost the resumed game a read */
      config_baseline_menu_open();
#endif
#ifdef HAVE_LAKKA
      set_cpu_scaling_signal(CPUSCALING_EVENT_FOCUS_MENU);
#endif
#ifdef HAVE_OVERLAY
      /* If an overlay was displayed before the toggle
       * and overlays are disabled in menu, need to
       * inhibit 'select' input */
      if (input_overlay_hide_in_menu)
      {
         if (input_overlay_enable && overlay_alive)
         {
            /* Inhibits pointer 'select' and 'cancel' actions
             * (until the next time 'select'/'cancel' are released) */
            menu_input->select_inhibit = true;
            menu_input->cancel_inhibit = true;
         }
      }
#endif
#ifdef HAVE_OPENXR
      /* A laser press the menu closed on ended there: its release in
       * the menu opened again is no click. */
      if (     menu_input_headset_drives
            && (menu_st->input_pointer_hw_state.flags
               & MENU_INP_PTR_FLG_PRESS_SELECT))
      {
         menu_st->input_pointer_hw_state.flags &=
               ~MENU_INP_PTR_FLG_PRESS_SELECT;
         menu_input->select_inhibit = true;
      }
#endif
   }
   else
   {
#ifdef HAVE_LAKKA
      set_cpu_scaling_signal(CPUSCALING_EVENT_FOCUS_CORE);
#endif
#ifdef HAVE_OVERLAY
      /* Inhibits pointer 'select' and 'cancel' actions
       * (until the next time 'select'/'cancel' are released) */
      menu_input->select_inhibit      = false;
      menu_input->cancel_inhibit      = false;
#endif
   }

   if (menu_driver_alive)
   {
      video_adaptive_vsync          = video_adaptive_vsync
            && video_driver_test_all_flags(GFX_CTX_FLAGS_ADAPTIVE_VSYNC);

#ifdef WIIU
      /* Enable burn-in protection menu is running */
      IMEnableDim();
#endif

      menu_st->flags               |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;

      /* The window may have changed monitor, or its monitor mode,
       * since the menu was last up; Menu Frame Rate's 'Display Rate'
       * reads it again */
      video_driver_window_output_changed();

      /* Menu should always run with swap interval 1 if vsync is on.
       * current_video can be NULL when the toggle runs while video is
       * torn down or failed to initialize (shutdown paths - see the
       * settings workaround above - and display loss on TV boxes). */
      if (     video_vsync
            && !video_scanline_sync
            && current_video
            && current_video->set_nonblock_state)
         current_video->set_nonblock_state(
               video_driver_data,
               false,
               video_adaptive_vsync,
               1);

      /* Stop all rumbling before entering the menu. */
      command_event(CMD_EVENT_RUMBLE_STOP, NULL);

      /* Audio keeps running behind the menu: the runloop feeds the
       * device silence while the core is paused, and menu sounds, the
       * mixer and thumbnail video playback all mix into that stream.
       * Only the microphone is stopped. */
#ifdef HAVE_MICROPHONE
      if (menu_pause_libretro)
         command_event(CMD_EVENT_MICROPHONE_STOP, NULL);
#endif

      /* Override keyboard callback to redirect to menu instead.
       * We'll use this later for something ... */

      if (key_event && frontend_key_event)
      {
         *frontend_key_event          = *key_event;
         *key_event                   = menu_input_key_event;

         runloop_st->frame_time_last  = 0;
      }
   }
   else
   {
#ifdef WIIU
      /* Disable burn-in protection while core is running; this is needed
       * because HID inputs don't count for the purpose of Wii U
       * power-saving. */
      IMDisableDim();
#endif

      if (!runloop_shutdown_initiated)
         driver_set_nonblock_state();

#ifdef HAVE_MICROPHONE
      if (menu_pause_libretro)
         command_event(CMD_EVENT_MICROPHONE_START, NULL);
#endif

      /* Restore libretro keyboard callback. */
      if (key_event && frontend_key_event)
         *key_event = *frontend_key_event;
   }

   /* Ignore frame delay target temporarily */
   if (video_frame_delay_auto)
      video_state_get_ptr()->frame_delay_pause = true;
}

/* A playlist's action page doubles as the Quick Menu only for the
 * running entry. Row order and visibility are user configurable. */
bool menu_quick_playlist_running(const menu_handle_t *menu)
{
   return menu && *menu->deferred_path &&
         !retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL) &&
         string_is_equal(menu->deferred_path, path_get(RARCH_PATH_CONTENT));
}

static bool menu_quick_root_label(const char *label, const menu_handle_t *menu)
{
   return string_is_equal(label, MENU_ENUM_LABEL_CONTENT_SETTINGS_STR) ||
         (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR) &&
          menu_quick_playlist_running(menu));
}

size_t menu_quick_stack_root(const menu_rows_t *stack, const menu_handle_t *menu)
{
   size_t depth = stack ? stack->size : 0;
   for (; depth; depth--)
      if (menu_quick_root_label(stack->list[depth-1].label, menu))
         return depth;
   return 0;
}

/* Shared by the menu hotkey and CMD_EVENT_MENU_TOGGLE. Other callers
 * of retroarch_menu_running() may be opening a specific page. */
void menu_driver_open_from_game(void)
{
   struct menu_state *st = &menu_driver_state;
   const runloop_state_t *runloop = runloop_state_get_ptr();
   const menu_rows_t *stack = st->entries.list ? MENU_LIST_GET(st->entries.list, 0) : NULL;

   if (     stack && stack->size && st->driver_data
         && runloop->current_core_type == CORE_TYPE_PLAIN
         && (runloop->flags & RUNLOOP_FLAG_CORE_RUNNING)
         && !config_get_ptr()->bools.menu_quick_classic
         && !runloop->content_switching && !task_content_load_pending()
         && !(st->flags & (MENU_ST_FLAG_IS_BINDING | MENU_ST_FLAG_PENDING_QUICK_MENU
               | MENU_ST_FLAG_PENDING_CLOSE_CONTENT | MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH
               | MENU_ST_FLAG_PENDING_CONFIG_REPLACE))
         && !menu_input_dialog_get_display_kb()
         && !BIT64_GET(st->driver_data->state, MENU_STATE_RENDER_MESSAGEBOX))
   {
      /* Back may have left the Quick Menu. Push it over that page
       * without duplicating an existing Quick Menu or its children. */
      if (!menu_quick_stack_root(stack, st->driver_data))
         st->flags |= MENU_ST_FLAG_PENDING_QUICK_MENU;
   }
   retroarch_menu_running();
}

void retroarch_menu_running(void)
{
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   video_driver_state_t *video_st  = video_state_get_ptr();
   settings_t *settings            = config_get_ptr();
#ifdef HAVE_OVERLAY
   bool input_overlay_hide_in_menu = settings->bools.input_overlay_hide_in_menu;
#endif
#ifdef HAVE_AUDIOMIXER
   bool audio_enable_menu          = settings->bools.audio_enable_menu;
   bool audio_enable_menu_bgm      = settings->bools.audio_enable_menu_bgm;
#endif
   struct menu_state *menu_st      = &menu_driver_state;
   menu_handle_t *menu             = menu_st->driver_data;
   menu_input_t *menu_input        = &menu_st->input_state;

   menu_event_starts_afresh = true;

   if (menu)
   {
#ifdef HAVE_NETWORKING
      bool menu_pause_libretro = settings->bools.menu_pause_libretro
            && netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL);
#else
      bool menu_pause_libretro = settings->bools.menu_pause_libretro;
#endif
      /* Ramp core audio down before the driver toggle, which can take long
       * enough to matter; here because the hotkey path does not go through
       * CMD_EVENT_MENU_TOGGLE. Only when the runloop will in fact stop the
       * core: under netplay it keeps running behind the menu. */
      if (menu_pause_libretro)
         audio_driver_pause_fade(true);

      if (menu->driver_ctx && menu->driver_ctx->toggle)
         menu->driver_ctx->toggle(menu->userdata, true);

      if (!(menu_st->flags & MENU_ST_FLAG_ALIVE))
      {
         menu_event_opens             = true;
         /* Before the first frame that can draw the clock */
         menu_timedate_capture_ampm();
         menu_st->timedate_zone_order = (uint8_t)menu_timedate_host_order();
      }
      menu_st->flags |= MENU_ST_FLAG_ALIVE;
      menu_driver_drop_accept(true);
      menu_driver_toggle(
            video_st->current_video,
            video_st->data,
            menu,
            menu_input,
            settings,
            (menu_st->flags & MENU_ST_FLAG_ALIVE) ? true : false,
#ifdef HAVE_OVERLAY
            input_driver_overlay_alive(),
#else
            false,
#endif
            &runloop_st->key_event,
            &runloop_st->frontend_key_event,
            true);
   }

   /* Prevent stray input */
   input_driver_hold_held_input();

#ifdef HAVE_AUDIOMIXER
   if (audio_enable_menu && audio_enable_menu_bgm)
      audio_driver_mixer_play_menu_sound_looped(AUDIO_MIXER_SYSTEM_SLOT_BGM);
#endif

   /* Ensure that game focus mode is disabled when
    * running the menu (note: it is not currently
    * possible for game focus to be enabled at this
    * point, but must safeguard against future changes) */
   if (input_driver_game_focus_enabled())
   {
      enum input_game_focus_cmd_type game_focus_cmd = GAME_FOCUS_CMD_OFF;
      command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &game_focus_cmd);
   }

   /* Ensure that menu screensaver is disabled when
    * first switching to the menu */
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      menu_st->flags &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
      if (menu_st->driver_ctx->environ_cb)
         menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
                  NULL, menu_st->userdata);
   }
   menu_st->input_last_time_us = cpu_features_get_time_usec();

#ifdef HAVE_OVERLAY
   if (input_overlay_hide_in_menu)
      command_event(CMD_EVENT_OVERLAY_UNLOAD, NULL);
#endif
}

void retroarch_menu_running_finished(bool quit)
{
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   video_driver_state_t*video_st   = video_state_get_ptr();
   settings_t *settings            = config_get_ptr();
   struct menu_state *menu_st      = &menu_driver_state;
   menu_handle_t *menu             = menu_st->driver_data;
   menu_input_t *menu_input        = &menu_st->input_state;

   /* Only allow toggling menu off with a proper core */
   if (runloop_st->current_core_type == CORE_TYPE_DUMMY && !quit)
      return;

   if (menu)
   {
      if (menu->driver_ctx && menu->driver_ctx->toggle)
         menu->driver_ctx->toggle(menu->userdata, false);

      /* A hidden menu shows no preview, and keeps no camera open. */
      menu_camera_preview_stop();
      menu_st->volume_preview_until = 0;
      menu_st->flags &= ~MENU_ST_FLAG_ALIVE;
      menu_driver_drop_accept(false);
      /* Ramp the core's first frames back up. Not when quitting - nothing
       * is coming back. Not gated on menu_pause_libretro: the setting can be
       * turned off from inside the menu it paused, and a resume with no
       * pause behind it does nothing. */
      if (!quit)
         audio_driver_pause_fade(false);
      menu_driver_toggle(
            video_st->current_video,
            video_st->data,
            menu,
            menu_input,
            settings,
            menu_st->flags & MENU_ST_FLAG_ALIVE,
#ifdef HAVE_OVERLAY
            input_driver_overlay_alive(),
#else
            false,
#endif
            &runloop_st->key_event,
            &runloop_st->frontend_key_event,
            false);
   }

   /* What is held as the menu closes does nothing more, in the menu or
    * in the content, until it is let go */
   input_driver_hold_held_input();

   if (!quit)
   {
      /* The menu paces itself through the frame limit; running
       * content gets its fast-forward limit back. Paused content keeps
       * the display-rate limit the pause set, and unpausing restores it. */
      if (!(runloop_st->flags & RUNLOOP_FLAG_PAUSED))
         command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);

#ifdef HAVE_AUDIOMIXER
      /* Stop menu background music before we exit the menu */
      if (     settings
            && settings->bools.audio_enable_menu
            && settings->bools.audio_enable_menu_bgm
         )
         audio_driver_mixer_stop_stream(AUDIO_MIXER_SYSTEM_SLOT_BGM);
#endif

      /* Enable game focus mode, if required */
      if (runloop_st->current_core_type != CORE_TYPE_DUMMY)
      {
         enum input_auto_game_focus_type auto_game_focus_type = settings
            ? (enum input_auto_game_focus_type)settings->uints.input_auto_game_focus
            : AUTO_GAME_FOCUS_OFF;

         if (      (auto_game_focus_type == AUTO_GAME_FOCUS_ON)
               || ((auto_game_focus_type == AUTO_GAME_FOCUS_DETECT)
               && input_driver_game_focus_core_requested()))
         {
            enum input_game_focus_cmd_type game_focus_cmd = GAME_FOCUS_CMD_ON;
            command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &game_focus_cmd);
         }
      }

#if HAVE_RUNAHEAD
      /* Preemptive Frames isn't run behind the menu,
       * so its savestate buffer is out of date. */
      if (!settings->bools.menu_pause_libretro)
         command_event(CMD_EVENT_PREEMPT_RESET_BUFFER, NULL);
#endif
   }

   /* Ensure that menu screensaver is disabled when
    * switching off the menu */
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      menu_st->flags &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
      if (menu_st->driver_ctx->environ_cb)
         menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
                  NULL, menu_st->userdata);
   }
   if (video_st->poke && video_st->poke->set_texture_enable)
      video_st->poke->set_texture_enable(video_st->data,
            false, false);
#ifdef HAVE_OVERLAY
   if (menu_st->overlay_reload_pending
         || (settings && settings->bools.input_overlay_hide_in_menu))
   {
      menu_st->overlay_reload_pending = false;
      if (!quit && settings)
         input_overlay_init();
   }
#endif
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static void menu_shader_manager_free(void)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   if (video_st->menu_driver_shader)
      free(video_st->menu_driver_shader);
   video_st->menu_driver_shader = NULL;
}
#endif

bool menu_driver_ctl(enum rarch_menu_ctl_state state, void *data)
{
   struct menu_state    *menu_st  = &menu_driver_state;

   switch (state)
   {
      case RARCH_MENU_CTL_SET_PENDING_QUICK_MENU:
         {
            bool flush_stack = !data ? true : *((bool *)data);
            if (flush_stack)
               menu_entries_flush_stack(NULL, MENU_SETTINGS);
            menu_st->flags |= MENU_ST_FLAG_PENDING_QUICK_MENU;
         }
         break;
      case RARCH_MENU_CTL_DEINIT:
         menu_displaylist_filebrowser_deinit();
         menu_displaylist_staged_deinit();
         if (menu_media_launch_browsing || (menu_driver_media_startup_token() & 1))
            menu_driver_media_open(NULL);
         menu_tiles_reset();
#ifdef HAVE_CORE_GRID
         core_grid_reset();
         core_sidebar_clear();
#endif
         if (     menu_st->driver_ctx
               && menu_st->driver_ctx->context_destroy)
            menu_st->driver_ctx->context_destroy(menu_st->userdata);

         /* Retired previews must finish before the video device goes,
          * including when the menu itself is being reused. */
         gfx_thumbnail_anim_worker_deinit();

         if (menu_st->flags & MENU_ST_FLAG_DATA_OWN)
            return true;

         menu_session_setup_deinit();
         gfx_thumbnail_parked_free();

         /* Abandon a pending deferred playlist parse before the
          * cache it would install goes away. */
         playlist_init_cached_defer_abort();
         playlist_free_cached();
         gfx_thumbnail_results_deinit();

         /* End any in-flight background directory walk and drop an
          * unconsumed listing; late completions become no-ops. */
         menu_dirwalk_cancel();
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         menu_shader_manager_free();
#endif
#ifdef HAVE_NETWORKING
         core_updater_list_free_cached();
#endif
#if defined(HAVE_MENU)
#if defined(HAVE_LIBRETRODB)
         /* Abandon any in-flight explore menu initialisation and
          * database info scan rather than blocking teardown until
          * they finish - a full-file database scan is seconds of
          * frozen UI on slow storage, and this path runs while the
          * user is looking at the menu.  Both tasks build into
          * their own handles and install only from their main-thread
          * callbacks, so the state freed just below is not something
          * a worker can still be writing to; the cancels bump a
          * generation that makes any completion already in flight
          * install nothing. */
         menu_explore_cancel_init_task();
         menu_explore_free();

         menu_dbinfo_cancel_task();
         menu_dbinfo_cache_free();
#endif
         menu_contentless_cores_free();
#endif

         if (menu_st->driver_data)
         {
            unsigned i;
            gfx_display_t *p_disp         = disp_get_ptr();

            menu_st->scroll.acceleration  = 0;
            menu_st->selection_ptr        = 0;
            menu_st->contentless_core_ptr = 0;
            menu_st->scroll.index_size    = 0;

            menu_contentless_cores_flush_runtime();

            for (i = 0; i < SCROLL_INDEX_SIZE; i++)
               menu_st->scroll.index_list[i] = 0;

            memset(&menu_st->input_state, 0, sizeof(menu_input_t));
            memset(&menu_st->input_pointer_hw_state, 0, sizeof(menu_input_pointer_hw_state_t));

            menu_camera_preview_stop();
            if (     menu_st->driver_ctx
                  && menu_st->driver_ctx->free)
               menu_st->driver_ctx->free(menu_st->userdata);

            if (menu_st->userdata)
               free(menu_st->userdata);
            menu_st->userdata = NULL;
            p_disp->scale_policy = NULL;

#ifndef HAVE_DYNAMIC
            if (frontend_driver_has_fork())
#endif
            {
               rarch_system_info_t *sys_info = &runloop_state_get_ptr()->system;
               libretro_free_system_info(&sys_info->info);
               memset(&sys_info->info, 0, sizeof(struct retro_system_info));
            }

            menu_entries_settings_deinit(menu_st);
            if (menu_st->entries.list)
               menu_list_free(menu_st->driver_ctx, menu_st->entries.list);
            menu_st->entries.list           = NULL;

            /* Every list of the menu's is gone; with no other left, the
             * chunks behind their rows go back to libc here. */
            menu_cbs_pool_deinit();
#ifdef HAVE_NETWORKING
            menu_http_movie_deinit();
#endif
            menu_driver_drop_accept(false);
            /* Same point in teardown: every node has been released, so
             * nothing is still sharing a fullpath. */
            menu_str_cache_flush();

            /* After the lists, not before them.  menu_list_free()
             * dispatches each driver's list_free hook, and those reach
             * gfx_animation_kill_by_tag() -- directly in
             * xmb_list_clear(), and again through gfx_thumbnail_reset()
             * when a node owns an icon.  The hooks must finish cancelling
             * their tweens before the animation state is released.  The same ordering puts gfx_display_free()
             * after the texture unloads those hooks perform. */
            gfx_animation_deinit();
            gfx_display_free();

            if (menu_st->thumbnail_path_data)
               free(menu_st->thumbnail_path_data);
            menu_st->thumbnail_path_data    = NULL;

            if (menu_st->driver_data->core_buf)
               free(menu_st->driver_data->core_buf);
            menu_st->driver_data->core_buf  = NULL;

            if (menu_st->driver_data->core_dirs_buf)
               free(menu_st->driver_data->core_dirs_buf);
            menu_st->driver_data->core_dirs_buf = NULL;

            menu_st->flags &= ~(MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                              | MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH);
            menu_st->entries.begin               = 0;

            command_event(CMD_EVENT_HISTORY_DEINIT, NULL);
            retroarch_favorites_deinit();

            menu_st->dialog_st.pending_push  = false;
            menu_st->dialog_st.current_id    = 0;
            menu_st->dialog_st.current_type  = MENU_DIALOG_NONE;

            free(menu_st->driver_data);
         }
         menu_st->driver_data = NULL;
         break;
      case RARCH_MENU_CTL_POINTER_DOWN:
         {
            menu_ctx_pointer_t *point = (menu_ctx_pointer_t*)data;
            unsigned dims           = menu_st->driver_ctx
               && menu_st->driver_ctx->set_texture && !menu_tiles_touch_active()
               ? disp_get_ptr()->framebuf_dims
               : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
            menu_pointer_outside_press = (unsigned)point->x >= VIDEO_SCALE_W(dims)
               || (unsigned)point->y >= VIDEO_SCALE_H(dims);
#ifdef HAVE_REMOTE_RETROPAD
            pad_preview.pointer_pressed = pad_preview.testing && !menu_pointer_outside_press;
#endif
            if (menu_pointer_outside_press)
            {
               point->retcode = 0;
               return false;
            }
#ifdef HAVE_REMOTE_RETROPAD
            if (pad_preview.testing)
            {
               point->retcode = 0;
               return true;
            }
#endif
            if (menu_tiles_pointer(point->x, point->y, dims, true, MENU_INPUT_GESTURE_NONE, &point->retcode))
               return true;
            if (!menu_st->driver_ctx || !menu_st->driver_ctx->pointer_down)
            {
               point->retcode = 0;
               return false;
            }
            point->retcode = menu_st->driver_ctx->pointer_down(
                  menu_st->userdata,
                  point->x, point->y, point->ptr,
                  point->cbs, point->entry, point->action);
         }
         break;
      case RARCH_MENU_CTL_POINTER_UP:
         {
            menu_ctx_pointer_t *point = (menu_ctx_pointer_t*)data;
            unsigned dims           = menu_st->driver_ctx
               && menu_st->driver_ctx->set_texture && !menu_tiles_touch_active()
               ? disp_get_ptr()->framebuf_dims
               : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
#ifdef HAVE_REMOTE_RETROPAD
            /* Consume the matching release even if Back closed the test
             * while the finger or mouse button was still down. */
            if (pad_preview.pointer_pressed || pad_preview.testing)
            {
               if (pad_preview.pointer_pressed
                     && (unsigned)point->x < VIDEO_SCALE_W(dims)
                     && (unsigned)point->y < VIDEO_SCALE_H(dims)
                     && (point->gesture == MENU_INPUT_GESTURE_TAP
                        || point->gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
                  pad_preview.testing = false;
               pad_preview.pointer_pressed = false;
               menu_pointer_outside_press = false;
               point->retcode = 0;
               return true;
            }
#endif
            if (menu_pointer_outside_press)
            {
               menu_pointer_outside_press = false;
               point->retcode = 0;
               return false;
            }
            if ((unsigned)point->x >= VIDEO_SCALE_W(dims)
                  || (unsigned)point->y >= VIDEO_SCALE_H(dims))
            {
               point->retcode = 0;
               return false;
            }
            if (menu_tiles_pointer(point->x, point->y, dims, false, point->gesture, &point->retcode))
               return true;
            if (!menu_st->driver_ctx || !menu_st->driver_ctx->pointer_up)
            {
               point->retcode = 0;
               return false;
            }
#ifdef HAVE_OVERLAY
            menu_st->overlay_parameter_left = (unsigned)point->x < VIDEO_SCALE_W(dims) / 2;
#endif
            point->retcode = menu_st->driver_ctx->pointer_up(
                  menu_st->userdata,
                  point->x, point->y, point->ptr,
                  point->gesture,
                  point->cbs, point->entry, point->action);
#ifdef HAVE_OVERLAY
            menu_st->overlay_parameter_left = false;
#endif
         }
         break;
      case RARCH_MENU_CTL_OSK_PTR_AT_POS:
         {
            unsigned output_size      =
               video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
            menu_ctx_pointer_t *point = (menu_ctx_pointer_t*)data;
            if (!menu_st->driver_ctx || !menu_st->driver_ctx->osk_ptr_at_pos)
            {
               point->retcode = 0;
               return false;
            }
            point->retcode = menu_st->driver_ctx->osk_ptr_at_pos(
                  menu_st->userdata,
                  point->x, point->y, output_size);
         }
         break;
      case MENU_NAVIGATION_CTL_CLEAR:
         {
            bool *pending_push     = (bool*)data;

            /* Always set current selection to first entry */
            menu_st->selection_ptr = 0;

            /* navigation_set() will be called at the next 'push'.
             * If a push is *not* pending, have to do it here
             * instead */
            if (!(*pending_push))
            {
               if (menu_st->driver_ctx->navigation_set)
                  menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
               if (menu_st->driver_ctx->navigation_clear)
                  menu_st->driver_ctx->navigation_clear(
                        menu_st->userdata, *pending_push);
            }
         }
         break;
      default:
      case RARCH_MENU_CTL_NONE:
         break;
   }

   return true;
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
struct video_shader *menu_shader_get(void)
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
      video_driver_state_t *video_st = video_state_get_ptr();
      if (video_st)
         return video_st->menu_driver_shader;
   }
   return NULL;
}

/**
 * menu_shader_manager_init:
 *
 * Initializes shader manager.
 **/
bool menu_shader_manager_init(void)
{
   gfx_ctx_flags_t flags;
   video_driver_state_t *video_st   = video_state_get_ptr();
   enum rarch_shader_type type      = RARCH_SHADER_NONE;
   bool ret                         = true;
   bool is_preset                   = false;
   const char *path_shader          = NULL;
   struct video_shader *menu_shader = NULL;
   /* We get the shader preset directly from the video driver, so that
    * we are in sync with it (it could fail loading an auto-shader)
    * If we can't (e.g. get_current_shader is not implemented),
    * we'll load video_shader_get_current_shader_preset() like always */
   video_shader_ctx_t shader_info   = {0};

   video_shader_driver_get_current_shader(&shader_info);

   if (shader_info.data)
      /* Use the path of the originally loaded preset because it could
       * have been a preset with a #reference in it to another preset */
      path_shader                 = shader_info.data->loaded_preset_path;
   else
      path_shader                 = video_shader_get_current_shader_preset();

   /* Asked again while the driver is still building this preset: what was
    * read of it stands, and the load's end copies the driver's own */
   if (     !shader_info.data
         && video_st->menu_driver_shader
         && video_st->shader_deferred.state == SHADER_LOAD_COMPILING
         && path_shader && *path_shader
         && !(video_st->menu_driver_shader->flags & SHDR_FLAG_MODIFIED)
         && string_is_equal(path_shader,
            video_st->menu_driver_shader->loaded_preset_path)
         && string_is_equal(path_shader,
            video_st->shader_deferred.preset_path))
   {
      command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
      return true;
   }

   menu_shader_manager_free();

   if (!(menu_shader = (struct video_shader*)calloc(1, sizeof(*menu_shader))))
   {
      ret = false;
      goto end;
   }

   if (!path_shader || !*path_shader)
      goto end;

   type            = video_shader_get_type_from_ext(
         path_get_extension(path_shader), &is_preset);
   flags.flags     = 0;
   video_context_driver_get_flags(&flags);

   if (!BIT32_GET(flags.flags, video_shader_type_to_flag(type)))
   {
      ret = false;
      goto end;
   }

   if (     is_preset
         && SHADER_LOAD_IS_BEGINNING(&video_st->shader_deferred)
         && string_is_equal(path_shader,
            SHADER_LOAD_PATH(&video_st->shader_deferred)))
      /* being read already: filled as its load begins */
      video_st->shader_deferred.fill = menu_shader;
   else if (is_preset)
   {
      /* the driver's own, parsed and in use, rather than the files again */
      if (shader_info.data)
         video_shader_copy_for_menu(menu_shader, shader_info.data);
      else if (!video_shader_load_preset_into_shader(path_shader, menu_shader))
      {
         ret = false;
         goto end;
      }
      menu_shader->flags   &= ~SHDR_FLAG_MODIFIED;
   }
   else
   {
      strlcpy(menu_shader->pass[0].source.path, path_shader,
            sizeof(menu_shader->pass[0].source.path));
      menu_shader->passes = 1;
   }

end:

   if (!ret)
   {
      size_t _len;
      char msg[NAME_MAX_LENGTH];

      _len = snprintf(msg, sizeof(msg), "Could not read shader preset: \"%s\".",
            path_basename(path_shader));

      runloop_msg_queue_push(msg, _len, 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   video_st->menu_driver_shader = menu_shader;
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return ret;
}

/**
 * menu_shader_manager_set_preset:
 * @menu_shader              : Shader handle to the menu shader.
 * @type                     : Type of shader.
 * @preset_path              : Preset path to load from.
 * @apply                    : Whether to apply the shader or just update shader information
 *
 * Sets shader preset.
 **/
/* Same bookkeeping as menu_shader_manager_set_preset's success path,
 * but the menu shader is copied from the driver's already-loaded
 * struct instead of re-parsing the preset chain from disk (two
 * chain walks saved per apply). Also removes a latent index
 * mismatch: the slang backends rebuild the parameter list by
 * reflection, and menu actions index the live struct with positions
 * from the menu's own copy - a copy of the driver's struct agrees
 * with it by construction, where a fresh parse only happens to. */
bool menu_shader_manager_set_preset_from_live(
      struct video_shader *menu_shader,
      const struct video_shader *live_shader)
{
   if (!menu_shader || !live_shader)
      return false;

   video_shader_copy_for_menu(menu_shader, live_shader);

   menu_shader_manager_refresh();
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return true;
}

bool menu_shader_manager_set_preset(struct video_shader *menu_shader,
      enum rarch_shader_type type, const char *preset_path, bool apply)
{
   bool ret                      = false;
   bool filled                   = false;
   settings_t *settings          = config_get_ptr();
   shader_load_deferred_t *d     = &video_state_get_ptr()->shader_deferred;

   if (apply)
   {
      bool applied;
      d->fill = menu_shader;
      d->confirm_preview = menu_shader && menu_shader == menu_shader_get() &&
            menu_quick_shader_preview_matches(preset_path);
      applied = video_shader_apply_shader(settings, type, preset_path, true);
      d->confirm_preview = false;
      /* taken: a load has begun, and its driver had the preset parsed.
       * One whose preset is still being read takes it when it begins. */
      filled  = menu_shader && (!d->fill || SHADER_LOAD_IS_BEGINNING(d));
      if (!SHADER_LOAD_IS_BEGINNING(d))
         d->fill = NULL;
      if (!applied)
         goto clear;
   }

   if (!preset_path || !*preset_path)
   {
      ret = true;
      goto clear;
   }

   /* A synchronous apply has already copied the driver's struct into
    * the menu's; only a deferred load leaves it to be filled from the
    * preset until the driver's own struct arrives. */
   if (     apply
         && menu_shader
         && menu_shader == menu_shader_get()
         && !SHADER_LOAD_IS_BEGINNING(d)
         && d->state != SHADER_LOAD_COMPILING)
   {
      ret = true;
      goto end;
   }

   /* Load stored Preset into menu on success.
    * Used when a preset is directly loaded.
    * No point in updating when the Preset was
    * created from the menu itself. */
   if (     !menu_shader
         || (  !filled
            && !video_shader_load_preset_into_shader(preset_path, menu_shader)))
      goto end;

   ret = true;

end:
   menu_shader_manager_refresh();
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return ret;

clear:
   /* We don't want to disable shaders entirely here,
    * just reset number of passes
    * > Note: Disabling shaders at this point would in
    *   fact be dangerous, since it changes the number of
    *   entries in the shader options menu which can in
    *   turn lead to the menu selection pointer going out
    *   of bounds. This causes undefined behaviour/segfaults */
   menu_shader_manager_clear_num_passes_internal(menu_shader, false);
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return ret;
}

/**
 * menu_shader_manager_append_preset:
 * @shader                   : current shader
 * @preset_path              : path to the preset to append
 * @dir_video_shader         : temporary directory
 *
 * combine current shader with a shader preset on disk
 **/
bool menu_shader_manager_append_preset(struct video_shader *shader,
      const char* preset_path, const bool prepend)
{
   bool ret                      = false;
   const char *dir_video_shader  = config_get_ptr()->paths.directory_video_shader;
   enum rarch_shader_type type   = menu_shader_manager_get_type(shader);

   if (!preset_path || !*preset_path)
   {
      ret = true;
      goto clear;
   }

   if (!video_shader_combine_preset_and_apply(
            type, shader, preset_path, dir_video_shader, prepend, true))
      goto clear;

   ret = true;

   menu_shader_manager_refresh();
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return ret;

clear:
   /* We don't want to disable shaders entirely here,
    * just reset number of passes
    * > Note: Disabling shaders at this point would in
    *   fact be dangerous, since it changes the number of
    *   entries in the shader options menu which can in
    *   turn lead to the menu selection pointer going out
    *   of bounds. This causes undefined behaviour/segfaults */
   menu_shader_manager_clear_num_passes_internal(shader, false);
   command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
   return ret;
}
#endif

/**
 * action_cycle_thumbnail:
 * @mode                     : menu action (primary/secondary)
 *
 * Common thumbnail cycler
 *
 * Returns: 0 on success, -1 on fail.
**/
int action_cycle_thumbnail(unsigned mode)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();

   if (!settings)
      return -1;

   if (mode == MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY)
   {
      uint8_t cur_primary   = settings->uints.gfx_thumbnails;
      uint8_t cur_secondary = settings->uints.menu_left_thumbnails;

      cur_primary++;

      /* Prevent dupe image */
      if (cur_primary == cur_secondary && cur_secondary)
         cur_primary++;

      /* Wrap primary to first image type, and skip logo */
      if (cur_primary > PLAYLIST_THUMBNAIL_MODE_LAST - PLAYLIST_THUMBNAIL_MODE_OFF - 2)
         cur_primary = 1;

      /* Final dupe check */
      if (cur_primary == cur_secondary && cur_secondary)
         cur_primary++;

      configuration_set_uint(settings, settings->uints.gfx_thumbnails, cur_primary);
   }
   else if (mode == MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY)
   {
      uint8_t cur_primary   = settings->uints.gfx_thumbnails;
      uint8_t cur_secondary = settings->uints.menu_left_thumbnails;

      cur_secondary++;

      /* Prevent dupe image */
      if (cur_primary == cur_secondary)
         cur_secondary++;

      /* Wrap secondary to no image, and skip logo.
       * If primary disabled, wrap to first image. */
      if (cur_secondary > PLAYLIST_THUMBNAIL_MODE_LAST - PLAYLIST_THUMBNAIL_MODE_OFF - 2)
         cur_secondary = (cur_primary) ? 0 : 1;

      configuration_set_uint(settings, settings->uints.menu_left_thumbnails, cur_secondary);
   }

   if (menu_st->driver_ctx)
   {
      if (menu_st->driver_ctx->refresh_thumbnail_image)
         menu_st->driver_ctx->refresh_thumbnail_image(menu_st->userdata,
               menu_st->selection_ptr, MENU_THUMBNAIL_REFRESH_TYPE);
   }

   return 0;
}

#ifdef HAVE_MATERIALUI
int menu_materialui_slider_index(enum msg_hash_enums id)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(materialui_slider_ids); i++)
      if (materialui_slider_ids[i] == id)
         return (int)i;
   return -1;
}
#endif

/* Named buttons: Left/Up and Right/Down move the highlight and stop at
 * the ends, OK presses it, Back and Info press Cancel (the first) */
static void menu_dialog_buttons_action(struct menu_state *menu_st,
      enum menu_action action)
{
   menu_dialog_t *d = &menu_st->dialog_st;
   switch (action)
   {
      case MENU_ACTION_LEFT:
      case MENU_ACTION_UP:
         if (d->button_highlight > 0)
            d->button_highlight--;
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_DOWN:
         if (d->button_highlight + 1 < (int)d->button_count)
            d->button_highlight++;
         break;
      case MENU_ACTION_OK:
         menu_dialog_press(menu_st, d->button_highlight);
         break;
      case MENU_ACTION_CANCEL:
      case MENU_ACTION_INFO:
         menu_dialog_press(menu_st, 0);
         break;
      default:
         break;
   }
}

/* Use the exact drawn thumb bounds, including one-pixel bitmap handles. */
void menu_input_meter_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int marker, int thumb)
{
   struct picker_track *track = &picker_tracks.slider;
#ifdef HAVE_MATERIALUI
   int index = menu_state_get_ptr()->driver_ctx == &menu_ctx_mui
         ? menu_materialui_slider_index(entry->enum_idx) : -1;
   if (index >= 0)
   {
      track = &picker_tracks.appearance[index];
      picker_tracks.appearance_visible |= 1u << index;
      picker_tracks.appearance_rows[index] = entry->idx;
   }
   else
#endif
   if (menu_shader_slider(entry) || menu_hdr_luminance(entry->enum_idx)
#ifdef HAVE_OZONE
         || (menu_state_get_ptr()->driver_ctx == &menu_ctx_ozone &&
            menu_setting_slider_id(entry->enum_idx))
#endif
      )
   {
      if (picker_tracks.track_count >= ARRAY_SIZE(picker_tracks.visible_tracks))
         return;
      track = &picker_tracks.visible_tracks[picker_tracks.track_count++];
      track->shader_type = menu_shader_slider(entry) ? entry->type : 0;
      track->setting_id = entry->enum_idx;
      track->track_row = entry->idx;
   }
   track->stream_type = menu_setting_is_stream_gain(entry) ? entry->type : 0;
   if (track == &picker_tracks.slider || menu_shader_slider(entry))
      picker_tracks.slider_id = entry->enum_idx;
   picker_tracks.slider_visible = true;
   track->x = x;
   track->y = y;
   track->width = width;
   track->radius = radius;
   track->thumb = thumb;
   track->marker = marker;
}

/* The bars show stick response. A separate handle below them tracks
 * the parameter being edited, using the same bounds as pointer input. */
int menu_response_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, int thumb)
{
   float fraction = menu_setting_meter_fraction(entry);
   int pos;
   if (!(fraction >= 0.0f && fraction <= 1.0f) || width <= thumb)
      return -1;
   pos = (int)(fraction * (width - thumb) + 0.5f);
   menu_input_meter_track(entry, x, y, width, radius, pos, thumb);
   return pos;
}

/* Only live, continuously adjustable settings belong here. In particular
 * do not restart audio or resize the menu on every pointer sample. */
bool menu_setting_slider_id(enum msg_hash_enums id)
{
   if (menu_hdr_luminance(id))
      return true;
   switch (id)
   {
#ifdef HAVE_MATERIALUI
      case MENU_ENUM_LABEL_MENU_SCALE_FACTOR:
         if (menu_state_get_ptr()->driver_ctx != &menu_ctx_mui)
            return false;
         return true;
#endif
#ifdef HAVE_REWIND
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE:
      case MENU_ENUM_LABEL_REWIND_BUFFER_SIZE_STEP:
#endif
      case MENU_ENUM_LABEL_VIDEO_FRAME_DELAY:
      case MENU_ENUM_LABEL_INPUT_BIND_HOLD:
      case MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT:
      case MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN:
      case MENU_ENUM_LABEL_AUDIO_VOLUME:
      case MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME:
      case MENU_ENUM_LABEL_MIDI_VOLUME:
      case MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY:
      case MENU_ENUM_LABEL_XMB_ALPHA_FACTOR:
      case MENU_ENUM_LABEL_XMB_RIBBON_OPACITY:
      case MENU_ENUM_LABEL_MENU_XMB_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_THUMBNAIL_UPSCALE_THRESHOLD:
      case MENU_ENUM_LABEL_MENU_RGUI_THUMBNAIL_DELAY:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_TIMEOUT:
      case MENU_ENUM_LABEL_VIDEO_MESSAGE_BGCOLOR_OPACITY:
      case MENU_ENUM_LABEL_MENU_TICKER_SPEED:
      case MENU_ENUM_LABEL_MENU_SCREENSAVER_ANIMATION_SPEED:
      case MENU_ENUM_LABEL_MENU_RGUI_PARTICLE_EFFECT_SPEED:
      case MENU_ENUM_LABEL_OZONE_THUMBNAIL_SCALE_FACTOR:
      case MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY:
      case MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY:
#ifdef HAVE_OVERLAY
      case MENU_ENUM_LABEL_OVERLAY_OPACITY:
      case MENU_ENUM_LABEL_OSK_OVERLAY_OPACITY:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_HOLD_MSEC:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_DTAP_MSEC:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SPEED:
      case MENU_ENUM_LABEL_INPUT_OVERLAY_MOUSE_SWIPE_THRESHOLD:
#endif
         return true;
      default:
         return false;
   }
}

int menu_slider_track(const struct menu_row_view *entry, int x, int y,
      int width, int radius, float fraction)
{
   int thumb, marker;
   if (!menu_setting_slider_id(entry->enum_idx)
         && !menu_setting_is_stream_gain(entry) && !menu_shader_slider(entry))
      return -1;
   if (width < 2 || !(fraction >= 0.0f && fraction <= 1.0f))
      return -1;
   thumb = (int)menu_slider_thumb_width(width);
   marker = (int)(fraction * (width - thumb) + 0.5f);
   menu_input_meter_track(entry, x, y, width, radius, marker, thumb);
   return marker;
}

/* Resolve the selected row each time. A list refresh must never leave
 * the pointer holding a borrowed setting or editing a different row. */
static rarch_setting_t *menu_slider_setting(struct menu_state *menu_st,
      enum msg_hash_enums id, size_t row)
{
   menu_rows_t *list = menu_st->entries.list
         ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
   menu_file_list_cbs_t *cbs;
   if (!list || row >= list->size)
      return NULL;
   cbs = (menu_file_list_cbs_t*)list->list[row].actiondata;
   {
      rarch_setting_t *setting = cbs ? cbs->setting : NULL;
#ifdef HAVE_MATERIALUI
      if ((!setting || setting->enum_idx != id) && menu_st->driver_ctx == &menu_ctx_mui
            && materialui_popup_slider_matches(menu_st->userdata, id, list))
         setting = menu_setting_find_enum(id);
#endif
      if (!setting || setting->enum_idx != id
            || !(setting->flags & SD_FLAG_HAS_RANGE) || !(setting->data.number.step > 0))
         return NULL;
      return setting;
   }
}

static float menu_gain_from_fraction(float fraction, float low, float high)
{
   return fraction <= 0.75f ? low * (1.0f - fraction / 0.75f)
                            : high * (fraction - 0.75f) * 4.0f;
}

static void menu_slider_apply(rarch_setting_t *s, float fraction)
{
   float value = s->aux.range.min + fraction * (s->aux.range.max - s->aux.range.min);
   if (menu_hdr_luminance((enum msg_hash_enums)s->enum_idx))
   {
      float knee = menu_hdr_knee((enum msg_hash_enums)s->enum_idx);
      value = fraction <= 0.75f ? s->aux.range.min + fraction * (knee - s->aux.range.min) / 0.75f
            : knee + (fraction - 0.75f) * 4.0f * (s->aux.range.max - knee);
   }
   else if (s->enum_idx == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY)
   {
      float rate = config_get_ptr()->floats.video_refresh_rate;
      /* Keep the starting unit where representable. Below 20% only
       * milliseconds are available; above 19 ms use percentages. */
      float ms;
      if (!(rate > 0.0f))
         return;
      ms = fraction * 1000.0f / rate;
      if (fraction >= 0.2f && (picker_tracks.percent || ms >= 19.5f))
         value = fraction * 100.0f;
      else
         value = MIN(ms, 19.0f);
   }
   /* Deadzone markers represent physical travel, not the fraction
    * of the allowed setting range. Outer travel runs right to left. */
   else if (menu_analog_label((enum msg_hash_enums)s->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE)
      value = 1.0f - fraction;
   else if (menu_analog_label((enum msg_hash_enums)s->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE
         || menu_analog_label((enum msg_hash_enums)s->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE
         || menu_setting_is_player_threshold((enum msg_hash_enums)s->enum_idx))
      value = fraction;
#ifdef HAVE_REWIND
   else if (s->enum_idx == MENU_ENUM_LABEL_REWIND_GRANULARITY)
      value = menu_rewind_steps[(unsigned)(fraction * (ARRAY_SIZE(menu_rewind_steps) - 1) + 0.5f)];
#endif
   else if (s->enum_idx == MENU_ENUM_LABEL_INPUT_HOTKEY_BLOCK_DELAY
         || s->enum_idx == MENU_ENUM_LABEL_INPUT_TURBO_PERIOD
         || s->enum_idx == MENU_ENUM_LABEL_INPUT_TURBO_DUTY_CYCLE)
      value = fraction <= 0.5f ? s->aux.range.min + 2.0f * fraction * (10.0f - s->aux.range.min)
            : 10.0f + (2.0f * fraction - 1.0f) * (s->aux.range.max - 10.0f);
   else if (s->enum_idx == MENU_ENUM_LABEL_FASTFORWARD_RATIO)
   {
      float pos = fraction * 28.0f;
      value = pos <= 20.0f ? pos * 0.5f
            : 10.0f + (pos - 20.0f) * (s->aux.range.max - 10.0f) / 8.0f;
   }
   /* The timer starts at zero even though timeout starts at one. */
   else if (s->enum_idx == MENU_ENUM_LABEL_INPUT_BIND_TIMEOUT)
      value = fraction * s->aux.range.max;
   else if (s->enum_idx == MENU_ENUM_LABEL_VIDEO_WINDOW_OPACITY)
      value = fraction * 100.0f;
   else if (s->enum_idx == MENU_ENUM_LABEL_AUDIO_VOLUME
         || s->enum_idx == MENU_ENUM_LABEL_AUDIO_MIXER_VOLUME)
      value = menu_gain_from_fraction(fraction, s->aux.range.min, s->aux.range.max);
#ifdef HAVE_REWIND
   /* Snap to whole buffer increments in bytes. Starting the grid at
    * the 1 MB minimum would turn the default 10 MB steps into 11, 21...
    * Keep both endpoints reachable for steps that don't divide 1024. */
   if (s->enum_idx == MENU_ENUM_LABEL_REWIND_BUFFER_SIZE)
      value = fraction >= 1.0f ? s->aux.range.max : fraction <= 0.0f ? s->aux.range.min
            : floorf(value / s->data.number.step + 0.5f) * s->data.number.step;
   else
#endif
      value = s->aux.range.min + floorf((value - s->aux.range.min) / s->data.number.step + 0.5f) * s->data.number.step;
   value = MAX(s->aux.range.min, MIN(s->aux.range.max, value));
   if (s->type == ST_UINT && s->value.target.unsigned_integer)
   {
      if (setting_uint_get(s) == (unsigned)value)
         return;
      setting_uint_set(s, (unsigned)value);
   }
#ifdef HAVE_REWIND
   else if (s->type == ST_SIZE && s->value.target.sizet
         && s->enum_idx == MENU_ENUM_LABEL_REWIND_BUFFER_SIZE)
   {
      if (*s->value.target.sizet == (size_t)value)
         return;
      *s->value.target.sizet = (size_t)value;
   }
#endif
   else if (s->type == ST_INT && s->value.target.integer)
   {
      if (setting_int_get(s) == (int)value)
         return;
      setting_int_set(s, (int)value);
   }
   else if (s->type == ST_FLOAT && s->value.target.fraction)
   {
      if (fabsf(*s->value.target.fraction - value) < s->data.number.step * 0.001f)
         return;
      *s->value.target.fraction = value;
   }
   else
      return;
#ifdef HAVE_MATERIALUI
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      if (menu_st->driver_ctx == &menu_ctx_mui)
         materialui_popup_slider_changed(menu_st, s);
   }
#endif
   menu_setting_generic(s, 0, false);
   settings_redraw = true;
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static void menu_shader_slider_apply(unsigned type, float fraction)
{
   video_shader_ctx_t live = {0};
   struct video_shader *shader = menu_shader_get();
   unsigned index = menu_shader_index(type);
   const struct video_shader_parameter *p;
   float v;
   video_shader_driver_get_current_shader(&live);
   if (!shader || !live.data || index >= shader->num_parameters
         || index >= live.data->num_parameters)
      return;
   p = &live.data->parameters[index];
   if (!(p->step > 0.0f && p->maximum > p->minimum))
      return;
   v = fraction >= 1.0f ? p->maximum : p->minimum + p->step *
         floorf(fraction * (p->maximum - p->minimum) / p->step + 0.5f);
   v = MIN(v, p->maximum);
   if (v == video_shader_param_get(p))
      return;
   video_shader_driver_set_parameter(live.data, index, v);
   video_shader_param_set(&shader->parameters[index], v);
   shader->flags |= SHDR_FLAG_MODIFIED;
   settings_redraw = true;
}
#endif

bool menu_slider_pointer_active(void)
{
   return (picker_tracks.sliding || picker_tracks.released) &&
         !picker_tracks.touch_pending;
}

static bool menu_track_input(struct menu_state *menu_st, bool picker)
{
   menu_input_t *input = &menu_st->input_state;
   const menu_input_pointer_hw_state_t *hw = &menu_st->input_pointer_hw_state;
   enum menu_pointer_type device = input->pointer.type;
   bool pressed = (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT) != 0;
   int x = VIDEO_POS_X(hw->pos);
   int y = VIDEO_POS_Y(hw->pos);
   int dx, span;
   bool vertical = false;
   bool valid = false;
#ifdef HAVE_AUDIOMIXER
   unsigned slot = AUDIO_MIXER_MAX_STREAMS;
#endif
   rarch_setting_t *setting = NULL;
   const struct picker_track *slider = &picker_tracks.slider;

   size_t target_row = menu_st->selection_ptr;
   enum msg_hash_enums id = picker_tracks.slider_id;
   bool select_row = false;
   bool touch_tap = false;

   if (!picker)
   {
      if (!picker_tracks.sliding && (!pressed || !picker_tracks.slider_visible))
         return false;
      if (picker_tracks.sliding)
      {
         slider = &picker_tracks.drag;
         if (picker_tracks.touch_pending)
            target_row = picker_tracks.pending_row;
      }
      else if (picker_tracks.track_count)
      {
         unsigned i;
         for (i = 0; i < picker_tracks.track_count; i++)
         {
            slider = &picker_tracks.visible_tracks[i];
            if (x >= slider->x && x < slider->x + slider->width
                  && abs(y - slider->y) <= slider->radius)
               break;
         }
         if (i == picker_tracks.track_count)
            return false;
         if (!slider->shader_type
               || (device == MENU_POINTER_TOUCHSCREEN &&
                  (menu_quick_active()
#ifdef HAVE_OZONE
                   || menu_st->driver_ctx == &menu_ctx_ozone
#endif
                  )))
         {
            select_row = true;
            id = slider->setting_id;
            target_row = slider->track_row;
         }
      }
#ifdef HAVE_MATERIALUI
      else if (picker_tracks.appearance_visible)
      {
         unsigned i;
         for (i = 0; i < ARRAY_SIZE(materialui_slider_ids); i++)
         {
            const struct picker_track *t = &picker_tracks.appearance[i];
            if ((picker_tracks.appearance_visible & (1u << i))
                  && x >= t->x && x < t->x + t->width && abs(y - t->y) <= t->radius)
            {
               slider = t;
               select_row = true;
               id = materialui_slider_ids[i];
               if (menu_st->entries.list && materialui_popup_slider_matches(menu_st->userdata,
                        id, MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)))
                  select_row = false;
               else
                  target_row = picker_tracks.appearance_rows[i];
               break;
            }
         }
         if (!slider->width)
            return false;
      }
#endif
      if (slider->shader_type)
      {
         menu_rows_t *list = menu_st->entries.list
               ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
         valid = list && slider->track_row < list->size
               && list->list[slider->track_row].type == slider->shader_type
               /* A pending touch waits for horizontal intent before moving focus. */
               && (!picker_tracks.sliding || target_row == slider->track_row);
      }
      else
#ifdef HAVE_AUDIOMIXER
      /* Stream actions have no setting descriptor. Keep the captured
       * slot tied to its row even if the menu changes during a drag. */
      if (slider->stream_type)
      {
         unsigned type = slider->stream_type;
         menu_rows_t *list = menu_st->entries.list
               ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
         slot = type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN;
         valid = slot < AUDIO_MIXER_MAX_STREAMS && list
               && menu_st->selection_ptr < list->size
               && list->list[menu_st->selection_ptr].type == type;
      }
      else
#endif
      {
         setting = menu_slider_setting(menu_st, picker_tracks.sliding
               ? picker_tracks.drag_id : id, target_row);
         valid = setting != NULL;
      }
      if (!valid && !picker_tracks.sliding)
         return false;
      /* Project both the initial hit and the captured drag onto the
       * drawn axis. Keep the perpendicular coordinate for hit testing. */
      vertical = setting && (setting->enum_idx == MENU_ENUM_LABEL_VIDEO_MESSAGE_POS_Y
#ifdef HAVE_OVERLAY
            || setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE
            || setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_ASPECT_ADJUST_PORTRAIT
            || setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT
            || setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE
            || setting->enum_idx == MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT
#endif
            );
      if (vertical)
      {
         x = VIDEO_POS_Y(hw->pos);
         y = VIDEO_POS_X(hw->pos);
      }
   }
   if (!picker_tracks.row && !picker_tracks.sliding)
   {
      unsigned i;
      if (!pressed || device == MENU_POINTER_DISABLED || input->select_inhibit
            || input->cancel_inhibit || menu_press_device != MENU_POINTER_DISABLED)
         return false;
      for (i = 0; i < (picker ? 3u : 1u); i++)
      {
         const struct picker_track *track = picker
               ? &picker_tracks.rows[i] : slider;
         if ((picker && !(picker_tracks.visible & (1u << i)))
               || x < track->x || x >= track->x + track->width
               || abs(y - track->y) > track->radius)
            continue;
         picker_tracks.device = device;
         picker_tracks.drag = *track;
         picker_tracks.grab_x = x;
         picker_tracks.shader_x = x;
         picker_tracks.on_thumb = x - track->x >= track->marker
               && x - track->x < track->marker + track->thumb;
         if (!picker)
         {
            if (track->shader_type && !select_row && menu_st->selection_ptr != track->track_row)
            {
               menu_st->selection_ptr = track->track_row;
               if (menu_st->driver_ctx->navigation_set)
                  menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
            }
            picker_tracks.sliding = true;
            picker_tracks.drag_id = id;
            picker_tracks.touch_pending = select_row && device == MENU_POINTER_TOUCHSCREEN;
            picker_tracks.grab_y = y;
            if (picker_tracks.touch_pending)
               picker_tracks.pending_row = target_row;
            else if (select_row)
               menu_st->selection_ptr = target_row;
            if (menu_setting_is_overlay_separation(picker_tracks.drag_id)
                  || menu_overlay_frame(picker_tracks.drag_id))
               picker_tracks.overlay_start = *setting->value.target.fraction;
            picker_tracks.percent = picker_tracks.drag_id == MENU_ENUM_LABEL_VIDEO_FRAME_DELAY
                  && config_get_ptr()->uints.video_frame_delay >= 20;
            break;
         }
         picker_tracks.row = i + 1;
         if (menu_st->selection_ptr != picker_tracks.row)
         {
            menu_st->selection_ptr = picker_tracks.row;
            if (menu_st->driver_ctx->navigation_set)
               menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
         }
         break;
      }
      if (!picker_tracks.row && !picker_tracks.sliding)
         return false;
   }

   if (!picker && picker_tracks.touch_pending)
   {
      int mx = abs(x - picker_tracks.grab_x);
      int my = abs(y - picker_tracks.grab_y);
      int threshold = MAX(2, picker_tracks.drag.radius / 4);
      if (pressed && valid && device == picker_tracks.device && mx < threshold && my < threshold)
         return true;
      picker_tracks.touch_pending = false;
      if (pressed && valid && device == picker_tracks.device && my > mx)
      {
         uint32_t pos = hw->pos;
         /* Give normal list input the original down before the current move. */
         menu_st->input_pointer_hw_state.pos = VIDEO_POS_PACK(picker_tracks.grab_x, picker_tracks.grab_y);
         picker_tracks.sliding = false;
         menu_input_post_iterate(disp_get_ptr(), menu_st, MENU_ACTION_NOOP, menu_driver_get_current_time());
         menu_st->input_pointer_hw_state.pos = pos;
         return false;
      }
      if (valid && device == picker_tracks.device)
         menu_st->selection_ptr = target_row;
      if (!pressed && valid && device == picker_tracks.device)
      {
         /* A lifted touch has no coordinates. Apply the original tap. */
         x = picker_tracks.grab_x;
         touch_tap = true;
      }
   }
   /* Consume the release as well. Touch coordinates may be invalid
    * once the finger lifts, so retain the last pressed sample. */
   input->pointer.flags &= ~(MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED);
   input->pointer.y_accel = 0.0f;
   input->pointer.delta = 0;
   if (!picker && (!pressed || device != picker_tracks.device || !valid))
   {
      picker_tracks.sliding = false;
      picker_tracks.released = true;
   }
   if (device != picker_tracks.device || (!pressed && device != MENU_POINTER_MOUSE && !touch_tap)
         || (!picker && !valid))
   {
      picker_tracks.row = 0;
      return true;
   }
   /* Multiple values may share a pixel. Preserve the exact value
    * when the thumb is pressed without moving. */
   if (picker_tracks.on_thumb && x == picker_tracks.grab_x)
   {
      if (!pressed)
         picker_tracks.row = 0;
      return true;
   }
   /* The Quick Menu panel can still be expanding on press. Follow
    * its drawn bounds on horizontal movement only, so a held pointer
    * or a tap released after the animation keeps its original value. */
   if (!picker && (slider->shader_type || menu_hdr_luminance(picker_tracks.drag_id))
         && menu_quick_active()
         && x != picker_tracks.shader_x)
   {
      unsigned i;
      for (i = 0; i < picker_tracks.track_count; i++)
      {
         const struct picker_track *current = &picker_tracks.visible_tracks[i];
         if (current->shader_type == slider->shader_type &&
               current->setting_id == slider->setting_id &&
               current->track_row == slider->track_row)
         {
            picker_tracks.drag = *current;
            break;
         }
      }
      picker_tracks.shader_x = x;
   }
   picker_tracks.on_thumb = false;
   span = picker_tracks.drag.width - 1;
   dx = MAX(0, MIN(span, x - picker_tracks.drag.x));
   if (!picker)
   {
      int inset = picker_tracks.drag.thumb / 2;
      if (menu_setting_is_overlay_separation(picker_tracks.drag_id)
            || menu_overlay_frame(picker_tracks.drag_id))
      {
         /* Keep the grabbed half even when crossing the midpoint.
          * Allow equal drag travel on both axes outside the tiny glyph. */
         int center = picker_tracks.drag.x + picker_tracks.drag.width / 2;
         int travel = picker_tracks.drag.width * (vertical ? 8 : 2);
         int motion = x - picker_tracks.grab_x;
         float range = setting->aux.range.max - setting->aux.range.min;
         float start = (picker_tracks.overlay_start - setting->aux.range.min) / range;
         /* Drag right to enlarge, or up for portrait height. */
         if (menu_overlay_frame(picker_tracks.drag_id) ? vertical
               : picker_tracks.grab_x < center)
            motion = -motion;
         menu_slider_apply(setting, start + (float)motion / travel);
         return true;
      }
      /* Map the thumb centre to the pointer, including both ends. */
      span = picker_tracks.drag.width - picker_tracks.drag.thumb;
      /* Give zero a small detent even on odd-width bitmap tracks. */
      if (menu_setting_has_zero_center(picker_tracks.drag_id)
            && abs(dx - inset - span / 2) <= MAX(1, inset))
         menu_slider_apply(setting, 0.5f);
      else if (span > 0)
      {
         int pos = MAX(0, MIN(span, dx - inset));
         float fraction = (float)(vertical ? span - pos : pos) / span;
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         if (slider->shader_type)
            menu_shader_slider_apply(slider->shader_type, fraction);
         else
#endif
#ifdef HAVE_AUDIOMIXER
         if (slot < AUDIO_MIXER_MAX_STREAMS)
         {
            float gain = floorf(menu_gain_from_fraction(fraction, -80.0f, 12.0f) + 0.5f);
            if (gain != audio_driver_mixer_get_stream_volume(slot))
            {
               audio_driver_mixer_set_stream_volume(slot, gain);
               settings_redraw = true;
            }
         }
         else
#endif
            menu_slider_apply(setting, fraction);
      }
   }
   else if (menu_picker_set_channel(picker_tracks.row, (dx * 255 + span / 2) / span))
      settings_redraw = true;
   if (!pressed)
      picker_tracks.row = 0;
   return true;
}


/**
 * menu_iterate:
 * @input                    : input sample for this frame
 * @old_input                : input sample of the previous frame
 * @trigger_input            : difference' input sample - difference
 *                             between 'input' and 'old_input'
 *
 * Runs RetroArch menu for one frame.
 *
 * Returns: 0 on success, -1 if we need to quit out of the loop.
 **/
static int generic_menu_iterate(
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      settings_t *settings,
      menu_handle_t *menu,
      void *userdata, enum menu_action action,
      retro_time_t current_time)
{
#ifdef HAVE_ACCESSIBILITY
   static enum action_iterate_type
      last_iterate_type            = ITERATE_TYPE_DEFAULT;
   access_state_t *access_st       = access_state_get_ptr();
   bool accessibility_enable       = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
#endif
   enum action_iterate_type iterate_type;
   int ret                         = 0;
   const char *label               = NULL;
   menu_rows_t *list               = MENU_LIST_GET(menu_st->entries.list, 0);

   if (list && list->size)
      label                        = list->list[list->size - 1].label;

   menu->menu_state_msg[0]         = '\0';
   menu->menu_state_text           = NULL;

   /* buttons held on an empty combination row: what it is to do is
    * picked next, from a list opened over this one */
   {
      unsigned number, pad;
      if (input_entry_capture_take_fresh(&number, &pad))
         menu_setting_entry_target_pick(number, pad);
      /* the response time's list, after what it does was picked */
      menu_setting_entry_pending();
      if (list && list->size)
         label                     = list->list[list->size - 1].label;
   }

#ifdef HAVE_RQR
   if (profile_qr.open)
   {
      profile_qr_input(menu_st, action);
      BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
      BIT64_SET(menu->state, MENU_STATE_BLIT);
      return 0;
   }
#endif
#if defined(HAVE_REMOTE_RETROPAD) && defined(HAVE_RQR)
   if (remote_pad_qr_open)
   {
      remote_pad_qr_input(menu_st, action);
      BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
      BIT64_SET(menu->state, MENU_STATE_BLIT);
      return 0;
   }
#endif
#ifdef HAVE_OVERLAY
   if (!overlay_canvas.selection)
      overlay_canvas_retire();
#ifdef HAVE_GFX_WIDGETS
   if (retro_atomic_load_acquire_int(&widget_anchor))
   {
      widget_placement_input(menu_st, action, menu_st->driver_ctx->set_texture
            ? p_disp->framebuf_dims : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU), current_time);
      menu_input_set_pointer_visibility(&menu_st->input_pointer_hw_state,
            &menu_st->input_state, current_time);
      BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
      BIT64_SET(menu->state, MENU_STATE_BLIT);
      return 0;
   }
#endif
   if (overlay_canvas.selection)
   {
#ifdef HAVE_OZONE
      overlay_canvas.game_available = menu_st->driver_ctx == &menu_ctx_ozone &&
            runloop_state_get_ptr()->current_core_type == CORE_TYPE_PLAIN &&
            (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING);
#endif
      /* The canvas normally consumes raw pointer input. Let the OSK
       * handle its own taps until the page name dialog closes. */
      if (overlay_canvas.renaming && menu_input_dialog_get_display_kb())
         menu_input_post_iterate(p_disp, menu_st, action, current_time);
      else
         overlay_canvas_input(menu_st, action, menu_st->driver_ctx->set_texture
               ? p_disp->framebuf_dims : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU));
      if (!overlay_canvas.selection && menu_st->overlay_canvas_direct)
      {
         menu_st->overlay_canvas_direct = false;
         menu_entries_pop_stack(&menu_st->selection_ptr, 0, true);
      }
      menu_input_set_pointer_visibility(&menu_st->input_pointer_hw_state,
            &menu_st->input_state, current_time);
      BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
      BIT64_SET(menu->state, MENU_STATE_BLIT);
      return 0;
   }
#endif
#ifdef HAVE_CORE_GRID
   core_grid.closing = false;
   if (label && (string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_CORE_UPDATER_LIST_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_CORE_LIST_STR))
         && !menu_input_dialog_get_display_kb())
   {
      action = core_grid_input(menu_st, action, menu_st->driver_ctx->set_texture
            ? p_disp->framebuf_dims : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU));
      if (core_grid_rows())
         BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
   }
#endif
   color_grid.closing = false;
   picker_tracks.released = false;
   iterate_type = action_iterate_type(label, menu_st);
   if (color_grid.draft || picker_tracks.visible || picker_tracks.row
         || picker_tracks.slider_visible || picker_tracks.sliding)
   {
      bool picker = label && string_is_equal(label, "color_picker");
      if (picker || iterate_type != ITERATE_TYPE_DEFAULT || menu_input_dialog_get_display_kb())
         picker_tracks.sliding = false;
      if (!menu_input_dialog_get_display_kb()
            && ((picker && (color_grid.draft || menu_track_input(menu_st, true)))
               || (!picker && iterate_type == ITERATE_TYPE_DEFAULT
                  && menu_track_input(menu_st, false))))
      {
         if (color_grid.draft)
            grid_input(menu_st, action, menu_st->driver_ctx->set_texture
                  ? p_disp->framebuf_dims : video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU));
         menu_input_set_pointer_visibility(&menu_st->input_pointer_hw_state,
               &menu_st->input_state, current_time);
         BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
         BIT64_SET(menu->state, MENU_STATE_BLIT);
         return 0;
      }
      if (!picker)
      {
         color_grid.draft = NULL;
         picker_tracks.row = 0;
         picker_tracks.visible = 0;
      }
   }

#ifdef HAVE_REMOTE_RETROPAD
   pad_preview.binding = false;
   pad_preview.hold[0] = '\0';
   if (pad_preview.accepted_frames && !--pad_preview.accepted_frames)
   {
      pad_preview.accepted = 0;
      pad_preview.accepted_direction = 0;
   }
#endif
   menu_st->flags                 &= ~MENU_ST_FLAG_IS_BINDING;

   if (     action != MENU_ACTION_NOOP
         || MENU_ENTRIES_NEEDS_REFRESH(menu_st)
         || GFX_DISPLAY_GET_UPDATE_PENDING(p_anim, p_disp))
   {
      BIT64_SET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER);
   }

   switch (iterate_type)
   {
      case ITERATE_TYPE_HELP:
         ret = menu_dialog_iterate(
               &menu_st->dialog_st,  settings,
               menu->menu_state_msg, sizeof(menu->menu_state_msg),
               current_time);

#ifdef HAVE_ACCESSIBILITY
         if (     (iterate_type != last_iterate_type)
               && is_accessibility_enabled(
                  accessibility_enable,
                  access_st->enabled))
            accessibility_speak_priority(
                  accessibility_enable,
                  accessibility_narrator_speech_speed,
                  menu->menu_state_msg, 10);
#endif

         BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
         BIT64_SET(menu->state, MENU_STATE_POST_ITERATE);

         if (     (ret    == 1)
               || (action == MENU_ACTION_OK)
               || (action == MENU_ACTION_CANCEL)
            )
            BIT64_SET(menu->state, MENU_STATE_POP_STACK);
         break;
      case ITERATE_TYPE_CONFIRM:
#ifdef HAVE_CORE_SIGNATURES
         if (menu_st->dialog_st.button_count)
            menu->menu_state_text = menu_core_warning_text();
         else
#endif
            menu->menu_state_text = menu_st->dialog_st.confirm_text
                  ? menu_st->dialog_st.confirm_text
                  : msg_hash_to_str(
                     (enum msg_hash_enums)menu_st->dialog_st.confirm_msg);

#ifdef HAVE_ACCESSIBILITY
         /* Also when the warning comes up after a confirm or a newer
          * request replaces it: the type stays CONFIRM */
         if (     (   (iterate_type != last_iterate_type)
                   || menu_st->dialog_st.button_announce)
               && is_accessibility_enabled(
                  accessibility_enable,
                  access_st->enabled))
            accessibility_speak_priority(
                  accessibility_enable,
                  accessibility_narrator_speech_speed,
                  MENU_STATE_TEXT(menu), 10);
#endif
         menu_st->dialog_st.button_announce = false;

         BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
         BIT64_SET(menu->state, MENU_STATE_POST_ITERATE);

         /* Named buttons answer for themselves, and the box is no
          * screen of the stack's */
         if (menu_st->dialog_st.button_count)
         {
#ifdef HAVE_ACCESSIBILITY
            int was = menu_st->dialog_st.button_highlight;
#endif
            menu_dialog_buttons_action(menu_st, action);
#ifdef HAVE_ACCESSIBILITY
            if (     menu_st->dialog_st.button_count
                  && menu_st->dialog_st.button_highlight != was
                  && is_accessibility_enabled(
                     accessibility_enable,
                     access_st->enabled))
               accessibility_speak_priority(
                     accessibility_enable,
                     accessibility_narrator_speech_speed,
                     msg_hash_to_str((enum msg_hash_enums)
                        menu_st->dialog_st.button_label[
                        menu_st->dialog_st.button_highlight]), 10);
#endif
            break;
         }

         /* Pop only a screen the confirm pushed */
         if (     (   action == MENU_ACTION_OK
                   || action == MENU_ACTION_SELECT
                   || action == MENU_ACTION_CANCEL
                   || action == MENU_ACTION_INFO)
               && menu_should_pop_stack(label))
            BIT64_SET(menu->state, MENU_STATE_POP_STACK);

         if (menu_st->dialog_st.confirm_cmd)
         {
            if (action == MENU_ACTION_LEFT || action == MENU_ACTION_UP)
               menu_st->dialog_st.button_highlight = 0;
            else if (action == MENU_ACTION_RIGHT || action == MENU_ACTION_DOWN)
               menu_st->dialog_st.button_highlight = 1;
            else if (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT)
            {
               if (menu_st->dialog_st.button_highlight == 0)
                  menu_dialog_confirm_clear(menu_st);
               else
                  menu_dialog_confirm(menu_st);
            }
            else if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_INFO)
               menu_dialog_confirm_clear(menu_st);
         }
         break;
      case ITERATE_TYPE_BIND:
         {
            menu_input_ctx_bind_t bind;

            menu_st->flags     |= MENU_ST_FLAG_IS_BINDING;

            bind.s              = menu->menu_state_msg;
            bind.len            = sizeof(menu->menu_state_msg);

            if (menu_input_key_bind_iterate(settings, &bind, current_time))
            {
               size_t selection = menu_st->selection_ptr;
               menu_entries_pop_stack(&selection, 0, 0);
               menu_st->selection_ptr      = selection;
            }
            else
            {
#ifdef HAVE_REMOTE_RETROPAD
               pad_preview.binding = menu_st->input_binds.out_id < RARCH_ANALOG_BIND_LIST_END;
#endif
               BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
            }
         }
         break;
      case ITERATE_TYPE_ENTRY_CAPTURE:
         /* the menu takes none of what is pressed meanwhile: the
          * capture has had it (it runs in the input pass, ahead of
          * this) */
         menu_st->flags |= MENU_ST_FLAG_IS_BINDING;
         if (!menu_input_entry_capture_iterate(menu->menu_state_msg,
                  sizeof(menu->menu_state_msg)))
            BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
         break;
      case ITERATE_TYPE_REMAP_FIND:
         /* the menu's own controls are left alone meanwhile */
         menu_st->flags |= MENU_ST_FLAG_IS_BINDING;

         if (menu_input_remap_find_iterate(menu->menu_state_msg,
                  sizeof(menu->menu_state_msg), current_time))
         {
            size_t selection         = menu_st->selection_ptr;
            menu_list_t *menu_list   = menu_st->entries.list;
            menu_rows_t *entries;

            menu_entries_pop_stack(&selection, 0, 0);
            menu_st->selection_ptr   = selection;

            /* onto the entry of the button that was pressed: the same
             * list, with the pad's entries or the keyboard's */
            entries = menu_list
               ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
            if (entries && menu_remap_find.found >= 0)
            {
               size_t   k;
               unsigned at   = (menu_remap_find.port * RARCH_ANALOG_BIND_LIST_END)
                  + (unsigned)menu_remap_find.found;
               for (k = 0; k < entries->size; k++)
                  if (     entries->list[k].type
                           == MENU_SETTINGS_INPUT_DESC_BEGIN + at
                        || entries->list[k].type
                           == MENU_SETTINGS_INPUT_DESC_KBD_BEGIN + at)
                  {
                     menu_st->selection_ptr = k;
                     /* and the list scrolled to it: a stick's entry
                      * is past the first screen of them */
                     if (     menu_st->driver_ctx
                           && menu_st->driver_ctx->navigation_set)
                        menu_st->driver_ctx->navigation_set(
                              menu_st->userdata, true);
                     break;
                  }
            }
         }
         else
            BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
         break;
      case ITERATE_TYPE_INFO:
         {
            menu_list_t *menu_list     = menu_st->entries.list;
            menu_rows_t *selection_buf = menu_list ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
            size_t selection           = menu_st->selection_ptr;
            menu_file_list_cbs_t *cbs  = selection_buf ?
               (menu_file_list_cbs_t*)selection_buf->list[selection].actiondata
               : NULL;

            if (cbs && cbs->enum_idx != MSG_UNKNOWN)
            {
               /* Core updater/manager entries require special treatment */
               switch (cbs->enum_idx)
               {
#ifdef HAVE_NETWORKING
                  case MENU_ENUM_LABEL_CORE_UPDATER_ENTRY:
                     {
                        core_updater_list_t *core_list         =
                           core_updater_list_get_cached();
                        const core_updater_list_entry_t *entry = NULL;
                        const char *path                       =
                           selection_buf->list[selection].path;

                        /* Search for specified core */
                        if (
                                 core_list
                              && path
                              && core_updater_list_get_filename(core_list,
                                 path, &entry)
                              && (entry->description && *entry->description)
                           )
                           strlcpy(menu->menu_state_msg, entry->description,
                                 sizeof(menu->menu_state_msg));
                        else
                           menu->menu_state_text = msg_hash_to_str(
                                 MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE);

                        ret = 0;
                     }
                     break;
#endif
                  case MENU_ENUM_LABEL_CORE_MANAGER_ENTRY:
                  case MENU_ENUM_LABEL_CONTENTLESS_CORE:
                     {
                        core_info_t *core_info = NULL;
                        const char *path       = selection_buf->list[selection].path;

                        /* Search for specified core */
                        if (     path
                              && core_info_find(path, &core_info)
                              && (core_info->description && *core_info->description))
                           strlcpy(menu->menu_state_msg,
                                 core_info->description,
                                 sizeof(menu->menu_state_msg));
                        else
                           menu->menu_state_text = msg_hash_to_str(
                                 MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE);

                        ret = 0;
                     }
                     break;
                  default:
                     ret = msg_hash_get_help_enum((enum msg_hash_enums)cbs->enum_idx,
                           menu->menu_state_msg, sizeof(menu->menu_state_msg));

                     if (string_is_equal(menu->menu_state_msg,
                              msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE)))
                     {
                        menu_driver_get_current_menu_sublabel(
                              menu_st,
                              menu->menu_state_msg, sizeof(menu->menu_state_msg));
                        if (!*menu->menu_state_msg)
                           menu->menu_state_text = msg_hash_to_str(
                                 MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE);
                     }
                     break;
               }

#ifdef HAVE_ACCESSIBILITY
               if (  (iterate_type != last_iterate_type) &&
                     is_accessibility_enabled(
                        accessibility_enable,
                        access_st->enabled))
               {
                  if (string_is_equal(MENU_STATE_TEXT(menu),
                           msg_hash_to_str(
                              MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE)))
                  {
                     char current_sublabel[NAME_MAX_LENGTH];
                     menu_driver_get_current_menu_sublabel(
                           menu_st,
                           current_sublabel, sizeof(current_sublabel));
                     if (string_is_equal(current_sublabel, ""))
                        accessibility_speak_priority(
                              accessibility_enable,
                              accessibility_narrator_speech_speed,
                              MENU_STATE_TEXT(menu), 10);
                     else
                        accessibility_speak_priority(
                              accessibility_enable,
                              accessibility_narrator_speech_speed,
                              current_sublabel, 10);
                  }
                  else
                     accessibility_speak_priority(
                           accessibility_enable,
                           accessibility_narrator_speech_speed,
                           MENU_STATE_TEXT(menu), 10);
               }
#endif
            }
            else
            {
               enum msg_hash_enums enum_idx = MSG_UNKNOWN;
               size_t selection             = menu_st->selection_ptr;
               unsigned type                = selection_buf->list[selection].type;

               switch (type)
               {
                  case FILE_TYPE_FONT:
                  case FILE_TYPE_VIDEO_FONT:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_FONT;
                     break;
                  case FILE_TYPE_RDB:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_RDB;
                     break;
                  case FILE_TYPE_OVERLAY:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_OVERLAY;
                     break;
                  case FILE_TYPE_CHEAT:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_CHEAT;
                     break;
                  case FILE_TYPE_SHADER_PRESET:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_SHADER_PRESET;
                     break;
                  case FILE_TYPE_SHADER:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_SHADER;
                     break;
                  case FILE_TYPE_REMAP:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_REMAP;
                     break;
                  case FILE_TYPE_RECORD_CONFIG:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_RECORD_CONFIG;
                     break;
                  case FILE_TYPE_CONFIG:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_CONFIG;
                     break;
                  case FILE_TYPE_CARCHIVE:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_COMPRESSED_ARCHIVE;
                     break;
                  case FILE_TYPE_DIRECTORY:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;
                     break;
                  case FILE_TYPE_VIDEOFILTER:            /* TODO/FIXME */
                  case FILE_TYPE_AUDIOFILTER:            /* TODO/FIXME */
                  case FILE_TYPE_SHADER_SLANG:           /* TODO/FIXME */
                  case FILE_TYPE_SHADER_GLSL:            /* TODO/FIXME */
                  case FILE_TYPE_SHADER_HLSL:            /* TODO/FIXME */
                  case FILE_TYPE_SHADER_CG:              /* TODO/FIXME */
                  case FILE_TYPE_SHADER_PRESET_GLSLP:    /* TODO/FIXME */
                  case FILE_TYPE_SHADER_PRESET_HLSLP:    /* TODO/FIXME */
                  case FILE_TYPE_SHADER_PRESET_CGP:      /* TODO/FIXME */
                  case FILE_TYPE_SHADER_PRESET_SLANGP:   /* TODO/FIXME */
                  case FILE_TYPE_PLAIN:
                     enum_idx = MENU_ENUM_LABEL_FILE_BROWSER_PLAIN_FILE;
                     break;
                  default:
                     break;
               }

               if (enum_idx != MSG_UNKNOWN)
                  ret = msg_hash_get_help_enum(enum_idx,
                        menu->menu_state_msg, sizeof(menu->menu_state_msg));
               else
               {
                  /* Special handling for input and remap items */
                  if (     (  type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
                           && type <= MENU_SETTINGS_REMAPPING_PORT_END)
                        || type == MENU_SETTINGS_INPUT_LIBRETRO_DEVICE
                        || type == MENU_SETTINGS_INPUT_INPUT_REMAP_PORT)
                  {
                     menu_driver_get_current_menu_sublabel(
                           menu_st,
                           menu->menu_state_msg, sizeof(menu->menu_state_msg));

                     ret = 0;
                  }
                  /* Use detailed help text for 'Analog to Digital', which
                   * is the fourth item in global input settings, otherwise
                   * use sublabels as usual. */
                  else if (type == MENU_SETTINGS_INPUT_ANALOG_DPAD_MODE
                        || type == MENU_SETTINGS_INPUT_BEGIN + 3)
                     ret = msg_hash_get_help_enum(MENU_ENUM_LABEL_VALUE_INPUT_ADC_TYPE,
                           menu->menu_state_msg, sizeof(menu->menu_state_msg));
                  else if (type >= MENU_SETTINGS_INPUT_BEGIN
                        && type <  MENU_SETTINGS_INPUT_BINDS_BEGIN)
                  {
                     menu_driver_get_current_menu_sublabel(
                           menu_st,
                           menu->menu_state_msg, sizeof(menu->menu_state_msg));

                     ret = 0;
                  }
                  else
                  {
                     menu->menu_state_text = msg_hash_to_str(
                           MENU_ENUM_LABEL_VALUE_NO_INFORMATION_AVAILABLE);
                     ret = 0;
                  }
               }
            }
         }
         BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
         BIT64_SET(menu->state, MENU_STATE_POST_ITERATE);
         if (     action == MENU_ACTION_OK
               || action == MENU_ACTION_CANCEL
               || action == MENU_ACTION_INFO)
            BIT64_SET(menu->state, MENU_STATE_POP_STACK);
         break;
      case ITERATE_TYPE_DEFAULT:
         {
            struct menu_row_view *entry = &menu_st->iterate_entry;
            menu_list_t *menu_list = menu_st->entries.list;
            size_t selection       = menu_st->selection_ptr;
            size_t menu_list_size  = menu_st->entries.list ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size : 0;
            /* FIXME: Crappy hack, needed for mouse controls
             * to not be completely broken in case we press back.
             *
             * We need to fix this entire mess, mouse controls
             * should not rely on a hack like this in order to work. */
            selection = MAX(MIN(selection, (menu_list_size - 1)), 0);

            MENU_ENTRY_INITIALIZE((*entry));
            entry->path_buffer = menu_st->iterate_path;
            /* NOTE: If menu_entry_action() is modified,
             * will have to verify that these parameters
             * remain unused... */
            entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                         | MENU_ENTRY_FLAG_LABEL_ENABLED;
            menu_entry_get(entry, 0, selection, NULL, false);
            menu_entry_keep_label(entry, menu_st->iterate_label);
            if ((ret = menu_entry_action(entry,
                  selection, (enum menu_action)action)))
               return -1;

            /* menu_entry_action() can tear down and recreate the menu
             * (a menu driver change, or any CMD_EVENT_REINIT dispatched
             * from an entry's action handler): the handle and the
             * entries list cached above are stale once it returns.
             * Re-fetch both before writing through them - on 64-bit
             * heaps the stale menu->state write lands in freed memory
             * silently instead of faulting, so this corrupts quietly
             * everywhere the fault does not reproduce. */
            if (!(menu = menu_st->driver_data))
               return 0;
            menu_list = menu_st->entries.list;

            BIT64_SET(menu->state, MENU_STATE_POST_ITERATE);

            /* Have to defer it so we let settings refresh. */
            if (menu_st->dialog_st.pending_push)
            {
               menu_displaylist_info_t info;
               menu_displaylist_info_init(&info);

               info.list                 = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;
               info.enum_idx             = MENU_ENUM_LABEL_HELP;

               /* Set the label string, if it exists. */
               info.label             = strdup(MENU_ENUM_LABEL_HELP_STR);

               menu_displaylist_ctl(DISPLAYLIST_HELP, &info, settings);
            }
         }
         break;
   }

#ifdef HAVE_ACCESSIBILITY
   if ((last_iterate_type == ITERATE_TYPE_HELP
            || last_iterate_type == ITERATE_TYPE_INFO)
         && last_iterate_type != iterate_type
         && is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled))
      accessibility_speak_priority(
            accessibility_enable,
            accessibility_narrator_speech_speed,
            "Closed dialog.", 10);

   last_iterate_type = iterate_type;
#endif

   BIT64_SET(menu->state, MENU_STATE_BLIT);

   if (BIT64_GET(menu->state, MENU_STATE_POP_STACK))
   {
      size_t selection         = menu_st->selection_ptr;
      size_t new_selection_ptr = selection;
      menu_entries_pop_stack(&new_selection_ptr, 0, 0);
      /* While Information covers Tiles, a driver's list layout may
       * select a different row. Restore the tile saved on entry. */
      if (iterate_type == ITERATE_TYPE_INFO &&
            settings->uints.menu_file_browser_view == MENU_FILE_BROWSER_VIEW_TILES &&
            menu_tiles_in_browser() &&
            new_selection_ptr < MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size)
         selection = new_selection_ptr;
      menu_st->selection_ptr   = selection;
      /* Play sound for closing the info box */
#ifdef HAVE_AUDIOMIXER
      {
         bool        audio_enable_menu = settings->bools.audio_enable_menu;
         bool audio_enable_menu_notice = settings->bools.audio_enable_menu_notice;
         if (audio_enable_menu && audio_enable_menu_notice &&
               string_is_equal(label, MENU_ENUM_LABEL_INFO_SCREEN_STR))
            audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_NOTICE_BACK);
      }
#endif
   }

   if (BIT64_GET(menu->state, MENU_STATE_POST_ITERATE))
   {
      menu_input_t     *menu_input  = &menu_st->input_state;
      /* If pointer devices are disabled, just ensure mouse
       * cursor is hidden */
      if (menu_input->pointer.type == MENU_POINTER_DISABLED)
      {
         /* menu_input_post_iterate() is skipped here, so its
          * 'last_*_pressed' edge detectors stop being updated
          * while the hardware press flags are left untouched.
          * Clear the flags so that the two cannot desynchronise
          * and emit a phantom press/release once pointer input
          * is re-enabled */
         menu_st->input_pointer_hw_state.flags &=
               ~(MENU_INP_PTR_FLG_PRESS_SELECT
               | MENU_INP_PTR_FLG_PRESS_CANCEL
               | MENU_INP_PTR_FLG_PRESS_LEFT
               | MENU_INP_PTR_FLG_PRESS_RIGHT);
         ret = 0;
      }
#ifdef HAVE_CORE_GRID
      else if (core_grid.closing || core_grid_rows())
         ret = 0;
#endif
      else
         ret = menu_input_post_iterate(p_disp, menu_st, action,
               current_time);
      menu_input_set_pointer_visibility(
            &menu_st->input_pointer_hw_state,
             menu_input, current_time);
   }

   if (ret)
      return -1;
   return 0;
}

bool menu_driver_fullscreen_viewer(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   return menu_st->driver_ctx && menu_st->driver_ctx->environ_cb
      && menu_st->driver_ctx->environ_cb(
            MENU_ENVIRON_QUERY_FULLSCREEN_THUMBNAILS, NULL, menu_st->userdata) == 0;
}

bool menu_driver_dismiss_fullscreen(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   struct menu_row_view entry;
#ifdef HAVE_RQR
   if (profile_qr.open)
   {
      profile_qr_close();
      return true;
   }
#endif
#ifdef HAVE_REMOTE_RETROPAD
#ifdef HAVE_RQR
   if (remote_pad_qr_open)
   {
      remote_pad_qr_close();
      return true;
   }
#endif
   if (input_remote_pad_active())
   {
      input_remote_pad_stop(true);
      return true;
   }
#endif
   /* into a viewer's shader options, or from its pages back to it */
   if (     menu_st->driver_ctx && menu_st->driver_ctx->environ_cb
         && menu_st->driver_ctx->environ_cb(
            MENU_ENVIRON_FULLSCREEN_SHADERS, NULL, menu_st->userdata) == 0)
      return true;
   if (!menu_driver_fullscreen_viewer())
      return false;
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get(&entry, 0, menu_st->selection_ptr, NULL, true);
   menu_entry_action(&entry, menu_st->selection_ptr, MENU_ACTION_CANCEL);
   return true;
}

/* A preview refresh often leaves the selected name in the same slot.
 * Require the full path and type even there, since sorting can move it. */
static size_t menu_preview_find_row(const menu_rows_t *list, size_t previous,
      unsigned type, const char *path)
{
   size_t i;
   if (previous < list->size && list->list[previous].type == type
         && string_is_equal(list->list[previous].path, path))
      return previous;

   /* Probe large name-sorted lists without building a separate index.
    * Archive groups can break name ordering, so keep the full scan
    * as a fallback whenever the probe cannot find an exact match. */
   if (list->browser_sortable && list->size >= 64
         && (type == FILE_TYPE_DIRECTORY || menu_entry_is_filename(type)))
   {
      const settings_t *settings = config_get_ptr();
      if (settings->uints.menu_file_browser_sort == MENU_BROWSER_SORT_NAME)
      {
         bool desc = settings->bools.menu_file_browser_descending;
         size_t lo = 0, hi = list->size;
         while (lo < hi)
         {
            size_t mid = lo + (hi - lo) / 2;
            const struct menu_row *item = &list->list[mid];
            int order;
            if (!item->path)
               break;
            if ((item->type == FILE_TYPE_DIRECTORY) != (type == FILE_TYPE_DIRECTORY))
               order = item->type == FILE_TYPE_DIRECTORY ? -1 : 1;
            else
               order = desc ? strcasecmp(path, item->path)
                            : strcasecmp(item->path, path);
            if (!order)
            {
               if (item->type == type && string_is_equal(item->path, path))
                  return mid;
               /* Case-sensitive shares can have several spellings of
                * the same folded name. Check the tied run first. */
               i = mid;
               while (i > lo && string_is_equal_noncase(list->list[i - 1].path, path))
                  i--;
               for (; i < hi && string_is_equal_noncase(list->list[i].path, path); i++)
                  if (list->list[i].type == type && string_is_equal(list->list[i].path, path))
                     return i;
               break;
            }
            if (order < 0)
               lo = mid + 1;
            else
               hi = mid;
         }
      }
   }
   for (i = 0; i < list->size; i++)
      if (list->list[i].type == type && string_is_equal(list->list[i].path, path))
         break;
   return i;
}

int generic_menu_entry_action(
      void *userdata, struct menu_row_view *entry, size_t i,
      enum menu_action action)
{
   int ret                        = 0;
   struct menu_state *menu_st     = &menu_driver_state;
   const menu_ctx_driver_t
      *menu_driver_ctx            = menu_st->driver_ctx;
   settings_t   *settings         = config_get_ptr();
   void *menu_userdata            = menu_st->userdata;
   bool wraparound_enable         = settings->bools.menu_navigation_wraparound_enable;
   bool scroll_mode               = menu_st->scroll.mode;
   size_t scroll_accel            = menu_st->scroll.acceleration;
   menu_list_t *menu_list         = menu_st->entries.list;
   menu_rows_t *selection_buf     = menu_list ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
   menu_rows_t *menu_stack        = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;
   size_t selection_buf_size      = selection_buf ? selection_buf->size : 0;
   bool empty_browser             = selection_buf && selection_buf->browser_status;
   const struct menu_row *row    = i < selection_buf_size
      ? &selection_buf->list[i] : NULL;
   menu_file_list_cbs_t *cbs      = row ? (menu_file_list_cbs_t*)row->actiondata : NULL;
#ifdef HAVE_ACCESSIBILITY
   bool accessibility_enable      = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
   access_state_t *access_st      = access_state_get_ptr();
#endif

#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_action(entry, action))
      return 0;
#endif
   if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_CAMERA_PREVIEW)
   {
      if (action == MENU_ACTION_OK || (menu_camera_full && action == MENU_ACTION_CANCEL))
      {
         menu_camera_full = !menu_camera_full && settings->bools.camera_allow
               && (menu_camera_state == CAMERA_PREVIEW_SHARED
                  || menu_camera_state == CAMERA_PREVIEW_OWN);
         return 0;
      }
      if (action != MENU_ACTION_NOOP)
         menu_camera_full = false;
   }

   switch (action)
   {
      case MENU_ACTION_UP:
         if (selection_buf_size > 0)
         {
            /* a repeat moves the entries its clock made due (see
             * menu_event()); a press moves one */
            unsigned scroll_speed  = menu_st->scroll.steps
               ? menu_st->scroll.steps
               : (unsigned)((MAX(scroll_accel, 2) - 2) / 4 + 1);
            if (!(menu_st->selection_ptr == 0 && !wraparound_enable))
            {
               size_t idx             = 0;
               if (menu_st->selection_ptr >= scroll_speed)
                  idx = menu_st->selection_ptr - scroll_speed;
               else
               {
                  idx  = selection_buf_size - 1;
                  if (!wraparound_enable)
                     idx = 0;
               }

               menu_st->selection_ptr = idx;
               if (menu_st->driver_ctx->navigation_set)
                  menu_st->driver_ctx->navigation_set(menu_st->userdata, true);

               if (menu_driver_ctx->navigation_decrement)
                  menu_driver_ctx->navigation_decrement(menu_userdata);
#ifdef HAVE_AUDIOMIXER
               if (selection_buf_size != 1)
                  audio_driver_mixer_play_scroll_sound(true);
#endif
            }
         }
         break;
      case MENU_ACTION_DOWN:
         if (selection_buf_size > 0)
         {
            /* a repeat moves the entries its clock made due (see
             * menu_event()); a press moves one */
            unsigned scroll_speed  = menu_st->scroll.steps
               ? menu_st->scroll.steps
               : (unsigned)((MAX(scroll_accel, 2) - 2) / 4 + 1);
            if (!(menu_st->selection_ptr >= selection_buf_size - 1
                  && !wraparound_enable))
            {
               if ((menu_st->selection_ptr + scroll_speed) < selection_buf_size)
               {
                  size_t idx             = menu_st->selection_ptr + scroll_speed;
                  menu_st->selection_ptr = idx;
                  if (menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
               }
               else
               {
                  if (wraparound_enable)
                  {
                     bool pending_push = false;
                     menu_driver_ctl(MENU_NAVIGATION_CTL_CLEAR, &pending_push);
                  }
                  else
                  {
                     size_t menu_list_size     = menu_st->entries.list ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size : 0;
                     size_t new_selection      = menu_list_size - 1;

                     menu_st->selection_ptr    = new_selection;

                     if (menu_st->driver_ctx->navigation_set_last)
                        menu_st->driver_ctx->navigation_set_last(menu_st->userdata);
                  }
               }

               if (menu_driver_ctx->navigation_increment)
                  menu_driver_ctx->navigation_increment(menu_userdata);
#ifdef HAVE_AUDIOMIXER
               if (selection_buf_size != 1)
                  audio_driver_mixer_play_scroll_sound(false);
#endif
            }
         }
         break;
      case MENU_ACTION_SCROLL_UP:
         if (scroll_mode == MENU_SCROLL_PAGE)
         {
            if (selection_buf_size > 0)
            {
               unsigned scroll_speed  = (unsigned)((MAX(scroll_accel, 2) - 2) / 4 + 10);
#ifdef HAVE_AUDIOMIXER
               if (menu_st->selection_ptr != 0)
                  audio_driver_mixer_play_scroll_sound(true);
#endif
               if (!(menu_st->selection_ptr == 0 && !wraparound_enable))
               {
                  size_t idx             = 0;
                  if (menu_st->selection_ptr >= scroll_speed)
                     idx                 = menu_st->selection_ptr - scroll_speed;

                  menu_st->selection_ptr = idx;
                  if (menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, true);

                  if (menu_driver_ctx->navigation_decrement)
                     menu_driver_ctx->navigation_decrement(menu_userdata);
               }
            }
         }
         else /* MENU_SCROLL_START_LETTER */
         {
#ifdef HAVE_AUDIOMIXER
            size_t selection_old = menu_st->selection_ptr;
#endif
            if (
                     menu_st->scroll.index_size
                  && menu_st->selection_ptr != 0
               )
            {
               size_t l   = menu_st->scroll.index_size - 1;

               while (l
                     && menu_st->scroll.index_list[l - 1]
                     >= menu_st->selection_ptr)
                  l--;

               if (l > 0)
                  menu_st->selection_ptr = menu_st->scroll.index_list[l - 1];

               if (menu_driver_ctx->navigation_descend_alphabet)
                  menu_driver_ctx->navigation_descend_alphabet(
                        menu_userdata, &menu_st->selection_ptr);
            }
#ifdef HAVE_AUDIOMIXER
            if (menu_st->selection_ptr != selection_old)
               audio_driver_mixer_play_scroll_sound(true);
#endif
         }
         break;
      case MENU_ACTION_SCROLL_DOWN:
         if (scroll_mode == MENU_SCROLL_PAGE)
         {
            if (selection_buf_size > 0)
            {
               unsigned scroll_speed  = (unsigned)((MAX(scroll_accel, 2) - 2) / 4 + 10);
#ifdef HAVE_AUDIOMIXER
               if (menu_st->selection_ptr != selection_buf_size - 1)
                  audio_driver_mixer_play_scroll_sound(false);
#endif
               if (!(menu_st->selection_ptr >= selection_buf_size - 1
                     && !wraparound_enable))
               {
                  if ((menu_st->selection_ptr + scroll_speed) < selection_buf_size)
                  {
                     size_t idx             = menu_st->selection_ptr + scroll_speed;
                     menu_st->selection_ptr = idx;
                     if (menu_st->driver_ctx->navigation_set)
                        menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
                  }
                  else
                  {
                     size_t menu_list_size     = menu_st->entries.list ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size : 0;
                     size_t new_selection      = menu_list_size - 1;

                     menu_st->selection_ptr    = new_selection;

                     if (menu_st->driver_ctx->navigation_set_last)
                        menu_st->driver_ctx->navigation_set_last(menu_st->userdata);
                  }

                  if (menu_driver_ctx->navigation_increment)
                     menu_driver_ctx->navigation_increment(menu_userdata);
               }
            }
         }
         else /* MENU_SCROLL_START_LETTER */
         {
            if (menu_st->scroll.index_size)
            {
#ifdef HAVE_AUDIOMIXER
               size_t selection_old = menu_st->selection_ptr;
#endif
               if (menu_st->selection_ptr == menu_st->scroll.index_list[menu_st->scroll.index_size - 1])
                  menu_st->selection_ptr = selection_buf_size - 1;
               else
               {
                  size_t l               = 0;
                  while (l < menu_st->scroll.index_size - 1
                        && menu_st->scroll.index_list[l + 1] <= menu_st->selection_ptr)
                     l++;
                  menu_st->selection_ptr = menu_st->scroll.index_list[l + 1];

                  if (menu_st->selection_ptr >= selection_buf_size)
                     menu_st->selection_ptr = selection_buf_size - 1;
               }

               if (menu_driver_ctx->navigation_ascend_alphabet)
                  menu_driver_ctx->navigation_ascend_alphabet(
                        menu_userdata, &menu_st->selection_ptr);
#ifdef HAVE_AUDIOMIXER
               if (menu_st->selection_ptr != selection_old)
                  audio_driver_mixer_play_scroll_sound(false);
#endif
            }
         }
         break;
      case MENU_ACTION_SCROLL_HOME:
      {
#ifdef HAVE_AUDIOMIXER
         size_t selection_old = menu_st->selection_ptr;
#endif
         menu_st->selection_ptr = 0;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);

#ifdef HAVE_AUDIOMIXER
         if (menu_st->selection_ptr != selection_old)
            audio_driver_mixer_play_scroll_sound(true);
#endif
         break;
      }
      case MENU_ACTION_SCROLL_END:
      {
#ifdef HAVE_AUDIOMIXER
         size_t selection_old   = menu_st->selection_ptr;
#endif
         menu_st->selection_ptr = selection_buf_size ? selection_buf_size - 1 : 0;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);

#ifdef HAVE_AUDIOMIXER
         if (menu_st->selection_ptr != selection_old)
            audio_driver_mixer_play_scroll_sound(false);
#endif
         break;
      }
      case MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY:
      case MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY:
         action_cycle_thumbnail(action);
         break;
      case MENU_ACTION_CANCEL:
         if (cbs && cbs->action_cancel)
            ret = cbs->action_cancel(entry->path,
                  entry->label, entry->type, i);
         else if (empty_browser && !selection_buf_size)
            ret = action_cancel_pop_default(NULL, NULL, 0, 0);
         break;
      case MENU_ACTION_OK:
         if (cbs && cbs->action_ok)
            ret = cbs->action_ok(cbs->action_ok_full_path ? row->path : entry->path,
                  entry->label, entry->type, i, entry->entry_idx);
         break;
      case MENU_ACTION_START:
         if (cbs && cbs->action_start)
            ret = cbs->action_start(entry->path,
                  entry->label, entry->type, i, entry->entry_idx);
         break;
      case MENU_ACTION_LEFT:
         if (cbs && cbs->action_left)
            ret = cbs->action_left(entry->type, entry->label, false);
         break;
      case MENU_ACTION_RIGHT:
         if (cbs && cbs->action_right)
            ret = cbs->action_right(entry->type, entry->label, false);
         break;
      case MENU_ACTION_INFO:
         if (cbs && cbs->action_info)
            ret = cbs->action_info(entry->type, entry->label);
         break;
      case MENU_ACTION_SELECT:
         if (cbs && cbs->action_select)
            ret = cbs->action_select(entry, i);
         break;
      case MENU_ACTION_SEARCH:
         menu_input_dialog_start_search();
         break;
      case MENU_ACTION_SCAN:
         if (cbs && cbs->action_scan)
            ret = cbs->action_scan(entry->path,
                  entry->label, entry->type, i);
         break;
      case MENU_ACTION_RESUME:
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
         break;
      default:
         break;
   }

   if (MENU_ENTRIES_NEEDS_REFRESH(menu_st) && (selection_buf_size || empty_browser)
         && !menu_displaylist_filebrowser_busy())
   {
      /* The action handler dispatched above is free to tear the menu
       * down and build it again from scratch - a menu or video reinit,
       * a driver switch, a language change and 'close content' all end
       * up in RARCH_MENU_CTL_DEINIT, which menu_list_free()s every
       * menu_stack[i] / selection_buf[i] before menu_list_new()
       * allocates replacements.
       *
       * The pointers captured on entry to this function are dangling in
       * that case, so re-fetch them from menu_st before handing them to
       * the displaylist push. */
      menu_list         = menu_st->entries.list;
      selection_buf     = menu_list
         ? MENU_LIST_GET_SELECTION(menu_list, (unsigned)0) : NULL;
      menu_stack        = menu_list
         ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;

      if (selection_buf && menu_stack)
      {
         /* A rebuild no key asked for (MENU_ACTION_NOOP: a task
          * finishing, a pad plugged in) keeps the cursor on its entry:
          * some lists reset it, or move it to their checked entry, on
          * every build. Where rows shifted or changed, the menu level
          * changed, or a key caused the rebuild, the list's own choice
          * stands.
          *
          * The rebuild frees the old entry's strings, so its path is
          * remembered as a hash (no copy, no allocation) together with
          * its type. A hash collision can only keep the cursor on the
          * same row of a list of the same size at the same level. */
         size_t old_size       = selection_buf->size;
         size_t old_depth      = menu_stack->size;
         size_t old_selection  = menu_st->selection_ptr;
         unsigned old_type     = 0;
         uint32_t old_hash     = 0;
         bool keep_cursor      = false;
         bool slot_row         = false;
         /* Unsorted staged rows retain their positions as the list
          * grows. Playlist views may move rows, so retain their source
          * index below. */
         bool rows_in_place    = menu_displaylist_staged_pending();
         bool xmb_view = string_is_equal(menu_driver_ident(), "xmb");
         bool keep_sorted_game = rows_in_place && old_selection < old_size
               /* Keep XMB at the head while a sorted preview fills in.
                * Once below it, retain the game the user selected. */
               && (!xmb_view || old_selection != 0)
               && (selection_buf->list[old_selection].type == FILE_TYPE_RPL_ENTRY
                  || (xmb_view && selection_buf->list[old_selection].type == FILE_TYPE_DIRECTORY
                     && selection_buf->list[old_selection].actiondata
                     && ((menu_file_list_cbs_t*)selection_buf->list[old_selection].actiondata)->enum_idx
                           == MENU_ENUM_LABEL_PLAYLIST_VIEW_FOLDER))
               && (xmb_view || menu_displaylist_playlist_view_title_order());
         size_t game_index     = keep_sorted_game
               ? selection_buf->list[old_selection].entry_idx : 0;
         const char *preview_path = NULL;
         char *preview_copy = NULL;
         struct menu_string_store *preview_strings = NULL;

         if (old_selection < old_size && selection_buf->list[old_selection].path)
         {
            const struct menu_row *selected = &selection_buf->list[old_selection];
            old_type = selected->type;
            if (menu_dirwalk_preview_active() || menu_displaylist_filebrowser_pending())
            {
               /* Prefer the action snapshot. After a move or truncation,
                * keep the immutable name pool alive across the rebuild. */
               if (entry == &menu_st->iterate_entry && i == old_selection
                     && string_is_equal(entry->path, selected->path))
                  preview_path = entry->path;
               else if (menu_string_store_has(selection_buf->strings, selected->path))
               {
                  preview_strings = selection_buf->strings;
                  menu_string_store_retain(preview_strings);
                  preview_path = selected->path;
               }
               else
               {
                  preview_copy = strdup(selected->path);
                  preview_path = preview_copy;
               }
            }
            if (!preview_path && action == MENU_ACTION_NOOP)
            {
               /* Slot rows have fixed indices. Their displayed path
                * changes when a save date becomes an empty marker. */
               if (old_type == MENU_SETTING_ACTION_STATE_SLOT_RUN ||
                     old_type == MENU_SETTING_DROPDOWN_SETTING_INT_ITEM ||
                     old_type == MENU_SETTING_DROPDOWN_SETTING_INT_ITEM_SPECIAL)
                  menu_savestate_row_slot(old_selection, 0, &slot_row);
               old_hash = djb2_calculate(slot_row ? selected->label : selected->path);
               keep_cursor = true;
            }
         }

         menu_driver_displaylist_push(
               menu_st,
               settings,
               selection_buf,
               menu_stack);

         if (preview_path)
         {
            const menu_rows_t *new_buf = menu_st->entries.list
                  ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0) : NULL;
            const menu_rows_t *new_stack = menu_st->entries.list
                  ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
            if (new_buf && new_stack && new_stack->size == old_depth)
            {
               size_t index = menu_preview_find_row(new_buf, old_selection,
                     old_type, preview_path);
               if (index < new_buf->size)
               {
                  menu_st->selection_ptr = index;
                  if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
               }
            }
            if (preview_strings)
               menu_string_store_release(preview_strings);
            else if (preview_copy)
               free(preview_copy);
         }
         else if (keep_sorted_game)
         {
            const menu_list_t *lists = menu_st->entries.list;
            const menu_rows_t *games = lists ? MENU_LIST_GET_SELECTION(lists, 0) : NULL;
            const menu_rows_t *stack = lists ? MENU_LIST_GET(lists, 0) : NULL;
            size_t index;
            for (index = 0; games && stack && stack->size == old_depth && index < games->size; index++)
               if (games->list[index].type == old_type
                     && games->list[index].entry_idx == game_index)
               {
                  menu_st->selection_ptr = index;
                  if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
                     menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
                  break;
               }
         }
         else if (keep_cursor && menu_st->selection_ptr != old_selection)
         {
            const menu_rows_t *new_buf   = menu_st->entries.list
               ? MENU_LIST_GET_SELECTION(menu_st->entries.list, (unsigned)0)
               : NULL;
            const menu_rows_t *new_stack = menu_st->entries.list
               ? MENU_LIST_GET(menu_st->entries.list, (unsigned)0)
               : NULL;

            if (     new_buf
                  && new_stack
                  && new_stack->size == old_depth
                  && (new_buf->size == old_size
                     || (rows_in_place && old_selection < new_buf->size))
                  && new_buf->list[old_selection].type == old_type
                  && new_buf->list[old_selection].path
                  && (!slot_row || new_buf->list[old_selection].label)
                  && djb2_calculate(slot_row ? new_buf->list[old_selection].label
                     : new_buf->list[old_selection].path) == old_hash)
            {
               menu_st->selection_ptr = old_selection;
               if (     menu_st->driver_ctx
                     && menu_st->driver_ctx->navigation_set)
                  menu_st->driver_ctx->navigation_set(menu_st->userdata,
                        true);
            }
         }
      }
      menu_st->flags   &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }

#ifdef HAVE_ACCESSIBILITY
   if (     action != 0
         && is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled)
         && !menu_input_dialog_get_display_kb())
   {
      char current_value[128];
      char title_name[NAME_MAX_LENGTH];
      char speak_string[512];

      title_name  [0]  = '\0';

      get_current_menu_value(menu_st,
            current_value, sizeof(current_value));

      switch (action)
      {
         case MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE:
            menu_entries_get_title(title_name, sizeof(title_name));
            break;
         case MENU_ACTION_START:
            /* if equal to '..' we break, else we fall-through */
            if (string_starts_with_size(current_value, "...",
                     STRLEN_CONST("...")))
               break;
            /* fall-through */
         case MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE_LABEL:
         case MENU_ACTION_OK:
         case MENU_ACTION_LEFT:
         case MENU_ACTION_RIGHT:
         case MENU_ACTION_CANCEL:
            menu_entries_get_title(title_name, sizeof(title_name));
            /* fall-through */
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
         case MENU_ACTION_SCROLL_UP:
         case MENU_ACTION_SCROLL_DOWN:
         case MENU_ACTION_SELECT:
         case MENU_ACTION_SEARCH:
         case MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL:
            break;
         case MENU_ACTION_SCAN:
         case MENU_ACTION_INFO:
         default:
            break;
      }

      if (*title_name)
      {
         size_t _len             = strlcpy(speak_string,
               title_name, sizeof(speak_string));
         speak_string[  _len]    = ' ';
         speak_string[++_len]    = '\0';
         _len += menu_driver_get_current_menu_label(
               menu_st,
               speak_string + _len,
               sizeof(speak_string) - _len);
         if (!string_is_equal(current_value, "..."))
         {
            speak_string[  _len] = ' ';
            speak_string[++_len] = '\0';
            strlcpy(speak_string       + _len,
                  current_value,
                  sizeof(speak_string) - _len);
         }
      }
      else
      {
         size_t _len = menu_driver_get_current_menu_label(
               menu_st,
               speak_string,
               sizeof(speak_string));
         if (!string_is_equal(current_value, "..."))
         {
            speak_string[  _len] = ' ';
            speak_string[++_len] = '\0';
            strlcpy(speak_string       + _len,
                  current_value,
                  sizeof(speak_string) - _len);
         }
      }

      if (*speak_string)
         accessibility_speak_priority(
               accessibility_enable,
               accessibility_narrator_speech_speed,
               speak_string, 10);
   }
#endif
   return ret;
}

/* Iterate the menu driver for one frame. */
/* Advance work a displaylist left unfinished, and rebuild the list
 * when it completes.
 *
 * ENTRIES_NEED_REFRESH is otherwise consumed only in
 * generic_menu_entry_action(), i.e. when the user presses something.
 * Anything that yields mid-build therefore sat unfinished until the
 * next keypress: a playlist read that did not fit its first slice
 * showed an empty list, and populated only after backing out and
 * re-entering.  This is the pump that was missing - it runs every
 * frame, with no input required.
 *
 * Only a genuinely pending parse does any work here, so a menu with
 * nothing outstanding costs one predictable branch. */
static void menu_driver_pump_pending(struct menu_state *menu_st,
      settings_t *settings)
{
   nbio_budget_t b;
   menu_list_t *menu_list;
   menu_rows_t *selection_buf;
   menu_rows_t *menu_stack;
   int r;

   if (!playlist_init_cached_pending())
      return;

   /* One slice of the shared per-frame I/O window, the same budget
    * the directory walks and the scanner draw from. */
   task_nbio_slice_open(&b);
   r = playlist_init_cached_continue(menu_playlist_within_budget, &b);
   task_nbio_slice_close(&b);

   if (r == 0)
      return;   /* still reading; come back next frame */

   if (r > 0)
      playlist_init_cached_finish();

   /* Ready (or failed): rebuild the list now rather than waiting for
    * the user to press something. */
   if (!(menu_list = menu_st->entries.list))
      return;
   selection_buf = MENU_LIST_GET_SELECTION(menu_list, 0);
   menu_stack    = MENU_LIST_GET(menu_list, 0);

   if (selection_buf && menu_stack)
      menu_driver_displaylist_push(menu_st, settings,
            selection_buf, menu_stack);

   menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

#ifdef HAVE_PYROWAVE
static void menu_driver_pyrowave_refresh(struct menu_state *menu_st,
      settings_t *settings)
{
   menu_rows_t *stack, *entries;
   bool recording;
   menu_st->frame_work &= ~MENU_FRAME_WORK_PYROWAVE;
   if (!menu_st->entries.list) return;
   stack = MENU_LIST_GET(menu_st->entries.list, 0);
   entries = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   if (!stack || !stack->size || !entries)
      return;
   recording = string_is_equal(stack->list[stack->size - 1].label,
         MENU_ENUM_LABEL_DEFERRED_RECORDING_SETTINGS_LIST_STR);
#ifdef HAVE_OZONE
   if ((string_is_equal(stack->list[stack->size - 1].label, MENU_ENUM_LABEL_NETPLAY_TAB_STR)
         || (recording && stack->size == 2 && stack->list[0].type == MENU_NETPLAY_TAB
            && !settings->uints.menu_ozone_main_menu_layout))
         && string_is_equal(menu_driver_ident(), "ozone")
         && !settings->bools.kiosk_mode_enable)
   {
      size_t i, target = 0;
      size_t selected = menu_st->selection_ptr;
      const menu_file_list_cbs_t *cbs = selected < entries->size
            ? (const menu_file_list_cbs_t*)entries->list[selected].actiondata : NULL;
      enum msg_hash_enums id = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
      char key[sizeof(((record_pyrowave_lan_peer_t*)0)->key)] = {0};

      /* A request can insert tiles before the selected peer. Keep its
       * discovery key across the rebuild, even for duplicate names. */
      if (id == MENU_ENUM_LABEL_PYROWAVE_SEND && entries->list[selected].label)
         strlcpy(key, entries->list[selected].label, sizeof(key));
      if (!menu_driver_displaylist_push(menu_st, settings, entries, stack)
            || !menu_st->entries.list)
         return;
      entries = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      if (!entries || !entries->size)
         return;
      for (i = 0; i < entries->size; i++)
      {
         cbs = (const menu_file_list_cbs_t*)entries->list[i].actiondata;
         if (!cbs)
            continue;
         /* When a peer or request disappears, avoid landing on a
          * different recipient or a consent action. */
         if (cbs->enum_idx == MENU_ENUM_LABEL_PYROWAVE_DEVICES)
            target = i;
         if (cbs->enum_idx == id && (id != MENU_ENUM_LABEL_PYROWAVE_SEND
                  || string_is_equal(entries->list[i].label, key)))
         {
            target = i;
            break;
         }
      }
      if (menu_st->selection_ptr != target)
      {
         menu_st->selection_ptr = target;
         if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
      }
      return;
   }
#endif
   if (recording)
      menu_driver_displaylist_push(menu_st, settings, entries, stack);
}
#endif

int menu_driver_media_startup_token(void)
{
   return retro_atomic_load_acquire_int(&menu_media_startup);
}

void menu_driver_media_startup_ready(int token)
{
   if (token & 1)
      retro_atomic_cas_int(&menu_media_startup, token, 0);
}

static void menu_driver_media_launch_clear(void)
{
   free(menu_media_launch_path);
   menu_media_launch_path = NULL;
   menu_media_launch_browsing = false;
   menu_media_launch_external_image = false;
}

bool menu_driver_media_can_open(const char *path)
{
   settings_t *settings = config_get_ptr();
   const menu_ctx_driver_t *driver = menu_driver_find_driver(settings,
         "menu", false);
   const char *ident = driver ? driver->ident : NULL;
   enum image_type_enum type;
   if (!path)
      return false;
#ifdef HAVE_MENU_DVD
   if (gfx_dvd_player_candidate(path)
         && !string_is_equal_noncase(path_get_extension(path), "iso"))
      return settings->bools.multimedia_builtin_mediaplayer_enable
         && (string_is_equal(ident, "ozone") || string_is_equal(ident, "xmb"));
   if (string_starts_with_size(path, "cdrom://", STRLEN_CONST("cdrom://")))
      return settings->bools.multimedia_builtin_mediaplayer_enable
         && (string_is_equal(ident, "ozone") || string_is_equal(ident, "xmb"));
#endif
#ifdef HAVE_AUDIOMIXER
   if (path_is_media_type(path) == RARCH_CONTENT_MUSIC)
      return settings->bools.multimedia_builtin_mediaplayer_enable
         && !strstr(path, "://") && !path_contains_compressed_file(path)
         && audio_driver_mixer_extension_supported(path_get_extension(path))
         && (string_is_equal(ident, "ozone") || string_is_equal(ident, "xmb")
            || string_is_equal(ident, "rgui") || string_is_equal(ident, "glui")
            || string_is_equal(ident, "pix16"));
#endif
   type = image_texture_get_type(path);
   return !(type == IMAGE_TYPE_NONE || type == IMAGE_TYPE_DDS
         || strstr(path, "://")
         || (path_contains_compressed_file(path)
            && (image_type_is_movie(type)))
         || ((image_type_is_movie(type))
            ? !settings->bools.multimedia_builtin_mediaplayer_enable
            : !settings->bools.multimedia_builtin_imageviewer_enable)
         || (!string_is_equal(ident, "ozone") && !string_is_equal(ident, "xmb")
            && !string_is_equal(ident, "rgui") && !string_is_equal(ident, "glui")
            && !string_is_equal(ident, "pix16")));
}

/* Queues @path to be shown selected in its directory once the menu is
 * up, and opened as if picked there.  A viewer launch covers the menu
 * until the viewer is up; any other launch shows the menu as it is. */
static bool menu_driver_launch_open(const char *path, bool cover)
{
   char *copy = (char *)malloc(PATH_MAX_LENGTH);
   const char *member = path_get_archive_delim(path);
   size_t length = member ? (size_t)(member - path) : strlen(path);
   if (!copy)
      return false;
   if (length >= PATH_MAX_LENGTH)
   {
      free(copy);
      return false;
   }
   memcpy(copy, path, length);
   copy[length] = '\0';
   if ((!string_starts_with_size(copy, "cdrom://", STRLEN_CONST("cdrom://"))
            && !path_resolve_realpath(copy, PATH_MAX_LENGTH, false))
         || (member && strlcat(copy, member, PATH_MAX_LENGTH) >= PATH_MAX_LENGTH))
   {
      free(copy);
      return false;
   }
   free(menu_media_launch_path);
   menu_media_launch_path = copy;
   menu_media_launch_browsing = menu_media_launch_activate = false;
   menu_media_launch_external_image = false;
   menu_media_launch_serial = menu_media_launch_serial >= 0x3fffffffU
      ? 1 : menu_media_launch_serial + 1;
   retro_atomic_store_release_int(&menu_media_startup,
         cover ? (int)(menu_media_launch_serial << 1) : 0);
   return true;
}

bool menu_driver_media_open(const char *path)
{
#ifdef MENU_ASYNC_MOVIE
   menu_movie_cancel();
#endif
   if (!path)
   {
      menu_driver_media_launch_clear();
      menu_media_launch_activate = false;
      retro_atomic_store_release_int(&menu_media_startup, 0);
      return false;
   }
   if (!menu_driver_media_can_open(path))
      return false;
#ifdef HAVE_MENU_DVD
   if (gfx_dvd_player_candidate(path))
      return menu_driver_launch_open(path, false);
#endif
   return menu_driver_launch_open(path, true);
}

bool menu_driver_open_external_image(const char *path)
{
   if (!menu_driver_media_open(path))
      return false;
   menu_media_launch_external_image = true;
   return true;
}

bool menu_driver_detect_core_open(const char *path)
{
   const menu_ctx_driver_t *driver = menu_driver_find_driver(
         config_get_ptr(), "menu", false);
   if (     !path || !*path
         || !driver || string_is_equal(driver->ident, "null"))
      return false;
   return menu_driver_launch_open(path, false);
}

static enum menu_action menu_driver_media_launch(struct menu_state *menu_st,
      enum menu_action action)
{
   menu_rows_t *list;
   size_t i;
   const char *selected;
   if (action != MENU_ACTION_NOOP && menu_driver_media_startup_token())
   {
      menu_driver_media_open(NULL);
      return action;
   }
   if (!menu_media_launch_path || !menu_st->driver_data
         || !menu_st->entries.list || task_content_load_pending())
      return action;
#ifdef HAVE_MENU_DVD
   if (gfx_dvd_player_candidate(menu_media_launch_path)
         && menu_st->driver_ctx && menu_st->driver_ctx->environ_cb)
   {
      menu_st->driver_ctx->environ_cb(MENU_ENVIRON_OPEN_DVD,
            menu_media_launch_path, menu_st->userdata);
      menu_driver_media_open(NULL);
      return MENU_ACTION_NOOP;
   }
#endif
   if (action != MENU_ACTION_NOOP)
   {
      menu_driver_media_open(NULL);
      return action;
   }
   if (!menu_media_launch_browsing)
   {
      char *directory = strdup(menu_media_launch_path);
      int result;
      char *member = directory ? (char*)path_get_archive_delim(directory) : NULL;
      if (!directory)
      {
         menu_driver_media_open(NULL);
         return action;
      }
      if (member)
         *member = '\0';
      else
         path_basedir(directory);
      menu_st->flags &= ~(MENU_ST_FLAG_PENDING_QUICK_MENU
            | MENU_ST_FLAG_PENDING_STARTUP_PAGE);
      result = generic_action_ok_displaylist_push(NULL, directory,
            MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
            ACTION_OK_DL_CONTENT_LIST);
      free(directory);
      if (result != 0)
         menu_driver_media_open(NULL);
      else
         menu_media_launch_browsing = true;
      return MENU_ACTION_NOOP;
   }
   if (menu_dirwalk_pending() || menu_displaylist_filebrowser_pending()
         || MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      return action;
   if (menu_st->driver_ctx->populate_entries)
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      if (stack && stack->size)
      {
         struct menu_row *entry = &stack->list[stack->size - 1];
         /* The asynchronous refresh may have retained the previous page. */
         menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
         menu_st->driver_ctx->populate_entries(menu_st->userdata,
               entry->path, entry->label, entry->type);
      }
   }
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   selected = path_get_archive_delim(menu_media_launch_path);
   selected = selected ? selected + 1 : path_basename(menu_media_launch_path);
   for (i = 0; list && i < list->size; i++)
      if (string_is_equal(list->list[i].path, selected))
      {
         menu_st->selection_ptr = i;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
         if (menu_media_launch_external_image)
            menu_st->external_image_row = i + 1;
         menu_driver_media_launch_clear();
         menu_media_launch_activate = true;
         return MENU_ACTION_OK;
      }
   menu_driver_media_open(NULL);
   return action;
}

/* Whether the list shown lists the controllers: Controllers, Port N
 * Controls and its Controllers, Add Controller, or a Device Index
 * dropdown */
static bool menu_driver_lists_pads(void)
{
   unsigned e;
   const char *path  = NULL;
   const char *label = NULL;
   menu_entries_get_last_stack(&path, &label, NULL, NULL, NULL);
   if (!label)
      return false;
   if (     string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_CONTROLLERS_LIST_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_USER_BINDS_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_ANALOG_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_OPTIONS_LIST_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_PERIPHERALS_LIST_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_CONTROLLERS_LIST_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_INPUT_PLAYS_AS_ADD_STR))
      return true;
   if (     !path
         || !string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_DROPDOWN_BOX_LIST_STR))
      return false;
   e = string_to_unsigned(path);
   return e >= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX
       && e <= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX_LAST;
}

/* Whether the list on screen lists the controllers, kept while two of
 * them show one name: asked as a list is made and as names come to be
 * shared, never as a frame runs. */
static void menu_driver_pads_listed_update(struct menu_state *menu_st)
{
   bool listed = menu_driver_lists_pads();
   /* the frame runs once more on a change, to begin or to clear */
   if (listed != menu_st->pads_listed)
      menu_st->frame_work |= MENU_FRAME_WORK_PAD_FIND;
   menu_st->pads_listed = listed;
}

/* A list was made for the screen (menu_displaylist_process()) */
void menu_driver_pads_list_made(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   if (INPUT_DEVICES_SHARE_NAME())
      menu_driver_pads_listed_update(menu_st);
}

/* Two connected controllers came to show one name, or no longer do
 * (input_config_retag_devices()): a list of the controllers on screen
 * is made again, so its rows take or drop what a press marks, and the
 * frame looks for presses while they are shared on such a list. */
void menu_driver_pads_alike_changed(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   const char *label          = NULL;
   if (!menu_st->entries.list)
   {
      menu_st->pads_listed = false;
      return;
   }
   menu_driver_pads_listed_update(menu_st);
   menu_st->frame_work |= MENU_FRAME_WORK_PAD_FIND;
   /* the lists of the controllers, and those naming them with a tag */
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   if (     menu_st->pads_listed
         || string_is_equal(label, MENU_ENUM_LABEL_INPUT_INFORMATION_STR)
         || string_is_equal(label,
               MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST_STR))
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE;
}

/* While two connected controllers show one name on a list of them, and
 * once more after, to clear what was kept then. Each pad is read where
 * the poll left it (input_driver_pad_held()). RGUI draws only what
 * changed, so a mark coming or going asks it to. */
static void menu_driver_mark_pressed_pads(struct menu_state *menu_st,
      gfx_display_t *p_disp, retro_time_t current_time)
{
   uint32_t marked = 0;
   /* with no name shared, a mark would only hide the value */
   bool share      = INPUT_DEVICES_SHARE_NAME() && menu_st->pads_listed;

   if (share)
   {
      int16_t scratch[INPUT_PAD_VIEW_AXES];
      unsigned s;
      for (s = 0; s < MAX_INPUT_DEVICES; s++)
      {
         unsigned a;
         uint16_t off = 0;
         uint32_t held;
         const int16_t *axes = input_driver_pad_held(s, &held, scratch);
         if (!axes)
         {
            menu_st->pad_pressed_us[s] = 0;
            menu_st->pad_down[s]       = 0;
            menu_st->pad_axis_off[s]   = 0;
            menu_st->pad_rest_known   &= ~(1u << s);
            continue;
         }
         /* an axis is pressed half its range from where it rested */
         if (!(menu_st->pad_rest_known & (1u << s)))
         {
            memcpy(menu_st->pad_axis_rest[s], axes,
                  sizeof(menu_st->pad_axis_rest[s]));
            menu_st->pad_rest_known |= 1u << s;
         }
         else
            for (a = 0; a < INPUT_PAD_VIEW_AXES; a++)
            {
               int d = axes[a] - menu_st->pad_axis_rest[s][a];
               if (d > 0x4000 || d < -0x4000)
                  off |= (uint16_t)(1u << a);
            }
         /* only a new press marks: a button left down (a shifter in
          * gear, a toggle) would hide the row's value */
         if (     (held & ~menu_st->pad_down[s])
               || (off & ~menu_st->pad_axis_off[s]))
            menu_st->pad_pressed_us[s] = current_time;
         menu_st->pad_down[s]     = held;
         menu_st->pad_axis_off[s] = off;
         if (     menu_st->pad_pressed_us[s]
               && current_time - menu_st->pad_pressed_us[s]
                  < MENU_PAD_PRESSED_HOLD_US)
            marked |= 1u << s;
      }
   }
   else
   {
      /* unread here, so a button down when marks are back is new, and
       * a press from before must not mark again */
      memset(menu_st->pad_down, 0, sizeof(menu_st->pad_down));
      memset(menu_st->pad_axis_off, 0, sizeof(menu_st->pad_axis_off));
      memset(menu_st->pad_pressed_us, 0, sizeof(menu_st->pad_pressed_us));
      menu_st->pad_rest_known = 0;
      menu_st->frame_work &= ~MENU_FRAME_WORK_PAD_FIND;
   }
   menu_st->pad_find_hint = share;
   if (marked != menu_st->pads_marked)
   {
      menu_st->pads_marked = marked;
      p_disp->flags       |= GFX_DISP_FLAG_FB_DIRTY;
   }
}

/* What a frame has to do beyond drawing, rarely: a deferred playlist
 * read to advance, presses to look for. Kept apart so that a frame
 * with neither tests one word. */
static VIDEO_NOINLINE void menu_driver_frame_work(struct menu_state *menu_st,
      gfx_display_t *p_disp, settings_t *settings, retro_time_t current_time)
{
   if (menu_st->frame_work & MENU_FRAME_WORK_PLAYLIST)
   {
      menu_driver_pump_pending(menu_st, settings);
      if (!playlist_init_cached_pending())
         menu_st->frame_work &= ~MENU_FRAME_WORK_PLAYLIST;
   }
#ifdef HAVE_PYROWAVE
   if (menu_st->frame_work & MENU_FRAME_WORK_PYROWAVE)
      menu_driver_pyrowave_refresh(menu_st, settings);
#endif
   if (menu_st->frame_work & MENU_FRAME_WORK_PAD_FIND)
      menu_driver_mark_pressed_pads(menu_st, p_disp, current_time);
}

#ifdef HAVE_NETWORKING
/* Only directory stack frames allocate this snapshot. The normal stack
 * destructor frees the search state and the trailing markup together. */
struct menu_http_directory
{
   menu_search_terms_t search;
   bool download;
   char html[1];
};

static struct menu_row *menu_browser_directory_page(void)
{
   menu_rows_t *stack = menu_driver_state.entries.list
      ? MENU_LIST_GET(menu_driver_state.entries.list, 0) : NULL;
   struct menu_row *page = stack && stack->size ? &stack->list[stack->size - 1] : NULL;
   return page && page->type == FILE_TYPE_HTTP_DIRECTORY_PAGE ? page : NULL;
}

static struct menu_row *menu_http_directory_page(void)
{
   struct menu_row *page = menu_browser_directory_page();
   return page && menu_content_url(page->path, strlen(page->path)) ? page : NULL;
}

#ifdef MENU_ASYNC_MOVIE
/* Only the main thread touches menu state. A cancelled open retains
 * its own URL and decoder until it finishes, never a driver pointer. */
struct menu_movie_job
{
   sthread_t *thread;
   char *url;
   gfx_anim_preview_t *preview;
   retro_atomic_int_t done;
   retro_atomic_int_t cancelled;
   bool audio;
   bool hardware;
   struct menu_movie_job *next;
};

static struct menu_movie_job *menu_movie_jobs;
static struct menu_movie_job *menu_movie_current;
static struct menu_movie_job *menu_movie_dispatch;

static void menu_movie_cancel(void)
{
   if (menu_movie_current)
   {
      if (menu_movie_current->thread)
         retro_atomic_store_release_int(&menu_movie_current->cancelled, 1);
      else
      {
         free(menu_movie_current->url);
         free(menu_movie_current);
      }
      menu_movie_current = NULL;
      retro_atomic_store_release_int(&menu_movie_loading, 0);
   }
}

static void menu_movie_worker(void *data)
{
   struct menu_movie_job *job = (struct menu_movie_job*)data;
   job->preview = gfx_anim_preview_open_viewer(job->url, -1, job->hardware, NULL);
   if (job->audio && job->preview && !retro_atomic_load_acquire_int(&job->cancelled))
      gfx_anim_preview_prime_audio(job->preview);
   if (retro_atomic_load_acquire_int(&job->cancelled))
   {
      gfx_anim_preview_close(job->preview);
      job->preview = NULL;
   }
   retro_atomic_store_release_int(&job->done, 1);
}

static int menu_movie_start(const char *url)
{
   settings_t *settings = config_get_ptr();
   struct menu_movie_job *job;
   job = (struct menu_movie_job*)calloc(1, sizeof(*job));
   if (!job)
      return -1;
   job->hardware = settings->uints.video_hw_decode != VIDEO_HW_DECODE_OFF;
   job->audio = settings->bools.menu_thumbnail_preview_audio;
   job->url = strdup(url);
   if (!job->url)
   {
      free(job);
      return -1;
   }
   menu_movie_current = job;
   retro_atomic_store_release_int(&menu_movie_loading, 1);
   return 0;
}

static void menu_movie_poll(bool shutdown)
{
   struct menu_movie_job **link = &menu_movie_jobs;
   /* Allow an immediate retry while one cancelled request drains.
    * Further retries replace the queued request without spawning more. */
   if (!shutdown && menu_movie_current && !menu_movie_current->thread
         && (!menu_movie_jobs || !menu_movie_jobs->next))
   {
      struct menu_movie_job *job = menu_movie_current;
      job->thread = sthread_create(menu_movie_worker, job);
      if (!job->thread)
      {
         const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
         menu_movie_cancel();
         runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
      else
      {
         job->next = menu_movie_jobs;
         menu_movie_jobs = job;
      }
   }
   while (*link)
   {
      struct menu_movie_job *job = *link;
      if (!shutdown && !retro_atomic_load_acquire_int(&job->done))
      {
         link = &job->next;
         continue;
      }
      sthread_join(job->thread);
      *link = job->next;
      if (job == menu_movie_current)
      {
         struct menu_state *menu = &menu_driver_state;
         menu_movie_current = NULL;
         if (!shutdown && menu->driver_ctx && menu->driver_ctx->environ_cb)
         {
            bool opened;
            menu_movie_dispatch = job;
            menu_media_launch_serial = menu_media_launch_serial >= 0x3fffffffU
               ? 1 : menu_media_launch_serial + 1;
            retro_atomic_store_release_int(&menu_media_startup,
                  (int)(menu_media_launch_serial << 1) | 1);
            retro_atomic_store_release_int(&menu_movie_loading, menu_driver_media_startup_token());
            opened = job->preview && menu->driver_ctx->environ_cb(
                  MENU_ENVIRON_OPEN_HTTP_MOVIE, job->url, menu->userdata) == 0;
            menu_movie_dispatch = NULL;
            if (!opened)
            {
               const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
               retro_atomic_store_release_int(&menu_media_startup, 0);
               runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
            }
         }
         else
            retro_atomic_store_release_int(&menu_movie_loading, 0);
      }
      gfx_anim_preview_close(job->preview);
      free(job->url);
      free(job);
   }
}
#endif

struct gfx_anim_preview *menu_driver_take_http_preview(const char *url)
{
#ifdef MENU_ASYNC_MOVIE
   if (menu_movie_dispatch && string_is_equal(menu_movie_dispatch->url, url))
   {
      gfx_anim_preview_t *preview = menu_movie_dispatch->preview;
      menu_movie_dispatch->preview = NULL;
      return preview;
   }
#endif
   (void)url;
   return NULL;
}

enum menu_http_media_target
{
   MENU_HTTP_MEDIA_DIRECTORY,
   MENU_HTTP_MEDIA_LOAD_CONTENT,
   MENU_HTTP_MEDIA_VIEWER
};

struct menu_http_movie
{
   char *url;
   enum menu_http_media_target target;
   char file[PATH_MAX_LENGTH];
   char directory[DIR_MAX_LENGTH];
};

static struct menu_http_movie *menu_cached_movie;

static void menu_http_movie_free(struct menu_http_movie *movie)
{
   if (!movie)
      return;
   if (*movie->file)
      filestream_delete(movie->file);
   if (*movie->directory)
      filestream_delete(movie->directory);
   free(movie->url);
   free(movie);
}

static void menu_http_movie_finish(retro_task_t *task, void *data, void *userdata,
      const char *error)
{
   struct menu_http_movie *movie = (struct menu_http_movie*)userdata;
   struct menu_row *page = menu_http_directory_page();
   http_transfer_data_t *response = (http_transfer_data_t*)data;
   menu_rows_t *list = page ? MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0) : NULL;
   char url[PATH_MAX_LENGTH];
   if (task == menu_content_download)
   {
      bool target_valid;
      menu_content_download = NULL;
      if (movie->target == MENU_HTTP_MEDIA_VIEWER)
         target_valid = menu_paste_viewer_active();
      else if (movie->target == MENU_HTTP_MEDIA_LOAD_CONTENT)
         target_valid = menu_load_content_row(menu_content_download_row)
               && !menu_paste_viewer_active();
      else
         target_valid = list && menu_content_download_row < list->size
               && net_http_url_join(url, sizeof(url), page->path,
                     list->list[menu_content_download_row].label) >= 0
               && string_is_equal(url, movie->url);
      if (target_valid && !error && response
            && response->status >= 200 && response->status < 300
            && (movie->target == MENU_HTTP_MEDIA_VIEWER ? menu_viewer_open_music(movie->file)
                              : menu_driver_media_open(movie->file)))
      {
         menu_http_movie_free(menu_cached_movie);
         menu_cached_movie = movie;
         return;
      }
   }
   menu_http_movie_free(movie);
}

static int menu_http_movie_open(const char *url, const char *name, size_t row,
      enum menu_http_media_target target)
{
   const char *parent = config_get_ptr()->paths.directory_cache;
   char fallback[DIR_MAX_LENGTH], leaf[96];
   struct menu_http_movie *movie;
   retro_task_t *task;
   int n;

#ifdef MENU_ASYNC_MOVIE
   menu_movie_cancel();
#endif
   if (target != MENU_HTTP_MEDIA_VIEWER && config_get_ptr()->uints.menu_file_browser_remote_video)
   {
      struct menu_state *menu = &menu_driver_state;
      /* A previously queued download must not replace the stream. */
      menu_content_download = NULL;
      if (!menu->driver_ctx || !menu->driver_ctx->environ_cb)
         return -1;
#ifdef MENU_ASYNC_MOVIE
      if (menu->driver_ctx->environ_cb(MENU_ENVIRON_HAS_HTTP_MOVIE,
               (void*)url, menu->userdata) != 0)
         return menu_movie_start(url);
#endif
      return menu->driver_ctx->environ_cb(MENU_ENVIRON_OPEN_HTTP_MOVIE,
            (void*)url, menu->userdata) == 0 ? 0 : -1;
   }

   /* Opening a remote movie inline can block the menu on network reads
    * for both video and audio. Queue one transfer to disk and let both
    * decoders seek the local file after completion. */
   if (menu_cached_movie && string_is_equal(url, menu_cached_movie->url)
         && (target == MENU_HTTP_MEDIA_VIEWER ? menu_viewer_open_music(menu_cached_movie->file)
                    : menu_driver_media_open(menu_cached_movie->file)))
   {
      menu_content_download = NULL;
      return 0;
   }
   if (!*parent)
   {
      if (path_is_empty(RARCH_PATH_CONFIG))
         return -1;
      fill_pathname_basedir(fallback, path_get(RARCH_PATH_CONFIG), sizeof(fallback));
      parent = fallback;
   }
   if (!path_is_directory(parent) && !path_mkdir(parent))
      return -1;
   movie = (struct menu_http_movie*)calloc(1, sizeof(*movie));
   if (!movie)
      return -1;
   snprintf(leaf, sizeof(leaf), "retroarch-movie-%llu",
         (unsigned long long)cpu_features_get_time_usec());
   if (fill_pathname_join(movie->directory, parent, leaf, sizeof(movie->directory))
            >= sizeof(movie->directory) || retro_vfs_mkdir_impl(movie->directory) != 0)
   {
      free(movie);
      return -1;
   }
   movie->target = target;
   /* The viewer uses the cached basename as its title. Keep the
    * remote name within the private directory and preserve its suffix. */
   n = -1;
   if (*name && *path_get_extension(name) && strlen(name) <= 255
         && !strpbrk(name, "/\\:*?\"<>|#\r\n"))
      n = snprintf(movie->file, sizeof(movie->file), "%s%c%s",
            movie->directory, PATH_DEFAULT_SLASH_C(), name);
   if (n < 0 || (size_t)n >= sizeof(movie->file))
      n = snprintf(movie->file, sizeof(movie->file), "%s%cMovie.%s",
            movie->directory, PATH_DEFAULT_SLASH_C(), path_get_extension(name));
   if (n < 0 || (size_t)n >= sizeof(movie->file))
      *movie->file = 0;
   if (*movie->file && (movie->url = strdup(url)) &&
         (task = (retro_task_t*)task_push_http_download_file(url, movie->file,
            false, name, menu_http_movie_finish, movie)))
   {
      menu_content_download = task;
      menu_content_download_row = row;
      return 0;
   }
   menu_http_movie_free(movie);
   return -1;
}

static void menu_http_movie_deinit(void)
{
#ifdef MENU_ASYNC_MOVIE
   menu_movie_cancel();
   menu_movie_poll(true);
#endif
#ifdef HAVE_RPNG
   menu_wallpaper_download = NULL;
#endif
   menu_content_download = NULL;
   menu_http_movie_free(menu_cached_movie);
   menu_cached_movie = NULL;
}

/* Let the HTTP row action apply the download/stream policy and resolve
 * the original href. A display name is not a local movie path. */
bool menu_driver_http_movie_row(const char *url)
{
   struct menu_row *page = menu_http_directory_page();
   menu_rows_t *list;
   size_t row = menu_driver_state.selection_ptr;
   char resolved[PATH_MAX_LENGTH];
   if (!page)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
   if (!list || row >= list->size || list->list[row].type != FILE_TYPE_MOVIE)
      return false;
   return !url || (list->list[row].label
         && net_http_url_join(resolved, sizeof(resolved), page->path, list->list[row].label) >= 0
         && string_is_equal(resolved, url));
}

/* Compare the encoded href, since the visible filename is URL-decoded.
 * A pasted URL without a matching directory row has no inline preview. */
bool menu_driver_http_movie_selected(const gfx_thumbnail_t *thumbnail)
{
   struct menu_row *page = menu_http_directory_page();
   menu_rows_t *list;
   size_t row = menu_driver_state.selection_ptr;
   char url[PATH_MAX_LENGTH];
   if (!page || !thumbnail->http_movie)
      return false;
   list = MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0);
   return list && row < list->size && list->list[row].type == FILE_TYPE_MOVIE
      && list->list[row].label
      && net_http_url_join(url, sizeof(url), page->path, list->list[row].label) >= 0
      && gfx_thumbnail_has_file(thumbnail, url);
}

static bool menu_http_download_page(const struct menu_row *page)
{
   const menu_file_list_cbs_t *cbs = page ? (const menu_file_list_cbs_t*)page->actiondata : NULL;
   const struct menu_http_directory *index = cbs ? (const struct menu_http_directory*)cbs->data.search : NULL;
   return index && index->download;
}

struct menu_http_game
{
   char url[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
};

static void menu_http_game_finish(retro_task_t *task, void *data, void *userdata,
      const char *error)
{
   struct menu_http_game *game = (struct menu_http_game*)userdata;
   http_transfer_data_t *response = (http_transfer_data_t*)data;
   if (task == menu_content_download)
   {
      struct menu_row *page = menu_http_directory_page();
      menu_rows_t *list = page ? MENU_LIST_GET_SELECTION(menu_driver_state.entries.list, 0) : NULL;
      size_t row = menu_content_download_row;
      menu_content_download = NULL;
      if (!error && response && response->status >= 200 && response->status < 300
            && (menu_driver_state.flags & MENU_ST_FLAG_ALIVE)
            && !menu_input_dialog_get_display_kb()
            && list && row < list->size && !menu_http_download_page(page))
      {
         struct menu_row *item = &list->list[row];
         char url[PATH_MAX_LENGTH];
         if (net_http_url_join(url, sizeof(url), page->path, item->label) >= 0
               && string_is_equal(url, game->url))
            menu_load_content_file(game->file, item->path, item->label,
                  item->type, row, item->entry_idx, true);
      }
   }
   free(game);
}

static void menu_http_save_content(const char *url, const char *href,
      size_t row, bool launch)
{
   const char *dir = config_get_ptr()->paths.directory_core_assets;
   char name[PATH_MAX_LENGTH], dst[PATH_MAX_LENGTH];
   const char *msg = msg_hash_to_str(MSG_DOWNLOAD_FAILED);
   int len = net_http_urldecode(name, sizeof(name), href);
   char folder[PATH_MAX_LENGTH];
   /* Preserve the basename for saves and core detection, without
    * replacing files explicitly saved by Content Downloader. */
   if (launch && *dir)
   {
      char leaf[32];
      snprintf(leaf, sizeof(leaf), "remote-%08x", (unsigned)djb2_calculate(url));
      if (strlen(dir) + strlen(leaf) + 2 > sizeof(folder))
         goto failure;
      fill_pathname_join(folder, dir, leaf, sizeof(folder));
      dir = folder;
   }
   /* Only a single decoded filename may be joined to Downloads. */
   if (len > 0 && (size_t)len == strlen(name) && !strpbrk(name, "/\\:")
         && !string_is_equal(name, ".") && !string_is_equal(name, "..")
         && *dir && strlen(dir) + len + 2 <= sizeof(dst)
         && (path_is_directory(dir) || path_mkdir(dir)))
   {
      fill_pathname_join(dst, dir, name, sizeof(dst));
      if (launch)
      {
         struct menu_http_game *game = (struct menu_http_game*)malloc(sizeof(*game));
         if (!game)
            goto failure;
         strlcpy(game->file, dst, sizeof(game->file));
         strlcpy(game->url, url, sizeof(game->url));
         if ((menu_content_download = (retro_task_t*)task_push_http_download_file(
                     url, dst, false, name, menu_http_game_finish, game)))
         {
            menu_content_download_row = row;
            return;
         }
         free(game);
      }
      else if (task_push_http_download_file(url, dst, false, name, NULL, NULL))
         return;
   }
failure:
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static int menu_http_entry_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   struct menu_row *page = menu_http_directory_page();
   char url[PATH_MAX_LENGTH];
   if (!page || net_http_url_join(url, sizeof(url), page->path, label) < 0)
      return -1;
   if (menu_http_download_page(page) && type != FILE_TYPE_DIRECTORY)
   {
      menu_http_save_content(url, label, idx, false);
      return 0;
   }
   if (type == FILE_TYPE_MOVIE && menu_driver_media_can_open(path))
   {
      return menu_http_movie_open(url, path, idx, MENU_HTTP_MEDIA_DIRECTORY);
   }
   if (type == FILE_TYPE_DIRECTORY || type == FILE_TYPE_IMAGEVIEWER)
      menu_request_content_url(url, false, idx);
   else
   {
      enum rarch_core_type core = retroarch_builtin_core_type(path);
      if (core == CORE_TYPE_PLAIN)
      {
         menu_http_save_content(url, label, idx, true);
         return 0;
      }
      return menu_load_content_path(url, core);
   }
   return 0;
}

static bool menu_download_folder(const char *dir)
{
   return path_is_directory(dir)
      && generic_action_ok_displaylist_push(dir, NULL, NULL, FILE_TYPE_HTTP_DIRECTORY_PAGE,
            menu_driver_state.selection_ptr, 0, ACTION_OK_DL_BROWSE_URL_START) == 0;
}

static void menu_downloader_source(const char *source, size_t row)
{
   char path[PATH_MAX_LENGTH];
#ifdef VFS_HAVE_MTP
   if (vfs_mtp_shell_path(path, sizeof(path), source))
      menu_download_folder(path);
   else
#endif
   if (menu_content_url(source, strlen(source)))
      menu_request_content_url(source, false, row);
   else if (string_starts_with_case_insensitive(source, "file://"))
   {
      if (menu_file_uri_path(path, source))
         menu_download_folder(path);
   }
   else
      menu_download_folder(source);
}

static void menu_download_copy_step(retro_task_t *task)
{
   struct retro_vfs_copy_handle *copy = (struct retro_vfs_copy_handle*)task->state;
   int64_t done = 0, total = 0;
   int status = RETRO_VFS_COPY_FAILED;
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      status = filestream_copy_step(copy, 256 * 1024, &done, &total);
   if (status == RETRO_VFS_COPY_RUNNING)
   {
      if (total > 0)
         task_set_progress(task, (int8_t)(100.0 * done / total));
      return;
   }
   if (filestream_copy_close(copy) != 0 || status != RETRO_VFS_COPY_DONE)
      task_set_error(task, strdup(msg_hash_to_str(MSG_TILES_TRANSFER_FAILED)));
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static int menu_download_local_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   const char *dir = config_get_ptr()->paths.directory_core_assets;
   const char *msg = msg_hash_to_str(MSG_TILES_TRANSFER_FAILED);
   char dst[PATH_MAX_LENGTH];
   if (type == FILE_TYPE_DIRECTORY)
      return menu_download_folder(label) ? 0 : -1;
   if (*dir && strlen(dir) + strlen(path) + 2 <= sizeof(dst)
         && (path_is_directory(dir) || path_mkdir(dir)))
   {
      int there;
      fill_pathname_join(dst, dir, path, sizeof(dst));
      if ((there = path_presence(dst)) > 0)
         msg = msg_hash_to_str(MSG_TILES_FILE_EXISTS);
      else if (!there)
      {
         struct retro_vfs_copy_handle *copy = filestream_copy_begin(label, dst, 0);
         if (copy)
         {
            retro_task_t *task = task_init();
            if (task)
            {
               task->state = copy;
               task->handler = menu_download_copy_step;
               task->title = strdup(path);
               task_queue_push(task);
               return 0;
            }
            filestream_copy_close(copy);
         }
      }
   }
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   return 0;
}

static unsigned menu_download_local_rows(menu_rows_t *list, const char *dir)
{
   unsigned count = 0;
   size_t i;
   struct menu_dirwalk_names files = {0};
   if (!list || !menu_dirwalk_read_names(dir,
            config_get_ptr()->bools.show_hidden_files, false, &list->strings, &files))
      return 0;
   for (i = 0; i < files.size; i++)
   {
      menu_file_list_cbs_t *cbs;
      char *file = menu_dirwalk_full_path(&files.rows[i]);
      char *name = (char*)path_basename(file);
      unsigned type = files.rows[i].type == RARCH_DIRECTORY
            ? FILE_TYPE_DIRECTORY : FILE_TYPE_PLAIN;
      /* The label and its displayed basename share the menu's storage. */
      if (!(*name
               ? menu_entries_append_owned(list, name, file, MSG_UNKNOWN, type, 0, 0, NULL)
               : menu_entries_append(list, "", file, MSG_UNKNOWN, type, 0, 0, NULL)))
         break;
      cbs = (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata;
      cbs->action_ok = menu_download_local_open;
      cbs->action_ok_full_path = true;
      count++;
   }
   free(files.rows);
   return count;
}

unsigned menu_http_directory_rows(menu_rows_t *list)
{
   struct menu_row *page = menu_browser_directory_page();
   menu_file_list_cbs_t *cbs = page ? (menu_file_list_cbs_t*)page->actiondata : NULL;
   struct menu_http_directory *index = cbs ? (struct menu_http_directory*)cbs->data.search : NULL;
   const char *p;
   unsigned count = 0;
   if (page && !menu_content_url(page->path, strlen(page->path)))
      return menu_download_local_rows(list, page->path);
   p = index ? index->html : NULL;
   while (p && (p = compat_strcasestr(p, "<a href=")) != NULL)
   {
      char href[PATH_MAX_LENGTH], name[PATH_MAX_LENGTH];
      const char *end, *slash;
      size_t len;
      unsigned type;
      char quote = p[8];
      p += 8;
      if (quote != '"' && quote != '\'')
         continue;
      end = strchr(++p, quote);
      if (!end)
         break;
      len = end - p;
      if (!len || len >= sizeof(href))
      {
         p = end + 1;
         continue;
      }
      memcpy(href, p, len);
      href[len] = 0;
      p = end + 1;
      /* Apache's sorting controls, parent link and page decorations
       * are not children. Back already returns to the previous page. */
      slash = strchr(href, '/');
      if (href[0] == '/' || strpbrk(href, "?#:\\") || (slash && slash != href + len - 1)
            || string_is_equal(href, "../") || string_is_equal(href, "./"))
         continue;
      type = slash ? FILE_TYPE_DIRECTORY : FILE_TYPE_PLAIN;
      if (!slash)
      {
         switch (path_is_media_type(href))
         {
            case RARCH_CONTENT_MOVIE: type = FILE_TYPE_MOVIE; break;
            case RARCH_CONTENT_MUSIC: type = FILE_TYPE_MUSIC; break;
            case RARCH_CONTENT_IMAGE: type = FILE_TYPE_IMAGEVIEWER; break;
            default: break;
         }
      }
      if (net_http_urldecode(name, sizeof(name), href) <= 0)
         continue;
      if (type == FILE_TYPE_PLAIN && image_type_is_movie(image_texture_get_type(name)))
         type = FILE_TYPE_MOVIE;
      if (!menu_entries_append(list, name, href, MSG_UNKNOWN, type, 0, 0, NULL))
         break;
      cbs = (menu_file_list_cbs_t*)list->list[list->size - 1].actiondata;
      cbs->action_ok = menu_http_entry_open;
      cbs->action_ok_full_path = true;
      count++;
   }
   return count;
}

static bool menu_open_http_directory(const char *url, const char *data, size_t len, bool download)
{
   struct menu_http_directory *index;
   struct menu_row *page;
   char base[PATH_MAX_LENGTH];
   size_t n = strcspn(url, "?#");
   if (len > 8 * 1024 * 1024 || n + 2 > sizeof(base) || !n
         || memchr(data, 0, len))
      return false;
   index = (struct menu_http_directory*)calloc(1, sizeof(*index) + len);
   if (!index)
      return false;
   index->download = download;
   memcpy(index->html, data, len);
   if (!compat_strcasestr(index->html, "<title>Index of ")
         && !compat_strcasestr(index->html, "<h1>Index of "))
      goto failure;
   memcpy(base, url, n);
   if (base[n-1] != '/')
      base[n++] = '/';
   base[n] = 0;
   if (generic_action_ok_displaylist_push(base, NULL, NULL, FILE_TYPE_HTTP_DIRECTORY_PAGE,
            menu_driver_state.selection_ptr, 0, ACTION_OK_DL_BROWSE_URL_START) != 0
         || !(page = menu_http_directory_page()))
      goto failure;
   ((menu_file_list_cbs_t*)page->actiondata)->data.search = &index->search;
   return true;
failure:
   free(index);
   return false;
}

static void menu_url_result(retro_task_t *task, void *task_data,
      void *userdata, const char *error)
{
   bool download = false;
   struct menu_state *menu = &menu_driver_state;
   http_transfer_data_t *response = (http_transfer_data_t*)task_data;
   struct texture_image image = {0};
   image_texture_request_t request = {0};
   if (menu_content_download != task)
      return;
   menu_content_download = NULL;
   if (!(menu->flags & MENU_ST_FLAG_ALIVE) || menu_input_dialog_get_display_kb())
      return;
   if (menu_content_download_viewer)
   {
      if (!menu_paste_viewer_active())
         return;
   }
   else
   {
      menu_rows_t *list = menu->entries.list ? MENU_LIST_GET_SELECTION(menu->entries.list, 0) : NULL;
      menu_file_list_cbs_t *cbs = list && menu_content_download_row < list->size
         ? (menu_file_list_cbs_t*)list->list[menu_content_download_row].actiondata : NULL;
      if (!cbs || menu_paste_viewer_active())
         return;
      if (cbs->action_ok == menu_http_entry_open)
      {
         struct menu_row *page = menu_http_directory_page();
         char expected[PATH_MAX_LENGTH];
         download = menu_http_download_page(page);
         if (!page || net_http_url_join(expected, sizeof(expected), page->path,
                  list->list[menu_content_download_row].label) < 0
               || !string_is_equal(expected, (const char*)userdata))
            return;
      }
      else if (cbs->enum_idx == MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)
         download = true;
      else if (cbs->enum_idx != MENU_ENUM_LABEL_LOAD_CONTENT_LIST)
         return;
   }
   if (error || !response || response->status < 200 || response->status >= 300)
   {
      char status[96];
      const char *msg = error ? error : msg_hash_to_str(MSG_DOWNLOAD_FAILED);
      if (response && response->status >= 300)
      {
         snprintf(status, sizeof(status), "%s (HTTP %d)",
               msg_hash_to_str(MSG_DOWNLOAD_FAILED), response->status);
         msg = status;
      }
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return;
   }
   if (response->data)
   {
      enum image_type_enum type = menu_drop_image_type(response->data, response->len);
      if (type == IMAGE_TYPE_NONE && !menu_content_download_viewer
            && menu_open_http_directory((const char*)userdata, response->data, response->len, download))
         return;
      if (!download && type != IMAGE_TYPE_NONE)
         image_texture_load_buffer_request(&image, type, response->data,
               response->len, &request, NULL, NULL);
   }
   menu_open_image_texture(menu, &image);
   image_texture_free(&image);
}

static void menu_content_url_loaded(retro_task_t *task, void *data, void *userdata,
      const char *error)
{
   menu_url_result(task, data, userdata, error);
   free(userdata);
}

static void menu_request_content_url(const char *url, bool viewer, size_t row)
{
   char name[PATH_MAX_LENGTH];
   size_t n = strcspn(url, "?#");
   char *copy;
   retro_task_t *task;
   if (n < sizeof(name) && (viewer
         || !menu_content_target(row, MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)))
   {
      memcpy(name, url, n);
      name[n] = 0;
      if ((viewer ? menu_media_music_supported(path_basename(name))
                  : image_type_is_movie(image_texture_get_type(name)))
            && menu_driver_media_can_open(path_basename(name)))
      {
         if (menu_http_movie_open(url, path_basename(name), row,
                  viewer ? MENU_HTTP_MEDIA_VIEWER : MENU_HTTP_MEDIA_LOAD_CONTENT) < 0)
         {
            const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
            runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         }
         return;
      }
   }
   copy = strdup(url);
   task = copy ? (retro_task_t*)task_push_http_transfer(url, true, NULL,
         menu_content_url_loaded, copy) : NULL;
   if (task)
   {
      menu_content_download = task;
      menu_content_download_viewer = viewer;
      menu_content_download_row = row;
   }
   else
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
      free(copy);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
}
#endif

#ifdef HAVE_IMAGEVIEWER
static void menu_open_dropped_image(struct menu_state *menu, const struct menu_file_drop *drop)
{
   struct texture_image image = {0};
   const char *src = drop->data;

#ifdef HAVE_NETWORKING
   if (drop->url)
   {
      menu_request_content_url(src, true, 0);
      return;
   }
#endif
   if (drop->image_size)
   {
      image_texture_request_t request = {0};
      enum image_type_enum type = menu_drop_image_type(src, drop->image_size);
      if (type != IMAGE_TYPE_NONE)
         image_texture_load_buffer_request(&image, type, src,
               drop->image_size, &request, NULL, NULL);
   }
   else
   {
      if (!menu_viewer_open_music(src))
         menu_open_image_file(menu, src);
      return;
   }
   menu_open_image_texture(menu, &image);
   image_texture_free(&image);
}
#endif

static void menu_dispatch_entry_drop(struct menu_state *menu, const struct menu_file_drop *drop)
{
   const char *first_path = drop->count ? drop->data : NULL;
   menu_rows_t *list;
   struct menu_drop_row row;
   if (!drop->image_size && !drop->url && drop->count == 1 &&
         menu_bookmark_pin(drop->data))
      return;
   if (drop->x < 0 || drop->y < 0 || !menu->driver_ctx || !menu->driver_ctx->environ_cb)
   {
#ifdef HAVE_NETWORKING
      if (!drop->image_size && drop->count == 1 && menu_content_target(
               menu->selection_ptr, MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS))
      {
         menu_downloader_source(drop->data, menu->selection_ptr);
         return;
      }
      if (drop->url)
      {
#ifdef HAVE_AUDIOMIXER
         if (menu_selected_mixer_slot() < AUDIO_MIXER_MAX_STREAMS)
            menu_entry_drop(menu->selection_ptr, first_path, drop->count);
         else
#endif
         if (menu_selected_load_content())
            menu_request_content_url(drop->data, false, menu_content_focus_index());
         return;
      }
#endif
      if (!drop->image_size)
         menu_entry_drop(menu_content_focus_index(), first_path, drop->count);
      return;
   }
   if (!menu->entries.list || menu_input_dialog_get_display_kb())
      return;
   list = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   row.x = drop->x;
   row.y = drop->y;
   for (row.index = 0; list && row.index < list->size; row.index++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[row.index].actiondata;
      if (!cbs || (!cbs->action_drop && !(drop->count == 1 && !drop->image_size
               && cbs->enum_idx == MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)))
         continue;
      row.node = list->list[row.index].userdata;
      if (menu->driver_ctx->environ_cb(MENU_ENVIRON_DROP_HIT_ENTRY, &row, menu->userdata) == 0)
      {
#ifdef HAVE_RPNG
         if (cbs->setting && cbs->setting->enum_idx == MENU_ENUM_LABEL_MENU_WALLPAPER)
         {
            const char *src = drop->data;
#ifdef HAVE_NETWORKING
            menu_wallpaper_download = NULL;
#endif
            if (drop->count != 1 || !(drop->image_size
                     ? menu_wallpaper_bytes(src, drop->image_size)
                     : menu_wallpaper_source(cbs->setting, src)))
               menu_wallpaper_failed();
            return;
         }
#endif
#ifdef HAVE_NETWORKING
         if (cbs->enum_idx == MENU_ENUM_LABEL_DOWNLOAD_CORE_CONTENT_DIRS)
         {
            menu_downloader_source(drop->data, row.index);
            return;
         }
         if (drop->url)
         {
#ifdef HAVE_AUDIOMIXER
            if (list->list[row.index].type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN
                  < AUDIO_MIXER_MAX_STREAMS)
               menu_entry_drop(row.index, first_path, drop->count);
            else
#endif
            if (cbs->enum_idx == MENU_ENUM_LABEL_LOAD_CONTENT_LIST)
               menu_request_content_url(drop->data, false, row.index);
            return;
         }
#endif
         if (!drop->image_size)
            menu_entry_drop(row.index, first_path, drop->count);
#ifdef HAVE_IMAGEVIEWER
         else if (cbs->enum_idx == MENU_ENUM_LABEL_LOAD_CONTENT_LIST)
            menu_open_dropped_image(menu, drop);
#endif
         return;
      }
   }
}

#if defined(HAVE_RQR) && defined(RETRO_ATOMIC_HAS_PTR)
static void menu_qr_drop(const struct menu_file_drop *drop)
{
   struct texture_image image = {0};
#ifdef ANDROID
   if (drop->consume_qr)
   {
      drop->consume_qr(drop);
      return;
   }
#endif
   if (drop->text)
   {
      menu_qr_text(drop->data, strlen(drop->data));
      return;
   }
   if (drop->image_size)
   {
      enum image_type_enum type;
#ifdef MENU_QR_PACKED_PNG
      if (menu_qr_try_png_drop(drop->data, drop->image_size))
         return;
#endif
      type = menu_drop_image_type(drop->data, drop->image_size);
      if (type != IMAGE_TYPE_NONE)
         image_texture_load_buffer_request(&image, type, drop->data,
               drop->image_size, NULL, NULL, NULL);
   }
   else if (!drop->url && drop->count == 1)
      image_texture_load(&image, drop->data);
   menu_qr_image(image.pixels, image.width, image.height);
   image_texture_free(&image);
}
#endif

/* A manual bind names a physical button. Find its position in the
 * connected controller's profile, independently of core remaps. */
static unsigned menu_button_position(unsigned pad, unsigned id,
      const struct retro_keybind *bind, unsigned limit)
{
   unsigned j;
   if (bind->joykey == NO_BTN && bind->joyaxis == AXIS_NONE)
      return id;
   for (j = 0; j < limit; j++)
   {
      const struct retro_keybind *profile = input_autoconf_bind(pad, j);
      if (bind->joykey != NO_BTN ? bind->joykey == profile->joykey
            : bind->joyaxis == profile->joyaxis)
         return j;
   }
   return limit;
}

#ifdef HAVE_REMOTE_RETROPAD
/* Input reports logical RetroPad bits. The picture labels physical keys. */
static void menu_pad_mapping(unsigned port, unsigned pad, unsigned target)
{
   unsigned id;
   uint16_t pressed = 0;
   uint16_t used = 0;
   for (id = 0; id < RARCH_FIRST_CUSTOM_BIND; id++)
   {
      const struct retro_keybind *bind = input_config_bind(port, id);
      const struct retro_keybind *profile = input_autoconf_bind(pad, id);
      unsigned pos = menu_button_position(pad, id, bind, RARCH_FIRST_CUSTOM_BIND);
      if (pos >= RARCH_FIRST_CUSTOM_BIND)
         continue;
      if (profile->joykey != NO_BTN || profile->joyaxis != AXIS_NONE
            || bind->joykey != NO_BTN || bind->joyaxis != AXIS_NONE)
         used |= 1u << pos;
      if (pad_preview.buttons & (1u << id))
         pressed |= 1u << pos;
      if (target == id)
         pad_preview.focus = 1u << pos;
   }
   pad_preview.buttons = pressed;
   pad_preview.dim = (uint16_t)~used;
   if (target >= RARCH_FIRST_CUSTOM_BIND && target < RARCH_ANALOG_BIND_LIST_END)
   {
      const struct retro_keybind *bind = input_config_bind(port, target);
      unsigned pos = menu_button_position(pad, target, bind, RARCH_ANALOG_BIND_LIST_END);
      if (pos < RARCH_FIRST_CUSTOM_BIND)
         pad_preview.focus = 1u << pos;
      else if (pos < RARCH_ANALOG_BIND_LIST_END)
         pad_preview.direction = pos - RARCH_FIRST_CUSTOM_BIND + 1;
   }
}

/* Read the capture timers after input polling. No independent animation
 * timer, and no parsing of the localized fallback message. */
static void menu_pad_capture(settings_t *settings, struct menu_bind_state *binds)
{
   unsigned id = binds->out_id;
   unsigned user = binds->out_user;
   bool holding = pad_preview.hold[0] != '\0';
   float duration = (holding ? settings->uints.input_bind_hold
         : settings->uints.input_bind_timeout) * 1000000.0f;
   float remaining = holding ? binds->timer_hold.timeout_us
         : binds->timer_timeout.timeout_us;
   float fraction = duration > 0 ? remaining / duration : 0;
   fraction = MAX(0.0f, MIN(1.0f, fraction));
   pad_preview.progress = holding ? 1.0f - fraction : fraction;
   pad_preview.prompt = msg_hash_to_str(holding ? MSG_INPUT_BIND_HOLD
         : input_driver_waiting_input_release() ? MSG_INPUT_BIND_RELEASE
         : MSG_INPUT_BIND_PRESS);
   pad_preview.target = input_config_bind_map_get_desc(id);
   pad_preview.step[0] = '\0';
   if (binds->order || binds->begin != binds->last)
      snprintf(pad_preview.step, sizeof(pad_preview.step), "%u / %u",
            (unsigned)binds->order + 1, (unsigned)ARRAY_SIZE(input_config_bind_order));
   input_config_get_bind_string(settings, pad_preview.assignment,
         input_config_bind(user, id), input_config_get_bind_auto(user, id),
         input_config_bind_names(user, id), input_autoconf_bind_names(user, id),
         true, sizeof(pad_preview.assignment));
}

static void menu_pad_update(menu_list_t *menu_list, settings_t *settings)
{
   menu_rows_t *rows = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
   const menu_file_list_cbs_t *first = rows && rows->size
         ? (const menu_file_list_cbs_t*)rows->list[0].actiondata : NULL;
   size_t selection = menu_state_get_ptr()->selection_ptr;
   const menu_file_list_cbs_t *selected = rows && selection < rows->size
         ? (const menu_file_list_cbs_t*)rows->list[selection].actiondata : NULL;
   bool had_column = pad_preview.column;
   bool mapping = first && first->enum_idx == MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS
         && rows->list[0].entry_idx && rows->list[0].entry_idx <= MAX_USERS;
   unsigned port = 0;
   pad_preview.focus = pad_preview.dim = pad_preview.direction = 0;
   pad_preview.accent = 0xffffb443u;
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_IS_BINDING))
      pad_preview.bind_phase = 0;
   pad_preview.visible = (first && first->enum_idx == MSG_REMOTE_PAD_TEST)
         || (selected && selected->enum_idx == MSG_REMOTE_PAD_TEST);
   pad_preview.column = false;
   /* Use the row ID so filtered lists retain the original port number. */
   if (selected && selected->enum_idx >= MENU_ENUM_LABEL_INPUT_USER_1_BINDS
         && selected->enum_idx <= MENU_ENUM_LABEL_INPUT_USER_16_BINDS)
   {
      unsigned slot;
      port = selected->enum_idx - MENU_ENUM_LABEL_INPUT_USER_1_BINDS;
      if (port < MAX_USERS && port < settings->uints.input_max_users)
      {
         slot = settings->uints.input_joypad_index[port];
         pad_preview.column = slot < MAX_INPUT_DEVICES
               && !string_is_empty(input_config_get_device_name(slot));
      }
      pad_preview.visible = pad_preview.column;
      pad_preview.testing = false;
   }
   else if (mapping)
   {
      unsigned slot;
      port = (unsigned)rows->list[0].entry_idx - 1;
      slot = settings->uints.input_joypad_index[port];
      pad_preview.column = !pad_preview.testing && slot < MAX_USERS
            && !string_is_empty(input_config_get_device_name(slot));
      pad_preview.visible = pad_preview.column || pad_preview.testing;
   }
   pad_preview.binding = pad_preview.binding && mapping && pad_preview.column;
   if (pad_preview.binding)
      menu_pad_capture(settings, &menu_state_get_ptr()->input_binds);
   if (!mapping || !pad_preview.column)
   {
      pad_preview.accepted_frames = 0;
      pad_preview.accepted = 0;
      pad_preview.accepted_direction = 0;
   }
   if (had_column != pad_preview.column)
      settings_redraw = true;
   if (pad_preview.visible)
   {
      unsigned pad = settings->uints.input_joypad_index[port];
      unsigned family = menu_button_pad_family(pad);
      bool ps = family == MENU_BUTTONS_PLAYSTATION;
      bool identify = ps || family == MENU_BUTTONS_NINTENDO;
      const char *name = identify ? input_config_get_device_name(pad) : NULL;
      const char *display = identify ? input_config_get_device_display_name(pad) : NULL;
      unsigned pid = identify ? input_config_get_device_pid(pad) : 0;
      pad_preview.family = family;
      pad_preview.switch2 = family == MENU_BUTTONS_NINTENDO &&
            (pid == 0x2069
             || (name && (compat_strcasestr(name, "Switch 2")
                      || compat_strcasestr(name, "Switch2")))
             || (display && (compat_strcasestr(display, "Switch 2")
                      || compat_strcasestr(display, "Switch2"))));
      pad_preview.dualsense = ps && (pid == 0x0ce6 || pid == 0x0df2
            || (name && (compat_strcasestr(name, "DualSense")
                     || compat_strcasestr(name, "PS5")))
            || (display && (compat_strcasestr(display, "DualSense")
                     || compat_strcasestr(display, "PS5"))));
      pad_preview.switch_buttons = family == MENU_BUTTONS_NINTENDO
            ? input_switch_preview(pad) : 0;
      pad_preview.buttons = input_pad_preview(port, pad_preview.axes,
            pad_preview.triggers, &pad_preview.ps_buttons);
      if (mapping && pad_preview.column)
      {
         struct menu_state *menu = menu_state_get_ptr();
         unsigned target = RARCH_BIND_LIST_END;
         if (menu->flags & MENU_ST_FLAG_IS_BINDING)
         {
            /* Ease between two amber shades once per 96 menu frames.
             * All renderers share the same phase, even on redraw. */
            float t = pad_preview.bind_phase / 48.0f;
            pad_preview.bind_phase = (pad_preview.bind_phase + 1) % 96;
            if (t > 1.0f)
               t = 2.0f - t;
            t = t * t * (3.0f - 2.0f * t);
            pad_preview.accent = 0xffffa12du
                  + ((unsigned)(48.0f * t + 0.5f) << 8)
                  + (unsigned)(54.0f * t + 0.5f);
            target = menu->input_binds.out_id;
         }
         else if (selected && selected->setting && selected->setting->type == ST_BIND)
            target = selected->setting->detail.bind_type - MENU_SETTINGS_BIND_BEGIN;
         menu_pad_mapping(port, pad, target);
      }
   }
   else
      pad_preview.testing = false;
   if (pad_preview.testing || pad_preview.sensors)
      menu_pad_sensors(settings->uints.input_joypad_index[port],
            settings->bools.input_sensors_enable);
}
#endif

bool menu_driver_iterate(
      struct menu_state *menu_st,
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      settings_t *settings,
      enum menu_action action,
      retro_time_t current_time)
{
#ifdef HAVE_AUDIOMIXER
   gfx_music_player_reap();
#endif
#ifdef HAVE_REMOTE_RETROPAD
   if (pad_preview.testing)
      action = MENU_ACTION_NOOP;
   input_remote_pad_find_poll(current_time, action == MENU_ACTION_NOOP);
#endif
#ifdef HAVE_RQR
   menu_qr_poll();
#endif
   menu_picker_drop_poll();
   menu_dirwalk_poll();
   menu_displaylist_filebrowser_poll();
   menu_displaylist_staged_poll();
   if (menu_st->frame_work)
      menu_driver_frame_work(menu_st, p_disp, settings, current_time);
#ifdef MENU_ASYNC_MOVIE
   if (menu_movie_current && action != MENU_ACTION_NOOP)
   {
      menu_movie_cancel();
      if (action == MENU_ACTION_CANCEL)
         action = MENU_ACTION_NOOP;
   }
   menu_movie_poll(false);
#endif
   action = menu_driver_media_launch(menu_st, action);
   if (action != MENU_ACTION_NOOP && menu_tiles_sort_action(action))
      action = MENU_ACTION_NOOP;

#ifdef RETRO_ATOMIC_HAS_PTR
   if (retro_atomic_load_relaxed_ptr(&menu_drop_pending))
   {
      struct menu_file_drop *drop = (struct menu_file_drop*)
            retro_atomic_exchange_ptr(&menu_drop_pending, NULL);
#ifdef HAVE_RQR
      if (drop && drop->qr)
      {
         if (menu_qr_active())
         {
            if (menu_qr_begin_drop())
               menu_qr_drop(drop);
            else if (retro_atomic_cas_ptr(&menu_drop_pending, NULL, drop))
               drop = NULL; /* Renderer busy. Retry unless superseded. */
         }
         menu_driver_drop_discard(drop);
         drop = NULL;
      }
#endif
      if (drop)
      {
#ifdef MENU_ASYNC_MOVIE
         menu_movie_cancel();
#endif
         if (drop->text)
         {
            if (retro_atomic_load_acquire_int(&menu_osk_open) && menu_input_dialog_get_display_kb()
                  && !input_osk_native_active() && menu_st->driver_ctx
                  && menu_st->driver_ctx->osk_pointer_over_textbox
                  && menu_st->driver_ctx->osk_pointer_over_textbox(menu_st->userdata,
                     drop->x, drop->y, video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)))
            {
               const char *text = drop->data;
               input_driver_keyboard_line_append(text, strlen(text));
               input_driver_set_keyboard_textbox_focus(true);
            }
         }
#if defined(HAVE_OVERLAY) && defined(HAVE_RPNG)
         else if (overlay_canvas.selection)
         {
            if (!overlay_canvas.renaming && !drop->url && menu_st->driver_ctx)
               overlay_canvas_drop(menu_st, drop);
         }
#endif
#ifdef HAVE_IMAGEVIEWER
         else if (!menu_input_dialog_get_display_kb() && menu_driver_fullscreen_viewer())
            menu_open_dropped_image(menu_st, drop);
#endif
         else if (drop->x < 0 || drop->y < 0 || !menu_st->driver_ctx
               || !menu_st->driver_ctx->environ_cb
               || menu_st->driver_ctx->environ_cb(drop->url
                     ? MENU_ENVIRON_DROP_COVER_URL : MENU_ENVIRON_DROP_THUMBNAIL,
                     drop, menu_st->userdata) != 0)
            menu_dispatch_entry_drop(menu_st, drop);
         menu_driver_drop_discard(drop);
      }
   }
#endif

   {
      bool result = menu_st->driver_data
         && generic_menu_iterate(menu_st, p_disp, p_anim, settings,
               menu_st->driver_data, menu_st->userdata, action,
               current_time) != -1;
#ifdef HAVE_REMOTE_RETROPAD
      menu_pad_update(menu_st->entries.list, settings);
#endif
      if (menu_media_launch_activate)
      {
         int token = menu_driver_media_startup_token();
         menu_media_launch_activate = false;
         if (token)
            retro_atomic_cas_int(&menu_media_startup, token, token | 1);
      }
      return result;
   }
}

bool menu_input_dialog_start_search(void)
{
   settings_t *settings                    = config_get_ptr();
#ifdef HAVE_ACCESSIBILITY
   bool accessibility_enable               = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
   access_state_t *access_st               = access_state_get_ptr();
#endif
   struct menu_state *menu_st              = &menu_driver_state;
   menu_handle_t         *menu             = menu_st->driver_data;

   if (!menu || settings->bools.menu_disable_search_button)
      return false;
   retro_atomic_store_release_int(&menu_osk_open, 1);

#ifdef HAVE_MIST
   steam_open_osk();
#endif
   menu_st->flags                         |= MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
   menu_st->input_dialog_kb_text_type      = MENU_INPUT_DIALOG_KB_TYPE_TEXT;

#ifdef HAVE_ACCESSIBILITY
   if (is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled))
         accessibility_speak_priority(
            accessibility_enable,
            accessibility_narrator_speech_speed,
            (char*)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH), 10);
#endif

   menu_st->input_dialog_keyboard_buffer   =
      input_driver_text_entry_open(menu,
            menu_input_search_cb,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH),
            INPUT_TEXT_TYPE_TEXT, NULL);


   return true;
}

/* The menu's text types are handed to the frontend as its own; they
 * have to stay in the same order. */
enum
{
   MENU_TEXT_TYPE_CHECK_TEXT      = MENU_INPUT_DIALOG_KB_TYPE_TEXT,
   MENU_TEXT_TYPE_CHECK_PASSWORD  = MENU_INPUT_DIALOG_KB_TYPE_PASSWORD,
   MENU_TEXT_TYPE_CHECK_NUMBER    = MENU_INPUT_DIALOG_KB_TYPE_NUMBER,
   INPUT_TEXT_TYPE_CHECK_TEXT     = INPUT_TEXT_TYPE_TEXT,
   INPUT_TEXT_TYPE_CHECK_PASSWORD = INPUT_TEXT_TYPE_PASSWORD,
   INPUT_TEXT_TYPE_CHECK_NUMBER   = INPUT_TEXT_TYPE_NUMBER
};
typedef char menu_text_type_matches_input[
      (   MENU_TEXT_TYPE_CHECK_TEXT     == INPUT_TEXT_TYPE_CHECK_TEXT
       && MENU_TEXT_TYPE_CHECK_PASSWORD == INPUT_TEXT_TYPE_CHECK_PASSWORD
       && MENU_TEXT_TYPE_CHECK_NUMBER   == INPUT_TEXT_TYPE_CHECK_NUMBER)
      ? 1 : -1];

bool menu_input_dialog_start(menu_input_ctx_line_t *line)
{
#ifdef HAVE_ACCESSIBILITY
   settings_t *settings             = config_get_ptr();
   bool accessibility_enable        = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
   access_state_t *access_st        = access_state_get_ptr();
#endif
   struct menu_state *menu_st       = &menu_driver_state;
   menu_handle_t         *menu      = menu_st->driver_data;
   if (!line || !menu)
      return false;

#ifdef HAVE_COCOATOUCH
   /* Prevent reopening keyboard if it's already active
    * This can happen when return key events trigger menu OK actions */
   if (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY)
      return false;
#endif
#ifdef ANDROID
   if (     config_get_ptr()->bools.input_android_system_keyboard
         && (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY))
      return false;
#endif

#ifdef HAVE_MIST
   steam_open_osk();
#endif
   retro_atomic_store_release_int(&menu_osk_open, 1);
   menu_st->flags |= MENU_ST_FLAG_INP_DLG_KB_DISPLAY;

   /* The label is kept by input_driver_text_entry_open() below. */
   if (line->label_setting)
      strlcpy(menu_st->input_dialog_kb_label_setting,
            line->label_setting,
            sizeof(menu_st->input_dialog_kb_label_setting));

   menu_st->input_dialog_kb_idx       = line->idx;
   menu_st->input_dialog_kb_text_type = line->text_type;


#ifdef HAVE_ACCESSIBILITY
   if (is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled))
      accessibility_speak_priority(
            accessibility_enable,
            accessibility_narrator_speech_speed,
            "Keyboard input:", 10);
#endif

   menu_st->input_dialog_keyboard_buffer =
      input_driver_text_entry_open(menu,
            line->cb,
            line->label,
            (enum input_text_type)line->text_type,
            line->dialog_type == MENU_INPUT_DIALOG_TYPE_EDIT
            ? line->initial_text : NULL);


   return true;
}

const char *menu_entries_selection_label(size_t i)
{
   struct menu_state *menu_st = &menu_driver_state;
   menu_rows_t *selection_buf = MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, 0);
   if (!selection_buf || i >= selection_buf->size)
      return NULL;
   return selection_buf->list[i].label;
}

int menu_savestate_row_slot(size_t i, int current_slot,
      bool *slot_dropdown)
{
   const char *label = menu_entries_selection_label(i);

   *slot_dropdown    = false;
   if (!label || !*label)
      return MENU_SAVESTATE_ROW_NONE;

   /* A dropdown lists Auto first, then slot 0 on */
   if (     string_to_unsigned(label) == MENU_ENUM_LABEL_STATE_SLOT
         || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR))
   {
      *slot_dropdown = true;
      return (int)i - 1;
   }

   if (     string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_LOAD_STATE_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_SAVE_STATE_STR))
      return current_slot;

   return MENU_SAVESTATE_ROW_NONE;
}

/* Set in every key menu_savestate_thumbnail_path_update() stores, so
 * a zeroed key never matches */
#define MENU_SAVESTATE_THUMBNAIL_KEY_VALID   0x80000000u
/* Set when the state folder's last walk saw no thumbnail for the
 * slot: part of the key, so the thumbnail turning up changes it */
#define MENU_SAVESTATE_THUMBNAIL_KEY_MISSING 0x40000000u

uint64_t menu_savestate_thumbnail_key(uint32_t name_hash, int state_slot)
{
   uint64_t next_key;
   bool present;

   /* Slots run from -1 (Auto): +1 keeps the low word positive */
   next_key = ((uint64_t)name_hash << 32)
            | MENU_SAVESTATE_THUMBNAIL_KEY_VALID
            | (uint32_t)(state_slot + 1);
   if (     runloop_state_slot_thumbnail_known(name_hash, state_slot, &present)
         && !present)
      next_key |= MENU_SAVESTATE_THUMBNAIL_KEY_MISSING;

   return next_key;
}

bool menu_savestate_thumbnail_path_update(char *s, size_t len,
      uint64_t *key, int state_slot, bool force)
{
   const char *name = runloop_state_get_ptr()->name.savestate;
   uint64_t next_key = menu_savestate_thumbnail_key(
         runloop_savestate_name_hash(name), state_slot);

   if (!force && *key == next_key)
      return false;

   *key = next_key;
   gfx_savestate_thumbnail_get_path(s, len, name, state_slot);
   return true;
}

bool menu_savestate_thumbnail_known_missing(uint64_t key)
{
   return (key & MENU_SAVESTATE_THUMBNAIL_KEY_MISSING) != 0;
}

size_t menu_update_fullscreen_thumbnail_label(
      char *s, size_t len,
      bool is_quick_menu, const char *title)
{
   struct menu_row_view selected_entry;
   struct menu_state *menu_st = &menu_driver_state;
   menu_rows_t *list = MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, 0);
   size_t i = menu_st->selection_ptr;
   const char *label = list && i < list->size && list->list[i].label
         ? list->list[i].label : "";
   char caption[MENU_LABEL_MAX_LENGTH];
   char fallback[NAME_MAX_LENGTH];
   const char *path = menu_entry_title(&selected_entry, i, list, caption, fallback);
   if (*selected_entry.rich_label)
      return strlcpy(s, path, len);
   /* > State slot label */
   else if (   is_quick_menu
            && (
               string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_LOAD_STATE_STR)
            || string_is_equal(label, MENU_ENUM_LABEL_SAVE_STATE_STR)
               )
           )
   {
      int slot    = config_get_ptr()->ints.state_slot;
      size_t _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STATE_SLOT),
            len);
      if (slot < 0)
         _len += strlcpy(s + _len, " Auto", len - _len);
      else
         _len += snprintf(s + _len, len - _len, " %d", slot);

      _len += runloop_state_slot_append_date(s + _len, len - _len,
            runloop_state_get_ptr()->name.savestate,
            slot, config_get_ptr());
      return _len;
   }
   else if (string_to_unsigned(label) == MENU_ENUM_LABEL_STATE_SLOT
         || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_RUN_STR))
   {
      size_t _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STATE_SLOT),
            len);
      _len += snprintf(s + _len, len - _len, " %s", path);
      /* Date appended already in 'setting_get_string_representation_state_slot()'
       * and DISPLAYLIST_STATE_SLOT_RUN respectively */
      return _len;
   }
   /* > Quick Menu playlist label */
   else if (is_quick_menu && title)
   {
      if (title && *title)
         return strlcpy(s, title, len);
   }
   else
   {
      if (*path)
         return strlcpy(s, path, len);
   }
   return 0;
}

bool menu_is_running_quick_menu(void)
{
   struct menu_state *menu_st = &menu_driver_state;
   const menu_rows_t *list = MENU_ENTRIES_GET_SELECTION_BUF_PTR_INTERNAL(menu_st, 0);
   const char *label = list && list->size ? list->list[0].label : NULL;
   const menu_rows_t *stack;

   if (!label)
      return false;
   if (string_is_equal(label, MENU_ENUM_LABEL_RESUME_CONTENT_STR)
         || string_is_equal(label, MENU_ENUM_LABEL_STATE_SLOT_STR))
      return true;

   /* Resume may be hidden or reordered. Only check the current page
    * here, since children have their own driver input and thumbnails. */
   stack = menu_st->entries.list && menu_st->entries.list->menu_stack
         ? MENU_LIST_GET(menu_st->entries.list, 0) : NULL;
   return stack && stack->size && menu_quick_root_label(
         stack->list[stack->size - 1].label, menu_st->driver_data);
}

#ifdef HAVE_RUNAHEAD
/**
 * menu_update_runahead_mode
 *
 * Updates the menu runahead mode to match current settings for runahead
 * and preemptive frames.
 */
void menu_update_runahead_mode(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();

   if (settings->bools.run_ahead_enabled)
   {
#if (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
      if (settings->bools.run_ahead_secondary_instance)
         menu_st->runahead_mode = MENU_RUNAHEAD_MODE_SECOND_INSTANCE;
      else
#endif
         menu_st->runahead_mode = MENU_RUNAHEAD_MODE_SINGLE_INSTANCE;
   }
   else if (settings->bools.preemptive_frames_enable)
      menu_st->runahead_mode = MENU_RUNAHEAD_MODE_PREEMPTIVE_FRAMES;
   else
      menu_st->runahead_mode = MENU_RUNAHEAD_MODE_OFF;
}
#endif

bool menu_playlist_write(playlist_t *playlist)
{
   playlist_write_file(playlist);
   if (playlist_is_saved(playlist))
      return true;
   runloop_msg_save_failed(playlist_get_conf_path(playlist));
   return false;
}

/* Common method for ignoring specifics while picking random playlist items. */
size_t menu_playlist_random_selection(size_t selection, bool is_explore_list)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t selection_start     = 0;
   size_t selection_total     = menu_st->entries.list ? MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size : 0;
   size_t new_selection       = selection;

   /* Skip header items (Search Name + Add Additional Filter + Save as View + Delete this View) */
   if (is_explore_list)
   {
      struct menu_row_view entry;
      MENU_ENTRY_INITIALIZE(entry);
      menu_entry_get(&entry, 0, 0, NULL, true);

      if (entry.type == MENU_SETTINGS_LAST + 1 || entry.type == FILE_TYPE_PLAIN)
         selection_start = 1;
      else if (entry.type == FILE_TYPE_RDB)
         selection_start = 2;
   }

   new_selection = random_range((unsigned)(selection_start), (unsigned)(selection_total - 1));

   while (new_selection == selection && selection_start != selection_total - 1)
      new_selection = random_range((unsigned)(selection_start), (unsigned)(selection_total - 1));

   return new_selection;
}

/* Picks a random playlist on the Playlists tab other than the one at
 * @selection, each with equal chance.  Returns @selection when there
 * is no other playlist to land on, so the caller can tell nothing
 * moved. */
size_t menu_playlists_tab_random_selection(size_t selection)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *selection_buf = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   size_t selection_total     = selection_buf ? selection_buf->size : 0;
   size_t candidates          = 0;
   size_t pick;
   size_t i;

   for (i = 0; i < selection_total; i++)
      if (     i != selection
            && selection_buf->list[i].type == FILE_TYPE_PLAYLIST_COLLECTION)
         candidates++;

   if (!candidates)
      return selection;

   pick = random_range(0, (unsigned)(candidates - 1));

   for (i = 0; i < selection_total; i++)
   {
      if (     i == selection
            || selection_buf->list[i].type != FILE_TYPE_PLAYLIST_COLLECTION)
         continue;
      if (!pick--)
         return i;
   }

   return selection;
}

/* Modal dialog handling */
/* Wrapped path lines precede the bracketed availability badge. */
const char *menu_dialog_firmware_path_line(const struct menu_state *menu_st,
      const char *line, unsigned *state)
{
   const char *path = line;
   if (menu_st->dialog_st.confirm_msg != MSG_CORE_FIRMWARE_MISSING || !line)
      return NULL;

   if (!*line)
   {
      *state = 0;
      return NULL;
   }

   if (*state == 0)
   {
      while (*path >= '0' && *path <= '9')
         path++;

      if (path != line && *path == '.' && (path[1] == ' ' || !path[1]))
      {
         path++;
         if (*path == ' ')
            path++;
         *state = 1;
         return *path ? path : NULL;
      }

      *state = 2;
   }
   else if (*state == 1)
   {
      if (*line != '[')
         return line;
      *state = 2;
   }

   return NULL;
}

unsigned menu_dialog_rule_line(const char *text, const char *wrapped,
      size_t wrapped_len, unsigned line_count)
{
   size_t i;
   size_t d;
   unsigned n  = 1;
   size_t _len = strcspn(text, "\n");
   if (!_len || text[_len] != '\n')
      return 0;
   d = word_wrap_offset(text, _len, wrapped, wrapped_len);
   /* The heading ends on the line after every line end before it */
   for (i = 0; i < d; i++)
      if (wrapped[i] == '\0' || wrapped[i] == '\n')
         n++;
   return (n <= line_count) ? n : 0;
}

/* A path's underline as last measured: the line it is under and the
 * font it was measured in, so the box's frames after the first draw it
 * without measuring again. Only the thread that draws the menu's frames
 * reads and writes these. */
#define MENU_PATH_UNDERLINES 4

typedef struct
{
   font_data_t *font;
   size_t len;
   float size;
   uint32_t font_generation;
   int x;     /* from the line's start */
   int width;
   char line[128];
} menu_path_underline_t;

static menu_path_underline_t menu_path_underlines[MENU_PATH_UNDERLINES];
static unsigned menu_path_underline_next;

void menu_dialog_draw_path_underline(const struct menu_state *menu_st,
      unsigned *state, const char *line, font_data_t *font,
      gfx_display_t *p_disp, void *userdata, unsigned video_dims,
      float x, float baseline, uint32_t color)
{
   unsigned i;
   float rgba[16];
   int width;
   size_t len;
   uint32_t gen;
   menu_path_underline_t *u = NULL;
   const char *path = menu_dialog_firmware_path_line(menu_st, line, state);

   if (!path)
      return;

   len = strlen(line);
   gen = font_driver_get_generation();
   for (i = 0; i < MENU_PATH_UNDERLINES; i++)
   {
      menu_path_underline_t *c = &menu_path_underlines[i];
      if (     c->font == font && c->font_generation == gen
            && c->size == font->size
            && c->len  == len  && !memcmp(c->line, line, len))
      {
         u = c;
         break;
      }
   }
   if (!u)
   {
      int at;
      if (     (width = font_driver_get_message_width(font, path,
                  strlen(path), 1.0f)) <= 0
            || (at = font_driver_get_message_width(font, line,
                  path - line, 1.0f)) < 0)
         return;
      if (len < sizeof(u->line))
      {
         u = &menu_path_underlines[menu_path_underline_next];
         menu_path_underline_next = (menu_path_underline_next + 1)
               % MENU_PATH_UNDERLINES;
         memcpy(u->line, line, len);
         u->font            = font;
         u->size            = font->size;
         u->font_generation = gen;
         u->len             = len;
         u->x               = at;
         u->width           = width;
      }
      x += at;
   }
   else
   {
      width = u->width;
      x    += u->x;
   }

   for (i = 0; i < 4; i++)
   {
      rgba[i * 4]     = FONT_COLOR_GET_RED(color)   / 255.0f;
      rgba[i * 4 + 1] = FONT_COLOR_GET_GREEN(color) / 255.0f;
      rgba[i * 4 + 2] = FONT_COLOR_GET_BLUE(color)  / 255.0f;
      rgba[i * 4 + 3] = FONT_COLOR_GET_ALPHA(color) / 255.0f;
   }

   gfx_display_draw_quad(p_disp, userdata, video_dims, x, baseline + 1,
         VIDEO_SCALE_PACK(width, 1), video_dims, rgba, NULL);
}

static void menu_dialog_confirm_reset(struct menu_state *menu_st)
{
   menu_st->dialog_st.confirm_text = NULL;
   menu_st->dialog_st.confirm_msg = MSG_UNKNOWN;
   menu_st->dialog_st.confirm_cmd = CMD_EVENT_NONE;

   menu_st->dialog_st.confirm_hover_ok     = false;
   menu_st->dialog_st.confirm_hover_back   = false;
   menu_st->dialog_st.button_count         = 0;
   menu_st->dialog_st.button_highlight     = -1;
   menu_st->dialog_st.button_hover         = -1;
   menu_st->dialog_st.heading              = false;

   BIT64_CLEAR(menu_st->driver_data->state, MENU_STATE_RENDER_MESSAGEBOX);
   menu_st->driver_data->menu_state_msg[0] = '\0';
   menu_st->driver_data->menu_state_text   = NULL;
}

void menu_dialog_confirm_set(struct menu_state *menu_st, unsigned msg, unsigned cmd)
{
   /* A Cancel/OK confirm takes over from named buttons; the warning
    * waits for it and comes back */
   menu_st->dialog_st.button_count     = 0;
   menu_st->dialog_st.button_highlight = (cmd == CMD_EVENT_DELETE_STATE) ? 0 : 1;
   menu_st->dialog_st.button_hover     = -1;
   menu_st->dialog_st.confirm_hover_ok     = false;
   menu_st->dialog_st.confirm_hover_back   = false;
   menu_st->dialog_st.confirm_text = NULL;
   menu_st->dialog_st.button_epoch++;
   menu_st->dialog_st.confirm_msg = msg;
   menu_st->dialog_st.confirm_cmd = cmd;
   menu_st->dialog_st.delete_state_path = NULL;
   menu_st->dialog_st.pending_cmd = CMD_EVENT_NONE;
   menu_st->dialog_st.heading     = (msg == MSG_CORE_FIRMWARE_MISSING);
}

void menu_dialog_confirm_clear(struct menu_state *menu_st)
{
   menu_st->dialog_st.pending_cmd = CMD_EVENT_NONE;
   menu_dialog_confirm_reset(menu_st);
}

void menu_dialog_confirm(struct menu_state *menu_st)
{
   if (menu_st->dialog_st.confirm_cmd == MENU_CONFIRM_PORT_RESET)
   {
      unsigned port = menu_st->dialog_st.reset_port;
      menu_dialog_confirm_reset(menu_st);
      menu_setting_reset_port(port);
      return;
   }
#ifdef HAVE_RQR
   if (menu_st->dialog_st.confirm_cmd == MENU_CONFIRM_QR_PROFILE)
   {
      menu_dialog_confirm_reset(menu_st);
      profile_qr_apply(menu_st);
      return;
   }
#endif
   menu_st->dialog_st.pending_cmd = menu_st->dialog_st.confirm_cmd;
   menu_dialog_confirm_reset(menu_st);
}

/* Recognize built-in face labels by address before parsing profile text. */
static const char menu_button_circle[]   = "Circle";
static const char menu_button_cross[]    = "Cross";
static const char menu_button_triangle[] = "Triangle";
static const char menu_button_square[]   = "Square";

const char *menu_button_default_label(unsigned pos, unsigned family)
{
   switch (pos)
   {
      case RETRO_DEVICE_ID_JOYPAD_A:
         return family == MENU_BUTTONS_PLAYSTATION ? menu_button_circle
              : family == MENU_BUTTONS_XBOX ? "B" : "A";
      case RETRO_DEVICE_ID_JOYPAD_B:
         return family == MENU_BUTTONS_PLAYSTATION ? menu_button_cross
              : family == MENU_BUTTONS_XBOX ? "A" : "B";
      case RETRO_DEVICE_ID_JOYPAD_X:
         return family == MENU_BUTTONS_PLAYSTATION ? menu_button_triangle
              : family == MENU_BUTTONS_XBOX ? "Y" : "X";
      case RETRO_DEVICE_ID_JOYPAD_Y:
         return family == MENU_BUTTONS_PLAYSTATION ? menu_button_square
              : family == MENU_BUTTONS_XBOX ? "X" : "Y";
      case RETRO_DEVICE_ID_JOYPAD_L:
         return family == MENU_BUTTONS_PLAYSTATION ? "L1"
              : family == MENU_BUTTONS_XBOX ? "LB" : "L";
      case RETRO_DEVICE_ID_JOYPAD_R:
         return family == MENU_BUTTONS_PLAYSTATION ? "R1"
              : family == MENU_BUTTONS_XBOX ? "RB" : "R";
      case RETRO_DEVICE_ID_JOYPAD_L2:
         return family == MENU_BUTTONS_XBOX ? "LT"
              : family == MENU_BUTTONS_NINTENDO ? "ZL" : "L2";
      case RETRO_DEVICE_ID_JOYPAD_R2:
         return family == MENU_BUTTONS_XBOX ? "RT"
              : family == MENU_BUTTONS_NINTENDO ? "ZR" : "R2";
      case RETRO_DEVICE_ID_JOYPAD_UP:
      case RETRO_DEVICE_ID_JOYPAD_DOWN:
      case RETRO_DEVICE_ID_JOYPAD_LEFT:
      case RETRO_DEVICE_ID_JOYPAD_RIGHT:
         return msg_hash_to_str((enum msg_hash_enums)(
               MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_UP
               + (pos - RETRO_DEVICE_ID_JOYPAD_UP)));
      case RETRO_DEVICE_ID_JOYPAD_L3: return "L3";
      case RETRO_DEVICE_ID_JOYPAD_R3: return "R3";
      case RETRO_DEVICE_ID_JOYPAD_START:
         return family == MENU_BUTTONS_XBOX ? "MENU"
              : family == MENU_BUTTONS_NINTENDO ? "+" : "START";
      case RETRO_DEVICE_ID_JOYPAD_SELECT:
         return family == MENU_BUTTONS_XBOX ? "VIEW"
              : family == MENU_BUTTONS_NINTENDO ? "-" : "SELECT";
      default: return NULL;
   }
}

static const char *menu_button_resolve(enum menu_action action,
      unsigned style, unsigned *icon, unsigned *position)
{
   struct menu_state *menu = menu_state_get_ptr();
   const settings_t *settings = config_get_ptr();
   unsigned id = menu_button_id(action, settings);
   unsigned pad = menu->legend_pad;
   unsigned family = style < MENU_BUTTONS_AUTO ? style : menu->legend_family;
   unsigned pos;
   const struct retro_keybind *bind;
   const char *label;

   if (position)
   {
      *position = RARCH_FIRST_CUSTOM_BIND;
      if (menu->legend_pointer)
      {
         /* Keep Ozone's icon-only arrows for touch paging. */
         if (!menu_button_touch_only(menu)
               || (id >= RETRO_DEVICE_ID_JOYPAD_UP && id <= RETRO_DEVICE_ID_JOYPAD_RIGHT))
            *position = id;
         return NULL;
      }
   }
   if (icon)
      *icon = RARCH_FIRST_CUSTOM_BIND;
   if (id >= RARCH_FIRST_CUSTOM_BIND)
      return NULL;
   if (menu_button_uses_keyboard(menu))
   {
      if (settings->bools.menu_unified_controls)
      {
         /* Keep only a descriptor index. An edit or port change
          * invalidates the hit as soon as the bound key differs. */
         static uint8_t last[RARCH_FIRST_CUSTOM_BIND];
         unsigned key = RETRO_KEYBIND_KEY(input_config_bind(menu->legend_port, id));
         unsigned k = last[id];
         if (!key)
            return NULL;
         if (key_descriptors[k].key == key)
            return key_descriptors[k].desc;
         for (k = 0; k < RARCH_MAX_KEYS; k++)
            if (key_descriptors[k].key == key)
            {
               last[id] = (uint8_t)k;
               return key_descriptors[k].desc;
            }
         return NULL;
      }
      switch (action)
      {
         case MENU_ACTION_UP:     return "Up";
         case MENU_ACTION_DOWN:   return "Down";
         case MENU_ACTION_LEFT:   return "Left";
         case MENU_ACTION_RIGHT:  return "Right";
         case MENU_ACTION_OK:     return "Enter";
         case MENU_ACTION_CANCEL: return "Bksp";
         case MENU_ACTION_SEARCH: return "/";
         case MENU_ACTION_SCAN:   return "Del";
         case MENU_ACTION_INFO:   return "RShift";
         case MENU_ACTION_START:  return "Space";
         case MENU_ACTION_SCROLL_UP: return "PgUp";
         case MENU_ACTION_SCROLL_DOWN: return "PgDn";
         default:                 return NULL;
      }
   }

   bind = input_config_bind(menu->legend_port, id);
   pos = menu_button_position(pad, id, bind, RARCH_FIRST_CUSTOM_BIND);
   if (pos >= RARCH_FIRST_CUSTOM_BIND)
   {
      /* The HID driver's extra buttons, including rear paddles, can
       * occupy the upper half of its 32-bit button mask. */
      static const char numbers[][4] = {
         "#0", "#1", "#2", "#3", "#4", "#5", "#6", "#7",
         "#8", "#9", "#10", "#11", "#12", "#13", "#14", "#15",
         "#16", "#17", "#18", "#19", "#20", "#21", "#22", "#23",
         "#24", "#25", "#26", "#27", "#28", "#29", "#30", "#31"
      };
      const struct input_bind_label *names;
      unsigned key = bind->joykey;
      /* Resolve the primary hat even if a custom name takes precedence.
       * Other hats would need a number to identify them. */
      switch (key)
      {
         case HAT_UP_MASK:    pos = RETRO_DEVICE_ID_JOYPAD_UP; break;
         case HAT_DOWN_MASK:  pos = RETRO_DEVICE_ID_JOYPAD_DOWN; break;
         case HAT_LEFT_MASK:  pos = RETRO_DEVICE_ID_JOYPAD_LEFT; break;
         case HAT_RIGHT_MASK: pos = RETRO_DEVICE_ID_JOYPAD_RIGHT; break;
      }
      if (position)
         *position = pos;
      names = input_config_bind_names(menu->legend_port, id);
      label = key == NO_BTN ? names->joyaxis : names->joykey;
      if (!string_is_empty(label))
         return label;
      if ((label = input_autoconf_physical_label(pad, bind)))
         return label;
      if (pos < RARCH_FIRST_CUSTOM_BIND)
         return position ? NULL : menu_button_default_label(pos, family);
      return key < ARRAY_SIZE(numbers) ? numbers[key] : NULL;
   }
   if (position)
      *position = pos;
   if (style >= MENU_BUTTONS_AUTO)
   {
      const struct input_bind_label *names = input_autoconf_bind_names(pad, pos);
      bool axis = bind->joykey == NO_BTN && (bind->joyaxis != AXIS_NONE
            || input_autoconf_bind(pad, pos)->joykey == NO_BTN);
      const char *name = axis ? names->joyaxis : names->joykey;
      if (!string_is_empty(name))
      {
         if (icon)
         {
            label = menu_button_default_label(pos, family);
            if (label && string_is_equal_noncase(name, label))
               *icon = pos;
         }
         return name;
      }
   }
   /* A native D-pad icon already identifies the direction. Text-only
    * drivers still get the translated name. */
   if (position && pos >= RETRO_DEVICE_ID_JOYPAD_UP
         && pos <= RETRO_DEVICE_ID_JOYPAD_RIGHT)
      return NULL;
   if (icon)
      *icon = pos;
   return menu_button_default_label(pos, family);
}

bool menu_button_state_update(menu_button_state_t *state,
      const struct menu_state *menu, const settings_t *settings)
{
   bool keys = menu_button_uses_keyboard(menu);
   bool unified = keys && settings && settings->bools.menu_unified_controls;
   bool mapped = !keys || unified;
   bool swap = mapped && settings && settings->bools.input_menu_swap_ok_cancel_buttons;
   /* The device generation tells menu_button_update when to classify
    * the pad again. Only the resulting family and active binding rows
    * affect these legends. Fixed keyboard shortcuts use neither row. */
   unsigned port = mapped ? menu->legend_port : 0;
   unsigned pad = keys ? MAX_USERS : menu->legend_pad;
   unsigned family = keys ? MENU_BUTTONS_AUTO : menu->legend_family;
   unsigned edits = mapped ? input_config_bind_edits(port, pad) : 0;

   if (state->keys == keys && state->unified == unified
         && state->swap == swap && state->port == port
         && state->pad == pad && state->family == family && state->edits == edits)
      return false;
   state->keys    = keys;
   state->unified = unified;
   state->swap    = swap;
   state->port    = port;
   state->pad     = pad;
   state->family  = family;
   state->edits   = edits;
   return true;
}

const char *menu_button_label(enum menu_action action)
{
   if (menu_button_touch_only(menu_state_get_ptr()))
      return NULL;
   return menu_button_resolve(action, MENU_BUTTONS_AUTO, NULL, NULL);
}

const char *menu_button_style_label(enum menu_action action,
      unsigned style, unsigned *icon)
{
   return menu_button_resolve(action, style, icon, NULL);
}

/* Match the resolved name, including explicit autoconfig labels. */
enum menu_button_symbol menu_button_symbol_id(const char *label)
{
   if (string_is_empty(label))
      return MENU_SYMBOL_NONE;
   if (!label[1])
   {
      switch (label[0])
      {
         case 'A': case 'a': return MENU_SYMBOL_A;
         case 'B': case 'b': return MENU_SYMBOL_B;
         case 'X': case 'x': return MENU_SYMBOL_X;
         case 'Y': case 'y': return MENU_SYMBOL_Y;
         default: return MENU_SYMBOL_NONE;
      }
   }
   /* Reject unrelated profile labels before comparing the suffix. */
   switch (label[0])
   {
      case 'T': case 't':
         if (label == menu_button_triangle
               || string_is_equal_case_insensitive(label + 1, "riangle"))
            return MENU_SYMBOL_TRIANGLE;
         break;
      case 'S': case 's':
         if (label == menu_button_square
               || string_is_equal_case_insensitive(label + 1, "quare"))
            return MENU_SYMBOL_SQUARE;
         break;
      case 'C': case 'c':
      {
         int second;
         if (label == menu_button_circle)
            return MENU_SYMBOL_CIRCLE;
         if (label == menu_button_cross)
            return MENU_SYMBOL_CROSS;
         second = tolower((unsigned char)label[1]);
         if (second == 'r')
            return string_is_equal_case_insensitive(label + 2, "oss")
                  ? MENU_SYMBOL_CROSS : MENU_SYMBOL_NONE;
         if (second == 'i' && string_is_equal_case_insensitive(label + 2, "rcle"))
            return MENU_SYMBOL_CIRCLE;
         break;
      }
   }
   return MENU_SYMBOL_NONE;
}

/* Match both the menu shortcuts and unified keyboard binding names.
 * Keep this separate from pad labels (notably A, B, X and Y). */
enum menu_button_symbol menu_key_symbol_id(const char *label)
{
   if (string_is_empty(label))
      return MENU_SYMBOL_NONE;
   if (!label[1])
   {
      if (*label >= 'A' && *label <= 'Z')
         return (enum menu_button_symbol)(MENU_SYMBOL_KEY_A + (*label - 'A'));
      if (*label >= '0' && *label <= '9')
         return (enum menu_button_symbol)(MENU_SYMBOL_KEY_0 + (*label - '0'));
      return *label == '/' ? MENU_SYMBOL_KEY_SLASH : MENU_SYMBOL_NONE;
   }
   switch (*label)
   {
      case 'E':
         if (string_is_equal(label, "Enter"))
            return MENU_SYMBOL_KEY_ENTER;
         break;
      case 'R':
         if (string_is_equal(label, "Return"))
            return MENU_SYMBOL_KEY_ENTER;
         if (string_is_equal(label, "Right"))
            return MENU_SYMBOL_KEY_RIGHT;
         if (string_is_equal(label, "RShift"))
            return MENU_SYMBOL_KEY_RSHIFT;
         if (string_is_equal(label, "Right Shift"))
            return MENU_SYMBOL_KEY_RSHIFT;
         break;
      case 'B':
         if (string_is_equal(label, "Bksp"))
            return MENU_SYMBOL_KEY_BACKSPACE;
         if (string_is_equal(label, "Backspace"))
            return MENU_SYMBOL_KEY_BACKSPACE;
         break;
      case 'L':
         if (string_is_equal(label, "Left"))
            return MENU_SYMBOL_KEY_LEFT;
         break;
      case 'U':
         if (string_is_equal(label, "Up"))
            return MENU_SYMBOL_KEY_UP;
         break;
      case 'D':
         if (string_is_equal(label, "Down"))
            return MENU_SYMBOL_KEY_DOWN;
         if (string_is_equal(label, "Del"))
            return MENU_SYMBOL_KEY_DELETE;
         if (string_is_equal(label, "Delete"))
            return MENU_SYMBOL_KEY_DELETE;
         break;
      case 'S':
         if (string_is_equal(label, "Space"))
            return MENU_SYMBOL_KEY_SPACE;
         break;
      case 'P':
         if (string_is_equal(label, "PgUp"))
            return MENU_SYMBOL_KEY_PGUP;
         if (string_is_equal(label, "Page Up"))
            return MENU_SYMBOL_KEY_PGUP;
         if (string_is_equal(label, "PgDn"))
            return MENU_SYMBOL_KEY_PGDN;
         if (string_is_equal(label, "Page Down"))
            return MENU_SYMBOL_KEY_PGDN;
         break;
   }
   return MENU_SYMBOL_NONE;
}

/* Settings show the physical binding even when navigating with a pad. */
unsigned menu_bind_key_symbol(unsigned key)
{
   if (key >= RETROK_a && key <= RETROK_z)
      return MENU_SYMBOL_KEY_A + key - RETROK_a;
   if (key >= RETROK_0 && key <= RETROK_9)
      return MENU_SYMBOL_KEY_0 + key - RETROK_0;
   if (key >= RETROK_F1 && key <= RETROK_F15)
      return MENU_SYMBOL_KEY_F1 + key - RETROK_F1;
   if (key >= RETROK_KP0 && key <= RETROK_KP_EQUALS)
      return MENU_SYMBOL_KEY_KP0 + key - RETROK_KP0;
   if (key >= RETROK_BROWSER_BACK && key <= RETROK_LAUNCH_APP2)
      return MENU_SYMBOL_KEY_BROWSER_BACK + key - RETROK_BROWSER_BACK;
   switch (key)
   {
      case RETROK_ESCAPE:    return MENU_SYMBOL_KEY_ESC;
      case RETROK_TAB:       return MENU_SYMBOL_KEY_TAB;
      case RETROK_RETURN:    return MENU_SYMBOL_KEY_ENTER;
      case RETROK_BACKSPACE: return MENU_SYMBOL_KEY_BACKSPACE;
      case RETROK_SPACE:     return MENU_SYMBOL_KEY_SPACE;
      case RETROK_SLASH:     return MENU_SYMBOL_KEY_SLASH;
      case RETROK_DELETE:    return MENU_SYMBOL_KEY_DELETE;
      case RETROK_PAGEUP:    return MENU_SYMBOL_KEY_PGUP;
      case RETROK_PAGEDOWN:  return MENU_SYMBOL_KEY_PGDN;
      case RETROK_LEFT:      return MENU_SYMBOL_KEY_LEFT;
      case RETROK_RIGHT:     return MENU_SYMBOL_KEY_RIGHT;
      case RETROK_UP:        return MENU_SYMBOL_KEY_UP;
      case RETROK_DOWN:      return MENU_SYMBOL_KEY_DOWN;
      case RETROK_PLUS:          return MENU_SYMBOL_KEY_PLUS;
      case RETROK_MINUS:         return MENU_SYMBOL_KEY_MINUS;
      case RETROK_ASTERISK:      return MENU_SYMBOL_KEY_ASTERISK;
      case RETROK_EQUALS:        return MENU_SYMBOL_KEY_EQUALS;
      case RETROK_PERIOD:        return MENU_SYMBOL_KEY_PERIOD;
      case RETROK_COMMA:         return MENU_SYMBOL_KEY_COMMA;
      case RETROK_BACKQUOTE:     return MENU_SYMBOL_KEY_BACKQUOTE;
      case RETROK_BACKSLASH:     return MENU_SYMBOL_KEY_BACKSLASH;
      case RETROK_SEMICOLON:     return MENU_SYMBOL_KEY_SEMICOLON;
      case RETROK_COLON:         return MENU_SYMBOL_KEY_COLON;
      case RETROK_QUOTE:         return MENU_SYMBOL_KEY_QUOTE;
      case RETROK_QUOTEDBL:      return MENU_SYMBOL_KEY_QUOTEDBL;
      case RETROK_LEFTBRACKET:   return MENU_SYMBOL_KEY_LEFTBRACKET;
      case RETROK_RIGHTBRACKET:  return MENU_SYMBOL_KEY_RIGHTBRACKET;
      case RETROK_LEFTPAREN:     return MENU_SYMBOL_KEY_LEFTPAREN;
      case RETROK_RIGHTPAREN:    return MENU_SYMBOL_KEY_RIGHTPAREN;
      case RETROK_CARET:         return MENU_SYMBOL_KEY_CARET;
      case RETROK_UNDERSCORE:    return MENU_SYMBOL_KEY_UNDERSCORE;
      case RETROK_EXCLAIM:       return MENU_SYMBOL_KEY_EXCLAIM;
      case RETROK_HASH:          return MENU_SYMBOL_KEY_HASH;
      case RETROK_DOLLAR:        return MENU_SYMBOL_KEY_DOLLAR;
      case RETROK_AMPERSAND:     return MENU_SYMBOL_KEY_AMPERSAND;
      case RETROK_LESS:          return MENU_SYMBOL_KEY_LESS;
      case RETROK_GREATER:       return MENU_SYMBOL_KEY_GREATER;
      case RETROK_QUESTION:      return MENU_SYMBOL_KEY_QUESTION;
      case RETROK_AT:            return MENU_SYMBOL_KEY_AT;
      case RETROK_EURO:          return MENU_SYMBOL_KEY_EURO;
      case RETROK_CLEAR:         return MENU_SYMBOL_KEY_CLEAR;
      case RETROK_PAUSE:         return MENU_SYMBOL_KEY_PAUSE;
      case RETROK_INSERT:        return MENU_SYMBOL_KEY_INSERT;
      case RETROK_HOME:          return MENU_SYMBOL_KEY_HOME;
      case RETROK_END:           return MENU_SYMBOL_KEY_END;
      case RETROK_NUMLOCK:       return MENU_SYMBOL_KEY_NUMLOCK;
      case RETROK_CAPSLOCK:      return MENU_SYMBOL_KEY_CAPSLOCK;
      case RETROK_SCROLLOCK:     return MENU_SYMBOL_KEY_SCROLLOCK;
      case RETROK_RSHIFT:        return MENU_SYMBOL_KEY_RIGHT_SHIFT;
      case RETROK_LSHIFT:        return MENU_SYMBOL_KEY_LSHIFT;
      case RETROK_RCTRL:         return MENU_SYMBOL_KEY_RCTRL;
      case RETROK_LCTRL:         return MENU_SYMBOL_KEY_LCTRL;
      case RETROK_RALT:          return MENU_SYMBOL_KEY_RALT;
      case RETROK_LALT:          return MENU_SYMBOL_KEY_LALT;
      case RETROK_RMETA:         return MENU_SYMBOL_KEY_RMETA;
      case RETROK_LMETA:         return MENU_SYMBOL_KEY_LMETA;
      case RETROK_LSUPER:        return MENU_SYMBOL_KEY_LSUPER;
      case RETROK_RSUPER:        return MENU_SYMBOL_KEY_RSUPER;
      case RETROK_MODE:          return MENU_SYMBOL_KEY_MODE;
      case RETROK_COMPOSE:       return MENU_SYMBOL_KEY_COMPOSE;
      case RETROK_HELP:          return MENU_SYMBOL_KEY_HELP;
      case RETROK_PRINT:         return MENU_SYMBOL_KEY_PRINT;
      case RETROK_SYSREQ:        return MENU_SYMBOL_KEY_SYSREQ;
      case RETROK_BREAK:         return MENU_SYMBOL_KEY_BREAK;
      case RETROK_MENU:          return MENU_SYMBOL_KEY_MENU;
      case RETROK_POWER:         return MENU_SYMBOL_KEY_POWER;
      case RETROK_UNDO:          return MENU_SYMBOL_KEY_UNDO;
      case RETROK_OEM_102:       return MENU_SYMBOL_KEY_OEM_102;
      default:               return MENU_SYMBOL_NONE;
   }
}

static const char menu_bind_names[][6] = {
   "ESC", "TAB", "F1", "F2", "F3", "F4", "F5", "F6", "F7",
   "F8", "F9", "F10", "F11", "F12", "F13", "F14", "F15",
   "K0", "K1", "K2", "K3", "K4", "K5", "K6", "K7",
   "K8", "K9", "K.", "K/", "K*", "K-", "K+", "KRT",
   "K=", "CLR", "PAU", "INS", "HOME", "END", "NUM", "CAPS",
   "SCLK", "R^", "L^", "RCTRL", "LCTRL", "RALT", "LALT", "RMT",
   "LMT", "LSU", "RSU", "MODE", "CMP", "HELP", "PRT", "SYS",
   "BRK", "MENU", "PWR", "UNDO", "OEM", "BCK", "FWD", "REF",
   "BST", "SRC", "FAV", "WEB", "MUTE", "V-", "V+", "NEXT",
   "PREV", "STOP", "PLAY", "MAIL", "MED", "APP1", "APP2"
};

static unsigned menu_bind_char(char c)
{
   if (c == '^')
      return MENU_SYMBOL_KEY_SHIFT_ARROW;
   if (c >= 'A')
      return MENU_SYMBOL_KEY_A + c - 'A';
   if (c >= '0' && c <= '9')
      return MENU_SYMBOL_KEY_0 + c - '0';
   switch (c)
   {
      case '+': return MENU_SYMBOL_KEY_PLUS;
      case '-': return MENU_SYMBOL_KEY_MINUS;
      case '*': return MENU_SYMBOL_KEY_ASTERISK;
      case '/': return MENU_SYMBOL_KEY_DIVIDE;
      case '=': return MENU_SYMBOL_KEY_EQUALS;
      default:  return MENU_SYMBOL_KEY_PERIOD;
   }
}

/* Six-pixel masks for direct framebuffer drawing, in symbol order. */
const uint8_t *menu_button_pixels(enum menu_button_symbol id)
{
   static const uint8_t pixels[][6] = {
      { 0x1E, 0x21, 0x21, 0x21, 0x21, 0x1E },
      { 0x21, 0x12, 0x0C, 0x0C, 0x12, 0x21 },
      { 0x3F, 0x21, 0x21, 0x21, 0x21, 0x3F },
      { 0x0C, 0x0C, 0x12, 0x12, 0x21, 0x3F },
      { 0x0C, 0x12, 0x12, 0x1E, 0x12, 0x12 },
      { 0x1C, 0x12, 0x1C, 0x12, 0x12, 0x1C },
      { 0x21, 0x12, 0x0C, 0x0C, 0x12, 0x21 },
      { 0x21, 0x12, 0x0C, 0x0C, 0x0C, 0x0C },
      { 0x03, 0x06, 0x0C, 0x0C, 0x18, 0x30 },
      { 0x01, 0x09, 0x11, 0x3F, 0x10, 0x08 },
      { 0x0F, 0x11, 0x25, 0x25, 0x11, 0x0F },
      { 0x00, 0x08, 0x10, 0x3F, 0x10, 0x08 },
      { 0x00, 0x04, 0x02, 0x3F, 0x02, 0x04 },
      { 0x0C, 0x1E, 0x2D, 0x0C, 0x0C, 0x0C },
      { 0x0C, 0x0C, 0x0C, 0x2D, 0x1E, 0x0C },
      { 0x00, 0x00, 0x00, 0x21, 0x3F, 0x00 },
      { 0x3C, 0x22, 0x29, 0x29, 0x22, 0x3C },
      { 0x3F, 0x00, 0x0C, 0x1E, 0x2D, 0x0C },
      { 0x0C, 0x2D, 0x1E, 0x0C, 0x00, 0x3F },
      { 0x00, 0x08, 0x1C, 0x3E, 0x14, 0x17 },
      { 0x0C, 0x12, 0x12, 0x1E, 0x12, 0x12 },
      { 0x1C, 0x12, 0x1C, 0x12, 0x12, 0x1C },
      { 0x0E, 0x10, 0x10, 0x10, 0x10, 0x0E },
      { 0x1C, 0x12, 0x12, 0x12, 0x12, 0x1C },
      { 0x1E, 0x10, 0x1C, 0x10, 0x10, 0x1E },
      { 0x1E, 0x10, 0x1C, 0x10, 0x10, 0x10 },
      { 0x0E, 0x10, 0x10, 0x16, 0x12, 0x0E },
      { 0x12, 0x12, 0x1E, 0x12, 0x12, 0x12 },
      { 0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E },
      { 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C },
      { 0x12, 0x14, 0x18, 0x18, 0x14, 0x12 },
      { 0x10, 0x10, 0x10, 0x10, 0x10, 0x1E },
      { 0x21, 0x33, 0x2D, 0x21, 0x21, 0x21 },
      { 0x21, 0x31, 0x29, 0x25, 0x23, 0x21 },
      { 0x0C, 0x12, 0x12, 0x12, 0x12, 0x0C },
      { 0x1C, 0x12, 0x12, 0x1C, 0x10, 0x10 },
      { 0x0C, 0x12, 0x12, 0x12, 0x14, 0x0A },
      { 0x1C, 0x12, 0x12, 0x1C, 0x14, 0x12 },
      { 0x0E, 0x10, 0x0C, 0x02, 0x12, 0x0C },
      { 0x3F, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C },
      { 0x12, 0x12, 0x12, 0x12, 0x12, 0x0C },
      { 0x21, 0x21, 0x12, 0x12, 0x0C, 0x0C },
      { 0x21, 0x21, 0x21, 0x2D, 0x33, 0x21 },
      { 0x21, 0x12, 0x0C, 0x0C, 0x12, 0x21 },
      { 0x21, 0x12, 0x0C, 0x0C, 0x0C, 0x0C },
      { 0x1E, 0x02, 0x04, 0x08, 0x10, 0x1E },
      { 0x0C, 0x12, 0x16, 0x1A, 0x12, 0x0C },
      { 0x04, 0x1C, 0x04, 0x04, 0x04, 0x1E },
      { 0x1C, 0x02, 0x02, 0x0C, 0x10, 0x1E },
      { 0x1C, 0x02, 0x0C, 0x02, 0x02, 0x1C },
      { 0x04, 0x0C, 0x14, 0x24, 0x3F, 0x04 },
      { 0x1E, 0x10, 0x1C, 0x02, 0x02, 0x1C },
      { 0x0E, 0x10, 0x1C, 0x12, 0x12, 0x0C },
      { 0x1E, 0x02, 0x04, 0x04, 0x08, 0x08 },
      { 0x0C, 0x12, 0x0C, 0x12, 0x12, 0x0C },
      { 0x0C, 0x12, 0x12, 0x0E, 0x02, 0x0C },
      { 0x00, 0x0C, 0x3F, 0x0C, 0x0C, 0x00 },
      { 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00 },
      { 0x00, 0x21, 0x12, 0x0C, 0x12, 0x21 },
      { 0x03, 0x06, 0x0C, 0x0C, 0x18, 0x30 },
      { 0x00, 0x1E, 0x00, 0x1E, 0x00, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C },
      { 0x00, 0x00, 0x00, 0x0C, 0x0C, 0x08 },
      { 0x00, 0x11, 0x2A, 0x04, 0x00, 0x00 },
      { 0x30, 0x18, 0x0C, 0x0C, 0x06, 0x03 },
      { 0x00, 0x0C, 0x00, 0x0C, 0x0C, 0x08 },
      { 0x00, 0x0C, 0x00, 0x00, 0x0C, 0x00 },
      { 0x0C, 0x0C, 0x08, 0x00, 0x00, 0x00 },
      { 0x12, 0x12, 0x12, 0x00, 0x00, 0x00 },
      { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x0E },
      { 0x1C, 0x04, 0x04, 0x04, 0x04, 0x1C },
      { 0x04, 0x08, 0x10, 0x10, 0x08, 0x04 },
      { 0x08, 0x04, 0x02, 0x02, 0x04, 0x08 },
      { 0x0C, 0x12, 0x21, 0x00, 0x00, 0x00 },
      { 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F },
      { 0x0C, 0x0C, 0x0C, 0x0C, 0x00, 0x0C },
      { 0x12, 0x3F, 0x12, 0x12, 0x3F, 0x12 },
      { 0x0C, 0x1E, 0x18, 0x06, 0x1E, 0x0C },
      { 0x0C, 0x12, 0x18, 0x0D, 0x12, 0x2D },
      { 0x02, 0x08, 0x10, 0x10, 0x08, 0x02 },
      { 0x10, 0x04, 0x02, 0x02, 0x04, 0x10 },
      { 0x0C, 0x12, 0x02, 0x04, 0x00, 0x04 },
      { 0x1E, 0x21, 0x2D, 0x2F, 0x20, 0x1E },
      { 0x0E, 0x10, 0x3E, 0x10, 0x3E, 0x0E },
      { 0x0C, 0x1E, 0x3F, 0x12, 0x12, 0x1E }
   };
   return id > MENU_SYMBOL_NONE && id < MENU_SYMBOL_KEY_ESC ? pixels[id - 1] : NULL;
}

/* Mixed bindings leave two pixels between adjacent symbols. */
static unsigned menu_bind_width(unsigned id)
{
   if (id >= MENU_SYMBOL_AXIS_L_RIGHT)
      return id < MENU_SYMBOL_AXIS_L2 ? 17 : 10;
   if (id >= MENU_SYMBOL_MOUSE_1)
      return 12;
   if (id >= MENU_SYMBOL_KEY_ESC)
   {
      const char *name = menu_bind_names[id - MENU_SYMBOL_KEY_ESC];
      return name[4] ? 28 : name[3] ? 23 : name[2] ? 18 : 13;
   }
   return id ? 10 : 0;
}

unsigned menu_bind_key_width(unsigned binding)
{
   unsigned w = menu_bind_width(binding & 0xff);
   unsigned axis = binding >> 16;
   if (binding & 0xff00)
      w = w ? w + 14 : 12;
   if (axis)
      w += menu_bind_width(axis) + (w ? 2 : 0);
   return w;
}

/* Ten scanlines shared by both software menus and fixed blitters. */
static unsigned menu_bind_pixels(unsigned id, uint32_t rows[10])
{
   unsigned w = menu_bind_width(id);
   unsigned i;
   if (id == MENU_SYMBOL_INSTALLED)
   {
      static const uint16_t check[10] = {
         0x078, 0x186, 0x102, 0x205, 0x209, 0x251, 0x221, 0x102, 0x186, 0x078
      };
      for (i = 0; i < 10; i++)
         rows[i] = check[i];
   }
   else if (id == MENU_SYMBOL_AXIS_GENERIC)
   {
      static const uint16_t travel[10] = {
         0, 0, 0x084, 0x102, 0x3ff, 0x102, 0x084, 0, 0, 0
      };
      for (i = 0; i < 10; i++)
         rows[i] = travel[i];
   }
   else if (id >= MENU_SYMBOL_AXIS_L_RIGHT)
   {
      static const uint16_t stick[10] = {
         0x078, 0x186, 0x102, 0x201, 0x201, 0x201, 0x201, 0x102, 0x186, 0x078
      };
      static const uint16_t trigger[10] = {
         0x1fe, 0x201, 0x201, 0x201, 0x201, 0x201, 0x102, 0x102, 0x084, 0x078
      };
      static const uint8_t arrows[][6] = {
         { 0x08, 0x04, 0x02, 0x3f, 0x02, 0x04 },
         { 0x04, 0x08, 0x10, 0x3f, 0x10, 0x08 },
         { 0x0c, 0x0c, 0x0c, 0x2d, 0x1e, 0x0c },
         { 0x0c, 0x1e, 0x2d, 0x0c, 0x0c, 0x0c }
      };
      bool right = id >= MENU_SYMBOL_AXIS_R_RIGHT && id != MENU_SYMBOL_AXIS_L2;
      const uint8_t *letter = menu_button_pixels((enum menu_button_symbol)
            (MENU_SYMBOL_KEY_A + (right ? 'R' : 'L') - 'A'));
      const uint16_t *body = id >= MENU_SYMBOL_AXIS_L2 ? trigger : stick;
      for (i = 0; i < 10; i++)
      {
         unsigned row = body[i];
         if (i >= 2 && i < 8)
            row |= letter[i - 2] << 2;
         if (id < MENU_SYMBOL_AXIS_L2)
            row = (row << 7) | (i >= 2 && i < 8
                  ? arrows[(id - MENU_SYMBOL_AXIS_L_RIGHT) & 3][i - 2] : 0);
         rows[i] = row;
      }
   }
   else if (id >= MENU_SYMBOL_MOUSE_1)
   {
      static const uint8_t mouse[10] = {
         0x1c, 0x22, 0x49, 0x49, 0x49, 0x7f, 0x41, 0x41, 0x22, 0x1c
      };
      const uint8_t *digit = menu_button_pixels((enum menu_button_symbol)
            (MENU_SYMBOL_KEY_0 + 1 + id - MENU_SYMBOL_MOUSE_1));
      for (i = 0; i < 10; i++)
         rows[i] = (mouse[i] << 5) | (i >= 2 && i < 8 ? digit[i - 2] >> 1 : 0);
   }
   else if (id < MENU_SYMBOL_KEY_ESC)
   {
      const uint8_t *pixels = menu_button_pixels((enum menu_button_symbol)id);
      for (i = 0; i < 10; i++)
         rows[i] = menu_key_row(pixels, i);
   }
   else
   {
      /* Four columns per character keep adjacent letters and the
       * bottom rim separate at the software menus' native size. */
      static const uint8_t compact[][5] = {
         {  6,  9, 15,  9,  9 },
         { 14,  9, 14,  9, 14 },
         {  7,  8,  8,  8,  7 },
         { 14,  9,  9,  9, 14 },
         { 15,  8, 14,  8, 15 },
         { 15,  8, 14,  8,  8 },
         {  7,  8, 11,  9,  7 },
         {  9,  9, 15,  9,  9 },
         { 15,  6,  6,  6, 15 },
         {  1,  1,  1,  9,  6 },
         {  9, 10, 12, 10,  9 },
         {  8,  8,  8,  8, 15 },
         {  9, 15, 15,  9,  9 },
         {  9, 13, 11,  9,  9 },
         {  6,  9,  9,  9,  6 },
         { 14,  9, 14,  8,  8 },
         {  6,  9,  9,  7,  5 },
         { 14,  9, 14, 10,  9 },
         {  7,  8,  6,  1, 14 },
         { 15,  6,  6,  6,  6 },
         {  9,  9,  9,  9,  6 },
         {  9,  9,  9,  6,  6 },
         {  9,  9, 15, 15,  9 },
         {  9,  9,  6,  9,  9 },
         {  9,  9,  6,  6,  6 },
         { 15,  1,  2,  4, 15 },
         {  6,  9, 11, 13,  6 },
         {  2,  6,  2,  2,  7 },
         { 14,  1,  6,  8, 15 },
         { 14,  1,  6,  1, 14 },
         {  9,  9, 15,  1,  1 },
         { 15,  8, 14,  1, 14 },
         {  6,  8, 14,  9,  6 },
         { 15,  1,  2,  4,  4 },
         {  6,  9,  6,  9,  6 },
         {  6,  9,  7,  1,  6 },
         {  0,  2, 15,  2,  0 },
         {  0,  0, 15,  0,  0 },
         {  0,  9,  6,  9,  0 },
         {  1,  1,  2,  4,  8 },
         {  0, 15,  0, 15,  0 },
         {  0,  0,  0,  0,  6 },
         {  6, 15,  6,  6,  6 }
      };
      const char *name = menu_bind_names[id - MENU_SYMBOL_KEY_ESC];
      uint32_t full = (1u << w) - 1;
      rows[0] = rows[9] = (full >> 1) & ~1u;
      rows[8] = full;
      for (i = 1; i < 8; i++)
         rows[i] = (1u << (w - 1)) | 1;
      for (i = 0; name[i]; i++)
      {
         unsigned j;
         unsigned ch = name[i] == '^' ? ARRAY_SIZE(compact) - 1
               : menu_bind_char(name[i]) - MENU_SYMBOL_KEY_A;
         for (j = 0; j < 5; j++)
            rows[j + 2] |= (uint32_t)compact[ch][j] << (w - 6 - 5 * i);
      }
   }
   return w;
}

unsigned menu_bind_key_pixels(unsigned binding, uint64_t rows[10])
{
   unsigned id = binding & 0xff;
   unsigned mouse = (binding >> 8) & 0xff;
   unsigned axis = binding >> 16;
   uint32_t mask[10];
   unsigned i, w;
   if (!binding)
      return 0;
   w = menu_bind_pixels(id ? id : (mouse ? mouse : axis), mask);
   for (i = 0; i < 10; i++)
      rows[i] = mask[i];
   if (id && mouse)
   {
      menu_bind_pixels(mouse, mask);
      for (i = 0; i < 10; i++)
         rows[i] |= (uint64_t)mask[i] << (w + 2);
      w += 14;
   }
   if (axis && (id || mouse))
   {
      unsigned width = menu_bind_pixels(axis, mask);
      for (i = 0; i < 10; i++)
         rows[i] |= (uint64_t)mask[i] << (w + 2);
      w += width + 2;
   }
   return w;
}

/* Precomputed at 7.5 degree intervals to keep subpixel precision. */
static const float menu_button_ring[][8] = {
   { 50, 0, 43.47f, 0.43f, 50, 10, 44.78f, 10.34f },
   { 43.47f, 0.43f, 37.06f, 1.70f, 44.78f, 10.34f, 39.65f, 11.36f },
   { 37.06f, 1.70f, 30.87f, 3.81f, 39.65f, 11.36f, 34.69f, 13.04f },
   { 30.87f, 3.81f, 25, 6.70f, 34.69f, 13.04f, 30, 15.36f },
   { 25, 6.70f, 19.56f, 10.33f, 30, 15.36f, 25.65f, 18.27f },
   { 19.56f, 10.33f, 14.64f, 14.64f, 25.65f, 18.27f, 21.72f, 21.72f },
   { 14.64f, 14.64f, 10.33f, 19.56f, 21.72f, 21.72f, 18.27f, 25.65f },
   { 10.33f, 19.56f, 6.70f, 25.00f, 18.27f, 25.65f, 15.36f, 30.00f },
   { 6.70f, 25.00f, 3.81f, 30.87f, 15.36f, 30.00f, 13.04f, 34.69f },
   { 3.81f, 30.87f, 1.70f, 37.06f, 13.04f, 34.69f, 11.36f, 39.65f },
   { 1.70f, 37.06f, 0.43f, 43.47f, 11.36f, 39.65f, 10.34f, 44.78f },
   { 0.43f, 43.47f, 0, 50.00f, 10.34f, 44.78f, 10, 50.00f },
   { 0, 50.00f, 0.43f, 56.53f, 10, 50.00f, 10.34f, 55.22f },
   { 0.43f, 56.53f, 1.70f, 62.94f, 10.34f, 55.22f, 11.36f, 60.35f },
   { 1.70f, 62.94f, 3.81f, 69.13f, 11.36f, 60.35f, 13.04f, 65.31f },
   { 3.81f, 69.13f, 6.70f, 75.00f, 13.04f, 65.31f, 15.36f, 70.00f },
   { 6.70f, 75.00f, 10.33f, 80.44f, 15.36f, 70.00f, 18.27f, 74.35f },
   { 10.33f, 80.44f, 14.64f, 85.36f, 18.27f, 74.35f, 21.72f, 78.28f },
   { 14.64f, 85.36f, 19.56f, 89.67f, 21.72f, 78.28f, 25.65f, 81.73f },
   { 19.56f, 89.67f, 25, 93.30f, 25.65f, 81.73f, 30, 84.64f },
   { 25, 93.30f, 30.87f, 96.19f, 30, 84.64f, 34.69f, 86.96f },
   { 30.87f, 96.19f, 37.06f, 98.30f, 34.69f, 86.96f, 39.65f, 88.64f },
   { 37.06f, 98.30f, 43.47f, 99.57f, 39.65f, 88.64f, 44.78f, 89.66f },
   { 43.47f, 99.57f, 50.00f, 100, 44.78f, 89.66f, 50.00f, 90 },
   { 50.00f, 100, 56.53f, 99.57f, 50.00f, 90, 55.22f, 89.66f },
   { 56.53f, 99.57f, 62.94f, 98.30f, 55.22f, 89.66f, 60.35f, 88.64f },
   { 62.94f, 98.30f, 69.13f, 96.19f, 60.35f, 88.64f, 65.31f, 86.96f },
   { 69.13f, 96.19f, 75.00f, 93.30f, 65.31f, 86.96f, 70.00f, 84.64f },
   { 75.00f, 93.30f, 80.44f, 89.67f, 70.00f, 84.64f, 74.35f, 81.73f },
   { 80.44f, 89.67f, 85.36f, 85.36f, 74.35f, 81.73f, 78.28f, 78.28f },
   { 85.36f, 85.36f, 89.67f, 80.44f, 78.28f, 78.28f, 81.73f, 74.35f },
   { 89.67f, 80.44f, 93.30f, 75, 81.73f, 74.35f, 84.64f, 70 },
   { 93.30f, 75, 96.19f, 69.13f, 84.64f, 70, 86.96f, 65.31f },
   { 96.19f, 69.13f, 98.30f, 62.94f, 86.96f, 65.31f, 88.64f, 60.35f },
   { 98.30f, 62.94f, 99.57f, 56.53f, 88.64f, 60.35f, 89.66f, 55.22f },
   { 99.57f, 56.53f, 100, 50, 89.66f, 55.22f, 90, 50 },
   { 100, 50, 99.57f, 43.47f, 90, 50, 89.66f, 44.78f },
   { 99.57f, 43.47f, 98.30f, 37.06f, 89.66f, 44.78f, 88.64f, 39.65f },
   { 98.30f, 37.06f, 96.19f, 30.87f, 88.64f, 39.65f, 86.96f, 34.69f },
   { 96.19f, 30.87f, 93.30f, 25, 86.96f, 34.69f, 84.64f, 30 },
   { 93.30f, 25, 89.67f, 19.56f, 84.64f, 30, 81.73f, 25.65f },
   { 89.67f, 19.56f, 85.36f, 14.64f, 81.73f, 25.65f, 78.28f, 21.72f },
   { 85.36f, 14.64f, 80.44f, 10.33f, 78.28f, 21.72f, 74.35f, 18.27f },
   { 80.44f, 10.33f, 75, 6.70f, 74.35f, 18.27f, 70, 15.36f },
   { 75, 6.70f, 69.13f, 3.81f, 70, 15.36f, 65.31f, 13.04f },
   { 69.13f, 3.81f, 62.94f, 1.70f, 65.31f, 13.04f, 60.35f, 11.36f },
   { 62.94f, 1.70f, 56.53f, 0.43f, 60.35f, 11.36f, 55.22f, 10.34f },
   { 56.53f, 0.43f, 50, 0, 55.22f, 10.34f, 50, 10 }
};

/* Extend the horizontal edges only. Wide keys retain the same rim
 * weight and corner cuts as a single character. */
#define MENU_KEY_FRAME(w) { \
   { 11, 0, w-11, 0, 11, 7, w-11, 7 }, \
   { w-11, 0, w, 11, w-11, 7, w-7, 11 }, \
   { w-7, 11, w-7, 86, w, 11, w, 86 }, \
   { w, 86, w-11, 97, w-7, 82, w-11, 86 }, \
   { 11, 86, w-11, 86, 11, 97, w-11, 97 }, \
   { 11, 97, 0, 86, 11, 86, 7, 82 }, \
   { 0, 11, 0, 86, 7, 11, 7, 86 }, \
   { 0, 11, 11, 0, 7, 11, 11, 7 } \
}
static const float menu_key_frame[][8] = MENU_KEY_FRAME(100);
static const float menu_wide_key_frame[][8][8] = {
   MENU_KEY_FRAME(130), MENU_KEY_FRAME(180),
   MENU_KEY_FRAME(230), MENU_KEY_FRAME(280)
};
#undef MENU_KEY_FRAME

static INLINE unsigned menu_button_outline(unsigned id)
{
   return id >= MENU_SYMBOL_KEY_SLASH ? ARRAY_SIZE(menu_key_frame)
         : id >= MENU_SYMBOL_A ? ARRAY_SIZE(menu_button_ring) : 0;
}

/* Each stroke is a quad, in hundredths of the button size. The short
 * arms overlap the diagonal slightly to cover its antialiased edge. */
typedef struct menu_button_shape
{
   const float (*quads)[8];
   uint8_t count;
} menu_button_shape_t;

static INLINE const menu_button_shape_t *menu_button_shape(unsigned id)
{
   static const float triangle[][8] = {
      { 50, 0, 0, 100, 50, 24, 20, 88 },
      { 0, 100, 100, 100, 20, 88, 80, 88 },
      { 100, 100, 50, 0, 80, 88, 50, 24 }
   };
   static const float square[][8] = {
      { 0, 0, 0, 100, 12, 12, 12, 88 },
      { 0, 100, 100, 100, 12, 88, 88, 88 },
      { 100, 100, 100, 0, 88, 88, 88, 12 },
      { 100, 0, 0, 0, 88, 12, 12, 12 }
   };
   static const float cross[][8] = {
      { 0, 10, 90, 100, 10, 0, 100, 90 },
      { 90, 0, 48, 42, 100, 10, 58, 52 },
      { 42, 48, 0, 90, 52, 58, 10, 100 }
   };
   /* The letters sit inside the same outline used by Circle. */
   static const float a[][8] = {
      { 55, 25, 35, 75, 45, 25, 25, 75 },
      { 45, 25, 65, 75, 55, 25, 75, 75 },
      { 38, 55, 62, 55, 36, 63, 64, 63 }
   };
   static const float b[][8] = {
      { 42, 25, 42, 75, 33, 25, 33, 75 },
      { 38, 25, 52, 25, 38, 33, 52, 33 },
      { 38, 45, 52, 45, 38, 53, 52, 53 },
      { 38, 67, 53, 67, 38, 75, 53, 75 },
      { 52, 25, 56.64f, 25.69f, 52, 33, 53.85f, 33.29f },
      { 56.64f, 25.69f, 60.82f, 27.67f, 53.85f, 33.29f, 55.53f, 34.15f },
      { 60.82f, 27.67f, 64.14f, 30.77f, 55.53f, 34.15f, 56.85f, 35.47f },
      { 64.14f, 30.77f, 66.27f, 34.67f, 56.85f, 35.47f, 57.71f, 37.15f },
      { 66.27f, 34.67f, 67, 39, 57.71f, 37.15f, 58, 39 },
      { 67, 39, 66.27f, 43.33f, 58, 39, 57.71f, 40.85f },
      { 66.27f, 43.33f, 64.14f, 47.23f, 57.71f, 40.85f, 56.85f, 42.53f },
      { 64.14f, 47.23f, 60.82f, 50.33f, 56.85f, 42.53f, 55.53f, 43.85f },
      { 60.82f, 50.33f, 56.64f, 52.31f, 55.53f, 43.85f, 53.85f, 44.71f },
      { 56.64f, 52.31f, 52, 53, 53.85f, 44.71f, 52, 45 },
      { 53, 45, 57.94f, 45.73f, 53, 53, 55.16f, 53.34f },
      { 57.94f, 45.73f, 62.40f, 47.86f, 55.16f, 53.34f, 57.11f, 54.34f },
      { 62.40f, 47.86f, 65.94f, 51.18f, 57.11f, 54.34f, 58.66f, 55.89f },
      { 65.94f, 51.18f, 68.22f, 55.36f, 58.66f, 55.89f, 59.66f, 57.84f },
      { 68.22f, 55.36f, 69, 60, 59.66f, 57.84f, 60, 60 },
      { 69, 60, 68.22f, 64.64f, 60, 60, 59.66f, 62.16f },
      { 68.22f, 64.64f, 65.94f, 68.82f, 59.66f, 62.16f, 58.66f, 64.11f },
      { 65.94f, 68.82f, 62.40f, 72.14f, 58.66f, 64.11f, 57.11f, 65.66f },
      { 62.40f, 72.14f, 57.94f, 74.27f, 57.11f, 65.66f, 55.16f, 66.66f },
      { 57.94f, 74.27f, 53, 75, 55.16f, 66.66f, 53, 67 }
   };
   static const float x[][8] = {
      { 39, 25, 73, 75, 27, 25, 61, 75 },
      { 73, 25, 39, 75, 61, 25, 27, 75 }
   };
   static const float y[][8] = {
      { 37, 25, 55, 54, 26, 25, 45, 56 },
      { 74, 25, 55, 56, 63, 25, 45, 54 },
      { 55, 52, 55, 75, 45, 52, 45, 75 }
   };

   static const float key_slash[][8] = {
      { 56, 21, 32, 71, 68, 21, 44, 71 }
   };
   static const float key_enter[][8] = {
      { 20, 54, 39, 35, 34, 54, 46, 42 },
      { 20, 54, 39, 73, 34, 54, 46, 66 },
      { 31, 49, 31, 59, 78, 49, 78, 59 },
      { 68, 22, 68, 49, 78, 22, 78, 49 }
   };
   static const float key_backspace[][8] = {
      { 16, 46, 36, 23, 27, 46, 40, 31 },
      { 16, 46, 36, 69, 27, 46, 40, 61 },
      { 36, 23, 36, 31, 83, 23, 83, 31 },
      { 36, 61, 36, 69, 83, 61, 83, 69 },
      { 75, 31, 75, 61, 83, 31, 83, 61 },
      { 42, 39, 61, 58, 48, 34, 67, 53 },
      { 61, 34, 42, 53, 67, 39, 48, 58 }
   };
   static const float key_left[][8] = {
      { 21, 46, 43, 24, 35, 46, 50, 31 },
      { 21, 46, 43, 68, 35, 46, 50, 61 },
      { 32, 41, 32, 51, 79, 41, 79, 51 }
   };
   static const float key_right[][8] = {
      { 79, 46, 57, 24, 65, 46, 50, 31 },
      { 79, 46, 57, 68, 65, 46, 50, 61 },
      { 68, 41, 68, 51, 21, 41, 21, 51 }
   };
   static const float key_up[][8] = {
      { 50, 18, 27, 41, 50, 32, 34, 48 },
      { 50, 18, 73, 41, 50, 32, 66, 48 },
      { 45, 28, 45, 73, 55, 28, 55, 73 }
   };
   static const float key_down[][8] = {
      { 50, 74, 27, 51, 50, 60, 34, 44 },
      { 50, 74, 73, 51, 50, 60, 66, 44 },
      { 45, 64, 45, 19, 55, 64, 55, 19 }
   };
   static const float key_space[][8] = {
      { 21, 42, 21, 62, 31, 42, 31, 62 },
      { 31, 52, 31, 62, 69, 52, 69, 62 },
      { 69, 42, 69, 62, 79, 42, 79, 62 }
   };
   static const float key_delete[][8] = {
      { 84, 46, 64, 23, 73, 46, 60, 31 },
      { 84, 46, 64, 69, 73, 46, 60, 61 },
      { 64, 23, 64, 31, 17, 23, 17, 31 },
      { 64, 61, 64, 69, 17, 61, 17, 69 },
      { 25, 31, 25, 61, 17, 31, 17, 61 },
      { 58, 39, 39, 58, 52, 34, 33, 53 },
      { 39, 34, 58, 53, 33, 39, 52, 58 }
   };
   static const float key_pgup[][8] = {
      { 26, 18, 26, 26, 74, 18, 74, 26 },
      { 50, 31, 30, 51, 50, 45, 37, 58 },
      { 50, 31, 70, 51, 50, 45, 63, 58 },
      { 45, 42, 45, 74, 55, 42, 55, 74 }
   };
   static const float key_pgdn[][8] = {
      { 26, 74, 26, 66, 74, 74, 74, 66 },
      { 50, 61, 30, 41, 50, 47, 37, 34 },
      { 50, 61, 70, 41, 50, 47, 63, 34 },
      { 45, 50, 45, 18, 55, 50, 55, 18 }
   };
   static const float key_rshift[][8] = {
      { 34, 23, 15, 44, 34, 37, 22, 51 },
      { 34, 23, 53, 44, 34, 37, 46, 51 },
      { 29, 34, 29, 68, 39, 34, 39, 68 },
      { 59, 34, 59, 68, 66, 34, 66, 68 },
      { 66, 34, 66, 41, 79, 34, 79, 41 },
      { 75, 41, 75, 54, 82, 41, 82, 54 },
      { 66, 49, 66, 56, 78, 49, 78, 56 },
      { 65, 55, 74, 68, 73, 55, 83, 68 }
   };

   static const menu_button_shape_t shapes[] = {
      { NULL, 0 },
      { menu_button_ring, ARRAY_SIZE(menu_button_ring) },
      { cross, ARRAY_SIZE(cross) },
      { square, ARRAY_SIZE(square) },
      { triangle, ARRAY_SIZE(triangle) },
      { a, ARRAY_SIZE(a) },
      { b, ARRAY_SIZE(b) },
      { x, ARRAY_SIZE(x) },
      { y, ARRAY_SIZE(y) },
      { key_slash, ARRAY_SIZE(key_slash) },
      { key_enter, ARRAY_SIZE(key_enter) },
      { key_backspace, ARRAY_SIZE(key_backspace) },
      { key_left, ARRAY_SIZE(key_left) },
      { key_right, ARRAY_SIZE(key_right) },
      { key_up, ARRAY_SIZE(key_up) },
      { key_down, ARRAY_SIZE(key_down) },
      { key_space, ARRAY_SIZE(key_space) },
      { key_delete, ARRAY_SIZE(key_delete) },
      { key_pgup, ARRAY_SIZE(key_pgup) },
      { key_pgdn, ARRAY_SIZE(key_pgdn) },
      { key_rshift, ARRAY_SIZE(key_rshift) }
   };
   return &shapes[id];
}

#define MENU_BUTTON_SIZE 120
#define MENU_BUTTON_GRID (MENU_BUTTON_SIZE * 4)
#define MENU_BUTTON_MASK_SIDE (MENU_BUTTON_GRID / 2)
static gfx_surface_t *menu_button_cache[MENU_SYMBOL_KEY_RSHIFT + 1][3];

/* Fill the union of the strokes so overlapping joins stay opaque. */
static void menu_button_strokes(uint8_t *mask, unsigned side,
      const float (*quads)[8], unsigned count)
{
   unsigned i;
   unsigned grid = side * 2;
   for (i = 0; i < count; i++)
   {
      const float *q = quads[i];
      static const unsigned order[] = {0, 2, 6, 4, 0};
      float low = MIN(MIN(q[1], q[3]), MIN(q[5], q[7]));
      float high = MAX(MAX(q[1], q[3]), MAX(q[5], q[7]));
      unsigned first = (unsigned)(low * (grid / 100.0f));
      unsigned last = (unsigned)(high * (grid / 100.0f));
      unsigned y;
      for (y = first; y <= last && y < grid; y++)
      {
         float scan = (y + 0.5f) * (100.0f / grid);
         float left = 100, right = 0;
         unsigned j;
         for (j = 0; j < 4; j++)
         {
            const float *a = q + order[j];
            const float *b = q + order[j + 1];
            if ((a[1] > scan) != (b[1] > scan))
            {
               float x = a[0] + (scan - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
               left = MIN(left, x);
               right = MAX(right, x);
            }
         }
         if (right > left)
         {
            unsigned start = (unsigned)(left * (grid / 100.0f) + 0.5f);
            unsigned end = (unsigned)(right * (grid / 100.0f) + 0.5f);
            uint8_t *row = mask + (y / 2) * side;
            unsigned shift = (y & 1) * 2;
            unsigned col;
            if (start == end)
               continue;
            /* Keep four samples per byte so overlapping quads set
             * the same bits before the first coverage average. */
            if (start & 1)
            {
               row[start / 2] |= 2u << shift;
               start++;
            }
            for (col = start / 2; col < end / 2; col++)
               row[col] |= 3u << shift;
            if (end & 1)
               row[col] |= 1u << shift;
         }
      }
   }
}

static void menu_button_mask(uint8_t *mask, enum menu_button_symbol id,
      uint8_t *frame, unsigned *frame_side)
{
   const menu_button_shape_t *shape = menu_button_shape(id);
   const float (*outline)[8] = id >= MENU_SYMBOL_KEY_SLASH ? menu_key_frame : menu_button_ring;
   unsigned ring = menu_button_outline(id);
   unsigned side = id >= MENU_SYMBOL_KEY_SLASH
         ? MENU_BUTTON_MASK_SIDE / 2 : MENU_BUTTON_MASK_SIDE;

   /* Cache the raw samples so intersecting strokes still form a union.
    * The ring and key frame have distinct sizes and are used in order. */
   if (shape->quads == menu_button_ring)
      ring = shape->count;
   if (ring && frame)
   {
      if (*frame_side != side)
      {
         memset(frame, 0, side * side);
         menu_button_strokes(frame, side, outline, ring);
         *frame_side = side;
      }
      memcpy(mask, frame, side * side);
   }
   else
   {
      memset(mask, 0, side * side);
      if (ring)
         menu_button_strokes(mask, side, outline, ring);
   }
   if (shape->quads != menu_button_ring)
      menu_button_strokes(mask, side, shape->quads, shape->count);

   /* Resolve coverage during the first reduction. Round each group
    * of four samples exactly as before averaging the four groups. */
   {
      static const uint8_t alpha[16] = {
         0, 64, 64, 128, 64, 128, 128, 191,
         64, 128, 128, 191, 128, 191, 191, 255
      };
      unsigned x, y;
      uint8_t *out = mask;
      for (y = 0; y < side; y += 2)
      {
         const uint8_t *row = mask + y * side;
         /* Both mask widths are multiples of eight. Four adjacent
          * pixels need no coverage lookups when both rows are empty. */
         for (x = 0; x < side; x += 8)
         {
            uint64_t top, bottom;
            memcpy(&top, row + x, sizeof(top));
            memcpy(&bottom, row + side + x, sizeof(bottom));
            if (!(top | bottom))
               memset(out, 0, 4);
            else
            {
               unsigned j;
               for (j = 0; j < 4; j++)
               {
                  const uint8_t *p = row + x + 2 * j;
                  out[j] = (alpha[p[0]] + alpha[p[1]]
                        + alpha[p[side]] + alpha[p[side + 1]] + 2) / 4;
               }
            }
            out += 4;
         }
      }
   }
}

/* Average coverage before upload, including on drivers without mipmaps. */
static void menu_button_reduce(uint8_t *mask, unsigned size)
{
   unsigned x, y;
   for (y = 0; y < size; y++)
      for (x = 0; x < size; x++)
      {
         const uint8_t *p = mask + 4 * size * y + 2 * x;
         mask[y * size + x] = (p[0] + p[1] + p[2 * size] + p[2 * size + 1] + 2) / 4;
      }
}

void menu_button_textures_init(void)
{
   unsigned id, level, frame_side = 0;
   uint8_t *frame = NULL;
   uint8_t *mask = NULL;
   uint32_t *pixels = NULL;
   menu_icon_batch_t *batches[3] = {NULL};
   uint32_t *pending[3][MENU_SYMBOL_KEY_RSHIFT + 1] = {{NULL}};
   bool threaded = video_driver_thread_wrapper_active();
   bool rgba = gfx_surface_wants_rgba();
   int state = retro_atomic_load_acquire_int(&menu_button_textures);
   int sets = menu_button_texture_set(menu_state_get_ptr(), state);
   unsigned first = (sets & MENU_BUTTON_SHAPES) ? MENU_SYMBOL_CIRCLE
         : (sets & MENU_BUTTON_LETTERS) ? MENU_SYMBOL_A : MENU_SYMBOL_KEY_SLASH;
   unsigned last = (sets & MENU_BUTTON_KEYS) ? MENU_SYMBOL_KEY_RSHIFT
         : (sets & MENU_BUTTON_LETTERS) ? MENU_SYMBOL_Y : MENU_SYMBOL_TRIANGLE;
   for (id = first; id <= last; id++)
   {
      /* A single 60px level covers the small keyboard legends. */
      unsigned side = 0;
      bool key = id >= MENU_SYMBOL_KEY_SLASH;
      if (!(sets & menu_button_symbol_set(id)))
         continue;
      for (level = key ? 1u : 0u; level < (key ? 2u : 3u); level++)
      {
         unsigned size = MENU_BUTTON_SIZE >> level;
         unsigned i;
         struct texture_image img = {0};
         gfx_surface_t **slot = &menu_button_cache[id][level];
         if (*slot && ((*slot)->handle || (*slot)->inflight))
            continue;
         /* Generate only as far as the smallest missing level. */
         if (!side)
         {
            if (!mask)
            {
               unsigned area = MENU_BUTTON_MASK_SIDE * MENU_BUTTON_MASK_SIDE
                     / (key ? 4 : 1);
               mask = (uint8_t*)malloc(area);
               if (!mask)
                  return;
               frame = (uint8_t*)malloc(area);
               /* Group equal-sized sprites for single-channel uploads.
                * Threaded video keeps its asynchronous ownership path. */
               if (!threaded && video_state_get_ptr()->poke
                     && video_state_get_ptr()->poke->load_menu_masks)
               {
                  unsigned j;
                  for (j = key ? 1u : 0u; j < (key ? 2u : 3u); j++)
                  {
                     unsigned edge = MENU_BUTTON_SIZE >> j;
                     batches[j] = menu_icon_batch_begin(edge * edge, false, true);
                  }
               }
            }
            menu_button_mask(mask, (enum menu_button_symbol)id, frame, &frame_side);
            side = key ? MENU_BUTTON_SIZE / 2 : MENU_BUTTON_SIZE;
         }
         while (side > size)
         {
            side /= 2;
            menu_button_reduce(mask, side);
         }
         if (batches[level])
            img.pixels = menu_icon_batch_pixels(batches[level], NULL);
         else
         {
            if (!pixels && !threaded)
               pixels = (uint32_t*)malloc(MENU_BUTTON_SIZE * MENU_BUTTON_SIZE
                     / (key ? 4 : 1) * sizeof(*pixels));
            img.pixels = pixels ? pixels : (uint32_t*)malloc(size * size * sizeof(uint32_t));
         }
         if (!img.pixels)
            continue;
         img.width = img.height = size;
         img.supports_rgba = rgba;
         for (i = 0; i < size * size; i++)
            img.pixels[i] = ((uint32_t)mask[i] << 24) | 0xffffffu;
         if (batches[level])
            menu_icon_batch_submit(batches[level],
                  gfx_surface_still(slot, TEXTURE_FILTER_LINEAR), &img, size);
         else if (pixels)
            gfx_surface_submit_image_now_borrowed(
                  gfx_surface_still(slot, TEXTURE_FILTER_LINEAR), &img);
         else if (threaded)
            pending[level][id] = img.pixels;
         else if (!gfx_surface_take_image(gfx_surface_still(slot, TEXTURE_FILTER_LINEAR), &img))
            image_texture_free(&img);
      }
   }
   /* Post equal sizes together. Each surface still owns its pixels
    * and receives its own completion, even if the driver cannot batch. */
   if (threaded)
      for (level = 0; level < ARRAY_SIZE(pending); level++)
         for (id = first; id <= last; id++)
            if (pending[level][id])
            {
               struct texture_image img = {0};
               gfx_surface_t *surface = gfx_surface_still(
                     &menu_button_cache[id][level], TEXTURE_FILTER_LINEAR);
               img.pixels = pending[level][id];
               img.width = img.height = MENU_BUTTON_SIZE >> level;
               img.supports_rgba = rgba;
               if (surface)
                  surface->menu_mask = 1;
               if (!gfx_surface_take_image(surface, &img))
                  image_texture_free(&img);
            }
   for (level = 0; level < ARRAY_SIZE(batches); level++)
      menu_icon_batch_end(batches[level]);
   free(pixels);
   free(frame);
   free(mask);
   /* Preserve any other request made while preparing these symbols. */
   retro_atomic_fetch_or_int(&menu_button_textures, sets);
}

void menu_button_textures_free(void)
{
   unsigned id, level;
   retro_atomic_store_release_int(&menu_button_textures, 0);
#ifdef HAVE_REMOTE_RETROPAD
   gfx_surface_free(pad_preview.shell);
   for (id = 0; id < 4; id++)
   {
      gfx_surface_free(pad_preview.touch[id]);
      pad_preview.touch[id] = NULL;
   }
   pad_preview.shell = NULL;
#endif
   gfx_surface_free(pad_zone);
   pad_zone = NULL;
   gfx_surface_free(pad_disc);
   pad_disc = NULL;
#ifdef HAVE_OVERLAY
   overlay_canvas_free();
#endif
   for (id = MENU_SYMBOL_CIRCLE; id <= MENU_SYMBOL_KEY_RSHIFT; id++)
      for (level = 0; level < 3; level++)
      {
         gfx_surface_free(menu_button_cache[id][level]);
         menu_button_cache[id][level] = NULL;
      }
}

uintptr_t menu_button_texture(enum menu_button_symbol id, float size)
{
   int state, set;
   unsigned level = size <= 30.5f ? 2 : size <= 60.5f ? 1 : 0;
   if (id <= MENU_SYMBOL_NONE || id > MENU_SYMBOL_KEY_RSHIFT || size > MENU_BUTTON_SIZE)
      return 0;
   if (id >= MENU_SYMBOL_KEY_SLASH)
      level = 1;
   state = retro_atomic_load_acquire_int(&menu_button_textures);
   set = menu_button_symbol_set(id);
   if (!(state & set))
   {
      int request = set << MENU_BUTTON_REQUEST_SHIFT;
      if (state && !(state & request))
         retro_atomic_fetch_or_int(&menu_button_textures, request);
      return 0;
   }
   return GFX_SURFACE_HANDLE(menu_button_cache[id][level]);
}


/* Remapped alphanumerics share straight strokes. Index them directly
 * when writing the batch instead of uploading 36 more textures. */
static const float menu_key_strokes[][8] = {
   { 25, 72, 45, 20, 35, 72, 55, 20 },
   { 45, 20, 65, 72, 55, 20, 75, 72 },
   { 37, 51, 37, 59, 63, 51, 63, 59 },
   { 31, 20, 31, 72, 40, 20, 40, 72 },
   { 31, 20, 31, 29, 62, 20, 62, 29 },
   { 31, 41, 31, 50, 62, 41, 62, 50 },
   { 31, 63, 31, 72, 62, 63, 62, 72 },
   { 58, 25, 58, 45, 67, 25, 67, 45 },
   { 60, 47, 60, 67, 69, 47, 69, 67 },
   { 31, 20, 31, 29, 69, 20, 69, 29 },
   { 31, 63, 31, 72, 69, 63, 69, 72 },
   { 31, 20, 31, 29, 60, 20, 60, 29 },
   { 31, 63, 31, 72, 60, 63, 60, 72 },
   { 60, 28, 60, 64, 69, 28, 69, 64 },
   { 51, 20, 60, 29, 60, 20, 69, 29 },
   { 60, 63, 51, 72, 69, 63, 60, 72 },
   { 31, 41, 31, 50, 69, 41, 69, 50 },
   { 60, 41, 60, 72, 69, 41, 69, 72 },
   { 50, 41, 50, 50, 69, 41, 69, 50 },
   { 60, 20, 60, 72, 69, 20, 69, 72 },
   { 45, 20, 45, 72, 55, 20, 55, 72 },
   { 31, 53, 31, 72, 40, 53, 40, 72 },
   { 31, 52, 59, 20, 42, 52, 70, 20 },
   { 44, 40, 60, 72, 55, 40, 71, 72 },
   { 24, 20, 24, 72, 33, 20, 33, 72 },
   { 67, 20, 67, 72, 76, 20, 76, 72 },
   { 24, 20, 45, 54, 34, 20, 55, 54 },
   { 45, 54, 66, 20, 55, 54, 76, 20 },
   { 31, 20, 59, 72, 41, 20, 69, 72 },
   { 60, 20, 60, 49, 69, 20, 69, 49 },
   { 46, 52, 65, 76, 56, 52, 75, 76 },
   { 44, 47, 60, 72, 54, 47, 70, 72 },
   { 31, 20, 31, 40, 40, 20, 40, 40 },
   { 31, 40, 69, 57, 31, 31, 69, 48 },
   { 60, 48, 60, 72, 69, 48, 69, 72 },
   { 60, 20, 60, 34, 69, 20, 69, 34 },
   { 31, 58, 31, 72, 40, 58, 40, 72 },
   { 27, 20, 27, 29, 73, 20, 73, 29 },
   { 24, 20, 45, 72, 34, 20, 55, 72 },
   { 45, 72, 66, 20, 55, 72, 76, 20 },
   { 19, 20, 32, 72, 29, 20, 42, 72 },
   { 32, 72, 45, 38, 42, 72, 55, 38 },
   { 45, 38, 58, 72, 55, 38, 68, 72 },
   { 58, 72, 71, 20, 68, 72, 81, 20 },
   { 25, 20, 64, 72, 36, 20, 75, 72 },
   { 64, 20, 25, 72, 75, 20, 36, 72 },
   { 24, 20, 45, 50, 34, 20, 55, 50 },
   { 66, 20, 45, 50, 76, 20, 55, 50 },
   { 45, 46, 45, 72, 55, 46, 55, 72 },
   { 59, 25, 31, 67, 69, 25, 41, 67 },
   { 33, 63, 57, 29, 43, 63, 67, 29 },
   { 31, 31, 45, 20, 41, 31, 55, 20 },
   { 31, 41, 31, 72, 40, 41, 40, 72 },
   { 31, 20, 31, 49, 40, 20, 40, 49 },
   { 59, 25, 36, 72, 69, 25, 46, 72 },
   { 45, 24, 45, 68, 55, 24, 55, 68 },
   { 28, 41, 28, 51, 72, 41, 72, 51 },
   { 28, 27, 61, 65, 39, 27, 72, 65 },
   { 61, 27, 28, 65, 72, 27, 39, 65 },
   { 57, 20, 31, 72, 69, 20, 43, 72 },
   { 28, 32, 28, 41, 72, 32, 72, 41 },
   { 28, 52, 28, 61, 72, 52, 72, 61 },
   { 43, 58, 43, 72, 57, 58, 57, 72 },
   { 44, 49, 44, 61, 60, 49, 60, 61 },
   { 46, 55, 37, 77, 60, 55, 51, 77 },
   { 23, 47, 38, 34, 23, 56, 38, 43 },
   { 38, 34, 62, 47, 38, 43, 62, 56 },
   { 62, 47, 77, 34, 62, 56, 77, 43 },
   { 31, 20, 57, 72, 43, 20, 69, 72 },
   { 43, 25, 43, 39, 57, 25, 57, 39 },
   { 49, 20, 41, 44, 61, 20, 53, 44 },
   { 33, 20, 33, 43, 43, 20, 43, 43 },
   { 57, 20, 57, 43, 67, 20, 67, 43 },
   { 36, 20, 36, 72, 46, 20, 46, 72 },
   { 36, 20, 36, 29, 63, 20, 63, 29 },
   { 36, 63, 36, 72, 63, 63, 63, 72 },
   { 54, 20, 54, 72, 64, 20, 64, 72 },
   { 37, 20, 37, 29, 64, 20, 64, 29 },
   { 37, 63, 37, 72, 64, 63, 64, 72 },
   { 49, 18, 33, 36, 59, 18, 43, 36 },
   { 33, 36, 33, 56, 43, 36, 43, 56 },
   { 33, 56, 49, 74, 43, 56, 59, 74 },
   { 41, 18, 57, 36, 51, 18, 67, 36 },
   { 57, 36, 57, 56, 67, 36, 67, 56 },
   { 57, 56, 41, 74, 67, 56, 51, 74 },
   { 23, 48, 45, 21, 33, 48, 55, 21 },
   { 45, 21, 67, 48, 55, 21, 77, 48 },
   { 25, 65, 25, 75, 75, 65, 75, 75 },
   { 45, 19, 45, 52, 55, 19, 55, 52 },
   { 40, 20, 31, 72, 48, 20, 39, 72 },
   { 61, 20, 52, 72, 69, 20, 60, 72 },
   { 25, 32, 25, 40, 75, 32, 75, 40 },
   { 25, 52, 25, 60, 75, 52, 75, 60 },
   { 31, 20, 31, 44, 40, 20, 40, 44 },
   { 31, 35, 69, 48, 31, 44, 69, 57 },
   { 31, 20, 31, 38, 40, 20, 40, 38 },
   { 60, 20, 60, 36, 69, 20, 69, 36 },
   { 60, 34, 23, 61, 70, 34, 33, 61 },
   { 30, 34, 68, 72, 40, 34, 78, 72 },
   { 24, 61, 24, 70, 53, 61, 53, 70 },
   { 47, 70, 69, 45, 57, 70, 79, 45 },
   { 32, 41, 65, 19, 32, 50, 65, 28 },
   { 32, 41, 65, 63, 32, 50, 65, 72 },
   { 68, 41, 35, 19, 68, 50, 35, 28 },
   { 68, 41, 35, 63, 68, 50, 35, 72 },
   { 31, 20, 31, 35, 40, 20, 40, 35 },
   { 60, 20, 60, 42, 69, 20, 69, 42 },
   { 59, 40, 45, 52, 69, 40, 55, 52 },
   { 24, 20, 24, 28, 76, 20, 76, 28 },
   { 24, 20, 24, 72, 32, 20, 32, 72 },
   { 24, 64, 24, 72, 68, 64, 68, 72 },
   { 68, 20, 68, 56, 76, 20, 76, 56 },
   { 41, 35, 41, 43, 60, 35, 60, 43 },
   { 41, 35, 41, 56, 49, 35, 49, 56 },
   { 41, 49, 41, 56, 76, 49, 76, 56 },
   { 22, 33, 22, 41, 60, 33, 60, 41 },
   { 22, 49, 22, 57, 60, 49, 60, 57 },
   { 20, 44, 45, 19, 30, 44, 55, 19 },
   { 45, 19, 70, 44, 55, 19, 80, 44 },
   { 20, 43, 20, 51, 41, 43, 41, 51 },
   { 59, 43, 59, 51, 80, 43, 80, 51 },
   { 34, 44, 34, 72, 42, 44, 42, 72 },
   { 58, 44, 58, 72, 66, 44, 66, 72 },
   { 34, 64, 34, 72, 66, 64, 66, 72 }
};

static const struct
{
   uint8_t count;
   uint8_t stroke[7];
} menu_key_chars[] = {
   { 3, { 0, 1, 2 } }, /* A */
   { 6, { 3, 4, 5, 6, 7, 8 } }, /* B */
   { 3, { 9, 3, 10 } }, /* C */
   { 6, { 3, 11, 12, 13, 14, 15 } }, /* D */
   { 4, { 9, 3, 16, 10 } }, /* E */
   { 3, { 9, 3, 16 } }, /* F */
   { 5, { 9, 3, 10, 17, 18 } }, /* G */
   { 3, { 3, 16, 19 } }, /* H */
   { 3, { 9, 20, 10 } }, /* I */
   { 3, { 19, 10, 21 } }, /* J */
   { 3, { 3, 22, 23 } }, /* K */
   { 2, { 3, 10 } }, /* L */
   { 4, { 24, 25, 26, 27 } }, /* M */
   { 3, { 3, 19, 28 } }, /* N */
   { 4, { 9, 3, 19, 10 } }, /* O */
   { 4, { 9, 3, 16, 29 } }, /* P */
   { 5, { 9, 3, 19, 10, 30 } }, /* Q */
   { 5, { 9, 3, 16, 29, 31 } }, /* R */
   { 7, { 9, 32, 33, 34, 10, 35, 36 } }, /* S */
   { 2, { 37, 20 } }, /* T */
   { 3, { 3, 10, 19 } }, /* U */
   { 2, { 38, 39 } }, /* V */
   { 4, { 40, 41, 42, 43 } }, /* W */
   { 2, { 44, 45 } }, /* X */
   { 3, { 46, 47, 48 } }, /* Y */
   { 3, { 9, 49, 10 } }, /* Z */
   { 5, { 9, 3, 19, 10, 50 } }, /* 0 */
   { 3, { 20, 10, 51 } }, /* 1 */
   { 5, { 9, 29, 16, 52, 10 } }, /* 2 */
   { 4, { 9, 19, 16, 10 } }, /* 3 */
   { 3, { 53, 16, 19 } }, /* 4 */
   { 5, { 9, 53, 16, 17, 10 } }, /* 5 */
   { 5, { 9, 3, 16, 17, 10 } }, /* 6 */
   { 2, { 9, 54 } }, /* 7 */
   { 5, { 9, 3, 16, 19, 10 } }, /* 8 */
   { 5, { 9, 53, 16, 19, 10 } }, /* 9 */
   { 2, { 55, 56 } }, /* PLUS */
   { 1, { 56 } }, /* MINUS */
   { 3, { 57, 58, 56 } }, /* ASTERISK */
   { 1, { 59 } }, /* DIVIDE */
   { 2, { 60, 61 } }, /* EQUALS */
   { 1, { 62 } }, /* PERIOD */
   { 2, { 63, 64 } }, /* COMMA */
   { 3, { 65, 66, 67 } }, /* BACKQUOTE */
   { 1, { 68 } }, /* BACKSLASH */
   { 3, { 69, 63, 64 } }, /* SEMICOLON */
   { 2, { 69, 62 } }, /* COLON */
   { 1, { 70 } }, /* QUOTE */
   { 2, { 71, 72 } }, /* QUOTEDBL */
   { 3, { 73, 74, 75 } }, /* LEFTBRACKET */
   { 3, { 76, 77, 78 } }, /* RIGHTBRACKET */
   { 3, { 79, 80, 81 } }, /* LEFTPAREN */
   { 3, { 82, 83, 84 } }, /* RIGHTPAREN */
   { 2, { 85, 86 } }, /* CARET */
   { 1, { 87 } }, /* UNDERSCORE */
   { 2, { 88, 62 } }, /* EXCLAIM */
   { 4, { 89, 90, 91, 92 } }, /* HASH */
   { 6, { 20, 9, 10, 93, 94, 34 } }, /* DOLLAR */
   { 7, { 9, 95, 96, 97, 98, 99, 100 } }, /* AMPERSAND */
   { 2, { 101, 102 } }, /* LESS */
   { 2, { 103, 104 } }, /* GREATER */
   { 5, { 9, 105, 106, 107, 62 } }, /* QUESTION */
   { 7, { 108, 109, 110, 111, 112, 113, 114 } }, /* AT */
   { 5, { 9, 10, 3, 115, 116 } }, /* EURO */
   { 7, { 117, 118, 119, 120, 121, 122, 123 } }, /* SHIFT_ARROW */
};

void menu_button_glyph_set_id(menu_button_glyph_t *hint,
      enum menu_button_symbol id)
{
   hint->id = (uint8_t)id;
   hint->ring = menu_button_outline(id);
   hint->strokes = hint->ring + (id >= MENU_SYMBOL_KEY_A
         ? menu_key_chars[id - MENU_SYMBOL_KEY_A].count
         : menu_button_shape(id)->count);
}

void menu_button_glyph_set(menu_button_glyph_t *hint,
      const char *button)
{
   menu_button_glyph_set_id(hint, menu_button_symbol_id(button));
}

/* The caller owns blending. Fixed-quad blitters can fall back to
 * merged pixel spans when no texture is available. */
void menu_button_glyph_quads(const menu_button_glyph_t *glyph,
      gfx_display_t *display, void *userdata, unsigned dims, uintptr_t texture)
{
   const uint8_t *rows;
   gfx_display_ctx_draw_t draw = {0};
   struct video_coords coords = {0};
   float color[16];
   int edge[7];
   float cells = 6.0f;
   int x = (int)(glyph->x + 0.5f);
   int bottom = (int)VIDEO_SCALE_H(dims) - (int)(glyph->y + 0.5f);
   unsigned i, row;
   for (i = 0; i < 4; i++)
      color[i] = color[4 + i] = color[8 + i] = color[12 + i]
            = glyph->rgba[i] * (1.0f / 255.0f);
   coords.vertices = 4;
   coords.color = color;
   draw.coords = &coords;
   draw.scale_factor = 1.0f;
   draw.texture = texture;
   if (draw.texture)
   {
      /* Match the rounding of the final edge in the span fallback. */
      int side = (int)(glyph->size * 6 / 6.0f + 0.5f);
      draw.pos = VIDEO_POS_PACK(x, bottom - side);
      draw.dims = VIDEO_SCALE_PACK(side, side);
      gfx_display_draw(display->dispctx, &draw, userdata, dims);
      return;
   }
   if (glyph->id >= MENU_SYMBOL_KEY_ESC)
   {
      uint32_t mask[10];
      unsigned w = menu_bind_pixels(glyph->id, mask);
      float unit = glyph->size * 0.1f;
      for (row = 0; row < 10; row++)
      {
         int y0 = (int)(row * unit + 0.5f);
         int y1 = (int)((row + 1) * unit + 0.5f);
         for (i = 0; i < w; )
         {
            unsigned start = i;
            int x0, x1;
            while (i < w && (mask[row] & (1u << (w - 1 - i))))
               i++;
            if (start == i)
            {
               i++;
               continue;
            }
            x0 = (int)(start * unit + 0.5f);
            x1 = (int)(i * unit + 0.5f);
            if (x1 <= x0 || y1 <= y0)
               continue;
            draw.pos  = VIDEO_POS_PACK(x + x0, bottom - y1);
            draw.dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
            gfx_display_draw(display->dispctx, &draw, userdata, dims);
         }
      }
      return;
   }
   rows = menu_button_pixels((enum menu_button_symbol)glyph->id);
   if (!rows)
      return;
   if (glyph->id >= MENU_SYMBOL_KEY_SLASH)
   {
      int side = (int)(glyph->size + 0.5f);
      int line = MAX(1, (side + 6) / 12);
      for (i = 0; i < 4; i++)
      {
         int w = i < 2 ? side - 2 * line : line;
         int h = i < 2 ? (i ? 2 * line : line) : side - 2 * line;
         int dx = i < 2 ? line : i == 2 ? 0 : side - line;
         int dy = i < 2 ? (i ? side - h : 0) : line;
         draw.pos = VIDEO_POS_PACK(x + dx, bottom - dy - h);
         draw.dims = VIDEO_SCALE_PACK(w, h);
         gfx_display_draw(display->dispctx, &draw, userdata, dims);
      }
      cells = 10.0f;
      x += side / 5;
      bottom -= side / 5;
   }
   edge[0] = 0;
   for (i = 1; i <= 6; i++)
      edge[i] = (int)(glyph->size * i / cells + 0.5f);
   for (row = 0; row < 6; )
   {
      unsigned next = row + 1;
      /* Each six-bit mask indexes its leftmost lit span. The high
       * nibble is the first column and the low one the exclusive end. */
      static const uint8_t span[64] = {
         0x00, 0x56, 0x45, 0x46, 0x34, 0x34, 0x35, 0x36,
         0x23, 0x23, 0x23, 0x23, 0x24, 0x24, 0x25, 0x26,
         0x12, 0x12, 0x12, 0x12, 0x12, 0x12, 0x12, 0x12,
         0x13, 0x13, 0x13, 0x13, 0x14, 0x14, 0x15, 0x16,
         0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
         0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
         0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02,
         0x03, 0x03, 0x03, 0x03, 0x04, 0x04, 0x05, 0x06
      };
      unsigned bits = rows[row] & 0x3f;
      while (next < 6 && rows[next] == rows[row])
         next++;
      while (bits)
      {
         unsigned run = span[bits];
         unsigned start = run >> 4;
         unsigned col = run & 15;
         bits &= 0x3fu >> col;
         if (edge[start] == edge[col] || edge[row] == edge[next])
            continue;
         draw.pos = VIDEO_POS_PACK(x + edge[start], bottom - edge[next]);
         draw.dims = VIDEO_SCALE_PACK(edge[col] - edge[start], edge[next] - edge[row]);
         gfx_display_draw(display->dispctx, &draw, userdata, dims);
      }
      row = next;
   }
}

/* Write flat glyphs directly to avoid copying partially updated vertices. */
static INLINE void menu_button_vertex(gfx_display_mesh_vertex_t *v,
      float x, float y, const uint8_t *rgba)
{
   v->x = x;
   v->y = y;
   v->z = 0;
   v->u = v->v = 0;
   /* Clang combines the fixed-size copy into one store. A short
    * loop avoids bounds-check calls in fortified GCC builds. */
#ifdef __clang__
   memcpy(v->rgba, rgba, sizeof(v->rgba));
#else
   {
      unsigned i;
      for (i = 0; i < 4; i++)
         v->rgba[i] = rgba[i];
   }
#endif
}

/* Mouse body and wheel. The digit uses the existing key strokes. */
static const float menu_mouse_outline[][8] = {
   { 21, 2, 45, 2, 23, 10, 43, 10 },
   { 45, 2, 60, 12, 43, 10, 53, 18 },
   { 60, 12, 66, 27, 53, 18, 58, 28 },
   { 66, 27, 66, 73, 58, 28, 58, 72 },
   { 66, 73, 60, 88, 58, 72, 53, 82 },
   { 60, 88, 45, 98, 53, 82, 43, 90 },
   { 45, 98, 21, 98, 43, 90, 23, 90 },
   { 21, 98, 6, 88, 23, 90, 13, 82 },
   { 6, 88, 0, 73, 13, 82, 8, 72 },
   { 0, 73, 0, 27, 8, 72, 8, 28 },
   { 0, 27, 6, 12, 8, 28, 13, 18 },
   { 6, 12, 21, 2, 13, 18, 23, 10 },
   { 28, 17, 28, 43, 38, 17, 38, 43 },
   { 8, 48, 58, 48, 8, 55, 58, 55 }
};

static const float menu_axis_trigger[][8] = {
   { 10, 3, 90, 3, 13, 12, 87, 12 },
   { 90, 3, 100, 13, 87, 12, 91, 16 },
   { 100, 13, 100, 49, 91, 16, 91, 47 },
   { 100, 49, 78, 96, 91, 47, 72, 87 },
   { 78, 96, 22, 96, 72, 87, 28, 87 },
   { 22, 96, 0, 49, 28, 87, 9, 47 },
   { 0, 49, 0, 13, 9, 47, 9, 16 },
   { 0, 13, 10, 3, 9, 16, 13, 12 }
};

static const float menu_installed_tick[][8] = {
   { 22, 52, 43, 73, 30, 44, 51, 65 },
   { 43, 73, 79, 37, 35, 65, 71, 29 }
};

static const float menu_axis_travel[][8] = {
   { 12, 45, 88, 45, 12, 55, 88, 55 },
   { 0, 50, 25, 25, 14, 50, 32, 32 },
   { 0, 50, 25, 75, 14, 50, 32, 68 },
   { 100, 50, 75, 25, 86, 50, 68, 32 },
   { 100, 50, 75, 75, 86, 50, 68, 68 }
};

static unsigned menu_axis_letter(unsigned id)
{
   return (id >= MENU_SYMBOL_AXIS_R_RIGHT && id != MENU_SYMBOL_AXIS_L2
         ? 'R' : 'L') - 'A';
}

unsigned menu_button_glyph_write(void *data, gfx_display_mesh_vertex_t *vertices)
{
   const menu_button_glyph_t *hint = (const menu_button_glyph_t*)data;
   float unit = hint->size * 0.01f;
   float x = hint->x * 2 / hint->width - 1;
   float y = 1 - hint->y * 2 / hint->height;
   float dx = unit * 2 / hint->width;
   float dy = unit * 2 / hint->height;
   const float (*outline)[8] = hint->id >= MENU_SYMBOL_KEY_SLASH ? menu_key_frame : menu_button_ring;
   const float (*symbol)[8];
   const uint8_t *indices = NULL;
   uint8_t clear[4], ink[4];
   unsigned edge, out = 0;
   /* Half a pixel on each side of the nominal edge. Limit the
    * inset so thin strokes retain an opaque centre. */
   float fade = 5.0f / MAX(hint->size, 12.0f);

   if (!hint->strokes)
      return 0;
   if (hint->id == MENU_SYMBOL_INSTALLED)
   {
      outline = menu_button_ring;
      symbol  = menu_installed_tick;
   }
   else if (hint->id == MENU_SYMBOL_AXIS_GENERIC)
      symbol = menu_axis_travel;
   else if (hint->id >= MENU_SYMBOL_AXIS_L_RIGHT)
   {
      outline = hint->id >= MENU_SYMBOL_AXIS_L2 ? menu_axis_trigger : menu_button_ring;
      symbol = outline;
   }
   else if (hint->id >= MENU_SYMBOL_MOUSE_1)
      symbol = menu_mouse_outline;
   else if (hint->id >= MENU_SYMBOL_KEY_ESC)
      symbol = outline = menu_wide_key_frame[(menu_bind_width(hint->id) - 13) / 5];
   else if (hint->id >= MENU_SYMBOL_KEY_A)
   {
      symbol  = menu_key_strokes;
      indices = menu_key_chars[hint->id - MENU_SYMBOL_KEY_A].stroke;
   }
   else
      symbol = menu_button_shape(hint->id)->quads;
   memcpy(ink, hint->rgba, sizeof(ink));
   memcpy(clear, ink, sizeof(clear));
   clear[3] = 0;
   for (edge = 0; edge < hint->strokes; edge++)
   {
      unsigned index = edge - hint->ring;
      const float *stroke = edge < hint->ring
            ? outline[edge] : symbol[indices ? indices[index] : index];
      float ax = x + stroke[0] * dx;
      float ay = y - stroke[1] * dy;
      float bx = x + stroke[2] * dx;
      float by = y - stroke[3] * dy;
      float ux = (stroke[4] - stroke[0]) * dx;
      float uy = (stroke[1] - stroke[5]) * dy;
      float vx = (stroke[6] - stroke[2]) * dx;
      float vy = (stroke[3] - stroke[7]) * dy;
      float x0 = ax - fade * ux;
      float y0 = ay - fade * uy;
      float x1 = bx - fade * vx;
      float y1 = by - fade * vy;
      const uint8_t *outer = clear;
      unsigned band;

      for (band = 0; band < 3; band++)
      {
         float t = band == 0 ? fade : (band == 1 ? 1 - fade : 1 + fade);
         float x2 = ax + t * ux;
         float y2 = ay + t * uy;
         float x3 = bx + t * vx;
         float y3 = by + t * vy;
         const uint8_t *inner = band == 2 ? clear : ink;
         menu_button_vertex(&vertices[out++], x0, y0, outer);
         menu_button_vertex(&vertices[out++], x1, y1, outer);
         menu_button_vertex(&vertices[out++], x2, y2, inner);
         menu_button_vertex(&vertices[out++], x2, y2, inner);
         menu_button_vertex(&vertices[out++], x1, y1, outer);
         menu_button_vertex(&vertices[out++], x3, y3, inner);
         x0 = x2;
         y0 = y2;
         x1 = x3;
         y1 = y3;
         outer = inner;
      }
   }
   return out;
}

static unsigned menu_button_batch_write(void *data, gfx_display_mesh_vertex_t *vertices)
{
   menu_button_batch_t *batch = (menu_button_batch_t*)data;
   unsigned i, out = 0;
   for (i = 0; i < batch->count; i++)
      out += menu_button_glyph_write(&batch->glyphs[i], vertices + out);
   return out;
}

void menu_button_batch_flush(menu_button_batch_t *batch, gfx_display_t *display,
      void *userdata, unsigned dims)
{
   gfx_display_mesh_stream_t stream;
   gfx_display_mesh_draw_t draw = {0};
   if (!batch->count)
      return;
   stream.write = menu_button_batch_write;
   stream.user = batch;
   stream.vertex_count = batch->vertices;
   draw.program = GFX_MESH_PROGRAM_COLORED;
   gfx_display_mesh_stream_draw(display, userdata, dims, &stream, &draw);
   batch->count = batch->vertices = 0;
}

/* Append a mouse or key to the same vertex stream. Fixed blitters
 * and cached textures submit immediately while blending is active. */
static void menu_bind_append(menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata, unsigned dims,
      unsigned id, float x, float center_y, float height, uint32_t color)
{
   menu_button_glyph_t *g = &batch->glyphs[batch->count];
   uintptr_t texture;
   g->id = (uint8_t)id;
   g->size = height;
   g->x = x;
   g->y = center_y - height * 0.5f;
   g->rgba[0] = FONT_COLOR_GET_RED(color);
   g->rgba[1] = FONT_COLOR_GET_GREEN(color);
   g->rgba[2] = FONT_COLOR_GET_BLUE(color);
   g->rgba[3] = FONT_COLOR_GET_ALPHA(color);
   texture = display->dispctx->draw
         ? menu_button_texture((enum menu_button_symbol)id, height) : 0;
   if (texture || menu_button_quads_only(display))
   {
      menu_button_glyph_quads(g, display, userdata, dims, texture);
      return;
   }
   g->width = VIDEO_SCALE_W(dims);
   g->height = VIDEO_SCALE_H(dims);
   batch->count++;
   if (id == MENU_SYMBOL_INSTALLED)
   {
      g->ring = ARRAY_SIZE(menu_button_ring);
      g->strokes = g->ring + ARRAY_SIZE(menu_installed_tick);
   }
   else if (id == MENU_SYMBOL_AXIS_GENERIC)
   {
      g->ring = 0;
      g->strokes = ARRAY_SIZE(menu_axis_travel);
   }
   else if (id >= MENU_SYMBOL_AXIS_L_RIGHT)
   {
      menu_button_glyph_t *letter = &batch->glyphs[batch->count++];
      g->ring = id >= MENU_SYMBOL_AXIS_L2
            ? ARRAY_SIZE(menu_axis_trigger) : ARRAY_SIZE(menu_button_ring);
      g->strokes = g->ring;
      *letter = *g;
      letter->id = MENU_SYMBOL_KEY_A + menu_axis_letter(id);
      letter->ring = 0;
      letter->strokes = menu_key_chars[letter->id - MENU_SYMBOL_KEY_A].count;
      letter->size = height * 0.82f;
      letter->x += height * 0.09f;
      letter->y += height * 0.11f;
      batch->vertices += letter->strokes * MENU_BUTTON_STROKE_VERTICES;
      if (id < MENU_SYMBOL_AXIS_L2)
      {
         static const uint8_t directions[] = {
            MENU_SYMBOL_KEY_RIGHT, MENU_SYMBOL_KEY_LEFT,
            MENU_SYMBOL_KEY_DOWN, MENU_SYMBOL_KEY_UP
         };
         menu_button_glyph_t *arrow = &batch->glyphs[batch->count++];
         *arrow = *g;
         arrow->id = directions[(id - MENU_SYMBOL_AXIS_L_RIGHT) & 3];
         arrow->ring = 0;
         arrow->strokes = menu_button_shape(arrow->id)->count;
         arrow->x += height * 0.85f;
         arrow->y += height * 0.04f;
         batch->vertices += arrow->strokes * MENU_BUTTON_STROKE_VERTICES;
      }
   }
   else if (id >= MENU_SYMBOL_MOUSE_1)
   {
      menu_button_glyph_t *digit = &batch->glyphs[batch->count++];
      g->ring = 0;
      g->strokes = ARRAY_SIZE(menu_mouse_outline);
      *digit = *g;
      digit->id = (uint8_t)(MENU_SYMBOL_KEY_0 + 1 + id - MENU_SYMBOL_MOUSE_1);
      digit->strokes = menu_key_chars[digit->id - MENU_SYMBOL_KEY_A].count;
      digit->x += height * 0.49f;
      digit->y += height * 0.04f;
      batch->vertices += digit->strokes * MENU_BUTTON_STROKE_VERTICES;
   }
   else if (id < MENU_SYMBOL_KEY_ESC)
      menu_button_glyph_set_id(g, (enum menu_button_symbol)id);
   else
   {
      const char *name = menu_bind_names[id - MENU_SYMBOL_KEY_ESC];
      unsigned i;
      g->strokes = g->ring = ARRAY_SIZE(menu_key_frame);
      for (i = 0; name[i]; i++)
      {
         menu_button_glyph_t *letter = &batch->glyphs[batch->count++];
         *letter = *g;
         letter->id = (uint8_t)menu_bind_char(name[i]);
         letter->ring = 0;
         letter->strokes = menu_key_chars[letter->id - MENU_SYMBOL_KEY_A].count;
         letter->x = x + (i * 0.5f - 0.1f) * height;
         if (id >= MENU_SYMBOL_KEY_RIGHT_SHIFT && id <= MENU_SYMBOL_KEY_RSUPER)
         {
            if (!i)
            {
               letter->size *= 0.74f;
               letter->x += height * 0.07f;
               letter->y += height * 0.12f;
            }
            else
               letter->x += height * 0.035f;
         }
         batch->vertices += letter->strokes * MENU_BUTTON_STROKE_VERTICES;
      }
   }
   batch->vertices += g->strokes * MENU_BUTTON_STROKE_VERTICES;
}

void menu_bind_key_draw(gfx_display_t *display, void *userdata, unsigned dims,
      unsigned binding, float x, float center_y, float height, uint32_t color)
{
   menu_button_batch_t batch;
   unsigned id = binding & 0xff;
   unsigned mouse = (binding >> 8) & 0xff;
   unsigned axis = binding >> 16;
   bool own_blend;
   if (!binding || !display || !display->dispctx || height <= 0)
      return;
   batch.count = batch.vertices = 0;
   /* XMB keeps blending active across the entire list. */
   own_blend = !disp_get_ptr()->blend_on;
   if (own_blend)
      gfx_display_blend_begin(display->dispctx, userdata);
   if (axis)
   {
      menu_bind_append(&batch, display, userdata, dims, axis, x, center_y, height, color);
      x += height * (menu_bind_width(axis) + 2) * 0.1f;
   }
   if (mouse)
   {
      menu_bind_append(&batch, display, userdata, dims, mouse, x, center_y, height, color);
      x += height * 1.4f;
   }
   if (id)
   {
      /* A wide modifier can consume six slots including its frame. */
      if (id >= MENU_SYMBOL_KEY_ESC && batch.count + 6 > ARRAY_SIZE(batch.glyphs))
         menu_button_batch_flush(&batch, display, userdata, dims);
      menu_bind_append(&batch, display, userdata, dims, id, x, center_y, height, color);
   }
   menu_button_batch_flush(&batch, display, userdata, dims);
   if (own_blend)
      gfx_display_blend_end(display->dispctx, userdata);
}

static bool menu_button_draw_internal(bool keyboard, menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata,
      font_data_t *font, const char *key, float top,
      float x, float y, float size, unsigned dims, uint32_t color)
{
   size_t len;
   int width;
   if (string_is_empty(key))
      return false;
   if (display && display->dispctx && size >= 8.0f
         && (display->dispctx->mesh_draw || display->dispctx->handles_vertex_strip
            || display->dispctx->draw)
         && VIDEO_SCALE_W(dims) && VIDEO_SCALE_H(dims))
   {
      enum menu_button_symbol id = keyboard
            ? menu_key_symbol_id(key) : menu_button_symbol_id(key);
      if (id != MENU_SYMBOL_NONE)
      {
         bool quads = menu_button_quads_only(display);
         uintptr_t texture;
         menu_button_glyph_t single;
         menu_button_glyph_t *glyph = batch && !quads
               ? &batch->glyphs[batch->count] : &single;

         /* Inset the glyph inside the existing hit target, leaving a
          * gap before the action caption even at narrow footer sizes. */
         glyph->size = size * (id >= MENU_SYMBOL_KEY_SLASH ? 0.84f : 0.72f);
         glyph->x = x + (size - glyph->size) * 0.5f;
         glyph->y = top + (size - glyph->size) * 0.5f;
         glyph->rgba[0] = FONT_COLOR_GET_RED(color);
         glyph->rgba[1] = FONT_COLOR_GET_GREEN(color);
         glyph->rgba[2] = FONT_COLOR_GET_BLUE(color);
         glyph->rgba[3] = FONT_COLOR_GET_ALPHA(color);
         texture = display->dispctx->draw ? menu_button_texture(id, glyph->size) : 0;
         if (quads || texture)
         {
            glyph->id = (uint8_t)id;
            menu_button_glyph_quads(glyph, display, userdata, dims, texture);
            return true;
         }

         menu_button_glyph_set_id(glyph, id);
         glyph->width = VIDEO_SCALE_W(dims);
         glyph->height = VIDEO_SCALE_H(dims);
         if (batch)
         {
            batch->vertices += glyph->strokes * MENU_BUTTON_STROKE_VERTICES;
            if (++batch->count == ARRAY_SIZE(batch->glyphs))
               menu_button_batch_flush(batch, display, userdata, dims);
         }
         else
         {
            gfx_display_mesh_stream_t stream;
            gfx_display_mesh_draw_t draw = {0};
            stream.write = menu_button_glyph_write;
            stream.user = glyph;
            stream.vertex_count = glyph->strokes * MENU_BUTTON_STROKE_VERTICES;
            draw.program = GFX_MESH_PROGRAM_COLORED;
            gfx_display_mesh_stream_draw(display, userdata, dims, &stream, &draw);
         }
         return true;
      }
   }
   len = strlen(key);
   width = font_driver_get_message_width(font, key, len, 1.0f);
   if (width <= 0 || width > size * 2.5f)
      return false;
   gfx_display_draw_text_len(font, key, len, x + size * 0.5f, y, dims, color,
         TEXT_ALIGN_CENTER, MIN(1.0f, size / width), false, 1.0f, false);
   return true;
}

bool menu_button_draw(menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata,
      font_data_t *font, const char *key, float top,
      float x, float y, float size, unsigned dims, uint32_t color)
{
   return menu_button_draw_internal(menu_button_uses_keyboard(menu_state_get_ptr()),
         batch, display, userdata, font, key, top, x, y, size, dims, color);
}

void menu_button_draw_face(gfx_display_t *display, void *userdata,
      font_data_t *font, const char *key, float x, float y, float size,
      unsigned dims, uint32_t color)
{
   menu_button_draw_internal(false, NULL, display, userdata, font,
         key, y - size / 2, x - size / 2, y, size, dims, color);
}

#include "drivers/menu_pad.h"

unsigned menu_button_draw_legend(menu_button_batch_t *batch,
      gfx_display_t *display, void *userdata,
      font_data_t *font, enum menu_action action, float top,
      float x, float y, float size, unsigned dims, uint32_t color,
      const uint16_t *textures)
{
   unsigned position;
   const char *key = menu_button_resolve(action, MENU_BUTTONS_AUTO,
         NULL, &position);
   if (menu_button_draw(batch, display, userdata, font, key, top, x, y, size, dims, color))
      position = RARCH_FIRST_CUSTOM_BIND;
   return textures[position];
}

const char *menu_dialog_legend(unsigned icon)
{
   if (!icon || menu_state_get_ptr()->legend_pointer)
      return NULL;
   return menu_button_label(menu_dialog_button_action(icon));
}

void menu_dialog_get_buttons(struct menu_state *menu_st,
      menu_dialog_buttons_t *b)
{
   menu_dialog_t *d = &menu_st->dialog_st;
   unsigned i;
   d->button_drawn = d->button_epoch;
   b->count     = d->button_count;
   b->highlight = -1;
   b->hover     = -1;
   b->classic   = false;
   if (d->button_count)
   {
      /* Cancel (the first) always shows its icon, the others OK's,
       * dimmed unless highlighted */
      for (i = 0; i < b->count; i++)
      {
         b->label[i] = d->button_label[i];
         b->icon[i]  = (i == 0) ? MENU_DIALOG_ICON_CANCEL
               : ((int)i == d->button_highlight) ? MENU_DIALOG_ICON_OK
               : MENU_DIALOG_ICON_OK_DIM;
      }
      b->highlight = d->button_highlight;
      b->hover     = d->button_hover;
      return;
   }
   if (!d->confirm_cmd)
      return;
   b->count    = 2;
   b->classic  = true;
   b->highlight = d->button_highlight;
   b->label[0] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   b->label[1] = d->confirm_msg == MSG_PIX16_QUIT_CONFIRM
         ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_QUIT
         : MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK;
   b->icon[0]  = MENU_DIALOG_ICON_CANCEL;
   b->icon[1]  = MENU_DIALOG_ICON_OK;
   if (d->confirm_hover_back)
      b->hover = 0;
   else if (d->confirm_hover_ok)
      b->hover = 1;
}

void menu_dialog_set_hover(struct menu_state *menu_st, int idx)
{
   menu_dialog_t *d = &menu_st->dialog_st;
   /* Measured on a box replaced since (threaded video) */
   if (d->button_drawn != d->button_epoch)
      return;
   if (d->button_count)
      d->button_hover = (idx >= 0 && idx < (int)d->button_count) ? idx : -1;
   else
   {
      d->confirm_hover_back = (idx == 0);
      d->confirm_hover_ok   = (idx == 1);
   }
}

int menu_dialog_buttons_layout(const int *w, unsigned count, int gap,
      int box_x, int box_w, int *x)
{
   unsigned i;
   int need;
   int extra = 0;
   int at    = box_x;
   if (!count)
      return 0;
   need = w[0];
   for (i = 1; i < count; i++)
      need += w[i] + gap;
   if (!x)
      return need;
   if (box_w > need)
   {
      if (count == 2)
      {
         /* The single gap absorbs all spare space. */
         x[0] = box_x;
         x[1] = box_x + (box_w - w[1]);
         return need;
      }
      if (count > 1)
         extra = (box_w - need) / (int)(count - 1);
      else
         at   += (box_w - need) / 2;
   }
   for (i = 0; i < count; i++)
   {
      x[i] = at;
      at  += w[i] + gap + extra;
   }
   return need;
}

bool menu_input_dialog_text_is(const char *text, size_t len,
      const char *label, const char *str)
{
   size_t llen = strlen(label);
   size_t slen;
   if (!str || !*str)
      str     = " ";
   slen       = strlen(str);
   return     len == llen + 1 + slen
         && text[llen] == '\n'
         && !memcmp(text, label, llen)
         && !memcmp(text + llen + 1, str, slen);
}

const int *menu_dialog_label_widths(menu_dialog_label_widths_t *c,
      const menu_dialog_buttons_t *b, font_data_t *font, float size)
{
   unsigned i;
   unsigned language = msg_hash_get_generation();
   uint32_t gen = font_driver_get_generation();
   bool same_font = c->font == font && c->size == size
         && c->font_generation == gen;
   bool same_language = c->language_generation == language;
   for (i = 0; i < b->count; i++)
   {
      if (!same_language || i >= c->count || c->label[i] != b->label[i])
      {
         const char *str = msg_hash_to_str((enum msg_hash_enums)b->label[i]);
         c->label[i] = b->label[i];
         if (same_font && i < c->count && c->str[i] == str)
            continue;
         c->str[i] = str;
      }
      else if (same_font)
         continue;
      c->w[i] = font_driver_get_message_width(font, c->str[i],
            strlen(c->str[i]), 1.0f);
   }
   if (same_font && same_language && c->count >= b->count)
      return c->w;
   /* Slots outside this row may still hold the previous language or font. */
   c->count           = b->count;
   c->language_generation = language;
   c->font            = font;
   c->size            = size;
   c->font_generation = gen;
   return c->w;
}

bool menu_core_warning_can_open(void)
{
   const char *ident = menu_driver_ident();
   /* Before the drivers are chosen: the one the config names */
   if (!ident)
      ident = config_get_ptr()->arrays.menu_driver;
   return !string_is_equal(ident, "null");
}

#ifdef HAVE_CORE_SIGNATURES
/* core_warning_serial() of the request the box went up for, 0 for none */
static unsigned menu_core_warning_shown = 0;

/* Named buttons, the first highlighted */
static void menu_dialog_buttons_set(struct menu_state *menu_st,
      const unsigned *labels, unsigned count)
{
   menu_dialog_t *d = &menu_st->dialog_st;
   unsigned i;
   if (count > MENU_DIALOG_BUTTONS_MAX)
      count = MENU_DIALOG_BUTTONS_MAX;
   for (i = 0; i < count; i++)
      d->button_label[i] = labels[i];
   d->confirm_msg        = MSG_UNKNOWN;
   d->confirm_cmd        = CMD_EVENT_NONE;
   d->confirm_hover_ok   = false;
   d->confirm_hover_back = false;
   d->button_count       = (uint8_t)count;
   d->button_highlight   = 0;
   d->button_hover       = -1;
   d->button_announce    = true;
   d->heading            = false;
   d->button_epoch++;
}

static unsigned menu_core_warning_label(enum core_warning_choice choice)
{
   switch (choice)
   {
      case CORE_WARNING_INSTALL_AND_TRUST:
         return MENU_ENUM_LABEL_VALUE_CORE_WARNING_INSTALL_TRUST;
      case CORE_WARNING_LOAD_ONCE:
         return MENU_ENUM_LABEL_VALUE_CORE_WARNING_LOAD_ONCE;
      case CORE_WARNING_ALWAYS_TRUST:
         return MENU_ENUM_LABEL_VALUE_CORE_WARNING_ALWAYS_TRUST;
      default:
         break;
   }
   return MENU_ENUM_LABEL_VALUE_CORE_WARNING_CANCEL;
}

/* The Security Warning's text, built again only for another reason,
 * store line or language (whose strings are other pointers) */
static const char *menu_core_warning_text(void)
{
   static char text[MENU_LABEL_MAX_LENGTH];
   static const char *built_title = NULL;
   static const char *built_store = NULL;
   static int built_result        = -1;
   enum core_check_result result  = CORE_CHECK_ERROR;
   const char *title              = msg_hash_to_str(
         MENU_ENUM_LABEL_VALUE_CORE_WARNING);
   const char *store              = NULL;
   size_t _len                    = 0;
   core_warning_pending(NULL, &result);
   if (core_trust_runtime_newer() || core_trust_runtime_unreadable())
      store = msg_hash_to_str(core_trust_runtime_newer()
            ? MSG_CORE_WARNING_STORE_NEWER
            : MSG_CORE_WARNING_STORE_UNREADABLE);
   if (     (int)result == built_result
         && title == built_title
         && store == built_store)
      return text;
   built_result = (int)result;
   built_title  = title;
   built_store  = store;
   strlcpy_append(text, sizeof(text), &_len, title);
   strlcpy_append(text, sizeof(text), &_len, "\n");
   strlcpy_append(text, sizeof(text), &_len,
         msg_hash_to_str(core_warning_reason(result)));
   if (store)
   {
      strlcpy_append(text, sizeof(text), &_len, "\n\n");
      strlcpy_append(text, sizeof(text), &_len, store);
   }
   strlcpy_append(text, sizeof(text), &_len, "\n\n");
   strlcpy_append(text, sizeof(text), &_len,
         msg_hash_to_str(MSG_CORE_WARNING_FULL_ACCESS));
   strlcpy_append(text, sizeof(text), &_len, "\n\n");
   strlcpy_append(text, sizeof(text), &_len,
         msg_hash_to_str(MSG_CORE_WARNING_TURN_OFF));
   return text;
}

static void menu_core_warning_raise(struct menu_state *menu_st)
{
   enum core_warning_choice choices[CORE_WARNING_CHOICES_MAX];
   unsigned labels[CORE_WARNING_CHOICES_MAX];
   unsigned n = core_warning_choices(choices);
   unsigned i;
   for (i = 0; i < n; i++)
      labels[i] = menu_core_warning_label(choices[i]);
   menu_dialog_buttons_set(menu_st, labels, n);
   menu_st->dialog_st.heading = true;
   menu_core_warning_shown = core_warning_serial();
   /* It can come up mid-hold: what is down now waits to be let go */
   menu_event_starts_afresh = true;
   input_driver_hold_held_input();
}

/* Brings the box in line with the request pending; true when it went up */
static bool menu_core_warning_sync(struct menu_state *menu_st)
{
   menu_dialog_t *d = &menu_st->dialog_st;
   if (!core_warning_pending(NULL, NULL))
   {
      /* Answered away from the box, or at deinit */
      if (d->button_count)
      {
         if (menu_st->driver_data)
            menu_dialog_confirm_clear(menu_st);
         else
            d->button_count = 0;
      }
      menu_core_warning_shown = 0;
      return false;
   }
   /* It waits for what the user is already answering: an open Cancel/OK
    * confirm, the command its OK left for this frame, an entry capture
    * or the on-screen keyboard. A driver that shows nothing never gets
    * the box. */
   if (     !menu_st->driver_data
         || !menu_core_warning_can_open()
         || (d->confirm_cmd && !d->button_count)
         || d->pending_cmd != CMD_EVENT_NONE
         || input_entry_capture_running()
         || (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY))
      return false;
   menu_core_warning_raise(menu_st);
   return true;
}

static void menu_core_warning_press(struct menu_state *menu_st, int idx)
{
   static const char *const names[] = {
      "Cancel", "Install and Trust", "Load Once", "Always Trust" };
   enum core_warning_choice choices[CORE_WARNING_CHOICES_MAX];
   unsigned n;
   /* The box shows a request a newer push already cancelled: show the
    * newer one and choose nothing */
   if (menu_core_warning_shown != core_warning_serial())
   {
      menu_core_warning_sync(menu_st);
      return;
   }
   n = core_warning_choices(choices);
   if (idx < 0 || idx >= (int)n)
      idx = 0;
   RARCH_LOG("[Core] Security Warning answered: %s.\n", names[choices[idx]]);
   /* Down first: the callback may raise another box */
   menu_dialog_confirm_clear(menu_st);
   menu_core_warning_shown = 0;
   core_warning_choose(choices[idx]);
}

void menu_core_warning_open(void)
{
   /* Before the menu driver exists it waits for the first menu frame */
   if (     !(menu_driver_state.flags & MENU_ST_FLAG_ALIVE)
         && menu_driver_state.driver_data)
      retroarch_menu_running();
}

bool menu_core_warning_user_only(void)
{
   return core_warning_pending(NULL, NULL)
      || menu_driver_state.dialog_st.confirm_cmd
         == CMD_EVENT_CORE_SIGNATURE_CHECK_OFF;
}

bool menu_core_warning_iterate(struct menu_state *menu_st)
{
   unsigned serial = core_warning_serial();
   /* Up for the request pending, or nothing pending and nothing up */
   if (     menu_core_warning_shown == serial
         && (!serial || menu_st->dialog_st.button_count))
      return false;
   return menu_core_warning_sync(menu_st);
}
#endif

static void menu_dialog_press(struct menu_state *menu_st, int idx)
{
#ifdef HAVE_CORE_SIGNATURES
   menu_core_warning_press(menu_st, idx);
#else
   (void)idx;
   menu_dialog_confirm_clear(menu_st);
#endif
}
