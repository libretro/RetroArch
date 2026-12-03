/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Evan Manning
 *
 *  PIX16: a low-resolution, 16-bit console styled menu driver.
 *
 *  Draws into a native 320x240 (4:3) or 480x270 (16:9) software
 *  framebuffer with an 8x8 bitmap font, so it is pixel-exact on 15 kHz
 *  CRTs driven by CRT Emudriver / CRT SwitchRes. Boots straight into
 *  the playlist ("systems") list.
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
#include <ctype.h>
#include <limits.h>
#include <time.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <string/stdstring.h>
#include "../menu_rows.h"
#include <compat/intrinsics.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_inline.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <file/config_file.h>
#include <lists/dir_list.h>
#include <retro_dirent.h>
#include <compat/strcasestr.h>
#include <streams/file_stream.h>
#include <sys/stat.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../menu_driver.h"
#include "menu_core_platform.h"
#include "menu_core_aliases.h"
#include "../menu_input.h"
#include "../menu_media_controls.h"
#include "../menu_media_browser.h"
#include "../menu_dirwalk.h"
#include "../../gfx/font_driver.h"
#include "../../gfx/gfx_animation.h"
#include "../../gfx/gfx_display.h"
#include "../../msg_hash_lbl_str.h"
#include "../../configuration.h"
#include "../../input/input_osk.h"
#include "../../runloop.h"
#include "../../retroarch.h"
#include "../../defaults.h"
#include "../../playlist.h"
#include "../../core_info.h"
#include "../../paths.h"
#include "../../version.h"
#include "../../msg_hash.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"
#include <features/features_cpu.h>
#include <memory/mem_stats.h>
#include "../../manual_content_scan.h"
#include "../../tasks/tasks_internal.h"
#include "../../tasks/task_image_art_path.h"
#include "../menu_cbs.h"
#ifdef HAVE_NETWORKING
#include "../../core_updater_list.h"
#endif

#ifdef HAVE_AUDIOMIXER
#include "../../audio/audio_driver.h"
#endif

#include "../../gfx/bitmapfont.h"
#include "pix16_font.h"
#ifdef HAVE_LANGEXTRA
#include "rgui_bitmapfont.h"
#endif

/* ------------------------------------------------------------------
 * Layout (native framebuffer pixels)
 * ------------------------------------------------------------------ */

/* Framebuffer: 320x240 for 4:3; 480x270 for 16:9 (an exact 4x of
 * 1080p) with the Widescreen Layout setting when the picture is wide */
#define PIX16_WIDE_W          480
#ifdef RARCH_MOBILE
/* Mobile extends one axis at a time. Reserve the larger portrait area,
 * not a rectangle combining the longest edges of both orientations. */
#define PIX16_FB_PIXELS       (320 * 768)
#else
#define PIX16_FB_PIXELS       (PIX16_WIDE_W * 270)
#endif
static int pix16_fb_w      = 320;
static int pix16_fb_h      = 240;
/* The grid is justified: rows are full except the last, whose tiles
 * stretch to the full width, so a page never leaves a hole. */
static int pix16_grid_cols = 4;    /* tiles in a full row */
static int pix16_grid_rows = 3;
static int pix16_grid_last = 4;    /* tiles in the last row */
static int pix16_grid_w    = 296;  /* width of the grid area */
static int pix16_full_w    = 71;   /* width of a tile in a full row */
static int pix16_last_w    = 71;   /* width of a tile in the last row */
static int pix16_tile_h    = 54;
static int pix16_icon_h    = 40;
static int pix16_row_stride= 56;
static int pix16_tile_gap  = 4;
#define PIX16_FB_WIDTH        pix16_fb_w
#define PIX16_FB_HEIGHT       pix16_fb_h
#ifdef RARCH_MOBILE
#define PIX16_GRID_DY         0
#define PIX16_ROW_H           (PIX16_FB_HEIGHT > PIX16_FB_WIDTH ? 28 : 20)
#define PIX16_J_ROW_H         PIX16_ROW_H
#define PIX16_TILE_MAX_ROWS   6
#else
#define PIX16_GRID_DY         ((PIX16_FB_HEIGHT - 240) / 2)
#define PIX16_ROW_H           15
#define PIX16_J_ROW_H         14
#define PIX16_TILE_MAX_ROWS   3
#endif
#define PIX16_SAFE            12   /* overscan margin */
#define PIX16_BAR_H           18   /* tab bar / title bar */
#define PIX16_GAP             6
#define PIX16_DESC_H          24
#define PIX16_FOOTER_H        10
#define PIX16_SHADOW          2
/* The systems grid is laid out for the number of systems: filled in by
 * pix16_grid_layout() so the tiles fill the grid area. */
#define PIX16_GRID_COLS       pix16_grid_cols
#define PIX16_GRID_ROWS       pix16_grid_rows
#define PIX16_TILE_H          pix16_tile_h
#define PIX16_TILE_GAP_X      pix16_tile_gap
#define PIX16_ROW_STRIDE      pix16_row_stride
#define PIX16_ICON_H          pix16_icon_h
/* width of the tile at (row, col): the last row is justified */
#define PIX16_TILE_W_AT(r)    (((r) == PIX16_GRID_ROWS - 1) \
      ? pix16_last_w : pix16_full_w)
/* Native art size: the dot-art icons are scaled from this box, so they
 * grow with the tile (1:1 at the standard tile size). */
#define PIX16_ART_W           64
#define PIX16_ART_H           40
/* Inside a tile: the name sits clear of the bottom edge, and the icon
 * box stops a little above it, so neither one touches the frame. */
#define PIX16_LABEL_PAD       4    /* clear space under the name */
#define PIX16_LABEL_GAP       2    /* clear space above the name */

#define PIX16_QUICK_W         176
#define PIX16_TICKER_SPACER   "   "
#define PIX16_MSG_MAX         1024
#define PIX16_SLOT_NONE       (-2)  /* no save state */

/* ------------------------------------------------------------------
 * Palette (ARGB8888, converted to the platform format at init)
 * ------------------------------------------------------------------ */

enum pix16_color_id
{
   PIX16_C_BG_A = 0,
   PIX16_C_BG_B,
   PIX16_C_PANEL,
   PIX16_C_SHADOW,
   PIX16_C_TEXT,
   PIX16_C_TEXT_DIM,
   PIX16_C_VALUE,
   PIX16_C_LAVENDER,
   PIX16_C_YELLOW,
   PIX16_C_RED,
   PIX16_C_GREEN,
   PIX16_C_BLUE,
   PIX16_C_DARK_TEXT,
   PIX16_C_PAPER,
   PIX16_C_SCRIM,
   /* JRPG theme */
   PIX16_C_J_BG,
   PIX16_C_J_EDGE,
   PIX16_C_J_BORDER,
   PIX16_C_J_BORDER_LO,
   PIX16_C_J_TEXT,
   PIX16_C_J_SHADOW,
   PIX16_C_J_DIM,
   PIX16_C_J_VALUE,
   PIX16_C_J_GOLD,
   PIX16_C_J_GLOVE_SHADE,
   PIX16_C_LAST
};

static const uint32_t pix16_palette_argb[PIX16_C_LAST] = {
   0xFF1D1640, /* BG_A      */
   0xFF231A4C, /* BG_B      */
   0xFF2A1F5C, /* PANEL     */
   0xFF0D0A24, /* SHADOW    */
   0xFFF0F0F0, /* TEXT      (no pure white: avoids CRT bloom) */
   0xFFE0DBFF, /* TEXT_DIM  */
   0xFFA99FF0, /* VALUE     */
   0xFF8A7FD1, /* LAVENDER  */
   0xFFF0C419, /* YELLOW    */
   0xFFD83A3A, /* RED       (softened: pure red smears on a tube) */
   0xFF22B35A, /* GREEN     */
   0xFF3A5CE0, /* BLUE      */
   0xFF1D1640, /* DARK_TEXT */
   0xFFF0F0F0, /* PAPER     */
   0xB00D0A24, /* SCRIM     (darkens running content behind quick menu) */
   0xFF05050C, /* J_BG         */
   0xFF0A0A16, /* J_EDGE       outer outline of a window */
   0xFFDCDCE8, /* J_BORDER     bright bevel */
   0xFF8088A8, /* J_BORDER_LO  inner bevel line */
   0xFFF0F0F0, /* J_TEXT       */
   0xFF0A0A18, /* J_SHADOW     text drop shadow */
   0xFF8C94B4, /* J_DIM        unselected tabs / disabled */
   0xFFA8D4FF, /* J_VALUE      setting values */
   0xFFF4D060, /* J_GOLD       headings */
   0xFFA4A8C0  /* J_GLOVE_SHADE */
};

/* JRPG window gradient, top -> bottom */
#define PIX16_J_WIN_TOP 0xFF3454BC
#define PIX16_J_WIN_BOT 0xFF0C1450

/* ------------------------------------------------------------------
 * Tabs
 * ------------------------------------------------------------------ */

enum pix16_tab
{
   PIX16_TAB_MAIN = 0,
   PIX16_TAB_SETUP,
   PIX16_TAB_LISTS,
#ifdef HAVE_NETWORKING
   PIX16_TAB_NET,
#endif
   PIX16_TAB_COUNT
};

typedef struct
{
   uint32_t color;
   uint32_t fg;
   enum msg_hash_enums name;
} pix16_tab_info_t;

/* A window or tile drawn this frame, for the open/close transitions */
#define PIX16_MAX_RECTS 48
enum { PIX16_RECT_WIN = 0, PIX16_RECT_TILE };
typedef struct
{
   int16_t x, y, w, h;
   uint8_t kind;
} pix16_rect_t;

#define PIX16_TR_CLOSE_MS 120   /* old windows shrink shut   */
#define PIX16_TR_OPEN_MS  180   /* new windows grow open     */
#define PIX16_POP_MS      120   /* popup windows open/close  */

static const pix16_tab_info_t pix16_tabs[PIX16_TAB_COUNT] = {
   { 0xFFD83A3A, 0xFFF0F0F0, MSG_PIX16_TAB_MAIN  },
   { 0xFFF0C419, 0xFF1D1640, MSG_PIX16_TAB_SETUP },
   { 0xFF22B35A, 0xFF10123A, MSG_PIX16_TAB_LISTS },
#ifdef HAVE_NETWORKING
   { 0xFF3A5CE0, 0xFFF0F0F0, MSG_PIX16_TAB_NET   },
#endif
};

/* ------------------------------------------------------------------
 * Known systems: playlist name -> short name, title, colour
 * (anything not listed falls back to the part after the last " - ")
 * ------------------------------------------------------------------ */

typedef struct
{
   const char *playlist;
   const char *short_name;   /* grid label, 8 characters max */
   const char *title;        /* game list title bar */
   uint32_t color;
   uint32_t fg;
} pix16_system_t;

/* Known systems, in grid order: arcade first, then by maker; within a
 * maker consoles first, then handhelds; each oldest to newest */
static const pix16_system_t pix16_systems[] = {
   /* Arcade (shown as one ARCADE tile) */
   { "FBNeo - Arcade Games",                           "ARCADE",   "FBNeo Arcade",         0xFFF08A2A, 0xFF1D1640 },
   { "MAME",                                           "MAME",     "MAME",                 0xFFF08A2A, 0xFF1D1640 },
   { "Capcom - CP System I",                           "CPS-1",    "Capcom CPS-1",         0xFFF08A2A, 0xFF1D1640 },
   { "Capcom - CP System II",                          "CPS-2",    "Capcom CPS-2",         0xFFF08A2A, 0xFF1D1640 },
   { "Capcom - CP System III",                         "CPS-3",    "Capcom CPS-3",         0xFFF08A2A, 0xFF1D1640 },
   /* Nintendo consoles */
   { "Nintendo - Nintendo Entertainment System",       "NES",      "NES",                  0xFFD83A3A, 0xFFF0F0F0 },
   { "Nintendo - Family Computer Disk System",         "FDS",      "Famicom Disk System",  0xFFD83A3A, 0xFFF0F0F0 },
   { "Nintendo - Super Nintendo Entertainment System", "SNES",     "Super Nintendo",       0xFF7B4FD8, 0xFFF0F0F0 },
   { "Nintendo - Satellaview",                         "BS-X",     "Satellaview",          0xFF7B4FD8, 0xFFF0F0F0 },
   { "Nintendo - Nintendo 64",                         "N64",      "Nintendo 64",          0xFFF0C419, 0xFF1D1640 },
   /* Nintendo handhelds */
   { "Nintendo - Game Boy",                            "GAME BOY", "Game Boy",             0xFF22B35A, 0xFF10123A },
   { "Nintendo - Virtual Boy",                         "V-BOY",    "Virtual Boy",          0xFFD83A3A, 0xFFF0F0F0 },
   { "Nintendo - Game Boy Color",                      "GB COLOR", "Game Boy Color",       0xFF1FB0B0, 0xFF10123A },
   { "Nintendo - Game Boy Advance",                    "GBA",      "Game Boy Advance",     0xFFE0589A, 0xFF1D1640 },
   /* Sega consoles */
   { "Sega - Master System - Mark III",                "MASTER",   "Master System",        0xFF3A5CE0, 0xFFF0F0F0 },
   { "Sega - Mega Drive - Genesis",                    "GENESIS",  "Sega Genesis",         0xFF3A5CE0, 0xFFF0F0F0 },
   { "Sega - Mega-CD - Sega CD",                       "SEGA CD",  "Sega CD",              0xFF3A5CE0, 0xFFF0F0F0 },
   { "Sega - 32X",                                     "32X",      "Sega 32X",             0xFF3A5CE0, 0xFFF0F0F0 },
   { "Sega - Saturn",                                  "SATURN",   "Sega Saturn",          0xFF5A6A80, 0xFFF0F0F0 },
   { "Sega - Dreamcast",                               "DCAST",    "Dreamcast",            0xFFF08A2A, 0xFF1D1640 },
   /* Sega handhelds */
   { "Sega - Game Gear",                               "GAMEGEAR", "Game Gear",            0xFF1FB0B0, 0xFF10123A },
   /* Sony */
   { "Sony - PlayStation",                             "PS1",      "PlayStation",          0xFF1FB0B0, 0xFF10123A },
   /* NEC */
   { "NEC - PC Engine - TurboGrafx 16",                "PCE",      "PC Engine",            0xFFF08A2A, 0xFF1D1640 },
   { "NEC - PC Engine CD - TurboGrafx-CD",             "PCE CD",   "PC Engine CD",         0xFFF08A2A, 0xFF1D1640 },
   { "NEC - PC-FX",                                    "PC-FX",    "PC-FX",                0xFFF08A2A, 0xFF1D1640 },
   /* SNK consoles */
   { "SNK - Neo Geo",                                  "NEO GEO",  "Neo Geo",              0xFFF0C419, 0xFF1D1640 },
   { "SNK - Neo Geo CD",                               "NEO CD",   "Neo Geo CD",           0xFFF0C419, 0xFF1D1640 },
   /* SNK handhelds */
   { "SNK - Neo Geo Pocket Color",                     "NGPC",     "Neo Geo Pocket Color", 0xFF22B35A, 0xFF10123A },
   /* Atari consoles */
   { "Atari - 2600",                                   "2600",     "Atari 2600",           0xFFD83A3A, 0xFFF0F0F0 },
   { "Atari - 7800",                                   "7800",     "Atari 7800",           0xFFD83A3A, 0xFFF0F0F0 },
   /* Atari handhelds */
   { "Atari - Lynx",                                   "LYNX",     "Atari Lynx",           0xFFF0C419, 0xFF1D1640 },
   /* Bandai handhelds */
   { "Bandai - WonderSwan",                            "WSWAN",    "WonderSwan",           0xFF3A5CE0, 0xFFF0F0F0 },
   { "Bandai - WonderSwan Color",                      "WSC",      "WonderSwan Color",     0xFF3A5CE0, 0xFFF0F0F0 },
   /* Others */
   { "Coleco - ColecoVision",                          "COLECO",   "ColecoVision",         0xFF5A6A80, 0xFFF0F0F0 },
   { "The 3DO Company - 3DO",                          "3DO",      "3DO",                  0xFFF0C419, 0xFF1D1640 },
   { NULL, NULL, NULL, 0, 0 }
};

/* Colours handed out to unknown playlists, by name hash */
static const uint32_t pix16_fallback_colors[][2] = {
   { 0xFFD83A3A, 0xFFF0F0F0 },
   { 0xFF7B4FD8, 0xFFF0F0F0 },
   { 0xFF3A5CE0, 0xFFF0F0F0 },
   { 0xFF22B35A, 0xFF10123A },
   { 0xFFE0589A, 0xFF1D1640 },
   { 0xFFF0C419, 0xFF1D1640 },
   { 0xFF1FB0B0, 0xFF10123A },
   { 0xFFF08A2A, 0xFF1D1640 }
};

/* ------------------------------------------------------------------
 * Driver state
 * ------------------------------------------------------------------ */

enum pix16_hit_kind
{
   PIX16_HIT_NONE, PIX16_HIT_ENTRY, PIX16_HIT_GEAR, PIX16_HIT_POWER, PIX16_HIT_ADD,
   PIX16_HIT_ORDER, PIX16_HIT_PAGE, PIX16_HIT_TAB, PIX16_HIT_BACK, PIX16_HIT_ARCADE,
   PIX16_HIT_MANAGE, PIX16_HIT_ORDER_ROW, PIX16_HIT_WIZARD,
   PIX16_HIT_GAME, PIX16_HIT_QUIT, PIX16_HIT_PAUSE,
   PIX16_HIT_ACTION, PIX16_HIT_OSK, PIX16_HIT_SCROLL
};
typedef struct pix16_hit
{
   size_t value;
   pix16_rect_t rect;
   enum pix16_hit_kind kind;
} pix16_hit_t;
#define PIX16_MAX_HITS 128

enum pix16_flags
{
   PIX16_FLAG_BOOT_PENDING  = (1 << 0),
   PIX16_FLAG_FORCE_REDRAW  = (1 << 1),
   PIX16_FLAG_SELECT_SYSTEM = (1 << 2),
   PIX16_FLAG_AUTO_RUN      = (1 << 3), /* A on a game: press "Run" for us */
   PIX16_FLAG_RETURN_GEAR   = (1 << 4), /* back from options: focus the gear */
   PIX16_FLAG_LISTS_CHANGED = (1 << 5)  /* a scan made/changed playlists */
};

#define PIX16_ART_BUCKETS 32
struct pix16_art
{
   bool custom;
   bool generated_logo;
   struct pix16_art *next;    /* the cache key follows this struct */
   uint16_t *px;              /* converted pixels followed by the mask */
   uint8_t *mask;             /* 0 transparent, 1 opaque, 2 opaque with glint */
   unsigned w, h;             /* 0 = no file */
};

/* How light (0..255 luma) a logo pixel must be for the title screen's
 * glint to cross it: the ring, frame and lettering, never the plate */
#define PIX16_SHINE_LUMA 170

/* "+" button: the Add System wizard */
enum pix16_wiz_step
{
   PIX16_WIZ_CORE = 0,
   PIX16_WIZ_SYSTEM,
   PIX16_WIZ_PLACE,
   PIX16_WIZ_SOURCE,
   PIX16_WIZ_BROWSE,
   PIX16_WIZ_DAT,
   PIX16_WIZ_BIOS,
   PIX16_WIZ_CONFIRM
};

/* what a row of the wizard does when chosen */
enum pix16_wiz_row
{
   PIX16_WR_INFO = 0,         /* text only, the cursor skips it */
   PIX16_WR_CORE,
   PIX16_WR_DOWNLOAD,
   PIX16_WR_SYS,
   PIX16_WR_OTHER,
   PIX16_WR_HOME,
   PIX16_WR_ARCADE,
   PIX16_WR_HOST,
   PIX16_WR_SRC_DIR,
   PIX16_WR_SRC_ONE,
   PIX16_WR_USE_DIR,
   PIX16_WR_UP,
   PIX16_WR_DIR,
   PIX16_WR_FILE,
   PIX16_WR_NO_DAT,
   PIX16_WR_PICK_DAT,
   PIX16_WR_CONTINUE,
   PIX16_WR_RECHECK,
   PIX16_WR_ADD
};

enum { PIX16_BROWSE_DIR = 0, PIX16_BROWSE_GAME, PIX16_BROWSE_DAT };

#define PIX16_WIZ_HIST 16
#define PIX16_PICK_ROWS 9
#define PIX16_WIZ_ROWS ((size_t)((PIX16_FB_HEIGHT - 52 - 70) / 14))

struct pix16_icon_name
{
   const char *stem;
};

struct pix16_icon_list
{
   char *stems;
   struct retro_array_size stems_size;
   struct pix16_icon_name *sorted;
   size_t count;
};

struct pix16_wiz_item
{
   uint32_t label;
   uint32_t value;
   int kind;
};

typedef struct
{
   struct pix16_wiz_item *rows;
   struct retro_array_size rows_size;
   char *row_text;
   struct retro_array_size row_text_size;
   dir_list_iter_t *walk;     /* folder being read, a slice per frame */
   size_t walk_start, walk_count, walk_files;
   size_t sel, top;
   int hist[PIX16_WIZ_HIST];          /* steps to go back to */
   int hist_n;
   int step;                          /* PIX16_WIZ_* */
   int source;                        /* 0 = folder, 1 = one game */
   int browse_for;                    /* PIX16_BROWSE_* */
   char core_path[PATH_MAX_LENGTH];
   char core_name[NAME_MAX_LENGTH];
   char system[NAME_MAX_LENGTH];
   char place[NAME_MAX_LENGTH];       /* "" home, "ARCADE", or a playlist */
   char place_title[NAME_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];         /* folder shown ("" = drives) */
   char pick[PATH_MAX_LENGTH];        /* the games folder, or the game */
   char dat[PATH_MAX_LENGTH];         /* arcade name file, or "" */
   char hint[PATH_MAX_LENGTH];        /* folder to put the cursor on */
   bool open;
   bool resume;                       /* reopen after the core downloader */
} pix16_wiz_t;

typedef struct pix16_media_view
{
   uintptr_t texture;
   unsigned dims;
   uint8_t flags;
   bool active, available, missing, missing_image, retained_picture;
   bool editor_mouse;
   unsigned editor_pointer;
   pix16_rect_t preview;
   unsigned preview_dims, aspect;
   char title[NAME_MAX_LENGTH];
} pix16_media_view_t;

typedef struct
{
   unsigned index; /* list size is bounded by INT_MAX */
   int rank;
   unsigned char state; /* 0 tile, 1 merged away, 2 hidden */
   char label[40];
} pix16_order_slot_t;

#define PIX16_TICK_SLOTS 12   /* the About screen ticks up to 14 cells */

typedef struct
{
   /* long labels: still for a second, then they scroll left */
   struct { retro_time_t t0, seen; uint32_t key; } tick[PIX16_TICK_SLOTS];
   retro_time_t grid_start;
   retro_time_t glove_start;
   retro_time_t qm_status_time;
   retro_time_t slide_t0;
   retro_time_t tr_t0;
   retro_time_t pop_t0;
   retro_time_t popc_t0;
   retro_time_t boot_t0;      /* 0 = not started yet */
   retro_time_t logo_t0;
   retro_time_t boot_go_t0;   /* button pressed on the logo: flash, then go */

   menu_media_controls_t media;
   menu_tile_icon_set_t browser_icons;
   gfx_thumbnail_t media_image, media_secondary, previous_picture;
   font_data_t *media_font;
   retro_atomic_int_t media_resources_tried;
   bool media_threaded;
   pix16_media_view_t media_views[3], media_view;
   retro_atomic_int_t media_states[3];
   unsigned media_dims;
   size_t media_bytes; /* selected poster metadata across fullscreen playback */
   bool media_active, media_reopen, media_blank, media_wait_image;
   bool tiles_active;
   struct pix16_preview *preview;
   size_t preview_checked;
   bool preview_available;
   char media_title[NAME_MAX_LENGTH];
   uint16_t *fb;              /* private frame or current drawing loan */
   size_t fb_stride;          /* pixels, including any driver padding */
   int fb_x, fb_y;            /* logical origin of the drawing surface */
   bool frame_published;      /* private frame is not the displayed one */
   uint16_t *slide_old;       /* the tab being left */
   uint16_t *upload;          /* packed view when it is narrower; the
                               * launch effects' output */
   uint16_t (*conv)(uint32_t argb);
   uint32_t win_top, win_bot; /* themed JRPG window gradient (ARGB) */
   uint32_t sel_top, sel_bot; /* themed selected-window gradient (ARGB) */
   uint16_t bg_dark, bg_light; /* themed dither of the background */
   unsigned palette;          /* PIX16_PALETTE_* */
   unsigned transition;       /* PIX16_TRANSITION_* */
   unsigned background;       /* PIX16_BACKGROUND_* */
   menu_grid_palette_t grid_palette;
   uint16_t bg_ramp[8];       /* bg_dark .. bg_light .. near white */
   struct pix16_art *arts[PIX16_ART_BUCKETS];
   uint32_t *art_scratch; /* shared by procedural misses in one render */
   size_t *grid_map;          /* systems grid: display order -> list index */
   size_t grid_count;
   size_t grid_cap;
   size_t *sub_idx;           /* playlists inside another tile */
   size_t *sub_host;
   size_t sub_count;
   size_t *arcade_idx;        /* arcade playlists behind one ARCADE tile */
   size_t arcade_count;
   dir_list_iter_t *cnt_walk; /* the boot game count, a slice per frame */
   RFILE *cnt_fp;
   char *cnt_buf;
   size_t cnt_prefix;
   size_t cnt_tail;
   struct menu_row_view entry;
   char action_label[MENU_LABEL_MAX_LENGTH];
   char help_text[MENU_LABEL_MAX_LENGTH];
   char row_title[MENU_LABEL_MAX_LENGTH];
   struct menu_row_text row_fields;
   pix16_wiz_t wiz;           /* the Add System wizard */
   pix16_hit_t hits[PIX16_MAX_HITS];
   size_t hit_count;
   size_t scroll_count, scroll_rows, scroll_offset, scroll_depth;
   size_t scroll_origin, scroll_origin_count;
   int scroll_origin_y;
   enum pix16_hit_kind track_kind, scroll_target;
   int scroll_top, scroll_track, scroll_thumb_y, scroll_thumb_h, scroll_grab;
   bool scroll_drag, scroll_swallow, scroll_pan, wheel_list;
   bool press_active;
#ifdef RARCH_MOBILE
   unsigned press_dims;
#endif
   enum pix16_hit_kind press_kind;
   size_t press_value;
   uint32_t pointer_pos;
   enum menu_pointer_type pointer_type, press_type;
   int pointer_x, pointer_y;
   bool mouse_cursor;
   pix16_rect_t empty_rect;  /* the no systems window, for clicks */
   bool empty_show;           /* the window is on screen now */

   /* list index of History / Favorites, or (size_t)-1 when hidden */
   size_t top_idx[2];
   size_t picker_host;        /* tile whose picker is open */
   size_t arcade_begin;       /* first visible row in the picker */
   size_t arcade_rep;         /* list index standing in for the group */
   size_t pce_cart, pce_cd;   /* PC Engine playlists, or PIX16_TOP_NONE */
   size_t arcade_sel;         /* row in the picker */
   size_t game_menu_idx;      /* list index of the game */
   size_t grid_page;
   size_t grid_pages;
   size_t auto_run_depth;

   uint32_t grid_ctx;
   uint32_t glove_ctx;
   uint32_t scr_key;
   unsigned flags;
   unsigned buttons;          /* MENU_BUTTONS_* */
   menu_button_state_t guide;
   unsigned game_menu_sel;    /* 0 = RUN, 1 = LOAD SAVE */
   unsigned theme;            /* PIX16_THEME_* */
   unsigned launch_state;     /* PIX16_LAUNCH_* */
   retro_time_t swirl_t0;     /* start of the battle-swirl launch effect */
   unsigned launch_kind;      /* PIX16_TRANSITION_* resolved for this launch */
   bool swirl_active;         /* the launch effect is playing */
   retro_time_t handover_t0;  /* swirl done: hold the screen until the game */
   bool handover;
   bool fmt_565;              /* framebuffer format is RGB565, not xxxx4444 */
   unsigned qm_sel;           /* PIX16_QM_* */
   unsigned quit_sel;         /* 0 = YES, 1 = NO */
   int sys_glove_x, sys_glove_y;
   int game_menu_slot;        /* newest save state slot, -1 auto, -2 none */
   int pending_slot;          /* slot to load when "Run" is pressed for us */
   int grid_from_px, grid_to_px;
   int clip_x0, clip_y0, clip_x1, clip_y1; /* exclusive right/bottom */
   int glove_from_x, glove_from_y, glove_to_x, glove_to_y;
   int qm_slot;               /* newest save state, PIX16_SLOT_NONE if none */
   /* part of the framebuffer sent to the screen: all of it, except in a
    * game whose CRT mode has fewer lines/columns than the menu */
   int view_x, view_y, view_w, view_h;
   int slide_dir;             /* +1: new tab comes in from the right */
   int prev_tab;
   int rec_n;
   int last_n;
   int tr_old_n;
   int pop_prev;
   int boot_phase;            /* 0 = BIOS, 1 = logo */
   int boot_systems, boot_games;

   /* window open/close transitions (JRPG theme) */
   pix16_rect_t rects[3][PIX16_MAX_RECTS];
   pix16_rect_t *rec, *last, *tr_old;
   pix16_rect_t pop_rect;     /* popup windows (pickers, RUN window) */
   pix16_rect_t popc_rect;
   uint16_t colors[PIX16_C_LAST];
   uint16_t tab_color[PIX16_TAB_COUNT];
   uint16_t tab_fg[PIX16_TAB_COUNT];

   char msg[PIX16_MSG_MAX];
   char title[NAME_MAX_LENGTH];
   char system_title[NAME_MAX_LENGTH];
   const char *shown_title; /* borrows title or system_title */
   char qm_status[128];       /* "STATE SAVED", shown for a moment */

   bool sys_glove_on;
   bool gear_focus;           /* the options gear (not a list entry) */
   bool power_focus;          /* the power button, top left (ditto) */
   bool add_focus;            /* the + (Add System) button */
   bool order_focus;          /* the order (arrange) button */
   bool sel_cut;              /* the selected row did not fit */
   bool arcade_open;          /* picker window showing (ARCADE or PCE) */
   bool order_open;           /* system order window showing */
   bool mg_open;              /* actions window for one system */
   bool mg_pick;              /* choosing a system to merge into */
   bool mg_icon;              /* the picker is choosing an icon */
   struct pix16_icon_list *mg_icons; /* sorted stems while MORE is open */
   size_t mg_begin;            /* first visible picker row */
   int mg_sel;                /* highlighted row */
   size_t mg_n;               /* rows in the merge picker */
   char mg_name[NAME_MAX_LENGTH];   /* system the actions apply to */
   char mg_member[NAME_MAX_LENGTH]; /* its playlist name */

   int order_sel;             /* highlighted row */
   size_t order_n, order_begin; /* rows and first visible row */
   size_t order_cap;
   unsigned *order_row;        /* display row -> stable slot, after order_slots */
   pix16_order_slot_t *order_slots;
   bool picker_pce;           /* ...and it is the PC Engine one */
   bool from_gear;            /* options were opened with the gear */
   bool game_menu_open;       /* RUN / LOAD SAVE window for a game */
   bool grid_valid;
   bool glove_valid;
   bool text_shadow;          /* draw 1px drop shadow under text */
   bool text_upper;           /* draw text in capitals (pix16_cp_upper) */
   bool qm_full;              /* Start pressed: RetroArch's full Quick Menu */
   bool qm_slot_valid;
   bool quit_confirm;         /* "Are you sure you want to quit?" showing */
   bool confirm_exit;         /* ...it is the EXIT (close RetroArch) one */
   bool opt_back;             /* options screen: glove is on the BACK button */
   bool slide_active;
   bool launch_fx_in_upload;  /* this frame's launch effect is in upload */
   bool prev_opt;
   bool rec_on;
   bool scr_key_valid;
   bool tr_active;
   bool popc_active;
   bool boot_enabled;         /* the Boot Screen setting */
   bool start_enabled;        /* the Start Screen setting */
   bool wide_cfg;             /* resolved layout before game viewport fitting */
   bool reduced_motion;       /* the Reduced Motion setting */
   bool boot_active;
   bool boot_counted;
   bool cnt_done;
   uint8_t preview_family; /* Auto preview family plus one, zero if absent */
   bool touch_guide;
#ifdef HAVE_LANGEXTRA
   bitmapfont_lut_t *sheet[7];  /* PIX16_SHEET_*, loaded on first use */
   uint8_t sheet_tried;
   uint8_t sheet_6x10;        /* sheets loaded from the 6x10 set, one bit each */
#endif
   uint8_t font8x8[95][PIX16_GLYPH_H];
} pix16_t;

/* Characters past ASCII: accented Latin that decomposes is drawn as
 * pix16's own letter plus a mark; the rest comes from RGUI's bitmap
 * fonts (assets/rgui/font), the 6x10 sheets for Latin, Greek and
 * Cyrillic and the 10x10 ones for kana, CJK and Hangul, which are 12
 * pixels wide. A sheet is read the first time one of its characters is
 * drawn; with no sheet the character is '?'. */
enum pix16_sheet
{
   PIX16_SHEET_LATIN1 = 0, /* U+0080..00FF, 6x10 */
   PIX16_SHEET_LATINX,     /* U+0100..024F, 6x10 */
   PIX16_SHEET_GREEK,      /* U+0370..03FF, 6x10 */
   PIX16_SHEET_CYRILLIC,   /* U+0400..052F 6x10, or U+0400..045F 10x10 */
   PIX16_SHEET_KANA,       /* U+3000..30FF, 10x10 */
   PIX16_SHEET_HAN,        /* U+4E00..9FFF, 10x10 */
   PIX16_SHEET_HANGUL,     /* U+AC00..D7A3, 10x10 */
   PIX16_SHEET_NONE
};

/* pix16 strings with an existing RetroArch string of the same meaning.
 * Until a language translates the pix16 one, the translated RetroArch
 * one is shown in its place, styled like the pix16 one. */
static const struct
{
   enum msg_hash_enums id, alt;
} pix16_borrow[] = {
   { MSG_PIX16_GUIDE_OK,           MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK },
   { MSG_PIX16_GUIDE_BACK,         MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK },
   { MSG_PIX16_GUIDE_PLAY,         MENU_ENUM_LABEL_VALUE_RUN },
   { MSG_PIX16_GUIDE_RESUME,       MENU_ENUM_LABEL_VALUE_RESUME_CONTENT },
   { MSG_PIX16_GUIDE_OPTIONS,      MENU_ENUM_LABEL_VALUE_SETTINGS_TAB },
   { MSG_PIX16_GUIDE_EXIT,         MENU_ENUM_LABEL_VALUE_QUIT_RETROARCH },
   { MSG_PIX16_TAB_MAIN,           MENU_ENUM_LABEL_VALUE_MAIN_MENU },
   { MSG_PIX16_TAB_SETUP,          MENU_ENUM_LABEL_VALUE_SETTINGS_TAB },
   { MSG_PIX16_TAB_LISTS,          MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB },
   { MSG_PIX16_TAB_NET,            MENU_ENUM_LABEL_VALUE_NETPLAY_TAB },
   { MSG_PIX16_TAB_BACK,           MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK },
   { MSG_PIX16_HISTORY,            MENU_ENUM_LABEL_VALUE_HISTORY_TAB },
   { MSG_PIX16_FAVORITES,          MENU_ENUM_LABEL_VALUE_FAVORITES_TAB },
   { MSG_PIX16_YES,                MENU_ENUM_LABEL_VALUE_YES },
   { MSG_PIX16_NO,                 MENU_ENUM_LABEL_VALUE_NO },
   { MSG_PIX16_ON,                 MENU_ENUM_LABEL_VALUE_ON },
   { MSG_PIX16_OFF,                MENU_ENUM_LABEL_VALUE_OFF },
   { MSG_PIX16_AUTO,               MENU_ENUM_LABEL_VALUE_AUTO },
   { MSG_PIX16_NONE,               MENU_ENUM_LABEL_VALUE_NONE },
   { MSG_PIX16_RESUME_GAME,        MENU_ENUM_LABEL_VALUE_RESUME_CONTENT },
   { MSG_PIX16_QUIT_GAME,          MENU_ENUM_LABEL_VALUE_CLOSE_CONTENT },
   { MSG_PIX16_SAVE_STATE,         MENU_ENUM_LABEL_VALUE_SAVE_STATE },
   { MSG_PIX16_LOAD_STATE,         MENU_ENUM_LABEL_VALUE_LOAD_STATE },
   { MSG_PIX16_RUN,                MENU_ENUM_LABEL_VALUE_RUN },
   { MSG_PIX16_PAUSED,             MSG_PAUSED },
   { MSG_PIX16_ABOUT,              MENU_ENUM_LABEL_VALUE_INFORMATION },
   { MSG_PIX16_ABOUT_VIDEO_DRIVER, MENU_ENUM_LABEL_VALUE_VIDEO_DRIVER },
   { MSG_PIX16_ABOUT_AUDIO_DRIVER, MENU_ENUM_LABEL_VALUE_AUDIO_DRIVER },
   { MSG_PIX16_ABOUT_INPUT_DRIVER, MENU_ENUM_LABEL_VALUE_INPUT_DRIVER },
   { MSG_PIX16_INFO_TITLE,         MENU_ENUM_LABEL_VALUE_SYSTEM_INFORMATION },
   { MSG_PIX16_INFO_VIDEO,         MENU_ENUM_LABEL_VALUE_VIDEO_DRIVER },
   { MSG_PIX16_INFO_AUDIO,         MENU_ENUM_LABEL_VALUE_AUDIO_DRIVER },
   { MSG_PIX16_INFO_INPUT,         MENU_ENUM_LABEL_VALUE_INPUT_DRIVER },
   { MSG_PIX16_BIOS_VIDEO,         MENU_ENUM_LABEL_VALUE_VIDEO_DRIVER },
   { MSG_PIX16_NO_ITEMS,           MENU_ENUM_LABEL_VALUE_NO_ITEMS },
   { MSG_PIX16_NO_PLAYLISTS,       MENU_ENUM_LABEL_VALUE_NO_PLAYLISTS },
   { MSG_PIX16_MG_RENAME,          MENU_ENUM_LABEL_VALUE_RENAME_ENTRY },
   { MSG_PIX16_WIZ_DOWNLOAD,       MENU_ENUM_LABEL_VALUE_DOWNLOAD_CORE },
};
static char pix16_borrow_text[sizeof(pix16_borrow) / sizeof(pix16_borrow[0])][96];
static unsigned pix16_borrow_lang[sizeof(pix16_borrow) / sizeof(pix16_borrow[0])];

/* Accented Latin as pix16's own letter plus up to two marks, so
 * capitals keep their full height (the 6x10 sheets squash them) */
enum pix16_mark
{
   PIX16_MARK_NONE = 0,
   PIX16_MARK_GRAVE,
   PIX16_MARK_ACUTE,
   PIX16_MARK_CIRCUMFLEX,
   PIX16_MARK_TILDE,
   PIX16_MARK_MACRON,
   PIX16_MARK_BREVE,
   PIX16_MARK_DOT,
   PIX16_MARK_DIAERESIS,
   PIX16_MARK_RING,
   PIX16_MARK_DOUBLE_ACUTE,
   PIX16_MARK_CARON,
   PIX16_MARK_HOOK,
   PIX16_MARK_HORN,
   PIX16_MARK_CEDILLA,
   PIX16_MARK_OGONEK,
   PIX16_MARK_COMMA,
   PIX16_MARK_DOT_BELOW,
   PIX16_MARK_COUNT
};

/* row count, then rows, bit 0 = leftmost pixel; marks from CEDILLA on
 * go below the letter, and the horn is drawn on its own */
static const uint8_t pix16_marks[PIX16_MARK_COUNT - 1][4] = {
   { 2, 0x0C, 0x18, 0x00 }, /* U+0300 */
   { 2, 0x30, 0x18, 0x00 }, /* U+0301 */
   { 2, 0x18, 0x24, 0x00 }, /* U+0302 */
   { 2, 0x6E, 0x3B, 0x00 }, /* U+0303 */
   { 1, 0x3E, 0x00, 0x00 }, /* U+0304 */
   { 2, 0x22, 0x1C, 0x00 }, /* U+0306 */
   { 2, 0x18, 0x18, 0x00 }, /* U+0307 */
   { 2, 0x36, 0x36, 0x00 }, /* U+0308 */
   { 3, 0x18, 0x24, 0x18 }, /* U+030A */
   { 2, 0x48, 0x24, 0x00 }, /* U+030B */
   { 2, 0x24, 0x18, 0x00 }, /* U+030C */
   { 3, 0x1C, 0x20, 0x18 }, /* U+0309 */
   { 0, 0x00, 0x00, 0x00 }, /* U+031B */
   { 2, 0x18, 0x0C, 0x00 }, /* U+0327 */
   { 2, 0x30, 0x60, 0x00 }, /* U+0328 */
   { 2, 0x18, 0x0C, 0x00 }, /* U+0326 */
   { 2, 0x18, 0x18, 0x00 }, /* U+0323 */
};

/* an acute, grave or hook beside a circumflex or breve, the way
 * Vietnamese sets them, rather than stacked on top */
static const uint8_t pix16_marks_side[3][2] = {
   { 0xC0, 0x60 }, /* acute */
   { 0x60, 0xC0 }, /* grave */
   { 0xE0, 0xC0 }  /* hook */
};

/* U+00C0..024F: base letter and marks, or 0 */
static const char pix16_latin_base[] =
   "AAAAAA CEEEEIIII NOOOOO  UUUUY  aaaaaa ceeeeiiii nooooo  uuuuy y"
   "AaAaAaCcCcCcCcDd  EeEeEeEeEeGgGgGgGgHh  IiIiIiIiI   JjKk LlLlLl "
   "   NnNnNn   OoOoOo  RrRrRrSsSsSsSsTtTt  UuUuUuUuUuUuWwYyYZzZzZz "
   "                                Oo             Uu               "
   "             AaIiOoUuUuUuUuUu AaAa    GgKkOoOo  j   Gg  NnAa    "
   "                        SsTt  Hh      AaEeOoOoOoOoYy            "
   "                ";
static const uint8_t pix16_latin_marks[][2] = {
   { 1, 0},{ 2, 0},{ 3, 0},{ 4, 0},{ 8, 0},{ 9, 0},{ 0, 0},{14, 0}, /* U+00C0 */
   { 1, 0},{ 2, 0},{ 3, 0},{ 8, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 8, 0}, /* U+00C8 */
   { 0, 0},{ 4, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 4, 0},{ 8, 0},{ 0, 0}, /* U+00D0 */
   { 0, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 8, 0},{ 2, 0},{ 0, 0},{ 0, 0}, /* U+00D8 */
   { 1, 0},{ 2, 0},{ 3, 0},{ 4, 0},{ 8, 0},{ 9, 0},{ 0, 0},{14, 0}, /* U+00E0 */
   { 1, 0},{ 2, 0},{ 3, 0},{ 8, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 8, 0}, /* U+00E8 */
   { 0, 0},{ 4, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 4, 0},{ 8, 0},{ 0, 0}, /* U+00F0 */
   { 0, 0},{ 1, 0},{ 2, 0},{ 3, 0},{ 8, 0},{ 2, 0},{ 0, 0},{ 8, 0}, /* U+00F8 */
   { 5, 0},{ 5, 0},{ 6, 0},{ 6, 0},{15, 0},{15, 0},{ 2, 0},{ 2, 0}, /* U+0100 */
   { 3, 0},{ 3, 0},{ 7, 0},{ 7, 0},{11, 0},{11, 0},{11, 0},{11, 0}, /* U+0108 */
   { 0, 0},{ 0, 0},{ 5, 0},{ 5, 0},{ 6, 0},{ 6, 0},{ 7, 0},{ 7, 0}, /* U+0110 */
   {15, 0},{15, 0},{11, 0},{11, 0},{ 3, 0},{ 3, 0},{ 6, 0},{ 6, 0}, /* U+0118 */
   { 7, 0},{ 7, 0},{14, 0},{14, 0},{ 3, 0},{ 3, 0},{ 0, 0},{ 0, 0}, /* U+0120 */
   { 4, 0},{ 4, 0},{ 5, 0},{ 5, 0},{ 6, 0},{ 6, 0},{15, 0},{15, 0}, /* U+0128 */
   { 7, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 3, 0},{ 3, 0},{14, 0},{14, 0}, /* U+0130 */
   { 0, 0},{ 2, 0},{ 2, 0},{14, 0},{14, 0},{11, 0},{11, 0},{ 0, 0}, /* U+0138 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 2, 0},{ 2, 0},{14, 0},{14, 0},{11, 0}, /* U+0140 */
   {11, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 5, 0},{ 5, 0},{ 6, 0},{ 6, 0}, /* U+0148 */
   {10, 0},{10, 0},{ 0, 0},{ 0, 0},{ 2, 0},{ 2, 0},{14, 0},{14, 0}, /* U+0150 */
   {11, 0},{11, 0},{ 2, 0},{ 2, 0},{ 3, 0},{ 3, 0},{14, 0},{14, 0}, /* U+0158 */
   {11, 0},{11, 0},{14, 0},{14, 0},{11, 0},{11, 0},{ 0, 0},{ 0, 0}, /* U+0160 */
   { 4, 0},{ 4, 0},{ 5, 0},{ 5, 0},{ 6, 0},{ 6, 0},{ 9, 0},{ 9, 0}, /* U+0168 */
   {10, 0},{10, 0},{15, 0},{15, 0},{ 3, 0},{ 3, 0},{ 3, 0},{ 3, 0}, /* U+0170 */
   { 8, 0},{ 2, 0},{ 2, 0},{ 7, 0},{ 7, 0},{11, 0},{11, 0},{ 0, 0}, /* U+0178 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0180 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0188 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0190 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0198 */
   {13, 0},{13, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+01A0 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{13, 0}, /* U+01A8 */
   {13, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+01B0 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+01B8 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+01C0 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{11, 0},{11, 0},{11, 0}, /* U+01C8 */
   {11, 0},{11, 0},{11, 0},{11, 0},{11, 0},{ 8, 5},{ 8, 5},{ 8, 2}, /* U+01D0 */
   { 8, 2},{ 8,11},{ 8,11},{ 8, 1},{ 8, 1},{ 0, 0},{ 8, 5},{ 8, 5}, /* U+01D8 */
   { 7, 5},{ 7, 5},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{11, 0},{11, 0}, /* U+01E0 */
   {11, 0},{11, 0},{15, 0},{15, 0},{15, 5},{15, 5},{ 0, 0},{ 0, 0}, /* U+01E8 */
   {11, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 2, 0},{ 2, 0},{ 0, 0},{ 0, 0}, /* U+01F0 */
   { 1, 0},{ 1, 0},{ 9, 2},{ 9, 2},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+01F8 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0200 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0208 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0210 */
   {16, 0},{16, 0},{16, 0},{16, 0},{ 0, 0},{ 0, 0},{11, 0},{11, 0}, /* U+0218 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 7, 0},{ 7, 0}, /* U+0220 */
   {14, 0},{14, 0},{ 8, 5},{ 8, 5},{ 4, 5},{ 4, 5},{ 7, 0},{ 7, 0}, /* U+0228 */
   { 7, 5},{ 7, 5},{ 5, 0},{ 5, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0230 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0238 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0}, /* U+0240 */
   { 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0},{ 0, 0} /* U+0248 */
};
/* U+1EA0..1EF9: base letter and marks, or 0 */
static const char pix16_viet_base[] =
   "AaAaAaAaAaAaAaAaAaAaAaAaEeEeEeEeEeEeEeEeIiIiOoOoOoOoOoOoOoOoOoOo"
   "OoOoUuUuUuUuUuUuUuYyYyYyYy";
static const uint8_t pix16_viet_marks[][2] = {
   {17, 0},{17, 0},{12, 0},{12, 0},{ 3, 2},{ 3, 2},{ 3, 1},{ 3, 1}, /* U+1EA0 */
   { 3,12},{ 3,12},{ 3, 4},{ 3, 4},{17, 3},{17, 3},{ 6, 2},{ 6, 2}, /* U+1EA8 */
   { 6, 1},{ 6, 1},{ 6,12},{ 6,12},{ 6, 4},{ 6, 4},{17, 6},{17, 6}, /* U+1EB0 */
   {17, 0},{17, 0},{12, 0},{12, 0},{ 4, 0},{ 4, 0},{ 3, 2},{ 3, 2}, /* U+1EB8 */
   { 3, 1},{ 3, 1},{ 3,12},{ 3,12},{ 3, 4},{ 3, 4},{17, 3},{17, 3}, /* U+1EC0 */
   {12, 0},{12, 0},{17, 0},{17, 0},{17, 0},{17, 0},{12, 0},{12, 0}, /* U+1EC8 */
   { 3, 2},{ 3, 2},{ 3, 1},{ 3, 1},{ 3,12},{ 3,12},{ 3, 4},{ 3, 4}, /* U+1ED0 */
   {17, 3},{17, 3},{13, 2},{13, 2},{13, 1},{13, 1},{13,12},{13,12}, /* U+1ED8 */
   {13, 4},{13, 4},{13,17},{13,17},{17, 0},{17, 0},{12, 0},{12, 0}, /* U+1EE0 */
   {13, 2},{13, 2},{13, 1},{13, 1},{13,12},{13,12},{13, 4},{13, 4}, /* U+1EE8 */
   {13,17},{13,17},{ 1, 0},{ 1, 0},{17, 0},{17, 0},{12, 0},{12, 0}, /* U+1EF0 */
   { 4, 0},{ 4, 0} /* U+1EF8 */
};

enum pix16_sfx
{
   PIX16_SFX_UP = 0,
   PIX16_SFX_DOWN,
   PIX16_SFX_OK,
   PIX16_SFX_BACK
};
static void pix16_sfx(enum pix16_sfx which);

enum pix16_qm_row
{
   PIX16_QM_RESUME = 0,
   PIX16_QM_QUIT,
   PIX16_QM_SAVE,
   PIX16_QM_LOAD,
   PIX16_QM_SHADERS,          /* last: left out when there are none */
   PIX16_QM_ROWS
};

/* Tracks a game started with A, to come back to its list */
enum pix16_launch
{
   PIX16_LAUNCH_NONE = 0,
   PIX16_LAUNCH_STARTING,     /* "Run" pressed, content not up yet */
   PIX16_LAUNCH_RUNNING       /* content seen running */
};

enum pix16_theme
{
   PIX16_THEME_JRPG = 0,
   PIX16_THEME_CLASSIC
};

/* Button guide along the bottom */
static int pix16_draw_guide(pix16_t *pix, int x, int right, int y, bool jrpg);

/* ------------------------------------------------------------------
 * Pixel format conversion (same targets RGUI uses)
 * ------------------------------------------------------------------ */

static uint16_t pix16_argb_to_rgba4444(uint32_t c)
{
   return (uint16_t)((((c >> 20) & 0xF) << 12) | (((c >> 12) & 0xF) << 8)
         | (((c >> 4) & 0xF) << 4) | ((c >> 28) & 0xF));
}

static uint16_t pix16_argb_to_argb4444(uint32_t c)
{
   return (uint16_t)((((c >> 28) & 0xF) << 12) | (((c >> 20) & 0xF) << 8)
         | (((c >> 12) & 0xF) << 4) | ((c >> 4) & 0xF));
}

static uint16_t pix16_argb_to_bgra4444(uint32_t c)
{
   return (uint16_t)((((c >> 4) & 0xF) << 12) | (((c >> 12) & 0xF) << 8)
         | (((c >> 20) & 0xF) << 4) | ((c >> 28) & 0xF));
}

static uint16_t pix16_argb_to_abgr4444(uint32_t c)
{
   return (uint16_t)((((c >> 28) & 0xF) << 12) | (((c >> 4) & 0xF) << 8)
         | (((c >> 12) & 0xF) << 4) | ((c >> 20) & 0xF));
}

static uint16_t pix16_argb_to_rgb565(uint32_t c)
{
   unsigned a = (c >> 24) & 0xFF;
   unsigned r = (c >> 16) & 0xFF;
   unsigned g = (c >> 8)  & 0xFF;
   unsigned b =  c        & 0xFF;
   /* No alpha channel: pre-darken translucent colours */
   r = (r * a) / 255;
   g = (g * a) / 255;
   b = (b * a) / 255;
   return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void pix16_select_pixel_format(pix16_t *pix)
{
   const char *ident = video_driver_get_ident();

   pix->conv    = pix16_argb_to_rgba4444;
   pix->fmt_565 = false;

   if (string_is_empty(ident))
      return;

   if (     string_is_equal(ident, "d3d8")
         || string_is_equal(ident, "d3d9_hlsl")
         || string_is_equal(ident, "d3d9_cg")
         || string_is_equal(ident, "rsx"))
      pix->conv = pix16_argb_to_argb4444;
   else if (string_is_equal(ident, "d3d10")
         || string_is_equal(ident, "d3d11")
         || string_is_equal(ident, "d3d12")
         || string_is_equal(ident, "metal"))
      pix->conv = pix16_argb_to_bgra4444;
   else if (string_is_equal(ident, "psp1"))
      pix->conv = pix16_argb_to_abgr4444;
   else if (string_is_equal(ident, "sdl_dingux")
         || string_is_equal(ident, "sdl_rs90"))
   {
      pix->conv    = pix16_argb_to_rgb565;
      pix->fmt_565 = true;
   }
}

typedef struct
{
   uint32_t bg_a, bg_b, panel, shadow, j_bg, j_edge, win_top, win_bot;
   uint32_t gold, accent, bg_dark, bg_light, sel_top, sel_bot;
} pix16_palette_t;

static const pix16_palette_t pix16_palettes[PIX16_PALETTE_LAST] = {
   /* 16-bit: the stock colours, already in pix16_palette_argb */
   { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0xFF060A20, 0xFF16205C, 0xFF86A4F6, 0xFF4060D0 },
   /* Amber CRT */
   { 0xFF1A1206, 0xFF241A08, 0xFF2E210B, 0xFF0C0904, 0xFF0A0703,
     0xFF1A1206, 0xFF6B4A12, 0xFF241505, 0xFFF0B030, 0xFFF0D8A0,
     0xFF0C0802, 0xFF2A1E08, 0xFFF0C070, 0xFF8A5A10 },
   /* Game Boy */
   { 0xFF0F1B0F, 0xFF16260F, 0xFF1E3315, 0xFF0A1006, 0xFF0A1208,
     0xFF121C0D, 0xFF4E7B34, 0xFF1E3315, 0xFF9BBC0F, 0xFFC6DE8C,
     0xFF0A1206, 0xFF1E3315, 0xFFC6DE8C, 0xFF5E8A34 },
   /* Ice */
   { 0xFF0A1620, 0xFF0E1E2C, 0xFF142838, 0xFF060C14, 0xFF050A10,
     0xFF0C1A26, 0xFF2A6FA8, 0xFF0E2A44, 0xFFC8ECFF, 0xFFA8D4FF,
     0xFF050A12, 0xFF14283C, 0xFFD8F4FF, 0xFF3A7AB0 },
   /* Vaporwave */
   { 0xFF1A0A2A, 0xFF26123E, 0xFF341A52, 0xFF100520, 0xFF100520,
     0xFF2A1042, 0xFFA02AA8, 0xFF3A0A5A, 0xFF6EF0FF, 0xFFFF9AE8,
     0xFF0E0418, 0xFF2A0E44, 0xFF9AE8FF, 0xFF7A1A9A },
   /* Sunset */
   { 0xFF1E0E12, 0xFF2E1418, 0xFF3A1A1E, 0xFF120608, 0xFF120608,
     0xFF2A0E10, 0xFFC0502A, 0xFF4A1408, 0xFFF2B060, 0xFFFFD0A0,
     0xFF120608, 0xFF3A1410, 0xFFFFD890, 0xFFA04010 },
   /* Mono */
   { 0xFF141414, 0xFF1E1E1E, 0xFF262626, 0xFF0C0C0C, 0xFF0C0C0C,
     0xFF1A1A1A, 0xFF8A8A8A, 0xFF2A2A2A, 0xFFF0F0F0, 0xFFD0D0D0,
     0xFF0A0A0A, 0xFF2A2A2A, 0xFFFFFFFF, 0xFF909090 },
   /* Crimson */
   { 0xFF1A0A0C, 0xFF261014, 0xFF321418, 0xFF0E0507, 0xFF0E0507,
     0xFF240A0E, 0xFFA02830, 0xFF3A0A10, 0xFFF2A0A0, 0xFFFFB0B0,
     0xFF0E0508, 0xFF2E0C12, 0xFFFF8A8A, 0xFFA02030 },
   /* Cobalt */
   { 0xFF0A1224, 0xFF101C38, 0xFF16243F, 0xFF060A16, 0xFF080E1C,
     0xFF14203A, 0xFF24509E, 0xFF0C1C40, 0xFFF0C870, 0xFFA8CEFF,
     0xFF060C18, 0xFF1A2E56, 0xFF86B4F0, 0xFF2A4E92 },
   /* Forest */
   { 0xFF08160C, 0xFF0E2012, 0xFF142A1A, 0xFF040C06, 0xFF07120A,
     0xFF12241A, 0xFF2E7038, 0xFF0A2814, 0xFFE8D478, 0xFFA8E0A8,
     0xFF050E07, 0xFF1E4026, 0xFF90D898, 0xFF2E6836 },
   /* Plum */
   { 0xFF150A1E, 0xFF1E0E2A, 0xFF2A1438, 0xFF0A0410, 0xFF120818,
     0xFF22102E, 0xFF7030A0, 0xFF2A0C40, 0xFFF0B870, 0xFFE0A8FF,
     0xFF0C0512, 0xFF341A4C, 0xFFC890F0, 0xFF7030A0 },
   /* Sakura */
   { 0xFF1A0C14, 0xFF24121C, 0xFF341A26, 0xFF0E060A, 0xFF180A12,
     0xFF2C1420, 0xFFA04870, 0xFF3A1428, 0xFFFFD8B8, 0xFFFFB8D8,
     0xFF12060E, 0xFF502436, 0xFFFFC0DC, 0xFFA04870 },
   /* Ocean */
   { 0xFF20207A, 0xFF2A2A8E, 0xFF3838A8, 0xFF10104A, 0xFF24247E,
     0xFF4646C0, 0xFF6060D8, 0xFF2A2A82, 0xFFF0E488, 0xFFD0D0FF,
     0xFF1A1A6E, 0xFF4A4AC4, 0xFF8A8AE8, 0xFF4040A8 },
   /* Copper */
   { 0xFF1C1208, 0xFF26180C, 0xFF321E10, 0xFF0C0702, 0xFF180E06,
     0xFF2C1A0C, 0xFF90501E, 0xFF3C1C08, 0xFFF0C088, 0xFFFFD0A0,
     0xFF120A04, 0xFF402612, 0xFFC07838, 0xFF7A3E12 },
   /* Midnight */
   { 0xFF05050C, 0xFF090A14, 0xFF121220, 0xFF020204, 0xFF05050A,
     0xFF0E0E1A, 0xFF1C1C3E, 0xFF07070E, 0xFFE8C860, 0xFFB4C4E4,
     0xFF030306, 0xFF16162A, 0xFF7078A8, 0xFF1E2042 }
};

/* Rough perceived brightness, 0..25500 */
static unsigned pix16_lum(uint32_t c)
{
   return ((c >> 16) & 0xFF) * 30 + ((c >> 8) & 0xFF) * 59 + (c & 0xFF) * 11;
}

static uint32_t pix16_lighten(uint32_t c, unsigned f)
{
   unsigned r = (c >> 16) & 0xFF;
   unsigned g = (c >>  8) & 0xFF;
   unsigned b =  c        & 0xFF;
   r += (255 - r) * f / 255;
   g += (255 - g) * f / 255;
   b += (255 - b) * f / 255;
   return 0xFF000000u | (r << 16) | (g << 8) | b;
}

/* a..b by f/256, per channel; alpha opaque */
static uint32_t pix16_argb_mix(uint32_t a, uint32_t b, unsigned f)
{
   uint32_t r = 0xFF000000;
   unsigned i;
   for (i = 0; i < 24; i += 8)
   {
      int ca = (int)((a >> i) & 0xFF);
      int cb = (int)((b >> i) & 0xFF);
      r |= (uint32_t)(ca + (cb - ca) * (int)f / 256) << i;
   }
   return r;
}

static void pix16_prepare_colors(pix16_t *pix)
{
   uint32_t pal[PIX16_C_LAST];
   const pix16_palette_t *t = &pix16_palettes[pix->palette % PIX16_PALETTE_LAST];
   uint32_t bg_dk = 0xFF060A20;
   uint32_t bg_lt = 0xFF16205C;
   unsigned i;

   memcpy(pal, pix16_palette_argb, sizeof(pal));
   pix->win_top    = PIX16_J_WIN_TOP;
   pix->win_bot    = PIX16_J_WIN_BOT;
   pix->bg_dark    = pix->conv(0xFF060A20);
   pix->bg_light   = pix->conv(0xFF16205C);
   pix->sel_top    = 0xFF86A4F6;
   pix->sel_bot    = 0xFF4060D0;

   if (pix->palette)
   {
      pal[PIX16_C_BG_A]    = t->bg_a;
      pal[PIX16_C_BG_B]    = t->bg_b;
      pal[PIX16_C_PANEL]   = t->panel;
      pal[PIX16_C_SHADOW]  = t->shadow;
      pal[PIX16_C_J_BG]    = t->j_bg;
      pal[PIX16_C_J_EDGE]  = t->j_edge;
      pal[PIX16_C_J_GOLD]  = t->gold;
      pal[PIX16_C_J_VALUE] = t->accent;
      pix->win_top         = t->win_top;
      pix->win_bot         = t->win_bot;
      pix->sel_top         = t->sel_top;
      pix->sel_bot         = t->sel_bot;
      pix->bg_dark         = pix->conv(t->bg_dark);
      pix->bg_light        = pix->conv(t->bg_light);
      bg_dk                = t->bg_dark;
      bg_lt                = t->bg_light;
   }

   for (i = 0; i < 6; i++)
      pix->bg_ramp[i] = pix->conv(pix16_argb_mix(bg_dk, bg_lt, i * 256 / 5));
   pix->bg_ramp[6] = pix->conv(pix16_argb_mix(bg_lt, 0xFFFFFFFF, 90));
   pix->bg_ramp[7] = pix->conv(pix16_argb_mix(bg_lt, 0xFFFFFFFF, 190));

   /* pale themes can put the heading at the window's brightness: lift
    * it until the two separate */
   {
      unsigned lg = pix16_lum(pal[PIX16_C_J_GOLD]);
      unsigned lb = pix16_lum(pix->win_top);
      unsigned d  = lg > lb ? lg - lb : lb - lg;
      if (d < 4500)
         pal[PIX16_C_J_GOLD] = pix16_lighten(pal[PIX16_C_J_GOLD],
               4500 - d > 120 ? 120 : 4500 - d);
   }

   for (i = 0; i < PIX16_C_LAST; i++)
      pix->colors[i] = pix->conv(pal[i]);
   pix->grid_palette.background = pal[PIX16_C_BG_A];
   pix->grid_palette.text       = pal[PIX16_C_TEXT];
   pix->grid_palette.accent     = pal[PIX16_C_J_GOLD];
   for (i = 0; i < PIX16_TAB_COUNT; i++)
   {
      pix->tab_color[i] = pix->conv(pix16_tabs[i].color);
      pix->tab_fg[i]    = pix->conv(pix16_tabs[i].fg);
   }
}

/* ------------------------------------------------------------------
 * Drawing primitives
 * ------------------------------------------------------------------ */

static void pix16_clip_reset(pix16_t *pix)
{
   pix->clip_x0 = pix->fb_x;
   pix->clip_y0 = pix->fb_y;
   pix->clip_x1 = PIX16_FB_WIDTH  - pix->fb_x;
   pix->clip_y1 = PIX16_FB_HEIGHT - pix->fb_y;
}

static void pix16_clip_set(pix16_t *pix, int x0, int y0, int x1, int y1)
{
   pix16_clip_reset(pix);
   if (x0 > pix->clip_x0) pix->clip_x0 = x0;
   if (y0 > pix->clip_y0) pix->clip_y0 = y0;
   if (x1 < pix->clip_x1) pix->clip_x1 = x1;
   if (y1 < pix->clip_y1) pix->clip_y1 = y1;
}

static void pix16_fill(pix16_t *pix, int x, int y, int w, int h,
      uint16_t color)
{
   int i, j;
   int x0 = x < pix->clip_x0 ? pix->clip_x0 : x;
   int y0 = y < pix->clip_y0 ? pix->clip_y0 : y;
   int x1 = x + w > pix->clip_x1 ? pix->clip_x1 : x + w;
   int y1 = y + h > pix->clip_y1 ? pix->clip_y1 : y + h;

   if (x0 >= x1)
      return;

   x0 -= pix->fb_x;
   x1 -= pix->fb_x;
   if (x1 - x0 == 2)
   {
      for (j = y0; j < y1; j++)
      {
         uint16_t *row = pix->fb + (size_t)(j - pix->fb_y) * pix->fb_stride
               + x0;
         row[0] = row[1] = color;
      }
      return;
   }

   for (j = y0; j < y1; j++)
   {
      uint16_t *row = pix->fb + (size_t)(j - pix->fb_y) * pix->fb_stride;
      for (i = x0; i < x1; i++)
         row[i] = color;
   }
}

/* Panel with a hard drop shadow, 16-bit style */
static void pix16_panel(pix16_t *pix, int x, int y, int w, int h,
      uint16_t color)
{
   uint16_t shadow = pix->colors[PIX16_C_SHADOW];

   /* Only the right and bottom edges survive the opaque panel. */
   if (w > PIX16_SHADOW && h > PIX16_SHADOW)
   {
      pix16_fill(pix, x + w, y + PIX16_SHADOW, PIX16_SHADOW, h, shadow);
      pix16_fill(pix, x + PIX16_SHADOW, y + h,
            w - PIX16_SHADOW, PIX16_SHADOW, shadow);
   }
   else
      pix16_fill(pix, x + PIX16_SHADOW, y + PIX16_SHADOW, w, h, shadow);
   pix16_fill(pix, x, y, w, h, color);
}

/* A shadow falls one row below its source. Walking top to bottom
 * lets the next foreground row cover it just as in two passes. */
static INLINE void pix16_glyph_native(pix16_t *pix, int x, int y,
      const uint8_t *bits, uint16_t color, bool shadow)
{
   size_t stride = pix->fb_stride;
   uint16_t *dst = pix->fb + (size_t)(y - pix->fb_y) * stride + (x - pix->fb_x);
   int gy, gx;
   for (gy = 0; gy < PIX16_GLYPH_H; gy++)
   {
      uint8_t line = bits[gy];
      if (!line)
         continue;
      for (gx = 0; gx < PIX16_GLYPH_W; gx++)
         if (line & (1 << gx))
         {
            uint16_t *pixel = dst + (size_t)gy * stride + gx;
            *pixel = color;
            if (shadow)
               pixel[stride + 1] = pix->colors[PIX16_C_J_SHADOW];
         }
   }
}

static void pix16_glyph_bits(pix16_t *pix, int x, int y,
      const uint8_t *bits, uint16_t color, int scale)
{
   int gx, gy;

   /* Clip a native-size cell once instead of clipping each lit pixel. */
   if (scale == 1 && x >= pix->clip_x0 && y >= pix->clip_y0
         && x + PIX16_GLYPH_W <= pix->clip_x1
         && y + PIX16_GLYPH_H <= pix->clip_y1)
   {
      pix16_glyph_native(pix, x, y, bits, color, false);
      return;
   }

   for (gy = 0; gy < PIX16_GLYPH_H; gy++)
   {
      uint8_t line = bits[gy];
      if (!line)
         continue;
      for (gx = 0; gx < PIX16_GLYPH_W; gx++)
         if (line & (1 << gx))
            pix16_fill(pix, x + gx * scale, y + gy * scale,
                  scale, scale, color);
   }
}

static INLINE void pix16_glyph(pix16_t *pix, int x, int y, unsigned char c,
      uint16_t color, int scale)
{
   if (c < 0x20 || c > 0x7E)
      c = '?';
   pix16_glyph_bits(pix, x, y, pix->font8x8[c - 0x20], color, scale);
}

static size_t pix16_checked_mark(pix16_t *pix, int right, size_t value_len,
      int y, uint16_t color)
{
   static const uint8_t tick[PIX16_GLYPH_H] = {0, 128, 192, 96, 51, 30, 12, 0};
   int x = right - (int)(value_len + 2) * PIX16_GLYPH_W;
   bool dropdown = menu_entry_is_dropdown(&pix->entry);
   pix16_glyph_bits(pix, x, y, dropdown ? tick : pix->font8x8['*' - 0x20],
         color, 1);
   return dropdown ? value_len + 2 : value_len;
}

static uint32_t pix16_utf8_next(const char **sp)
{
   const unsigned char *s = (const unsigned char*)*sp;
   uint32_t cp;
   int n, k;
   if (*s < 0x80)
   {
      *sp += 1;
      return *s;
   }
   if      ((*s & 0xE0) == 0xC0) { cp = *s & 0x1F; n = 1; }
   else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0F; n = 2; }
   else if ((*s & 0xF8) == 0xF0) { cp = *s & 0x07; n = 3; }
   else
   {
      *sp += 1;
      return '?';
   }
   for (k = 1; k <= n; k++)
   {
      if ((s[k] & 0xC0) != 0x80)
      {
         *sp += k;
         return '?';
      }
      cp = (cp << 6) | (s[k] & 0x3F);
   }
   *sp += n + 1;
   return cp;
}

#ifdef HAVE_LANGEXTRA
#include "pix16_thai.h"

static bool pix16_thai_mark(uint32_t cp)
{
   return cp == 0xE31 || (cp >= 0xE34 && cp <= 0xE3A)
         || (cp >= 0xE47 && cp <= 0xE4E);
}
#endif

/* Text is measured in 4-pixel units: two for a letter, three for
 * CJK, kana and Hangul (their 10-pixel glyphs plus a gap) */
#define PIX16_UNIT_W 4
/* With the extra ranges GCC duplicates the width tests in many text
 * loops at -O3. Keep one copy, as in the RGUI rendering helpers. */
#if defined(HAVE_LANGEXTRA) && !defined(__OPTIMIZE_SIZE__) && defined(__GNUC__)
#if __GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3)
__attribute__((noinline))
#endif
#endif
static int pix16_cp_units(uint32_t cp)
{
   if (cp < 0x80)
      return 2;   /* nearly every character drawn */
#ifdef HAVE_LANGEXTRA
   if (pix16_thai_mark(cp))
      return 0;
#endif
   if (     (cp >= 0x200B && cp <= 0x200F)
         || cp == 0x2060 || cp == 0xFEFF)
      return 0;   /* zero-width spaces and marks */
   if (     (cp >= 0x1100 && cp <= 0x115F)
         || (cp >= 0x2E80 && cp <= 0xA4CF)
         || (cp >= 0xAC00 && cp <= 0xD7A3)
         || (cp >= 0xF900 && cp <= 0xFAFF)
         || (cp >= 0xFE30 && cp <= 0xFE4F)
         || (cp >= 0xFF00 && cp <= 0xFF60)
         || (cp >= 0xFFE0 && cp <= 0xFFE6))
      return 3;
   return 2;
}

#ifdef HAVE_LANGEXTRA
static enum pix16_sheet pix16_cp_sheet(uint32_t cp)
{
   if (cp >= 0x80   && cp <= 0xFF)   return PIX16_SHEET_LATIN1;
   if (cp >= 0x100  && cp <= 0x24F)  return PIX16_SHEET_LATINX;
   if (cp >= 0x370  && cp <= 0x3FF)  return PIX16_SHEET_GREEK;
   if (cp >= 0x400  && cp <= 0x52F)  return PIX16_SHEET_CYRILLIC;
   if (cp >= 0x3000 && cp <= 0x30FF) return PIX16_SHEET_KANA;
   if (cp >= 0x4E00 && cp <= 0x9FFF) return PIX16_SHEET_HAN;
   if (cp >= 0xAC00 && cp <= 0xD7A3) return PIX16_SHEET_HANGUL;
   return PIX16_SHEET_NONE;
}

static bitmapfont_lut_t *pix16_sheet_get(pix16_t *pix, enum pix16_sheet sh)
{
   if (!(pix->sheet_tried & (1 << sh)))
   {
      /* the loaders pick a sheet by language */
      static const unsigned lang[PIX16_SHEET_NONE] = {
         RETRO_LANGUAGE_ENGLISH, RETRO_LANGUAGE_SPANISH,
         RETRO_LANGUAGE_GREEK, RETRO_LANGUAGE_RUSSIAN, RETRO_LANGUAGE_JAPANESE,
         RETRO_LANGUAGE_CHINESE_SIMPLIFIED, RETRO_LANGUAGE_KOREAN };
      pix->sheet_tried |= (uint8_t)(1 << sh);
      /* Cyrillic uses the generated 6x10 face. */
      if (sh <= PIX16_SHEET_CYRILLIC
            && (pix->sheet[sh] = bitmapfont_6x10_load(lang[sh])))
         pix->sheet_6x10 |= (uint8_t)(1 << sh);
      else if (sh > PIX16_SHEET_CYRILLIC)
         pix->sheet[sh] = bitmapfont_10x10_load(lang[sh]);
   }
   return pix->sheet[sh];
}

/* sheets for the menu language, read up front rather than mid-draw */
static void pix16_sheets_preload(pix16_t *pix)
{
   switch (*msg_hash_get_uint(MSG_HASH_USER_LANGUAGE))
   {
      case RETRO_LANGUAGE_ENGLISH:
         break;
      case RETRO_LANGUAGE_RUSSIAN:
      case RETRO_LANGUAGE_UKRAINIAN:
      case RETRO_LANGUAGE_BELARUSIAN:
         pix16_sheet_get(pix, PIX16_SHEET_CYRILLIC);
         break;
      case RETRO_LANGUAGE_GREEK:
         pix16_sheet_get(pix, PIX16_SHEET_GREEK);
         break;
      case RETRO_LANGUAGE_JAPANESE:
         pix16_sheet_get(pix, PIX16_SHEET_KANA);
         pix16_sheet_get(pix, PIX16_SHEET_HAN);
         break;
      case RETRO_LANGUAGE_CHINESE_SIMPLIFIED:
      case RETRO_LANGUAGE_CHINESE_TRADITIONAL:
         pix16_sheet_get(pix, PIX16_SHEET_HAN);
         pix16_sheet_get(pix, PIX16_SHEET_KANA);
         break;
      case RETRO_LANGUAGE_KOREAN:
         pix16_sheet_get(pix, PIX16_SHEET_HANGUL);
         break;
      default:
         pix16_sheet_get(pix, PIX16_SHEET_LATIN1);
         pix16_sheet_get(pix, PIX16_SHEET_LATINX);
         break;
   }
}

static void pix16_sheets_free(pix16_t *pix)
{
   int i;
   for (i = 0; i < PIX16_SHEET_NONE; i++)
   {
      if (pix->sheet[i])
         bitmapfont_free_lut(pix->sheet[i]);
      pix->sheet[i] = NULL;
   }
   pix->sheet_tried = 0;
   pix->sheet_6x10  = 0;
}
#endif

static void pix16_glyph_rows(pix16_t *pix, int x, int y, int top,
      const uint8_t *rows, int n, int shift, uint16_t color, int scale)
{
   int j, gx;
   for (j = 0; j < n; j++)
   {
      unsigned line = shift >= 0 ? (unsigned)rows[j] << shift
                                 : (unsigned)rows[j] >> -shift;
      for (gx = 0; line; gx++, line >>= 1)
         if (line & 1)
            pix16_fill(pix, x + gx * scale, y + (top + j) * scale,
                  scale, scale, color);
   }
}

/* Leftmost and rightmost columns with ink */
static void pix16_rows_span(const uint8_t *rows, int n, int *lo, int *hi)
{
   int j, gx;
   *lo = 8;
   *hi = -1;
   for (j = 0; j < n; j++)
      for (gx = 0; gx < 8; gx++)
         if (rows[j] & (1 << gx))
         {
            if (gx < *lo)
               *lo = gx;
            if (gx > *hi)
               *hi = gx;
         }
}

/* Accented Latin as pix16's letter plus its marks; false when cp has
 * no such form */
static bool pix16_latin_composed(pix16_t *pix, int x, int y, uint32_t cp,
      uint16_t color, int scale)
{
   const uint8_t *mk, *base;
   unsigned above[2];
   int lo, hi, top_ink, k, na = 0, first = 0;
   unsigned char c;
   bool ascender;

   if (cp >= 0xC0 && cp <= 0x24F)
   {
      c  = (unsigned char)pix16_latin_base[cp - 0xC0];
      mk = pix16_latin_marks[cp - 0xC0];
   }
   else if (cp >= 0x1EA0 && cp <= 0x1EF9)
   {
      c  = (unsigned char)pix16_viet_base[cp - 0x1EA0];
      mk = pix16_viet_marks[cp - 0x1EA0];
   }
   else
      return false;
   if (!mk[0])
      return false;

   for (k = 0; k < 2 && mk[k]; k++)
      if (mk[k] < PIX16_MARK_HORN)
         above[na++] = mk[k];
   /* the font's own rows; on i and j the mark replaces the dot, so
    * their top two rows are left off */
   base = pix->font8x8[c - 0x20];
   if ((c == 'i' || c == 'j') && na)
      first = 2;
   ascender = c >= 'a' && !first && (base[0] | base[1]);
   pix16_glyph_rows(pix, x, y, first, base + first, PIX16_GLYPH_H - first, 0,
         color, scale);
   pix16_rows_span(base + first, PIX16_GLYPH_H - first, &lo, &hi);
   for (top_ink = first; top_ink < PIX16_GLYPH_H - 1 && !base[top_ink]; top_ink++);

   for (k = 0; k < 2 && mk[k]; k++)
   {
      const uint8_t *m = pix16_marks[mk[k] - 1];
      int mlo, mhi;
      if (mk[k] == PIX16_MARK_HORN)
      {
         /* a stub at the top right: ơ ư */
         static const uint8_t stub[2] = { 0x01, 0x01 };
         pix16_glyph_rows(pix, x, y, top_ink - 1, stub, 2,
               hi + 1 < 7 ? hi + 1 : 7, color, scale);
      }
      else if (mk[k] > PIX16_MARK_HORN)
      {
         pix16_rows_span(m + 1, m[0], &mlo, &mhi);
         pix16_glyph_rows(pix, x, y, 7, m + 1, m[0],
               mk[k] == PIX16_MARK_OGONEK ? 0 : (lo + hi - mlo - mhi) / 2,
               color, scale);
      }
   }

   if (na == 1 && above[0] == PIX16_MARK_CARON && ascender)
   {
      /* ď ľ ť: an apostrophe beside the stem */
      static const uint8_t tick[2] = { 0x01, 0x01 };
      pix16_glyph_rows(pix, x, y, 0, tick, 2, hi + 2 < 7 ? hi + 2 : 7,
            color, scale);
   }
   else if (na)
   {
      const uint8_t *m = pix16_marks[above[0] - 1];
      int mlo, mhi, top, shift;
      int side = -1;
      bool stacked = false;
      if (na == 2 && (above[0] == PIX16_MARK_CIRCUMFLEX
               || above[0] == PIX16_MARK_BREVE))
         side = above[1] == PIX16_MARK_ACUTE ? 0
              : above[1] == PIX16_MARK_GRAVE ? 1
              : above[1] == PIX16_MARK_HOOK  ? 2 : -1;
      stacked = na == 2 && side < 0;
      pix16_rows_span(m + 1, m[0], &mlo, &mhi);
      shift = (lo + hi - mlo - mhi) / 2 - (side >= 0 ? 1 : 0);
      if (c < 'a' || ascender)
         /* over a capital one row clear, or touching when another
          * mark or a ring sits on top */
         top = -1 - m[0] - (above[0] == PIX16_MARK_RING || stacked ? 0 : 1);
      else
         top = 1 - m[0];
      pix16_glyph_rows(pix, x, y, top, m + 1, m[0], shift, color, scale);
      if (side >= 0)
         pix16_glyph_rows(pix, x, y, top - 1, pix16_marks_side[side], 2, 0,
               color, scale);
      else if (stacked)
      {
         const uint8_t *m2 = pix16_marks[above[1] - 1];
         pix16_rows_span(m2 + 1, m2[0], &mlo, &mhi);
         pix16_glyph_rows(pix, x, y, top - m2[0], m2 + 1, m2[0],
               (lo + hi - mlo - mhi) / 2, color, scale);
      }
   }
   return true;
}

/* An ASCII stand-in for typographic and full-width punctuation the
 * font sheets don't have, or 0 */
static unsigned char pix16_cp_ascii(uint32_t cp)
{
   if (cp >= 0xFF01 && cp <= 0xFF5E)
      return (unsigned char)(cp - 0xFEE0);
   switch (cp)
   {
      case 0x2018: case 0x2019: case 0x201A: case 0x201B:
      case 0x2032: case 0x02BC:
         return '\'';
      case 0x201C: case 0x201D: case 0x201E: case 0x201F:
      case 0x2033:
         return '"';
      case 0x2010: case 0x2011: case 0x2012: case 0x2013:
      case 0x2014: case 0x2015: case 0x2212:
         return '-';
      case 0x2264:
         return '<';
      case 0x2265:
         return '>';
      default:
         break;
   }
   return 0;
}

/* One character, units wide (pix16_cp_units) */
static void pix16_cp_glyph(pix16_t *pix, int x, int y, uint32_t cp,
      int units, uint16_t color, int scale)
{
#ifdef HAVE_LANGEXTRA
   enum pix16_sheet sh;
   bitmapfont_lut_t *f;
#endif
   if (cp < 0x80)
   {
      pix16_glyph(pix, x, y, (unsigned char)cp, color, scale);
      return;
   }
   if (units == 0)
      return;
   if (pix16_latin_composed(pix, x, y, cp, color, scale))
      return;
   if (cp == 0x2026)
   {
      /* an ellipsis in one cell */
      static const uint8_t dots[2] = { 0xDB, 0xDB };
      pix16_glyph_rows(pix, x, y, 5, dots, 2, 0, color, scale);
      return;
   }
   {
      unsigned char a = pix16_cp_ascii(cp);
      if (a)
      {
         pix16_glyph(pix, x + (units * PIX16_UNIT_W - PIX16_GLYPH_W) / 2 * scale,
               y, a, color, scale);
         return;
      }
   }
#ifdef HAVE_LANGEXTRA
   sh = pix16_cp_sheet(cp);
   if (     sh != PIX16_SHEET_NONE
         && (f = pix16_sheet_get(pix, sh))
         && cp >= f->glyph_min && cp <= f->glyph_max)
   {
      bool latin6      = (pix->sheet_6x10 >> sh) & 1;
      unsigned gh      = latin6 ? FONT_6X10_HEIGHT : FONT_10X10_HEIGHT;
      const uint16_t *rows = f->rows + (cp - f->glyph_min) * gh;
      /* onto pix16's baseline: the 6x10 sheets one row up, the 10x10
       * ones two (CJK one); the 10x10 Latin-width letters one column
       * left, CJK centred in its 12 pixels */
      int dx = latin6 ? 0 : units == 3 ? 1 : -1;
      int dy = latin6 ? -1 : units == 3 ? -1 : -2;
      /* bold where it stays legible: the 6x10 sheets and kana, not
       * the denser 10x10 Cyrillic, CJK or Hangul */
      bool bold = latin6 || sh == PIX16_SHEET_KANA;
      unsigned j;
      for (j = 0; j < gh; j++)
      {
         unsigned mask = rows[j];
         int i;
         /* one pixel wider, but never where it would close a
          * one-pixel gap (the insides of θ, Ж, m) */
         if (bold)
            mask |= (mask << 1) & ~(mask >> 1);
         for (i = 0; mask; i++, mask >>= 1)
            if (mask & 1)
               pix16_fill(pix, x + (dx + i) * scale,
                     y + (dy + (int)j) * scale, scale, scale, color);
      }
      return;
   }
#endif
   pix16_glyph(pix, x, y, '?', color, scale);
}

/* Capital of cp: ASCII, Latin-1, Latin Extended-A, Vietnamese, Greek
 * and Cyrillic; cp itself when it has none here. A capital is always
 * as wide as its letter and takes as many UTF-8 bytes */
static uint32_t pix16_cp_upper(uint32_t cp)
{
   uint32_t up = cp;
   if (cp >= 'a' && cp <= 'z')
      up = cp - 32;
   else if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)
      up = cp - 0x20;
   else if (cp == 0xFF)
      up = 0x178;
   else if (cp >= 0x100 && cp <= 0x17F && cp != 0x130 && cp != 0x131
         && cp != 0x138 && cp != 0x149 && cp != 0x17F)
   {
      /* pairs: even upper, odd lower; odd upper from U+0139 to 0148
       * and U+0179 to 017E */
      bool odd_upper = (cp >= 0x139 && cp <= 0x148)
                    || (cp >= 0x179 && cp <= 0x17E);
      if (odd_upper ? !(cp & 1) : (cp & 1))
         up = cp - 1;
   }
   /* Greek capitals drop the tonos */
   else if (cp >= 0x3B1 && cp <= 0x3C9 && cp != 0x3C2)
      up = cp - 0x20;
   else if (cp == 0x3C2)
      up = 0x3A3;
   else if (cp == 0x390)
      up = 0x3AA;
   else if (cp == 0x3B0)
      up = 0x3AB;
   else if (cp >= 0x3AC && cp <= 0x3CE)
   {
      static const uint16_t tonos[] = { 0x391, 0x395, 0x397, 0x399 };
      static const uint16_t tonos2[] = { 0x3AA, 0x3AB, 0x39F, 0x3A5, 0x3A9 };
      if (cp <= 0x3AF)
         up = tonos[cp - 0x3AC];
      else if (cp >= 0x3CA)
         up = tonos2[cp - 0x3CA];
   }
   else if (cp == 0x1A1 || cp == 0x1B0)
      up = cp - 1;   /* ơ ư */
   else if (cp >= 0x1EA0 && cp <= 0x1EF9 && (cp & 1))
      up = cp - 1;   /* Vietnamese: even upper, odd lower */
   else if (cp >= 0x430 && cp <= 0x44F)
      up = cp - 0x20;
   else if (cp >= 0x450 && cp <= 0x45F)
      up = cp - 0x50;
   /* Cyrillic Supplement pairs: odd lower, but even from U+04C1 */
   else if ((cp >= 0x461 && cp <= 0x481) || (cp >= 0x48B && cp <= 0x4BF)
         || (cp >= 0x4D1 && cp <= 0x52F))
   {
      if (cp & 1)
         up = cp - 1;
   }
   else if (cp >= 0x4C2 && cp <= 0x4CE && !(cp & 1))
      up = cp - 1;
   else if (cp == 0x4CF)
      up = 0x4C0;
   return up;
}

#ifdef HAVE_LANGEXTRA
/* In a normal cell the body occupies rows 1..6. Leave a blank row
 * before marks, and use a second tier for a tone above a vowel. */
static const char *pix16_thai_cluster(pix16_t *pix, int x, int y,
      uint32_t cp, const char *s, uint16_t color, int scale)
{
   const uint8_t *base = pix16_thai_rows[cp - 0xE01];
   bool upper = false;

   pix16_glyph_rows(pix, x, y, -1, base, 10, 1, color, scale);
   if (cp > 0xE2E)
      return s;
   while (*s)
   {
      const char *p = s;
      uint32_t mark = pix16_utf8_next(&p);
      int top;
      if (!pix16_thai_mark(mark))
         break;
      if (mark >= 0xE38 && mark <= 0xE3A)
         top = cp >= 0xE0D && cp <= 0xE10 ? 2 : 0;
      else
      {
         top = upper ? -4 : -2;
         upper = true;
      }
      /* Leave room for a tall right stem. */
      pix16_glyph_rows(pix, x, y, top, pix16_thai_rows[mark - 0xE01],
            10, top < 0 && base[1] ? 0 : 1, color, scale);
      s = p;
   }
   return s;
}
#endif

/* Draws what fits in max_chars columns of PIX16_GLYPH_W (0 =
 * unlimited); a character that would go past them is left off.
 * Returns the width drawn, unscaled. */
static int pix16_text(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, int scale, size_t max_chars)
{
   size_t n = 0, max_u = max_chars * 2;
   if (!s)
      return 0;
   while (*s)
   {
      const char *next = s;
      uint32_t cp      = pix16_utf8_next(&next);
      int units        = pix16_cp_units(cp);
      if (max_chars && n + (size_t)units > max_u)
         break;
      s = next;
#ifdef HAVE_LANGEXTRA
      if (cp >= 0xE01 && cp <= 0xE5B && (cp < 0xE3B || cp >= 0xE3F))
      {
         if (!units)
            continue; /* orphan mark at the start of a clipped string */
         /* Shadow the whole cluster first so a tone's shadow cannot
          * paint over the upper vowel. */
         if (pix->text_shadow)
            pix16_thai_cluster(pix, x + scale, y + scale, cp, s,
                  pix->colors[PIX16_C_J_SHADOW], scale);
         s = pix16_thai_cluster(pix, x, y, cp, s, color, scale);
         x += PIX16_GLYPH_W * scale;
         n += 2;
         continue;
      }
#endif
      /* a capital is as wide as its letter: widths need no change */
      if (pix->text_upper && cp >= 'a')
         cp = pix16_cp_upper(cp);
      if (cp != ' ')
      {
         if (pix->text_shadow && scale == 1 && cp >= 0x21 && cp <= 0x7e
               && x >= pix->clip_x0 && y >= pix->clip_y0
               && x + PIX16_GLYPH_W < pix->clip_x1
               && y + PIX16_GLYPH_H < pix->clip_y1)
            pix16_glyph_native(pix, x, y, pix->font8x8[cp - 0x20], color, true);
         else
         {
            if (pix->text_shadow)
               pix16_cp_glyph(pix, x + scale, y + scale, cp, units,
                     pix->colors[PIX16_C_J_SHADOW], scale);
            pix16_cp_glyph(pix, x, y, cp, units, color, scale);
         }
      }
      x += PIX16_UNIT_W * scale * units;
      n += (size_t)units;
   }
   return (int)n * PIX16_UNIT_W;
}

/* For a fit check, stop as soon as the next glyph exceeds the limit. */
static size_t pix16_measure_units(const char *s, size_t limit)
{
   size_t n = 0;
   if (!s)
      return 0;
   while (*s && n <= limit)
      n += (size_t)pix16_cp_units(pix16_utf8_next(&s));
   return n;
}

static size_t pix16_units(const char *s)
{
   return pix16_measure_units(s, (size_t)-1);
}

/* Width of a string in pixels, unscaled */
static int pix16_text_w(const char *s)
{
   return (int)pix16_units(s) * PIX16_UNIT_W;
}

/* Columns of PIX16_GLYPH_W a string needs, rounded up */
static size_t pix16_strlen_glyphs(const char *s)
{
   return (pix16_units(s) + 1) / 2;
}

/* Width of s once cut to cols columns */
static int pix16_text_w_max(const char *s, size_t cols)
{
   int w = (int)pix16_measure_units(s, cols * 2) * PIX16_UNIT_W;
   return w < (int)cols * PIX16_GLYPH_W ? w : (int)cols * PIX16_GLYPH_W;
}

/* The end of s that fits in cols columns, as a pointer into s: one
 * pass to measure, one to walk in, instead of measuring what is left
 * after every character */
static const char *pix16_text_tail(const char *s, size_t cols)
{
   size_t units = pix16_units(s);
   while (*s && (units + 1) / 2 > cols)
      units -= (size_t)pix16_cp_units(pix16_utf8_next(&s));
   return s;
}

/* Columns pix16_text needs for the first len bytes of s */
static size_t pix16_glyphs_in(const char *s, size_t len)
{
   const char *end = s + len;
   size_t n        = 0;
   while (s < end && *s)
      n += (size_t)pix16_cp_units(pix16_utf8_next(&s));
   return (n + 1) / 2;
}

/* Uppercase in place; every change keeps the byte length */
static void pix16_utf8_upper(char *s)
{
   while (s && *s)
   {
      char *at      = s;
      const char *p = s;
      uint32_t cp   = pix16_utf8_next(&p);
      uint32_t up   = pix16_cp_upper(cp);
      size_t len    = (size_t)(p - at);
      if (up != cp)
      {
         char buf[4];
         size_t n = 0;
         if (up < 0x80)
            buf[n++] = (char)up;
         else if (up < 0x800)
         {
            buf[n++] = (char)(0xC0 | (up >> 6));
            buf[n++] = (char)(0x80 | (up & 0x3F));
         }
         else
         {
            buf[n++] = (char)(0xE0 | (up >> 12));
            buf[n++] = (char)(0x80 | ((up >> 6) & 0x3F));
            buf[n++] = (char)(0x80 | (up & 0x3F));
         }
         if (n == len)
            memcpy(at, buf, n);
      }
      s = (char*)p;
   }
}

/* msg_hash_to_str(), but an untranslated pix16 string gives way to its
 * translated RetroArch twin (see pix16_borrow) */
static const char *pix16_msg(enum msg_hash_enums id)
{
   const char *s = msg_hash_to_str(id);
   unsigned lang = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE);
   size_t i;

   if (lang == RETRO_LANGUAGE_ENGLISH)
      return s;
   for (i = 0; i < sizeof(pix16_borrow) / sizeof(pix16_borrow[0]); i++)
   {
      const char *us, *alt, *u;
      char *t;
      size_t n;
      bool caps = true;

      if (pix16_borrow[i].id != id)
         continue;
      if (pix16_borrow_lang[i] == lang + 1)
         return *pix16_borrow_text[i] ? pix16_borrow_text[i] : s;
      pix16_borrow_lang[i]    = lang + 1;
      pix16_borrow_text[i][0] = '\0';
      us  = msg_hash_to_str_us(id);
      alt = msg_hash_to_str(pix16_borrow[i].alt);
      /* translated means a string of the language's own, even one that
       * reads the same as the English */
      if (s != us || alt == msg_hash_to_str_us(pix16_borrow[i].alt))
         return s;   /* pix16's own is translated, or neither is */
      t = pix16_borrow_text[i];
      strlcpy(t, alt, sizeof(pix16_borrow_text[i]));
      for (u = us; *u; u++)
         if (*u >= 'a' && *u <= 'z')
            caps = false;
      if (caps)
         pix16_utf8_upper(t);
      /* a heading has no full stop */
      if ((n = strlen(us)) && us[n - 1] != '.')
      {
         n = strlen(t);
         if (n >= 1 && t[n - 1] == '.')
            t[n - 1] = '\0';
         else if (n >= 3 && !memcmp(t + n - 3, "\xe3\x80\x82", 3))
            t[n - 3] = '\0';
      }
      return t;
   }
   return s;
}

/* Text that fits in max_chars, adding ".." when truncated */
static void pix16_text_ellipsis(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, size_t max_chars)
{
   if (max_chars > 2)
   {
      int w = pix16_text(pix, x, y, s, color, 1, max_chars - 2);
      pix16_text(pix, x + w, y, "..", color, 1, 0);
   }
}

/* Return whether the text needed clipping. */
static bool pix16_text_fit(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, size_t max_chars)
{
   if (!max_chars)
      return s && *s;
   if (pix16_measure_units(s, max_chars * 2) <= max_chars * 2)
   {
      pix16_text(pix, x, y, s, color, 1, 0);
      return false;
   }
   pix16_text_ellipsis(pix, x, y, s, color, max_chars);
   return true;
}

/* Milliseconds a moving label (its text at its place) has been on
 * screen; keeps the menu redrawing while one is */
static retro_time_t pix16_tick_ms(pix16_t *pix, const char *s, int x, int y)
{
   retro_time_t now;
   uint32_t key = 2166136261u;
   int k, slot = -1, oldest = 0;

   for (; *s; s++)
      key = (key ^ (unsigned char)*s) * 16777619u;
   key ^= (uint32_t)(x * 7919 + y * 104729);
   now = menu_driver_get_current_time();
   for (k = 0; k < PIX16_TICK_SLOTS; k++)
   {
      if (pix->tick[k].key == key && now - pix->tick[k].seen < 200000)
         slot = k;
      if (pix->tick[k].seen < pix->tick[oldest].seen)
         oldest = k;
   }
   if (slot < 0)
   {
      slot = oldest;
      pix->tick[slot].key = key;
      pix->tick[slot].t0  = now;
   }
   pix->tick[slot].seen = now;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   return (now - pix->tick[slot].t0) / 1000;
}

/* Keep a cell of overhang for accents and shadows. Walk into the
 * original UTF-8 string and rasterise only the visible stretch. */
static void pix16_ticker_span(pix16_t *pix, int x, int y, const char *s,
      uint16_t color)
{
   int right = pix->clip_x1 + PIX16_GLYPH_W;
   if (x >= right)
      return;
   while (*s && x + 2 * PIX16_GLYPH_W < pix->clip_x0)
      x += pix16_cp_units(pix16_utf8_next(&s)) * PIX16_UNIT_W;
   if (*s && x < right)
      pix16_text(pix, x, y, s, color, 1,
            (size_t)(right - x) / PIX16_GLYPH_W + 2);
}

/* Selected rows: a label too long for its space sits still for a
 * second, then scrolls to the left, loops round and rests again */
#define PIX16_TICK_WAIT_MS 1000
#define PIX16_TICK_PX_S    40
#define PIX16_TICK_GAP     4      /* spaces between the end and the start */
static bool pix16_text_ticker(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, size_t max_chars, bool selected)
{
   int width;
   int off = 0;
   int cx0, cy0, cx1, cy1;

   if (!selected || pix->reduced_motion || max_chars < 3)
      return pix16_text_fit(pix, x, y, s, color, max_chars);
   width = pix16_text_w(s);
   if ((size_t)width <= max_chars * PIX16_GLYPH_W)
   {
      pix16_text(pix, x, y, s, color, 1, 0);
      return false;
   }

   {
      retro_time_t ms = pix16_tick_ms(pix, s, x, y);
      int period      = width + PIX16_TICK_GAP * PIX16_GLYPH_W;
      int scroll_ms   = period * 1000 / PIX16_TICK_PX_S;
      if (ms >= PIX16_TICK_WAIT_MS)
      {
         int m = (int)((ms - PIX16_TICK_WAIT_MS)
                       % (scroll_ms + PIX16_TICK_WAIT_MS));
         if (m < scroll_ms)
            off = m * PIX16_TICK_PX_S / 1000;
      }
      if (off == 0)
      {
         pix16_text_ellipsis(pix, x, y, s, color, max_chars);
         return true;
      }
      cx0 = pix->clip_x0; cy0 = pix->clip_y0;
      cx1 = pix->clip_x1; cy1 = pix->clip_y1;
      pix16_clip_set(pix, x > cx0 ? x : cx0, cy0,
            x + (int)max_chars * PIX16_GLYPH_W + 1 < cx1
               ? x + (int)max_chars * PIX16_GLYPH_W + 1 : cx1, cy1);
      pix16_ticker_span(pix, x - off, y, s, color);
      pix16_ticker_span(pix, x - off + period, y, s, color);
      pix->clip_x0 = cx0; pix->clip_y0 = cy0;
      pix->clip_x1 = cx1; pix->clip_y1 = cy1;
   }
   return true;
}

/* Draw borrowed spans. Pix16 measures in half-columns, so reserve
 * whole columns for the tail before emitting the prefix. */
static bool pix16_list_label(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, size_t cols, bool selected)
{
   if ((!selected || pix->reduced_motion) && cols >= 12
         && menu_entry_is_filename(pix->entry.type))
   {
      const char *tail;
      size_t units = 0;
      int w;
      if (pix16_measure_units(s, cols * 2) <= cols * 2)
      {
         pix16_text(pix, x, y, s, color, 1, 0);
         return false;
      }
      tail = s + strlen(s);
      while (tail > s && units < (cols - 2) / 5 * 4)
      {
         const char *p;
         do { tail--; } while (tail > s && ((unsigned char)*tail & 0xc0) == 0x80);
         p = tail;
         units += pix16_cp_units(pix16_utf8_next(&p));
      }
      w = pix16_text(pix, x, y, s, color, 1, cols - 2 - (units + 1) / 2);
      w += pix16_text(pix, x + w, y, "..", color, 1, 0);
      pix16_text(pix, x + w, y, tail, color, 1, 0);
      return true;
   }
   return pix16_text_ticker(pix, x, y, s, color, cols, selected);
}

/* Dark round button with the symbol or letter of the chosen style. */
static void pix16_face_icon(pix16_t *pix, int x, int y,
      enum menu_button_symbol face, unsigned style)
{
   static const uint32_t colors[] = {
      0, 0xFFF07070, 0xFF8AB4F8, 0xFFF090D0, 0xFF6CD86C,
      0xFFF07070, 0xFFF0D050, 0xFF8AB4F8, 0xFF6CD86C
   };
   unsigned family = style < MENU_BUTTONS_AUTO ? style : pix->guide.family;
   const uint8_t *g;
   uint16_t edge, body, c;
   static const uint8_t outer[10] = {2,1,0,0,0,0,0,0,1,2};
   static const uint8_t inner[10] = {
      0, 0x3c, 0x7e, 0xff, 0xff, 0xff, 0xff, 0x7e, 0x3c, 0
   };
   int left   = MAX(0, pix->clip_x0 - x);
   int right  = MIN(10, pix->clip_x1 - x);
   int top    = MAX(0, pix->clip_y0 - y);
   int bottom = MIN(10, pix->clip_y1 - y);
   int r, k;
   if (left >= right || top >= bottom)
      return;
   g = menu_button_pixels(face);
   if (!g)
      return;
   edge = pix->conv(0xFF0A0A14);
   body = pix->conv(0xFF3A3A48);
   if (face >= MENU_SYMBOL_KEY_SLASH)
   {
      c = pix->conv(0xFFFFFFFF);
      for (r = top; r < bottom; r++)
      {
         uint16_t *row = pix->fb + (size_t)(y + r - pix->fb_y) * pix->fb_stride;
         unsigned bits = menu_key_row(g, r);
         int inset = r == 0 || r == 9;
         for (k = MAX(left, inset); k < MIN(right, 10 - inset); k++)
            row[x + k - pix->fb_x] = (bits & (0x200u >> k)) ? c : edge;
      }
      return;
   }
   if (family == MENU_BUTTONS_XBOX && face >= MENU_SYMBOL_A)
   {
      static const uint32_t xbox[] = {
         0xFF6CD86C, 0xFFF07070, 0xFF8AB4F8, 0xFFF0D050
      };
      c = pix->conv(xbox[face - MENU_SYMBOL_A]);
   }
   else
      c = pix->conv(colors[face]);

   /* The fill mask covers columns 1 through 8. The six glyph bits
    * occupy columns 2 through 7 inside the rounded button. */
   for (r = top; r < bottom; r++)
   {
      uint16_t *row = pix->fb + (size_t)(y + r - pix->fb_y) * pix->fb_stride;
      unsigned glyph = (r >= 2 && r < 8) ? g[r - 2] << 1 : 0;
      unsigned fill = inner[r];
      int end = MIN(right, 10 - outer[r]);
      for (k = MAX(left, outer[r]); k < end; k++)
      {
         unsigned bit = 0x100u >> k;
         row[x + k - pix->fb_x] = (glyph & bit) ? c : (fill & bit) ? body : edge;
      }
   }
}

/* Borrowed for the layout and draw of one guide or header. */
typedef struct
{
   const char *text;
   int width;
   enum menu_button_symbol face;
} pix16_button_t;

/* Keep the pill (also a pointer target) when the action has no key. */
static const char *pix16_button_label(const pix16_t *pix,
      enum menu_action action)
{
   const char *name = menu_button_style_label(action, pix->buttons, NULL);
   if (string_is_empty(name))
      return pix->guide.keys ? "-" : "?";
   return name;
}

static const char *pix16_select_name(const pix16_t *pix, enum menu_button_symbol *face)
{
   const char *name;
   bool narrow = pix16_fb_w < PIX16_WIDE_W;
   if (pix->touch_guide)
      return "...";
   if (pix->guide.keys && !pix->guide.unified)
   {
      *face = MENU_SYMBOL_KEY_RSHIFT;
      return NULL;
   }
   name = pix16_button_label(pix, MENU_ACTION_INFO);
   if (pix->guide.keys)
   {
      *face = menu_key_symbol_id(name);
      if (*face != MENU_SYMBOL_NONE)
         return NULL;
   }
   if (narrow && string_is_equal_noncase(name, "SELECT"))
      return "SEL";
   return name;
}

/* Key names in the 4:3 layout sit in slimmer pills with less space
 * between items, so a full guide still fits */
static bool pix16_guide_tight(const pix16_t *pix)
{
   return pix->guide.keys && pix16_fb_w < PIX16_WIDE_W;
}

#define PIX16_PILL_PAD(pix) (pix16_guide_tight(pix) ? 4 : 6)
#define PIX16_GUIDE_GAP(pix) (pix16_guide_tight(pix) ? 6 : 10)
#define PIX16_PILL_GAP(pix)  (pix16_guide_tight(pix) ? 2 : 3)
#define PIX16_PAIR_GAP(pix)  (pix16_guide_tight(pix) ? 1 : 2)

static const char *pix16_face_text(const pix16_t *pix, bool ok,
      enum menu_button_symbol *face)
{
   enum menu_action action = ok ? MENU_ACTION_OK : MENU_ACTION_CANCEL;
   const char *label;
   if (pix->touch_guide)
      return ok ? ">" : "<";
   if (pix->guide.keys && !pix->guide.unified)
   {
      if (!ok && menu_input_dialog_get_display_kb())
         return "ESC"; /* Backspace deletes while typing. */
      *face = ok ? MENU_SYMBOL_KEY_ENTER : MENU_SYMBOL_KEY_BACKSPACE;
      return NULL;
   }
   label = pix16_button_label(pix, action);
   *face = pix->guide.keys ? menu_key_symbol_id(label) : menu_button_symbol_id(label);
   return *face == MENU_SYMBOL_NONE ? label : NULL;
}

static void pix16_measure_face(const pix16_t *pix, bool ok, pix16_button_t *button)
{
   button->text = pix16_face_text(pix, ok, &button->face);
   button->width = button->text ? pix16_text_w(button->text)
         + PIX16_PILL_PAD(pix) + PIX16_PILL_GAP(pix) : 13;
}

static int pix16_pill(pix16_t *pix, int x, int y, const char *text,
      int w, uint16_t bg, uint16_t fg);

/* OK or back: the pad's face button, or its key without a pad */
static void pix16_hit_add(pix16_t *pix, int x, int y, int w, int h,
      enum pix16_hit_kind kind, size_t value);

static int pix16_draw_face(pix16_t *pix, int x, int y, bool jrpg,
      const pix16_button_t *button)
{
   if (button->text)
      pix16_pill(pix, x, y, button->text, button->width - PIX16_PILL_GAP(pix),
            jrpg ? pix->colors[PIX16_C_J_BORDER] : pix->colors[PIX16_C_LAVENDER],
            jrpg ? pix->colors[PIX16_C_J_EDGE]   : pix->colors[PIX16_C_DARK_TEXT]);
   else
      pix16_face_icon(pix, x, y, button->face, pix->buttons);
   return button->width;
}

static int pix16_okback(pix16_t *pix, int x, int y, bool ok, bool jrpg,
      const pix16_button_t *button)
{
   pix16_hit_add(pix, x, y - 1, button->width, 13,
         PIX16_HIT_ACTION, ok ? MENU_ACTION_OK : MENU_ACTION_CANCEL);
   return pix16_draw_face(pix, x, y, jrpg, button);
}

/* Pixel-art cursor: a 4x7 right-pointing triangle */
static void pix16_cursor(pix16_t *pix, int x, int y, uint16_t color)
{
   if (pix->mouse_cursor) return;
   pix16_fill(pix, x,     y,     1, 7, color);
   pix16_fill(pix, x + 1, y + 1, 1, 5, color);
   pix16_fill(pix, x + 2, y + 2, 1, 3, color);
   pix16_fill(pix, x + 3, y + 3, 1, 1, color);
}

/* ------------------------------------------------------------------
 * JRPG theme primitives
 * ------------------------------------------------------------------ */

static const uint8_t pix16_bayer4[4][4] = {
   {  0,  8,  2, 10 },
   { 12,  4, 14,  6 },
   {  3, 11,  1,  9 },
   { 15,  7, 13,  5 }
};

/* Rect with its corners rounded off by r pixels (r = 0..2) */
static void pix16_round_fill(pix16_t *pix, int x, int y, int w, int h,
      int r, uint16_t color)
{
   if (r >= 2 && h > 4)
   {
      pix16_fill(pix, x + 2, y,         w - 4, 1,     color);
      pix16_fill(pix, x + 1, y + 1,     w - 2, 1,     color);
      pix16_fill(pix, x,     y + 2,     w,     h - 4, color);
      pix16_fill(pix, x + 1, y + h - 2, w - 2, 1,     color);
      pix16_fill(pix, x + 2, y + h - 1, w - 4, 1,     color);
   }
   else if (r == 1 && h > 2)
   {
      pix16_fill(pix, x + 1, y,         w - 2, 1,     color);
      pix16_fill(pix, x,     y + 1,     w,     h - 2, color);
      pix16_fill(pix, x + 1, y + h - 1, w - 2, 1,     color);
   }
   else
      pix16_fill(pix, x, y, w, h, color);
}

/* Vertical gradient with 4x4 ordered dithering, the way SNES-era
 * menus faked smooth fills with few colours */
static void pix16_vgradient(pix16_t *pix, int x, int y, int w, int h,
      uint32_t top, uint32_t bot)
{
   int i, j;
   int left  = x > pix->clip_x0 ? x : pix->clip_x0;
   int right = x + w < pix->clip_x1 ? x + w : pix->clip_x1;
   int span  = right - left;
   int tr = (top >> 16) & 0xFF, tg = (top >> 8) & 0xFF, tb = top & 0xFF;
   int br = (bot >> 16) & 0xFF, bg = (bot >> 8) & 0xFF, bb = bot & 0xFF;

   if (span <= 0)
      return;

   for (j = 0; j < h; j++)
   {
      uint16_t pattern[4];
      uint16_t *row;
      int py = y + j;
      int r8, g8, b8;
      if (py < pix->clip_y0 || py >= pix->clip_y1)
         continue;
      r8 = tr + (br - tr) * j / (h > 1 ? h - 1 : 1);
      g8 = tg + (bg - tg) * j / (h > 1 ? h - 1 : 1);
      b8 = tb + (bb - tb) * j / (h > 1 ? h - 1 : 1);
      /* Each Bayer row repeats every four pixels. Start at the
       * clipped phase and never read back the destination surface. */
      for (i = 0; i < 4 && i < span; i++)
      {
         int px = left + i;
         int d, r, g, b;
         /* one 4-bit step is 17 in 8-bit space */
         d = ((int)pix16_bayer4[py & 3][px & 3] - 8) * 17 / 16;
         r = r8 + d; g = g8 + d; b = b8 + d;
         r = r < 0 ? 0 : r > 255 ? 255 : r;
         g = g < 0 ? 0 : g > 255 ? 255 : g;
         b = b < 0 ? 0 : b > 255 ? 255 : b;
         pattern[i] = pix->conv(
               0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
      }
      row = pix->fb + (size_t)(py - pix->fb_y) * pix->fb_stride
            + (left - pix->fb_x);
      for (i = 0; i + 4 <= span; i += 4)
         memcpy(row + i, pattern, sizeof(pattern));
      for (; i < span; i++)
         row[i] = pattern[i & 3];
   }
}

/* A JRPG menu window: dark outline, bright bevel, inner line,
 * dithered blue gradient */
static void pix16_record(pix16_t *pix, int x, int y, int w, int h, int kind)
{
   if (pix->rec_on && pix->rec_n < PIX16_MAX_RECTS)
   {
      pix16_rect_t *r = &pix->rec[pix->rec_n++];
      r->x = (int16_t)x; r->y = (int16_t)y;
      r->w = (int16_t)w; r->h = (int16_t)h;
      r->kind = (uint8_t)kind;
   }
}

static void pix16_window(pix16_t *pix, int x, int y, int w, int h)
{
   pix16_record(pix, x, y, w, h, PIX16_RECT_WIN);
   /* At height 8 the inner fill is only two rows and has square corners. */
   if (w >= 8 && h > 8 && x >= pix->clip_x0 && y >= pix->clip_y0
         && x + w <= pix->clip_x1 && y + h <= pix->clip_y1)
   {
      uint16_t edge = pix->colors[PIX16_C_J_EDGE];
      uint16_t bevel = pix->colors[PIX16_C_J_BORDER];
      uint16_t inner = pix->colors[PIX16_C_J_BORDER_LO];
      int i;

      /* Mirror the four rounded rows at the top and bottom. */
      for (i = 0; i < 2; i++)
      {
         int dy = i ? -1 : 1;
         int py = i ? y + h - 1 : y;
         pix16_fill(pix, x + 2, py,          w - 4, 1, edge);
         pix16_fill(pix, x + 1, py + dy,     w - 2, 1, edge);
         pix16_fill(pix, x + 3, py + dy,     w - 6, 1, bevel);
         pix16_fill(pix, x,     py + 2 * dy, w,     1, edge);
         pix16_fill(pix, x + 2, py + 2 * dy, w - 4, 1, bevel);
         pix16_fill(pix, x,     py + 3 * dy, w,     1, edge);
         pix16_fill(pix, x + 1, py + 3 * dy, w - 2, 1, bevel);
         pix16_fill(pix, x + 4, py + 3 * dy, w - 8, 1, inner);
      }

      /* Leave the opaque gradient's interior untouched. */
      for (i = 4; i < h - 4; i++)
      {
         uint16_t *row = pix->fb + (size_t)(y + i - pix->fb_y) * pix->fb_stride
               + (x - pix->fb_x);
         row[0] = row[w - 1] = edge;
         row[1] = row[w - 2] = bevel;
         row[2] = row[w - 3] = bevel;
         row[3] = row[w - 4] = inner;
      }
   }
   else
   {
      pix16_round_fill(pix, x,     y,     w,     h,     2, pix->colors[PIX16_C_J_EDGE]);
      pix16_round_fill(pix, x + 1, y + 1, w - 2, h - 2, 2, pix->colors[PIX16_C_J_BORDER]);
      pix16_round_fill(pix, x + 3, y + 3, w - 6, h - 6, 1, pix->colors[PIX16_C_J_BORDER_LO]);
   }
   pix16_vgradient(pix, x + 4, y + 4, w - 8, h - 8,
         pix->win_top, pix->win_bot);
}

/* White glove, 13x9. The mouse uses the same rectangles turned
 * counterclockwise, with the fingertip at the pointer position. */
typedef struct
{
   uint8_t x, y, w, h, color;
} pix16_glove_rect_t;

static const pix16_glove_rect_t pix16_glove_rects[] = {
   {  4, 0, 4, 1, PIX16_C_J_EDGE },
   {  3, 1, 1, 1, PIX16_C_J_EDGE },
   {  4, 1, 4, 1, PIX16_C_J_TEXT },
   {  8, 1, 4, 1, PIX16_C_J_EDGE },
   {  0, 2, 3, 1, PIX16_C_J_EDGE },
   {  3, 2, 9, 1, PIX16_C_J_TEXT },
   { 12, 2, 1, 1, PIX16_C_J_EDGE },
   {  0, 3, 1, 4, PIX16_C_J_EDGE },
   {  1, 3, 6, 1, PIX16_C_J_TEXT },
   {  7, 3, 5, 1, PIX16_C_J_EDGE },
   {  1, 4, 8, 1, PIX16_C_J_TEXT },
   {  9, 4, 1, 1, PIX16_C_J_EDGE },
   {  1, 5, 6, 1, PIX16_C_J_TEXT },
   {  7, 5, 2, 1, PIX16_C_J_EDGE },
   {  1, 6, 1, 1, PIX16_C_J_GLOVE_SHADE },
   {  2, 6, 6, 1, PIX16_C_J_TEXT },
   {  8, 6, 1, 1, PIX16_C_J_EDGE },
   {  1, 7, 1, 1, PIX16_C_J_EDGE },
   {  2, 7, 2, 1, PIX16_C_J_GLOVE_SHADE },
   {  4, 7, 3, 1, PIX16_C_J_TEXT },
   {  7, 7, 1, 1, PIX16_C_J_EDGE },
   {  2, 8, 5, 1, PIX16_C_J_EDGE }
};

/* Idle bounce: the glove nudges back and forth like an FF cursor */
static int pix16_glove_bounce(const pix16_t *pix)
{
   static const int8_t seq[8] = { 0, 1, 2, 2, 1, 0, 0, 0 };
   retro_time_t ms;
   if (pix->reduced_motion)
      return 0;
   ms = menu_driver_get_current_time() / 1000;
   return seq[(ms / 90) % 8];
}

static void pix16_clear_hits(pix16_t *pix)
{
   pix->hit_count = 0;
   pix->track_kind = PIX16_HIT_NONE;
   pix->wheel_list = false;
}

static void pix16_hit_add(pix16_t *pix, int x, int y, int w, int h,
      enum pix16_hit_kind kind, size_t value)
{
   pix16_hit_t *hit;
   int right = x + w, bottom = y + h;
   if (x < pix->clip_x0) x = pix->clip_x0;
   if (y < pix->clip_y0) y = pix->clip_y0;
   if (right > pix->clip_x1) right = pix->clip_x1;
   if (bottom > pix->clip_y1) bottom = pix->clip_y1;
   if (right <= x || bottom <= y || pix->hit_count >= PIX16_MAX_HITS)
      return;
   hit = &pix->hits[pix->hit_count++];
   hit->rect.x = x; hit->rect.y = y;
   hit->rect.w = right - x; hit->rect.h = bottom - y;
   hit->rect.kind = 0;
   hit->kind = kind; hit->value = value;
   if (kind == PIX16_HIT_SCROLL)
      pix->track_kind = (enum pix16_hit_kind)value;
}

static const pix16_hit_t *pix16_hit_at(const pix16_t *pix, int x, int y)
{
   size_t i = pix->hit_count;
   while (i)
   {
      const pix16_hit_t *hit = &pix->hits[--i];
      if (x >= hit->rect.x && x < hit->rect.x + hit->rect.w
            && y >= hit->rect.y && y < hit->rect.y + hit->rect.h)
         return hit;
   }
   return NULL;
}

static void pix16_pointer_update(pix16_t *pix);

/* Discard a pending tap as well as a captured drag when its list changes. */
static void pix16_cancel_press(pix16_t *pix)
{
   pix->scroll_drag = pix->scroll_pan = false;
   if (pix->press_active)
   {
      /* A reset or menu close can suppress the release callback. */
      pix->press_active = false;
      pix->scroll_swallow = true;
   }
}

static void pix16_glove_cursor(pix16_t *pix, int x, int y)
{
   unsigned i;
   if (pix->mouse_cursor)
      return;
   x -= pix16_glove_bounce(pix);
   for (i = 0; i < ARRAY_SIZE(pix16_glove_rects); i++)
   {
      const pix16_glove_rect_t *r = &pix16_glove_rects[i];
      pix16_fill(pix, x + r->x, y + r->y, r->w, r->h, pix->colors[r->color]);
   }
}

static void pix16_mouse_draw(pix16_t *pix)
{
   unsigned i;
   if (!pix->mouse_cursor)
      return;
   pix16_clip_reset(pix);
   for (i = 0; i < ARRAY_SIZE(pix16_glove_rects); i++)
   {
      const pix16_glove_rect_t *r = &pix16_glove_rects[i];
      pix16_fill(pix, pix->pointer_x + r->y - 2,
            pix->pointer_y + 13 - r->x - r->w,
            r->h, r->w, pix->colors[r->color]);
   }
}

static size_t pix16_stack_depth(void);

#ifndef PIX16_GLOVE_MS
#define PIX16_GLOVE_MS 110   /* slide time between positions */
#endif

/* Which screen the glove is on: a slide only happens within one
 * screen, switching screens puts the glove straight in place */
static uint32_t pix16_glove_context(const pix16_t *pix, unsigned extra)
{
   uint32_t h = 2166136261u;
   const char *p;
   for (p = pix->title; *p; p++)
      h = (h ^ (unsigned char)*p) * 16777619u;
   return h ^ (extra * 2654435761u) ^ (uint32_t)pix16_stack_depth();
}

/* Advances the glove's slide from where it was to (x, y) and returns the
 * position it is at now */
static void pix16_glove_update(pix16_t *pix, int x, int y, uint32_t ctx,
      int *out_x, int *out_y)
{
   retro_time_t now = menu_driver_get_current_time();
   int cx = x, cy = y;

   if (!pix->glove_valid || ctx != pix->glove_ctx)
   {
      pix->glove_valid  = true;
      pix->glove_ctx    = ctx;
      pix->glove_from_x = pix->glove_to_x = x;
      pix->glove_from_y = pix->glove_to_y = y;
      pix->glove_start  = now - (retro_time_t)PIX16_GLOVE_MS * 1000;
   }
   else if (pix->reduced_motion)
   {
      /* no slide: the glove is already where it was asked to be */
      pix->glove_to_x   = pix->glove_from_x = x;
      pix->glove_to_y   = pix->glove_from_y = y;
      pix->glove_start  = now - (retro_time_t)PIX16_GLOVE_MS * 1000;
   }
   else
   {
      float t = (float)(now - pix->glove_start) / (PIX16_GLOVE_MS * 1000.0f);
      float e;
      if (t < 0.0f)
         t = 0.0f;
      if (t > 1.0f)
         t = 1.0f;
      e  = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); /* ease-out */
      cx = pix->glove_from_x + (int)((pix->glove_to_x - pix->glove_from_x) * e + (pix->glove_to_x >= pix->glove_from_x ? 0.5f : -0.5f));
      cy = pix->glove_from_y + (int)((pix->glove_to_y - pix->glove_from_y) * e + (pix->glove_to_y >= pix->glove_from_y ? 0.5f : -0.5f));

      if (x != pix->glove_to_x || y != pix->glove_to_y)
      {
         /* new target: start from wherever the glove is right now */
         pix->glove_from_x = cx;
         pix->glove_from_y = cy;
         pix->glove_to_x   = x;
         pix->glove_to_y   = y;
         pix->glove_start  = now;
      }
   }

   *out_x = cx;
   *out_y = cy;
}

/* Draws the glove, sliding it from where it was to (x, y) */
static void pix16_glove_at(pix16_t *pix, int x, int y, uint32_t ctx)
{
   int cx, cy;
   pix16_glove_update(pix, x, y, ctx, &cx, &cy);
   pix16_glove_cursor(pix, cx, cy);
}

/* Layout and look follow the settings, which can change at any time */
static void pix16_load_settings(pix16_t *pix)
{
   settings_t *settings = config_get_ptr();
   struct menu_state *menu = menu_state_get_ptr();
   unsigned buttons = settings ? settings->uints.menu_pix16_button_style
         : MENU_BUTTONS_PLAYSTATION;
   /* Do not move the targets under the finger on the first tap. */
   bool touch = (menu->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         ? pix->touch_guide : menu_button_touch_only(menu);
   pix->reduced_motion = settings && settings->bools.menu_pix16_reduced_motion;
   pix->start_enabled = settings && settings->bools.menu_pix16_start_screen;
   {
      unsigned pal = settings ? settings->uints.menu_pix16_palette
            : PIX16_PALETTE_SIXTEEN;
      if (pal != pix->palette)
      {
         pix->palette = pal;
         pix16_prepare_colors(pix);
         pix->scr_key_valid = false;
      }
      pix->transition = settings ? settings->uints.menu_pix16_transition
            : PIX16_TRANSITION_SWIRL;
      pix->background = settings ? settings->uints.menu_pix16_background
            : PIX16_BACKGROUND_DIAMONDS;
   }
   /* A controller can disappear or be replaced while the framebuffer
    * is idle. Reuse the source already selected by the input poll. */
   if (menu_button_state_update(&pix->guide, menu, settings)
         || pix->touch_guide != touch || pix->buttons != buttons
         || (pix->preview_family && pix->preview_family != menu->legend_family + 1))
   {
      pix->buttons = buttons;
      pix->touch_guide = touch;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
}

static void pix16_checkerboard(pix16_t *pix)
{
   int x, y;
   uint16_t a = pix->colors[PIX16_C_BG_A];
   uint16_t b = pix->colors[PIX16_C_BG_B];
   for (y = 0; y < PIX16_FB_HEIGHT; y++)
   {
      uint16_t *row = pix->fb + y * pix->fb_stride;
      for (x = 0; x < PIX16_FB_WIDTH; x++)
         row[x] = (((x >> 4) ^ (y >> 4)) & 1) ? b : a;
   }
}

/* ------------------------------------------------------------------
 * Menu state helpers
 * ------------------------------------------------------------------ */

static menu_rows_t *pix16_menu_stack(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET(menu_list, 0) : NULL;
}

static menu_rows_t *pix16_selection_buf(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

/* The running game's Quick Menu itself. menu_is_running_quick_menu() is
 * also true in its Save States submenu, which pix16 shows like any
 * other submenu so that B goes back up to the Quick Menu. */
static bool pix16_in_quick_menu(void)
{
   const char *label = NULL;
   if (!menu_is_running_quick_menu())
      return false;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return !label || !string_is_equal(label, MENU_ENUM_LABEL_SAVESTATE_LIST_STR);
}

static size_t pix16_stack_depth(void)
{
   menu_rows_t *stack = pix16_menu_stack();
   return stack ? stack->size : 0;
}

/* Which tab the bottom of the menu stack belongs to */
static int pix16_root_tab(void)
{
   menu_rows_t *stack = pix16_menu_stack();
   const char *label;

   if (!stack || stack->size < 1)
      return PIX16_TAB_MAIN;

   label = stack->list[0].label;
   if (string_is_empty(label))
      return PIX16_TAB_MAIN;
   if (string_is_equal(label, MENU_ENUM_LABEL_SETTINGS_TAB_STR))
      return PIX16_TAB_SETUP;
   if (string_is_equal(label, MENU_ENUM_LABEL_PLAYLISTS_TAB_STR))
      return PIX16_TAB_LISTS;
#ifdef HAVE_NETWORKING
   if (string_is_equal(label, MENU_ENUM_LABEL_NETPLAY_TAB_STR))
      return PIX16_TAB_NET;
#endif
   return PIX16_TAB_MAIN;
}

static bool pix16_content_running(void)
{
   return    !retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL)
         && (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING);
}

/* Same approach as MaterialUI/XMB: relabel the root of the stack,
 * then push the new top-level list in place. */
static int pix16_switch_tab(int target)
{
   menu_rows_t *stack         = pix16_menu_stack();
   menu_rows_t *selection_buf = pix16_selection_buf();
   size_t size;

   if (!stack || !selection_buf)
      return -1;

   if (stack->size > 1)
   {
      menu_entries_flush_stack(MENU_ENUM_LABEL_MAIN_MENU_STR, 0);
      filebrowser_clear_type();
      stack = pix16_menu_stack();
      if (!stack)
         return -1;
   }

   size = stack->size;
   if (size < 1)
      return -1;

   switch (target)
   {
      case PIX16_TAB_SETUP:
         menu_rows_set_label_at_offset(stack, size - 1,
               MENU_ENUM_LABEL_SETTINGS_TAB_STR);
         stack->list[size - 1].type  = MENU_SETTINGS_TAB;
         break;
      case PIX16_TAB_LISTS:
         menu_rows_set_label_at_offset(stack, size - 1,
               MENU_ENUM_LABEL_PLAYLISTS_TAB_STR);
         stack->list[size - 1].type  = MENU_PLAYLISTS_TAB;
         break;
#ifdef HAVE_NETWORKING
      case PIX16_TAB_NET:
         menu_rows_set_label_at_offset(stack, size - 1,
               MENU_ENUM_LABEL_NETPLAY_TAB_STR);
         stack->list[size - 1].type  = MENU_NETPLAY_TAB;
         break;
#endif
      case PIX16_TAB_MAIN:
      default:
         menu_rows_set_label_at_offset(stack, size - 1,
               MENU_ENUM_LABEL_MAIN_MENU_STR);
         stack->list[size - 1].type  = MENU_SETTINGS;
         break;
   }

   return menu_driver_deferred_push_content_list(selection_buf);
}

/* The playlists tab lists History/Favorites/Import... before the
 * systems: put the cursor on the first system instead */
static void pix16_grid_build(pix16_t *pix);

/* Borrow unmodified names. Only a clipped or unterminated stem needs
 * caller storage. Preserve clipping before extension removal. */
static const char *pix16_stem(const char *name, char *scratch)
{
   const char *dot;
   size_t len;
   if (!name)
      return "";
   dot = path_get_extension_mutable(name);
   len = dot ? (size_t)(dot - name) : strlen(name);
   if (len >= NAME_MAX_LENGTH)
   {
      memcpy(scratch, name, NAME_MAX_LENGTH - 1);
      scratch[NAME_MAX_LENGTH - 1] = '\0';
      path_remove_extension(scratch);
      return scratch;
   }
   if (!dot)
      return name;
   memcpy(scratch, name, len);
   scratch[len] = '\0';
   return scratch;
}

static const char *pix16_canonical_key(const char *base);

/* Does a History entry's db_name ("NES.lpl", "Capcom.lpl", or the full
 * database name) refer to this playlist file? Manual scans store the
 * name the playlist had when it was scanned, which is often shorter
 * than the file's name now. */
static bool pix16_same_system(const char *file, const char *db,
      const char *db_stem, const char *db_key)
{
   char scratch[NAME_MAX_LENGTH];
   const char *stem, *tail;
   if (string_is_empty(file) || string_is_empty(db))
      return false;
   if (string_is_equal(file, db))
      return true;
   stem = pix16_stem(file, scratch);
   /* "Arcade - Capcom" vs "Capcom" */
   tail = strstr(stem, " - ");
   while (tail && strstr(tail + 3, " - "))
      tail = strstr(tail + 3, " - ");
   if (tail && string_is_equal_noncase(tail + 3, db_stem))
      return true;
   return string_is_equal(pix16_canonical_key(stem), db_key);
}

static bool pix16_select_first_system(pix16_t *pix)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   size_t i;

   if (!list)
      return false;

   /* Prefer the system of the last game played (from History) */
   if (g_defaults.content_history && playlist_size(g_defaults.content_history) > 0)
   {
      const struct playlist_entry *last = NULL;
      playlist_get_index(g_defaults.content_history, 0, &last);
      if (last && !string_is_empty(last->db_name))
      {
         char scratch[NAME_MAX_LENGTH];
         const char *stem = pix16_stem(last->db_name, scratch);
         const char *key  = pix16_canonical_key(stem);
         for (i = 0; i < list->size; i++)
         {
            const char *p = list->list[i].path;
            if (     list->list[i].type == FILE_TYPE_PLAYLIST_COLLECTION
                  && p && pix16_same_system(path_basename(p),
                        last->db_name, stem, key))
            {
               menu_st->selection_ptr = i;
               menu_st->entries.begin = 0;
               return true;
            }
         }
      }
   }

   /* otherwise the first tile of the grid (NES when present) */
   pix16_grid_build(pix);
   if (pix->grid_count > 0)
   {
      menu_st->selection_ptr = pix->grid_map[0];
      menu_st->entries.begin = 0;
      return true;
   }
   return false;
}

/* Other names people give playlists (manual scans, renamed files),
 * mapped to the database name the systems table uses. Matched without
 * regard to case. */
static const char *pix16_aliases[][2] = {
   { "Nintendo - NES",                 "Nintendo - Nintendo Entertainment System" },
   { "NES",                            "Nintendo - Nintendo Entertainment System" },
   { "Nintendo Entertainment System",  "Nintendo - Nintendo Entertainment System" },
   { "Nintendo - Famicom",             "Nintendo - Nintendo Entertainment System" },
   { "Nintendo - FDS",                 "Nintendo - Family Computer Disk System" },
   { "Nintendo - SNES",                "Nintendo - Super Nintendo Entertainment System" },
   { "SNES",                           "Nintendo - Super Nintendo Entertainment System" },
   { "Super Nintendo",                 "Nintendo - Super Nintendo Entertainment System" },
   { "Nintendo - Super Famicom",       "Nintendo - Super Nintendo Entertainment System" },
   { "Nintendo - N64",                 "Nintendo - Nintendo 64" },
   { "N64",                            "Nintendo - Nintendo 64" },
   { "Nintendo 64",                    "Nintendo - Nintendo 64" },
   { "Nintendo - GB",                  "Nintendo - Game Boy" },
   { "Game Boy",                       "Nintendo - Game Boy" },
   { "Nintendo - GBC",                 "Nintendo - Game Boy Color" },
   { "Game Boy Color",                 "Nintendo - Game Boy Color" },
   { "Nintendo - GBA",                 "Nintendo - Game Boy Advance" },
   { "Game Boy Advance",               "Nintendo - Game Boy Advance" },
   { "Sega - Master System",           "Sega - Master System - Mark III" },
   { "Master System",                  "Sega - Master System - Mark III" },
   { "Sega - Genesis",                 "Sega - Mega Drive - Genesis" },
   { "Sega - Mega Drive",              "Sega - Mega Drive - Genesis" },
   { "Genesis",                        "Sega - Mega Drive - Genesis" },
   { "Mega Drive",                     "Sega - Mega Drive - Genesis" },
   { "Sega - CD",                      "Sega - Mega-CD - Sega CD" },
   { "Sega - Sega CD",                 "Sega - Mega-CD - Sega CD" },
   { "Sega - Mega-CD",                 "Sega - Mega-CD - Sega CD" },
   { "Sega CD",                        "Sega - Mega-CD - Sega CD" },
   { "Sega 32X",                       "Sega - 32X" },
   { "Saturn",                         "Sega - Saturn" },
   { "Dreamcast",                      "Sega - Dreamcast" },
   { "Game Gear",                      "Sega - Game Gear" },
   { "PlayStation",                    "Sony - PlayStation" },
   { "Sony - PSX",                     "Sony - PlayStation" },
   { "Sony - PS1",                     "Sony - PlayStation" },
   { "NEC - PC Engine",                "NEC - PC Engine - TurboGrafx 16" },
   { "NEC - TurboGrafx-16",            "NEC - PC Engine - TurboGrafx 16" },
   { "PC Engine",                      "NEC - PC Engine - TurboGrafx 16" },
   { "TurboGrafx-16",                  "NEC - PC Engine - TurboGrafx 16" },
   { "NEC - PC Engine CD",             "NEC - PC Engine CD - TurboGrafx-CD" },
   { "NEC - TurboGrafx-CD",            "NEC - PC Engine CD - TurboGrafx-CD" },
   { "PC Engine CD",                   "NEC - PC Engine CD - TurboGrafx-CD" },
   { "Neo Geo CD",                     "SNK - Neo Geo CD" },
   { "3DO - Interactive Multiplayer",  "The 3DO Company - 3DO" },
   { "3DO",                            "The 3DO Company - 3DO" },
   { "Arcade - FBNeo",                 "FBNeo - Arcade Games" },
   { "FinalBurn Neo",                  "FBNeo - Arcade Games" },
   { NULL, NULL }
};

/* Turns a playlist base name (no folder, no .lpl) into the name the
 * systems table and the icon files use */
static const char *pix16_canonical_key(const char *base)
{
   size_t i;
   for (i = 0; pix16_aliases[i][0]; i++)
      if (string_is_equal_noncase(base, pix16_aliases[i][0]))
         return pix16_aliases[i][1];
   return base;
}

static const char *pix16_system_base(const char *name, char *scratch)
{
   return pix16_canonical_key(pix16_stem(name, scratch));
}

static int pix16_key_rank(const char *key)
{
   int i;
   for (i = 0; pix16_systems[i].playlist; i++)
      if (string_is_equal(key, pix16_systems[i].playlist))
         return i;
   return -1;
}

/* base as pix16_system_base gives it */
static const char *pix16_system_colors(pix16_t *pix, const char *base,
      uint16_t *bg, uint16_t *fg)
{
   size_t i;
   unsigned hash = 5381;

   for (i = 0; pix16_systems[i].playlist; i++)
   {
      if (string_is_equal(base, pix16_systems[i].playlist))
      {
         *bg = pix->conv(pix16_systems[i].color);
         *fg = pix->conv(pix16_systems[i].fg);
         return pix16_systems[i].short_name;
      }
   }

   for (i = 0; base[i]; i++)
      hash = ((hash << 5) + hash) + (unsigned char)base[i];
   i   = hash % (sizeof(pix16_fallback_colors) / sizeof(pix16_fallback_colors[0]));
   *bg = pix->conv(pix16_fallback_colors[i][0]);
   *fg = pix->conv(pix16_fallback_colors[i][1]);
   return NULL;
}

/* Clean title for a playlist: the table's title, else the part after
 * the last " - " ("Capcom - CP System II" -> "CP System II") */
static void pix16_system_title(const char *playlist, char *out, size_t len)
{
   char scratch[NAME_MAX_LENGTH];
   const char *base = pix16_system_base(playlist, scratch);
   int rank = pix16_key_rank(base);
   const char *after;
   if (rank >= 0)
   {
      strlcpy(out, pix16_systems[rank].title, len);
      return;
   }
   after = strstr(base, " - ");
   while (after && strstr(after + 3, " - "))
      after = strstr(after + 3, " - ");
   strlcpy(out, after ? after + 3 : base, len);
}

static void pix16_get_entry(pix16_t *pix, size_t i)
{
   MENU_ENTRY_INITIALIZE(pix->entry);
   /* LABEL too: RetroArch's OK actions take it (a game's label is its
    * file path, which tells RetroArch which game is running) */
   pix->entry.path_buffer = pix->row_fields.path;
   pix->entry.value_buffer = pix->row_fields.value;
   pix->entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                    |  MENU_ENTRY_FLAG_LABEL_ENABLED
                    |  MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&pix->entry, 0, (unsigned)i, NULL, true);
   menu_entry_keep_label(&pix->entry, pix->action_label);
}

/* The resolver falls back to the represented path for empty titles.
 * The view lasts until the next use of pix->entry. */
static const char *pix16_display_label(pix16_t *pix, size_t idx)
{
   return menu_entry_title(&pix->entry, idx, pix16_selection_buf(), pix->row_title,
         pix->row_fields.path);
}

/* Resolve the selected title once with its description. Both views
 * stay live until the next use of pix->entry. */
static const char *pix16_help_label(pix16_t *pix, menu_rows_t *list, size_t i)
{
   const char *path;
   MENU_ENTRY_INITIALIZE(pix->entry);
   pix->entry.rich_label = pix->row_title;
   pix->entry.path_buffer = pix->row_fields.path;
   pix->entry.sublabel_buffer = pix->help_text;
   if (!list->browser_sortable && !list->browser_preview)
   {
      /* As in pix16_display_label(), let an empty rich title request
       * its represented path. Help needs neither the OK label nor value. */
      path = menu_entry_get_draw(&pix->entry, i, list);
      return *pix->entry.rich_label ? pix->entry.rich_label : path;
   }
   if (i < list->size && (path = menu_cbs_get_file_caption(&list->list[i])))
      return path;

   pix->entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
   path = menu_entry_get_draw(&pix->entry, i, list);
   return *pix->entry.rich_label ? pix->entry.rich_label : path;
}

/* Both views are consumed before the next row reuses pix->entry. */
static const char *pix16_list_row(pix16_t *pix, menu_rows_t *list,
      size_t i, bool split, const char **value)
{
   const struct menu_row *item = &list->list[i];
   const char *path, *badge = NULL;
   MENU_ENTRY_INITIALIZE(pix->entry);
   pix->entry.rich_label = pix->row_title;
   pix->entry.path_buffer = pix->row_fields.path;
   pix->entry.value_buffer = pix->row_fields.value;
   pix->entry.flags = MENU_ENTRY_FLAG_PATH_ENABLED;
   if (!(split && menu_entry_is_filename(item->type)
            && menu_entry_has_browser_badge(list, i)))
   {
      if (list->browser_sortable || list->browser_preview)
         badge = menu_cbs_get_file_badge(item, &pix->entry.spacing);
      if (!badge)
         pix->entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   }
   path = menu_entry_get_draw(&pix->entry, i, list);

   /* The preview panel hides file badges, but keeps directory
    * markers and size or date metadata. */
   if (split && item->type != FILE_TYPE_DIRECTORY
         && item->type != FILE_TYPE_PARENT_DIRECTORY && !pix->entry.file_metadata)
      *value = NULL;
   else if (badge)
      *value = badge;
   else
      *value = pix->entry.value;
   return *pix->entry.rich_label ? pix->entry.rich_label : path;
}

static void pix16_diagram_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   (void)dims;
   pix16_fill((pix16_t*)ctx, x, y, w, h,
         color > UINT16_MAX ? ((pix16_t*)ctx)->conv(color) : (uint16_t)color);
}

/* Two glyph columns by one text row, in background and launch effect
 * enum order. Emit horizontal runs directly into the clipped framebuffer. */
static void pix16_effect_icon(pix16_t *pix, enum msg_hash_enums id,
      unsigned index, int x, int y, uint16_t color)
{
   static const uint16_t backgrounds[][7] = {
      {0x1010,0x2828,0x4444,0x8282,0x4444,0x2828,0x1010}, /* Diamonds */
      {0x0000,0xaaaa,0x3333,0xe38e,0xe38e,0x0ff0,0x0ff0}, /* Mode 7 */
      {0x1000,0x3821,0x1000,0x0080,0x41c0,0x0084,0x0800}, /* Stars */
      {0x1c00,0x2200,0x4104,0x9c88,0x2270,0x4104,0x8088}, /* Wavy */
      {0x0000,0x3030,0x4848,0x8787,0x0000,0x3c3c,0x0000}, /* Water */
      {0x0300,0x0780,0x1fe0,0x3ff8,0x7ffc,0xfffe,0x0000}, /* Clouds */
      {0x3e03,0x4184,0x9c48,0xa252,0x4914,0x2822,0x07c1}, /* Plasma */
      {0x1111,0x2222,0x4444,0x0000,0x0888,0x1110,0x2220}, /* Rain */
      {0x2004,0x0180,0x8180,0x0021,0x0c00,0x0c0c,0x400c}, /* Snow */
      {0xffff,0x0000,0xffff,0xffff,0x0000,0xffff,0x0000}  /* Copper */
   };
   static const uint16_t transitions[][7] = {
      {0x0ff0,0x1008,0x27c4,0x2824,0x21c4,0x1008,0x0ff0}, /* Swirl */
      {0xeeee,0xeeee,0xeeee,0x0000,0xeeee,0xeeee,0xeeee}, /* Mosaic */
      {0x0000,0x0000,0x0180,0x7ffe,0x0180,0x0000,0x0000}, /* CRT */
      {0x781e,0x4812,0x0990,0x0000,0x0990,0x4812,0x781e}, /* Zoom */
      {0x03c0,0x0c30,0x1008,0x1188,0x1008,0x0c30,0x03c0}, /* Iris */
      {0x0180,0x0180,0x0db0,0x07e0,0x03c0,0x0180,0xffff}, /* Wipe */
      {0xffa4,0xfc90,0xff42,0xf928,0xfe81,0xf644,0xfd10}, /* Dissolve */
      {0x0180,0x1188,0x2184,0x7dbe,0x2184,0x1188,0x0180}, /* Split */
      {0x2184,0x1248,0x07e0,0xffff,0x07e0,0x1248,0x2184}, /* Blast */
      {0x0180,0x03c0,0x07e0,0x0180,0x0180,0x0000,0xffff}, /* Roll */
      {0x2d98,0xb346,0x4ab9,0x9572,0x6a85,0xd1ac,0x3965}, /* Static */
      {0x07e0,0x0810,0x0030,0x01c0,0x0180,0x0000,0x0180}  /* Random */
   };
   const uint16_t *pattern;
   int left, right, row, end;
   unsigned mask;
   if (id == MENU_ENUM_LABEL_MENU_PIX16_TRANSITION)
   {
      if (index >= ARRAY_SIZE(transitions))
         return;
      pattern = transitions[index];
   }
   else
   {
      if (index >= ARRAY_SIZE(backgrounds))
         return;
      pattern = backgrounds[index];
   }
   /* Bit 15 is the left edge. Clip before forming a pointer into
    * the borrowed framebuffer, even when only a sliver is visible. */
   left  = MAX(x, pix->clip_x0);
   right = MIN(x + 16, pix->clip_x1);
   row   = MAX(y, pix->clip_y0);
   end   = MIN(y + 7, pix->clip_y1);
   if (left >= right || row >= end)
      return;
   mask = (0xffffu >> (left - x)) & (0xffffu << (x + 16 - right));
   for (; row < end; row++)
   {
      unsigned bits = pattern[row - y] & mask;
      uint16_t *dst = pix->fb + (size_t)(row - pix->fb_y) * pix->fb_stride
            + (left - pix->fb_x);
      while (bits)
      {
         dst[(x + 15 - left) - compat_ctz(bits)] = color;
         bits &= bits - 1;
      }
   }
}

static void pix16_picker_gradient(pix16_t *pix, const struct menu_row_view *entry,
      uint32_t preview, int x, int y)
{
   unsigned i;
   /* Keep the two-pixel swatches aligned when the view clips a pair. */
   if (x < pix->clip_x0 || x + 32 > pix->clip_x1
         || y < pix->clip_y0 || y + 5 > pix->clip_y1)
   {
      for (i = 0; i < 16; i++)
         pix16_fill(pix, x + (int)i * 2, y, 2, 5,
               pix->conv(menu_picker_sample(entry, preview, i * 17)));
      return;
   }

   for (i = 0; i < 16; i++)
   {
      unsigned j;
      uint16_t color = pix->conv(menu_picker_sample(entry, preview, i * 17));
      uint16_t *dst = pix->fb + (size_t)(y - pix->fb_y) * pix->fb_stride
            + (x - pix->fb_x) + 2 * i;
      for (j = 0; j < 5; j++)
         dst[j * pix->fb_stride] = dst[j * pix->fb_stride + 1] = color;
   }
}

/* Reserve whole bitmap columns before the value. Keep short rows and
 * checked entries on the text path so the label and star retain space. */
static size_t pix16_setting_indicator(pix16_t *pix, int left, int right,
      int y, size_t cols, uint16_t color, bool selected)
{
   const struct menu_row_view *entry = &pix->entry;
   unsigned i, index, count;
   int x = right - (int)cols * PIX16_GLYPH_W;

   if ((entry->flags & MENU_ENTRY_FLAG_CHECKED)
         || x - left < (menu_setting_has_fixed_diagram(entry) ? 14 : 16) * PIX16_GLYPH_W)
      return 0;
   if (entry->setting_type == ST_BOOL)
   {
      bool on = string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON))
             || string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_ENABLED));
      if (!on && !string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF))
              && !string_is_equal(entry->value, msg_hash_to_str(MENU_ENUM_LABEL_DISABLED)))
         return 0;
      /* A hollow thumb stays distinct on monochrome palettes. */
      pix16_fill(pix, x - (on ? 15 : 10), y + 3, 6, 1, color);
      if (on)
         pix16_fill(pix, x - 9, y + 1, 5, 5, color);
      else
      {
         pix16_fill(pix, x - 15, y + 1, 5, 1, color);
         pix16_fill(pix, x - 15, y + 5, 5, 1, color);
         pix16_fill(pix, x - 15, y + 2, 1, 3, color);
         pix16_fill(pix, x - 11, y + 2, 1, 3, color);
      }
      if (selected && menu_setting_has_fixed_diagram(entry)
            && x - left >= 18 * PIX16_GLYPH_W)
      {
         menu_fixed_diagram_draw(entry, pix, 0, x - 36, y + 3,
               pix->view_x, pix->view_y, 1, color, color, pix16_diagram_rect);
         return 7;
      }
      return 2;
   }
   if (!selected && !menu_picker_channel(entry) && !menu_shader_slider(entry))
      return 0;
   if (menu_setting_has_fixed_diagram(entry))
   {
      /* Narrow diagrams leave two extra columns for the label. */
      bool compact = entry->enum_idx == MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER_AXIS
                  || entry->enum_idx == MENU_ENUM_LABEL_MENU_FRAME_RATE;
      menu_fixed_diagram_draw(entry, pix, 0, x - (compact ? 12 : 20),
            y + 3, pix->view_x, pix->view_y, 1, color, color, pix16_diagram_rect);
      return compact ? 3 : 5;
   }
   if (menu_setting_is_response(entry))
   {
      const float *samples = menu_setting_response_samples(entry->enum_idx);
      unsigned previous = 0;
      int marker = menu_response_track(entry, x - 35 - pix->view_x,
            y + 3 - pix->view_y, 30, 5, 3);
      if (marker >= 0)
         pix16_fill(pix, x - 35 + marker, y + 7, 3, 1, color);
      for (i = 0; i < MENU_RESPONSE_SAMPLES; i++)
      {
         int level = (int)(samples[i] * 5 + 0.5f);
         pix16_fill(pix, x - 35 + (int)i * 3, y + 5 - level, 3,
               menu_response_stroke(level, previous, 1), color);
         previous = level;
      }
      return 5;
   }
   count = menu_setting_choice_count(entry, &index);
   if (count)
   {
      unsigned pitch = count <= 6 ? 5 : 3;
      for (i = 0; i < count; i++)
         pix16_fill(pix, x - 4 - (int)((count - i) * pitch),
               y + (i == index ? 0 : 3), count <= 6 ? 3 : 2,
               i == index ? 7 : 1, color);
      return (count * pitch + 4 + PIX16_GLYPH_W - 1) / PIX16_GLYPH_W;
   }
   if (entry->setting_type != ST_STRING_OPTIONS)
   {
      menu_input_travel_t travel;
      float fraction;
      uint32_t preview;
      if (menu_setting_input_travel(entry, 32, 2, &travel))
      {
         menu_input_meter_track(entry, x - 36 - pix->view_x, y + 3 - pix->view_y,
               32, 5, travel.marker, 2);
         if (menu_setting_is_player_threshold(entry->enum_idx))
         {
            menu_axis_threshold_draw(pix, 0, x - 36, y + 3, 32, travel.marker,
                  2, 1, color, pix16_diagram_rect);
            return 5;
         }
         if (menu_setting_is_deadzone(entry->enum_idx))
            menu_deadzone_tick(entry->enum_idx, &travel, pix, 0,
                  x - 36, y + 3, 1, color, pix16_diagram_rect);
         for (i = 0; i < 32; i += 4)
            pix16_fill(pix, x - 36 + (int)i, y + 3, 2, 1, color);
         if (menu_analog_label(entry->enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY)
         {
            menu_sensitivity_draw(&travel, pix, 0, x - 36, y + 3, 32, 2, 1,
                  color, pix16_diagram_rect);
            return 5;
         }
         if (travel.end > travel.start)
            pix16_fill(pix, x - 36 + (int)travel.start, y + 2,
                  travel.end - travel.start, 3, color);
         pix16_fill(pix, x - 36 + (int)MIN(travel.marker, 30u), y, 2, 7, color);
         return 5;
      }
      fraction = menu_setting_meter_preview(entry, &preview);
      if (fraction >= 0.0f && fraction <= 1.0f)
      {
         if (preview)
         {
            if (entry->enum_idx <= MENU_ENUM_LABEL_VALUE_PICKER_PALETTE)
            {
               if (entry->enum_idx == MENU_ENUM_LABEL_VALUE_PICKER_PALETTE)
               {
                  int j;
                  for (j = -2; j <= 2; j++)
                     if (j)
                        pix16_fill(pix, x - 23 + j * 7, y + 1, 5, 5,
                              pix->conv(menu_picker_neighbor(j)));
               }
               pix16_fill(pix, x - 24, y, 7, 7, color);
               pix16_fill(pix, x - 23, y + 1, 5, 5, pix->conv(preview));
               return entry->enum_idx == MENU_ENUM_LABEL_VALUE_PICKER_PALETTE ? 6 : 4;
            }
            menu_picker_track(entry, x - 36 - pix->view_x, y + 3 - pix->view_y,
                  32, 5, (int)(fraction * 30 + 0.5f), 2);
            pix16_picker_gradient(pix, entry, preview, x - 36, y + 1);
            pix16_fill(pix, x - 36 + (int)(fraction * 30 + 0.5f), y, 2, 7, color);
         }
         else
         {
            bool gain = menu_setting_is_gain(entry);
            unsigned lit = menu_setting_meter_steps(entry, fraction, 8);
            int handle = menu_slider_track(entry, x - 36 - pix->view_x,
                  y + 3 - pix->view_y, 32, 5, fraction);
            if (handle >= 0)
               pix16_fill(pix, x - 36 + handle, y + 6, 2, 1, color);
            if (gain)
               pix16_fill(pix, x - 13, y, 1, 6, color);
            for (i = 0; i < 8; i++)
               pix16_fill(pix, x - 36 + (int)i * 4 + (gain ? (i < 6 ? -1 : 1) : 0),
                     y + (i < lit ? 0 : 4), 3, i < lit ? 5 : 1, color);
         }
         return 5;
      }
   }
   return 0;
}

/* Show physical positions in a fixed order, independent of OK/Back swaps. */
static void pix16_button_preview(pix16_t *pix, int x, int y,
      unsigned style, uint16_t color)
{
   if (style == MENU_BUTTONS_AUTO)
   {
      /* The preview follows the pad even while the guide shows keys. */
      style = menu_state_get_ptr()->legend_family;
      pix->preview_family = style + 1;
      if (style >= MENU_BUTTONS_AUTO)
      {
         pix16_glyph(pix, x + 7, y, '?', color, 1);
         return;
      }
   }
   pix16_face_icon(pix, x, y - 1, style == MENU_BUTTONS_PLAYSTATION
         ? MENU_SYMBOL_CROSS : style == MENU_BUTTONS_XBOX ? MENU_SYMBOL_A : MENU_SYMBOL_B, style);
   pix16_face_icon(pix, x + 12, y - 1, style == MENU_BUTTONS_PLAYSTATION
         ? MENU_SYMBOL_CIRCLE : style == MENU_BUTTONS_XBOX ? MENU_SYMBOL_B : MENU_SYMBOL_A, style);
}

static void pix16_dropdown(pix16_t *pix, int right, int y, uint16_t color)
{
   bool current = pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_PALETTE;
   if (pix->entry.dropdown_id == MENU_ENUM_LABEL_MENU_PIX16_BUTTON_STYLE)
      pix16_button_preview(pix, right - 51, y, pix->entry.dropdown_value, color);
   else if (pix->entry.dropdown_id == MENU_ENUM_LABEL_MENU_PIX16_BACKGROUND
         || pix->entry.dropdown_id == MENU_ENUM_LABEL_MENU_PIX16_TRANSITION)
      pix16_effect_icon(pix, pix->entry.dropdown_id,
            pix->entry.dropdown_value, right - 48, y, color);
   else if (current || pix->entry.dropdown_id == MENU_ENUM_LABEL_MENU_PIX16_PALETTE)
   {
      unsigned index = current ? config_get_ptr()->uints.menu_pix16_palette
            : pix->entry.dropdown_value;
      const pix16_palette_t *t;
      int x = right - (current ? 36 : 54);
      if (index >= ARRAY_SIZE(pix16_palettes))
         return;
      t = &pix16_palettes[index];
      pix16_fill(pix, x, y, 7, 7, pix->conv(t->bg_dark));
      pix16_fill(pix, x + 7, y, 7, 7, pix->conv(t->bg_light));
      pix16_fill(pix, x + 14, y, 7, 7, pix->conv(t->sel_bot));
      pix16_fill(pix, x + 21, y, 7, 7, pix->conv(t->sel_top));
   }
   else
      menu_dropdown_draw(&pix->entry, pix, 0, right - 40,
            y + 3, 1, color, color, pix16_diagram_rect);
}

/* Measure only the visible twelve columns, once for both alignment and
 * label reservation. The value is borrowed from the current entry. */
static size_t pix16_draw_row_value(pix16_t *pix, const char *value,
      int left, int right, int y, uint16_t color, bool selected)
{
   size_t units;
   size_t cols;
   int width;
   const char *meter_sample;
   size_t key_cols = 0;

   if (pix->entry.bind_key)
   {
      uint64_t bits[10];
      unsigned w = menu_bind_key_pixels(pix->entry.bind_key, bits);
      int x = right - (int)w;
      int row, col;
      int top = y - 1;
      int start = MAX(0, pix->clip_x0 - x);
      int end = MIN((int)w, pix->clip_x1 - x);
      for (row = MAX(0, pix->clip_y0 - top); row < MIN(10, pix->clip_y1 - top); row++)
      {
         uint16_t *dst = pix->fb + (size_t)(top + row - pix->fb_y) * pix->fb_stride;
         for (col = start; col < end; col++)
            if (bits[row] & (UINT64_C(1) << (w - col - 1)))
               dst[x + col - pix->fb_x] = color;
      }
      key_cols = (w + 3 + PIX16_GLYPH_W - 1) / PIX16_GLYPH_W;
      if (string_is_empty(value))
         return key_cols;
      right = x - 3;
   }

   /* File badges and formatted metadata already have an ASCII
    * column count. Hidden badges never reach this function. */
   if ((pix->entry.file_metadata
            || !(pix->entry.flags & MENU_ENTRY_FLAG_VALUE_ENABLED))
         && pix->entry.spacing && pix->entry.spacing <= 12)
   {
      cols = pix->entry.spacing;
      pix16_text(pix, right - (int)cols * 2 * PIX16_UNIT_W, y, value, color, 1, 0);
      return cols;
   }

   if (menu_entry_is_settings_link(&pix->entry))
   {
      int i;
      /* Fill the focused arrow, leaving the other links open. */
      for (i = 0; i < 4; i++)
      {
         int x = right - 5 + i;
         if (selected || i == 3)
            pix16_fill(pix, x, y + i, 1, 7 - 2 * i, color);
         else
         {
            pix16_fill(pix, x, y + i, 1, 1, color);
            pix16_fill(pix, x, y + 6 - i, 1, 1, color);
         }
      }
      return 1;
   }

   /* Keep the modifier exception visible beside a keyboard bind. */
   {
      size_t limit = (pix->entry.enum_idx >= MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_BEGIN
            && pix->entry.enum_idx < MENU_ENUM_LABEL_INPUT_HOTKEY_BIND_END)
            ? 36 : 24;
      limit -= key_cols * 2;
      units = pix16_measure_units(value, limit);
      if (units > limit)
         units = limit;
      cols  = (units + 1) / 2;
      width = (int)units * PIX16_UNIT_W;
   }
   pix16_text_fit(pix, right - width, y, value, color, cols);
   if (key_cols)
      return cols + key_cols;
   if (pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_BUTTON_STYLE
         && right - width - left >= 15 * PIX16_GLYPH_W)
   {
      pix16_button_preview(pix, right - width - 30, y, pix->buttons, color);
      return cols + 4;
   }
   if ((pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_BACKGROUND
            || pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_TRANSITION)
         && right - width - left >= 14 * PIX16_GLYPH_W)
   {
      pix16_effect_icon(pix, pix->entry.enum_idx,
            pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_TRANSITION
               ? pix->transition : pix->background, right - width - 24, y, color);
      return cols + 3;
   }
   if (pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_PIX16_PALETTE
         && right - width - left >= 16 * PIX16_GLYPH_W)
   {
      pix16_dropdown(pix, right - width, y, color);
      return cols + 5;
   }
   if (pix->entry.setting_type == ST_DIR && menu_directory_settings_active()
         && right - width - left >= 14 * PIX16_GLYPH_W)
   {
      int x = right - width - 12;
      pix16_fill(pix, x, y, 4, 1, color);
      pix16_fill(pix, x, y + 1, 9, 1, color);
      pix16_fill(pix, x, y + 3, 9, 4, color);
      return cols + 2;
   }
   if (units > 24 && !menu_setting_has_fixed_diagram(&pix->entry))
      return cols;
   if (menu_picker_channel(&pix->entry))
      cols = MAX(cols, 3);
   else if (menu_shader_slider(&pix->entry))
      cols = MAX(cols, pix->entry.spacing);
   else if (selected && (meter_sample = menu_setting_meter_sample(pix->entry.enum_idx)))
   {
      size_t reserve = pix16_measure_units(meter_sample, 24);
      cols = MAX(cols, (MIN(reserve, 24u) + 1) / 2);
   }
   else if (selected && menu_setting_needs_five_chars(pix->entry.enum_idx))
      cols = MAX(cols, 5);
   else if (selected && menu_setting_is_runahead_count(pix->entry.enum_idx))
      cols = MAX(cols, 2);
   else if (selected && menu_setting_is_overlay_position(pix->entry.enum_idx))
      cols = MAX(cols, 6);
   else if (selected && (menu_analog_label(pix->entry.enum_idx) == MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY
         || pix->entry.enum_idx == MENU_ENUM_LABEL_INPUT_RUMBLE_GAIN))
      cols = MAX(cols, 4);
   else if (selected && pix->entry.enum_idx == MENU_ENUM_LABEL_MENU_TICKER_SPEED)
      cols = MAX(cols, 5);
   return cols + pix16_setting_indicator(pix, left, right, y, cols, color, selected);
}

/* Keep the selection on screen */
static size_t pix16_scroll_begin(size_t selection, size_t count, size_t rows,
      size_t begin)
{
   if (rows == 0)
      return 0;
   if (selection < begin)
      begin = selection;
   else if (selection >= begin + rows)
      begin = selection - rows + 1;
   if (count <= rows)
      begin = 0;
   else if (begin > count - rows)
      begin = count - rows;

   return begin;
}

static size_t pix16_scroll(size_t selection, size_t count, size_t rows)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->entries.begin = pix16_scroll_begin(selection, count, rows,
         menu_st->entries.begin);
   return menu_st->entries.begin;
}

/* Use the same rounding for drawing and dragging. On dense lists
 * reserve the two endpoints for the first and last viewport so that
 * one pixel in from either end corresponds to one hidden row. */
static size_t pix16_scroll_scale(size_t pos, size_t from, size_t to, bool dense)
{
   if (!pos || !from)
      return 0;
   if (pos >= from)
      return to;
   if (dense && from > 2 && to >= 2)
      return 1 + (size_t)(((uint64_t)(pos - 1) * (to - 2)
            + (from - 2) / 2) / (from - 2));
   return (size_t)(((uint64_t)pos * to + from / 2) / from);
}

/* Register the track after the rows so it wins overlapping hit tests. */
static void pix16_scrollbar(pix16_t *pix, int right, int top, int track,
      size_t begin, size_t rows, size_t count, enum pix16_hit_kind target, bool jrpg)
{
   int th, ty;
   if (!rows || !count || track <= 4)
      return;
   /* Wheel navigation also belongs to lists that fit on screen.
    * Only a visible track should capture a touch pan. */
   pix->wheel_list = target == PIX16_HIT_ENTRY;
   pix->scroll_count = count;
   pix->scroll_rows = rows;
   if (count <= rows)
      return;
   th = (int)((uint64_t)track * rows / count);
   if (th < 4)
      th = 4;
   ty = top + (int)pix16_scroll_scale(begin, count - rows, track - th,
         count - rows > (size_t)(track - th));
   pix->scroll_top = top;
   pix->scroll_track = track;
   pix->scroll_thumb_y = ty;
   pix->scroll_thumb_h = th;
   pix16_hit_add(pix, right - 10, top, 12, track, PIX16_HIT_SCROLL, target);
   pix16_fill(pix, right - 4, top, 1, track,
         pix->colors[jrpg ? PIX16_C_J_EDGE : PIX16_C_LAVENDER]);
   pix16_fill(pix, right - 5, ty, 3, th,
         pix->colors[jrpg ? PIX16_C_J_GOLD : PIX16_C_YELLOW]);
}

/* ------------------------------------------------------------------
 * Screen sections
 * ------------------------------------------------------------------ */

static void pix16_draw_clock(pix16_t *pix, int right_x, int y,
      uint16_t color)
{
   char buf[16];
   time_t now   = time(NULL);
   struct tm *t = localtime(&now);
   if (!t)
      return;
   strftime(buf, sizeof(buf), "%H:%M", t);
   pix16_text(pix, right_x - pix16_text_w(buf), y,
         buf, color, 1, 0);
}

/* The options screen's top bar: every tab but LISTS (that is the
 * systems screen), then a BACK button */
static int pix16_opt_tabs(int *out)
{
   int i, n = 0;
   for (i = 0; i < PIX16_TAB_COUNT; i++)
      if (i != PIX16_TAB_LISTS)
         out[n++] = i;
   return n;
}

static int pix16_opt_pos(int tab)
{
   int order[PIX16_TAB_COUNT];
   int i, n = pix16_opt_tabs(order);
   for (i = 0; i < n; i++)
      if (order[i] == tab)
         return i;
   return 0;
}

static void pix16_draw_tab_bar(pix16_t *pix, int active)
{
   int i;
   int gap = 4;
   int w   = (PIX16_FB_WIDTH - 2 * PIX16_SAFE - gap * (PIX16_TAB_COUNT - 1))
         / PIX16_TAB_COUNT;

   for (i = 0; i < PIX16_TAB_COUNT; i++)
   {
      int x          = PIX16_SAFE + i * (w + gap);
      int y          = PIX16_SAFE;
      const char *tn = pix16_msg(pix16_tabs[i].name);
      int tw         = pix16_text_w(tn);
      int text_x;

      pix16_hit_add(pix, x, y, w, PIX16_BAR_H, PIX16_HIT_TAB, i);
      if (i == active)
      {
         pix16_panel(pix, x, y, w, PIX16_BAR_H, pix->tab_color[i]);
         text_x = x + (w - tw) / 2;
         pix16_text(pix, text_x, y + 5, tn, pix->tab_fg[i], 1, 0);
      }
      else
      {
         pix16_panel(pix, x, y, w, PIX16_BAR_H, pix->colors[PIX16_C_PANEL]);
         /* colour "gem" so each tab keeps its identity */
         pix16_fill(pix, x + 4, y + 6, 6, 6, pix->tab_color[i]);
         text_x = x + 4 + 6 + (w - 10 - tw) / 2;
         pix16_text(pix, text_x, y + 5, tn, pix->colors[PIX16_C_TEXT_DIM], 1, 0);
      }
   }
}

static void pix16_draw_title_bar(pix16_t *pix, const char *title,
      uint16_t bg, uint16_t fg, bool scroll)
{
   int x         = PIX16_SAFE;
   int y         = PIX16_SAFE;
   int w         = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   size_t max_ch = (size_t)((w - 12) / PIX16_GLYPH_W);

   pix16_panel(pix, x, y, w, PIX16_BAR_H, bg);
   /* capitals as drawn, from the title itself */
   pix->text_upper = true;
   pix16_text_ticker(pix, x + 6, y + 5, title ? title : "", fg, max_ch, scroll);
   pix->text_upper = false;
}

static void pix16_draw_footer(pix16_t *pix, bool at_root)
{
   int y = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H;
   (void)at_root;
   pix16_draw_guide(pix, PIX16_SAFE,
         PIX16_FB_WIDTH - PIX16_SAFE - 6 * PIX16_GLYPH_W - 4, y, false);
   pix16_draw_clock(pix, PIX16_FB_WIDTH - PIX16_SAFE, y + 1,
         pix->colors[PIX16_C_TEXT_DIM]);
}

/* Generic list: rows with a highlighted, tab-coloured selection */
static void pix16_draw_browser_status(pix16_t *pix, enum msg_hash_enums message, int x, int y, int w, int h,
      uint16_t color)
{
   const char *msg = pix16_msg(message);
   size_t cols = (size_t)w / PIX16_GLYPH_W;
   pix16_text_fit(pix, x + (w - pix16_text_w_max(msg, cols)) / 2,
         y + (h - PIX16_GLYPH_H) / 2, msg, color, cols);
}

static void pix16_group_mark(pix16_t *pix, const menu_rows_t *list,
      menu_settings_span_t *run, size_t i, size_t limit, size_t selection,
      int x, int y, int h, uint16_t accent, uint16_t dim)
{
   int top, bottom;
   bool active;
   if (i >= run->end)
      menu_settings_group_span(list, i, limit, i, run);
   top    = i == run->first && !run->above ? 2 : 0;
   bottom = i + 1 == run->end && !run->below ? 2 : 0;
   active = selection >= run->first && selection < run->end;
   pix16_fill(pix, x, y + top, 1, h - top - bottom, active ? accent : dim);
   if (active)
   {
      if (top)
         pix16_fill(pix, x + 1, y + top, 2, 1, accent);
      if (bottom)
         pix16_fill(pix, x + 1, y + h - bottom - 1, 2, 1, accent);
   }
}

static const struct pix16_art *pix16_art_get(pix16_t *pix, const char *base);
static void pix16_art_draw(pix16_t *pix, const struct pix16_art *art,
      int bx, int by, int bw, int bh);

/* Use the tile cache, including user overrides and cached misses. */
#include "pix16_dot_art.inc"

/* The generator sorts ASCII asset names case-insensitively. A core
 * display name may have a trailing implementation in parentheses. */
static size_t pix16_dot_find(const char *name, size_t len)
{
   size_t lo = 0, hi = ARRAY_SIZE(pix16_dot_programs);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      const char *key = pix16_dot_programs[mid].name;
      int diff = menu_art_name_compare(name, len, key);
      if (!diff)
         return mid;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return ARRAY_SIZE(pix16_dot_programs);
}

static const char *pix16_core_art_name(const char *display)
{
   size_t i;
   const char *suffix;
   unsigned platform;
   if (string_is_empty(display))
      return NULL;
   i = pix16_dot_find(display, (size_t)-1);
   if (i < ARRAY_SIZE(pix16_dot_programs))
      return pix16_canonical_key(pix16_dot_programs[i].name);

   {
      const char *alias = menu_core_playlist_alias(display);
      if (alias)
         return alias;
   }
   platform = menu_core_platform(display);
   if (platform)
      return pix16_canonical_key(menu_platform_names[platform]);
   suffix = strstr(display, " (");
   if (suffix)
   {
      i = pix16_dot_find(display, suffix - display);
      if (i < ARRAY_SIZE(pix16_dot_programs))
         return pix16_canonical_key(pix16_dot_programs[i].name);
   }
   return menu_core_family(display);
}

static int pix16_core_icon(pix16_t *pix, const struct menu_row *row,
      int x, int y, int width, int height)
{
   const char *name;
   const struct pix16_art *art;
   if (!menu_core_art_row(row->type) || width < height + 10 * PIX16_GLYPH_W)
      return 0;
   name = pix16_core_art_name(row->alt);
   if (!name || !(art = pix16_art_get(pix, name)))
      return 0;
   pix16_art_draw(pix, art, x, y, height, height - 1);
   return height + 3;
}

static void pix16_draw_list(pix16_t *pix, int x, int y, int w, int h,
      uint16_t hl_bg, uint16_t hl_fg, bool split)
{
   size_t i, begin, rows, count;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   menu_settings_span_t group = {0};
   size_t group_limit         = 0;
   size_t selection           = menu_st->selection_ptr;
   int inner_x                = x + 4;
   int inner_w                = w - 8;
   int row_y;

   pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);

   count = list ? list->size : 0;
   rows  = (size_t)((h - 8) / PIX16_ROW_H);
   /* a network list still loading holds the previous screen's entries */
   if (menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH)
      count = 0;

   if (list && list->browser_status
         && !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH))
   {
      if (count < rows)
         pix16_draw_browser_status(pix, (enum msg_hash_enums)list->browser_status, inner_x, y + (int)count * PIX16_ROW_H,
               inner_w, h - (int)count * PIX16_ROW_H, pix->colors[PIX16_C_VALUE]);
      if (!count)
         return;
   }
   if (count == 0)
   {
      pix16_text(pix, inner_x + 12, y + 4 + 4,
            pix16_msg(menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH
               ? MSG_LOADING : MSG_PIX16_NO_ITEMS),
            pix->colors[PIX16_C_VALUE], 1, 0);
      return;
   }

   begin = pix16_scroll(selection, count, rows);
   if (selection < count && menu_has_settings_groups(pix16_menu_stack(), MENU_SETTINGS_TAB))
      group_limit = MIN(count, begin + rows);
   row_y = y + 4;

   for (i = begin; i < count && i < begin + rows; i++, row_y += PIX16_ROW_H)
   {
      bool selected    = (i == selection);
      const char *label;
      const char *value;
      size_t value_len = 0;
      size_t max_label;
      uint16_t fg, val_fg;

      int inset = 12;
      int text_y = row_y + (PIX16_ROW_H - 7) / 2;
      pix16_hit_add(pix, inner_x, row_y, inner_w, PIX16_ROW_H, PIX16_HIT_ENTRY, i);
      label = pix16_list_row(pix, list, i, split, &value);

      if (selected)
      {
         pix16_fill(pix, inner_x, row_y, inner_w, PIX16_ROW_H - 1, hl_bg);
         pix16_cursor(pix, inner_x + 3, text_y, hl_fg);
         fg     = hl_fg;
         val_fg = hl_fg;
      }
      else
      {
         fg     = pix->colors[PIX16_C_TEXT_DIM];
         val_fg = pix->colors[PIX16_C_VALUE];
      }

      if (group_limit)
         pix16_group_mark(pix, list, &group, i, group_limit, selection,
               inner_x + 9, row_y,
               PIX16_ROW_H, selected ? hl_fg : hl_bg, pix->colors[PIX16_C_TEXT_DIM]);

      inset += pix16_core_icon(pix, &list->list[i], inner_x + 12,
            row_y, inner_w - 16, PIX16_ROW_H);
      if (pix->entry.bind_key || !string_is_empty(value))
         value_len = pix16_draw_row_value(pix, value, inner_x + inset,
               inner_x + inner_w - 4, text_y, val_fg, selected);

      if (pix->entry.flags & MENU_ENTRY_FLAG_CHECKED)
         value_len = pix16_checked_mark(pix, inner_x + inner_w - 4,
               value_len, text_y, val_fg);

      if (pix->entry.dropdown_id != MSG_UNKNOWN && inner_w >= 16 * PIX16_GLYPH_W)
      {
         pix16_dropdown(pix, inner_x + inner_w - 4, text_y, val_fg);
         value_len = 7;
      }

      max_label = (size_t)((inner_w - inset - 4
               - (value_len ? (int)(value_len + 1) * PIX16_GLYPH_W : 0))
               / PIX16_GLYPH_W);
      pix16_list_label(pix, inner_x + inset, text_y, label, fg,
            max_label, selected);
   }

   pix16_scrollbar(pix, x + w, y + 4, (int)rows * PIX16_ROW_H,
         begin, rows, count, PIX16_HIT_ENTRY, false);
}

/* Word-wrapped text block; returns number of lines drawn */
#define PIX16_WRAP_MAX_COLS 127
/* Bytes of s that fit on one line of cols columns, broken at a space
 * or after a wide glyph */
static size_t pix16_wrap_line(const char *s, size_t cols)
{
   size_t n = 0, cut = 0, used = 0;
   bool full = false;
   while (s[n] && s[n] != '\n')
   {
      const char *p = s + n;
      uint32_t cp   = pix16_utf8_next(&p);
      int units     = pix16_cp_units(cp);
      if (used + units > cols * 2)
      {
         full = true;
         /* a character wider than the whole line still takes it,
          * or the text would never move on */
         if (n == 0)
            n = (size_t)(p - s);
         break;
      }
      if (cp == ' ')
         cut = n;
      used += units;
      n     = (size_t)(p - s);
      /* CJK has no spaces: any wide glyph ends a breakable run, as
       * does a zero-width space */
#ifdef HAVE_LANGEXTRA
      if (cp >= 0xE01 && cp <= 0xE5B)
      {
         /* Keep a leading vowel with its consonant and the following
          * signs with their base, even in text without spaces. */
         uint32_t next = pix16_utf8_next(&p);
         if ((cp < 0xE40 || cp > 0xE44) && !pix16_thai_mark(next)
               && next != 0xE30 && next != 0xE32 && next != 0xE33
               && next != 0xE45 && next != 0xE46)
            cut = n;
      }
      else
#endif
      if (units != 2)
         cut = n;
   }
   if (full && cut > 0)
      n = cut;
   return n;
}

static int pix16_wrap(pix16_t *pix, int x, int y, const char *s,
      uint16_t color, size_t cols, int max_lines, int line_h)
{
   int lines = 0;

   if (cols > PIX16_WRAP_MAX_COLS)
      cols = PIX16_WRAP_MAX_COLS;
   if (cols == 0)
      return 0;

   while (s && *s && lines < max_lines)
   {
      size_t n = pix16_wrap_line(s, cols);

      if (!pix)
         ; /* counting only */
      else if (lines == max_lines - 1 && s[n] && s[n] != '\n')
         pix16_text_fit(pix, x, y, s, color, cols); /* last line: ".." */
      else
      {
         /* drawn from the string itself, the line's glyphs only */
         size_t glyphs = pix16_glyphs_in(s, n);
         if (glyphs)
            pix16_text(pix, x, y, s, color, 1, glyphs);
      }

      s += n;
      /* one newline ends the line; a second one is a blank line */
      while (*s == ' ')
         s++;
      if (*s == '\n')
         s++;
      y += line_h;
      lines++;
   }
   return lines;
}

/* Text that needs more lines than the box has: rests on the first
 * lines, then slides up a line at a time, rests on the last and loops.
 * Reduced motion keeps the cut with ".." */
#define PIX16_VTICK_WAIT_MS  2500
#define PIX16_VTICK_STEP_MS  1800
#define PIX16_VTICK_SLIDE_MS 400
static int pix16_wrap_scroll(pix16_t *pix, int x, int y,
      const char *head, uint16_t head_color, const char *body,
      uint16_t color, size_t cols, int max_lines, int line_h)
{
   /* head (may be NULL) then body, each from its own string, as if
    * joined by a newline */
   const char *seg[2];
   uint16_t seg_color[2];
   int nseg = 0, g, total = 0, steps, k, i = 0, off = 0, top = y;
   int cx0, cy0, cx1, cy1;
   retro_time_t ms, cycle, m;

   if (cols > PIX16_WRAP_MAX_COLS)
      cols = PIX16_WRAP_MAX_COLS;
   if (head)
   {
      seg[nseg]         = head;
      seg_color[nseg++] = head_color;
   }
   seg[nseg]         = body;
   seg_color[nseg++] = color;
   for (g = 0; g < nseg; g++)
      total += pix16_wrap(NULL, 0, 0, seg[g], 0, cols, 64, 0);
   if (pix->reduced_motion || total <= max_lines || cols == 0)
   {
      int lines = 0;
      for (g = 0; g < nseg && lines < max_lines; g++)
         lines += pix16_wrap(pix, x, y + lines * line_h, seg[g],
               seg_color[g], cols, max_lines - lines, line_h);
      return lines;
   }

   steps = total - max_lines;
   ms    = pix16_tick_ms(pix, seg[0], x, y);
   cycle = 2 * PIX16_VTICK_WAIT_MS + (retro_time_t)steps * PIX16_VTICK_STEP_MS;
   m     = ms % cycle;
   k     = 0;
   if (m >= PIX16_VTICK_WAIT_MS)
   {
      retro_time_t p = m - PIX16_VTICK_WAIT_MS;
      retro_time_t t = p % PIX16_VTICK_STEP_MS;
      k = (int)(p / PIX16_VTICK_STEP_MS) + 1;
      if (k > steps)
         k = steps;
      else if (t < PIX16_VTICK_SLIDE_MS)
      {
         k--;
         off = (int)(t * line_h / PIX16_VTICK_SLIDE_MS);
      }
   }

   cx0 = pix->clip_x0; cy0 = pix->clip_y0;
   cx1 = pix->clip_x1; cy1 = pix->clip_y1;
   pix16_clip_set(pix, cx0, top > cy0 ? top : cy0, cx1,
         top + max_lines * line_h < cy1 ? top + max_lines * line_h : cy1);
   y -= off;
   for (g = 0; g < nseg; g++)
   {
      const char *s = seg[g];
      for (; i < k + max_lines + (off ? 1 : 0) && *s; i++)
      {
         size_t n = pix16_wrap_line(s, cols);
         if (i >= k)
         {
            size_t glyphs = pix16_glyphs_in(s, n);
            if (glyphs)
               pix16_text(pix, x, y, s, seg_color[g], 1, glyphs);
            y += line_h;
         }
         s += n;
         while (*s == ' ')
            s++;
         if (*s == '\n')
            s++;
      }
   }
   pix->clip_x0 = cx0; pix->clip_y0 = cy0;
   pix->clip_x1 = cx1; pix->clip_y1 = cy1;
   return max_lines;
}

static void pix16_draw_desc(pix16_t *pix, int x, int y, int w,
      const char *text)
{
   pix16_panel(pix, x, y, w, PIX16_DESC_H, pix->colors[PIX16_C_PAPER]);
   if (!string_is_empty(text))
      pix16_wrap_scroll(pix, x + 5, y + 3, NULL, 0, text,
            pix->colors[PIX16_C_DARK_TEXT],
            (size_t)((w - 10) / PIX16_GLYPH_W), 2, 10);
}

static void pix16_art_free_all(pix16_t *pix)
{
   size_t i;
   free(pix->art_scratch);
   pix->art_scratch = NULL;
   for (i = 0; i < PIX16_ART_BUCKETS; i++)
   {
      struct pix16_art *art = pix->arts[i];
      while (art)
      {
         struct pix16_art *next = art->next;
         free(art);
         art = next;
      }
      pix->arts[i] = NULL;
   }
}

/* A Dot-Art icon (pixel art drawn at 32x32 and scaled up to 256x256)
 * back to its own pixels, trimmed to what is drawn and scaled by the
 * largest whole number that fits the tile's icon area */
#define PIX16_DOT 32
/* Most standard Dot-Art cells are solid. Compare whole rows so the
 * compiler can check several pixels at once. */
static INLINE bool pix16_solid_cell(const uint32_t *src, unsigned stride, unsigned size)
{
   unsigned i, j;
   uint32_t pixel = *src;
   for (j = 0; j < size; j++)
   {
      const uint32_t *row = src + j * stride;
      uint32_t diff = 0;
      for (i = 0; i < size; i++)
         diff |= row[i] ^ pixel;
      if (diff)
         return false;
   }
   return true;
}

/* Pack the key, aligned 16-bit pixels and byte mask into one cache
 * entry. A miss stores only the key. Callers check the key length. */
static struct pix16_art *pix16_art_alloc(const char *name, size_t len,
      unsigned width, unsigned height)
{
   size_t key_bytes = len + 1;
   size_t base = sizeof(struct pix16_art) + key_bytes;
   size_t stride = sizeof(uint16_t) + 1;
   size_t pixels;
   struct pix16_art *art;

   if (width && height)
      base += key_bytes & 1;
   if (height && width > ((size_t)-1 - base) / stride / height)
      return NULL;
   pixels = (size_t)width * height;
   art = (struct pix16_art*)malloc(base + pixels * stride);
   if (!art)
      return NULL;
   memcpy(art + 1, name, len + 1);
   art->generated_logo = false;
   art->w = width;
   art->h = height;
   art->px = pixels ? (uint16_t*)((uint8_t*)art + base) : NULL;
   art->mask = pixels ? (uint8_t*)(art->px + pixels) : NULL;
   return art;
}

/* A blank or undersized image is a cacheable miss. Only allocation
 * failure needs a retry. */
static bool pix16_art_from_dot_art(pix16_t *pix, struct pix16_art **out,
      const char *name, size_t len, struct texture_image *ti, unsigned side)
{
   struct pix16_art *art;
   /* the sprite is averaged down inside the decoded image: block
    * (x, y) is stored at y * side + x, never past the first of its own
    * source pixels, so nothing still to be read is overwritten */
   uint32_t *sprite = ti->pixels;
   unsigned bw = ti->width / side, bh = ti->height / side;
   unsigned x, y, x0 = side, y0 = side, x1 = 0, y1 = 0, w, h;
   /* Compare the alpha sum directly, including for non-square cells. */
   const uint64_t threshold = (uint64_t)bw * bh * 110;

   if (!bw || !bh)
      return true;
   for (y = 0; y < side; y++)
      for (x = 0; x < side; x++)
      {
         uint32_t pixel;
         const uint32_t *src = ti->pixels + (size_t)y * bh * ti->width + x * bw;
         if (bw == bh && (bw == 1
                  || (bw == 8 && pix16_solid_cell(src, ti->width, 8))
                  || (bw == 4 && pix16_solid_cell(src, ti->width, 4))
                  || (bw == 2 && pix16_solid_cell(src, ti->width, 2))))
            pixel = (*src >> 24) < 110 ? 0 : *src | 0xff000000u;
         else
         {
            unsigned i, j;
            uint32_t r = 0, g = 0, b = 0, a = 0;
            for (j = 0; j < bh; j++)
               for (i = 0; i < bw; i++)
               {
                  uint32_t c = src[j * ti->width + i];
                  unsigned alpha = c >> 24;
                  a += alpha;
                  r += ((c >> 16) & 0xff) * alpha;
                  g += ((c >>  8) & 0xff) * alpha;
                  b += ( c        & 0xff) * alpha;
               }
            pixel = a < threshold ? 0 : 0xff000000u
                  | ((r / a) << 16) | ((g / a) << 8) | (b / a);
         }
         sprite[y * side + x] = pixel;
         if (!pixel)
            continue;
         if (x < x0)
            x0 = x;
         if (y < y0)
            y0 = y;
         if (x > x1)
            x1 = x;
         if (y > y1)
            y1 = y;
      }
   if (x1 < x0)
      return true;
   w = x1 - x0 + 1;
   h = y1 - y0 + 1;
   /* kept at the size it was drawn: the blit fits it to the tile, so a
    * wide flat console and a tall one end up the same visual size */
   art = pix16_art_alloc(name, len, w, h);
   if (!art)
      return false;
   *out = art;
   for (y = 0; y < art->h; y++)
      for (x = 0; x < art->w; x++)
      {
         uint32_t c = sprite[(y0 + y) * side + x0 + x];
         art->mask[y * art->w + x] = c ? 2 : 0;
         art->px[y * art->w + x]   = pix->conv(c | 0xFF000000u);
      }
   return true;
}

static void pix16_order_refresh(pix16_t *pix);
static const char *pix16_icon_of(const char *playlist);


static struct pix16_art *pix16_sprite_alloc(pix16_t *pix, const char *name,
      size_t len, unsigned width, unsigned height)
{
   unsigned i, pixels = width * height;
   uint16_t black = pix->conv(0xff000000u);
   struct pix16_art *art = pix16_art_alloc(name, len, width, height);
   if (!art)
      return NULL;
   memset(art->mask, 0, pixels);
   for (i = 0; i < pixels; i++)
      art->px[i] = black;

   return art;
}

#include "pix16_core_sprites.inc"

/* Native Dot-Art consists entirely of opaque rectangles. Their union
 * determines the crop without first drawing a 32x32 ARGB image. */
static struct pix16_art *pix16_dot_build(pix16_t *pix, size_t index,
      const char *name, size_t len)
{
   const uint32_t *boxes = pix16_dot_boxes + pix16_dot_programs[index].start;
   unsigned count = pix16_dot_programs[index].count;
   unsigned left = PIX16_DOT, top = PIX16_DOT, right = 0, bottom = 0;
   unsigned i;
   struct pix16_art *art;

   for (i = 0; i < count; i++)
   {
      uint32_t box = boxes[i];
      unsigned x = box & 31, y = (box >> 5) & 31;
      unsigned xend = x + 1 + ((box >> 10) & 31);
      unsigned yend = y + 1 + ((box >> 15) & 31);
      if (x < left) left = x;
      if (y < top) top = y;
      if (xend > right) right = xend;
      if (yend > bottom) bottom = yend;
   }
   if (!count || right > PIX16_DOT || bottom > PIX16_DOT)
      return NULL;
   art = pix16_sprite_alloc(pix, name, len, right - left, bottom - top);
   if (!art)
      return NULL;
   for (i = 0; i < count; i++)
   {
      uint32_t box = boxes[i];
      uint16_t color = pix->conv(pix16_dot_colors[box >> 20] | 0xff000000u);
      unsigned x = (box & 31) - left, y = ((box >> 5) & 31) - top;
      unsigned w = 1 + ((box >> 10) & 31), h = 1 + ((box >> 15) & 31);
      unsigned row, col;
      for (row = y; row < y + h; row++)
      {
         unsigned at = row * art->w + x;
         for (col = 0; col < w; col++)
         {
            art->px[at + col] = color;
            art->mask[at + col] = 2;
         }
      }
   }
   return art;
}

/* Pixel lettering and the main-menu emblem. Each row describes the
 * left half of the symmetric emblem or one five-column letter. */
static unsigned pix16_logo_ink(int x, int y)
{
   static const uint16_t emblem[] = {
      0x020, 0x010, 0x27f, 0x2e7, 0x2e7,
      0x3ff, 0x0ff, 0x030, 0x060
   };
   static const uint8_t letters[][7] = {
      {30,17,17,30,20,18,17}, /* R */
      {31,16,16,30,16,16,31}, /* E */
      {31, 4, 4, 4, 4, 4, 4}, /* T */
      {14,17,17,17,17,17,14}, /* O */
      {14,17,17,31,17,17,17}, /* A */
      {15,16,16,16,16,16,15}, /* C */
      {17,17,17,31,17,17,17}  /* H */
   };
   static const uint8_t title[] = {0,1,2,0,3,4,0,5,6};
   int dx = x < 112 ? 111 - x : x - 112;
   if (y >= 6 && y < 51)
   {
      int row = (y - 6) / 5;
      if (dx < 50 && (emblem[row] & (1 << (dx / 5))))
         return y < 20 ? 1 : (y < 34 ? 2 : 3);
      /* Three stepped wings on either side. */
      if (y >= 21 && y < 41 && (y - 21) % 8 < 4
            && dx >= 58 && dx < 102 - (y - 21) / 8 * 12)
         return 4 + (y - 21) / 8;
   }
   if (y >= 62 && y < 90 && x >= 6 && x < 218)
   {
      int col = (x - 6) / 4;
      int row = (y - 62) / 4;
      if (letters[title[col / 6]][row] & (16 >> (col % 6)))
         return row == 0 ? 1 : (row < 3 ? 4 : (row < 5 ? 5 : 6));
   }
   return 0;
}

static struct pix16_art *pix16_boot_logo(pix16_t *pix, const char *name, size_t len)
{
   static const uint32_t colors[] = {
      0, 0xfffff8ce, 0xff81fff7, 0xff27c6f5,
      0xffffea77, 0xffffbd38, 0xffff852b, 0xff932d45, 0xff10132f
   };
   uint16_t palette[ARRAY_SIZE(colors)];
   struct pix16_art *art = pix16_sprite_alloc(pix, name, len, 224, 100);
   unsigned i;
   int x, y;
   if (!art)
      return NULL;
   art->generated_logo = true;
   for (i = 1; i < ARRAY_SIZE(colors); i++)
      palette[i] = pix->conv(colors[i]);
   for (y = 0; y < 100; y++)
      for (x = 0; x < 224; x++)
      {
         unsigned ink = pix16_logo_ink(x, y);
         if (!ink && pix16_logo_ink(x, y - 3))
            ink = 7;
         if (!ink && (pix16_logo_ink(x - 2, y) || pix16_logo_ink(x + 2, y)
                  || pix16_logo_ink(x, y + 2) || pix16_logo_ink(x, y - 5)))
            ink = 8;
         if (ink)
         {
            i = y * art->w + x;
            art->px[i] = palette[ink];
            art->mask[i] = ink < 7 ? 2 : 1;
         }
      }
   return art;
}

/* Tiles borrow entries until video reset. Inserting another icon must
 * never move them. A cached entry without pixels records a miss. */
static const struct pix16_art *pix16_art_load(pix16_t *pix,
      const char *playlist_base, bool custom)
{
   settings_t *settings;
   char local_path[256];
   char *path = local_path;
   struct texture_image ti;
   struct pix16_art *art;
   size_t i, n, bucket;
   bool ok;

   /* System names often share a vendor prefix. Sample the middle
    * and end too, then check the full key on collisions. */
   n = strlen(playlist_base);
   bucket = n ? (n * 7 + (unsigned char)playlist_base[0] * 3
         + (unsigned char)playlist_base[n / 2] * 5
         + (unsigned char)playlist_base[n - 1]) % PIX16_ART_BUCKETS : 0;
   for (art = pix->arts[bucket]; art; art = art->next)
      if (art->custom == custom && string_is_equal((const char*)(art + 1), playlist_base))
         return art->px ? art : NULL;

   /* The caller may reuse its label buffer immediately after lookup. */
   if (n > (size_t)-1 - sizeof(*art) - 2)
      return NULL;
   if (!custom && playlist_base[0] != '@')
   {
      i = pix16_dot_find(playlist_base, (size_t)-1);
      if (i < ARRAY_SIZE(pix16_dot_programs) && pix16_dot_programs[i].count)
      {
         if (!(art = pix16_dot_build(pix, i, playlist_base, n)))
            return NULL;
         goto cache;
      }
   }
   if (!custom && !strncmp(playlist_base, "~core-", 6))
   {
      struct pix16_sprite_canvas canvas = {NULL, NULL, PIX16_DOT, PIX16_DOT, 0, 0};
      canvas.pix = pix;
      /* Measure the rectangles first, then draw into the cropped cache. */
      pix16_core_sprite(playlist_base + 6, &canvas);
      if (canvas.right <= canvas.left || canvas.bottom <= canvas.top
            || canvas.right > PIX16_DOT || canvas.bottom > PIX16_DOT)
         return NULL;
      art = pix16_sprite_alloc(pix, playlist_base, n,
            canvas.right - canvas.left, canvas.bottom - canvas.top);
      if (!art)
         return NULL;
      canvas.art = art;
      pix16_core_sprite(playlist_base + 6, &canvas);
      goto cache;
   }

   /* "@boot_logo": assets/pix16/boot_logo.png; a system: its icon in
    * the XMB Dot-Art theme, assets/xmb/dot-art/png/<system>.png */
   settings = config_get_ptr();
   if (!settings || string_is_empty(settings->paths.directory_assets))
      goto cache;
   {
      bool logo = playlist_base[0] == '@';
      const char *dir = settings->paths.directory_assets;
      const char *subdir = logo ? "pix16"
            : "xmb" PATH_DEFAULT_SLASH() "dot-art" PATH_DEFAULT_SLASH() "png";
      size_t capacity = MIN(sizeof(local_path), PATH_MAX_LENGTH);

      /* Allow both separators, the extension and the terminator.
       * Keep long custom asset paths off the render thread's stack. */
      if (n >= capacity || strlen(dir) + sizeof("/xmb/dot-art/png/.png") > capacity - n)
      {
         capacity = PATH_MAX_LENGTH;
         if (!(path = (char*)malloc(capacity)))
            return NULL;
      }
      fill_pathname_join_special_ext(path, dir, subdir,
            playlist_base + (logo ? 1 : 0), ".png", capacity);
   }

   memset(&ti, 0, sizeof(ti));
   ti.supports_rgba = false; /* ask for ARGB8888 */
   ok = path_is_valid(path) && image_texture_load(&ti, path);
   if (path != local_path)
      free(path);
   if (!ok || !ti.pixels || ti.pix10 || ti.fp16)
   {
      image_texture_free(&ti);
      goto cache;
   }

   if (playlist_base[0] != '@')
      ok = pix16_art_from_dot_art(pix, &art, playlist_base, n, &ti, PIX16_DOT);
   else
   {
      art = pix16_art_alloc(playlist_base, n, ti.width, ti.height);
      ok = art != NULL;
      if (ok)
      {
         size_t pixels = (size_t)ti.width * ti.height;
         for (i = 0; i < pixels; i++)
         {
            uint32_t c   = ti.pixels[i];
            /* Rec. 601 luma: the light lines of a logo, not the dark
             * plate it sits on, are what the glint runs over */
            unsigned l   = (((c >> 16) & 0xFF) * 77
                          + ((c >>  8) & 0xFF) * 150
                          + ( c        & 0xFF) * 29) >> 8;
            art->mask[i] = (c >> 24) < 0x80 ? 0
                  : (l >= PIX16_SHINE_LUMA ? 2 : 1);
            art->px[i]    = pix->conv(c | 0xFF000000);
         }
      }
   }
   image_texture_free(&ti);
   if (!ok)
      return NULL;
cache:
   /* Explicit picks prefer the installed PNG, but a saved name must
    * still resolve when the pack is absent or the file is unusable. */
   if (!art && custom)
   {
      i = pix16_dot_find(playlist_base, (size_t)-1);
      if (i < ARRAY_SIZE(pix16_dot_programs) && pix16_dot_programs[i].count)
         if (!(art = pix16_dot_build(pix, i, playlist_base, n)))
            return NULL;
   }
   if (!art && !custom && string_is_equal(playlist_base, "@boot_logo"))
      art = pix16_boot_logo(pix, playlist_base, n);

   /* Keep native Dot-Art and explicit overrides. The grouped Arcade tile
    * tries FBNeo next when Arcade.png is absent. */
   if (!art && !custom && playlist_base[0] != '@'
         && !string_is_equal_noncase(playlist_base, "Arcade"))
   {
      unsigned platform = menu_system_platform(playlist_base);
      if (platform)
      {
         memset(&ti, 0, sizeof(ti));
         ti.width = ti.height = MENU_ART_SIZE;
         if (!pix->art_scratch)
            pix->art_scratch = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE
                  * sizeof(*pix->art_scratch));
         ti.pixels = pix->art_scratch;
         if (!ti.pixels)
            return NULL;
         menu_system_icon_render(ti.pixels, platform, MENU_ART_SPRITE);
         ok = pix16_art_from_dot_art(pix, &art, playlist_base, n, &ti, 64);
         if (!ok)
            return NULL;
      }
   }

   if (!art && !(art = pix16_art_alloc(playlist_base, n, 0, 0)))
      return NULL;
   art->custom = custom;
   art->next = pix->arts[bucket];
   pix->arts[bucket] = art;
   return art->px ? art : NULL;
}

static const struct pix16_art *pix16_art_get(pix16_t *pix, const char *base)
{
   const char *icon = pix16_icon_of(base);
   return pix16_art_load(pix, string_is_empty(icon) ? base : icon, !string_is_empty(icon));
}

static void pix16_art_blit(pix16_t *pix, const struct pix16_art *art,
      int ox, int oy, unsigned dw, unsigned dh);

/* Centre the cropped sprite in its box using nearest-neighbour sampling. */
static void pix16_art_draw(pix16_t *pix, const struct pix16_art *art,
      int bx, int by, int bw, int bh)
{
   unsigned dw = art->w, dh = art->h;
   /* Every sprite is drawn the same height so the tiles look like one
    * set, whatever shape the console is; a very wide one is pulled back
    * in so it never spills out of the box */
   int zoom   = ((bh * 3 / 4) * 100) / (int)art->h;
   int ox, oy;

   if (zoom < 1)
      zoom = 1;
   if (((int)art->w * zoom + 50) / 100 > bw)
      zoom = (bw * 100) / (int)art->w;
   dw = (art->w * (unsigned)zoom + 50) / 100;
   dh = (art->h * (unsigned)zoom + 50) / 100;
   if ((int)dw > bw)
      dw = (unsigned)bw;
   if ((int)dh > bh)
      dh = (unsigned)bh;
   if (!dw || !dh)
      return;
   ox = bx + (bw - (int)dw) / 2;
   oy = by + (bh - (int)dh) / 2;

   pix16_art_blit(pix, art, ox, oy, dw, dh);
}

static void pix16_art_blit(pix16_t *pix, const struct pix16_art *art,
      int ox, int oy, unsigned dw, unsigned dh)
{
   int x, y, left, right, top, bottom;
   unsigned step, remainder, first, phase;
   left   = ox < pix->clip_x0 ? pix->clip_x0 - ox : 0;
   right  = ox + (int)dw > pix->clip_x1 ? pix->clip_x1 - ox : (int)dw;
   top    = oy < pix->clip_y0 ? pix->clip_y0 - oy : 0;
   bottom = oy + (int)dh > pix->clip_y1 ? pix->clip_y1 - oy : (int)dh;
   if (left >= right || top >= bottom)
      return;

   /* Round the 16.16 step up so exact source boundaries stay exact.
    * For x < dw <= 256 the excess is less than dw / 65536 <= 1 / dw,
    * the smallest possible gap to the next integer. */
   if (dw <= 256 && art->w <= 65535)
   {
      uint32_t dx = (((uint32_t)art->w << 16) + dw - 1) / dw;
      /* Even at width 65535, rounding adds less than dw to the
       * full span, so the exclusive end fits in 32 bits. */
      uint32_t stop = right * dx;
      for (y = top; y < bottom; y++)
      {
         unsigned sy = (unsigned)y * art->h / dh;
         size_t base = (size_t)sy * art->w;
         const uint8_t *mask = art->mask + base;
         const uint16_t *px = art->px + base;
         uint32_t u = left * dx;
         uint16_t *dst = pix->fb + (size_t)(oy + y - pix->fb_y) * pix->fb_stride
               + (ox + left - pix->fb_x);
         /* Enlarged sprites can sample the same source row twice.
          * Test its mask once while preserving each row's background. */
         if (dh > art->h && y + 1 < bottom &&
               (unsigned)(y + 1) * art->h / dh == sy)
         {
            uint16_t *next = dst + pix->fb_stride;
            for (; u < stop; dst++, next++, u += dx)
            {
               size_t si = u >> 16;
               if (mask[si])
                  *next = *dst = px[si];
            }
            y++;
            continue;
         }
         for (; u < stop; dst++, u += dx)
         {
            size_t si = u >> 16;
            if (mask[si])
               *dst = px[si];
         }
      }
      return;
   }

   /* Advance floor(x * width / dw) by its integer and fractional
    * parts. Start at the clipped column so the sampling grid stays put. */
   step      = art->w / dw;
   remainder = art->w % dw;
   first     = (unsigned)left * art->w / dw;
   phase     = (unsigned)left * art->w % dw;
   for (y = top; y < bottom; y++)
   {
      unsigned sy = (unsigned)y * art->h / dh;
      size_t si   = (size_t)sy * art->w + first;
      unsigned fraction = phase;
      uint16_t *dst = pix->fb + (size_t)(oy + y - pix->fb_y) * pix->fb_stride
            + (ox + left - pix->fb_x);
      for (x = left; x < right; x++, dst++)
      {
         if (art->mask[si])
            *dst = art->px[si];
         si += step;
         fraction += remainder;
         if (fraction >= dw)
         {
            fraction -= dw;
            si++;
         }
      }
   }
}

/* ------------------------------------------------------------------
 * Systems grid
 * ------------------------------------------------------------------ */

/* Display order: systems (playlists) first, then History, Favorites
 * and the rest */
#define PIX16_TOP_NONE ((size_t)-1)
#define PIX16_BAR_FOCUS(p) ((p)->gear_focus || (p)->power_focus || (p)->add_focus || (p)->order_focus)

/* Table and override strings outlive the draw. Only a shortened or
 * uppercased label needs the tile's own storage. */
static const char *pix16_tile_name(pix16_t *pix, const char *base,
      const char *renamed, char *buf, size_t len, uint16_t *bg, uint16_t *fg)
{
   const char *name = pix16_system_colors(pix, base, bg, fg);
   if (!string_is_empty(renamed))
      name = renamed;
   if (name)
   {
      if (strlen(name) < len)
         return name;
      strlcpy(buf, name, len);
   }
   else
   {
      const char *after = strrchr(base, '-');
      strlcpy(buf, (after && after[1] == ' ') ? after + 2 : base, len);
      pix16_utf8_upper(buf);
   }
   return buf;
}

/* the first rows of pix16_systems are the arcade boards */
#define PIX16_ARCADE_ROWS 5

/* Where each system's tile goes, as the + button set it up:
 * pix16_groups.txt in the config folder, one line per playlist,
 *    <playlist name> = HOME | ARCADE | <playlist it sits inside> */
typedef struct
{
   char member[NAME_MAX_LENGTH];
   char value[NAME_MAX_LENGTH];
   size_t head, next; /* bucket head and chain link, one-based */
} pix16_rule_t;
typedef struct
{
   pix16_rule_t *rows;
   size_t count, cap;
   bool incomplete;
} pix16_rules_t;

static pix16_rules_t pix16_groups, pix16_names, pix16_icons;
static bool pix16_ovr_loaded;

static void pix16_rules_free(pix16_rules_t *rules)
{
   free(rules->rows);
   memset(rules, 0, sizeof(*rules));
}

static size_t pix16_name_hash(const char *name, size_t len)
{
   uint32_t hash = 5381;
   while (len--)
      hash = hash * 33 + tolower((unsigned char)*name++);
   return hash;
}

static bool pix16_rules_reserve_one(pix16_rules_t *rules)
{
   size_t cap;
   pix16_rule_t *groups;
   if (rules->count < rules->cap)
      return true;
   if (rules->cap > SIZE_MAX / sizeof(*groups) / 2)
      return false;
   cap = rules->cap ? rules->cap * 2 : 8;
   groups = (pix16_rule_t*)realloc(rules->rows, cap * sizeof(*groups));
   if (!groups)
      return false;
   rules->rows = groups;
   rules->cap = cap;
   return true;
}

/* Index in reverse so a duplicate still resolves to its first line. */
static void pix16_rules_index(pix16_rules_t *rules)
{
   size_t i;
   for (i = 0; i < rules->count; i++)
      rules->rows[i].head = 0;
   for (i = rules->count; i > 0; i--)
   {
      pix16_rule_t *g = &rules->rows[i - 1];
      size_t bucket = pix16_name_hash(g->member, strlen(g->member)) % rules->count;
      g->next = rules->rows[bucket].head;
      rules->rows[bucket].head = i;
   }
}

static size_t pix16_rules_find(const pix16_rules_t *rules, const char *base, size_t len)
{
   size_t link;
   if (!rules->count)
      return 0;
   link = rules->rows[pix16_name_hash(base, len) % rules->count].head;
   while (link)
   {
      const pix16_rule_t *g = &rules->rows[link - 1];
      if (strlen(g->member) == len && string_starts_with_case_insensitive(base, g->member))
         return link - 1;
      link = g->next;
   }
   return rules->count;
}

static char *pix16_cfg_file(const char *leaf)
{
   settings_t *settings = config_get_ptr();
   const char *cfg      = path_get(RARCH_PATH_CONFIG);
   char *path           = (char*)malloc(2 * PATH_MAX_LENGTH);
   char *dir;
   if (!path)
      return NULL;
   dir = path + PATH_MAX_LENGTH;
   if (settings && !string_is_empty(settings->paths.directory_menu_config))
      strlcpy(dir, settings->paths.directory_menu_config, PATH_MAX_LENGTH);
   else if (!string_is_empty(cfg))
      fill_pathname_basedir(dir, cfg, PATH_MAX_LENGTH);
   else
   {
      free(path);
      return NULL;
   }
   fill_pathname_join_special(path, dir, leaf, PATH_MAX_LENGTH);
   return path;
}

static void pix16_trim(char *s)
{
   size_t n = strlen(s);
   char *p  = s;
   while (n && (s[n - 1] == '\n' || s[n - 1] == '\r'
            || s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '"'))
      s[--n] = '\0';
   while (*p == ' ' || *p == '\t' || *p == '"')
      p++;
   if (p != s)
      memmove(s, p, strlen(p) + 1);
}

static void pix16_rules_load(pix16_rules_t *rules, const char *leaf)
{
   char line[NAME_MAX_LENGTH * 2 + 8];
   char *path = pix16_cfg_file(leaf);
   RFILE *f   = NULL;

   rules->count = 0;
   rules->incomplete = !path;
   if (path && path_is_valid(path))
   {
      f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      rules->incomplete = !f;
   }
   free(path);
   if (!f)
      return;
   while (filestream_gets(f, line, sizeof(line)))
   {
      pix16_rule_t *row;
      char *eq;
      pix16_trim(line);
      if (!line[0] || line[0] == '#')
         continue;
      /* Groups require the spaced separator. Older overrides also
       * accept a bare equals sign. */
      eq = rules == &pix16_groups ? strstr(line, " = ") : strchr(line, '=');
      if (!eq)
         continue;
      *eq = '\0';
      eq += rules == &pix16_groups ? 3 : 1;
      pix16_trim(line);
      pix16_trim(eq);
      if (!*line)
         continue;
      if (!pix16_rules_reserve_one(rules))
      {
         /* Never rewrite a partial file after an allocation failure. */
         rules->incomplete = true;
         break;
      }
      row = &rules->rows[rules->count++];
      strlcpy(row->member, line, sizeof(row->member));
      strlcpy(row->value, eq, sizeof(row->value));
   }
   if (filestream_error(f))
      rules->incomplete = true;
   filestream_close(f);
   pix16_rules_index(rules);
}

static void pix16_notify(const char *msg)
{
   runloop_msg_queue_push(msg, strlen(msg), 1, 240, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static void pix16_save_error(const char *file)
{
   char msg[256];
   snprintf(msg, sizeof(msg), "%s %s", pix16_msg(MSG_FAILED_SAVING_CONFIG_TO), file);
   runloop_msg_queue_push(msg, strlen(msg), 1, 240, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static bool pix16_rules_save(pix16_rules_t *rules, const char *leaf)
{
   const char *header = rules == &pix16_groups ?
         "# pix16: where each system goes on the systems screen.\n"
         "# Written by the + (Add System) button; safe to edit.\n"
         "#   <playlist name> = HOME | ARCADE | <playlist it sits inside>\n"
         : "# pix16: set from the arrange window; safe to edit.\n";
   char *path = pix16_cfg_file(leaf);
   RFILE *f = filestream_open_atomic(path);
   size_t i;
   bool ok = false;

   if (f)
   {
      int64_t size = (int64_t)strlen(header);
      ok = filestream_write(f, header, size) == size;
      for (i = 0; ok && i < rules->count; i++)
      {
         const pix16_rule_t *g = &rules->rows[i];
         int len = (int)(strlen(g->member) + strlen(g->value) + 4);
         ok = filestream_printf(f, "%s = %s\n", g->member, g->value) == len;
      }
      ok = filestream_commit_atomic(f, path, ok) == 0;
   }
   free(path);
   if (ok)
      pix16_rules_index(rules);
   else
      pix16_rules_load(rules, leaf);
   return ok;
}

static bool pix16_rules_put(pix16_rules_t *rules, const char *member, const char *value)
{
   size_t i;
   if (rules->incomplete || !member || !*member)
      return false;
   i = pix16_rules_find(rules, member, strlen(member));
   if (rules != &pix16_groups && (!value || !*value))
   {
      if (i < rules->count)
      {
         rules->count--;
         if (i < rules->count)
            memmove(&rules->rows[i], &rules->rows[i + 1],
                  (rules->count - i) * sizeof(*rules->rows));
      }
      return true;
   }
   if (i == rules->count)
   {
      if (!pix16_rules_reserve_one(rules))
         return false;
      rules->count++;
   }
   strlcpy(rules->rows[i].member, member, sizeof(rules->rows[0].member));
   strlcpy(rules->rows[i].value, value, sizeof(rules->rows[0].value));
   return true;
}

/* "HOME", "ARCADE", a host playlist name, or NULL (no line for it) */
static const char *pix16_group_host_of(const char *path);

static void pix16_groups_load(void)
{
   pix16_rules_load(&pix16_groups, "pix16_groups.txt");
}

static bool pix16_groups_set(const char *member, const char *host)
{
   return pix16_rules_put(&pix16_groups, member, host)
         && pix16_rules_save(&pix16_groups, "pix16_groups.txt");
}

static void pix16_ovr_ready(void)
{
   if (pix16_ovr_loaded)
      return;
   pix16_ovr_loaded = true;
   pix16_rules_load(&pix16_names, "pix16_names.txt");
   pix16_rules_load(&pix16_icons, "pix16_icons.txt");
}

static const char *pix16_ovr_get(const pix16_rules_t *rules, const char *member)
{
   size_t i;
   if (!member || !*member)
      return NULL;
   i = pix16_rules_find(rules, member, strlen(member));
   return i < rules->count ? rules->rows[i].value : NULL;
}

/* Commit a rename and its canonical alias together. A newly appended
 * row changes the bucket count, so rebuild before looking up the alias. */
static bool pix16_ovr_set(pix16_rules_t *rules, const char *member,
      const char *alias, const char *value)
{
   const char *leaf = rules == &pix16_names ? "pix16_names.txt" : "pix16_icons.txt";
   pix16_ovr_ready();
   if (!pix16_rules_put(rules, member, value))
      goto error;
   if (alias && *alias && !string_is_equal_noncase(member, alias))
   {
      pix16_rules_index(rules);
      if (!pix16_rules_put(rules, alias, value))
      {
         pix16_rules_load(rules, leaf);
         goto error;
      }
   }
   if (pix16_rules_save(rules, leaf))
      return true;
error:
   pix16_save_error(leaf);
   return false;
}

static const char *pix16_name_of(const char *playlist)
{
   pix16_ovr_ready();
   return pix16_ovr_get(&pix16_names, playlist);
}

/* The dot-art icon a tile uses, if the user swapped it */
static const char *pix16_icon_of(const char *playlist)
{
   pix16_ovr_ready();
   return pix16_ovr_get(&pix16_icons, playlist);
}

static pix16_t *pix16_mg_owner;

/* RENAME... from the actions window */
static void pix16_mg_kb_cb(void *userdata, const char *str)
{
   pix16_t *pix     = pix16_mg_owner;
   const char *line = menu_input_dialog_get_buffer();
   char name[NAME_MAX_LENGTH];

   (void)userdata;
   (void)str;
   if (pix && line && *line)
   {
      strlcpy(name, line, sizeof(name));
      pix16_trim(name);
      if (name[0])
      {
         /* mg_member already excludes the playlist extension. */
         const char *key = pix16_canonical_key(pix->mg_member);
         if (!pix16_ovr_set(&pix16_names, pix->mg_member, key, name))
         {
            menu_input_dialog_end();
            return;
         }
         pix->mg_open = false;
         pix16_order_refresh(pix);
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
   }
   menu_input_dialog_end();
}


/* The directory entry is borrowed until the next retro_readdir().
 * Retain only the stem of each usable system icon. */
static bool pix16_icon_append(struct pix16_icon_list *list, const char *name)
{
   static const char *prefixes[] = {
      "input_", "menu_", "core-", "Source Code - ",
      "Non Redump - ", "Non-Redump - ", NULL };
   static const char *words[] = {
      "content", "tapes", "(beta)", "hack", "cursor", "pointer",
      "setting", "non game", NULL };
   size_t used, i, len = strlen(name);
   if (name[0] == '.' || name[0] == '$' || len <= 4
         || len - 4 >= NAME_MAX_LENGTH
         || !string_is_equal_noncase(name + len - 4, ".png")
         || !strstr(name, " - "))
      return true;
   for (i = 0; prefixes[i]; i++)
      if (string_starts_with_case_insensitive(name, prefixes[i]))
         return true;
   for (i = 0; words[i]; i++)
      if (compat_strcasestr(name, words[i]))
         return true;
   len -= 4;
   used = list->stems_size.count;
   if (len + 1 > SIZE_MAX / 4 - used ||
         RETRO_ARRAY_RESIZE(char, list->stems, list->stems_size, used + len + 1) != used + len + 1)
      return false;
   memcpy(list->stems + used, name, len);
   list->stems[used + len] = '\0';
   list->count++;
   return true;
}

static int pix16_icon_compare(const void *a, const void *b)
{
   return dir_list_compare_paths(((const struct pix16_icon_name*)a)->stem,
         ((const struct pix16_icon_name*)b)->stem, false);
}

/* Index only after the last append, when the stem buffer can no longer move.
 * Borrow the built-in names. An installed match replaces its slot so that
 * the saved stem preserves the filesystem's spelling. */
static bool pix16_icon_index(struct pix16_icon_list *list)
{
   size_t i, files = list->count;
   size_t count = ARRAY_SIZE(pix16_dot_programs);
   const char *stem = list->stems;
   if (files > SIZE_MAX / sizeof(*list->sorted) - count ||
         !(list->sorted = (struct pix16_icon_name*)malloc(
            (files + count) * sizeof(*list->sorted))))
      return false;
   for (i = 0; i < count; i++)
      list->sorted[i].stem = pix16_dot_programs[i].name;
   for (i = 0; i < files; i++)
   {
      size_t id = pix16_dot_find(stem, (size_t)-1);
      if (id < ARRAY_SIZE(pix16_dot_programs))
         list->sorted[id].stem = stem;
      else
         list->sorted[count++].stem = stem;
      stem += strlen(stem) + 1;
   }
   list->count = count;
   qsort(list->sorted, count, sizeof(*list->sorted), pix16_icon_compare);
   return true;
}

static void pix16_icon_free(struct pix16_icon_list *list)
{
   if (list)
   {
      RETRO_ARRAY_FREE(list->stems, list->stems_size);
      free(list->sorted);
      free(list);
   }
}

static struct pix16_icon_list *pix16_icon_scan(void)
{
   settings_t *settings = config_get_ptr();
   struct pix16_icon_list *list;
   struct RDIR *entry = NULL;
   char dir[PATH_MAX_LENGTH];

   if (!(list = (struct pix16_icon_list*)calloc(1, sizeof(*list))))
      return NULL;
   if (settings && !string_is_empty(settings->paths.directory_assets))
   {
      fill_pathname_join_special(dir, settings->paths.directory_assets,
            "xmb" PATH_DEFAULT_SLASH() "dot-art" PATH_DEFAULT_SLASH() "png",
            sizeof(dir));
      entry = retro_opendir_include_hidden(dir, false);
   }
   while (entry && retro_readdir(entry))
   {
      const char *name = retro_dirent_get_name(entry);
      if (name && !retro_dirent_is_dir(entry, NULL) && !pix16_icon_append(list, name))
      {
         retro_closedir(entry);
         pix16_icon_free(list);
         return NULL;
      }
   }
   if (entry)
      retro_closedir(entry);
   if (!pix16_icon_index(list))
   {
      pix16_icon_free(list);
      return NULL;
   }
   return list;
}

static void pix16_icon_close(pix16_t *pix)
{
   pix16_icon_free(pix->mg_icons);
   pix->mg_icons = NULL;
}

/* rows and labels for whatever the picker is showing */
static size_t pix16_mg_pick_count(pix16_t *pix)
{
   if (pix->mg_icons)
      return pix->mg_icons->count;
   if (pix->mg_icon)
      return pix->mg_n + 1;              /* the popular list and MORE... */
   return pix->mg_n;
}

/* The merge picker borrows the current order, skipping the source. */
static size_t pix16_merge_slot(const pix16_t *pix, size_t row)
{
   return pix->order_row[row + (row >= (size_t)pix->order_sel)];
}

static const char *pix16_mg_pick_text(pix16_t *pix, size_t row)
{
   if (pix->mg_icons)
      return row < pix->mg_icons->count ? pix->mg_icons->sorted[row].stem : "";
   if (pix->mg_icon)
      return row == 0 ? pix16_msg(MSG_PIX16_MORE) : pix16_systems[row - 1].short_name;
   return pix->order_slots[pix16_merge_slot(pix, row)].label;
}

static bool pix16_groups_has_members(const char *host)
{
   size_t i;
   if (!host || !*host || string_is_equal_noncase(host, "HOME")
         || string_is_equal_noncase(host, "ARCADE")
         || string_is_equal_noncase(host, "HIDDEN"))
      return false;
   for (i = 0; i < pix16_groups.count; i++)
      if (string_is_equal_noncase(pix16_groups.rows[i].value, host))
         return true;
   return false;
}

/* A system the manage window hid: its tile stays off the grid */
static bool pix16_is_hidden(const char *path)
{
   const char *host = pix16_group_host_of(path);
   return host && string_is_equal_noncase(host, "HIDDEN");
}

static pix16_rule_t *pix16_group_rule(const char *path)
{
   const char *base;
   size_t i, len;
   if (!path || !pix16_groups.count)
      return NULL;
   base = path_basename(path);
   len = strlen(base);
   if (len >= NAME_MAX_LENGTH)
      len = NAME_MAX_LENGTH - 1;
   /* Members may already be bare names containing dots. */
   if (len >= 4 && string_starts_with_case_insensitive(base + len - 4, ".lpl"))
      len -= 4;
   i = pix16_rules_find(&pix16_groups, base, len);
   return i < pix16_groups.count ? &pix16_groups.rows[i] : NULL;
}

static const char *pix16_group_host_of(const char *path)
{
   const pix16_rule_t *rule = pix16_group_rule(path);
   return rule ? rule->value : NULL;
}

/* Split only members in the current scan. Empty names are never loaded,
 * so they can mark removals without changing the bucket links. */
static bool pix16_groups_unmerge(const menu_rows_t *list, const char *member)
{
   size_t i, kept = 0;
   bool split = false;
   if (pix16_groups.incomplete || !member || !*member)
      return false;
   if (list && pix16_groups_has_members(member))
   {
      for (i = 0; i < list->size; i++)
      {
         pix16_rule_t *rule;
         if (list->list[i].type != FILE_TYPE_PLAYLIST_COLLECTION)
            continue;
         rule = pix16_group_rule(list->list[i].path);
         if (rule && string_is_equal_noncase(rule->value, member))
         {
            rule->member[0] = '\0';
            split = true;
         }
      }
   }
   if (!split)
   {
      i = pix16_rules_find(&pix16_groups, member, strlen(member));
      if (i == pix16_groups.count)
         return false;
      pix16_groups.rows[i].member[0] = '\0';
   }
   for (i = 0; i < pix16_groups.count; i++)
   {
      if (!pix16_groups.rows[i].member[0])
         continue;
      if (kept != i)
         pix16_groups.rows[kept] = pix16_groups.rows[i];
      kept++;
   }
   pix16_groups.count = kept;
   return pix16_rules_save(&pix16_groups, "pix16_groups.txt");
}

/* Arcade collections: FBNeo / MAME sets, Capcom CPS boards, Naomi,
 * Atomiswave, or anything with "Arcade" in its playlist name */
static bool pix16_is_arcade_builtin(const char *path)
{
   static const char *prefixes[] = {
      "FBNeo", "FB Alpha", "MAME", "HBMAME", "Capcom - CP System", "Atomiswave",
      "Sega - Naomi", "Sammy - Atomiswave", "Konami - ", "Cave - ",
      "Daphne", NULL
   };
   const char *base = path ? path_basename(path) : NULL;
   char scratch[NAME_MAX_LENGTH];
   const char *stem;
   size_t i;
   int rank;
   if (!base)
      return false;
   stem = pix16_stem(base, scratch);
   /* Neo Geo (MVS/AES carts) lives in the ARCADE list */
   if (     string_is_equal_noncase(stem, "SNK - Neo Geo")
         || string_is_equal_noncase(stem, "Neo Geo"))
      return true;
   /* a playlist that names a console gets its own tile */
   rank = pix16_key_rank(pix16_canonical_key(stem));
   if (rank >= PIX16_ARCADE_ROWS)
      return false;
   if (rank >= 0)
      return true;
   for (i = 0; prefixes[i]; i++)
      if (!strncmp(base, prefixes[i], strlen(prefixes[i])))
         return true;
   return strstr(base, "Arcade") != NULL;
}

/* pix16_groups.txt first, then the built-in rules */
static bool pix16_is_arcade_playlist(const char *path)
{
   const char *host = pix16_group_host_of(path);
   if (host)
      return string_is_equal_noncase(host, "ARCADE");
   return pix16_is_arcade_builtin(path);
}

static bool pix16_arcade_grouped(const pix16_t *pix)
{
   return pix->arcade_count >= 2;
}

/* PC Engine + PC Engine CD share one tile when both are there */
static bool pix16_pce_grouped(const pix16_t *pix)
{
   return pix->pce_cart != PIX16_TOP_NONE && pix->pce_cd != PIX16_TOP_NONE;
}

/* Read the grid's indices in place. The cursor is local to one walk,
 * so rebuilding the grid never leaves the picker holding an old pointer. */
static size_t pix16_picker_next(const pix16_t *pix, size_t *cursor)
{
   size_t host, prefix;
   if (!pix->picker_pce && pix->picker_host == PIX16_TOP_NONE)
      return *cursor < pix->arcade_count
            ? pix->arcade_idx[(*cursor)++] : PIX16_TOP_NONE;

   host = pix->picker_pce ? pix->pce_cart : pix->picker_host;
   prefix = pix->picker_pce ? 2 : 1;
   if (*cursor < prefix)
      return (*cursor)++ == 0 ? host : pix->pce_cd;
   while (*cursor - prefix < pix->sub_count)
   {
      size_t k = (*cursor)++ - prefix;
      if (pix->sub_host[k] == host)
         return pix->sub_idx[k];
   }
   return PIX16_TOP_NONE;
}

static size_t pix16_picker_count(const pix16_t *pix)
{
   size_t cursor = 0, count = 0;
   if (!pix->picker_pce && pix->picker_host == PIX16_TOP_NONE)
      return pix->arcade_count;
   while (pix16_picker_next(pix, &cursor) != PIX16_TOP_NONE)
      count++;
   return count;
}

/* Seek once, then walk only the visible rows. */
static size_t pix16_picker_seek(const pix16_t *pix, size_t row)
{
   size_t cursor = 0;
   if (!pix->picker_pce && pix->picker_host == PIX16_TOP_NONE)
      return row;
   while (row && pix16_picker_next(pix, &cursor) != PIX16_TOP_NONE)
      row--;
   return cursor;
}

static void pix16_picker_open(pix16_t *pix, bool pce, size_t host, size_t selected)
{
   size_t cursor = 0, row = 0, idx;
   pix->arcade_open = true;
   pix->picker_pce = pce;
   pix->picker_host = host;
   pix->arcade_sel = 0;
   pix->arcade_begin = 0;
   while ((idx = pix16_picker_next(pix, &cursor)) != PIX16_TOP_NONE)
   {
      if (idx == selected)
      {
         pix->arcade_sel = row;
         break;
      }
      row++;
   }
   pix16_sfx(PIX16_SFX_OK);
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* Optional order: pix16_order.txt next to pix16_groups.txt, one playlist
 * name per line. Applied once per grid build, never in the sort. */
static char (*pix16_order)[NAME_MAX_LENGTH];
static size_t pix16_order_n, pix16_order_cap;
/* The name array is followed by n grid positions or Save indices
 * and 2n hash buckets. Only the ranks are bounded by INT_MAX. */
static size_t *pix16_order_work;
static bool pix16_order_tried, pix16_order_incomplete;

static bool pix16_order_reserve(size_t count, size_t kept)
{
   char (*names)[NAME_MAX_LENGTH];
   size_t stride = sizeof(*names) + sizeof(size_t) + 2 * sizeof(unsigned);
   size_t cap = pix16_order_cap ? pix16_order_cap : 64;
   if (count <= pix16_order_cap)
      return true;
   if (count > INT_MAX)
      return false;
   while (cap < count)
      cap *= 2;
   if (cap > SIZE_MAX / stride)
      return false;
   names = (char (*)[NAME_MAX_LENGTH])realloc(pix16_order, cap * stride);
   if (!names)
      return false;
   /* Capacity is a multiple of 64, keeping the workspace aligned.
    * Only Save needs its compacted indices across growth. The hash
    * table is rebuilt after loading or committing the names. */
   pix16_order_work = (size_t*)(names + cap);
   if (kept)
      memmove(pix16_order_work, names + pix16_order_cap,
            kept * sizeof(*pix16_order_work));
   pix16_order = names;
   pix16_order_cap = cap;
   return true;
}

static char *pix16_order_file(void)
{
   settings_t *settings = config_get_ptr();
   const char *cfg      = path_get(RARCH_PATH_CONFIG);
   char *path           = (char*)malloc(2 * PATH_MAX_LENGTH);
   char *dir;

   if (!path)
      return NULL;
   dir = path + PATH_MAX_LENGTH;
   if (settings && !string_is_empty(settings->paths.directory_menu_config))
      strlcpy(dir, settings->paths.directory_menu_config, PATH_MAX_LENGTH);
   else if (!string_is_empty(cfg))
      fill_pathname_basedir(dir, cfg, PATH_MAX_LENGTH);
   else
   {
      free(path);
      return NULL;
   }
   fill_pathname_join_special(path, dir, "pix16_order.txt", PATH_MAX_LENGTH);
   return path;
}

/* As before, truncate to the saved name width before removing the
 * last extension. Lookups can borrow this prefix without copying it. */
static size_t pix16_order_stem_len(const char *base, size_t limit)
{
   size_t len = 0, dot = limit;
   while (len < limit && base[len])
   {
      if (base[len] == '.')
         dot = len;
      len++;
   }
   return dot < len ? dot : len;
}

static void pix16_order_base(const char *path, char *out, size_t len)
{
   const char *base = path ? path_basename(path) : NULL;
   size_t n;
   if (!len)
      return;
   n = base ? pix16_order_stem_len(base, len - 1) : 0;
   if (n)
      memcpy(out, base, n);
   out[n] = '\0';
}

static void pix16_order_index(void)
{
   size_t i, buckets = 2 * pix16_order_n;
   unsigned *index;
   if (!buckets)
      return;
   index = (unsigned*)(pix16_order_work + pix16_order_n);
   memset(index, 0, buckets * sizeof(*index));
   /* Rank plus one keeps zero empty. Insert in file order so the first
    * occurrence still wins when a name appears more than once. */
   for (i = 0; i < pix16_order_n; i++)
   {
      size_t pos = pix16_name_hash(pix16_order[i], strlen(pix16_order[i])) % buckets;
      while (index[pos])
         if (++pos == buckets)
            pos = 0;
      index[pos] = (unsigned)i + 1;
   }
}

static void pix16_order_load(void)
{
   char line[NAME_MAX_LENGTH];
   char *path;
   RFILE *f = NULL;

   pix16_order_tried = true;
   pix16_order_n     = 0;
   path              = pix16_order_file();
   pix16_order_incomplete = !path;
   if (path && path_is_valid(path))
   {
      f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      pix16_order_incomplete = !f;
   }
   free(path);
   if (!f)
      return;
   while (filestream_gets(f, line, sizeof(line)))
   {
      pix16_trim(line);
      if (!line[0] || line[0] == '#')
         continue;
      if (!pix16_order_reserve(pix16_order_n + 1, 0))
      {
         pix16_order_incomplete = true;
         break;
      }
      strlcpy(pix16_order[pix16_order_n], line, sizeof(pix16_order[0]));
      pix16_order_n++;
   }
   if (filestream_error(f))
      pix16_order_incomplete = true;
   filestream_close(f);
   pix16_order_index();
}

static bool pix16_order_save(void)
{
   static const char header[] = "# pix16: the order of the systems screen.\n";
   char *path = pix16_order_file();
   RFILE *f = filestream_open_atomic(path);
   size_t i;
   bool ok = false;

   if (f)
   {
      ok = filestream_write(f, header, sizeof(header) - 1) == sizeof(header) - 1;
      for (i = 0; ok && i < pix16_order_n; i++)
         ok = filestream_printf(f, "%s\n", pix16_order[i]) == (int)strlen(pix16_order[i]) + 1;
      ok = filestream_commit_atomic(f, path, ok) == 0;
   }
   free(path);
   return ok;
}

/* Where a row's playlist sits in the saved arrangement: -1 when the
 * arrangement does not name it, so it sorts after the named ones */
static int pix16_order_name_rank(const char *base, size_t len)
{
   const unsigned *index;
   size_t pos, buckets = 2 * pix16_order_n;
   if (!buckets)
      return -1;
   index = (unsigned*)(pix16_order_work + pix16_order_n);
   pos = pix16_name_hash(base, len) % buckets;
   while (index[pos])
   {
      size_t rank = index[pos] - 1;
      const char *name = pix16_order[rank];
      if (strlen(name) == len && string_starts_with_case_insensitive(base, name))
         return (int)rank;
      if (++pos == buckets)
         pos = 0;
   }
   return -1;
}

static int pix16_order_rank(const menu_rows_t *list, size_t idx)
{
   const char *base;
   if (!pix16_order_n || !list || idx >= list->size || !list->list[idx].path)
      return -1;
   base = path_basename(list->list[idx].path);
   return pix16_order_name_rank(base, pix16_order_stem_len(base, NAME_MAX_LENGTH - 1));
}

/* Each pass starts in the tie-break order. end[k] counts the rows
 * already seen with rank <= k. Leave unranked entries in input order
 * behind the ranked ones without looking their names up again. */
static void pix16_grid_insert(size_t *map, size_t i, size_t rank,
      size_t *end, size_t ranks)
{
   size_t pos = end[rank];
   size_t k;
   if (pos < i)
   {
      size_t idx = map[i];
      memmove(map + pos + 1, map + pos, (i - pos) * sizeof(*map));
      map[pos] = idx;
   }
   for (k = rank; k < ranks; k++)
      end[k]++;
}

static void pix16_order_apply(pix16_t *pix, const menu_rows_t *list)
{
   size_t i, next = 0;
   size_t *dest;
   if (!pix16_order_tried)
      pix16_order_load();
   if (!pix16_order_n || pix->grid_count < 2)
      return;

   /* Members stored in sub_idx never appear as grid tiles. Its unused
    * tail can hold one destination per tile throughout this pass. */
   dest = pix->sub_idx + pix->sub_count;
   memset(pix16_order_work, 0, pix16_order_n * sizeof(*pix16_order_work));
   for (i = 0; i < pix->grid_count; i++)
   {
      int rank = pix16_order_rank(list, pix->grid_map[i]);
      dest[i] = rank < 0 ? pix16_order_n : (size_t)rank;
      if (rank >= 0)
         pix16_order_work[rank]++;
   }
   for (i = 0; i < pix16_order_n; i++)
   {
      size_t count = pix16_order_work[i];
      pix16_order_work[i] = next;
      next += count;
   }
   /* Assign in original order to keep ties stable, then permute in
    * place. Unranked playlists follow all saved names. */
   for (i = 0; i < pix->grid_count; i++)
      dest[i] = dest[i] == pix16_order_n ? next++ : pix16_order_work[dest[i]]++;
   for (i = 0; i < pix->grid_count; i++)
      while (dest[i] != i)
      {
         size_t j = dest[i];
         size_t tmp = pix->grid_map[j];
         pix->grid_map[j] = pix->grid_map[i];
         pix->grid_map[i] = tmp;
         dest[i] = dest[j];
         dest[j] = j;
      }
}

/* Writes the arrangement the window shows: the rows in their order, then
 * every system the window does not show, kept where it was */
static bool pix16_order_commit(pix16_t *pix)
{
   menu_rows_t *ol = pix16_selection_buf();
   size_t k, kept = 0;
   size_t visible = pix->order_n;

   if (!ol || !visible || pix16_order_incomplete)
      return false;
   if (pix16_order_n)
      memset(pix16_order_work, 0, pix16_order_n * sizeof(*pix16_order_work));

   /* Mark names supplied by the window before reusing the saved array.
    * The selection list owns the paths throughout this operation. */
   for (k = 0; k < pix->order_n; k++)
   {
      const char *base;
      size_t len;
      int rank;
      size_t idx = pix->order_slots[pix->order_row[k]].index;
      if (idx >= ol->size || ol->list[idx].type != FILE_TYPE_PLAYLIST_COLLECTION
            || !ol->list[idx].path)
         return false;
      base = path_basename(ol->list[idx].path);
      len = pix16_order_stem_len(base, NAME_MAX_LENGTH - 1);
      if (!len)
         return false;
      rank = pix16_order_name_rank(base, len);
      if (rank >= 0)
         pix16_order_work[rank] = 1;
   }

   /* The index resolves duplicates to their first occurrence. Keep
    * only that occurrence for absent names, in original file order.
    * The compacted indices never overwrite a flag still to be read. */
   for (k = 0; k < pix16_order_n; k++)
      if (!pix16_order_work[k] && pix16_order_name_rank(
               pix16_order[k], strlen(pix16_order[k])) == (int)k)
         pix16_order_work[kept++] = k;
   if (!pix16_order_reserve(visible + kept, kept))
      return false;
   for (k = 0; k < kept; k++)
   {
      size_t src = pix16_order_work[k];
      if (k != src)
         memmove(pix16_order[k], pix16_order[src], strlen(pix16_order[src]) + 1);
   }
   if (kept)
      memmove(pix16_order + visible, pix16_order, kept * sizeof(pix16_order[0]));

   for (k = 0; k < visible; k++)
   {
      size_t idx = pix->order_slots[pix->order_row[k]].index;
      pix16_order_base(ol->list[idx].path, pix16_order[k], sizeof(pix16_order[0]));
   }
   pix16_order_n = visible + kept;
   if (pix16_order_save())
   {
      pix16_order_index();
      return true;
   }
   pix16_order_load();
   return false;
}

static void pix16_grid_sort(pix16_t *pix, const menu_rows_t *list);
static bool pix16_is_grid_view(void);

/* the tile a grouped playlist sits inside, or PIX16_TOP_NONE */
static size_t pix16_sub_host(const pix16_t *pix, size_t idx)
{
   size_t k;
   for (k = 0; k < pix->sub_count; k++)
      if (pix->sub_idx[k] == idx)
         return pix->sub_host[k];
   return PIX16_TOP_NONE;
}

static bool pix16_has_subs(const pix16_t *pix, size_t host)
{
   size_t k;
   for (k = 0; k < pix->sub_count; k++)
      if (pix->sub_host[k] == host)
         return true;
   return false;
}

static void pix16_grid_build(pix16_t *pix)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t i, n = list ? list->size : 0;
   size_t arcade = 0, sub = 0;

   pix->grid_count   = 0;
   pix->sub_count    = 0;
   pix->arcade_count = 0;
   pix->arcade_rep   = PIX16_TOP_NONE;
   pix->pce_cart     = PIX16_TOP_NONE;
   pix->pce_cd       = PIX16_TOP_NONE;
   pix->top_idx[0]   = PIX16_TOP_NONE; /* History   */
   pix->top_idx[1]   = PIX16_TOP_NONE; /* Favorites */
   if (n > pix->grid_cap)
   {
      size_t *maps;
      /* All indices are rebuilt below. Avoid copying the old grid. */
      if (n > (size_t)-1 / (3 * sizeof(*maps)))
         return;
      maps = (size_t*)malloc(3 * n * sizeof(*maps));
      if (!maps)
         return;
      free(pix->grid_map);
      pix->grid_map = maps;
      pix->sub_idx  = maps + n;
      pix->sub_host = maps + 2 * n;
      pix->grid_cap = n;
   }

   /* pix16_groups.txt: playlists shown inside another system's tile */
   for (i = 0; i < n && pix16_groups.count; i++)
   {
      const char *host;
      size_t j, host_len;
      if (list->list[i].type != FILE_TYPE_PLAYLIST_COLLECTION)
         continue;
      host = pix16_group_host_of(list->list[i].path);
      if (     !host || string_is_equal_noncase(host, "HOME")
            || string_is_equal_noncase(host, "ARCADE")
            || string_is_equal_noncase(host, "HIDDEN"))
         continue;
      host_len = strlen(host);
      for (j = 0; j < n; j++)
      {
         const char *base, *hh;
         if (j == i || list->list[j].type != FILE_TYPE_PLAYLIST_COLLECTION
               || !list->list[j].path)
            continue;
         base = path_basename(list->list[j].path);
         if (pix16_order_stem_len(base, NAME_MAX_LENGTH - 1) != host_len
               || !string_starts_with_case_insensitive(base, host))
            continue;
         /* one level only: the host must be a tile of its own */
         hh = pix16_group_host_of(list->list[j].path);
         if (hh ? !string_is_equal_noncase(hh, "HOME")
                : pix16_is_arcade_builtin(list->list[j].path))
            break;
         pix->sub_idx[pix->sub_count]  = i;
         pix->sub_host[pix->sub_count] = j;
         pix->sub_count++;
         break;
      }
   }
   /* Grouped rows are skipped below, so the remaining host slots
    * always fit the arcade indices. Repartition even on capacity reuse. */
   pix->arcade_idx = n ? pix->sub_host + pix->sub_count : NULL;
   /* ARCADE: two or more arcade playlists share one tile; the first in
    * list order stands in for the group */
   for (i = 0; i < n; i++)
   {
      const char *path = list->list[i].path;
      if (list->list[i].type != FILE_TYPE_PLAYLIST_COLLECTION)
         continue;
      /* Find both PC Engine playlists before filtering grouped rows. */
      if (path && !pix16_pce_grouped(pix))
      {
         char scratch[NAME_MAX_LENGTH];
         const char *base = pix16_system_base(path_basename(path), scratch);
         if (pix->pce_cart == PIX16_TOP_NONE
               && string_is_equal_noncase(base, "NEC - PC Engine - TurboGrafx 16"))
            pix->pce_cart = i;
         else if (pix->pce_cd == PIX16_TOP_NONE
               && string_is_equal_noncase(base, "NEC - PC Engine CD - TurboGrafx-CD"))
            pix->pce_cd = i;
      }
      /* sub_idx was populated in ascending playlist order. */
      if (sub < pix->sub_count && pix->sub_idx[sub] == i)
      {
         sub++;
         continue;
      }
      if (pix16_is_arcade_playlist(path))
         pix->arcade_idx[pix->arcade_count++] = i;
   }
   if (pix->arcade_count >= 2)
      pix->arcade_rep = pix->arcade_idx[0];
   else
      pix->arcade_count = 0;

   /* PC Engine + PC Engine CD share one tile when both are there */
   if (!pix16_pce_grouped(pix))
      pix->pce_cart = pix->pce_cd = PIX16_TOP_NONE;

   sub = 0;
   for (i = 0; i < n; i++)
   {
      const char *label = list->list[i].label;
      if (list->list[i].type == FILE_TYPE_PLAYLIST_COLLECTION)
      {
         bool grouped = sub < pix->sub_count && pix->sub_idx[sub] == i;
         bool member = arcade < pix->arcade_count && pix->arcade_idx[arcade] == i;
         if (grouped)
            sub++;
         if (member)
            arcade++;
         if (pix16_is_hidden(list->list[i].path))
            ;  /* hidden by the manage window */
         else if (grouped)
            ;  /* shown inside its host's tile */
         else if (member && i != pix->arcade_rep)
            ;  /* shown inside the ARCADE tile */
         else if (pix16_pce_grouped(pix) && i == pix->pce_cd)
            ;  /* shown inside the PC Engine tile */
         else
            pix->grid_map[pix->grid_count++] = i;
      }
      else if (label && string_is_equal(label, MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR))
         pix->top_idx[0] = i;
      else if (label && string_is_equal(label, MENU_ENUM_LABEL_GOTO_FAVORITES_STR))
         pix->top_idx[1] = i;
      /* everything else (Images, Import, Explore...) is left out */
   }

   /* HISTORY / FAVORITES are always on the systems screen, even when
    * RetroArch's "show History/Favorites" settings hide them from the
    * playlists list: add the missing entries ourselves */
   if (     list
         && (pix->top_idx[0] == PIX16_TOP_NONE || pix->top_idx[1] == PIX16_TOP_NONE)
         && pix16_is_grid_view())
   {
      settings_t *settings = config_get_ptr();
      if (pix->top_idx[0] == PIX16_TOP_NONE
            && menu_entries_append(list,
               settings->paths.path_content_history,
               MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY_STR,
               MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY,
               MENU_SETTING_ACTION, 0, 0, NULL))
         pix->top_idx[0] = list->size - 1;
      if (pix->top_idx[1] == PIX16_TOP_NONE
            && menu_entries_append(list,
               settings->paths.path_content_favorites,
               MENU_ENUM_LABEL_GOTO_FAVORITES_STR,
               MENU_ENUM_LABEL_GOTO_FAVORITES,
               MENU_SETTING_ACTION, 0, 0, NULL))
         pix->top_idx[1] = list->size - 1;
   }

   pix16_grid_sort(pix, list);
   pix16_order_apply(pix, list);
}

/* Position of a playlist in the systems table (grid order), or -1 */
static int pix16_system_rank(const char *path)
{
   char scratch[NAME_MAX_LENGTH];
   return path ? pix16_key_rank(pix16_system_base(path_basename(path), scratch)) : -1;
}

/* Grid order: the ARCADE tile, then known systems by maker, consoles
 * before handhelds, oldest first; then unknown playlists in RetroArch's
 * (alphabetical) order */
static void pix16_grid_sort(pix16_t *pix, const menu_rows_t *list)
{
   /* Rank zero is the grouped arcade tile. The table's terminator
    * gives us one extra slot for it. */
   size_t end[sizeof(pix16_systems) / sizeof(pix16_systems[0])] = {0};
   size_t i;
   for (i = 0; i < pix->grid_count; i++)
   {
      size_t idx = pix->grid_map[i];
      size_t rank = 0;
      if (idx != pix->arcade_rep)
      {
         int system_rank = pix16_system_rank(list->list[idx].path);
         if (system_rank < 0)
            continue;
         rank = (size_t)system_rank + 1;
      }
      pix16_grid_insert(pix->grid_map, i, rank, end,
            sizeof(end) / sizeof(end[0]));
   }
}

/* The grid entry a list index is shown as (any arcade playlist is
 * shown as the ARCADE tile) */
static size_t pix16_canon(const pix16_t *pix, size_t idx)
{
   size_t k, host = pix16_sub_host(pix, idx);
   if (host != PIX16_TOP_NONE)
      idx = host;
   if (pix16_pce_grouped(pix) && idx == pix->pce_cd)
      return pix->pce_cart;
   if (!pix16_arcade_grouped(pix))
      return idx;
   for (k = 0; k < pix->arcade_count; k++)
      if (pix->arcade_idx[k] == idx)
         return pix->arcade_rep;
   return idx;
}

/* Which top button (0/1) the selection is on, or -1 */
static int pix16_top_focus(pix16_t *pix, size_t sel)
{
   if (pix->top_idx[0] != PIX16_TOP_NONE && sel == pix->top_idx[0])
      return 0;
   if (pix->top_idx[1] != PIX16_TOP_NONE && sel == pix->top_idx[1])
      return 1;
   return -1;
}

/* A top button or hidden entry has no tile. */
static size_t pix16_grid_pos(pix16_t *pix, size_t list_idx)
{
   size_t d;
   list_idx = pix16_canon(pix, list_idx);
   for (d = 0; d < pix->grid_count; d++)
      if (pix->grid_map[d] == list_idx)
         return d;
   return pix->grid_count;
}

static bool pix16_is_grid_view(void)
{
   return    pix16_stack_depth() == 1
          && pix16_root_tab() == PIX16_TAB_LISTS
          && !pix16_in_quick_menu();
}

#define PIX16_GRID_SLOTS    12   /* systems per page, whatever the layout */
#define PIX16_GRID_PER_PAGE PIX16_GRID_SLOTS
#define PIX16_GRID_W        pix16_grid_w
#define PIX16_PAGE_STRIDE   (PIX16_GRID_W + 24)
#ifndef PIX16_PAGE_MS
#define PIX16_PAGE_MS 220    /* page slide time */
#endif

/* Info for drawing one grid tile */
typedef struct
{
   const struct pix16_art *art;
   const char *name;        /* name_buf, or borrowed from the entry */
   uint16_t sys_bg, sys_fg;
   bool is_sys;
   bool name_upper;         /* draw name in capitals */
   char name_buf[64];       /* a system's short name */
} pix16_tile_info_t;

static void pix16_tile_info(pix16_t *pix, size_t list_idx,
      pix16_tile_info_t *t)
{
   const char *label;

   label         = pix16_display_label(pix, list_idx);
   t->is_sys     = pix->entry.type == FILE_TYPE_PLAYLIST_COLLECTION;
   t->art        = NULL;
   t->name_upper = false;

   if (pix16_arcade_grouped(pix) && list_idx == pix->arcade_rep)
   {
      t->name   = pix16_msg(MSG_PIX16_ARCADE);
      t->sys_bg = pix->conv(0xFFF08A2A);
      t->sys_fg = pix->conv(0xFF1D1640);
      if (!(t->art = pix16_art_get(pix, "Arcade")))
         t->art = pix16_art_get(pix, "FBNeo - Arcade Games");
      return;
   }

   if (t->is_sys)
   {
      const char *name = NULL, *icon = NULL;
      char scratch[NAME_MAX_LENGTH];
      const char *base = pix16_system_base(label, scratch);
      pix16_ovr_ready();
      if (pix16_names.count || pix16_icons.count)
      {
         /* Actions stores the actual playlist stem. Only probe a
          * second key when the display name differs from it. */
         const menu_rows_t *list = pix16_selection_buf();
         const char *path = list && list_idx < list->size ? list->list[list_idx].path : NULL;
         const char *key = path ? path_basename(path) : base;
         size_t len = path ? pix16_order_stem_len(key, NAME_MAX_LENGTH - 1) : strlen(base);
         if (len != strlen(base) || !string_starts_with_case_insensitive(key, base))
         {
            size_t n = pix16_rules_find(&pix16_names, key, len);
            size_t i = pix16_rules_find(&pix16_icons, key, len);
            if (n < pix16_names.count)
               name = pix16_names.rows[n].value;
            if (i < pix16_icons.count)
               icon = pix16_icons.rows[i].value;
         }
         if (!name)
            name = pix16_name_of(base);
         if (!icon)
            icon = pix16_icon_of(base);
      }
      t->name = pix16_tile_name(pix, base, name, t->name_buf, sizeof(t->name_buf),
            &t->sys_bg, &t->sys_fg);
      t->art = pix16_art_load(pix, string_is_empty(icon) ? base : icon, !string_is_empty(icon));
   }
   else
   {
      /* drawn from the entry's own label, in capitals as drawn; the
       * entry is not read again before the tile is drawn */
      t->name       = label;
      t->name_upper = true;
      t->sys_bg = pix->colors[PIX16_C_LAVENDER];
      t->sys_fg = pix->colors[PIX16_C_DARK_TEXT];
   }
}

/* Icon area of a tile: the art, or the name / initial in big letters */
static void pix16_tile_icon(pix16_t *pix, const pix16_tile_info_t *t,
      int tx, int icon_y, int tw, uint16_t text_c, uint16_t initial_c)
{
   const char *big = t->name;
   size_t len;
   int scale, big_w;
   int icon_w = tw - 7;

   if (t->art)
   {
      pix16_art_draw(pix, t->art, tx + (tw - icon_w) / 2,
            icon_y, icon_w, PIX16_ICON_H);
      return;
   }

   if (t->is_sys)
   {
      len   = pix16_strlen_glyphs(big);
      scale = ((int)len * PIX16_GLYPH_W * 2 <= tw - 12) ? 2 : 1;
      if ((int)len * PIX16_GLYPH_W * scale > tw - 10)
         len = (size_t)((tw - 10) / (PIX16_GLYPH_W * scale));
      big_w = pix16_text_w_max(big, len);
   }
   else
   {
      /* the name's first character, drawn from the name itself: the
       * columns it takes stop the text after it */
      const char *p = big;
      int units     = pix16_cp_units(pix16_utf8_next(&p));
      if (!units)
         return;
      len   = (size_t)(units + 1) / 2;
      scale = 3;
      big_w = units * PIX16_UNIT_W;
   }
   pix->text_upper = t->name_upper;
   pix16_text(pix,
         tx + (tw - big_w * scale) / 2,
         icon_y + (PIX16_ICON_H - PIX16_GLYPH_H * scale) / 2,
         big, t->is_sys ? text_c : initial_c, scale, len);
   pix->text_upper = false;
}

static void pix16_tile_label(pix16_t *pix, const pix16_tile_info_t *t,
      int tx, int y, int tw, uint16_t color, bool selected)
{
   int w = pix16_text_w_max(t->name, (size_t)(tw / PIX16_GLYPH_W));
   pix->text_upper = t->name_upper;
   pix16_text_ticker(pix, tx + (tw - w) / 2,
         y, t->name, color, (size_t)(tw / PIX16_GLYPH_W), selected);
   pix->text_upper = false;
}

/* Classic theme tile */
static void pix16_grid_tile(pix16_t *pix, size_t list_idx, int tx, int ty,
      int tw, bool selected)
{
   pix16_tile_info_t t;
   pix16_tile_info(pix, list_idx, &t);

   if (selected)
   {
      pix16_fill(pix, tx - 1, ty - 1, tw + 2, PIX16_TILE_H + 2,
            pix->colors[PIX16_C_TEXT]);
      pix16_panel(pix, tx, ty, tw, PIX16_TILE_H, t.sys_bg);
   }
   else
   {
      pix16_panel(pix, tx, ty, tw, PIX16_TILE_H,
            pix->colors[PIX16_C_PANEL]);
      if (!t.art)
         pix16_fill(pix, tx + 6, ty + 4, tw - 12,
               PIX16_ICON_H - 4, t.sys_bg);
   }
   pix16_tile_icon(pix, &t, tx, ty + 2, tw, t.sys_fg, t.sys_fg);
   pix16_tile_label(pix, &t, tx,
         ty + PIX16_TILE_H - PIX16_LABEL_PAD - PIX16_GLYPH_H, tw,
         selected ? t.sys_fg : pix->colors[PIX16_C_TEXT_DIM], selected);
}

/* Current horizontal scroll of the page strip, sliding towards page */
static int pix16_grid_scroll(pix16_t *pix, size_t page)
{
   retro_time_t now = menu_driver_get_current_time();
   uint32_t ctx     = pix16_glove_context(pix, 7);
   int target       = (int)page * PIX16_PAGE_STRIDE;
   int cur          = target;

   if (!pix->grid_valid || ctx != pix->grid_ctx)
   {
      pix->grid_valid   = true;
      pix->grid_ctx     = ctx;
      pix->grid_from_px = pix->grid_to_px = target;
      pix->grid_start   = now - (retro_time_t)PIX16_PAGE_MS * 1000;
      return target;
   }
   else if (pix->reduced_motion)
   {
      pix->grid_from_px = pix->grid_to_px = target;
      pix->grid_start   = now - (retro_time_t)PIX16_PAGE_MS * 1000;
      return target;
   }
   else
   {
      float t = (float)(now - pix->grid_start) / (PIX16_PAGE_MS * 1000.0f);
      float e;
      if (t < 0.0f)
         t = 0.0f;
      if (t > 1.0f)
         t = 1.0f;
      e   = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
      cur = pix->grid_from_px + (int)((pix->grid_to_px - pix->grid_from_px) * e);
      if (t >= 1.0f)
         cur = pix->grid_to_px;
   }

   if (target != pix->grid_to_px)
   {
      pix->grid_from_px = cur;
      pix->grid_to_px   = target;
      pix->grid_start   = now;
   }
   return cur;
}

static void pix16_j_grid_tile(pix16_t *pix, size_t list_idx, int tx,
      int ty, int tw, bool selected);

/* Tile floor: the standard 71x54 tile, and the aspect band the layout
 * stays inside. */
#define PIX16_TILE_MIN_W      71
#define PIX16_TILE_MIN_H      54
#define PIX16_TILE_VGAP       2
#define PIX16_TILE_TARGET     1.35f   /* the shape a tile wants to be */

/* Works out the rows and tile sizes for count systems so the page is
 * filled exactly: every row is full, and the last row stretches its
 * tiles across the whole width, so no slot is ever left empty. Fewer
 * systems means fewer, bigger tiles.
 *
 * The rows are [cols, cols, ..., last], so a tile's row and column are
 * still (index / cols, index % cols) - the grid's navigation maths does
 * not have to know about the justified last row. */
static void pix16_grid_layout(pix16_t *pix, int avail_w, int avail_h,
      size_t count)
{
   int maxr = (avail_h + PIX16_TILE_VGAP)
            / (PIX16_TILE_MIN_H + PIX16_TILE_VGAP);
   int best_c = 0, best_r = 0, best_last = 0, best_th = 0;
   float best = -1.0f;
   int rows;

   if (maxr > PIX16_TILE_MAX_ROWS)
      maxr = PIX16_TILE_MAX_ROWS;
   if (maxr < 1)
      maxr = 1;

   for (rows = 1; rows <= maxr && rows <= (int)count; rows++)
   {
      int c    = (int)((count + (size_t)rows - 1) / (size_t)rows);
      int n    = (int)((count + (size_t)c - 1) / (size_t)c);
      int last = (int)count - c * (n - 1);
      int th, wf, wl;
      float avg, score;

      if (n != rows)
         continue;                     /* rows would not match */
      th = (avail_h - (rows - 1) * PIX16_TILE_VGAP) / rows;
      if (th < PIX16_TILE_MIN_H)
         continue;

      wf = (avail_w - (c - 1) * PIX16_TILE_GAP_X) / c;
      wl = (avail_w - (last - 1) * PIX16_TILE_GAP_X) / last;
      if (wf < PIX16_TILE_MIN_W || wl < PIX16_TILE_MIN_W)
         continue;

      avg   = ((float)wf * (float)(rows - 1) + (float)wl)
            / (float)rows / (float)th;
      score = (avg > PIX16_TILE_TARGET)
            ? (avg / PIX16_TILE_TARGET) : (PIX16_TILE_TARGET / avg);
      if (last == c)
         score *= 0.95f;               /* uniform rows look better */

      if (best < 0.0f || score < best)
      {
         best      = score;
         best_r    = rows;
         best_c    = c;
         best_last = last;
         best_th   = th;
      }
   }

   /* more systems than one page holds: a full page of standard tiles */
   if (!best_c)
   {
      best_r    = maxr;
      best_c    = (avail_w + PIX16_TILE_GAP_X)
                / (PIX16_TILE_MIN_W + PIX16_TILE_GAP_X);
      if (best_c < 1)
         best_c = 1;
      best_last = best_c;
      best_th   = (avail_h - (maxr - 1) * PIX16_TILE_VGAP) / maxr;
      if (best_th < PIX16_TILE_MIN_H)
      {
         /* the minimum tile is taller than the space allows with this many
          * rows: drop rows until a page really fits, or the last row and the
          * page dots spill off the bottom */
         best_th = PIX16_TILE_MIN_H;
         while (     best_r > 1
               &&  best_r * best_th + (best_r - 1) * PIX16_TILE_VGAP > avail_h)
            best_r--;
      }
   }

   {
      int wf = (avail_w - (best_c - 1) * PIX16_TILE_GAP_X) / best_c;
      int wl = (avail_w - (best_last - 1) * PIX16_TILE_GAP_X) / best_last;
      if (wf < PIX16_TILE_MIN_W)
         wf = PIX16_TILE_MIN_W;
      if (wl < PIX16_TILE_MIN_W)
         wl = PIX16_TILE_MIN_W;

      pix16_grid_w = avail_w;

      if (   best_c == PIX16_GRID_COLS && best_r == PIX16_GRID_ROWS
          && wf == pix16_full_w && wl == pix16_last_w
          && best_th == PIX16_TILE_H)
         return;

      pix16_grid_cols  = best_c;
      pix16_grid_rows  = best_r;
      pix16_grid_last  = best_last;
      pix16_grid_w     = avail_w;
      pix16_full_w     = wf;
      pix16_last_w     = wl;
      pix16_tile_h     = best_th;
      pix16_row_stride = best_th + PIX16_TILE_VGAP;
      pix16_icon_h     = best_th - (3 + PIX16_LABEL_GAP + PIX16_LABEL_PAD
            + PIX16_GLYPH_H);
      pix->grid_valid  = false;   /* the page strip changed width */
   }
}

/* How many tiles a row of a page holds: the last row is drawn with wider
 * tiles and often fewer of them */
static size_t pix16_grid_row_count(size_t page, size_t row, size_t cnt)
{
   size_t per   = PIX16_GRID_PER_PAGE;
   size_t on    = cnt > page * per ? cnt - page * per : 0;
   size_t above = row * PIX16_GRID_COLS;
   size_t left  = on > above ? on - above : 0;
   if (row == (size_t)PIX16_GRID_ROWS - 1 && left > (size_t)pix16_grid_last)
      left = (size_t)pix16_grid_last;
   if (left > (size_t)PIX16_GRID_COLS)
      left = PIX16_GRID_COLS;
   return left;
}

/* The tile of that row lying under the given one: widest overlap first,
 * then nearest centre */
static size_t pix16_grid_col_for(size_t row, size_t count,
      size_t in, size_t cur_row)
{
   int tw_c    = PIX16_TILE_W_AT((int)cur_row);
   int tw_t    = PIX16_TILE_W_AT((int)row);
   int cx0     = (int)(in % PIX16_GRID_COLS) * (tw_c + PIX16_TILE_GAP_X);
   int cx1     = cx0 + tw_c;
   int ccen    = (cx0 + cx1) / 2;
   int best_ov = -1;
   int best_d  = 0x7fffffff;
   size_t best = 0;
   size_t k;

   for (k = 0; k < count; k++)
   {
      int tx0 = (int)k * (tw_t + PIX16_TILE_GAP_X);
      int tx1 = tx0 + tw_t;
      int ov  = (cx1 < tx1 ? cx1 : tx1) - (cx0 > tx0 ? cx0 : tx0);
      int d   = (tx0 + tx1) / 2 - ccen;
      if (d < 0)
         d = -d;
      if (ov > best_ov || (ov == best_ov && d < best_d))
      {
         best    = k;
         best_ov = ov;
         best_d  = d;
      }
   }
   return best;
}

/* A page's own layout: a page holding fewer systems grows its tiles to
 * fill the area, so a half-full last page looks like a small library */
static void pix16_grid_page_layout(pix16_t *pix, int avail_w, int avail_h,
      size_t page)
{
   size_t on = pix->grid_count > page * (size_t)PIX16_GRID_SLOTS
             ? pix->grid_count - page * (size_t)PIX16_GRID_SLOTS : 0;
   if (on > (size_t)PIX16_GRID_SLOTS)
      on = (size_t)PIX16_GRID_SLOTS;
   pix16_grid_layout(pix, avail_w, avail_h, on ? on : (size_t)1);
}

/* The systems grid, either theme: pages of tiles laid side by side,
 * the strip slides so the selected tile's page is in view */
static void pix16_grid_pages(pix16_t *pix, int x0, int y0,
      int avail_w, int avail_h, bool jrpg)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t sel_pos, page, p, first;
   int scroll, stride, glove_x = 0, glove_y = 0;
   bool glove = false;

   pix16_grid_layout(pix, avail_w, avail_h,
         pix->grid_count ? pix->grid_count : (size_t)1);
   stride = PIX16_ROW_STRIDE;
   if (pix->grid_count == 0)
   {
      const char *none = pix16_msg(MSG_PIX16_NO_PLAYLISTS);
      pix->grid_pages = 0;
      if (jrpg)
      {
         size_t cols = (size_t)((PIX16_GRID_W - 48) / PIX16_GLYPH_W);
         int lines   = pix16_wrap(NULL, 0, 0, none, 0, cols, 4, 12);
         pix16_window(pix, x0, y0, PIX16_GRID_W, 28 + lines * 12);
         pix->text_shadow = true;
         pix16_wrap(pix, x0 + 24, y0 + 16, none,
               pix->colors[PIX16_C_J_TEXT], cols, 4, 12);
         pix->text_shadow = false;
      }
      else
         pix16_wrap(pix, x0 + 8, y0 + 8, none, pix->colors[PIX16_C_VALUE],
               (size_t)((avail_w - 16) / PIX16_GLYPH_W), 4, 12);
      return;
   }

   pix->grid_pages = (pix->grid_count + PIX16_GRID_PER_PAGE - 1) / PIX16_GRID_PER_PAGE;
   sel_pos = pix16_grid_pos(pix, menu_st->selection_ptr);
   if (sel_pos < pix->grid_count)
      page = sel_pos / PIX16_GRID_PER_PAGE;
   else /* on a top button: keep showing the same page */
      page    = (pix->grid_page < pix->grid_pages) ? pix->grid_page : 0;
   pix->grid_page  = page;
   /* the page in view owns the sizes the navigation uses */
   pix16_grid_page_layout(pix, avail_w, avail_h, page);
   stride          = PIX16_ROW_STRIDE;
   scroll          = pix16_grid_scroll(pix, page);

   /* keep sliding tiles inside the grid area */
   pix16_clip_set(pix, x0 - 2, y0 - 2,
         x0 + PIX16_GRID_W + PIX16_SHADOW + 2,
         y0 + avail_h + 2);

   first = (size_t)(scroll / PIX16_PAGE_STRIDE);
   for (p = first; p <= first + 1 && p < pix->grid_pages; p++)
   {
      int px = x0 + (int)p * PIX16_PAGE_STRIDE - scroll;
      int i;
      bool here = (p == page);
      if (px >= pix->clip_x1 || px + PIX16_GRID_W + PIX16_SHADOW <= pix->clip_x0)
         continue;
      if (!here)
      {
         pix16_grid_page_layout(pix, avail_w, avail_h, p);
         stride = PIX16_ROW_STRIDE;
      }
      for (i = 0; i < PIX16_GRID_PER_PAGE; i++)
      {
         size_t d = p * PIX16_GRID_PER_PAGE + (size_t)i;
         int row  = i / PIX16_GRID_COLS;
         int tw   = PIX16_TILE_W_AT(row);
         int tx, ty;
         bool selected;
         if (d >= pix->grid_count)
            break;
         tx       = px + (i % PIX16_GRID_COLS) * (tw + PIX16_TILE_GAP_X);
         ty       = y0 + row * stride;
         selected = !PIX16_BAR_FOCUS(pix) && !pix->arcade_open
               && d == sel_pos;
         if (here) pix16_hit_add(pix, tx, ty, tw, PIX16_TILE_H, PIX16_HIT_ENTRY, pix->grid_map[d]);
         if (jrpg)
            pix16_j_grid_tile(pix, pix->grid_map[d], tx, ty, tw, selected);
         else
            pix16_grid_tile(pix, pix->grid_map[d], tx, ty, tw, selected);
         if (selected)
         {
            glove   = true;
            glove_x = tx - 4;
            glove_y = ty + (stride - 2 - 9) / 2;
         }
      }
      if (!here)
      {
         pix16_grid_page_layout(pix, avail_w, avail_h, page);
         stride = PIX16_ROW_STRIDE;
      }
   }

   /* the glove rests on the selected tile's left edge (JRPG theme);
    * drawn by the caller so it can slide to the top buttons too */
   if (jrpg && glove)
   {
      pix->sys_glove_on = true;
      pix->sys_glove_x  = glove_x;
      pix->sys_glove_y  = glove_y;
   }
   pix16_clip_reset(pix);
}

/* Page dots, right-aligned to right_x; returns the width used */
static int pix16_page_dots(pix16_t *pix, int right_x, int y,
      uint16_t on, uint16_t off)
{
   size_t start = 0;
   int n = (int)pix->grid_pages, i, w, x;
   if (pix->order_open || pix->arcade_open || pix->wiz.open)
      return 0;
   if (n <= 1)
      return 0;
   if (n > 12)
   {
      if (pix->grid_page > 6)
         start = MIN(pix->grid_page - 6, pix->grid_pages - 12);
      n = 12;
   }
   w = n * 7 - 2;
   x = right_x - w;
   for (i = 0; i < n; i++)
   {
      size_t first = (start + i) * PIX16_GRID_PER_PAGE;
      if (first < pix->grid_count)
         pix16_hit_add(pix, x + i * 7 - 1, y - 1, 7, 11,
               PIX16_HIT_PAGE, pix->grid_map[first]);
      pix16_fill(pix, x + i * 7, y + 2, 5, 5,
            (start + i == pix->grid_page) ? on : off);
   }
   return w + 6;
}

static void pix16_j_tile(pix16_t *pix, int x, int y, int w, int h,
      bool selected);

/* Solid rectangles in icon-local pixels. Clip each run as a unit,
 * keeping the entire shadow behind the foreground. */
#define PIX16_GEAR_N 14

typedef struct
{
   uint8_t x, y, w, h;
} pix16_icon_rect_t;

static void pix16_icon_rects(pix16_t *pix, int x, int y, uint16_t color,
      const pix16_icon_rect_t *rects, unsigned count, bool shadow)
{
   int pass;
   /* The gear, power button and heart all fit in a 14-pixel square.
    * Clip individual rectangles only at the edge of the viewport. */
   bool inside = x >= pix->clip_x0 && y >= pix->clip_y0
         && x + PIX16_GEAR_N + shadow <= pix->clip_x1
         && y + PIX16_GEAR_N + shadow <= pix->clip_y1;
   for (pass = shadow ? 1 : 0; pass >= 0; pass--)
   {
      unsigned i;
      uint16_t ink = pass ? pix->colors[PIX16_C_J_SHADOW] : color;
      if (inside)
      {
         uint16_t pair[2];
         uint16_t *base = pix->fb + (size_t)(y + pass - pix->fb_y) * pix->fb_stride
               + (x + pass - pix->fb_x);
         pair[0] = pair[1] = ink;
         for (i = 0; i < count; i++)
         {
            int r, k;
            const pix16_icon_rect_t *rect = &rects[i];
            int width = rect->w;
            for (r = 0; r < rect->h; r++)
            {
               uint16_t *dst = base + (rect->y + r) * pix->fb_stride + rect->x;
               for (k = 0; k + 1 < width; k += 2)
                  memcpy(dst + k, pair, sizeof(pair));
               if (k < width)
                  dst[k] = ink;
            }
         }
      }
      else
         for (i = 0; i < count; i++)
            pix16_fill(pix, x + rects[i].x + pass, y + rects[i].y + pass,
                  rects[i].w, rects[i].h, ink);
   }
}

static void pix16_gear_icon(pix16_t *pix, int x, int y, uint16_t color)
{
   static const pix16_icon_rect_t rects[] = {
      {  6,  0,  2, 2 }, {  2,  2,  2, 1 }, {  5,  2,  4, 1 },
      { 10,  2,  2, 1 }, {  2,  3, 10, 1 }, {  3,  4,  8, 1 },
      {  2,  5,  4, 1 }, {  8,  5,  4, 1 }, {  0,  6,  5, 2 },
      {  9,  6,  5, 2 }, {  2,  8,  4, 1 }, {  8,  8,  4, 1 },
      {  3,  9,  8, 1 }, {  2, 10, 10, 1 }, {  2, 11,  2, 1 },
      {  5, 11,  4, 1 }, { 10, 11,  2, 1 }, {  6, 12,  2, 2 }
   };
   pix16_icon_rects(pix, x, y, color, rects, ARRAY_SIZE(rects), pix->text_shadow);
}

static void pix16_power_icon(pix16_t *pix, int x, int y, uint16_t color)
{
   static const pix16_icon_rect_t rects[] = {
      {  6,  0,  2, 6 }, {  3,  1,  1, 1 }, { 10,  1,  1, 1 },
      {  2,  2,  2, 1 }, { 10,  2,  2, 1 }, {  1,  3,  2, 1 },
      { 11,  3,  2, 1 }, {  0,  4,  2, 5 }, { 12,  4,  2, 5 },
      {  1,  9,  2, 1 }, { 11,  9,  2, 1 }, {  1, 10,  3, 1 },
      { 10, 10,  3, 1 }, {  2, 11, 10, 1 }, {  4, 12,  6, 1 }
   };
   pix16_icon_rects(pix, x, y, color, rects, ARRAY_SIZE(rects), pix->text_shadow);
}

/* "+" for the Add System button, 11x11 */
static void pix16_plus_icon(pix16_t *pix, int x, int y, uint16_t color)
{
   if (pix->text_shadow)
   {
      pix16_fill(pix, x + 5, y + 1, 3, 11, pix->colors[PIX16_C_J_SHADOW]);
      pix16_fill(pix, x + 1, y + 5, 11, 3, pix->colors[PIX16_C_J_SHADOW]);
   }
   pix16_fill(pix, x + 4, y, 3, 11, color);
   pix16_fill(pix, x, y + 4, 11, 3, color);
}

/* HISTORY / FAVORITES buttons across the top of the systems screen,
 * the power button at the left end and the options gear at the right */
/* Two arrows, up and down: the arrange button */
static void pix16_order_icon(pix16_t *pix, int x, int y, uint16_t color)
{
   int i;
   for (i = 0; i < 4; i++)
   {
      pix16_fill(pix, x + 3 - i, y + i, 1 + 2 * i, 1, color);
      pix16_fill(pix, x + 3 - i, y + 10 - i, 1 + 2 * i, 1, color);
   }
}

static void pix16_draw_top_bar(pix16_t *pix, int x, int y, int w, int h,
      bool jrpg)
{
   const char *names[2];
   struct menu_state *menu_st  = menu_state_get_ptr();
   int focus                   = PIX16_BAR_FOCUS(pix) ? -1
                               : pix16_top_focus(pix, menu_st->selection_ptr);
   int shown[2], n = 0, k, gap = 4, bw;
   int gear_w                  = h;           /* square button */
   int gx                      = x + w - gear_w;

   names[0] = pix16_msg(MSG_PIX16_HISTORY);
   names[1] = pix16_msg(MSG_PIX16_FAVORITES);

   pix16_hit_add(pix, x, y, gear_w, h, PIX16_HIT_POWER, 0);
   pix16_hit_add(pix, gx, y, gear_w, h, PIX16_HIT_GEAR, 0);
   /* the power button */
   if (jrpg)
   {
      pix16_j_tile(pix, x, y, gear_w, h, pix->power_focus);
      pix->text_shadow = true;
      pix16_power_icon(pix, x + (gear_w - 14) / 2, y + (h - 13) / 2,
            pix->power_focus ? pix->conv(0xFFF07878)
                             : pix->colors[PIX16_C_J_TEXT]);
      pix->text_shadow = false;
      if (pix->power_focus)
      {
         pix->sys_glove_on = true;
         pix->sys_glove_x  = x - 8;         /* against its left edge */
         pix->sys_glove_y  = y + (h - 9) / 2;
      }
   }
   else
   {
      if (pix->power_focus)
         pix16_fill(pix, x - 1, y - 1, gear_w + 2, h + 2, pix->colors[PIX16_C_TEXT]);
      pix16_panel(pix, x, y, gear_w, h,
            pix->power_focus ? pix->colors[PIX16_C_RED] : pix->colors[PIX16_C_PANEL]);
      pix16_power_icon(pix, x + (gear_w - 14) / 2, y + (h - 13) / 2,
            pix->power_focus ? pix->colors[PIX16_C_TEXT] : pix->colors[PIX16_C_TEXT_DIM]);
   }
   x += gear_w + gap;
   w -= gear_w + gap;

   /* the gear */
   if (jrpg)
   {
      pix16_j_tile(pix, gx, y, gear_w, h, pix->gear_focus);
      pix->text_shadow = true;
      pix16_gear_icon(pix, gx + (gear_w - PIX16_GEAR_N) / 2, y + (h - PIX16_GEAR_N) / 2,
            pix->gear_focus ? pix->colors[PIX16_C_J_GOLD]
                            : pix->colors[PIX16_C_J_TEXT]);
      pix->text_shadow = false;
      if (pix->gear_focus)
      {
         pix->sys_glove_on = true;
         pix->sys_glove_x  = gx - 9;
         pix->sys_glove_y  = y + (h - 9) / 2;
      }
   }
   else
   {
      if (pix->gear_focus)
         pix16_fill(pix, gx - 1, y - 1, gear_w + 2, h + 2, pix->colors[PIX16_C_TEXT]);
      pix16_panel(pix, gx, y, gear_w, h,
            pix->gear_focus ? pix->tab_color[PIX16_TAB_SETUP] : pix->colors[PIX16_C_PANEL]);
      pix16_gear_icon(pix, gx + (gear_w - PIX16_GEAR_N) / 2, y + (h - PIX16_GEAR_N) / 2,
            pix->gear_focus ? pix->tab_fg[PIX16_TAB_SETUP] : pix->colors[PIX16_C_TEXT_DIM]);
   }
   w -= gear_w + gap;

   /* the + (Add System) button, left of the gear */
   {
      int ax = gx - gap - gear_w;
      pix16_hit_add(pix, ax, y, gear_w, h, PIX16_HIT_ADD, 0);
      if (jrpg)
      {
         pix16_j_tile(pix, ax, y, gear_w, h, pix->add_focus);
         pix->text_shadow = true;
         pix16_plus_icon(pix, ax + (gear_w - 11) / 2, y + (h - 11) / 2,
               pix->add_focus ? pix->colors[PIX16_C_J_GOLD]
                              : pix->colors[PIX16_C_J_TEXT]);
         pix->text_shadow = false;
         if (pix->add_focus)
         {
            pix->sys_glove_on = true;
            pix->sys_glove_x  = ax - 9;
            pix->sys_glove_y  = y + (h - 9) / 2;
         }
      }
      else
      {
         if (pix->add_focus)
            pix16_fill(pix, ax - 1, y - 1, gear_w + 2, h + 2, pix->colors[PIX16_C_TEXT]);
         pix16_panel(pix, ax, y, gear_w, h,
               pix->add_focus ? pix->conv(0xFF52C86A) : pix->colors[PIX16_C_PANEL]);
         pix16_plus_icon(pix, ax + (gear_w - 11) / 2, y + (h - 11) / 2,
               pix->add_focus ? pix->colors[PIX16_C_TEXT] : pix->colors[PIX16_C_TEXT_DIM]);
      }
      w -= gear_w + gap;
   }

   /* the order (arrange) button, left of the + */
   {
      int ox = gx - 2 * (gap + gear_w);
      pix16_hit_add(pix, ox, y, gear_w, h, PIX16_HIT_ORDER, 0);
      if (jrpg)
      {
         pix16_j_tile(pix, ox, y, gear_w, h, pix->order_focus);
         pix->text_shadow = true;
         pix16_order_icon(pix, ox + (gear_w - 7) / 2, y + (h - 11) / 2,
               pix->order_focus ? pix->colors[PIX16_C_J_GOLD]
                                : pix->colors[PIX16_C_J_TEXT]);
         pix->text_shadow = false;
         if (pix->order_focus)
         {
            pix->sys_glove_on = true;
            pix->sys_glove_x  = ox - 9;
            pix->sys_glove_y  = y + (h - 9) / 2;
         }
      }
      else
      {
         if (pix->order_focus)
            pix16_fill(pix, ox - 1, y - 1, gear_w + 2, h + 2, pix->colors[PIX16_C_TEXT]);
         pix16_panel(pix, ox, y, gear_w, h,
               pix->order_focus ? pix->tab_color[PIX16_TAB_SETUP]
                                : pix->colors[PIX16_C_PANEL]);
         pix16_order_icon(pix, ox + (gear_w - 7) / 2, y + (h - 11) / 2,
               pix->order_focus ? pix->colors[PIX16_C_DARK_TEXT]
                                : pix->colors[PIX16_C_TEXT_DIM]);
      }
      w -= gear_w + gap;
   }
   for (k = 0; k < 2; k++)
      if (pix->top_idx[k] != PIX16_TOP_NONE)
         shown[n++] = k;
   if (n == 0)
      return;
   bw = (w - gap * (n - 1)) / n;

   for (k = 0; k < n; k++)
   {
      int which    = shown[k];
      int bx       = x + k * (bw + gap);
      bool sel     = (focus == which);
      size_t cols  = bw > 12 ? (size_t)((bw - 12) / PIX16_GLYPH_W) : 0;
      int tx       = bx + (bw - pix16_text_w_max(names[which], cols)) / 2;
      int ty       = y + (h - PIX16_GLYPH_H) / 2;

      pix16_hit_add(pix, bx, y, bw, h, PIX16_HIT_ENTRY, pix->top_idx[which]);
      if (jrpg)
      {
         pix16_j_tile(pix, bx, y, bw, h, sel);
         pix->text_shadow = true;
         pix16_text_ticker(pix, tx, ty, names[which],
               sel ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_J_TEXT],
               cols, sel);
         pix->text_shadow = false;
         if (sel)
         {
            pix->sys_glove_on = true;
            pix->sys_glove_x  = tx - 17;
            pix->sys_glove_y  = ty - 1;
         }
      }
      else
      {
         uint16_t bg = sel ? pix->tab_color[PIX16_TAB_LISTS] : pix->colors[PIX16_C_PANEL];
         uint16_t fg = sel ? pix->tab_fg[PIX16_TAB_LISTS]    : pix->colors[PIX16_C_TEXT_DIM];
         if (sel)
            pix16_fill(pix, bx - 1, y - 1, bw + 2, h + 2, pix->colors[PIX16_C_TEXT]);
         pix16_panel(pix, bx, y, bw, h, bg);
         pix16_text_ticker(pix, tx, ty, names[which], fg, cols, sel);
      }
   }
}

/* Window listing the arcade collections, over the grid */
static void pix16_draw_game_menu(pix16_t *pix, bool jrpg);

static bool pix16_popup_window(pix16_t *pix, int x, int y, int w, int h);

/* The manage actions that apply to the picked system, in draw order */
enum { PIX16_MG_MERGE = 0, PIX16_MG_UNMERGE, PIX16_MG_RENAME,
       PIX16_MG_ICON, PIX16_MG_HIDE, PIX16_MG_BACK };

static size_t pix16_mg_rows(pix16_t *pix, int *act)
{
   size_t n = 0;
   const char *host = pix16_group_host_of(pix->mg_member);
   bool hidden   = host && string_is_equal_noncase(host, "HIDDEN");
   bool merged   = host && !string_is_equal_noncase(host, "HOME")
                && !string_is_equal_noncase(host, "ARCADE") && !hidden;
   bool split = merged || hidden || pix16_groups_has_members(pix->mg_member);
   if (!act)
      return 4 + split + !hidden;
   act[n++] = PIX16_MG_MERGE;
   if (split)
      act[n++] = PIX16_MG_UNMERGE;
   act[n++] = PIX16_MG_RENAME;
   act[n++] = PIX16_MG_ICON;
   if (!hidden)
      act[n++] = PIX16_MG_HIDE;
   act[n++] = PIX16_MG_BACK;
   return n;
}

/* Every playlist, tiles and members alike, so merged and hidden systems
 * can be seen and acted on from the arrange window */
static void pix16_order_fill(pix16_t *pix, bool refresh)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t i;
   size_t previous = pix->order_n;
   pix->order_n = 0;
   if (!list)
      return;
   if (list->size > pix->order_cap)
   {
      pix16_order_slot_t *slots;
      unsigned *rows;
      size_t stride = sizeof(*slots) + sizeof(*rows);
      if (list->size > INT_MAX || list->size > SIZE_MAX / stride)
         return;
      slots = (pix16_order_slot_t*)realloc(pix->order_slots, list->size * stride);
      if (!slots)
         return;
      rows = (unsigned*)(slots + list->size);
      /* Non-playlist entries can grow the list without changing the
       * arrangement. Move pending edits before filling the new slots. */
      if (refresh && previous)
         memmove(rows, slots + pix->order_cap, previous * sizeof(*rows));
      pix->order_slots = slots;
      pix->order_row = rows;
      pix->order_cap = list->size;
   }
   for (i = 0; i < list->size; i++)
   {
      const char *lbl;
      const char *host;
      if (list->list[i].type != FILE_TYPE_PLAYLIST_COLLECTION
            || !list->list[i].path)
         continue;
      lbl = pix16_display_label(pix, i);
      host = pix16_group_host_of(list->list[i].path);
      if (pix->order_n >= previous || pix->order_slots[pix->order_n].index != i)
         refresh = false;
      pix->order_slots[pix->order_n].index = (unsigned)i;
      pix->order_slots[pix->order_n].state =
           (host && string_is_equal_noncase(host, "HIDDEN")) ? 2
         : (host && !string_is_equal_noncase(host, "HOME")
               && !string_is_equal_noncase(host, "ARCADE")) ? 1
         : 0;
      strlcpy(pix->order_slots[pix->order_n].label, lbl ? lbl : "",
            sizeof(pix->order_slots[0].label));
      pix->order_n++;
   }

   /* Group and icon edits update labels without discarding pending
    * moves. Only reuse the permutation if every slot still matches. */
   if (refresh && previous == pix->order_n)
      return;
   for (i = 0; i < pix->order_n; i++)
      pix->order_row[i] = (unsigned)i;

   /* The list comes in the menu's own order; show the arrangement the
    * user set instead, so the window does not fall back to alphabetical
    * the moment it is reopened */
   if (!pix16_order_tried)
      pix16_order_load();
   if (pix16_order_n && pix->order_n > 1)
   {
      /* Preserve the window's existing stable order, including -1
       * for new playlists. Resolve each path just once. */
      for (i = 0; i < pix->order_n; i++)
      {
         size_t pos = i;
         pix->order_slots[i].rank = pix16_order_rank(list, pix->order_slots[i].index);
         while (pos && pix->order_slots[pix->order_row[pos - 1]].rank > pix->order_slots[i].rank)
            pos--;
         if (pos < i)
         {
            memmove(pix->order_row + pos + 1, pix->order_row + pos,
                  (i - pos) * sizeof(*pix->order_row));
            pix->order_row[pos] = (unsigned)i;
         }
      }
   }
}

static void pix16_order_move(pix16_t *pix, int delta)
{
   int row = pix->order_sel;
   unsigned slot = pix->order_row[row];
   pix->order_row[row] = pix->order_row[row + delta];
   pix->order_row[row + delta] = slot;
   pix->order_sel += delta;
}

/* What the second row says: a hidden system comes back, a member splits
 * out, a host splits everything it holds */
static const char *pix16_mg_label(const pix16_t *pix, int act)
{
   if (act == PIX16_MG_MERGE)
      return pix16_msg(MSG_PIX16_MG_MERGE);
   if (act == PIX16_MG_HIDE)
      return pix16_msg(MSG_PIX16_MG_HIDE);
   if (act == PIX16_MG_RENAME)
      return pix16_msg(MSG_PIX16_MG_RENAME);
   if (act == PIX16_MG_ICON)
      return pix16_msg(MSG_PIX16_MG_ICON);
   if (act == PIX16_MG_UNMERGE)
   {
      const char *host = pix16_group_host_of(pix->mg_member);
      if (host && string_is_equal_noncase(host, "HIDDEN"))
         return pix16_msg(MSG_PIX16_MG_SHOW);
      if (pix16_groups_has_members(pix->mg_member))
         return pix16_msg(MSG_PIX16_MG_SPLIT_ALL);
      return pix16_msg(MSG_PIX16_MG_UNMERGE);
   }
   return pix16_msg(MSG_PIX16_TAB_BACK);
}

static void pix16_mg_open(pix16_t *pix)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t idx;
   if (!list || (size_t)pix->order_sel >= pix->order_n)
      return;
   idx = pix->order_slots[pix->order_row[pix->order_sel]].index;
   if (idx >= list->size || !list->list[idx].path)
      return;
   pix16_order_base(list->list[idx].path, pix->mg_member, sizeof(pix->mg_member));
   strlcpy(pix->mg_name, pix->order_slots[pix->order_row[pix->order_sel]].label, sizeof(pix->mg_name));
   pix->mg_sel  = 0;
   pix->mg_pick = false;
   pix->mg_open = true;
   pix16_sfx(PIX16_SFX_OK);
}

/* merge targets: every other system on the grid */
/* rebuild the open order window's rows after an edit */
static void pix16_order_refresh(pix16_t *pix)
{
   if (!pix->order_open)
      return;
   pix16_order_fill(pix, true);
   if (pix->order_n && (size_t)pix->order_sel >= pix->order_n)
      pix->order_sel = (int)pix->order_n - 1;
}

static void pix16_mg_apply(pix16_t *pix, int action)
{
   switch (action)
   {
      case PIX16_MG_MERGE:
         pix->mg_n = pix->order_n ? pix->order_n - 1 : 0;
         if (pix->mg_n)
         {
            pix->mg_pick = true;
            pix->mg_sel  = 0;
         }
         break;
      case PIX16_MG_UNMERGE:
         {
            if (!pix16_groups_unmerge(pix16_selection_buf(), pix->mg_member))
            {
               pix16_save_error("pix16_groups.txt");
               return;
            }
            /* the order window stays open: rebuild its rows so a system
             * that just came back loses its [H] and its dim colour */
            pix16_order_refresh(pix);
            pix->mg_open = false;
            menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
            pix16_sfx(PIX16_SFX_BACK);
         }
         break;
      case PIX16_MG_RENAME:
         {
            menu_input_ctx_line_t line;
            memset(&line, 0, sizeof(line));
            line.label         = pix16_msg(MSG_PIX16_WIZ_SYSTEM_NAME);
            line.label_setting = "pix16_system_name";
            line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
            line.cb            = pix16_mg_kb_cb;
            pix16_mg_owner     = pix;
            menu_input_dialog_start(&line);
         }
         break;
      case PIX16_MG_ICON:
         {
            /* The final entry is the table sentinel. */
            pix->mg_n = sizeof(pix16_systems) / sizeof(pix16_systems[0]) - 1;
            if (pix->mg_n)
            {
               pix->mg_pick      = true;
               pix->mg_icon      = true;
               pix->mg_sel       = 0;
            }
         }
         break;
      case PIX16_MG_HIDE:
         if (!pix16_groups_set(pix->mg_member, "HIDDEN"))
         {
            pix16_save_error("pix16_groups.txt");
            return;
         }
         pix->mg_open = false;
         pix16_order_refresh(pix);
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         pix16_sfx(PIX16_SFX_OK);
         break;
      default:
         pix->mg_open = false;
         pix->mg_pick = false;
         pix16_sfx(PIX16_SFX_BACK);
         break;
   }
}

static void pix16_mg_pick_apply(pix16_t *pix, size_t row)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t idx;
   char target[NAME_MAX_LENGTH];

   if (pix->mg_icon && !pix->mg_icons && row == 0)
   {
      struct pix16_icon_list *icons = pix16_icon_scan();
      if (!icons || !icons->count)
      {
         pix16_notify(pix16_msg(icons ? MSG_PIX16_NO_ITEMS : MSG_MISSING_ASSETS));
         pix16_icon_free(icons);
         return;
      }
      pix->mg_icons = icons;
      pix->mg_sel = 0;
      pix->mg_begin = 0;
      return;
   }
   if (pix->mg_icons)
   {
      const char *nm = pix16_mg_pick_text(pix, row);
      if (!nm || !*nm || !pix16_ovr_set(&pix16_icons, pix->mg_member, NULL, nm))
         return;
      pix->mg_open      = false;
      pix->mg_pick      = false;
      pix->mg_icon      = false;
      pix16_icon_close(pix);
      pix16_order_refresh(pix);
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      pix16_sfx(PIX16_SFX_OK);
      return;
   }

   if (pix->mg_icon)
   {
      /* the popular list maps to system table entries, not to playlists,
       * so it cannot go through the merge path below */
      if (row == 0)
         return;                          /* MORE... is not an icon */
      row--;
      if (row >= pix->mg_n)
         return;
      if (!pix16_ovr_set(&pix16_icons, pix->mg_member, NULL, pix16_systems[row].playlist))
         return;
   }
   else
   {
      if (row >= pix->mg_n || !list)
         return;
      idx = pix->order_slots[pix16_merge_slot(pix, row)].index;
      if (idx >= list->size || !list->list[idx].path)
         return;
      pix16_order_base(list->list[idx].path, target, sizeof(target));
      if (!pix16_groups_set(pix->mg_member, target))
      {
         pix16_save_error("pix16_groups.txt");
         return;
      }
   }
   pix->mg_open    = false;
   pix->mg_pick    = false;
   pix->mg_icon    = false;
   pix16_order_refresh(pix);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   pix16_sfx(PIX16_SFX_OK);
}

static void pix16_mg_input(pix16_t *pix, enum menu_action action)
{
   /* Actions and pickers share row IDs. Drop the old targets before
    * a transition can give the same row a different meaning. */
   if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK || action == MENU_ACTION_START)
   {
      pix16_cancel_press(pix);
      pix16_clear_hits(pix);
   }
   if (pix->mg_pick)
   {
      switch (action)
      {
         case MENU_ACTION_UP:
            if (pix->mg_sel > 0) { pix->mg_sel--; pix16_sfx(PIX16_SFX_UP); }
            break;
         case MENU_ACTION_DOWN:
            if ((size_t)(pix->mg_sel + 1) < pix16_mg_pick_count(pix))
            { pix->mg_sel++; pix16_sfx(PIX16_SFX_DOWN); }
            break;
         case MENU_ACTION_OK:
         case MENU_ACTION_START:
            pix16_mg_pick_apply(pix, (size_t)pix->mg_sel);
            break;
         case MENU_ACTION_CANCEL:
            pix->mg_pick = false;
            pix->mg_icon = false;
            pix16_icon_close(pix);
            pix->mg_sel  = 0;
            pix16_sfx(PIX16_SFX_BACK);
            break;
         default:
            break;
      }
   }
   else
   {
      int acts[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
      size_t n = pix16_mg_rows(pix, acts);
      switch (action)
      {
         case MENU_ACTION_UP:
            if (pix->mg_sel > 0) { pix->mg_sel--; pix16_sfx(PIX16_SFX_UP); }
            break;
         case MENU_ACTION_DOWN:
            if ((size_t)(pix->mg_sel + 1) < n) { pix->mg_sel++; pix16_sfx(PIX16_SFX_DOWN); }
            break;
         case MENU_ACTION_OK:
         case MENU_ACTION_START:
            pix16_mg_apply(pix, acts[pix->mg_sel]);
            break;
         case MENU_ACTION_CANCEL:
            pix->mg_open = false;
            pix16_sfx(PIX16_SFX_BACK);
            break;
         default:
            break;
      }
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

#define PIX16_MG_ROW_H 14
#define PIX16_MG_ROWS ((PIX16_FB_HEIGHT - 2 * PIX16_SAFE - 34) / PIX16_MG_ROW_H)

/* Keep Back above the scrollable rows, including on narrow layouts. */
static void pix16_order_header(pix16_t *pix, int x, int y, int w,
      const char *title, uint16_t color, bool jrpg)
{
   const char *back = pix16_msg(MSG_PIX16_GUIDE_BACK);
   int label_w = pix16_text_w_max(back, 8);
   int label_x = x + w - 8 - label_w;
   pix16_button_t button;
   int button_x;
   pix16_measure_face(pix, false, &button);
   button_x = label_x - button.width;
   pix16_text_fit(pix, x + 8, y + 6, title, color,
         (size_t)((button_x - x - 16) / PIX16_GLYPH_W));
   pix16_okback(pix, button_x, y + 4, false, jrpg, &button);
   pix16_text_fit(pix, label_x, y + 6, back, color, 8);
   pix16_hit_add(pix, label_x, y + 3, label_w, 13,
         PIX16_HIT_ACTION, MENU_ACTION_CANCEL);
}

/* Actions for one system: merge it into another tile, split it out,
 * or hide it from the grid. Merging works like ARCADE: one tile that
 * opens a picker of the systems inside it. */
static void pix16_draw_manage(pix16_t *pix, bool jrpg)
{
   int w = PIX16_FB_WIDTH - 2 * PIX16_SAFE - 40, row_h = PIX16_MG_ROW_H, h, x, y, i;
   uint16_t fg  = jrpg ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_TEXT];
   uint16_t sel = jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW];
   int acts[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
   int max_rows = PIX16_MG_ROWS;
   int rows;
   int first = 0;
   size_t n;
   const char *title;

   if (pix->mg_pick)
   {
      n     = pix16_mg_pick_count(pix);
      title = pix->mg_icon ? pix16_msg(MSG_PIX16_MG_ICON_TITLE)
            : pix16_msg(MSG_PIX16_MG_MERGE_TITLE);
   }
   else
   {
      n = pix16_mg_rows(pix, acts);
      title = pix->mg_name;
   }

   rows = (int)n > max_rows ? max_rows : (int)n;
   pix->mg_begin = pix16_scroll_begin((size_t)pix->mg_sel, n,
         (size_t)rows, pix->mg_begin);
   first = (int)pix->mg_begin;
   h = 34 + rows * row_h;
   x = PIX16_SAFE + (PIX16_FB_WIDTH - 2 * PIX16_SAFE - w) / 2;
   y = PIX16_SAFE + (PIX16_FB_HEIGHT - 2 * PIX16_SAFE - h) / 2;
   pix16_clear_hits(pix);
   pix16_window(pix, x, y, w, h);
   pix->text_shadow = jrpg;
   if (pix->mg_pick)
      pix16_order_header(pix, x, y, w, title, sel, jrpg);
   else
      pix16_text(pix, x + 8, y + 6, title, sel, 1, (size_t)((w - 16) / PIX16_GLYPH_W));
   for (i = 0; i < rows; i++)
   {
      int row = first + i;
      const char *label = pix->mg_pick ? pix16_mg_pick_text(pix, row)
                                       : pix16_mg_label(pix, acts[row]);
      int ry = y + 20 + i * row_h;
      pix16_hit_add(pix, x + 6, ry - 1, w - 12, row_h, PIX16_HIT_MANAGE, row);
      if (row == pix->mg_sel)
         pix16_vgradient(pix, x + 6, ry - 1, w - 12, row_h, pix->sel_top, pix->sel_bot);
      pix16_text(pix, x + 10, ry + 1, label,
            row == pix->mg_sel ? pix->colors[PIX16_C_TEXT] : fg, 1,
            (size_t)((w - 22) / PIX16_GLYPH_W));
      if (row == pix->mg_sel)
         pix16_glove_cursor(pix, x - 13, ry - 1);
   }
   pix16_scrollbar(pix, x + w, y + 19, rows * row_h, pix->mg_begin,
         (size_t)rows, n, PIX16_HIT_MANAGE, jrpg);
   pix->text_shadow = false;
}

#define PIX16_ORDER_ROW_H 12
#define PIX16_ORDER_ROWS ((PIX16_FB_HEIGHT - 2 * PIX16_SAFE - 40) / PIX16_ORDER_ROW_H)

/* System order window: the grid's systems as a list the user reorders */
static void pix16_draw_order(pix16_t *pix, bool jrpg)
{
   int w        = PIX16_FB_WIDTH - 2 * PIX16_SAFE - 16;
   int row_h    = PIX16_ORDER_ROW_H;
   int max_rows = PIX16_ORDER_ROWS;
   int rows     = (int)pix->order_n;
   int first    = 0;
   int h, x, y, i;
   uint16_t fg  = jrpg ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_TEXT];
   uint16_t sel = jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW];

   if (rows > max_rows)
      rows = max_rows;
   /* Hovering a visible row must not move the list under the pointer. */
   pix->order_begin = pix16_scroll_begin((size_t)pix->order_sel,
         pix->order_n, (size_t)rows, pix->order_begin);
   first = (int)pix->order_begin;
   h = 46 + rows * row_h;
   x = PIX16_SAFE + (PIX16_FB_WIDTH - 2 * PIX16_SAFE - w) / 2;
   y = PIX16_SAFE + (PIX16_FB_HEIGHT - 2 * PIX16_SAFE - h) / 2;

   pix16_clear_hits(pix);
   pix16_window(pix, x, y, w, h);
   pix->text_shadow = jrpg;
   pix16_order_header(pix, x, y, w, pix16_msg(MSG_PIX16_ORDER_TITLE), sel, jrpg);
   for (i = 0; i < rows; i++)
   {
      char marked[80];
      const pix16_order_slot_t *slot = &pix->order_slots[pix->order_row[first + i]];
      const char *label = slot->label;
      int ry = y + 20 + i * row_h;
      if (slot->state == 2)
      {
         snprintf(marked, sizeof(marked), "[H] %s", label);
         label = marked;
      }
      pix16_hit_add(pix, x + 6, ry - 1, w - 12, row_h, PIX16_HIT_ORDER_ROW, first + i);
      if (first + i == pix->order_sel)
         pix16_vgradient(pix, x + 6, ry - 1, w - 12, row_h, pix->sel_top, pix->sel_bot);
      {
         uint16_t col = fg;
         if (slot->state == 1)
            col = pix->colors[PIX16_C_VALUE];
         else if (slot->state == 2)
            col = pix->colors[PIX16_C_TEXT_DIM];
         pix16_text(pix, x + 10, ry + 1, label, col, 1,
               (size_t)((w - 22) / PIX16_GLYPH_W));
      }
      if (first + i == pix->order_sel && !pix->mg_open)
         pix16_glove_cursor(pix, x - 13, ry - 1);   /* one glove at a time */
   }
   {
      int hx = x + 8;
      int hy = y + h - 26;
      int actions_x;
      uint16_t pill_bg = pix->tab_color[PIX16_TAB_SETUP];
      uint16_t pill_fg = pix->tab_fg[PIX16_TAB_SETUP];
      const char *save = pix16_msg(MSG_PIX16_ORDER_SAVE);
      enum menu_button_symbol face = MENU_SYMBOL_NONE;
      const char *select_name = pix16_select_name(pix, &face);
      int save_w = pix16_text_w(save);
      pix16_button_t button;
      /* The controller moves rows with Left/Right. Show the resulting
       * direction for pointer users and keep both buttons stationary. */
      int move_x = x + w - 8 - 46;
      pix16_text_fit(pix, hx, hy + 2, pix16_msg(MSG_PIX16_ORDER_HINT),
            fg, (size_t)((move_x - hx - 4) / PIX16_GLYPH_W));
      for (i = 0; i < 2; i++)
      {
         int k, bx = move_x + i * 24;
         bool enabled = i ? (size_t)(pix->order_sel + 1) < pix->order_n
                          : pix->order_sel > 0;
         if (enabled)
         {
            pix16_fill(pix, bx, hy, 22, 11, pill_bg);
            pix16_hit_add(pix, bx, hy - 1, 22, 13, PIX16_HIT_ACTION,
                  i ? MENU_ACTION_RIGHT : MENU_ACTION_LEFT);
         }
         for (k = 0; k < 5; k++)
            pix16_fill(pix, bx + 10 - k, hy + (i ? 7 - k : 3 + k),
                  1 + 2 * k, 1, enabled ? pill_fg : pix->colors[PIX16_C_LAVENDER]);
      }
      hx  = x + 8;
      hy += 13;
      pix16_measure_face(pix, true, &button);
      hx += pix16_okback(pix, hx, hy, true, jrpg, &button) + 4;
      pix16_text(pix, hx, hy + 2, save, fg, 1, 0);
      pix16_hit_add(pix, hx, hy - 1, save_w, 13,
            PIX16_HIT_ACTION, MENU_ACTION_OK);
      hx += save_w + 10;
      actions_x = hx;
      if (select_name)
         hx += pix16_pill(pix, hx, hy, select_name,
               pix16_text_w(select_name) + PIX16_PILL_PAD(pix), pill_bg, pill_fg) + 4;
      else
      {
         pix16_face_icon(pix, hx, hy, face, pix->buttons);
         hx += 14;
      }
      if (x + w - 8 > hx)
      {
         const char *actions = pix16_msg(MSG_PIX16_ORDER_ACTIONS);
         size_t cols = (size_t)((x + w - 8 - hx) / PIX16_GLYPH_W);
         pix16_text_fit(pix, hx, hy + 2, actions, fg, cols);
         hx += pix16_text_w_max(actions, cols);
      }
      pix16_hit_add(pix, actions_x, hy - 1, hx - actions_x, 13,
            PIX16_HIT_ACTION, MENU_ACTION_INFO);
   }
   pix16_scrollbar(pix, x + w, y + 19, rows * row_h, pix->order_begin,
         (size_t)rows, pix->order_n, PIX16_HIT_ORDER_ROW, jrpg);
   pix->text_shadow = false;
   if (pix->mg_open)
      pix16_draw_manage(pix, jrpg);
}

static void pix16_draw_arcade_picker(pix16_t *pix, bool jrpg)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t cursor, count = pix16_picker_count(pix);
   int row_h  = 14;
   int rows   = count > PIX16_PICK_ROWS ? PIX16_PICK_ROWS : (int)count;
   int w      = (pix->picker_pce && count <= 2) ? 144 : 232;
   char head[NAME_MAX_LENGTH];
   int h, x, y, k;

   pix16_clear_hits(pix);
   if (!list || count == 0)
      return;
   if (pix->arcade_sel >= count)
      pix->arcade_sel = count - 1;
   pix->arcade_begin = pix16_scroll_begin(pix->arcade_sel, count,
         (size_t)rows, pix->arcade_begin);
   cursor = pix16_picker_seek(pix, pix->arcade_begin);
   h = 28 + rows * row_h + 6;
   x = (PIX16_FB_WIDTH  - w) / 2;
   y = (PIX16_FB_HEIGHT - h) / 2;

   if (jrpg)
   {
      if (!pix16_popup_window(pix, x, y, w, h))
         return;
   }
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, w, 2, pix->conv(0xFFF08A2A));
   }
   pix->text_shadow = jrpg;
   if (pix->picker_pce)
      strlcpy(head, pix16_msg(MSG_PIX16_PC_ENGINE), sizeof(head));
   else if (pix->picker_host != PIX16_TOP_NONE && pix->picker_host < list->size)
   {
      const char *hp = list->list[pix->picker_host].path;
      pix16_system_title(hp ? path_basename(hp) : "", head, sizeof(head));
   }
   else
      strlcpy(head, pix16_msg(MSG_PIX16_ARCADE), sizeof(head));
   pix16_text_fit(pix, x + 12, y + 10, head,
         jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW],
         (size_t)((w - 24) / PIX16_GLYPH_W));

   for (k = 0; k < rows; k++)
   {
      size_t a = pix->arcade_begin + (size_t)k;
      size_t idx = pix16_picker_next(pix, &cursor);
      char name[NAME_MAX_LENGTH];
      int ty   = y + 28 + k * row_h + 3;
      bool sel = (a == pix->arcade_sel);
      const char *ap;
      const char *label = name;
      if (idx >= list->size)
         break;
      pix16_hit_add(pix, x + 6, ty - 3, w - 12, row_h, PIX16_HIT_ARCADE, a);
      ap = list->list[idx].path;
      if (pix->picker_pce && a < 2)
         label = pix16_msg(a == 0 ? MSG_PIX16_CARTRIDGE : MSG_PIX16_CD_ROM);
      else
         pix16_system_title(ap ? path_basename(ap) : "", name, sizeof(name));
      if (!jrpg && sel)
         pix16_fill(pix, x + 6, ty - 3, w - 12, row_h - 1, pix->conv(0xFFF08A2A));
      pix16_text_ticker(pix, x + 26, ty, label,
            jrpg ? pix->colors[PIX16_C_J_TEXT]
                 : (sel ? pix->colors[PIX16_C_DARK_TEXT] : pix->colors[PIX16_C_TEXT_DIM]),
            (size_t)((w - 38) / PIX16_GLYPH_W), sel);
      if (sel && jrpg)
      {
         pix->text_shadow = false;
         pix16_glove_at(pix, x + 9, ty - 1, pix16_glove_context(pix, 9));
         pix->text_shadow = true;
      }
      else if (sel)
         pix16_cursor(pix, x + 12, ty, pix->colors[PIX16_C_DARK_TEXT]);
   }
   pix16_scrollbar(pix, x + w, y + 28, rows * row_h, pix->arcade_begin,
         (size_t)rows, count, PIX16_HIT_ARCADE, jrpg);
   pix->text_shadow = false;
}

static void pix16_wiz_open(pix16_t *pix);
static void pix16_draw_wizard(pix16_t *pix, bool jrpg);

/* The whole systems screen below the background: top buttons, grid,
 * glove. Keeps the selection on something that is shown. */
static void pix16_systems_screen(pix16_t *pix, bool jrpg)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   int x       = PIX16_SAFE;
   int w       = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   int bar_h   = jrpg ? 24 : PIX16_BAR_H;
   int grid_y  = (jrpg ? PIX16_SAFE + 24 + 3 : PIX16_SAFE + PIX16_BAR_H + PIX16_GAP)
               + PIX16_GRID_DY;
   int grid_h  = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H - 4 - grid_y;

   /* back from options: put the cursor on the gear */
   if (pix->flags & PIX16_FLAG_RETURN_GEAR)
   {
      pix->flags     &= ~PIX16_FLAG_RETURN_GEAR;
      pix->gear_focus = true;
      if (pix->top_idx[1] != PIX16_TOP_NONE)
         menu_st->selection_ptr = pix->top_idx[1];
      else if (pix->top_idx[0] != PIX16_TOP_NONE)
         menu_st->selection_ptr = pix->top_idx[0];
   }

   if (     pix16_top_focus(pix, menu_st->selection_ptr) < 0
         && pix16_grid_pos(pix, menu_st->selection_ptr) == pix->grid_count)
   {
      /* selection is on something hidden (e.g. Import Content) */
      if (pix->grid_count > 0)
         menu_st->selection_ptr = pix->grid_map[0];
      else if (pix->top_idx[0] != PIX16_TOP_NONE)
         menu_st->selection_ptr = pix->top_idx[0];
      else if (pix->top_idx[1] != PIX16_TOP_NONE)
         menu_st->selection_ptr = pix->top_idx[1];
   }

   /* back from the core downloader: carry on adding the system */
   if (pix->wiz.resume)
   {
      pix16_wiz_open(pix);
      pix->add_focus = true;
   }

   pix->sys_glove_on = false;
   pix16_draw_top_bar(pix, x, PIX16_SAFE, w, bar_h, jrpg);

   /* nothing in the grid yet: say so instead of showing empty space */
   pix->empty_show = false;
   if (pix->grid_count == 0 && !pix->wiz.open)
   {
      const char *none = pix16_msg(MSG_PIX16_NO_SYSTEMS);
      const char *add  = pix16_msg(MSG_PIX16_GUIDE_ADD_SYSTEM);
      int nw = pix16_text_w(none);
      int aw = (int)pix16_strlen_glyphs(add)  * PIX16_GLYPH_W;
      int bw = 208, bh = 56;
      int bx, by;
      if (bw < nw + 24)
         bw = nw + 24;
      if (bw < aw + 24)
         bw = aw + 24;
      if (bw > w)
         bw = w;
      bx = x + (w - bw) / 2;
      by = grid_y + (grid_h - bh) / 2;
      pix->text_shadow = jrpg;
      pix16_window(pix, bx, by, bw, bh);
      pix16_text_fit(pix, bx + (bw - nw) / 2 > bx + 8 ? bx + (bw - nw) / 2 : bx + 8,
            by + 12, none, pix->colors[PIX16_C_J_TEXT],
            (size_t)((bw - 16) / PIX16_GLYPH_W));
      pix16_text_fit(pix, bx + (bw - aw) / 2 > bx + 8 ? bx + (bw - aw) / 2 : bx + 8,
            by + 30, add, pix->colors[PIX16_C_J_GOLD],
            (size_t)((bw - 16) / PIX16_GLYPH_W));
      pix->text_shadow = false;
      pix16_hit_add(pix, bx, by, bw, bh, PIX16_HIT_ADD, 0);
      pix->empty_rect.x = (int16_t)bx;
      pix->empty_rect.y = (int16_t)by;
      pix->empty_rect.w = (int16_t)bw;
      pix->empty_rect.h = (int16_t)bh;
      pix->empty_rect.kind = 0;
      pix->empty_show    = true;
   }

   pix16_grid_pages(pix, x, grid_y, w, grid_h, jrpg);

   if (pix->sys_glove_on && !pix->arcade_open && !pix->wiz.open && !pix->order_open)
      pix16_glove_at(pix, pix->sys_glove_x, pix->sys_glove_y,
            pix16_glove_context(pix, 1));

   if (pix->order_open)
      pix16_draw_order(pix, jrpg);
   else if (pix->arcade_open)
      pix16_draw_arcade_picker(pix, jrpg);
   else if (pix->wiz.open)
      pix16_draw_wizard(pix, jrpg);
}


/* Bottom bar of the grid: button guide and page dots */
static void pix16_draw_grid_footer(pix16_t *pix)
{
   int y = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H;
   pix16_draw_guide(pix, PIX16_SAFE,
         PIX16_FB_WIDTH - PIX16_SAFE - 6 * PIX16_GLYPH_W - 4, y, false);
   pix16_page_dots(pix, PIX16_FB_WIDTH - PIX16_SAFE, y,
         pix->colors[PIX16_C_YELLOW], pix->colors[PIX16_C_LAVENDER]);
}

static void pix16_draw_messagebox(pix16_t *pix, const char *msg)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   bool confirm = menu_st->dialog_st.button_count ||
         (menu_st->dialog_st.confirm_msg && menu_st->dialog_st.confirm_cmd);
   int max_w      = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   int max_lines  = (PIX16_FB_HEIGHT - 2 * PIX16_SAFE - 12 - (confirm ? 16 : 0)) / 11;
   int longest    = 0, cur = 0, lines, w, h, x, y;
   size_t cols;
   const char *p;
   uint16_t text_c = pix->colors[PIX16_C_DARK_TEXT];

   pix16_clear_hits(pix);
   for (p = msg; *p; )
   {
      uint32_t cp = pix16_utf8_next(&p);
      if (cp == '\n')
         cur = 0;
      else if ((cur += pix16_cp_units(cp)) > longest)
         longest = cur;
   }

   w = longest * PIX16_UNIT_W + 16;
   if (w > max_w)
      w = max_w;
   if (confirm && w < 22 * PIX16_GLYPH_W)
      w = 22 * PIX16_GLYPH_W;
   cols  = (size_t)((w - 16) / PIX16_GLYPH_W);
   lines = pix16_wrap(NULL, 0, 0, msg, 0, cols, max_lines, 11);
   h     = lines * 11 + 12 + (confirm ? 16 : 0);
   x     = (PIX16_FB_WIDTH - w) / 2;
   y     = (PIX16_FB_HEIGHT - h) / 2;

   if (pix->theme == PIX16_THEME_JRPG)
   {
      /* window frame needs a little more room */
      x -= 4; y -= 4; w += 8; h += 8;
      pix16_window(pix, x, y, w, h);
      x += 4; y += 4; w -= 8; h -= 8;
      text_c = pix->colors[PIX16_C_J_TEXT];
   }
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PAPER]);
      pix16_fill(pix, x, y, w, 2, pix->colors[PIX16_C_RED]);
   }
   pix16_wrap(pix, x + 8, y + 7, msg, text_c, cols, max_lines, 11);

   if (confirm)
   {
      menu_dialog_buttons_t buttons;
      const char *labels[MENU_DIALOG_BUTTONS_MAX];
      pix16_button_t legends[2];
      bool ok[MENU_DIALOG_BUTTONS_MAX];
      bool show = !menu_st->legend_pointer;
      unsigned k;
      int remaining = w - 16 + 6; /* No gap before the first button. */
      int bx[MENU_DIALOG_BUTTONS_MAX], bw[MENU_DIALOG_BUTTONS_MAX];
      int by = y + h - 14;
      int hover = -1;
      menu_dialog_get_buttons(menu_st, &buttons);
      /* Borrow each caption once. Reserve the same OK space as focus
       * moves between choices, measuring the shared button only once. */
      legends[0].width = legends[1].width = 0;
      for (k = 0; k < buttons.count; k++)
      {
         labels[k] = pix16_msg((enum msg_hash_enums)buttons.label[k]);
         bw[k] = (int)pix16_strlen_glyphs(labels[k]) * PIX16_GLYPH_W + 8;
         if (show)
         {
            ok[k] = menu_dialog_button_action(buttons.icon[k]) == MENU_ACTION_OK;
            if (!legends[ok[k]].width)
               pix16_measure_face(pix, ok[k], &legends[ok[k]]);
            bw[k] += legends[ok[k]].width;
            remaining -= bw[k] + 6;
         }
      }
      if (show && remaining < 0)
      {
         /* Keep the captions intact when a remap is too wide. */
         show = false;
         for (k = 0; k < buttons.count; k++)
            bw[k] -= legends[ok[k]].width;
      }
      menu_dialog_buttons_layout(bw, buttons.count, 6, x + 8, w - 16, bx);
      for (k = 0; k < buttons.count; k++)
      {
         int label_x = bx[k] + 4;
         bool lit;
         if (pix->pointer_type != MENU_POINTER_DISABLED
               && pix->pointer_x >= bx[k] && pix->pointer_x < bx[k] + bw[k]
               && pix->pointer_y >= by - 1 && pix->pointer_y < by + 12)
            hover = (int)k;
         lit = (int)k == hover || (int)k == buttons.highlight;
         if (lit && pix->theme != PIX16_THEME_JRPG)
            pix16_fill(pix, bx[k], by - 1, bw[k], 12,
                  pix->colors[PIX16_C_J_BG]);
         if (show)
         {
            const pix16_button_t *button = &legends[ok[k]];
            if (buttons.icon[k] != MENU_DIALOG_ICON_OK_DIM)
               pix16_draw_face(pix, label_x, by,
                     pix->theme == PIX16_THEME_JRPG, button);
            label_x += button->width;
         }
         pix16_text(pix, label_x, by + 1, labels[k], text_c, 1, 0);
         if (pix->theme == PIX16_THEME_JRPG && (int)k == buttons.highlight)
            pix16_glove_at(pix, bx[k] - 10, by,
                  pix16_glove_context(pix, 78));
      }
      menu_dialog_set_hover(menu_st, hover);
   }
}

/* The OSK's special keys are Unicode arrows; give them ASCII labels
 * the 8x8 font can draw */
static const char *pix16_osk_key_label(const char *k)
{
   if (!k)
      return "";
   if (memcmp(k, "\xe2\x87\xa6", 3) == 0) return pix16_msg(MSG_PIX16_OSK_DEL);
   if (memcmp(k, "\xe2\x8f\x8e", 3) == 0) return pix16_msg(MSG_PIX16_OSK_OK);
   if (memcmp(k, "\xe2\x87\xa7", 3) == 0) return pix16_msg(MSG_PIX16_OSK_UPPER);
   if (memcmp(k, "\xe2\x87\xa9", 3) == 0) return pix16_msg(MSG_PIX16_OSK_LOWER);
   if (memcmp(k, "\xe2\x8a\x95", 3) == 0) return "+";   /* next page */
   if (memcmp(k, "\xe2\x8c\x82", 3) == 0) return "#";   /* home/symbols */
   return k;
}

/* On-screen keyboard: label, entry field and the 11x4 key grid */
static void pix16_draw_osk(pix16_t *pix)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *label          = input_driver_text_entry_label();
   const char *buffer         = menu_input_dialog_get_buffer();
   int osk_ptr                = menu_st->osk_ptr;
   char **grid                = menu_st->osk_grid;
   int key_w                  = 24, key_h = 16;
   int w                      = key_w * OSK_CHARS_PER_LINE + 12;
   int h                      = 46 + key_h * 4 + 6;
   int x                      = (PIX16_FB_WIDTH  - w) / 2;
   int y                      = (PIX16_FB_HEIGHT - h) / 2;
   size_t cols                = (size_t)((w - 12) / PIX16_GLYPH_W);
   size_t blen;
   int i;

   pix16_clear_hits(pix);
   if (pix->theme == PIX16_THEME_JRPG)
      pix16_window(pix, x - 4, y - 4, w + 8, h + 8);
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, w, 2, pix->colors[PIX16_C_GREEN]);
   }
   pix16_text_fit(pix, x + 6, y + 8, label,
         pix->theme == PIX16_THEME_JRPG
         ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW], cols);

   /* entry field shows the tail of the buffer plus a cursor */
   pix16_fill(pix, x + 6, y + 20, w - 12, 14,
         pix->theme == PIX16_THEME_JRPG
         ? pix->colors[PIX16_C_J_EDGE] : pix->colors[PIX16_C_PAPER]);
   blen = 0;
   if (buffer)
   {
      const char *tail = buffer;
      tail = pix16_text_tail(tail, cols - 2);
      blen = (size_t)pix16_text_w(tail);
      pix16_text(pix, x + 9, y + 23, tail,
            pix->theme == PIX16_THEME_JRPG
            ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_DARK_TEXT], 1, 0);
   }
   pix16_fill(pix, x + 9 + (int)blen, y + 23, 2, 8,
         pix->colors[PIX16_C_RED]);

   if (input_osk_native_active() || !grid || !grid[0])
      return;

   for (i = 0; i < OSK_CHARS_PER_LINE * 4; i++)
   {
      int kx         = x + 6 + (i % OSK_CHARS_PER_LINE) * key_w;
      int ky         = y + 42 + (i / OSK_CHARS_PER_LINE) * key_h;
      const char *k  = grid[i];
      bool sel       = (i == osk_ptr);
      size_t klen;

      if (!k)
         continue;
      pix16_hit_add(pix, kx, ky, key_w, key_h, PIX16_HIT_OSK, i);
      k = pix16_osk_key_label(k);
      if (sel)
         pix16_fill(pix, kx + 1, ky + 1, key_w - 2, key_h - 2,
               pix->colors[PIX16_C_YELLOW]);
      klen = pix16_strlen_glyphs(k);
      if (klen > 3)
         klen = 3;
      pix16_text(pix, kx + (key_w - pix16_text_w_max(k, klen)) / 2,
            ky + 4, k,
            sel ? pix->colors[PIX16_C_DARK_TEXT] : pix->colors[PIX16_C_TEXT],
            1, klen);
   }
}

/* ------------------------------------------------------------------
 * Driver callbacks
 * ------------------------------------------------------------------ */

/* ------------------------------------------------------------------
 * JRPG theme screens
 * ------------------------------------------------------------------ */

#define PIX16_J_BAR_H   24
#define PIX16_J_HELP_H  40

/* The gold diamond marks the current page. Only the list or BACK
 * owns the glove, matching the action taken by Confirm. */
static void pix16_j_tabs(pix16_t *pix, int active, int x, int y, int w, int h)
{
   int order[PIX16_TAB_COUNT];
   const char *names[PIX16_TAB_COUNT + 1];
   int slots[PIX16_TAB_COUNT + 1];
   int n     = pix16_opt_tabs(order);
   int cur   = pix->opt_back ? n : pix16_opt_pos(active);
   int avail = w - 12;
   int slot  = avail / (n + 1);
   int ty    = y + (h - PIX16_GLYPH_H) / 2;
   int sx    = x + 6;
   bool fits = true;
   int i;

   for (i = 0; i <= n; i++)
   {
      names[i] = pix16_msg((i == n) ? MSG_PIX16_TAB_BACK
            : pix16_tabs[order[i]].name);
      slots[i] = slot;
      if (18 + pix16_text_w(names[i]) + 4 > slot)
         fits = false;
   }
   /* long names: the selected tab in full, the others share the rest */
   if (!fits && n > 0)
   {
      int min_other = 18 + 3 * PIX16_GLYPH_W + 4;
      int cur_w     = 18 + pix16_text_w(names[cur]) + 4;
      if (cur_w > avail - n * min_other)
         cur_w = avail - n * min_other;
      for (i = 0; i <= n; i++)
         slots[i] = (i == cur) ? cur_w : (avail - cur_w) / n;
   }

   pix16_window(pix, x, y, w, h);
   for (i = 0; i <= n; i++)
   {
      size_t cols = slots[i] > 22 ? (size_t)((slots[i] - 22) / PIX16_GLYPH_W) : 0;
      pix16_hit_add(pix, sx, y, slots[i], h, i == n ? PIX16_HIT_BACK : PIX16_HIT_TAB, i == n ? 0 : order[i]);
      if (i < n && order[i] == active)
      {
         int cx = sx + 10;
         int cy = y + h / 2;
         int d;
         for (d = -3; d <= 3; d++)
         {
            int r = 3 - abs(d);
            pix16_fill(pix, cx - r, cy + d, 2 * r + 1, 1, pix->colors[PIX16_C_J_GOLD]);
         }
      }
      if (i == cur)
      {
         if (i == n)
            pix16_glove_cursor(pix, sx + 2, ty - 1);
         pix16_text_fit(pix, sx + 18, ty, names[i], pix->colors[PIX16_C_J_TEXT], cols);
      }
      else
         pix16_text_fit(pix, sx + 18, ty, names[i],
               (i == n) ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_J_DIM],
               cols);
      sx += slots[i];
   }
}

static void pix16_j_title(pix16_t *pix, const char *title, bool clock, bool scroll,
      int x, int y, int w, int h)
{
   int ty        = y + (h - PIX16_GLYPH_H) / 2;
   size_t max_ch = (size_t)((w - 20 - (clock ? 48 : 0)) / PIX16_GLYPH_W);

   pix16_window(pix, x, y, w, h);
   pix->text_upper = true;
   pix16_text_ticker(pix, x + 10, ty, title ? title : "",
         pix->colors[PIX16_C_J_GOLD], max_ch, scroll);
   pix->text_upper = false;
   if (clock)
      pix16_draw_clock(pix, x + w - 10, ty, pix->colors[PIX16_C_J_TEXT]);
}

/* List window: no highlight bar, just the glove */
/* About panel, shown in the list window while BACK is highlighted */
static void pix16_j_about(pix16_t *pix, int x, int y, int w, int h)
{
   settings_t *settings = config_get_ptr();
   struct video_viewport vp;
   char res[48], crt_super[64];
   const char *rows[8][2];
   const char *dev, *crt, *pad;
   float hz;
   int n = 0, k, ty;
   int label_w, label_max = (w - 20) * 3 / 5;
   size_t max_val;

   /* output mode right now (with CRT SwitchRes this is the real mode) */
   memset(&vp, 0, sizeof(vp));
   res[0] = '\0';
   if (video_driver_get_viewport_info(&vp) && VIDEO_SCALE_W(vp.full_dims))
   {
      hz = video_driver_get_window_refresh_rate();
      if (hz <= 0.0f)
         hz = video_driver_get_refresh_rate();
      if (hz > 0.0f)
         snprintf(res, sizeof(res), "%ux%u @ %.2fHZ",
               VIDEO_SCALE_W(vp.full_dims), VIDEO_SCALE_H(vp.full_dims), hz);
      else
         snprintf(res, sizeof(res), "%ux%u",
               VIDEO_SCALE_W(vp.full_dims), VIDEO_SCALE_H(vp.full_dims));
   }
   else
      strlcpy(res, "-", sizeof(res));

   /* the strings themselves where nothing is formatted */
   if (!settings || !settings->uints.crt_switch_resolution)
      crt = pix16_msg(MSG_PIX16_OFF);
   else if (settings->uints.crt_switch_resolution_super)
   {
      snprintf(crt_super, sizeof(crt_super), pix16_msg(MSG_PIX16_ON_SUPER),
            settings->uints.crt_switch_resolution_super);
      crt = crt_super;
   }
   else
      crt = pix16_msg(MSG_PIX16_ON);

   dev = input_config_get_device_display_name(0);
   if (string_is_empty(dev))
      dev = input_config_get_device_name(0);
   pad = string_is_empty(dev) ? pix16_msg(MSG_PIX16_NONE) : dev;

   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_RETROARCH);
   rows[n++][1] = PACKAGE_VERSION;
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_VIDEO_DRIVER);
   rows[n++][1] = settings ? settings->arrays.video_driver : "-";
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_RESOLUTION);
   rows[n++][1] = res;
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_CRT_SWITCHRES);
   rows[n++][1] = crt;
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_AUDIO_DRIVER);
   rows[n++][1] = settings ? settings->arrays.audio_driver : "-";
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_INPUT_DRIVER);
   rows[n++][1] = settings ? settings->arrays.input_joypad_driver : "-";
   rows[n][0] = pix16_msg(MSG_PIX16_ABOUT_CONTROLLER);
   rows[n++][1] = pad;

   /* labels as wide as the longest, leaving the values room */
   label_w = 14 * PIX16_GLYPH_W;
   for (k = 0; k < n; k++)
   {
      int lw = pix16_text_w(rows[k][0]) + 2 * PIX16_GLYPH_W;
      if (lw > label_w)
         label_w = lw;
   }
   if (label_w > label_max)
      label_w = label_max;
   max_val = (size_t)((w - 20 - label_w) / PIX16_GLYPH_W);

   pix16_window(pix, x, y, w, h);
   ty = y + 10;
   pix16_text(pix, x + 10, ty, pix16_msg(MSG_PIX16_ABOUT), pix->colors[PIX16_C_J_GOLD], 1, 0);
   ty += 15;
   for (k = 0; k < n && ty + PIX16_GLYPH_H <= y + h - 5; k++)
   {
      pix16_text_ticker(pix, x + 10, ty, rows[k][0], pix->colors[PIX16_C_J_DIM],
            (size_t)(label_w / PIX16_GLYPH_W - 1), true);
      /* the value in capitals as drawn, from the value itself */
      pix->text_upper = true;
      pix16_text_ticker(pix, x + 10 + label_w, ty,
            rows[k][1] ? rows[k][1] : "-",
            pix->colors[PIX16_C_J_VALUE], max_val, true);
      pix->text_upper = false;
      ty += PIX16_J_ROW_H;
   }
}

/* ------------------------------------------------------------------
 * Favourites: a toggle in a game's Start menu, hearts in the lists
 * ------------------------------------------------------------------ */

#define PIX16_FAV_LABEL "pix16_fav_toggle"

static bool pix16_is_favorite(const char *content_path)
{
   return g_defaults.content_favorites
       && !string_is_empty(content_path)
       && playlist_entry_exists(g_defaults.content_favorites, content_path);
}

/* The list on screen is the Favorites playlist itself */
static bool pix16_viewing_favorites(void)
{
   settings_t *settings = config_get_ptr();
   playlist_t *pl       = playlist_get_cached();
   const char *conf     = pl ? playlist_get_conf_path(pl) : NULL;
   return settings && !string_is_empty(conf)
       && string_is_equal(conf, settings->paths.path_content_favorites);
}

/* The game the Start menu (Run / Load State / ...) is for */
static const struct playlist_entry *pix16_fav_target(void)
{
   menu_handle_t *menu = menu_state_get_ptr()->driver_data;
   playlist_t *pl      = playlist_get_cached();
   const struct playlist_entry *e = NULL;
   if (!menu || !pl || menu->rpl_entry_selection_ptr >= playlist_size(pl))
      return NULL;
   playlist_get_index(pl, menu->rpl_entry_selection_ptr, &e);
   return (e && !string_is_empty(e->path)) ? e : NULL;
}

/* A game's Start menu (not in a game): put the toggle under "Run" */
static void pix16_fav_add_entry(void)
{
   menu_rows_t *list = pix16_selection_buf();
   const struct playlist_entry *e;
   size_t k;
   if (     !list || list->size < 1
         || list->list[0].type != FILE_TYPE_PLAYLIST_ENTRY
         || pix16_in_quick_menu()
         || !g_defaults.content_favorites)
      return;
   for (k = 0; k < list->size; k++)
      if (list->list[k].label && string_is_equal(list->list[k].label, PIX16_FAV_LABEL))
         return;
   if (!(e = pix16_fav_target()))
      return;
   /* RetroArch's own "Add to Favorites" (when its setting is on) would
    * be a second, one-way copy of the toggle: take it out */
   for (k = 0; k < list->size; k++)
      if (     list->list[k].label
            && string_is_equal(list->list[k].label,
               MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST_STR))
      {
         struct menu_row tmp = list->list[k];
         memmove(&list->list[k], &list->list[k + 1],
               (list->size - k - 1) * sizeof(struct menu_row));
         list->list[list->size - 1] = tmp;
         menu_rows_pop(list, NULL);
         break;
      }
   if (menu_entries_append(list,
            pix16_is_favorite(e->path) ? pix16_msg(MSG_PIX16_REMOVE_FROM_FAVORITES)
                  : pix16_msg(MENU_ENUM_LABEL_VALUE_ADD_TO_FAVORITES),
            PIX16_FAV_LABEL, MSG_UNKNOWN, MENU_SETTING_ACTION, 0, 0, NULL)
         && list->size >= 3)
   {
      /* move it from the end up to row 1 */
      struct menu_row tmp = list->list[list->size - 1];
      memmove(&list->list[2], &list->list[1],
            (list->size - 2) * sizeof(struct menu_row));
      list->list[1] = tmp;
   }
}

static void pix16_fav_toggle(pix16_t *pix)
{
   const struct playlist_entry *e = pix16_fav_target();
   playlist_t *fav = g_defaults.content_favorites;
   if (!e || !fav)
      return;
   if (playlist_entry_exists(fav, e->path))
      playlist_delete_by_path(fav, e->path);
   else
   {
      struct playlist_entry ne;
      playlist_t *pl         = playlist_get_cached();
      const char *core_path  = e->core_path;
      const char *core_name  = e->core_name;
      /* "DETECT": take the playlist's default core so it can launch */
      if (string_is_empty(core_path) || string_is_equal(core_path, "DETECT"))
      {
         core_path = pl ? playlist_get_default_core_path(pl) : NULL;
         core_name = pl ? playlist_get_default_core_name(pl) : NULL;
      }
      memset(&ne, 0, sizeof(ne));
      ne.path      = e->path;
      ne.label     = e->label;
      ne.core_path = (char*)(string_is_empty(core_path) ? "DETECT" : core_path);
      ne.core_name = (char*)(string_is_empty(core_name) ? "DETECT" : core_name);
      ne.db_name   = e->db_name;
      ne.crc32     = e->crc32;
      playlist_push(fav, &ne);
   }
   menu_playlist_write(fav);
   pix16_sfx(PIX16_SFX_OK);
   /* rebuild the list so the toggle shows its new text */
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* 7x6 pixel heart, always shadowed */
static void pix16_heart(pix16_t *pix, int x, int y)
{
   static const pix16_icon_rect_t rects[] = {
      { 1, 0, 2, 1 }, { 4, 0, 2, 1 }, { 0, 1, 7, 2 },
      { 1, 3, 5, 1 }, { 2, 4, 3, 1 }, { 3, 5, 1, 1 }
   };
   pix16_icon_rects(pix, x, y, pix->conv(0xFFF04868), rects, ARRAY_SIZE(rects), true);
   pix16_fill(pix, x + 1, y + 1, 1, 1, pix->conv(0xFFFFD0E0));
}

static void pix16_j_list(pix16_t *pix, int x, int y, int w, int h, bool split)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   menu_settings_span_t group = {0};
   size_t group_limit         = 0;
   size_t selection           = menu_st->selection_ptr;
   size_t i, begin, rows, count;
   int row_y0, row_y;
   int glove_x = 0, glove_y = 0;
   bool has_glove             = false;
   bool show_glove;
   bool hearts                = false;

   pix16_window(pix, x, y, w, h);
   pix->sel_cut = false;

   count = list ? list->size : 0;
   rows  = (size_t)((h - 12) / PIX16_J_ROW_H);
   if (menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH)
      count = 0;

   if (list && list->browser_status
         && !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH))
   {
      if (count < rows)
         pix16_draw_browser_status(pix, (enum msg_hash_enums)list->browser_status, x + 6, y + (int)count * PIX16_J_ROW_H,
               w - 12, h - (int)count * PIX16_J_ROW_H, pix->colors[PIX16_C_J_DIM]);
      if (!count)
         return;
   }
   if (count == 0)
   {
      pix16_text(pix, x + 24, y + 9,
            pix16_msg(menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH
               ? MSG_LOADING : MSG_PIX16_NO_ITEMS),
            pix->colors[PIX16_C_J_DIM], 1, 0);
      return;
   }

   begin      = pix16_scroll(selection, count, rows);
   if (selection < count && menu_has_settings_groups(pix16_menu_stack(), MENU_SETTINGS_TAB))
      group_limit = MIN(count, begin + rows);
   row_y0     = y + 6 + ((h - 12) - (int)rows * PIX16_J_ROW_H) / 2;
   show_glove = !(pix->opt_back && pix16_stack_depth() == 1);

   /* Selection bar. It rides with the glove, so the highlight and the
    * finger move as one; drawn before the rows so their text stays on
    * top of it. */
   if (selection >= begin && selection < begin + rows)
   {
      int pad   = (PIX16_J_ROW_H - PIX16_GLYPH_H) / 2;
      int ty    = row_y0 + (int)(selection - begin) * PIX16_J_ROW_H + pad;
      int bar_y = ty - pad;
      if (show_glove)
      {
         pix16_glove_update(pix, x + 7, ty - 1,
               pix16_glove_context(pix, 2 + (unsigned)x), &glove_x, &glove_y);
         bar_y     = glove_y + 1 - pad;
         has_glove = true;
      }
      pix16_vgradient(pix, x + 6, bar_y, w - 12, PIX16_J_ROW_H,
            pix->sel_top, pix->sel_bot);
   }

   /* game lists get a heart column (not the Favorites list itself) */
   {
      size_t k;
      hearts = false;
      for (k = begin; k < count && k < begin + rows; k++)
         if (list->list[k].type == FILE_TYPE_RPL_ENTRY)
         {
            hearts = !pix16_viewing_favorites();
            break;
         }
   }

   for (i = begin, row_y = row_y0; i < count && i < begin + rows;
         i++, row_y += PIX16_J_ROW_H)
   {
      bool selected    = (i == selection);
      const char *label, *value;
      size_t value_len = 0, max_label;
      int ty           = row_y + (PIX16_J_ROW_H - PIX16_GLYPH_H) / 2;
      int lx = x + 24 + (hearts ? 10 : 0);
      int right        = x + w - 12;

      pix16_hit_add(pix, x + 6, row_y, w - 12, PIX16_J_ROW_H, PIX16_HIT_ENTRY, i);
      label = pix16_list_row(pix, list, i, split, &value);
      if (list->list[i].label && string_is_equal(list->list[i].label, PIX16_FAV_LABEL))
         value = NULL;   /* the toggle has no "..." */

      if (group_limit)
         pix16_group_mark(pix, list, &group, i, group_limit, selection,
               x + 21, row_y,
               PIX16_J_ROW_H, pix->colors[PIX16_C_J_GOLD], pix->colors[PIX16_C_J_DIM]);

      lx += pix16_core_icon(pix, &list->list[i], lx, row_y,
            right - lx, PIX16_J_ROW_H);
      if (pix->entry.bind_key || !string_is_empty(value))
         value_len = pix16_draw_row_value(pix, value, lx,
               right, ty, pix->colors[PIX16_C_J_VALUE], selected);
      if (pix->entry.flags & MENU_ENTRY_FLAG_CHECKED)
         value_len = pix16_checked_mark(pix, right, value_len, ty,
               pix->colors[PIX16_C_J_GOLD]);

      {
         if (     hearts && list->list[i].type == FILE_TYPE_RPL_ENTRY
               && pix16_is_favorite(list->list[i].label))
            pix16_heart(pix, x + 23, ty + 1);
         if (pix->entry.dropdown_id != MSG_UNKNOWN && right - lx >= 16 * PIX16_GLYPH_W)
         {
            pix16_dropdown(pix, right, ty, pix->colors[PIX16_C_J_VALUE]);
            value_len = 7;
         }

         max_label = (size_t)((right - lx - 4
                  - (value_len ? (int)(value_len + 1) * PIX16_GLYPH_W : 0))
                  / PIX16_GLYPH_W);
         if (pix16_list_label(pix, lx, ty, label,
                  pix->colors[PIX16_C_J_TEXT], max_label, selected) && selected)
            pix->sel_cut = true;
      }
   }

   if (has_glove)
      pix16_glove_cursor(pix, glove_x, glove_y);

   /* more above / below: little gold arrows on the frame */
   if (begin > 0)
      pix16_text(pix, x + w - 14, y + 2, "^", pix->colors[PIX16_C_J_GOLD], 1, 0);
   if (begin + rows < count)
      pix16_text(pix, x + w - 14, y + h - 10, "v", pix->colors[PIX16_C_J_GOLD], 1, 0);

   pix16_scrollbar(pix, x + w, row_y0, (int)rows * PIX16_J_ROW_H,
         begin, rows, count, PIX16_HIT_ENTRY, true);
}

static void pix16_j_help(pix16_t *pix, const char *text,
      int x, int y, int w, int h)
{
   pix16_window(pix, x, y, w, h);
   if (!string_is_empty(text))
      pix16_wrap_scroll(pix, x + 10, y + 9, NULL, 0, text,
            pix->colors[PIX16_C_J_TEXT],
            (size_t)((w - 20) / PIX16_GLYPH_W), 2, 12);
}

/* Systems grid, JRPG style: every tile is a small window; the
 * selected one is brighter, framed in light and gold, with the glove */
static void pix16_j_tile(pix16_t *pix, int x, int y, int w, int h,
      bool selected)
{
   pix16_record(pix, x, y, w, h, PIX16_RECT_TILE);
   pix16_round_fill(pix, x, y, w, h, 1, pix->colors[PIX16_C_J_EDGE]);
   if (selected)
   {
      pix16_round_fill(pix, x + 1, y + 1, w - 2, h - 2, 1,
            pix->colors[PIX16_C_J_BORDER]);
      pix16_fill(pix, x + 2, y + 2, w - 4, h - 4, pix->colors[PIX16_C_J_GOLD]);
      pix16_vgradient(pix, x + 3, y + 3, w - 6, h - 6,
            pix->sel_top, pix->sel_bot);
   }
   else
   {
      pix16_round_fill(pix, x + 1, y + 1, w - 2, h - 2, 1,
            pix->colors[PIX16_C_J_BORDER_LO]);
      pix16_vgradient(pix, x + 2, y + 2, w - 4, h - 4,
            pix->win_top, pix->win_bot);
   }
}

static void pix16_j_grid_tile(pix16_t *pix, size_t list_idx, int tx,
      int ty, int tw, bool selected)
{
   pix16_tile_info_t t;
   int bob = 0;
   pix16_tile_info(pix, list_idx, &t);

   if (selected && !pix->reduced_motion)
   {
      /* the chosen console floats up and down a pixel */
      static const int8_t seq[6] = { 0, -1, -1, 0, 1, 1 };
      bob = seq[(menu_driver_get_current_time() / 1000 / 130) % 6];
   }
   pix16_j_tile(pix, tx, ty, tw, PIX16_TILE_H, selected);
   pix->text_shadow = true;
   pix16_tile_icon(pix, &t, tx, ty + 3 + bob, tw, pix->colors[PIX16_C_J_TEXT],
         pix->colors[PIX16_C_J_GOLD]);
   pix16_tile_label(pix, &t, tx,
         ty + PIX16_TILE_H - PIX16_LABEL_PAD - PIX16_GLYPH_H, tw,
         selected ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_J_TEXT],
         selected);
   pix->text_shadow = false;
}


/* ------------------------------------------------------------------
 * Button guide
 * ------------------------------------------------------------------ */

typedef struct
{
   const char *label;
   pix16_button_t button;
   int label_w;
   char key;          /* 'A' ok, 'B' back, 'L' shoulders, 'S' start */
} pix16_guide_item_t;

/* At most OK, Back, Start and one pair of shoulders. */
#define PIX16_GUIDE_MAX 4
typedef struct
{
   pix16_guide_item_t items[PIX16_GUIDE_MAX];
   pix16_button_t shoulder_r;
} pix16_guide_t;

static bool pix16_is_grid_view(void);

/* What the buttons do right now */
static size_t pix16_guide_build(pix16_t *pix, pix16_guide_item_t *g)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   size_t sel                 = menu_st->selection_ptr;
   size_t n                   = 0;

#define PIX16_G(k, l) do { \
   if (n < PIX16_GUIDE_MAX) { g[n].key = (k); g[n].label = (l); n++; } \
} while (0)
   /* System Order draws its own controls. A second OK target here
    * would save the order or run the highlighted management action. */
   if (pix->order_open)
      return 0;
   if (pix->order_focus)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_ORDER));
      return n;
   }
   if (pix->quit_confirm)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OK));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
   }
   else if (pix->wiz.open)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_SELECT));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
   }
   else if (pix->arcade_open)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OPEN));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
   }
   else if (pix->game_menu_open)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OK));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
   }
   else if (pix16_in_quick_menu() && !pix->qm_full)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OK));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_RESUME));
      PIX16_G('S', pix16_msg(MSG_PIX16_GUIDE_MORE));
   }
   else if (pix16_is_grid_view())
   {
      PIX16_G('A', pix->gear_focus ? pix16_msg(MSG_PIX16_GUIDE_OPTIONS)
                 : pix->power_focus ? pix16_msg(MSG_PIX16_GUIDE_EXIT)
                 : pix->add_focus ? pix16_msg(MSG_PIX16_GUIDE_ADD_SYSTEM)
                 : pix16_msg(MSG_PIX16_GUIDE_OPEN));
      if (pix->grid_pages > 1 && !PIX16_BAR_FOCUS(pix))
         PIX16_G('L', pix16_msg(MSG_PIX16_GUIDE_PAGE));
   }
   else if (pix16_in_quick_menu())
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OK));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
   }
   else if (list && sel < list->size
         && list->list[sel].type == FILE_TYPE_RPL_ENTRY)
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_PLAY));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
      PIX16_G('S', pix16_msg(MSG_PIX16_GUIDE_MORE));
      PIX16_G('L', pix16_msg(MSG_PIX16_GUIDE_PAGE));
   }
   else
   {
      PIX16_G('A', pix16_msg(MSG_PIX16_GUIDE_OK));
      PIX16_G('B', pix16_msg(MSG_PIX16_GUIDE_BACK));
      if (list && sel < list->size && pix16_root_tab() == PIX16_TAB_SETUP)
      {
         const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
               list->list[sel].actiondata;
         if (menu_cbs_start_resets_setting(cbs))
            PIX16_G('R', msg_hash_to_str(MSG_RESET));
      }
      PIX16_G('L', pix16_stack_depth() <= 1 ? pix16_msg(MSG_PIX16_GUIDE_TABS) : pix16_msg(MSG_PIX16_GUIDE_PAGE));
   }
#undef PIX16_G
   return n;
}

static int pix16_pill(pix16_t *pix, int x, int y, const char *text,
      int w, uint16_t bg, uint16_t fg)
{
   bool sh = pix->text_shadow;
   pix16_round_fill(pix, x, y, w, 10, 1, bg);
   pix->text_shadow = false;
   pix16_text(pix, x + PIX16_PILL_PAD(pix) / 2, y + 1, text, fg, 1, 0);
   pix->text_shadow = sh;
   return w;
}

static void pix16_measure_guide_button(pix16_t *pix, pix16_button_t *button,
      enum menu_action action, int pad)
{
   if (pix->guide.keys && !pix->guide.unified)
   {
      button->face = action == MENU_ACTION_START ? MENU_SYMBOL_KEY_SPACE
            : action == MENU_ACTION_SCROLL_UP ? MENU_SYMBOL_KEY_PGUP : MENU_SYMBOL_KEY_PGDN;
      button->text  = NULL;
      button->width = 10;
      return;
   }
   button->text = pix16_button_label(pix, action);
   if (pix->guide.keys)
   {
      button->face = menu_key_symbol_id(button->text);
      if (button->face != MENU_SYMBOL_NONE)
      {
         button->text  = NULL;
         button->width = 10;
         return;
      }
   }
   button->width = pix16_text_w(button->text) + pad;
}

/* Resolve only this item's controls. Keep the same names, face and
 * pixel advances for the draw pass, even when the guide has pages. */
static int pix16_guide_item_width(pix16_t *pix, pix16_guide_item_t *it,
      pix16_button_t *right)
{
   int pad = PIX16_PILL_PAD(pix);
   int w;
   it->label_w = pix16_text_w(it->label);
   w = it->label_w + PIX16_GUIDE_GAP(pix);
   if (pix->touch_guide)
   {
      if (it->key != 'L')
         return w + pad;
      it->button.text = "<";
      right->text = ">";
      it->button.width = right->width = pix16_text_w("<") + pad + 8;
      return w + 2 * right->width + PIX16_PAIR_GAP(pix) + PIX16_PILL_GAP(pix);
   }
   if (it->key == 'A' || it->key == 'B')
   {
      pix16_measure_face(pix, it->key == 'A', &it->button);
      return w + it->button.width;
   }
   if (it->key == 'L')
   {
      pix16_measure_guide_button(pix, &it->button, MENU_ACTION_SCROLL_UP, pad);
      pix16_measure_guide_button(pix, right, MENU_ACTION_SCROLL_DOWN, pad);
      w += right->width + PIX16_PAIR_GAP(pix);
   }
   else
      pix16_measure_guide_button(pix, &it->button, MENU_ACTION_START, pad);
   return w + it->button.width + PIX16_PILL_GAP(pix);
}

/* The guide's items that fit in max_w: *first gets the index of
 * the first one shown, and they are returned in place rather than
 * moved. When they don't all fit they take turns a page at a time. *w
 * gets their width */
#define PIX16_GUIDE_PAGE_MS 3000
static size_t pix16_guide_fit(pix16_t *pix, pix16_guide_t *guide,
      int max_w, int *w, size_t *first)
{
   size_t n = pix16_guide_build(pix, guide->items), k, count = 0;
   size_t starts[PIX16_GUIDE_MAX];
   int widths[PIX16_GUIDE_MAX];
   size_t pages = 0, page = 0;
   int gap   = PIX16_GUIDE_GAP(pix);
   int total = 0;

   for (k = 0; k < n; k++)
   {
      int iw = pix16_guide_item_width(pix, &guide->items[k], &guide->shoulder_r);
      if (k == 0 || total + iw - gap > max_w)
      {
         if (pages > 0)
            widths[pages - 1] = total;
         starts[pages++] = k;
         total = 0;
      }
      total += iw;
   }
   if (pages > 0)
      widths[pages - 1] = total;
   if (pages > 1)
      page = (size_t)(pix16_tick_ms(pix, guide->items[0].label, max_w, (int)n)
            / PIX16_GUIDE_PAGE_MS % pages);
   *first = 0;
   if (pages > 0)
   {
      *first = starts[page];
      count  = (page + 1 < pages ? starts[page + 1] : n) - *first;
      total  = widths[page];
   }
   *w = total > 0 ? total - gap : 0;
   return count;
}

static int pix16_guide_button(pix16_t *pix, int x, int y,
      const pix16_button_t *button, uint16_t bg, uint16_t fg)
{
   if (button->text)
      return pix16_pill(pix, x, y, button->text, button->width, bg, fg);
   pix16_face_icon(pix, x, y, button->face, pix->buttons);
   return button->width;
}

static int pix16_draw_guide_items(pix16_t *pix, int x, int y, bool jrpg,
      const pix16_guide_t *guide, size_t first, size_t n)
{
   const pix16_guide_item_t *g = guide->items + first;
   uint16_t text  = jrpg ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_TEXT];
   uint16_t lr_bg = jrpg ? pix->colors[PIX16_C_J_BORDER] : pix->colors[PIX16_C_LAVENDER];
   uint16_t lr_fg = jrpg ? pix->colors[PIX16_C_J_EDGE]   : pix->colors[PIX16_C_DARK_TEXT];
   size_t k;
   int w;

   for (k = 0; k < n; k++)
   {
      int left = x;
      if (pix->touch_guide && g[k].key != 'L')
         x += pix16_pill(pix, x, y, g[k].label,
               g[k].label_w + PIX16_PILL_PAD(pix), lr_bg, lr_fg);
      else
      {
         switch (g[k].key)
         {
            case 'A':
            case 'B':
               x += pix16_okback(pix, x, y, g[k].key == 'A', jrpg, &g[k].button);
               break;
            case 'L':
               w = pix16_guide_button(pix, x, y, &g[k].button, lr_bg, lr_fg);
               pix16_hit_add(pix, x, y - 1, w, 13, PIX16_HIT_ACTION, MENU_ACTION_SCROLL_UP);
               x += w + PIX16_PAIR_GAP(pix);
               w = pix16_guide_button(pix, x, y, &guide->shoulder_r, lr_bg, lr_fg);
               pix16_hit_add(pix, x, y - 1, w, 13, PIX16_HIT_ACTION, MENU_ACTION_SCROLL_DOWN);
               x += w + PIX16_PILL_GAP(pix);
               break;
            case 'R':
            case 'S':
               x += pix16_guide_button(pix, x, y, &g[k].button, lr_bg, lr_fg) + PIX16_PILL_GAP(pix);
               break;
         }
         pix->text_shadow = jrpg;
         {
            bool upper = pix->text_upper;
            pix->text_upper = upper || g[k].key == 'R';
            pix16_text(pix, x, y + 1, g[k].label, text, 1, 0);
            pix->text_upper = upper;
         }
         pix->text_shadow = false;
         x += g[k].label_w;
      }
      if (g[k].key != 'L')
         pix16_hit_add(pix, left, y - 1, x - left, 13, PIX16_HIT_ACTION,
               g[k].key == 'A' ? MENU_ACTION_OK :
               g[k].key == 'B' ? MENU_ACTION_CANCEL : MENU_ACTION_START);
      x += PIX16_GUIDE_GAP(pix);
   }
   return x;
}

static int pix16_draw_guide(pix16_t *pix, int x, int right, int y, bool jrpg)
{
   pix16_guide_t guide;
   size_t n, first;
   int w;
   n = pix16_guide_fit(pix, &guide, right - x, &w, &first);
   return pix16_draw_guide_items(pix, x, y, jrpg, &guide, first, n);
}

/* Guide centred between left and right */
static int pix16_draw_guide_c(pix16_t *pix, int left, int right, int y, bool jrpg)
{
   pix16_guide_t guide;
   size_t n, first;
   int w;
   n = pix16_guide_fit(pix, &guide, right - left, &w, &first);
   return pix16_draw_guide_items(pix, left + (right - left - w) / 2, y,
         jrpg, &guide, first, n);
}

static const signed char pix16_sin64[64] = {
   0, 12, 25, 37, 49, 60, 71, 81, 90, 98, 106, 112, 117, 122, 125, 126,
   127, 126, 125, 122, 117, 112, 106, 98, 90, 81, 71, 60, 49, 37, 25, 12,
   0, -12, -25, -37, -49, -60, -71, -81, -90, -98, -106, -112, -117, -122, -125, -126,
   -127, -126, -125, -122, -117, -112, -106, -98, -90, -81, -71, -60, -49, -37, -25, -12
};

/* v in 1/16 steps of bg_ramp, Bayer dithered between steps */
static uint16_t pix16_bg_level(const pix16_t *pix, int v, int x, int y)
{
   int l;
   if (v < 0)
      v = 0;
   l = v >> 4;
   if ((v & 15) > (int)pix16_bayer4[y & 3][x & 3])
      l++;
   return pix->bg_ramp[l > 7 ? 7 : l];
}

static void pix16_bg_plot(pix16_t *pix, int x, int y, uint16_t c,
      int x0, int y0, int x1, int y1)
{
   if (x >= x0 && x < x1 && y >= y0 && y < y1)
      pix->fb[(size_t)y * pix->fb_stride + x] = c;
}

/* Soft dithered diamonds (Bayer 4x4, like the window gradients);
 * wavy shifts each scanline like an HDMA heat haze */
static void pix16_bg_diamonds(pix16_t *pix, int x0, int y0, int w, int h,
      int t, bool wavy)
{
   uint16_t dark  = pix->bg_dark;
   uint16_t light = pix->bg_light;
   int off = (t / 70) & 1023;
   int period = w < 32 ? w : 32;
   /* The 64 wave offsets each last two rows. Both vertical periods
    * preserve the diamond and Bayer phases. */
   int repeat = wavy ? 128 : 32;
   int rows = h < repeat ? h : repeat;
   int x, y;
   for (y = y0; y < y0 + rows; y++)
   {
      uint16_t pattern[32];
      int py;
      int v  = ((y + off / 2) & 31) - 16;
      int av = v < 0 ? -v : v;
      int sx = off;
      if (wavy)
         sx = pix16_sin64[((y >> 1) + t / 45) & 63] * 6 / 127;
      /* The diamond and Bayer phases repeat together every 32 pixels.
       * Keep the row pattern local so a borrowed surface is write-only. */
      for (x = x0; x < x0 + period; x++)
      {
         int u   = ((x + sx) & 31) - 16;
         int d   = (u < 0 ? -u : u) + av;      /* 0 (centre) .. 32 */
         int lvl = (24 - d) * 16 / 14;         /* soft edge        */
         if (lvl > 9) lvl = 9;                 /* never full bright */
         pattern[x - x0] = (lvl > (int)pix16_bayer4[y & 3][x & 3]) ? light : dark;
      }
      for (py = y; py < y0 + h; py += repeat)
      {
         uint16_t *row = pix->fb + (size_t)py * pix->fb_stride + x0;
         for (x = 0; x + 32 <= w; x += 32)
            memcpy(row + x, pattern, sizeof(pattern));
         if (x < w)
            memcpy(row + x, pattern, (w - x) * sizeof(*row));
      }
   }
}

/* Checkered plane in perspective, gliding toward the viewer */
static void pix16_bg_mode7(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   int hz   = PIX16_FB_HEIGHT * 2 / 5;
   int cx   = PIX16_FB_WIDTH / 2;
   int sway = pix16_sin64[(t / 160) & 63];
   int x, y;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      if (y < hz)
      {
         int v = 4 + y * 36 / hz;
         for (x = x0; x < x0 + w; x++)
            row[x] = pix16_bg_level(pix, v, x, y);
      }
      else
      {
         int dy   = y - hz + 1;
         int z    = 2048 / dy;
         int fog  = dy * 16 / (PIX16_FB_HEIGHT - hz);
         int vv   = (z + t / 12) >> 4;
         int u    = (x0 - cx) * z + sway * z / 2;
         for (x = x0; x < x0 + w; x++, u += z)
         {
            int lv = (((u >> 9) ^ vv) & 1) ? 72 : 16;
            row[x] = pix16_bg_level(pix, 40 + (lv - 40) * fog / 16, x, y);
         }
      }
   }
}

static void pix16_bg_gradient(pix16_t *pix, int x0, int y0, int w, int h,
      int top, int bot)
{
   int x, y;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      int v = top + (bot - top) * y / PIX16_FB_HEIGHT;
      for (x = x0; x < x0 + w; x++)
         row[x] = pix16_bg_level(pix, v, x, y);
   }
}

/* Three layers of stars scrolling at different speeds */
static void pix16_bg_stars(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   static const int div[3] = { 90, 45, 20 };
   uint32_t seed = 0x1234567u;
   int fw = PIX16_FB_WIDTH;
   int i;
   pix16_bg_gradient(pix, x0, y0, w, h, 0, 20);
   for (i = 0; i < 120; i++)
   {
      int layer = i % 3;
      int sx, sy, x;
      uint16_t c;
      seed = seed * 1103515245u + 12345u;
      sx   = (int)((seed >> 8) % (uint32_t)fw);
      seed = seed * 1103515245u + 12345u;
      sy   = (int)((seed >> 8) % (uint32_t)PIX16_FB_HEIGHT);
      x    = (sx - (t / div[layer]) % fw + fw) % fw;
      c    = pix->bg_ramp[3 + layer * 2];
      if (layer == 2 && ((t / 250 + i) % 9) == 0)
         c = pix->bg_ramp[5];
      pix16_bg_plot(pix, x, sy, c, x0, y0, x0 + w, y0 + h);
      if (layer == 2)
      {
         pix16_bg_plot(pix, x - 1, sy, pix->bg_ramp[3], x0, y0, x0 + w, y0 + h);
         pix16_bg_plot(pix, x + 1, sy, pix->bg_ramp[3], x0, y0, x0 + w, y0 + h);
      }
   }
}

/* Fixed ripple field whose palette cycles, like SNES water */
static void pix16_bg_water(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   int phase = t / 25;
   int x, y;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      int wy = pix16_sin64[(y >> 1) & 63] >> 5;
      for (x = x0; x < x0 + w; x++)
      {
         int f = pix16_sin64[(x / 3 + wy) & 63]
               + pix16_sin64[(y / 2 + x / 5) & 63];
         int c = ((f + 256) / 2 + phase) & 127;
         row[x] = pix16_bg_level(pix, c < 64 ? c : 127 - c, x, y);
      }
   }
}

/* Two bands of clouds drifting at different speeds */
static void pix16_bg_clouds(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   static const int cy_n[3]  = { 1, 3, 9 };   /* band centre, of 12 */
   static const int div[3]   = { 70, 40, 25 };
   static const int base[3]  = { 28, 40, 52 };
   int fh = PIX16_FB_HEIGHT;
   int x, y, b;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      int sky = 6 + y * 24 / fh;
      for (x = x0; x < x0 + w; x++)
      {
         int v = sky;
         for (b = 0; b < 3; b++)
         {
            int dy = y - fh * cy_n[b] / 12;
            int hh = fh / 7;
            int band, xo, d;
            if (dy < 0)
               dy = -dy;
            if (dy >= hh)
               continue;
            band = 127 - dy * 127 / hh;
            xo   = x + t / div[b] + b * 97;
            d    = pix16_sin64[(xo / 4) & 63]
                 + pix16_sin64[(xo / 9 + 17) & 63]
                 + pix16_sin64[(xo / 2 + y / 3) & 63] / 2;
            d    = d + band * 2 - 190;
            if (d > 0)
               v = base[b] + (d > 96 ? 24 : d / 4);
         }
         row[x] = pix16_bg_level(pix, v, x, y);
      }
   }
}

static void pix16_bg_plasma(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   int x, y;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      int ry = pix16_sin64[(y / 4 - t / 70) & 63];
      for (x = x0; x < x0 + w; x++)
      {
         int a = pix16_sin64[(x / 5 + t / 50) & 63] + ry
               + pix16_sin64[((x + y) / 7 + t / 90) & 63]
               + pix16_sin64[((x - y + 512) / 6 - t / 60) & 63];
         int c = ((a + 512) / 4) & 127;
         row[x] = pix16_bg_level(pix, c < 64 ? c : 127 - c, x, y);
      }
   }
}

/* Slanted rain streaks, or snow swaying as it falls */
static void pix16_bg_weather(pix16_t *pix, int x0, int y0, int w, int h,
      int t, bool snow)
{
   uint32_t seed = 0x2468ACEu;
   int fw = PIX16_FB_WIDTH;
   int fh = PIX16_FB_HEIGHT + 8;
   int x1 = x0 + w, y1 = y0 + h;
   int i, k;
   pix16_bg_gradient(pix, x0, y0, w, h, 2, 26);
   for (i = 0; i < 90; i++)
   {
      int depth = i % 3;
      int sx, sy, x, y;
      seed = seed * 1103515245u + 12345u;
      sx   = (int)((seed >> 8) % (uint32_t)fw);
      seed = seed * 1103515245u + 12345u;
      sy   = (int)((seed >> 8) % (uint32_t)fh);
      if (snow)
      {
         uint16_t c = pix->bg_ramp[4 + depth + (depth == 2)];
         y = (sy + t * (depth + 1) / 60) % fh - 4;
         x = (sx + pix16_sin64[(t / 40 + i * 7) & 63] * (depth + 2) / 127
               + fw) % fw;
         pix16_bg_plot(pix, x, y, c, x0, y0, x1, y1);
         if (depth == 2)
         {
            pix16_bg_plot(pix, x + 1, y,     c, x0, y0, x1, y1);
            pix16_bg_plot(pix, x,     y + 1, c, x0, y0, x1, y1);
            pix16_bg_plot(pix, x + 1, y + 1, c, x0, y0, x1, y1);
         }
      }
      else
      {
         y = (sy + t * (depth + 2) / 8) % fh - 4;
         x = (sx - y / 3 + fw * 2) % fw;
         for (k = 0; k < 4 + depth * 2; k++)
            pix16_bg_plot(pix, x + k / 3, y - k,
                  pix->bg_ramp[k ? 3 + depth : 5 + depth], x0, y0, x1, y1);
      }
   }
}

/* Raster bars bobbing up and down, later bars drawn over earlier */
static void pix16_bg_copper(pix16_t *pix, int x0, int y0, int w, int h, int t)
{
   int fh = PIX16_FB_HEIGHT;
   int x, y, b;
   for (y = y0; y < y0 + h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      int v = 4;
      for (b = 0; b < 5; b++)
      {
         int yc = fh / 2 + pix16_sin64[(t / 90 + b * 9) & 63] * (fh * 3 / 8) / 127;
         int d  = y - yc;
         if (d < 0)
            d = -d;
         if (d < 14)
            v = 108 - d * d * 108 / 196;
      }
      for (x = x0; x < x0 + w; x++)
         row[x] = pix16_bg_level(pix, v, x, y);
   }
}

/* Animated backdrop behind the windows, picked by the Background setting */
static void pix16_j_background(pix16_t *pix, int x0, int y0, int w, int h)
{
   int t = (int)((menu_driver_get_current_time() / 1000) & 0x7FFFFFF);
   if (pix->reduced_motion)
      t = 0;                   /* the backdrop holds still */
   if (x0 < 0)
   {
      w += x0;
      x0 = 0;
   }
   if (y0 < 0)
   {
      h += y0;
      y0 = 0;
   }
   if (x0 + w > PIX16_FB_WIDTH)
      w = PIX16_FB_WIDTH  - x0;
   if (y0 + h > PIX16_FB_HEIGHT)
      h = PIX16_FB_HEIGHT - y0;
   if (w <= 0 || h <= 0)
      return;
   switch (pix->background)
   {
      case PIX16_BACKGROUND_MODE7:
         pix16_bg_mode7(pix, x0, y0, w, h, t);
         break;
      case PIX16_BACKGROUND_STARS:
         pix16_bg_stars(pix, x0, y0, w, h, t);
         break;
      case PIX16_BACKGROUND_WAVY:
         pix16_bg_diamonds(pix, x0, y0, w, h, t, true);
         break;
      case PIX16_BACKGROUND_WATER:
         pix16_bg_water(pix, x0, y0, w, h, t);
         break;
      case PIX16_BACKGROUND_CLOUDS:
         pix16_bg_clouds(pix, x0, y0, w, h, t);
         break;
      case PIX16_BACKGROUND_PLASMA:
         pix16_bg_plasma(pix, x0, y0, w, h, t);
         break;
      case PIX16_BACKGROUND_RAIN:
         pix16_bg_weather(pix, x0, y0, w, h, t, false);
         break;
      case PIX16_BACKGROUND_SNOW:
         pix16_bg_weather(pix, x0, y0, w, h, t, true);
         break;
      case PIX16_BACKGROUND_COPPER:
         pix16_bg_copper(pix, x0, y0, w, h, t);
         break;
      default:
         pix16_bg_diamonds(pix, x0, y0, w, h, t, false);
         break;
   }
}

/* Draws a window/tile at scale s (0..1), opening from a line across
 * its middle like an FF window */
static void pix16_rect_scaled(pix16_t *pix, const pix16_rect_t *r, float s)
{
   int h, y;
   if (s <= 0.0f)
      return;
   if (s > 1.0f)
      s = 1.0f;
   h = (int)(r->h * s + 0.5f);
   y = r->y + (r->h - h) / 2;
   if (h < 8)
   {
      pix16_fill(pix, r->x, r->y + r->h / 2 - 1, r->w, 2,
            pix->colors[PIX16_C_J_BORDER]);
      return;
   }
   if (r->kind == PIX16_RECT_TILE)
      pix16_j_tile(pix, r->x, y, r->w, h, false);
   else
      pix16_window(pix, r->x, y, r->w, h);
}

static float pix16_ease_out(float t)
{
   if (t < 0.0f)
      t = 0.0f;
   if (t > 1.0f)
      t = 1.0f;
   return 1.0f - (1.0f - t) * (1.0f - t);
}

/* smoothstep: leaves and arrives at rest, so the eye reads a glide */
static float pix16_ease_in_out(float t)
{
   if (t < 0.0f)
      t = 0.0f;
   if (t > 1.0f)
      t = 1.0f;
   return t * t * (3.0f - 2.0f * t);
}

/* Popup windows: open with a grow animation. Returns false while
 * opening (only the frame is drawn; the caller skips its contents). */
static bool pix16_popup_window(pix16_t *pix, int x, int y, int w, int h)
{
   retro_time_t now = menu_driver_get_current_time();
   float t = (float)(now - pix->pop_t0) / (PIX16_POP_MS * 1000.0f);
   pix->pop_rect.x = (int16_t)x; pix->pop_rect.y = (int16_t)y;
   pix->pop_rect.w = (int16_t)w; pix->pop_rect.h = (int16_t)h;
   pix->pop_rect.kind = PIX16_RECT_WIN;
   if (t < 1.0f && !pix->reduced_motion)
   {
      bool rec = pix->rec_on;
      pix->rec_on = false;
      pix16_rect_scaled(pix, &pix->pop_rect, pix16_ease_out(t));
      pix->rec_on = rec;
      pix16_record(pix, x, y, w, h, PIX16_RECT_WIN);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return false;
   }
   pix16_window(pix, x, y, w, h);
   return true;
}

/* Screen identity: a change means "new screen", which closes the old
 * windows and opens the new ones */
static uint32_t pix16_screen_key(const pix16_t *pix, size_t depth, int tab,
      bool quick)
{
   uint32_t h = 2166136261u;
   const char *p;
   for (p = pix->title; *p; p++)
      h = (h ^ (unsigned char)*p) * 16777619u;
   h ^= (uint32_t)depth * 0x9E3779B1u;
   h ^= (uint32_t)(tab + 1) * 0x85EBCA77u;
   h ^= quick ? 0x27D4EB2Fu : 0;
   h ^= (quick && !pix->qm_full) ? 0x165667B1u : 0;
   return h;
}

/* After the frame is drawn: during a transition, put the background
 * back and draw the closing (old) or opening (new) windows instead */
static void pix16_transition_overlay(pix16_t *pix, bool scrim)
{
   retro_time_t now = menu_driver_get_current_time();
   float ms         = (float)(now - pix->tr_t0) / 1000.0f;
   float close_ms   = pix->tr_old_n ? (float)PIX16_TR_CLOSE_MS : 0.0f;
   bool rec         = pix->rec_on;
   int k;

   if (!pix->tr_active)
      return;
   if (pix->reduced_motion)
   {
      pix->tr_active = false;
      return;
   }
   if (ms >= close_ms + PIX16_TR_OPEN_MS)
   {
      pix->tr_active = false;
      return;
   }
   pix->rec_on = false;
   if (scrim)
      pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
            pix->colors[PIX16_C_SCRIM]);
   else
      pix16_j_background(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT);

   if (ms < close_ms)
   {
      float s = 1.0f - pix16_ease_in_out(ms / close_ms);
      for (k = 0; k < pix->tr_old_n; k++)
         pix16_rect_scaled(pix, &pix->tr_old[k], s);
   }
   else
   {
      float s = pix16_ease_in_out((ms - close_ms) / PIX16_TR_OPEN_MS);
      for (k = 0; k < pix->rec_n; k++)
         pix16_rect_scaled(pix, &pix->rec[k], s);
   }
   pix->rec_on = rec;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* Under the grid: button guide, page dots on the right */
static void pix16_j_grid_footer(pix16_t *pix, int y)
{
   pix16_draw_guide_c(pix, PIX16_SAFE, PIX16_FB_WIDTH - PIX16_SAFE, y, true);
   pix16_page_dots(pix, PIX16_FB_WIDTH - PIX16_SAFE, y,
         pix->colors[PIX16_C_J_GOLD], pix->colors[PIX16_C_J_BORDER_LO]);
}

/* The image task borrows the path until its main-thread callback.
 * A selection change can detach the request, even during teardown. */
/* Poster callbacks can arrive after a driver switch. Keep their slot
 * and metadata alive, as Tiles does, and reset its file identity on exit. */
static gfx_thumbnail_t pix16_poster;
static uint64_t pix16_poster_bytes;
static void pix16_media_publish(pix16_t *pix);

struct pix16_preview
{
   pix16_t *owner;
   struct texture_image *image;
   size_t bytes;
   retro_time_t due;
   pix16_rect_t box;
   bool pending, gpu, ready, live;
   char path[1];
};

static void pix16_preview_drop(pix16_t *pix)
{
   struct pix16_preview *p = pix->preview;
   if (!p)
      return;
   pix->preview = NULL;
   p->owner = NULL;
   if (p->gpu)
   {
      if (!p->live)
         gfx_thumbnail_reset(&pix16_poster);
      else if (!pix->media_active && !pix->tiles_active)
         gfx_thumbnail_reset(&pix->media_image);
      if (!pix->media_active)
         pix16_media_publish(pix);
   }
   if (p->pending)
      return;
   if (p->image)
   {
      image_texture_free(p->image);
      free(p->image);
   }
   free(p);
}

static void pix16_preview_reset(pix16_t *pix)
{
   pix16_preview_drop(pix);
   pix->preview_checked = 0;
   pix->preview_available = false;
}

static void pix16_preview_done(retro_task_t *task, void *data,
      void *userdata, const char *err)
{
   struct pix16_preview *p = (struct pix16_preview*)userdata;
   struct texture_image *img = (struct texture_image*)data;
   p->pending = false;
   if (p->owner)
   {
      p->owner->flags |= PIX16_FLAG_FORCE_REDRAW;
      if (!err && img && img->pixels && img->width && img->height)
      {
         p->bytes = task_image_source_size(task);
         p->image = img;
         return;
      }
   }
   else
      free(p);
   if (img)
   {
      image_texture_free(img);
      free(img);
   }
}

static bool pix16_previewable(const struct menu_row *item, bool archive)
{
   if (archive)
      return (item->type == FILE_TYPE_IMAGEVIEWER || item->type == FILE_TYPE_IMAGE)
         && !string_is_empty(item->path);
   return item->type != FILE_TYPE_DIRECTORY
       && item->type != FILE_TYPE_PARENT_DIRECTORY
       && !string_is_empty(item->path)
       && (image_texture_get_type(item->path) != IMAGE_TYPE_NONE
             || task_image_art_path(item->path));
}

static void pix16_preview_select(pix16_t *pix, const char *dir,
      const struct menu_row *item, bool archive)
{
   struct pix16_preview *p = pix->preview;
   char path[PATH_MAX_LENGTH];
   size_t len;
   if (!pix16_previewable(item, archive))
   {
      pix16_preview_drop(pix);
      return;
   }
   /* Preserve the entire member name, including any nested directory. */
   if (archive)
      len = fill_pathname_join_delim(path, dir, item->path, '#', sizeof(path));
   else if (path_is_absolute(item->path))
      len = strlcpy(path, item->path, sizeof(path));
   else
      len = fill_pathname_join(path, dir, item->path, sizeof(path));
   if (p && string_is_equal(p->path, path))
      return;
   pix16_preview_drop(pix);
   if (len >= sizeof(path) - 1)
      return;
   p = (struct pix16_preview*)calloc(1, sizeof(*p) + len);
   if (!p)
      return;
   memcpy(p->path, path, len + 1);
   p->owner = pix;
   /* Let wheel and touch scrolling settle before starting a decode. */
   p->due = menu_driver_get_current_time() + 120000;
   pix->preview = p;
}

/* Sample directly into the current framebuffer loan, preserving aspect. */
static void pix16_preview_blit(pix16_t *pix, const struct texture_image *img,
      int x, int y, int w, int h)
{
   int i, j;
   int dw = w, dh = h;
   if ((uint64_t)img->width * h > (uint64_t)img->height * w)
      dh = (int)((uint64_t)img->height * w / img->width);
   else
      dw = (int)((uint64_t)img->width * h / img->height);
   if (!dw) dw = 1;
   if (!dh) dh = 1;
   x += (w - dw) / 2;
   y += (h - dh) / 2;
   for (j = 0; j < dh; j++)
   {
      const uint32_t *src = img->pixels + (size_t)(j * img->height / dh) * img->width;
      if (y + j < pix->clip_y0 || y + j >= pix->clip_y1)
         continue;
      for (i = 0; i < dw; i++)
      {
         uint32_t c = src[i * img->width / dw];
         if ((c >> 24) >= 128 && x + i >= pix->clip_x0 && x + i < pix->clip_x1)
            pix->fb[(size_t)(y + j - pix->fb_y) * pix->fb_stride
                  + (x + i - pix->fb_x)] = pix->conv(c | 0xff000000u);
      }
   }
}

static int pix16_browser_panel(pix16_t *pix, int x, int y,
      int width, int h, bool jrpg)
{
   menu_rows_t *stack = pix16_menu_stack();
   menu_rows_t *list = pix16_selection_buf();
   size_t sel = menu_state_get_ptr()->selection_ptr;
   const char *dir;
   struct pix16_preview *p;
   char count[48];
   bool portrait = PIX16_FB_HEIGHT > PIX16_FB_WIDTH;
   int w = portrait ? width : width * 2 / 5;
   int cols = (w - 16) / PIX16_GLYPH_W;
   uint16_t gold = pix->colors[jrpg ? PIX16_C_J_GOLD : PIX16_C_YELLOW];
   uint16_t text = pix->colors[jrpg ? PIX16_C_J_TEXT : PIX16_C_TEXT];

   bool archive;
   if (!stack || !stack->size || !list || sel >= list->size)
      return 0;
   archive = menu_browser_archive_label(stack->list[stack->size - 1].label);
   dir = stack->list[stack->size - 1].path;
   if (string_is_empty(dir) || (!archive && !pix->media_image.http_movie &&
         ((list->list[0].type != FILE_TYPE_PARENT_DIRECTORY && !list->browser_sortable)
            || path_extension_is_compressed(path_get_extension(dir)))))
      return 0;

   /* Directory walks may append rows in batches. Keep the split stable
    * across folders and non-media rows in a mixed listing. */
   while (!pix->preview_available && pix->preview_checked < list->size)
      pix->preview_available = pix16_previewable(&list->list[pix->preview_checked++], archive);
   if (!pix->preview_available)
      return 0;
   pix16_preview_select(pix, dir, &list->list[sel], archive);
   p = pix->preview;
   if (portrait)
      h = h * 2 / 5;
   if (jrpg)
      pix16_window(pix, x, y, w, h);
   else
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
   pix16_fill(pix, x + 7, y + 7, w - 14, h - 48,
         pix->colors[jrpg ? PIX16_C_J_BORDER_LO : PIX16_C_LAVENDER]);
   pix16_fill(pix, x + 8, y + 8, w - 16, h - 50, pix->bg_dark);
   if (p && p->ready)
   {
      /* The video driver composites the 16-bit menu over the preview.
       * Later software draws (dialogs, cursor) still cover the opening. */
      p->box.x = x + 8 - pix->view_x;
      p->box.y = y + 8 - pix->view_y;
      p->box.w = w - 16;
      p->box.h = h - 50;
      pix16_fill(pix, x + 8, y + 8, w - 16, h - 50, 0);
      pix16_media_publish(pix);
   }
   else if (p && p->image)
      pix16_preview_blit(pix, p->image, x + 8, y + 8, w - 16, h - 50);
   else if (p && (p->due || p->pending || p->gpu))
      pix16_text(pix, x + w / 2 - 12, y + h / 2 - 21, "...", gold, 1, 3);
   else
      pix16_wrap(pix, x + 9, y + h / 2 - 30,
            pix16_msg(MSG_NO_THUMBNAIL_AVAILABLE), text, cols, 3, 10);

   snprintf(count, sizeof(count), "%u / %u", (unsigned)sel + 1, (unsigned)list->size);
   pix16_text_fit(pix, x + 8, y + h - 34, count, gold, cols);
   if (p && p->bytes)
   {
      snprintf(count, sizeof(count), "%.1f %s",
            p->bytes >= 1048576 ? p->bytes / 1048576.0 : p->bytes / 1024.0,
            p->bytes >= 1048576 ? "MB" : "KB");
      pix16_text_fit(pix, x + 8, y + h - 19, count, text, cols);
   }
   return (portrait ? h : w) + (jrpg ? 2 : PIX16_GAP);
}

/* Everything except the systems grid, JRPG style */
static void pix16_j_screen(pix16_t *pix, bool quick, bool at_root,
      int tab, size_t depth)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   size_t sel                 = menu_st->selection_ptr;
   int x                      = PIX16_SAFE;
   int y                      = PIX16_SAFE;
   int w                      = PIX16_FB_WIDTH  - 2 * PIX16_SAFE;
   int guide_y                = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H;
   int bottom                 = guide_y - 4;
   int list_y                 = y + PIX16_J_BAR_H + 2;

   if (quick)
   {
      /* small windows over the paused game */
      int qw = w;   /* full width: long option names fit */
      pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
            pix->colors[PIX16_C_SCRIM]);
      pix16_j_title(pix, pix16_msg(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS),
            false, false, x, y, qw, PIX16_J_BAR_H);
      pix16_j_list(pix, x, list_y, qw, bottom - list_y, false);
      pix16_draw_guide_c(pix, x, x + w, guide_y, true);
      return;
   }

   pix16_j_background(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT);

   if (at_root)
      pix16_j_tabs(pix, tab, x, y, w, PIX16_J_BAR_H);
   else
      pix16_j_title(pix, pix->shown_title, true, tab == PIX16_TAB_SETUP,
            x, y, w, PIX16_J_BAR_H);

   if (at_root && pix->opt_back)
      pix16_j_about(pix, x, list_y, w, bottom - PIX16_J_HELP_H - 2 - list_y);
   else
   {
      int h = bottom - PIX16_J_HELP_H - 2 - list_y;
      int side = at_root ? 0 : pix16_browser_panel(pix, x, list_y, w, h, true);
      if (PIX16_FB_HEIGHT > PIX16_FB_WIDTH)
         pix16_j_list(pix, x, list_y + side, w, h - side, side != 0);
      else
         pix16_j_list(pix, x + side, list_y, w - side, h, side != 0);
   }

   if (at_root && pix->opt_back)
      pix16_j_help(pix, pix16_msg(MSG_PIX16_ABOUT_HELP),
            x, bottom - PIX16_J_HELP_H, w, PIX16_J_HELP_H);
   else if (list && sel < list->size && pix->sel_cut)
   {
      /* name too long for the list: in full here, then the description */
      int hx = x, hy = bottom - PIX16_J_HELP_H, cols = (w - 20) / PIX16_GLYPH_W;
      bool sub;
      const char *title = pix16_help_label(pix, list, sel);
      pix16_window(pix, hx, hy, w, PIX16_J_HELP_H);
      sub   = *pix->entry.sublabel
            && !string_is_equal(pix->entry.sublabel, title);
      if (sub && !pix->reduced_motion
            && pix16_wrap(NULL, 0, 0, title, 0, (size_t)cols, 2, 0) == 2)
      {
         /* a two-line name would hide the description: both scroll,
          * each drawn from its own string */
         pix16_wrap_scroll(pix, hx + 10, hy + 9,
               title, pix->colors[PIX16_C_J_GOLD],
               pix->entry.sublabel, pix->colors[PIX16_C_J_TEXT],
               (size_t)cols, 2, 12);
      }
      else
      {
         int lines = pix16_wrap(pix, hx + 10, hy + 9, title,
               pix->colors[PIX16_C_J_GOLD], (size_t)cols, 2, 12);
         if (lines < 2 && sub)
            pix16_wrap_scroll(pix, hx + 10, hy + 9 + 12 * lines,
                  NULL, 0, pix->entry.sublabel, pix->colors[PIX16_C_J_TEXT],
                  (size_t)cols, 2 - lines, 12);
      }
   }
   else if (list && sel < list->size)
   {
      const char *title = pix16_help_label(pix, list, sel);
      pix16_j_help(pix,
            *pix->entry.sublabel ? pix->entry.sublabel
                                 : title,
            x, bottom - PIX16_J_HELP_H, w, PIX16_J_HELP_H);
   }
   else
      pix16_j_help(pix, NULL, x, bottom - PIX16_J_HELP_H, w, PIX16_J_HELP_H);

   /* centred; at the top level the clock takes the right end */
   pix16_draw_guide_c(pix, x, x + w - (at_root ? 6 * PIX16_GLYPH_W : 0),
         guide_y, true);
   if (at_root) /* sub-menus show the clock in their title bar */
      pix16_draw_clock(pix, PIX16_FB_WIDTH - PIX16_SAFE, guide_y + 1,
            pix->colors[PIX16_C_J_DIM]);
}

/* ------------------------------------------------------------------
 * In-game pause window: RESUME GAME / QUIT GAME / SAVE STATE / LOAD STATE
 * / SHADERS
 * ------------------------------------------------------------------ */

static int pix16_find_last_state(const char *content, const char *core_path);

static bool pix16_pause_active(const pix16_t *pix)
{
   return pix && !pix->qm_full && pix16_in_quick_menu();
}

/* Newest save state of the running game */
static void pix16_pause_refresh_slot(pix16_t *pix)
{
   pix->qm_slot = pix16_find_last_state(path_get(RARCH_PATH_CONTENT),
         path_get(RARCH_PATH_CORE));
   pix->qm_slot_valid = true;
}

/* The Quick Menu's own Shaders entry, under the pause window. Not there
 * when the video driver has no shaders or the entry is hidden. */
static bool pix16_pause_find_shaders(size_t *idx)
{
   menu_rows_t *list = pix16_selection_buf();
   size_t i;
   for (i = 0; list && i < list->size; i++)
      if (     list->list[i].label
            && string_is_equal(list->list[i].label, MENU_ENUM_LABEL_SHADER_OPTIONS_STR))
      {
         *idx = i;
         return true;
      }
   return false;
}

static bool pix16_pause_row_enabled(const pix16_t *pix, unsigned row)
{
   size_t idx;
   if (row == PIX16_QM_SHADERS)
      return pix16_pause_find_shaders(&idx);
   if (row == PIX16_QM_LOAD)
      return pix->qm_slot != PIX16_SLOT_NONE;
   return true;
}

/* Name of the running game: its playlist label when it was started from
 * a playlist (History's newest entry), else the file name.
 * Borrow History and message strings for this draw. Only the file name needs writable storage. */
static const char *pix16_pause_title(char *out, size_t len)
{
   const char *content = path_get(RARCH_PATH_CONTENT);
   if (g_defaults.content_history && playlist_size(g_defaults.content_history) > 0)
   {
      const struct playlist_entry *e = NULL;
      playlist_get_index(g_defaults.content_history, 0, &e);
      if (     e && !string_is_empty(e->label) && !string_is_empty(content)
            && string_is_equal(e->path, content))
         return e->label;
   }
   if (!string_is_empty(content))
   {
      char *hash;
      strlcpy(out, path_basename(content), len);
      if ((hash = strchr(out, '#')))
         *hash = '\0';
      path_remove_extension(out);
      if (*out)
         return out;
   }
   return pix16_msg(MSG_PIX16_PAUSED);
}

#ifndef RARCH_MOBILE
#define PIX16_WIDE_ASPECT 1.55f

static bool pix16_layout_wide(unsigned layout, unsigned dims)
{
   video_driver_state_t *video = video_state_get_ptr();
   unsigned w = VIDEO_SCALE_W(dims);
   unsigned h = VIDEO_SCALE_H(dims);
   float aspect;

   if (layout == PIX16_LAYOUT_STANDARD || layout == PIX16_LAYOUT_WIDE)
      return layout == PIX16_LAYOUT_WIDE;
   aspect = (float)w / h;
   /* Only the video thread may call into a threaded context. */
   if (!video_driver_thread_wrapper_active()
         && video->current_video_context.translate_aspect)
      aspect = video->current_video_context.translate_aspect(
            video->context_data, w, h);
   return aspect >= PIX16_WIDE_ASPECT;
}
#endif

static void pix16_apply_size(pix16_t *pix, unsigned dims)
{
   int w, h;
#ifdef RARCH_MOBILE
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   /* Keep the short edge readable. Round to even framebuffer dimensions
    * and ignore transient zero-size surfaces while rotating. */
   if (!width || !height)
      return;
   if (width * 3 < height * 4)
   {
      w = 320;
      h = MIN(768u, ((height * 160 + width / 2) / width) * 2);
   }
   else
   {
      h = width * 5 >= height * 8 ? 270 : 240;
      w = MIN(672u, ((width * (h / 2) + height / 2) / height) * 2);
   }
#else
   struct video_viewport vp;
   settings_t *settings = config_get_ptr();
   bool wide;

   /* Keep the last layout while the output surface is unavailable. */
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return;
   wide = pix16_layout_wide(settings ? settings->uints.menu_pix16_layout
         : PIX16_LAYOUT_AUTO, dims);
   pix->wide_cfg = wide;

   /* no game: the menu fills the screen (see pix16_set_texture), so
    * only a game's own picture can make it 4:3 */
   if (wide && pix16_content_running())
   {
      memset(&vp, 0, sizeof(vp));
      if (video_driver_get_viewport_info(&vp)
            && VIDEO_SCALE_W(vp.dims) && VIDEO_SCALE_H(vp.dims)
            && (float)VIDEO_SCALE_W(vp.dims)
               / (float)VIDEO_SCALE_H(vp.dims) < PIX16_WIDE_ASPECT)
         wide = false;
   }
   w = wide ? 480 : 320;
   h = wide ? 270 : 240;
#endif
   if (w == pix16_fb_w && h == pix16_fb_h)
      return;

   pix->fb_stride  = w;
   pix16_fb_w      = w;
   pix16_fb_h      = h;
   pix16_tile_gap  = w >= PIX16_WIDE_W ? 6 : 4;
   pix16_cancel_press(pix);
   pix16_clear_hits(pix);
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   pix->view_w     = 0;              /* update_view sets the upload size */
   pix->view_h     = 0;
   /* On rotation keep the current screen key so its windows stay open. */
#ifndef RARCH_MOBILE
   pix->scr_key_valid = false;
#endif
   pix->slide_active  = false;
   pix->swirl_active  = false;
   pix->handover      = false;
   pix->tr_active     = false;
   pix->popc_active   = false;
   pix->glove_valid   = false;
   pix->grid_valid    = false;
   pix->last_n        = 0;
   pix16_clip_reset(pix);
   memset(pix->fb, 0, sizeof(uint16_t) * PIX16_FB_PIXELS);
}

/* In a game, CRT SwitchRes leaves the screen in the game's mode (e.g.
 * 2560x224 or 256x224). A 320x240 menu scaled into it drops lines or
 * columns and the text looks squished, so only the part of the
 * framebuffer the mode can show 1:1 is sent: 224 lines lose the empty
 * border rows; narrow modes keep the centre (for the pause window). */
static void pix16_update_view(pix16_t *pix, bool pause)
{
   int vw = PIX16_FB_WIDTH, vh = PIX16_FB_HEIGHT;
#ifdef RARCH_MOBILE
   (void)pause;
#else
   struct video_viewport vp;
   memset(&vp, 0, sizeof(vp));
   if (pix16_content_running() && video_driver_get_viewport_info(&vp)
         && VIDEO_SCALE_W(vp.full_dims) && VIDEO_SCALE_H(vp.full_dims))
   {
      int lines = (int)VIDEO_SCALE_H(vp.full_dims);
      int cols  = (int)VIDEO_SCALE_W(vp.full_dims);
      if (lines > 300)
         lines /= 2;               /* interlaced: each menu line drawn twice */
      if (lines >= 2 * PIX16_SAFE + 192 && lines < PIX16_FB_HEIGHT)
         vh = lines;
      if (pause && cols % PIX16_FB_WIDTH != 0 && cols >= 240 && cols < PIX16_FB_WIDTH)
         vw = cols;
   }
#endif
   vw &= ~1;
   vh &= ~1;
   if (vw != pix->view_w || vh != pix->view_h)
   {
      gfx_display_t *p_disp = disp_get_ptr();
      pix->view_w = vw;
      pix->view_h = vh;
      pix->view_x = (PIX16_FB_WIDTH  - vw) / 2;
      pix->view_y = (PIX16_FB_HEIGHT - vh) / 2;
      p_disp->framebuf_dims  = VIDEO_SCALE_PACK(vw, vh);
      p_disp->framebuf_pitch = vw * sizeof(uint16_t);
   }
}

#define PIX16_QM_W     192
#define PIX16_QM_ROW_H 16

static void pix16_draw_pause(pix16_t *pix, bool jrpg)
{
   static const enum msg_hash_enums labels[PIX16_QM_ROWS] = {
      MSG_PIX16_RESUME_GAME, MSG_PIX16_QUIT_GAME,
      MSG_PIX16_SAVE_STATE,  MSG_PIX16_LOAD_STATE,
      MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS
   };
   bool can_load;
   const char *text[PIX16_QM_ROWS];
   char title[NAME_MAX_LENGTH];
   char slot_buf[64];
   const char *slot_txt = pix16_msg(MSG_PIX16_AUTO);
   int slot_w, auto_w;
   int w = PIX16_QM_W;
   unsigned rows = pix16_pause_row_enabled(pix, PIX16_QM_SHADERS)
         ? PIX16_QM_ROWS : PIX16_QM_SHADERS;
   int h = 30 + (int)rows * PIX16_QM_ROW_H + 6;
   int x = (PIX16_FB_WIDTH  - w) / 2;
   int y = (PIX16_FB_HEIGHT - h) / 2 - 8;
   unsigned k;

   pix16_clear_hits(pix);
   if (!pix->qm_slot_valid)
      pix16_pause_refresh_slot(pix);
   can_load = pix16_pause_row_enabled(pix, PIX16_QM_LOAD);
   if (pix->qm_sel >= rows || (pix->qm_sel == PIX16_QM_LOAD && !can_load))
      pix->qm_sel = PIX16_QM_RESUME;

   /* wide enough for the longest translated row; the slot tag's
    * widest form is reserved so a new save state keeps the width */
   snprintf(slot_buf, sizeof(slot_buf), pix16_msg(MSG_PIX16_SLOT), 99);
   slot_w = pix16_text_w(slot_buf);
   auto_w = pix16_text_w(slot_txt);
   if (auto_w > slot_w)
      slot_w = auto_w;
   if (can_load && pix->qm_slot != -1)
   {
      snprintf(slot_buf, sizeof(slot_buf), pix16_msg(MSG_PIX16_SLOT), pix->qm_slot);
      slot_txt = slot_buf;
   }
   for (k = 0; k < rows; k++)
   {
      int rw;
      text[k] = pix16_msg(labels[k]);
      rw = 42 + (int)pix16_strlen_glyphs(text[k]) * PIX16_GLYPH_W;
      if (k == PIX16_QM_LOAD)
         rw += slot_w + 2 * PIX16_GLYPH_W;
      if (rw > w)
         w = rw;
   }
   if (w > PIX16_FB_WIDTH - 2 * PIX16_SAFE)
      w = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   x = (PIX16_FB_WIDTH - w) / 2;

   /* the paused game stays visible, darkened */
   pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
         pix->colors[PIX16_C_SCRIM]);

   if (jrpg)
      pix16_window(pix, x, y, w, h);
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, w, 2, pix->colors[PIX16_C_RED]);
   }

   pix->text_shadow = jrpg;
   pix16_text_ticker(pix, x + 12, y + 10,
         pix16_pause_title(title, sizeof(title)),
         jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW],
         (size_t)((w - 24) / PIX16_GLYPH_W), true);

   for (k = 0; k < rows; k++)
   {
      int ty      = y + 30 + (int)k * PIX16_QM_ROW_H + 4;
      bool sel    = (k == pix->qm_sel);
      bool on     = k != PIX16_QM_LOAD || can_load;
      uint16_t c  = !on ? (jrpg ? pix->colors[PIX16_C_J_DIM] : pix->colors[PIX16_C_TEXT_DIM])
                  : jrpg ? pix->colors[PIX16_C_J_TEXT]
                  : (sel ? pix->colors[PIX16_C_TEXT] : pix->colors[PIX16_C_TEXT_DIM]);
      if (on) pix16_hit_add(pix, x + 6, ty - 4, w - 12, PIX16_QM_ROW_H, PIX16_HIT_PAUSE, k);
      pix->text_upper = k == PIX16_QM_SHADERS;
      pix16_text_fit(pix, x + 30, ty, text[k], c,
            (size_t)((w - 42) / PIX16_GLYPH_W));
      pix->text_upper = false;
      if (k == PIX16_QM_LOAD && on)
         pix16_text(pix, x + w - 12 - pix16_text_w(slot_txt), ty,
               slot_txt, jrpg ? pix->colors[PIX16_C_J_VALUE] : pix->colors[PIX16_C_VALUE],
               1, 0);
      if (sel)
      {
         if (jrpg)
         {
            pix->text_shadow = false;
            pix16_glove_at(pix, x + 12, ty - 1, pix16_glove_context(pix, 12));
            pix->text_shadow = true;
         }
         else
            pix16_cursor(pix, x + 16, ty, pix->colors[PIX16_C_TEXT]);
      }
   }

   /* "STATE SAVED" for a couple of seconds under the window */
   if (pix->qm_status[0])
   {
      retro_time_t now = menu_driver_get_current_time();
      if (now - pix->qm_status_time < 2000000)
      {
         int tw = pix16_text_w(pix->qm_status);
         pix16_text(pix, (PIX16_FB_WIDTH - tw) / 2, y + h + 6, pix->qm_status,
               jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW], 1, 0);
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      }
      else
      {
         pix->qm_status[0] = '\0';
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      }
   }

   /* the guide sits inside the part of the screen the game's mode shows */
   {
      int m  = (pix->view_w < PIX16_FB_WIDTH ? 6 : PIX16_SAFE);
      int gy = pix->view_y + pix->view_h
             - (pix->view_h < PIX16_FB_HEIGHT ? 6 : PIX16_SAFE) - PIX16_FOOTER_H;
      pix16_draw_guide_c(pix, pix->view_x + m, pix->view_x + pix->view_w - m, gy, jrpg);
   }
   pix->text_shadow = false;
}

static void pix16_pause_do(pix16_t *pix, unsigned row)
{
   settings_t *settings = config_get_ptr();
   switch (row)
   {
      case PIX16_QM_RESUME:
         command_event(CMD_EVENT_RESUME, NULL);
         break;
      case PIX16_QM_QUIT:
         pix->quit_confirm = true;      /* ask first */
         pix->confirm_exit = false;
         pix->quit_sel     = 1;         /* cursor on NO */
         break;
      case PIX16_QM_SAVE:
         command_event(CMD_EVENT_SAVE_STATE, NULL);
         /* the slot it went to is now the newest */
         pix->qm_slot       = settings->ints.state_slot;
         pix->qm_slot_valid = true;
         strlcpy(pix->qm_status, pix16_msg(MSG_PIX16_STATE_SAVED), sizeof(pix->qm_status));
         pix->qm_status_time = menu_driver_get_current_time();
         break;
      case PIX16_QM_LOAD:
         if (pix->qm_slot == PIX16_SLOT_NONE)
            return;
         settings->ints.state_slot = pix->qm_slot;
         command_event(CMD_EVENT_LOAD_STATE, NULL);
         command_event(CMD_EVENT_RESUME, NULL);
         break;
      case PIX16_QM_SHADERS:
      {
         size_t idx;
         if (!pix16_pause_find_shaders(&idx))
            return;
         /* B in there comes back to this window */
         menu_state_get_ptr()->selection_ptr = idx;
         pix16_get_entry(pix, idx);
         generic_menu_entry_action(pix, &pix->entry, idx, MENU_ACTION_OK);
         break;
      }
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* Returns true when the action was the pause window's */
static bool pix16_pause_input(pix16_t *pix, enum menu_action action)
{
   unsigned k;
   switch (action)
   {
      case MENU_ACTION_UP:
         for (k = pix->qm_sel; k-- > 0; )
            if (pix16_pause_row_enabled(pix, k))
            {
               pix->qm_sel = k;
               pix16_sfx(PIX16_SFX_UP);
               break;
            }
         break;
      case MENU_ACTION_DOWN:
         for (k = pix->qm_sel + 1; k < PIX16_QM_ROWS; k++)
            if (pix16_pause_row_enabled(pix, k))
            {
               pix->qm_sel = k;
               pix16_sfx(PIX16_SFX_DOWN);
               break;
            }
         break;
      case MENU_ACTION_OK:
         pix16_sfx(PIX16_SFX_OK);
         pix16_pause_do(pix, pix->qm_sel);
         break;
      case MENU_ACTION_CANCEL:
         pix16_sfx(PIX16_SFX_BACK);
         pix16_pause_do(pix, PIX16_QM_RESUME);
         break;
      case MENU_ACTION_START:
         /* RetroArch's full Quick Menu (shaders, core options, ...) */
         pix16_sfx(PIX16_SFX_OK);
         pix->qm_full = true;
         break;
      default:
         break;   /* everything else does nothing here */
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   return true;
}

/* ------------------------------------------------------------------
 * Boot screen (cold start only): BIOS text typing out, then the
 * title screen with the logo and PUSH ANY BUTTON TO START
 * ------------------------------------------------------------------ */

#define PIX16_BOOT_CHAR_MS   14     /* typing speed               */
#define PIX16_BOOT_BAR_MS    1100   /* "scanning" progress bar    */
#define PIX16_BOOT_HOLD_MS   900    /* "LOADING _" before the logo */
#define PIX16_LOGO_DROP_MS   650

enum
{
   PIX16_BL_TEXT = 0, /* fixed text (the BIOS's own name) */
   PIX16_BL_MSG,      /* a translated line */
   PIX16_BL_CHECK,    /* "NAME ........ OK" */
   PIX16_BL_MODE,     /* the video mode */
   PIX16_BL_BAR,
   PIX16_BL_COUNT
};

typedef struct
{
   const char *text;
   enum msg_hash_enums msg;
   int kind;
   int pause_ms;     /* after the line is done */
} pix16_boot_line_t;

static const pix16_boot_line_t pix16_boot_lines[] = {
   { "PIX16 SYSTEM BIOS  V1.0", MSG_UNKNOWN,              PIX16_BL_TEXT,  120 },
   { "(C) 199X RETROSYSTEM",    MSG_UNKNOWN,              PIX16_BL_TEXT,  380 },
   { "",                        MSG_UNKNOWN,              PIX16_BL_TEXT,    0 },
   { NULL,                      MSG_UNKNOWN,              PIX16_BL_MODE,  320 },
   { NULL,                      MSG_PIX16_BIOS_VIDEO,      PIX16_BL_CHECK, 160 },
   { NULL,                      MSG_PIX16_BIOS_CONTROLLER, PIX16_BL_CHECK, 160 },
   { NULL,                      MSG_PIX16_BIOS_MEMORY_CARD,PIX16_BL_CHECK, 360 },
   { "",                        MSG_UNKNOWN,              PIX16_BL_TEXT,    0 },
   { NULL,                      MSG_PIX16_BIOS_SCANNING,   PIX16_BL_MSG,   120 },
   { NULL,                      MSG_UNKNOWN,              PIX16_BL_BAR,   200 },
   { NULL,                      MSG_UNKNOWN,              PIX16_BL_COUNT, 480 },
   { "",                        MSG_UNKNOWN,              PIX16_BL_TEXT,    0 },
   { NULL,                      MSG_PIX16_BIOS_BOOTING,    PIX16_BL_MSG,   260 },
   { NULL,                      MSG_PIX16_BIOS_LOADING,    PIX16_BL_MSG,     0 },
};
#define PIX16_BOOT_LINES (sizeof(pix16_boot_lines) / sizeof(pix16_boot_lines[0]))
#define PIX16_BOOT_COLS  26   /* text columns in the readout window */

/* Reads playlists a slice at a time (the frame must not wait on a large
 * library) and counts their entries */
#define PIX16_CNT_CHUNK     16384
#define PIX16_CNT_BUDGET_US 2000
#define PIX16_CNT_KEY       "\"path\""
/* Keep the directory prefix in front of the read buffer. Between files
 * the buffer holds the borrowed entry name just long enough to open it. */
static bool pix16_boot_open_playlist(void *ctx, const char *entry, int type)
{
   pix16_t *pix = (pix16_t*)ctx;
   size_t room = PATH_MAX_LENGTH - pix->cnt_prefix;
   (void)type;
   if (strlcpy(pix->cnt_buf + pix->cnt_prefix, entry, room) >= room ||
         !strncmp(path_basename(pix->cnt_buf), "content_", 8))
      return true;
   pix->cnt_fp = filestream_open(pix->cnt_buf, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   pix->cnt_tail = 0;
   return true;
}

/* Return to the frame budget check after each directory entry. */
static bool pix16_boot_one_entry(void *ctx)
{
   (void)ctx;
   return false;
}

static void pix16_boot_count_free(pix16_t *pix)
{
   if (pix->cnt_fp)
      filestream_close(pix->cnt_fp);
   dir_list_iter_free(pix->cnt_walk);
   free(pix->cnt_buf);
   pix->cnt_fp   = NULL;
   pix->cnt_walk = NULL;
   pix->cnt_buf  = NULL;
   pix->cnt_done = true;
}

static void pix16_boot_count_step(pix16_t *pix)
{
   retro_time_t until;
   size_t klen = sizeof(PIX16_CNT_KEY) - 1;
   char *chunk;

   if (pix->cnt_done)
      return;
   if (!pix->boot_counted)
   {
      settings_t *settings = config_get_ptr();
      pix->boot_counted = true;
      pix->boot_games   = 0;
      if (pix16_stack_depth() <= 1 && pix16_root_tab() == PIX16_TAB_LISTS)
      {
         pix16_grid_build(pix);
         pix->boot_systems = (int)pix->grid_count;
      }
      if (settings && !string_is_empty(settings->paths.directory_playlist))
      {
         const char *dir = settings->paths.directory_playlist;
         size_t len = strlen(dir);
         bool slash = dir[len - 1] != '/' && dir[len - 1] != '\\';
         if (len < PATH_MAX_LENGTH)
            pix->cnt_walk = dir_list_iter_new_sink(dir, "lpl", false, false,
                  false, pix16_boot_open_playlist, pix);
         if (pix->cnt_walk)
         {
            pix->cnt_prefix = len + slash;
            pix->cnt_buf = (char*)malloc(pix->cnt_prefix + PIX16_CNT_CHUNK + klen - 1);
            if (pix->cnt_buf)
            {
               memcpy(pix->cnt_buf, dir, len);
               if (slash)
                  pix->cnt_buf[len] = '/';
            }
         }
      }
      if (!pix->cnt_buf)
      {
         pix16_boot_count_free(pix);
         return;
      }
   }

   chunk = pix->cnt_buf + pix->cnt_prefix;
   until = cpu_features_get_time_usec() + PIX16_CNT_BUDGET_US;
   do
   {
      int64_t n;
      char *p, *end;
      if (!pix->cnt_fp)
      {
         if (dir_list_iter_step(pix->cnt_walk, pix16_boot_one_entry, NULL) != 0)
         {
            pix->cnt_done = true;
            break;
         }
         continue;
      }
      /* the last few bytes of the previous chunk come first, so a key
       * split between two reads is still found */
      n = filestream_read(pix->cnt_fp, chunk + pix->cnt_tail,
            PIX16_CNT_CHUNK);
      if (n <= 0)
      {
         filestream_close(pix->cnt_fp);
         pix->cnt_fp = NULL;
         continue;
      }
      end = chunk + pix->cnt_tail + n;
      for (p = chunk; (size_t)(end - p) >= klen; p++)
         if (*p == '"' && !memcmp(p, PIX16_CNT_KEY, klen))
         {
            pix->boot_games++;
            p += klen - 1;
         }
      pix->cnt_tail = (size_t)(end - chunk) < klen - 1
            ? (size_t)(end - chunk) : klen - 1;
      memmove(chunk, end - pix->cnt_tail, pix->cnt_tail);
   } while (cpu_features_get_time_usec() < until);

   if (pix->cnt_done)
      pix16_boot_count_free(pix);
}

/* The text of BIOS line i */
static const char *pix16_boot_line_text(pix16_t *pix, size_t i, char *buf,
      size_t len)
{
   const pix16_boot_line_t *l = &pix16_boot_lines[i];
   buf[0] = '\0';
   switch (l->kind)
   {
      case PIX16_BL_TEXT:
         return l->text;
      case PIX16_BL_MSG:
      {
         const char *msg = pix16_msg(l->msg);
         /* Preserve the original byte limit for long translations. */
         if (strlen(msg) < len)
            return msg;
         strlcpy(buf, msg, len);
         break;
      }
      case PIX16_BL_CHECK:
      {
         /* "NAME ..... OK" with OK at the right edge and at least two
          * dots; a long name is cut to make room */
         const char *ok    = pix16_msg(MSG_PIX16_BIOS_OK);
         const char *label = pix16_msg(l->msg);
         const char *p     = label;
         int end   = PIX16_BOOT_COLS * 2 - (int)pix16_units(ok) - 2;
         int units = 0;
         size_t n  = 0;
         while (*p)
         {
            const char *q = p;
            int c         = pix16_cp_units(pix16_utf8_next(&q));
            if (units + c > end - 6 || n + (size_t)(q - p) + 1 >= len)
               break;
            n     += (size_t)(q - p);
            units += c;
            p      = q;
         }
         memcpy(buf, label, n);
         if (n + 1 < len)
         {
            buf[n++] = ' ';
            units   += 2;
         }
         while (n + 1 < len && units + 2 <= end)
         {
            buf[n++] = '.';
            units   += 2;
         }
         snprintf(buf + n, len - n, " %s", ok);
         break;
      }
      case PIX16_BL_MODE:
      {
         /* the real output mode, e.g. 1920x1080 @ 60HZ or 2560x240 */
         struct video_viewport vp;
         char mode[48];
         memset(&vp, 0, sizeof(vp));
         if (     video_driver_get_viewport_info(&vp)
               && VIDEO_SCALE_W(vp.full_dims) && VIDEO_SCALE_H(vp.full_dims))
         {
            float hz = video_driver_get_window_refresh_rate();
            if (hz <= 0.0f)
               hz = video_driver_get_refresh_rate();
            if (hz > 0.0f)
               snprintf(mode, sizeof(mode), "%ux%u @ %.0fHZ",
                     VIDEO_SCALE_W(vp.full_dims), VIDEO_SCALE_H(vp.full_dims),
                     hz);
            else
               snprintf(mode, sizeof(mode), "%ux%u",
                     VIDEO_SCALE_W(vp.full_dims), VIDEO_SCALE_H(vp.full_dims));
         }
         else
            snprintf(mode, sizeof(mode), "%dx%d", PIX16_FB_WIDTH,
                  PIX16_FB_HEIGHT);
         snprintf(buf, len, pix16_msg(MSG_PIX16_BIOS_DETECTED), mode);
         break;
      }
      case PIX16_BL_COUNT:
      {
         int n = snprintf(buf, len, pix16_msg(MSG_PIX16_BIOS_SYSTEMS),
               pix->boot_systems);
         if (n < 0 || (size_t)n + 3 >= len)
            break;
         strlcpy(buf + n, "   ", len - n);
         snprintf(buf + n + 3, len - n - 3,
               pix16_msg(MSG_PIX16_BIOS_GAMES), pix->boot_games);
         break;
      }
      default:
         break;
   }
   return buf;
}

/* How long a line takes to appear */
static int pix16_boot_line_ms(pix16_t *pix, size_t i)
{
   char buf[96];
   if (pix16_boot_lines[i].kind == PIX16_BL_BAR)
      return PIX16_BOOT_BAR_MS;
   return (int)pix16_strlen_glyphs(pix16_boot_line_text(pix, i, buf,
            sizeof(buf))) * PIX16_BOOT_CHAR_MS;
}

/* Right-hand panel of the BIOS screen (widescreen): what this machine
 * and RetroArch actually are. Gathered once per boot. */
#define PIX16_INFO_ROWS 16
#define PIX16_INFO_CHAR_MS 21   /* a little slower than the left column */
#define PIX16_INFO_COLS 25      /* text columns in the specs panel */
#define PIX16_INFO_KEY_COLS 10
/* Keep the padded display line, including the original byte offsets
 * for typing translated keys wider than the key column. */
static struct
{
   char line[127];
   unsigned char key_cols;
   unsigned char len;
   unsigned char timed_len;
} pix16_info[PIX16_INFO_ROWS];
static int  pix16_info_n = -1;

static void pix16_upper(char *s)
{
   char *p;
   for (p = s; *p; p++)
      /* keep the x in 1920x1080 */
      if (*p >= 'a' && *p <= 'z'
            && !(*p == 'x' && p > s && p[-1] >= '0' && p[-1] <= '9'
                 && p[1] >= '0' && p[1] <= '9'))
         *p -= 32;
      else if (((unsigned char)*p) >= 0x80)
      {
         /* the rest of the string, past ASCII */
         pix16_utf8_upper(p);
         break;
      }
}

static void pix16_info_add(const char *k, const char *v)
{
   int i = pix16_info_n;
   size_t offset, value_len;
   char *line;
   if (i < 0 || i >= PIX16_INFO_ROWS)
      return;
   line = pix16_info[i].line;
   pix16_info[i].key_cols = *k ? PIX16_INFO_KEY_COLS : 0;
   offset = strlcpy(line, k, 64);
   if (offset > 63)
      offset = 63;
   while (offset < pix16_info[i].key_cols)
      line[offset++] = ' ';
   strlcpy(line + offset, (v && *v) ? v : "-", 64);
   pix16_upper(line + offset);
   value_len = strlen(line + offset);
   pix16_info[i].len = (unsigned char)(offset + value_len);
   pix16_info[i].timed_len = (unsigned char)(pix16_info[i].key_cols + value_len);
   pix16_info_n++;
}

static void pix16_info_build(void)
{
   settings_t *settings              = config_get_ptr();
   const frontend_ctx_driver_t *fe   = frontend_get_ptr();
   const char *cpu                   = frontend_driver_get_cpu_model_name();
   struct video_viewport vp;
   core_info_list_t *cl              = NULL;
   char v[96];
   size_t _len;

   pix16_info_n = 0;

   pix16_info_add("RETROARCH", PACKAGE_VERSION);   /* the name */
   pix16_info_add(pix16_msg(MSG_PIX16_INFO_BUILT), __DATE__);
   pix16_info_add(pix16_msg(MSG_PIX16_INFO_MENU), "PIX16 V1.0");

   v[0] = '\0';
   if (fe && fe->get_os)
   {
      int major = 0, minor = 0;
      size_t n = fe->get_os(v, sizeof(v), &major, &minor);
      if (n < sizeof(v) && (major || minor))
         snprintf(v + n, sizeof(v) - n, " %d.%d", major, minor);
   }
   pix16_info_add(pix16_msg(MSG_PIX16_INFO_OS), v);

   _len = snprintf(v, sizeof(v), pix16_msg(MSG_PIX16_INFO_THREADS),
         cpu_features_get_core_amount());
   /* Every architecture name fits in 8 */
   if (_len + 1 + 8 <= sizeof(v))
   {
      v[_len++] = ' ';
      frontend_driver_get_cpu_architecture_str(v + _len, sizeof(v) - _len);
   }
   pix16_info_add(pix16_msg(MSG_PIX16_INFO_CPU), v);
   if (cpu && *cpu)
   {
      /* the model name gets a line of its own, without padding */
      char model[64];
      const char *c = cpu;
      size_t n = 0;
      while (*c == ' ')
         c++;
      for (; *c && n + 1 < sizeof(model); c++)
         if (!(*c == ' ' && n && model[n - 1] == ' '))
            model[n++] = *c;
      model[n] = '\0';
      /* shorten: "Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz" ->
       * "Intel Core i7-9700K 3.60GHz" */
      {
         static const char *drop[] = { "(R)", "(r)", "(TM)", "(tm)",
            " CPU", " Processor", " processor", "@ ", NULL };
         int d;
         for (d = 0; drop[d]; d++)
         {
            char *f;
            while ((f = strstr(model, drop[d])))
               memmove(f, f + strlen(drop[d]), strlen(f + strlen(drop[d])) + 1);
         }
      }
      /* the model name gets lines of its own, without padding, wrapped
       * to the width of the specs panel */
      {
         char *p = model;
         while (*p)
         {
            size_t n;
            while (*p == ' ')
               p++;
            if (!*p)
               break;
            n = strlen(p);
            if (n > PIX16_INFO_COLS)
            {
               size_t cut = PIX16_INFO_COLS;
               while (cut > 1 && p[cut] != ' ')
                  cut--;
               if (cut <= 1)
                  cut = PIX16_INFO_COLS;
               n = cut;
            }
            {
               char saved = p[n];
               p[n] = '\0';
               pix16_info_add("", p);
               p[n] = saved;
               p += n;
            }
         }
      }
   }

   {
      uint64_t total = mem_stats_total();
      if (total)
      {
         snprintf(v, sizeof(v), "%u MB", (unsigned)(total / (1024 * 1024)));
         pix16_info_add(pix16_msg(MSG_PIX16_INFO_MEMORY), v);
      }
   }

   pix16_info_add(pix16_msg(MSG_PIX16_INFO_VIDEO), video_driver_get_ident());
   memset(&vp, 0, sizeof(vp));
   if (video_driver_get_viewport_info(&vp) && VIDEO_SCALE_W(vp.full_dims))
   {
      float hz = video_driver_get_window_refresh_rate();
      if (hz <= 0.0f)
         hz = video_driver_get_refresh_rate();
      if (hz > 0.0f)
         snprintf(v, sizeof(v), "%ux%u %.2fHZ", VIDEO_SCALE_W(vp.full_dims),
               VIDEO_SCALE_H(vp.full_dims), hz);
      else
         snprintf(v, sizeof(v), "%ux%u", VIDEO_SCALE_W(vp.full_dims),
               VIDEO_SCALE_H(vp.full_dims));
      pix16_info_add(pix16_msg(MSG_PIX16_INFO_DISPLAY), v);
   }
   if (settings)
   {
      if (settings->uints.audio_output_sample_rate)
         snprintf(v, sizeof(v), "%s %uHZ", settings->arrays.audio_driver,
               settings->uints.audio_output_sample_rate);
      else
         strlcpy(v, settings->arrays.audio_driver, sizeof(v));
      pix16_info_add(pix16_msg(MSG_PIX16_INFO_AUDIO), v);
      snprintf(v, sizeof(v), "%s / %s", settings->arrays.input_driver,
            settings->arrays.input_joypad_driver);
      pix16_info_add(pix16_msg(MSG_PIX16_INFO_INPUT), v);
   }
   {
      const char *dev = input_config_get_device_display_name(0);
      pix16_info_add(pix16_msg(MSG_PIX16_INFO_PAD),
            (dev && *dev) ? dev : pix16_msg(MSG_PIX16_INFO_NOT_CONNECTED));
   }
   core_info_get_list(&cl);
   snprintf(v, sizeof(v), pix16_msg(MSG_PIX16_INFO_INSTALLED), cl ? (unsigned)cl->count : 0u);
   pix16_info_add(pix16_msg(MSG_PIX16_INFO_CORES), v);
}

/* When the panel's last row is typed (widescreen only), so the BIOS
 * screen stays up until it is done */
static int pix16_bios_panel_ms(void)
{
   int t = 320, k;
   int cols = (PIX16_FB_WIDTH - 12 - (20 + 28 * PIX16_GLYPH_W + 8) - 16)
            / PIX16_GLYPH_W;
   if (cols < 24)
      return 0;
   if (pix16_info_n < 0)
      pix16_info_build();
   for (k = 0; k < pix16_info_n; k++)
   {
      int len = pix16_info[k].timed_len;
      if (len > cols)
         len = cols;
      t += len * PIX16_INFO_CHAR_MS + 90;
   }
   return t;
}

static void pix16_draw_bios_panel(pix16_t *pix, int ms, int x, int y, int w,
      uint16_t green, uint16_t dim, uint16_t bg)
{
   int rows, k, t;
   int lh = 12, h;
   int cols = (w - 16) / PIX16_GLYPH_W;
   const char *title = pix16_msg(MSG_PIX16_INFO_TITLE);

   if (pix16_info_n < 0)
      pix16_info_build();
   rows = pix16_info_n;
   while (rows > 0 && !pix16_info[rows - 1].key_cols)
      rows--;                       /* the build leaves spare rows empty */
   if (y + 28 + rows * lh > PIX16_FB_HEIGHT)
      rows = (PIX16_FB_HEIGHT - y - 28) / lh;   /* keep the table on screen */
   if (rows < 0)
      rows = 0;
   h    = 22 + rows * lh + 6;

   /* the frame draws itself first, top to bottom */
   {
      int fh = ms < 300 ? h * ms / 300 : h;
      if (fh <= 0)
         return;
      pix16_fill(pix, x, y, w, 1, dim);
      pix16_fill(pix, x, y, 1, fh, dim);
      pix16_fill(pix, x + w - 1, y, 1, fh, dim);
      if (fh >= h)
         pix16_fill(pix, x, y + h - 1, w, 1, dim);
   }
   /* solid body, so the backdrop does not show through the table */
   if (ms >= 300)
      pix16_fill(pix, x + 1, y + 1, w - 2, h - 2, bg);
   /* title bar: dark letters on green */
   if (ms >= 120)
   {
      int tw = pix16_text_w(title);
      pix16_fill(pix, x + 1, y + 1, w - 2, 12, dim);
      pix16_text(pix, x + (w - tw) / 2, y + 3, title, bg, 1, 0);
   }

   /* rows type in one after another */
   t = 320;
   for (k = 0; k < rows; k++)
   {
      const char *line = pix16_info[k].line;
      int into = ms - t, n, len = pix16_info[k].len;
      int ry = y + 20 + k * lh;
      int rkw = pix16_info[k].key_cols;
      if (len > cols)
         len = cols;
      if (into < 0)
         break;
      n = into / PIX16_INFO_CHAR_MS;
      if (n > len)
         n = len;
      /* key dim, value bright */
      {
         /* drawn from the line itself, so many glyphs of each part */
         int kn = n < rkw ? n : rkw;
         size_t glyphs = pix16_glyphs_in(line, (size_t)kn);
         if (glyphs)
            pix16_text(pix, x + 8, ry, line, dim, 1, glyphs);
         if (n > rkw && (glyphs = pix16_glyphs_in(line + rkw,
                     (size_t)(n - rkw))))
            pix16_text(pix, x + 8 + rkw * PIX16_GLYPH_W, ry, line + rkw,
                  green, 1, glyphs);
      }
      t += len * PIX16_INFO_CHAR_MS + 90;
   }
}

/* BIOS mascot: the RetroArch alien, a flat silhouette with antennae, a
 * brow, square eyes, side pincers and four legs. It blinks and its
 * antenna tips pulse. */
#define PIX16_ALIEN_W 23
#define PIX16_ALIEN_H 13
static const char *pix16_alien[PIX16_ALIEN_H] = {
   ".......#.......#.......",
   ".......##.....##.......",
   "##....###########....##",
   ".#...#############...#.",
   ".#..###ee#####ee###..#.",
   "#######ee#####ee#######",
   "#######################",
   "#######################",
   "...#################...",
   "....###############....",
   "....##..##...##..##....",
   "...##...##....##...##..",
   "..##...##......##...##."
};

static void pix16_draw_alien(pix16_t *pix, int x, int y, int bs, int ms)
{
   uint16_t body = pix->colors[PIX16_C_J_BORDER_LO];
   uint16_t brow = pix->colors[PIX16_C_J_BORDER];
   uint16_t tip  = ((ms / 300) & 1) ? pix->colors[PIX16_C_J_TEXT]
                                    : pix->colors[PIX16_C_J_GOLD];
   uint16_t hole = pix->colors[PIX16_C_J_BG];
   bool blink    = (ms % 3400) < 140;
   int r, c;
   for (r = 0; r < PIX16_ALIEN_H; r++)
      for (c = 0; c < PIX16_ALIEN_W; c++)
      {
         char ch = pix16_alien[r][c];
         uint16_t col;
         if (ch == '.')
            continue;
         if (ch == 'e')
            col = blink ? body : hole;
         else if (r == 0)
            col = tip;              /* antenna tips */
         else if (r == 2)
            col = brow;             /* bevel along the brow */
         else
            col = body;
         pix16_fill(pix, x + c * bs, y + r * bs, bs, bs, col);
      }
}

static void pix16_draw_bios(pix16_t *pix, int ms)
{
   uint16_t bg    = pix->colors[PIX16_C_J_BG];
   uint16_t green = pix->colors[PIX16_C_J_GOLD];
   uint16_t dim   = pix->colors[PIX16_C_J_DIM];
   bool wide      = PIX16_FB_WIDTH > 320;
   int x = 20, y = wide ? 14 : 18, lh = wide ? 10 : 12;
   int win_y = y - 8;
   int win_h = 14 + (int)PIX16_BOOT_LINES * lh;
   int t = 0;
   size_t i;

   pix16_boot_count_step(pix);
   pix16_j_background(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
   /* the readout sits in a window, like every other pix16 screen */
   pix16_window(pix, x - 8, win_y, 228, win_h);
   pix->text_shadow = true;

   for (i = 0; i < PIX16_BOOT_LINES; i++)
   {
      const pix16_boot_line_t *l = &pix16_boot_lines[i];
      int dur  = PIX16_BOOT_BAR_MS;
      int into = ms - t;
      if (into < 0)
         break;
      if (l->kind == PIX16_BL_BAR)
      {
         int bw = 26 * PIX16_GLYPH_W, fillw;
         float f = (float)into / (float)dur;
         if (f > 1.0f)
            f = 1.0f;
         fillw = (int)((bw - 4) * f);
         pix16_fill(pix, x, y, bw, 9, green);
         pix16_fill(pix, x + 1, y + 1, bw - 2, 7, bg);
         /* chunky blocks, 6px each */
         {
            int bx;
            for (bx = 0; bx + 5 <= fillw; bx += 6)
               pix16_fill(pix, x + 2 + bx, y + 2, 5, 5, green);
         }
      }
      else
      {
         char buf[96];
         const char *text = pix16_boot_line_text(pix, i, buf, sizeof(buf));
         size_t units = pix16_units(text);
         size_t n, full = (units + 1) / 2;
         int full_w = (int)(units > PIX16_BOOT_COLS * 2
               ? PIX16_BOOT_COLS * 2 : units) * PIX16_UNIT_W;
         dur = (int)full * PIX16_BOOT_CHAR_MS;
         if (full > PIX16_BOOT_COLS)
            full = PIX16_BOOT_COLS;
         n = (size_t)(into / PIX16_BOOT_CHAR_MS);
         if (n > full)
            n = full;
         if (n)
            pix16_text(pix, x, y, text, (i < 2 || l->kind == PIX16_BL_COUNT)
                  ? green : dim, 1, n);
         /* "OK" in bright green once typed */
         if (l->kind == PIX16_BL_CHECK && n >= full)
         {
            const char *ok = pix16_msg(MSG_PIX16_BIOS_OK);
            pix16_text(pix, x + full_w - pix16_text_w(ok), y, ok,
                  green, 1, 0);
         }
         /* blinking block cursor on the last line */
         if (i == PIX16_BOOT_LINES - 1 && n >= full)
         {
            if ((ms / 350) % 2 == 0)
               pix16_fill(pix, x + full_w + PIX16_GLYPH_W, y, 7, 8,
                     green);
         }
      }
      t += dur + l->pause_ms;
      y += lh;
   }

   /* the mascot: along the bottom, below the readout window, drawn in
    * by a scanning beam, then it idles */
   {
      int wb  = win_y + win_h;                /* window bottom */
      int bs  = wide ? 8 : 3;                 /* block size */
      int lw, lhh, lx, ly, rev, cy1;
      /* bottom-aligned; if the window leaves too little room, shrink it
       * until the mascot clears the window and fits on screen */
      while (bs > 2 && PIX16_FB_HEIGHT - 4 - PIX16_ALIEN_H * bs < wb + 4)
         bs--;
      lw  = PIX16_ALIEN_W * bs;
      lhh = PIX16_ALIEN_H * bs;
      lx  = wide ? 20 + (28 * PIX16_GLYPH_W - lw) / 2
                 : PIX16_FB_WIDTH - 12 - lw;
      ly  = PIX16_FB_HEIGHT - 4 - lhh;
      if (ly < wb + 4)
         ly = wb + 4;
      rev = ms < 900 ? lhh * ms / 900 : lhh;   /* rows revealed */
      cy1 = pix->clip_y1;
      if (rev > 0)
      {
         pix->clip_y1 = ly + rev < cy1 ? ly + rev : cy1;
         pix16_draw_alien(pix, lx, ly, bs, ms);
         pix->clip_y1 = cy1;
         if (rev < lhh)   /* the beam */
            pix16_fill(pix, lx - 4, ly + rev, lw + 8, 1, green);
      }
   }

   /* widescreen: the machine's specs down the right-hand side */
   {
      int px = 20 + 28 * PIX16_GLYPH_W + 8;
      int pw = PIX16_FB_WIDTH - 12 - px;
      if (pw >= 26 * PIX16_GLYPH_W)
         pix16_draw_bios_panel(pix, ms, px, 14, pw, green, dim, bg);
   }
   pix->text_shadow = false;
}

/* Total BIOS time */
static int pix16_bios_ms(pix16_t *pix)
{
   int t = 0;
   size_t i;
   int panel = pix16_bios_panel_ms();
   for (i = 0; i < PIX16_BOOT_LINES; i++)
      t += pix16_boot_line_ms(pix, i) + pix16_boot_lines[i].pause_ms;
   if (panel + 300 > t)
      t = panel + 300;          /* let the specs finish typing */
   return t + PIX16_BOOT_HOLD_MS;
}

/* 4-point sparkle, r = 0..3 */
static void pix16_sparkle(pix16_t *pix, int x, int y, int r)
{
   uint16_t w = pix->conv(0xFFFFFFFF);
   uint16_t c = pix->conv(0xFFC8E8FF);
   if (r <= 0)
      return;
   pix16_fill(pix, x - r - 1, y, 2 * r + 3, 1, c);
   pix16_fill(pix, x, y - r - 1, 1, 2 * r + 3, c);
   pix16_fill(pix, x - r, y, 2 * r + 1, 1, w);
   pix16_fill(pix, x, y - r, 1, 2 * r + 1, w);
   if (r >= 2)
   {
      pix16_fill(pix, x - 1, y - 1, 1, 1, c);
      pix16_fill(pix, x + 1, y - 1, 1, 1, c);
      pix16_fill(pix, x - 1, y + 1, 1, 1, c);
      pix16_fill(pix, x + 1, y + 1, 1, 1, c);
   }
}

/* Twinkling stars in two layers drifting left at different speeds */
static uint32_t pix16_hash(uint32_t x)
{
   x ^= x >> 16; x *= 0x7FEB352Du;
   x ^= x >> 15; x *= 0x846CA68Bu;
   x ^= x >> 16;
   return x;
}

static void pix16_starfield(pix16_t *pix, retro_time_t now_ms)
{
   int W = PIX16_FB_WIDTH, H = PIX16_FB_HEIGHT;
   int n = W * H / 1100;     /* about 70 stars at 320x240 */
   int i;
   uint16_t c_dim  = pix->conv(0xFF5A6CB0);
   uint16_t c_mid  = pix->conv(0xFF9CB0E8);
   uint16_t c_hi   = pix->conv(0xFFF0F4FF);
   for (i = 0; i < n; i++)
   {
      uint32_t h   = pix16_hash((uint32_t)i * 2654435761u + 12345u);
      int layer    = (int)(h & 1);               /* 0 far, 1 near */
      int speed    = layer ? 9 : 4;              /* pixels per second */
      int x        = (int)((h >> 8) % (uint32_t)W);
      int y        = (int)((h >> 20) % (uint32_t)H);
      int period   = 1400 + (int)((h >> 4) % 1600);
      int ph       = (int)((now_ms + (h % 997) * 7) % period);
      int bright;
      x = (int)(((x - (now_ms * speed) / 1000) % W + W) % W);
      /* twinkle: mostly dim, a short bright moment each period */
      bright = ph < 140 ? 2 : (ph < 320 ? 1 : 0);
      if (!layer && bright == 2)
         bright = 1;
      pix16_fill(pix, x, y, 1, 1, bright == 2 ? c_hi : bright ? c_mid : c_dim);
      if (bright == 2)
      {
         /* a little cross when it flares */
         pix16_fill(pix, x - 1, y, 3, 1, c_mid);
         pix16_fill(pix, x, y - 1, 1, 3, c_mid);
         pix16_fill(pix, x, y, 1, 1, c_hi);
      }
   }
}

/* A diagonal glint sweeping across the logo every few seconds */
#define PIX16_SHINE_EVERY_MS 3600
#define PIX16_SHINE_MS       680
static void pix16_logo_shine(pix16_t *pix, const struct pix16_art *art,
      int lx, int ly, int ms)
{
   int ph = ms % PIX16_SHINE_EVERY_MS;
   int w  = (int)art->w, h = (int)art->h;
   int span, pos, x, y, left, right, bottom;
   uint16_t core, edge;

   if (ms < 400 || ph >= PIX16_SHINE_MS)
      return;
   span = w + h + 24;                      /* the band travels x + y */
   pos  = -12 + span * ph / PIX16_SHINE_MS;

   /* Intersect the visible logo with the diagonal band before
    * touching the mask. All bounds are in logo coordinates. */
   left   = MAX(0, pix->clip_x0 - lx);
   right  = MIN(w, pix->clip_x1 - lx);
   y      = MAX(0, pix->clip_y0 - ly);
   bottom = MIN(h, pix->clip_y1 - ly);
   y      = MAX(y, pos - 6 - (right - 1));
   bottom = MIN(bottom, pos + 7 - left);
   if (left >= right || y >= bottom)
      return;

   core = pix->conv(0xFFFFFFFF);
   edge = pix->conv(0xFFC8DCFF);
   for (; y < bottom; y++)
   {
      int centre = pos - y;
      int end = MIN(right, centre + 7);
      uint16_t *row = pix->fb + (size_t)(ly + y - pix->fb_y) * pix->fb_stride;
      for (x = MAX(left, centre - 6); x < end; x++)
      {
         int d = x - centre, px = lx + x - pix->fb_x;
         if (art->mask[(size_t)y * art->w + x] != 2)
            continue;
         /* white core, pale band, dithered fringe */
         if (d >= -1 && d <= 1)
            row[px] = core;
         else if (d >= -3 && d <= 3)
            row[px] = edge;
         else if (((x ^ y) & 1) == 0)
            row[px] = edge;
      }
   }
}

static void pix16_draw_logo_screen(pix16_t *pix, int ms)
{
   const struct pix16_art *logo = pix16_art_get(pix, "@boot_logo");
   int lw = logo ? (int)logo->w : 0;
   int lh = logo ? (int)logo->h : 0;
   int lx = (PIX16_FB_WIDTH - lw) / 2;
   /* where the logo settles: centred above the PUSH line */
   int ty = (PIX16_FB_HEIGHT - 30 - lh) / 2 < 12 ? 12
          : (PIX16_FB_HEIGHT - 30 - lh) / 2;
   int ly;
   const char *push = pix16_msg(MSG_PIX16_PUSH_ANY_BUTTON);

   pix16_boot_count_step(pix);   /* finishes a big library */
   pix16_j_background(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
   pix16_starfield(pix, menu_driver_get_current_time() / 1000);   /* title screen only */

   /* drop in from above with a small bounce */
   if (ms < PIX16_LOGO_DROP_MS)
   {
      float t  = (float)ms / PIX16_LOGO_DROP_MS;
      float c1 = 1.70158f, c3 = c1 + 1.0f;
      float e  = 1.0f + c3 * (t - 1) * (t - 1) * (t - 1) + c1 * (t - 1) * (t - 1);
      ly = (int)(-lh + (ty + lh) * e);
   }
   else
      ly = ty;

   if (logo)
   {
      /* The shine samples the mask in native logo coordinates. */
      pix16_art_blit(pix, logo, lx, ly, lw, lh);
      if (ms >= PIX16_LOGO_DROP_MS)
         pix16_logo_shine(pix, logo, lx, ly, ms - PIX16_LOGO_DROP_MS);
   }
   else
   {
      pix->text_shadow = true;
      pix16_text(pix, (PIX16_FB_WIDTH - 9 * 16) / 2, ly + 30, "RETROARCH",
            pix->colors[PIX16_C_J_GOLD], 2, 0);
      pix->text_shadow = false;
   }

   if (ms >= PIX16_LOGO_DROP_MS && logo)
   {
      /* a glint every 700 ms at a spot on the logo (fixed sequence) */
      /* spots as fractions (of 255) of the logo's width and height:
       * the arrow tip, the ring, the title letters, the box corners */
      static const uint8_t spots[][2] = {
         { 208, 18 }, { 40, 100 }, { 26, 200 }, { 175, 92 }, { 128, 190 },
         { 12, 10 }, { 128, 158 }, { 230, 205 }, { 243, 12 }, { 80, 196 }
      };
      /* Native pixel positions on the built-in emblem and lettering. */
      static const uint8_t highlights[][2] = {
         {139,8}, {17,23}, {8,64}, {159,18}, {112,64},
         {65,33}, {90,42}, {216,86}, {205,23}, {80,64}
      };
      int since = ms - PIX16_LOGO_DROP_MS;
      int k     = (since / 700) % (logo->generated_logo
            ? (int)ARRAY_SIZE(highlights) : (int)ARRAY_SIZE(spots));
      int ph    = since % 700;
      if (ph < 320)
      {
         static const int8_t rs[8] = { 1, 2, 3, 3, 2, 2, 1, 1 };
         int sx = lx + (logo->generated_logo ? highlights[k][0] : spots[k][0] * lw / 255);
         int sy = ly + (logo->generated_logo ? highlights[k][1] : spots[k][1] * lh / 255);
         pix16_sparkle(pix, sx, sy, rs[ph / 40]);
      }
   }

   /* PUSH ANY BUTTON TO START: breathes through a few shades; once
    * pressed it flashes quickly */
   if (ms >= PIX16_LOGO_DROP_MS + 250)
   {
      static const uint32_t shades[6] = {
         0xFF2C3C78, 0xFF4A64A8, 0xFF7890D0, 0xFFA8BCEC, 0xFFD4E0FA, 0xFFFFFFFF
      };
      int pw   = pix16_text_w(push);
      int px   = (PIX16_FB_WIDTH - pw) / 2;
      int py   = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_GLYPH_H - 14;
      int show = 1, shade;
      if (pix->boot_go_t0)
      {
         int since = (int)((menu_driver_get_current_time() - pix->boot_go_t0) / 1000);
         show  = (since / 60) % 2 == 0;
         shade = 5;
      }
      else
      {
         /* 0..5..0 over 1.8 s, a smooth triangle wave */
         int ph = (ms - PIX16_LOGO_DROP_MS - 250) % 1800;
         int tri = ph < 900 ? ph : 1800 - ph;
         shade = tri * 6 / 901;
         if (shade > 5)
            shade = 5;
      }
      if (show)
      {
         pix->text_shadow = shade >= 2;
         pix16_text(pix, px, py, push, pix->conv(shades[shade]), 1, 0);
         pix->text_shadow = false;
      }
   }

   /* the screen "switches on" into the logo: a short white flash */
   if (ms < 90)
      pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
            pix->conv(ms < 45 ? 0xFFF0F4FF : 0xFF8890C0));
}

/* Draws the boot screen; false once it is over */
/* CRT power-on: a dot, then a bright line across the middle that
 * opens up into the whole picture */
#define PIX16_CRT_ON_MS 620
static void pix16_draw_crt_on(pix16_t *pix, int ms)
{
   int W = PIX16_FB_WIDTH, H = PIX16_FB_HEIGHT;
   uint16_t black = pix->conv(0xFF000000);
   uint16_t white = pix->colors[PIX16_C_J_TEXT];
   uint16_t glow  = pix->colors[PIX16_C_J_BORDER_LO];
   uint16_t bios  = pix->colors[PIX16_C_J_BG];
   pix16_fill(pix, 0, 0, W, H, black);
   if (ms < 120)
   {
      /* a dot that brightens */
      int r = 1 + ms / 40;
      pix16_fill(pix, W / 2 - r, H / 2, 2 * r, 1, ms < 60 ? glow : white);
   }
   else if (ms < 260)
   {
      /* the line stretches out sideways */
      float t = (float)(ms - 120) / 140.0f;
      int lw  = (int)(W * (1.0f - (1.0f - t) * (1.0f - t)));
      pix16_fill(pix, (W - lw) / 2, H / 2 - 1, lw, 3, glow);
      pix16_fill(pix, (W - lw) / 2, H / 2, lw, 1, white);
   }
   else if (ms < 520)
   {
      /* ...and opens up into the picture, bright edges */
      float t = (float)(ms - 260) / 260.0f;
      int h   = 2 + (int)((H - 2) * (1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t)));
      int y0  = (H - h) / 2;
      pix16_fill(pix, 0, y0, W, h, t < 0.5f ? glow : bios);
      pix16_fill(pix, 0, y0, W, 1, white);
      pix16_fill(pix, 0, y0 + h - 1, W, 1, white);
   }
   else
   {
      /* settles: the white fades out of the phosphor */
      pix16_fill(pix, 0, 0, W, H, ms < 570 ? glow : bios);
   }
}

static bool pix16_draw_boot(pix16_t *pix)
{
   retro_time_t now = menu_driver_get_current_time();

   if (!pix->boot_t0)
      pix->boot_t0 = now;
   if (pix->boot_phase == 0)
   {
      int ms = (int)((now - pix->boot_t0) / 1000);
      if (ms >= PIX16_CRT_ON_MS + pix16_bios_ms(pix))
      {
         if (!pix->start_enabled)
         {
            pix->boot_active   = false;
            pix->scr_key_valid = false;
            pix->last_n        = 0;
            pix->flags        |= PIX16_FLAG_FORCE_REDRAW;
            return false;
         }
         pix->boot_phase = 1;
         pix->logo_t0    = now;
      }
      else
      {
         if (ms < PIX16_CRT_ON_MS)
            pix16_draw_crt_on(pix, ms);
         else
            pix16_draw_bios(pix, ms - PIX16_CRT_ON_MS);
         return true;
      }
   }
   pix16_draw_logo_screen(pix, (int)((now - pix->logo_t0) / 1000));
   /* the button was pressed: after the prompt's quick flashes, go */
   if (pix->boot_go_t0 && now - pix->boot_go_t0 >= 420000)
   {
      pix->boot_go_t0    = 0;
      pix->boot_active   = false;
      pix->scr_key_valid = false;   /* the systems screen opens its windows */
      pix->last_n        = 0;
      pix->flags        |= PIX16_FLAG_FORCE_REDRAW;
   }
   return true;
}

/* A button during the boot screen: BIOS -> logo, logo -> menu */
static void pix16_boot_press(pix16_t *pix)
{
   retro_time_t now = menu_driver_get_current_time();
   if (pix->boot_phase == 0)
   {
      if (!pix->start_enabled)
      {
         pix->boot_active   = false;
         pix->scr_key_valid = false;
         pix->last_n        = 0;
         pix->flags        |= PIX16_FLAG_FORCE_REDRAW;
         return;
      }
      pix->boot_phase = 1;
      pix->logo_t0    = now;
      return;
   }
   if (now - pix->logo_t0 < (retro_time_t)PIX16_LOGO_DROP_MS * 1000)
   {
      pix->logo_t0 = now - (retro_time_t)PIX16_LOGO_DROP_MS * 1000; /* land it */
      return;
   }
   if (pix->boot_go_t0)
      return;                    /* already on its way */
   pix16_sfx(PIX16_SFX_OK);
   pix->boot_go_t0 = now;
   pix->flags     |= PIX16_FLAG_FORCE_REDRAW;
}

#define PIX16_TAB_SLIDE_MS 210

/* Options tabs: everything under the tab bar (list + description
 * windows) slides sideways, old tab out, new tab in */
static void pix16_tab_slide(pix16_t *pix)
{
   retro_time_t now = menu_driver_get_current_time();
   float t  = (float)(now - pix->slide_t0) / (PIX16_TAB_SLIDE_MS * 1000.0f);
   int x0   = PIX16_SAFE;
   int bw   = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   int y0   = PIX16_SAFE + PIX16_J_BAR_H + 2;
   int y1   = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H - 4;
   int off, y;

   if (t >= 1.0f || pix->reduced_motion)
   {
      pix->slide_active = false;
      return;
   }
   t   = pix16_ease_in_out(t);
   off = (int)(bw * t + 0.5f);
   for (y = y0; y < y1; y++)
   {
      uint16_t *dst       = pix->fb + (size_t)y * PIX16_FB_WIDTH + x0;
      const uint16_t *old = pix->slide_old + (size_t)y * PIX16_FB_WIDTH + x0;
      /* dst holds the new tab: its part that shows moves over first,
       * then the old tab's part that shows is copied beside it */
      if (pix->slide_dir > 0)
      {
         /* moving left: old[off..bw), then new[0..off) */
         memmove(dst + (bw - off), dst, sizeof(uint16_t) * (size_t)off);
         memcpy(dst, old + off, sizeof(uint16_t) * (size_t)(bw - off));
      }
      else
      {
         /* moving right: new[bw - off..bw), then old[0..bw - off) */
         memmove(dst, dst + (bw - off), sizeof(uint16_t) * (size_t)off);
         memcpy(dst + off, old, sizeof(uint16_t) * (size_t)(bw - off));
      }
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* "QUIT GAME?" confirm window (pause window and full Quick Menu) */
static void pix16_draw_quit_confirm(pix16_t *pix, bool jrpg)
{
   const char *msg   = pix->confirm_exit ? pix16_msg(MSG_PIX16_EXIT_CONFIRM)
                                         : pix16_msg(MSG_PIX16_QUIT_CONFIRM);
   const char *title = pix->confirm_exit ? pix16_msg(MSG_PIX16_EXIT_TITLE)
                                         : pix16_msg(MSG_PIX16_QUIT_TITLE);
   int max_w = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   int w     = pix16_text_w(msg) + 28;
   int tw    = pix16_text_w(title) + 28;
   int lines, h, x, y, k;
   size_t cols;

   if (w < tw)
      w = tw;
   if (w < 160)
      w = 160;
   if (w < pix16_text_w(pix16_msg(MSG_PIX16_YES))
         + pix16_text_w(pix16_msg(MSG_PIX16_NO)) + 92)
      w = pix16_text_w(pix16_msg(MSG_PIX16_YES))
         + pix16_text_w(pix16_msg(MSG_PIX16_NO)) + 92;
   if (w > max_w)
      w = max_w;
   cols  = (size_t)((w - 28) / PIX16_GLYPH_W);
   lines = pix16_wrap(NULL, 0, 0, msg, 0, cols, 4, 11);
   h     = 61 + lines * 11;
   x     = (PIX16_FB_WIDTH  - w) / 2;
   y     = (PIX16_FB_HEIGHT - h) / 2;

   pix16_clear_hits(pix);
   if (jrpg)
   {
      if (!pix16_popup_window(pix, x, y, w, h))
         return;
   }
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, w, 2, pix->colors[PIX16_C_RED]);
   }
   pix->text_shadow = jrpg;
   pix16_text_fit(pix, x + 14, y + 10, title,
         jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW], cols);
   pix16_wrap(pix, x + 14, y + 28, msg,
         jrpg ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_TEXT],
         cols, 4, 11);
   for (k = 0; k < 2; k++)
   {
      /* the pair centred: glove room, YES, a gap, glove room, NO */
      const char *opt = k == 0 ? pix16_msg(MSG_PIX16_YES) : pix16_msg(MSG_PIX16_NO);
      int yes_w = 18 + pix16_text_w(pix16_msg(MSG_PIX16_YES));
      int no_w  = 18 + pix16_text_w(pix16_msg(MSG_PIX16_NO));
      int ox    = x + (w - yes_w - 24 - no_w) / 2 + (k ? yes_w + 24 : 0);
      int oy    = y + h - 22;
      bool sel  = ((unsigned)k == pix->quit_sel);
      pix16_hit_add(pix, ox, oy - 3, k ? no_w : yes_w, 15, PIX16_HIT_QUIT, k);
      pix16_text(pix, ox + 18, oy, opt,
            jrpg ? pix->colors[sel ? PIX16_C_J_GOLD : PIX16_C_J_TEXT]
                 : (sel ? pix->colors[PIX16_C_TEXT] : pix->colors[PIX16_C_TEXT_DIM]),
            1, 0);
      if (sel)
      {
         if (jrpg)
         {
            pix->text_shadow = false;
            pix16_glove_at(pix, ox, oy - 1, pix16_glove_context(pix, 77));
            pix->text_shadow = true;
         }
         else
            pix16_cursor(pix, ox + 8, oy, pix->colors[PIX16_C_TEXT]);
      }
   }
   pix->text_shadow = false;
}

static bool pix16_quit_confirm_input(pix16_t *pix, enum menu_action action)
{
   switch (action)
   {
      case MENU_ACTION_LEFT:
      case MENU_ACTION_UP:
         if (pix->quit_sel != 0)
         {
            pix->quit_sel = 0;
            pix16_sfx(PIX16_SFX_UP);
         }
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_DOWN:
         if (pix->quit_sel != 1)
         {
            pix->quit_sel = 1;
            pix16_sfx(PIX16_SFX_DOWN);
         }
         break;
      case MENU_ACTION_OK:
         if (pix->quit_sel == 0)
         {
            pix16_sfx(PIX16_SFX_OK);
            pix->quit_confirm = false;
            pix->qm_full      = false;
            if (pix->confirm_exit)
            {
               pix->confirm_exit = false;
               command_event(CMD_EVENT_QUIT, NULL);
            }
            else
               command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
         }
         else
         {
            pix16_sfx(PIX16_SFX_BACK);
            pix->quit_confirm = false;
         }
         break;
      case MENU_ACTION_CANCEL:
         pix16_sfx(PIX16_SFX_BACK);
         pix->quit_confirm = false;
         break;
      default:
         break;
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   return true;
}

/* ------------------------------------------------------------------ */
/* Add System wizard                                                   */
/* ------------------------------------------------------------------ */

static pix16_t *pix16_wiz_owner;      /* for the keyboard callback */
static void pix16_wiz_enter(pix16_t *pix, int step, bool push);

static int pix16_strcmp_nc(const char *a, const char *b)
{
   for (;; a++, b++)
   {
      int ca = (unsigned char)*a, cb = (unsigned char)*b;
      if (ca >= 'A' && ca <= 'Z')
         ca += 32;
      if (cb >= 'A' && cb <= 'Z')
         cb += 32;
      if (ca != cb || !ca)
         return ca - cb;
   }
}

static int pix16_core_cmp(const void *a, const void *b)
{
   const core_info_t *x = *(const core_info_t* const*)a;
   const core_info_t *y = *(const core_info_t* const*)b;
   return pix16_strcmp_nc(x->display_name ? x->display_name : "",
                          y->display_name ? y->display_name : "");
}

static void pix16_wiz_row(pix16_t *pix, const char *label, int kind,
      const char *val)
{
   pix16_wiz_t *w = &pix->wiz;
   struct pix16_wiz_item row;
   size_t start = w->row_text_size.count;
   size_t count = w->rows_size.count;
   size_t limit = MIN(SIZE_MAX / 4, UINT32_MAX);
   size_t label_len = label ? strlen(label) : 0;
   size_t val_len = val && val != label ? strlen(val) : 0;
   size_t end;

   if (label_len >= limit - start ||
         count >= SIZE_MAX / 4 / sizeof(row))
      return;
   end = start + label_len + 1;
   row.kind = kind;
   row.label = (uint32_t)start;
   row.value = val == label ? row.label : (uint32_t)(end - 1);
   if (val_len)
   {
      if (val_len >= limit - end)
         return;
      row.value = (uint32_t)end;
      end += val_len + 1;
   }
   if (!RETRO_ARRAY_RESERVE(struct pix16_wiz_item, w->rows, w->rows_size, count + 1) ||
         RETRO_ARRAY_RESIZE(char, w->row_text, w->row_text_size, end) != end)
      return;
   memcpy(w->row_text + start, label ? label : "", label_len + 1);
   if (val_len)
      memcpy(w->row_text + row.value, val, val_len + 1);
   w->rows[w->rows_size.count++] = row;
}

static int pix16_wiz_kind(const pix16_t *pix, size_t i)
{
   if (i >= pix->wiz.rows_size.count)
      return PIX16_WR_INFO;
   return pix->wiz.rows[i].kind;
}

/* the row with this value (and kind), or 'def' */
static size_t pix16_wiz_find(const pix16_t *pix, int kind, const char *val,
      size_t def)
{
   size_t i;
   if (!val || !*val)
      return def;
   for (i = 0; i < pix->wiz.rows_size.count; i++)
      if (     pix16_wiz_kind(pix, i) == kind
            && string_is_equal(pix->wiz.row_text + pix->wiz.rows[i].value, val))
         return i;
   return def;
}

/* keep the cursor on a row that can be chosen */
static void pix16_wiz_fix_sel(pix16_t *pix)
{
   size_t n = pix->wiz.rows_size.count, i;
   if (!n)
   {
      pix->wiz.sel = 0;
      return;
   }
   if (pix->wiz.sel >= n)
      pix->wiz.sel = n - 1;
   for (i = pix->wiz.sel; i < n; i++)
      if (pix16_wiz_kind(pix, i) != PIX16_WR_INFO)
      {
         pix->wiz.sel = i;
         return;
      }
   for (i = pix->wiz.sel + 1; i-- > 0; )
      if (pix16_wiz_kind(pix, i) != PIX16_WR_INFO)
      {
         pix->wiz.sel = i;
         return;
      }
}

static core_info_t *pix16_wiz_core(const pix16_t *pix)
{
   core_info_t *ci = NULL;
   if (!*pix->wiz.core_path || !core_info_find(pix->wiz.core_path, &ci))
      return NULL;
   return ci;
}

/* a playlist file name can't hold these */
static void pix16_safe_name(char *s)
{
   for (; *s; s++)
      if (strchr("\\/:*?\"<>|", *s))
         *s = '-';
}

static bool pix16_wiz_is_arcade(const pix16_t *pix)
{
   char name[NAME_MAX_LENGTH + 8];
   if (string_is_equal(pix->wiz.place, "ARCADE"))
      return true;
   if (*pix->wiz.place)
      return false;
   snprintf(name, sizeof(name), "%s.lpl", pix->wiz.system);
   return pix16_is_arcade_builtin(name);
}

/* "nes|fds" -> "nes fds zip 7z" (archives too, like RetroArch's own
 * playlists) */
static void pix16_wiz_exts(const pix16_t *pix, char *s, size_t len,
      char sep)
{
   core_info_t *ci = pix16_wiz_core(pix);
   char *p;
   s[0] = '\0';
   if (ci && ci->supported_extensions)
      strlcpy(s, ci->supported_extensions, len);
   for (p = s; *p; p++)
      if (*p == '|' || *p == ' ')
         *p = sep;
   if (*s)
   {
      char pat[8];
      snprintf(pat, sizeof(pat), "%czip", sep);
      if (!strstr(s, pat) && strncmp(s, "zip", 3))
      {
         size_t n = strlen(s);
         snprintf(s + n, len - n, "%czip", sep);
      }
      snprintf(pat, sizeof(pat), "%c7z", sep);
      if (!strstr(s, pat) && strncmp(s, "7z", 2))
      {
         size_t n = strlen(s);
         snprintf(s + n, len - n, "%c7z", sep);
      }
   }
}

static bool pix16_is_root_dir(const char *d)
{
   size_t n = strlen(d);
   if (string_is_equal(d, "/"))
      return true;
   return n >= 2 && n <= 3 && d[1] == ':';
}

static void pix16_wiz_walk_stop(pix16_t *pix)
{
   /* A release from the old directory must not activate a new row. */
   if ((pix->scroll_target == PIX16_HIT_WIZARD && pix->scroll_drag)
         || (pix->press_active && pix->press_kind == PIX16_HIT_WIZARD))
      pix16_cancel_press(pix);
   dir_list_iter_free(pix->wiz.walk);
   pix->wiz.walk = NULL;
}

static bool pix16_wiz_walk_budget(void *userdata)
{
   return cpu_features_get_time_usec() < *(const retro_time_t*)userdata;
}

/* Append the path directly to its final storage. A type byte precedes it
 * for sorting. Only directory labels need separate text (the trailing /). */
static bool pix16_wiz_walk_emit(void *ctx, const char *path, int type)
{
   pix16_wiz_t *w = (pix16_wiz_t*)ctx;
   size_t start, bytes, extra = 0;
   char label[NAME_MAX_LENGTH + 2];
   if (type != RARCH_DIRECTORY && w->browse_for == PIX16_BROWSE_DIR)
   {
      w->walk_files++;
      return true;
   }
   if (type == RARCH_DIRECTORY)
   {
      snprintf(label, sizeof(label), "%s/", path_basename(path));
      extra = strlen(label) + 1;
   }
   start = w->row_text_size.count;
   bytes = strlen(path) + 2;
   if (bytes + extra > MIN(SIZE_MAX / 4, UINT32_MAX) - start ||
         RETRO_ARRAY_RESIZE(char, w->row_text, w->row_text_size, start + bytes + extra) != start + bytes + extra)
      return false;
   w->row_text[start] = (char)type;
   memcpy(w->row_text + start + 1, path, bytes - 1);
   if (extra)
      memcpy(w->row_text + start + bytes, label, extra);
   w->walk_count++;
   return true;
}

static int pix16_wiz_walk_cmp(const void *a, const void *b)
{
   const char *x = *(char *const*)a;
   const char *y = *(char *const*)b;
   if (x[-1] != y[-1])
      return y[-1] - x[-1];
   return dir_list_compare_paths(x, y, false);
}

static bool pix16_wiz_walk_publish(pix16_wiz_t *w)
{
   char **order;
   size_t i, pos = w->walk_start, count = w->walk_count;
   if (!count)
      return true;
   if (count > SIZE_MAX / 4 / sizeof(*w->rows) - w->rows_size.count ||
         !RETRO_ARRAY_RESERVE(struct pix16_wiz_item, w->rows, w->rows_size, w->rows_size.count + count) ||
         !(order = (char**)malloc(count * sizeof(*order))))
      return false;
   for (i = 0; i < count; i++)
   {
      char *path = w->row_text + pos + 1;
      order[i] = path;
      pos += strlen(path) + 2;
      if (path[-1] == RARCH_DIRECTORY)
         pos += strlen(w->row_text + pos) + 1;
   }
   qsort(order, count, sizeof(*order), pix16_wiz_walk_cmp);
   for (i = 0; i < count; i++)
   {
      struct pix16_wiz_item row;
      const char *path = order[i];
      bool dir = path[-1] == RARCH_DIRECTORY;
      const char *label = dir ? path + strlen(path) + 1 : path_basename(path);
      row.kind  = dir ? PIX16_WR_DIR : PIX16_WR_FILE;
      row.label = (uint32_t)(label - w->row_text);
      row.value = (uint32_t)(path - w->row_text);
      w->rows[w->rows_size.count++] = row;
   }
   free(order);
   return true;
}

/* Reads the folder a slice per frame; when it is all read, its folders
 * and files replace the "READING..." row */
static void pix16_wiz_walk_poll(pix16_t *pix)
{
   pix16_wiz_t *w     = &pix->wiz;
   retro_time_t until = cpu_features_get_time_usec() + 2000;
   int ret;

   if (!w->walk)
      return;
   if (!(ret = dir_list_iter_step(w->walk, pix16_wiz_walk_budget, &until)))
      return;
   dir_list_iter_free(w->walk);
   w->walk = NULL;
   /* drop the READING row */
   if (w->rows_size.count && w->rows[w->rows_size.count - 1].kind == PIX16_WR_INFO)
      w->rows_size.count--;
   if (ret < 0 || !pix16_wiz_walk_publish(w))
      w->row_text_size.count = w->walk_start;
   else if (w->walk_files)
   {
      char note[64];
      snprintf(note, sizeof(note), pix16_msg(MSG_PIX16_WIZ_FILES),
            (unsigned)w->walk_files);
      pix16_wiz_row(pix, note, PIX16_WR_INFO, NULL);
   }
   if (*w->hint)
   {
      w->sel     = pix16_wiz_find(pix, PIX16_WR_DIR, w->hint, w->sel);
      w->hint[0] = '\0';
   }
   pix16_wiz_fix_sel(pix);
}

/* "KEY    value" summary line; keys padded to one column, as wide as
 * the longest translated key */
static void pix16_wiz_kv(char *s, size_t len, enum msg_hash_enums key,
      const char *val)
{
   static const enum msg_hash_enums keys[] = {
      MSG_PIX16_WIZ_KEY_CORE,   MSG_PIX16_WIZ_KEY_SYSTEM,
      MSG_PIX16_WIZ_KEY_WHERE,  MSG_PIX16_WIZ_KEY_FOLDER,
      MSG_PIX16_WIZ_KEY_GAME,   MSG_PIX16_WIZ_KEY_NAMES
   };
   const char *k = pix16_msg(key);
   size_t col    = 14, i, n;   /* in units, a space being two */
   for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
   {
      size_t c = pix16_units(pix16_msg(keys[i])) + 2;
      if (c > col)
         col = c;
   }
   if (!len)
      return;
   n = strlcpy(s, k, len);
   if (n >= len)
      n = len - 1;
   for (i = pix16_units(k); i < col && n + 1 < len; i += 2)
      s[n++] = ' ';
   s[n] = '\0';
   strlcat(s, val ? val : "", len);
}

/* Fills the rows for the current step. Returns false for a BIOS step
 * with nothing missing (the wizard goes straight on). */
static bool pix16_wiz_build(pix16_t *pix)
{
   pix16_wiz_t *w        = &pix->wiz;
   settings_t *settings  = config_get_ptr();
   bool keep             = true;

   pix16_wiz_walk_stop(pix);
   w->rows_size.count = 0;
   w->row_text_size.count = 0;
   w->sel = 0;
   w->top = 0;

   switch (w->step)
   {
      case PIX16_WIZ_CORE:
      {
         core_info_list_t *cl = NULL;
         core_info_t **sorted = NULL;
         size_t i, n = 0;
#ifdef HAVE_NETWORKING
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_DOWNLOAD), PIX16_WR_DOWNLOAD, NULL);
#endif
         core_info_get_list(&cl);
         if (cl && cl->count
               && (sorted = (core_info_t**)malloc(cl->count * sizeof(*sorted))))
         {
            for (i = 0; i < cl->count; i++)
            {
               core_info_t *ci = core_info_get(cl, i);
               if (ci && ci->path && ci->display_name && *ci->display_name)
                  sorted[n++] = ci;
            }
            qsort(sorted, n, sizeof(*sorted), pix16_core_cmp);
            for (i = 0; i < n; i++)
               pix16_wiz_row(pix, sorted[i]->display_name, PIX16_WR_CORE,
                     sorted[i]->path);
            free(sorted);
         }
         if (!n)
            pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_NO_CORES), PIX16_WR_INFO, NULL);
         /* the last core used, else the first core (not the download row) */
         w->sel = pix16_wiz_find(pix, PIX16_WR_CORE, w->core_path,
               (n && w->rows_size.count > n) ? w->rows_size.count - n : 0);
         break;
      }
      case PIX16_WIZ_SYSTEM:
      {
         core_info_t *ci = pix16_wiz_core(pix);
         const char *cursor = ci ? ci->databases : NULL;
         const char *db;
         size_t len;
         while ((db = core_info_next_token(&cursor, &len)))
         {
            char name[NAME_MAX_LENGTH];
            core_info_copy_token(name, sizeof(name), db, len);
            if (string_is_equal_noncase(path_get_extension(name), "rdb"))
               path_remove_extension(name);
            pix16_safe_name(name);
            if (*name && pix16_wiz_find(pix, PIX16_WR_SYS, name,
                     (size_t)-1) == (size_t)-1)
               pix16_wiz_row(pix, name, PIX16_WR_SYS, name);
         }
         if (w->rows_size.count == 0 && ci && ci->systemname && *ci->systemname)
         {
            char name[NAME_MAX_LENGTH];
            if (ci->system_manufacturer && *ci->system_manufacturer)
               snprintf(name, sizeof(name), "%s - %s",
                     ci->system_manufacturer, ci->systemname);
            else
               strlcpy(name, ci->systemname, sizeof(name));
            pix16_safe_name(name);
            pix16_wiz_row(pix, name, PIX16_WR_SYS, name);
         }
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_TYPE_NAME), PIX16_WR_OTHER, NULL);
         w->sel = pix16_wiz_find(pix, PIX16_WR_SYS, w->system, 0);
         break;
      }
      case PIX16_WIZ_PLACE:
      {
         menu_rows_t *list = pix16_selection_buf();
         size_t k;
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_HOME), PIX16_WR_HOME, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_INSIDE_ARCADE), PIX16_WR_ARCADE, "ARCADE");
         pix16_grid_build(pix);
         for (k = 0; list && k < pix->grid_count; k++)
         {
            size_t idx = pix->grid_map[k];
            char base[NAME_MAX_LENGTH], title[NAME_MAX_LENGTH];
            char label[NAME_MAX_LENGTH + 8];
            const char *p;
            if (pix16_arcade_grouped(pix) && idx == pix->arcade_rep)
               continue;
            if (idx >= list->size
                  || list->list[idx].type != FILE_TYPE_PLAYLIST_COLLECTION
                  || !(p = list->list[idx].path))
               continue;
            strlcpy(base, path_basename(p), sizeof(base));
            path_remove_extension(base);
            if (string_is_equal_noncase(base, w->system))
               continue;
            pix16_system_title(base, title, sizeof(title));
            snprintf(label, sizeof(label), pix16_msg(MSG_PIX16_WIZ_INSIDE), title);
            pix16_wiz_row(pix, label, PIX16_WR_HOST, base);
         }
         if (*w->place)
            w->sel = pix16_wiz_find(pix,
                  string_is_equal(w->place, "ARCADE") ? PIX16_WR_ARCADE
                                                      : PIX16_WR_HOST,
                  w->place, 0);
         else
         {
            char name[NAME_MAX_LENGTH + 8];
            snprintf(name, sizeof(name), "%s.lpl", w->system);
            w->sel = pix16_is_arcade_builtin(name) ? 1 : 0;
         }
         break;
      }
      case PIX16_WIZ_SOURCE:
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_SCAN_FOLDER), PIX16_WR_SRC_DIR, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_ONE_GAME), PIX16_WR_SRC_ONE, NULL);
         w->sel = (size_t)w->source;
         break;
      case PIX16_WIZ_BROWSE:
         if (!*w->dir)
         {
            /* the drives / storage the frontend knows of */
            menu_rows_t drives;
            size_t d;
            memset(&drives, 0, sizeof(drives));
            frontend_driver_parse_drive_list(&drives, false);
            for (d = 0; d < drives.size; d++)
               if (!string_is_empty(drives.list[d].path))
                  pix16_wiz_row(pix, drives.list[d].path, PIX16_WR_DIR,
                        drives.list[d].path);
            menu_rows_deinitialize(&drives);
            if (!w->rows_size.count)
               pix16_wiz_row(pix, "/", PIX16_WR_DIR, "/");
            if (settings && !string_is_empty(settings->paths.directory_menu_content))
               pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_START_FOLDER), PIX16_WR_DIR,
                     settings->paths.directory_menu_content);
         }
         else
         {
            char exts[1024];
            const char *filter = NULL;
            if (w->browse_for == PIX16_BROWSE_DIR)
               pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_USE_FOLDER),
                     PIX16_WR_USE_DIR, w->dir);
            pix16_wiz_row(pix, "..", PIX16_WR_UP, NULL);
            if (w->browse_for == PIX16_BROWSE_GAME)
            {
               pix16_wiz_exts(pix, exts, sizeof(exts), '|');
               filter = *exts ? exts : NULL;
            }
            else if (w->browse_for == PIX16_BROWSE_DAT)
               filter = "dat|xml";
            w->walk = dir_list_iter_new_path_sink(w->dir, filter, true,
                  settings && settings->bools.show_hidden_files, false,
                  pix16_wiz_walk_emit, w);
            if (w->walk)
            {
               pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_READING),
                     PIX16_WR_INFO, NULL);
               w->walk_start = w->row_text_size.count;
               w->walk_count = 0;
               w->walk_files = 0;
            }
            else
               pix16_wiz_walk_stop(pix);
         }
         break;
      case PIX16_WIZ_DAT:
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_NO_DAT), PIX16_WR_NO_DAT, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_PICK_DAT), PIX16_WR_PICK_DAT, NULL);
         w->sel = *w->dat ? 1 : 0;
         break;
      case PIX16_WIZ_BIOS:
      {
         core_info_t *ci = pix16_wiz_core(pix);
         core_info_ctx_firmware_t fw;
         const char *sysdir = settings ? settings->paths.directory_system : "";
         size_t i, shown = 0, missing = 0;
         if (!ci || !ci->firmware_count)
         {
            keep = false;
            break;
         }
         fw.path             = ci->path;
         fw.directory.system = sysdir;
         core_info_list_update_missing_firmware(&fw);
         for (i = 0; i < ci->firmware_count; i++)
            if (ci->firmware[i].missing && !ci->firmware[i].optional)
            {
               missing++;
               if (shown < 4 && ci->firmware[i].path)
               {
                  char line[NAME_MAX_LENGTH + 4];
                  snprintf(line, sizeof(line), "  %s", ci->firmware[i].path);
                  pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
                  shown++;
               }
            }
         if (!missing)
         {
            keep = false;
            break;
         }
         if (missing > shown)
         {
            char more[96];
            snprintf(more, sizeof(more), pix16_msg(MSG_PIX16_WIZ_MORE),
                  (unsigned)(missing - shown));
            pix16_wiz_row(pix, more, PIX16_WR_INFO, NULL);
         }
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_PUT_THEM_IN), PIX16_WR_INFO, NULL);
         pix16_wiz_row(pix, *sysdir ? sysdir : pix16_msg(MSG_PIX16_WIZ_SYSTEM_FOLDER),
               PIX16_WR_INFO, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_CHECK_AGAIN), PIX16_WR_RECHECK, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_CONTINUE), PIX16_WR_CONTINUE, NULL);
         break;
      }
      case PIX16_WIZ_CONFIRM:
      {
         char line[PATH_MAX_LENGTH + 16];
         pix16_wiz_kv(line, sizeof(line), MSG_PIX16_WIZ_KEY_CORE, w->core_name);
         pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
         pix16_wiz_kv(line, sizeof(line), MSG_PIX16_WIZ_KEY_SYSTEM, w->system);
         pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
         pix16_wiz_kv(line, sizeof(line), MSG_PIX16_WIZ_KEY_WHERE, w->place_title);
         pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
         pix16_wiz_kv(line, sizeof(line),
               w->source == 0 ? MSG_PIX16_WIZ_KEY_FOLDER : MSG_PIX16_WIZ_KEY_GAME,
               *path_basename(w->pick) ? path_basename(w->pick) : w->pick);
         pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
         if (w->source == 0 && pix16_wiz_is_arcade(pix))
         {
            pix16_wiz_kv(line, sizeof(line), MSG_PIX16_WIZ_KEY_NAMES,
                  *w->dat ? path_basename(w->dat) : pix16_msg(MSG_PIX16_WIZ_FILE_NAMES));
            pix16_wiz_row(pix, line, PIX16_WR_INFO, NULL);
         }
         pix16_wiz_row(pix, "", PIX16_WR_INFO, NULL);
         pix16_wiz_row(pix, pix16_msg(MSG_PIX16_WIZ_ADD), PIX16_WR_ADD, NULL);
         break;
      }
      default:
         break;
   }
   pix16_wiz_fix_sel(pix);
   return keep;
}

static void pix16_wiz_enter(pix16_t *pix, int step, bool push)
{
   pix16_wiz_t *w = &pix->wiz;
   if (push && w->hist_n < PIX16_WIZ_HIST)
      w->hist[w->hist_n++] = w->step | (w->browse_for << 8);
   w->step = step;
   if (!pix16_wiz_build(pix) && step == PIX16_WIZ_BIOS)
   {
      /* nothing missing: on to the summary */
      w->step = PIX16_WIZ_CONFIRM;
      pix16_wiz_build(pix);
   }
}

static void pix16_wiz_open(pix16_t *pix)
{
   pix16_wiz_t *w = &pix->wiz;
   w->core_path[0] = w->core_name[0] = w->system[0] = '\0';
   w->place[0]     = w->place_title[0] = w->pick[0] = w->dat[0] = '\0';
   w->hint[0]      = '\0';
   w->hist_n       = 0;
   w->source       = 0;
   w->browse_for   = PIX16_BROWSE_DIR;
   w->step         = PIX16_WIZ_CORE;
   w->open         = true;
   w->resume       = false;
   pix16_wiz_owner = pix;
   pix16_wiz_build(pix);
}

static void pix16_wiz_close(pix16_t *pix)
{
   pix16_wiz_walk_stop(pix);
   pix->wiz.open = false;
   RETRO_ARRAY_FREE(pix->wiz.rows, pix->wiz.rows_size);
   RETRO_ARRAY_FREE(pix->wiz.row_text, pix->wiz.row_text_size);
}

/* after the games folder / the game was picked */
static void pix16_wiz_after_browse(pix16_t *pix)
{
   if (pix->wiz.source == 0 && pix16_wiz_is_arcade(pix))
      pix16_wiz_enter(pix, PIX16_WIZ_DAT, true);
   else
      pix16_wiz_enter(pix, PIX16_WIZ_BIOS, true);
}

static void pix16_wiz_kb_cb(void *userdata, const char *str)
{
   pix16_t *pix = pix16_wiz_owner;
   const char *line = menu_input_dialog_get_buffer();
   if (pix && pix->wiz.open && str && line && *line)
   {
      strlcpy(pix->wiz.system, line, sizeof(pix->wiz.system));
      pix16_safe_name(pix->wiz.system);
      pix16_trim(pix->wiz.system);
      if (*pix->wiz.system)
         pix16_wiz_enter(pix, PIX16_WIZ_PLACE, true);
   }
   menu_input_dialog_end();
}

static void pix16_wiz_open_downloader(pix16_t *pix)
{
#ifdef HAVE_NETWORKING
   core_updater_list_t *cl = core_updater_list_get_cached();
   if (!cl)
   {
      core_updater_list_init_cached();
      cl = core_updater_list_get_cached();
   }
   if (!cl)
      return;
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
   command_event(CMD_EVENT_NETWORK_INIT, NULL);
   task_push_get_core_updater_list(cl, false, true);
   pix16_wiz_close(pix);
   pix->wiz.resume = true;      /* back here when the downloader closes */
   generic_action_ok_displaylist_push("", NULL,
         MENU_ENUM_LABEL_CORE_UPDATER_LIST_STR, 0, 0, 0,
         ACTION_OK_DL_CORE_UPDATER_LIST);
#endif
}

/* Adds the system: scans the folder (or adds the one game), and
 * records where its tile goes */
static void pix16_wiz_run(pix16_t *pix)
{
   pix16_wiz_t *w       = &pix->wiz;
   settings_t *settings = config_get_ptr();
   char msg[NAME_MAX_LENGTH * 2 + 64];

   if (!settings || string_is_empty(settings->paths.directory_playlist))
   {
      pix16_notify(pix16_msg(MSG_PIX16_WIZ_NO_PLAYLIST_DIR));
      return;
   }

   if (w->source == 0)
   {
      manual_content_scan_saved_t *saved;
      char exts[1024];
      if (task_dbscan_chain_refuse())
         return;   /* a scan is running: RetroArch says so */
      saved = manual_content_scan_save_settings();
      manual_content_scan_set_menu_content_dir_kind(w->pick,
            MANUAL_CONTENT_SCAN_PATH_FOLDER);
      manual_content_scan_set_menu_scan_method(MANUAL_CONTENT_SCAN_METHOD_CUSTOM);
      strlcpy(manual_content_scan_get_system_name_custom_ptr(), w->system,
            manual_content_scan_get_system_name_custom_size());
      manual_content_scan_set_menu_system_name(
            MANUAL_CONTENT_SCAN_SYSTEM_NAME_CUSTOM, w->system);
      manual_content_scan_set_menu_core_name(MANUAL_CONTENT_SCAN_CORE_SET,
            w->core_name);
      pix16_wiz_exts(pix, exts, sizeof(exts), ' ');
      strlcpy(manual_content_scan_get_file_exts_custom_ptr(), exts,
            manual_content_scan_get_file_exts_custom_size());
      if (*w->dat)
      {
         strlcpy(manual_content_scan_get_dat_file_path_ptr(), w->dat,
               manual_content_scan_get_dat_file_path_size());
         manual_content_scan_set_menu_scan_use_db(
               MANUAL_CONTENT_SCAN_USE_DB_DAT_LOOSE);
      }
      else
         manual_content_scan_set_menu_scan_use_db(MANUAL_CONTENT_SCAN_USE_DB_NONE);
      *manual_content_scan_get_search_recursively_ptr() = true;
      *manual_content_scan_get_search_archives_ptr()    = false;
      *manual_content_scan_get_overwrite_playlist_ptr() = false;
      *manual_content_scan_get_validate_entries_ptr()   = false;
      if (!task_push_manual_content_scan(true, NULL, NULL))
      {
         manual_content_scan_restore_settings(saved);
         return;   /* RetroArch shows why */
      }
      manual_content_scan_restore_settings(saved);
      snprintf(msg, sizeof(msg), pix16_msg(MSG_PIX16_WIZ_SCANNING), w->system);
      pix16_notify(msg);
   }
   else
   {
      char file[NAME_MAX_LENGTH + 8];
      char label[NAME_MAX_LENGTH];
      playlist_config_t *cfg;
      playlist_t *pl;
      playlist_t *cached = playlist_get_cached();
      struct playlist_entry e = {0};

      /* holds two path buffers: on the heap */
      if (!(cfg = (playlist_config_t*)calloc(1, sizeof(*cfg))))
         return;
      snprintf(file, sizeof(file), "%s.lpl", w->system);
      fill_pathname_join_special(cfg->path, settings->paths.directory_playlist,
            file, sizeof(cfg->path));
      cfg->capacity            = COLLECTION_SIZE;
      cfg->old_format          = settings->bools.playlist_use_old_format;
      cfg->compress            = settings->bools.playlist_compression;
      cfg->fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
      playlist_config_set_base_content_directory(cfg,
            settings->bools.playlist_portable_paths
            ? settings->paths.directory_menu_content : NULL);

      /* the cached copy would be stale (and written back over ours) */
      if (cached && string_is_equal(playlist_get_conf_path(cached), cfg->path))
         playlist_free_cached();

      pl = playlist_init(cfg);
      free(cfg);
      if (!pl)
      {
         pix16_notify(pix16_msg(MSG_PIX16_WIZ_PLAYLIST_FAILED));
         return;
      }
      fill_pathname(label, path_basename(w->pick), "", sizeof(label));
      e.path      = w->pick;
      e.label     = label;
      e.core_path = w->core_path;
      e.core_name = w->core_name;
      e.crc32     = (char*)"00000000|crc";
      e.db_name   = file;
      if (string_is_empty(playlist_get_default_core_path(pl)))
      {
         playlist_set_default_core_path(pl, w->core_path);
         playlist_set_default_core_name(pl, w->core_name);
      }
      playlist_push(pl, &e);
      if (menu_playlist_write(pl))
      {
         snprintf(msg, sizeof(msg), pix16_msg(MSG_PIX16_WIZ_ADDED), label, w->system);
         pix16_notify(msg);
      }
      playlist_free(pl);
   }

   if (!pix16_groups_set(w->system, *w->place ? w->place : "HOME"))
      pix16_save_error("pix16_groups.txt");
   pix16_wiz_close(pix);
   menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   pix16_sfx(PIX16_SFX_OK);
}

/* Remember the child directly in the asynchronous selection hint.
 * After consecutive Back actions the directory can end in a slash,
 * while the directory iterator returns the child without it. */
static void pix16_wiz_parent(pix16_t *pix)
{
   pix16_wiz_t *w = &pix->wiz;
   size_t len = strlen(w->dir);
   if (pix16_is_root_dir(w->dir))
      w->dir[0] = w->hint[0] = '\0';
   else
   {
      strlcpy(w->hint, w->dir, sizeof(w->hint));
      if (len && PATH_CHAR_IS_SLASH(w->hint[len - 1]))
         w->hint[len - 1] = '\0';
      path_parent_dir(w->dir, len);
   }
   pix16_wiz_build(pix);
   if (!w->walk)
      w->hint[0] = '\0';
}

static void pix16_wiz_input(pix16_t *pix, enum menu_action action)
{
   pix16_wiz_t *w = &pix->wiz;
   size_t n       = w->rows_size.count;
   size_t i;

   switch (action)
   {
      case MENU_ACTION_UP:
         for (i = w->sel; i-- > 0; )
            if (pix16_wiz_kind(pix, i) != PIX16_WR_INFO)
            {
               w->sel = i;
               pix16_sfx(PIX16_SFX_UP);
               break;
            }
         break;
      case MENU_ACTION_DOWN:
         for (i = w->sel + 1; i < n; i++)
            if (pix16_wiz_kind(pix, i) != PIX16_WR_INFO)
            {
               w->sel = i;
               pix16_sfx(PIX16_SFX_DOWN);
               break;
            }
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_SCROLL_UP:
         if (w->sel > 0)
         {
            w->sel = w->sel > PIX16_WIZ_ROWS ? w->sel - PIX16_WIZ_ROWS : 0;
            pix16_wiz_fix_sel(pix);
            pix16_sfx(PIX16_SFX_UP);
         }
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_SCROLL_DOWN:
         if (n && w->sel + 1 < n)
         {
            w->sel += PIX16_WIZ_ROWS;
            pix16_wiz_fix_sel(pix);
            pix16_sfx(PIX16_SFX_DOWN);
         }
         break;
      case MENU_ACTION_CANCEL:
         pix16_sfx(PIX16_SFX_BACK);
         if (w->step == PIX16_WIZ_BROWSE && *w->dir)
            pix16_wiz_parent(pix);
         else if (w->hist_n > 0)
         {
            int h         = w->hist[--w->hist_n];
            w->step       = h & 0xff;
            w->browse_for = h >> 8;
            pix16_wiz_build(pix);
         }
         else
            pix16_wiz_close(pix);
         break;
      case MENU_ACTION_OK:
      {
         int kind        = pix16_wiz_kind(pix, w->sel);
         const char *lbl = (w->sel < n) ? w->row_text + w->rows[w->sel].label : "";
         const char *val = (w->sel < n) ? w->row_text + w->rows[w->sel].value : "";
         if (kind != PIX16_WR_INFO)
            pix16_sfx(PIX16_SFX_OK);
         switch (kind)
         {
            case PIX16_WR_CORE:
               if (!string_is_equal(w->core_path, val))
                  w->system[0] = '\0';
               strlcpy(w->core_path, val, sizeof(w->core_path));
               strlcpy(w->core_name, lbl, sizeof(w->core_name));
               pix16_wiz_enter(pix, PIX16_WIZ_SYSTEM, true);
               break;
            case PIX16_WR_DOWNLOAD:
               pix16_wiz_open_downloader(pix);
               break;
            case PIX16_WR_SYS:
               strlcpy(w->system, val, sizeof(w->system));
               pix16_wiz_enter(pix, PIX16_WIZ_PLACE, true);
               break;
            case PIX16_WR_OTHER:
            {
               menu_input_ctx_line_t line;
               memset(&line, 0, sizeof(line));
               line.label         = pix16_msg(MSG_PIX16_WIZ_SYSTEM_NAME);
               line.label_setting = "pix16_system_name";
               line.text_type     = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
               line.cb            = pix16_wiz_kb_cb;
               pix16_wiz_owner    = pix;
               menu_input_dialog_start(&line);
               break;
            }
            case PIX16_WR_HOME:
               w->place[0] = '\0';
               strlcpy(w->place_title, pix16_msg(MSG_PIX16_WIZ_HOME), sizeof(w->place_title));
               pix16_wiz_enter(pix, PIX16_WIZ_SOURCE, true);
               break;
            case PIX16_WR_ARCADE:
               strlcpy(w->place, "ARCADE", sizeof(w->place));
               strlcpy(w->place_title, pix16_msg(MSG_PIX16_WIZ_INSIDE_ARCADE), sizeof(w->place_title));
               pix16_wiz_enter(pix, PIX16_WIZ_SOURCE, true);
               break;
            case PIX16_WR_HOST:
               strlcpy(w->place, val, sizeof(w->place));
               strlcpy(w->place_title, lbl, sizeof(w->place_title));
               pix16_wiz_enter(pix, PIX16_WIZ_SOURCE, true);
               break;
            case PIX16_WR_SRC_DIR:
            case PIX16_WR_SRC_ONE:
               w->source     = (kind == PIX16_WR_SRC_ONE) ? 1 : 0;
               w->browse_for = w->source ? PIX16_BROWSE_GAME : PIX16_BROWSE_DIR;
               pix16_wiz_enter(pix, PIX16_WIZ_BROWSE, true);
               break;
            case PIX16_WR_DIR:
               w->hint[0] = '\0';
               strlcpy(w->dir, val, sizeof(w->dir));
               pix16_wiz_build(pix);
               break;
            case PIX16_WR_UP:
               pix16_wiz_parent(pix);
               break;
            case PIX16_WR_USE_DIR:
               strlcpy(w->pick, w->dir, sizeof(w->pick));
               pix16_wiz_after_browse(pix);
               break;
            case PIX16_WR_FILE:
               if (w->browse_for == PIX16_BROWSE_DAT)
               {
                  strlcpy(w->dat, val, sizeof(w->dat));
                  pix16_wiz_enter(pix, PIX16_WIZ_BIOS, true);
               }
               else
               {
                  strlcpy(w->pick, val, sizeof(w->pick));
                  pix16_wiz_after_browse(pix);
               }
               break;
            case PIX16_WR_NO_DAT:
               w->dat[0] = '\0';
               pix16_wiz_enter(pix, PIX16_WIZ_BIOS, true);
               break;
            case PIX16_WR_PICK_DAT:
               w->browse_for = PIX16_BROWSE_DAT;
               pix16_wiz_enter(pix, PIX16_WIZ_BROWSE, true);
               break;
            case PIX16_WR_RECHECK:
               if (!pix16_wiz_build(pix))
               {
                  w->step = PIX16_WIZ_CONFIRM;
                  pix16_wiz_build(pix);
               }
               else
                  w->sel = pix16_wiz_find(pix, PIX16_WR_RECHECK, "", w->sel);
               break;
            case PIX16_WR_CONTINUE:
               pix16_wiz_enter(pix, PIX16_WIZ_CONFIRM, true);
               break;
            case PIX16_WR_ADD:
               pix16_wiz_run(pix);
               break;
            default:
               break;
         }
         break;
      }
      default:
         break;
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static const char *pix16_wiz_question(const pix16_t *pix)
{
   switch (pix->wiz.step)
   {
      case PIX16_WIZ_CORE:    return pix16_msg(MSG_PIX16_WIZ_Q_CORE);
      case PIX16_WIZ_SYSTEM:  return pix16_msg(MSG_PIX16_WIZ_Q_SYSTEM);
      case PIX16_WIZ_PLACE:   return pix16_msg(MSG_PIX16_WIZ_Q_PLACE);
      case PIX16_WIZ_SOURCE:  return pix16_msg(MSG_PIX16_WIZ_Q_SOURCE);
      case PIX16_WIZ_BROWSE:
         if (pix->wiz.browse_for == PIX16_BROWSE_DAT)
            return pix16_msg(MSG_PIX16_WIZ_Q_DAT_FILE);
         if (pix->wiz.browse_for == PIX16_BROWSE_GAME)
            return pix16_msg(MSG_PIX16_WIZ_Q_GAME);
         return pix16_msg(MSG_PIX16_WIZ_Q_FOLDER);
      case PIX16_WIZ_DAT:
         return pix16_msg(MSG_PIX16_WIZ_Q_DAT);
      case PIX16_WIZ_BIOS:    return pix16_msg(MSG_PIX16_WIZ_Q_BIOS);
      case PIX16_WIZ_CONFIRM: return pix16_msg(MSG_PIX16_WIZ_Q_CONFIRM);
      default:                return "";
   }
}

#define PIX16_WIZ_W  (PIX16_FB_WIDTH - 40)
#define PIX16_WIZ_H  (PIX16_FB_HEIGHT - 52)
#define PIX16_WIZ_RH 14

static void pix16_draw_wizard(pix16_t *pix, bool jrpg)
{
   pix16_wiz_t *w = &pix->wiz;
   int x = (PIX16_FB_WIDTH - PIX16_WIZ_W) / 2;
   int y = PIX16_SAFE + 10;
   int cols = (PIX16_WIZ_W - 24) / PIX16_GLYPH_W;
   int row_y0 = y + 64;
   size_t n = w->rows_size.count, k;
   char step[24];
   const char *sub = "";
   uint16_t gold = jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW];
   uint16_t text = jrpg ? pix->colors[PIX16_C_J_TEXT] : pix->colors[PIX16_C_TEXT];
   uint16_t dim  = jrpg ? pix->colors[PIX16_C_J_DIM]  : pix->colors[PIX16_C_TEXT_DIM];
   uint16_t val  = jrpg ? pix->colors[PIX16_C_J_VALUE] : pix->colors[PIX16_C_TEXT_DIM];

   pix16_clear_hits(pix);
   pix16_wiz_walk_poll(pix);
   n = w->rows_size.count;

   if (jrpg)
   {
      if (!pix16_popup_window(pix, x, y, PIX16_WIZ_W, PIX16_WIZ_H))
         return;
   }
   else
   {
      pix16_panel(pix, x, y, PIX16_WIZ_W, PIX16_WIZ_H, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, PIX16_WIZ_W, 2, pix->conv(0xFF52C86A));
   }
   pix->text_shadow = jrpg;

   pix16_text(pix, x + 12, y + 9, pix16_msg(MSG_PIX16_WIZ_TITLE), gold, 1, 0);
   snprintf(step, sizeof(step), pix16_msg(MSG_PIX16_WIZ_STEP), w->hist_n + 1);
   pix16_text(pix, x + PIX16_WIZ_W - 12 - pix16_text_w(step),
         y + 9, step, dim, 1, 0);

   pix16_wrap(pix, x + 12, y + 24, pix16_wiz_question(pix), text,
         (size_t)cols, 2, 10);

   /* what was picked so far / where the browser is */
   switch (w->step)
   {
      case PIX16_WIZ_SYSTEM:
         sub = w->core_name;
         break;
      case PIX16_WIZ_PLACE:
      case PIX16_WIZ_SOURCE:
         sub = w->system;
         break;
      case PIX16_WIZ_BROWSE:
         sub = *w->dir ? w->dir : pix16_msg(MSG_PIX16_WIZ_THIS_COMPUTER);
         break;
      default:
         break;
   }
   if (*sub)
   {
      /* long paths: show the end */
      const char *s = sub;
      if (pix16_strlen_glyphs(sub) > (size_t)cols)
      {
         s = pix16_text_tail(s, (size_t)cols - 2);
         pix16_text(pix, x + 12, y + 47, "..", val, 1, 0);
         pix16_text(pix, x + 12 + 2 * PIX16_GLYPH_W, y + 47, s, val, 1, 0);
      }
      else
         pix16_text(pix, x + 12, y + 47, s, val, 1, 0);
   }
   if (jrpg)
      pix16_fill(pix, x + 10, y + 58, PIX16_WIZ_W - 20, 1,
            pix->colors[PIX16_C_J_BORDER_LO]);

   w->top = pix16_scroll_begin(w->sel, n, PIX16_WIZ_ROWS, w->top);

   for (k = 0; k < PIX16_WIZ_ROWS; k++)
   {
      size_t a = w->top + k;
      int ty   = row_y0 + (int)k * PIX16_WIZ_RH;
      int kind;
      bool sel;
      const char *label;
      if (a >= n)
         break;
      kind  = pix16_wiz_kind(pix, a);
      label = w->row_text + w->rows[a].label;
      sel   = (a == w->sel && kind != PIX16_WR_INFO);
      if (kind == PIX16_WR_INFO)
      {
         pix16_text_fit(pix, x + 16, ty, label,
               w->step == PIX16_WIZ_CONFIRM ? text : dim, (size_t)cols - 1);
         continue;
      }
      pix16_hit_add(pix, x + 6, ty - 3, PIX16_WIZ_W - 12, PIX16_WIZ_RH, PIX16_HIT_WIZARD, a);
      if (sel)
         pix16_vgradient(pix, x + 6, ty - 3, PIX16_WIZ_W - 12, PIX16_WIZ_RH - 1,
               pix->sel_top, pix->sel_bot);
      pix16_text_ticker(pix, x + 28, ty,
            label,
            (kind == PIX16_WR_ADD || kind == PIX16_WR_USE_DIR) ? gold
            : (!jrpg && sel) ? pix->colors[PIX16_C_DARK_TEXT] : text,
            (size_t)((PIX16_WIZ_W - 40) / PIX16_GLYPH_W), sel);
      if (sel && jrpg)
      {
         pix->text_shadow = false;
         pix16_glove_at(pix, x + 9, ty - 1, pix16_glove_context(pix, 100));
         pix->text_shadow = true;
      }
      else if (sel)
         pix16_cursor(pix, x + 12, ty, pix->colors[PIX16_C_DARK_TEXT]);
   }
   pix16_scrollbar(pix, x + PIX16_WIZ_W, row_y0 - 3,
         (int)PIX16_WIZ_ROWS * PIX16_WIZ_RH, w->top, PIX16_WIZ_ROWS, n,
         PIX16_HIT_WIZARD, jrpg);
   pix->text_shadow = false;
}

/* ------------------------------------------------------------------
 * Battle swirl: the FF7-style launch transition
 *
 * The menu spins into a vortex, its centre twisting further than the
 * edges, the picture receding as it goes, then a white flash hands over
 * to the game. Everything is sampled from a copy of the frame drawn this
 * tick, so the effect is a post-process on the finished screen.
 * ------------------------------------------------------------------ */

#define PIX16_SWIRL_MS      900      /* length of the whole effect */
#define PIX16_SWIRL_TURNS   1.7f     /* full rotations, eased in */
#define PIX16_SWIRL_TWIST   2.6f     /* extra twist at the centre, radians */
#define PIX16_SWIRL_SHRINK  0.60f    /* how fast the picture recedes */
#define PIX16_SWIRL_FLASH   0.70f    /* where the white wash starts */

/* 0 at the start of the effect, 1 when it is done */
static float pix16_swirl_progress(const pix16_t *pix)
{
   retro_time_t ms = (menu_driver_get_current_time() - pix->swirl_t0) / 1000;
   float t         = (float)ms / (float)PIX16_SWIRL_MS;
   if (t < 0.0f)
      t = 0.0f;
   if (t > 1.0f)
      t = 1.0f;
   return t;
}

/* Lifts a packed pixel toward white, in the framebuffer's own format */
static uint16_t pix16_toward_white(uint16_t c, unsigned f, bool fmt_565)
{
   unsigned r, g, b;
   if (fmt_565)
   {
      r = (c >> 11) & 0x1F;
      g = (c >>  5) & 0x3F;
      b =  c        & 0x1F;
      r += ((31u - r) * f) / 255u;
      g += ((63u - g) * f) / 255u;
      b += ((31u - b) * f) / 255u;
      return (uint16_t)((r << 11) | (g << 5) | b);
   }
   /* the xxxx4444 layouts differ in channel order, so lift each nibble
    * on its own: 0xFFFF is white in all of them */
   {
      unsigned n[4];
      int k;
      for (k = 0; k < 4; k++)
      {
         n[k] = (unsigned)((c >> (12 - 4 * k)) & 0xF);
         n[k] += ((15u - n[k]) * f) / 255u;
      }
      return (uint16_t)((n[0] << 12) | (n[1] << 8) | (n[2] << 4) | n[3]);
   }
}

/* pix16_toward_white for one lift amount, as tables: each channel's
 * lifted value already in place, so a pixel is a few loads and ORs */
typedef struct pix16_lift
{
   uint16_t ch[4][64];        /* 565: r, g, b; 4444: one per nibble */
   bool fmt_565;
} pix16_lift_t;

static void pix16_lift_init(pix16_lift_t *l, unsigned f, bool fmt_565)
{
   unsigned v;
   l->fmt_565 = fmt_565;
   if (fmt_565)
   {
      for (v = 0; v < 32; v++)
      {
         l->ch[0][v] = (uint16_t)((v + ((31u - v) * f) / 255u) << 11);
         l->ch[2][v] = (uint16_t)( v + ((31u - v) * f) / 255u);
      }
      for (v = 0; v < 64; v++)
         l->ch[1][v] = (uint16_t)((v + ((63u - v) * f) / 255u) << 5);
   }
   else
   {
      int k;
      for (k = 0; k < 4; k++)
         for (v = 0; v < 16; v++)
            l->ch[k][v] = (uint16_t)((v + ((15u - v) * f) / 255u)
                  << (12 - 4 * k));
   }
}

static INLINE uint16_t pix16_lift_px(const pix16_lift_t *l, uint16_t c)
{
   if (l->fmt_565)
      return l->ch[0][c >> 11] | l->ch[1][(c >> 5) & 0x3F] | l->ch[2][c & 0x1F];
   return l->ch[0][c >> 12] | l->ch[1][(c >> 8) & 0xF]
        | l->ch[2][(c >> 4) & 0xF] | l->ch[3][c & 0xF];
}

/* Fills the whole framebuffer with one colour */
/* The swirl is over and the core is loading: hold the flash, fade it out,
 * then stay black until the game has a frame. Nothing else is drawn, so
 * the menu cannot flash up between the two. */
static void pix16_draw_handover(pix16_t *pix)
{
   retro_time_t ms = (menu_driver_get_current_time() - pix->handover_t0) / 1000;
   unsigned f = 255;

   /* reduced motion: no flash, just hold black */
   if (ms > 120)
   {
      int t = (int)(ms - 120);
      if (t > 300)
         t = 300;
      f = (unsigned)(255 - (t * 255) / 300);
   }
   pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
         pix16_toward_white(0, f, pix->fmt_565));
}

/* Spins the finished frame into a vortex. A pixel at distance r turns
 * by phi(r) and moves in by the shrink: from dx, dy straight, with no
 * angle to find. A pixel and its mirror through the centre are as far
 * out, so they share one sine and cosine. */
#define PIX16_SWIRL_PUT(px, py, ddx, ddy) \
   do { \
      int sx_ = cx + (int)(shrink * ((ddx) * pc - (ddy) * ps) + 0.5f); \
      int sy_ = cy + (int)(shrink * ((ddy) * pc + (ddx) * ps) + 0.5f); \
      uint16_t c_ = (sx_ < 0 || sx_ >= w || sy_ < 0 || sy_ >= h) \
            ? empty : src[(size_t)sy_ * (size_t)w + sx_]; \
      if (flash) \
         c_ = pix16_lift_px(&lift, c_); \
      dst[(size_t)(py) * pix->fb_stride + (px)] = c_; \
   } while (0)
static void pix16_battle_swirl(pix16_t *pix, float t)
{
   pix16_lift_t lift;
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   int cx = w / 2;
   int cy = h / 2;
   float rmax   = (float)((w < h) ? w : h) * 0.5f;
   float spin   = t * t * PIX16_SWIRL_TURNS * 6.28318531f;
   float twist  = PIX16_SWIRL_TWIST * t;
   float shrink = 1.0f + PIX16_SWIRL_SHRINK * t;
   float phi0   = twist - spin;        /* the turn at the centre */
   float phi_r  = twist / rmax;        /* less of the twist further out */
   unsigned flash = 0;
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   const uint16_t *src = pix->upload;
   uint16_t *dst       = pix->fb;
   int x, y;

   if (t > PIX16_SWIRL_FLASH)
   {
      float f = (t - PIX16_SWIRL_FLASH) / (1.0f - PIX16_SWIRL_FLASH);
      flash = (unsigned)(f * f * 255.0f);
      if (flash > 255)
         flash = 255;
      if (flash)
         pix16_lift_init(&lift, flash, pix->fmt_565);
   }

   /* the top half and the centre row's left half, each with its mirror */
   for (y = 0; y <= cy && y < h; y++)
   {
      float dy = (float)(y - cy);
      int ym   = 2 * cy - y;
      int xe   = (y == cy) ? cx : w - 1;
      for (x = 0; x <= xe; x++)
      {
         float dx  = (float)(x - cx);
         float phi = phi0 - phi_r * sqrtf(dx * dx + dy * dy);
         float pc  = cosf(phi);
         float ps  = sinf(phi);
         int xm    = 2 * cx - x;
         PIX16_SWIRL_PUT(x, y, dx, dy);
         if (xm < w && ym < h && (xm != x || ym != y))
            PIX16_SWIRL_PUT(xm, ym, -dx, -dy);
      }
   }
   /* column 0 below the centre: its mirror would be at x = w */
   for (y = cy + 1; y < h; y++)
   {
      float dy  = (float)(y - cy);
      float dx  = (float)-cx;
      float phi = phi0 - phi_r * sqrtf(dx * dx + dy * dy);
      float pc  = cosf(phi);
      float ps  = sinf(phi);
      PIX16_SWIRL_PUT(0, y, dx, dy);
   }
}
#undef PIX16_SWIRL_PUT

/* Dims a packed pixel toward black */
static uint16_t pix16_toward_black(uint16_t c, unsigned f, bool fmt_565)
{
   if (fmt_565)
   {
      unsigned r = ((c >> 11) & 0x1F) * (255u - f) / 255u;
      unsigned g = ((c >>  5) & 0x3F) * (255u - f) / 255u;
      unsigned b = ( c        & 0x1F) * (255u - f) / 255u;
      return (uint16_t)((r << 11) | (g << 5) | b);
   }
   else
   {
      unsigned n[4];
      int k;
      for (k = 0; k < 4; k++)
         n[k] = ((c >> (12 - 4 * k)) & 0xF) * (255u - f) / 255u;
      return (uint16_t)((n[0] << 12) | (n[1] << 8) | (n[2] << 4) | n[3]);
   }
}

/* The picture breaks into blocks that grow until it is gone */
static void pix16_launch_mosaic(pix16_t *pix, float t)
{
   int w     = PIX16_FB_WIDTH;
   int h     = PIX16_FB_HEIGHT;
   int block = 2 + (int)(t * t * 42.0f);
   unsigned dim = 0;
   int x, y;

   if (block > 64)
      block = 64;
   if (t > 0.55f)
      dim = (unsigned)((t - 0.55f) / 0.45f * 255.0f);

   for (y = 0; y < h; y += block)
   {
      for (x = 0; x < w; x += block)
      {
         uint16_t c = pix->upload[(size_t)y * (size_t)w + x];
         int bx, by;
         if (dim)
            c = pix16_toward_black(c, dim, pix->fmt_565);
         for (by = y; by < y + block && by < h; by++)
         {
            uint16_t *row = pix->fb + (size_t)by * pix->fb_stride;
            for (bx = x; bx < x + block && bx < w; bx++)
               row[bx] = c;
         }
      }
   }
}

/* The picture squashes to a line, the line to a dot, like a CRT switching off */
static void pix16_launch_crt(pix16_t *pix, float t)
{
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   float nh = (t < 0.5f) ? (1.0f - t / 0.5f) : 0.0f;
   float nw = (t < 0.5f) ? 1.0f : (1.0f - (t - 0.5f) / 0.35f);
   int hb, wb, y0, x0, x, y;
   uint16_t black = pix->conv(0xFF000000);

   if (nw < 0.0f)
      nw = 0.0f;
   hb = (int)((float)h * nh);
   wb = (int)((float)w * nw);
   if (hb < 1)
      hb = 1;
   if (wb < 1)
      wb = 1;
   y0 = (h - hb) / 2;
   x0 = (w - wb) / 2;

   pix16_fill(pix, 0, 0, w, h, black);

   for (y = 0; y < hb; y++)
   {
      const uint16_t *srow = pix->upload + (size_t)(y * h / hb) * (size_t)w;
      uint16_t *drow = pix->fb + (size_t)(y0 + y) * pix->fb_stride;
      for (x = 0; x < wb; x++)
         drow[x0 + x] = srow[x * w / wb];
   }

   if (t > 0.55f)
   {
      /* the phosphor brightens as it collapses */
      pix16_lift_t lift;
      pix16_lift_init(&lift,
            (unsigned)((t - 0.55f) / 0.45f * 255.0f), pix->fmt_565);
      for (y = 0; y < hb; y++)
      {
         uint16_t *row = pix->fb + (size_t)(y0 + y) * pix->fb_stride;
         for (x = 0; x < wb; x++)
            row[x0 + x] = pix16_lift_px(&lift, row[x0 + x]);
      }
   }
}

/* The menu rushes toward the viewer and flashes out */
static void pix16_launch_zoom(pix16_t *pix, float t)
{
   int w  = PIX16_FB_WIDTH;
   int h  = PIX16_FB_HEIGHT;
   int cx = w / 2;
   int cy = h / 2;
   float s = 1.0f + 3.0f * t * t;
   unsigned flash = 0;
   pix16_lift_t lift;
   int x, y;

   if (t > 0.6f)
      flash = (unsigned)((t - 0.6f) / 0.4f * 255.0f);
   if (flash)
      pix16_lift_init(&lift, flash, pix->fmt_565);
   for (y = 0; y < h; y++)
   {
      uint16_t *drow = pix->fb + (size_t)y * pix->fb_stride;
      int sy = cy + (int)((float)(y - cy) / s);
      for (x = 0; x < w; x++)
      {
         int sx = cx + (int)((float)(x - cx) / s);
         uint16_t c;
         if (sx < 0 || sx >= w || sy < 0 || sy >= h)
            c = pix->colors[PIX16_C_J_BG];
         else
            c = pix->upload[(size_t)sy * (size_t)w + sx];
         if (flash)
            c = pix16_lift_px(&lift, c);
         drow[x] = c;
      }
   }
}

/* Late in an effect that ends dark: wash to white, so the handover's
 * flash does not cut in */
static void pix16_launch_flashout(pix16_t *pix, float t)
{
   int x, y;
   unsigned f;
   pix16_lift_t lift;
   if (t <= 0.85f)
      return;
   f = (unsigned)((t - 0.85f) / 0.15f * 255.0f);
   if (f > 255)
      f = 255;
   pix16_lift_init(&lift, f, pix->fmt_565);
   for (y = 0; y < PIX16_FB_HEIGHT; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < PIX16_FB_WIDTH; x++)
         row[x] = pix16_lift_px(&lift, row[x]);
   }
}

/* The picture closes down to a point behind a bright iris */
static void pix16_launch_iris(pix16_t *pix, float t)
{
   int w  = PIX16_FB_WIDTH;
   int h  = PIX16_FB_HEIGHT;
   int cx = w / 2;
   int cy = h / 2;
   float rmax = (float)((w < h) ? w : h) * 0.62f;
   float r    = rmax * (1.0f - t);
   uint16_t rim   = pix->conv(0xFFFFFFFF);
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   int x, y;

   for (y = 0; y < h; y++)
   {
      float dy = (float)(y - cy);
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < w; x++)
      {
         float dx = (float)(x - cx);
         float d  = sqrtf(dx * dx + dy * dy);
         if (d <= r)
            row[x] = pix->upload[(size_t)y * (size_t)w + x];
         else if (d <= r + 2.0f)
            row[x] = rim;
         else
            row[x] = empty;
      }
   }
   pix16_launch_flashout(pix, t);
}

/* A wipe line sweeps down the screen, black behind it */
static void pix16_launch_wipe(pix16_t *pix, float t)
{
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   float line = t * (float)(h + 10);
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   int x, y;

   for (y = 0; y < h; y++)
   {
      float d = line - (float)y;
      uint16_t *row       = pix->fb + (size_t)y * pix->fb_stride;
      const uint16_t *src = pix->upload + (size_t)y * (size_t)w;
      if (d > 8.0f)                    /* behind the line */
      {
         for (x = 0; x < w; x++)
            row[x] = empty;
      }
      else if (d > 0.0f)               /* the line itself, lifted */
      {
         pix16_lift_t lift;
         pix16_lift_init(&lift, (unsigned)(d / 8.0f * 255.0f),
               pix->fmt_565);
         for (x = 0; x < w; x++)
            row[x] = pix16_lift_px(&lift, src[x]);
      }
      else                             /* not reached yet */
         memcpy(row, src, sizeof(uint16_t) * (size_t)w);
   }
   pix16_launch_flashout(pix, t);
}

/* The picture crumbles away pixel by pixel */
static void pix16_launch_dissolve(pix16_t *pix, float t)
{
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   unsigned cut   = (unsigned)(t * 300.0f);
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   int x, y;

   for (y = 0; y < h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < w; x++)
      {
         unsigned n = pix16_hash((uint32_t)(y * w + x) * 2654435761u);
         if ((n & 0xFF) < cut)
            row[x] = empty;
      }
   }
   pix16_launch_flashout(pix, t);
}

/* The screen splits down the middle and the halves slide apart */
static void pix16_launch_split(pix16_t *pix, float t)
{
   int w   = PIX16_FB_WIDTH;
   int h   = PIX16_FB_HEIGHT;
   int off = (int)(t * t * (float)w * 0.7f);
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   uint16_t rim   = pix->conv(0xFFFFFFFF);
   int x, y;

   for (y = 0; y < h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < w; x++)
      {
         if (x < w / 2)
         {
            int src = x + off;
            row[x]  = (src < w / 2)
                  ? pix->upload[(size_t)y * (size_t)w + src] : empty;
         }
         else
         {
            int src = x - off;
            row[x]  = (src >= w / 2)
                  ? pix->upload[(size_t)y * (size_t)w + src] : empty;
         }
      }
   }
   /* the parting edges */
   if (w / 2 - off - 1 >= 0)
      pix16_fill(pix, w / 2 - off - 1, 0, 1, h, rim);
   if (w / 2 + off < w)
      pix16_fill(pix, w / 2 + off, 0, 1, h, rim);
   pix16_launch_flashout(pix, t);
}

/* A white blast grows from the middle and swallows the screen */
static void pix16_launch_blast(pix16_t *pix, float t)
{
   int w  = PIX16_FB_WIDTH;
   int h  = PIX16_FB_HEIGHT;
   int cx = w / 2;
   int cy = h / 2;
   float rmax = (float)((w < h) ? w : h) * 0.75f;
   float r    = t * rmax * 1.5f;
   uint16_t white = pix->conv(0xFFFFFFFF);
   uint16_t glow  = pix->conv(0xFFE8F0FF);
   int x, y;

   for (y = 0; y < h; y++)
   {
      float dy = (float)(y - cy);
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < w; x++)
      {
         float dx = (float)(x - cx);
         float d  = sqrtf(dx * dx + dy * dy);
         if (d <= r)
            row[x] = white;
         else if (d <= r + 6.0f)
            row[x] = glow;
         else
            row[x] = pix->upload[(size_t)y * (size_t)w + x];
      }
   }
}

/* The picture rolls up, a blanking bar sweeping through it */
static void pix16_launch_roll(pix16_t *pix, float t)
{
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   int shift = (int)(t * t * (float)h * 2.4f);
   int band  = h / 5;
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   int x, y;

   for (y = 0; y < h; y++)
   {
      int sy = (y + shift) % h;
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      if (sy < band)
      {
         for (x = 0; x < w; x++)
            row[x] = empty;
      }
      else
         memcpy(row, pix->upload + (size_t)sy * (size_t)w,
               sizeof(uint16_t) * (size_t)w);
   }
   pix16_launch_flashout(pix, t);
}

/* The picture breaks up into noise and cuts out */
static void pix16_launch_static(pix16_t *pix, float t)
{
   int w = PIX16_FB_WIDTH;
   int h = PIX16_FB_HEIGHT;
   unsigned seed  = (unsigned)(t * 60.0f) * 2654435761u;
   unsigned cut   = (unsigned)(t * t * 320.0f);
   uint16_t empty = pix->colors[PIX16_C_J_BG];
   uint16_t white = pix->conv(0xFFFFFFFF);
   int x, y;

   for (y = 0; y < h; y++)
   {
      uint16_t *row = pix->fb + (size_t)y * pix->fb_stride;
      for (x = 0; x < w; x++)
      {
         unsigned n = pix16_hash((uint32_t)(y * w + x) ^ seed);
         if ((n & 0xFF) < cut)
            row[x] = ((n >> 9) & 7) ? empty : white;
      }
   }
   pix16_launch_flashout(pix, t);
}

static bool pix16_ensure_buffer(uint16_t **buffer)
{
   if (!*buffer)
      *buffer = (uint16_t*)calloc(PIX16_FB_PIXELS,
            sizeof(uint16_t));
   return *buffer != NULL;
}

/* A driver loan must be submitted before another driver call. Only
 * borrow for self-contained draws that overwrite the whole target.
 * The pause window and handover use clipped primitives exclusively,
 * so they can also draw straight into a centred CRT crop. */
static uint16_t *pix16_begin_view(pix16_t *pix, gfx_display_t *disp)
{
   video_driver_state_t *video = video_state_get_ptr();
   size_t row = (size_t)pix->view_w * sizeof(uint16_t);
   size_t pitch = row;
   uint16_t *own = pix->fb;
   uint16_t *target;

   if (!video->poke || !video->poke->set_texture_frame
         || pix->view_w <= 0 || pix->view_h <= 0
         || menu_driver_media_startup_token()
         || disp->framebuf_dims != VIDEO_SCALE_PACK(pix->view_w, pix->view_h))
      return NULL;
   target = (uint16_t*)video_driver_get_menu_framebuffer(
         disp->framebuf_dims, false, &pitch);
   if (!target || pitch < row || (pitch & 1)
         || pitch > (size_t)-1 / (size_t)pix->view_h)
   {
      /* With no loan, a narrow view can still be drawn tightly into
       * private storage, eliminating the intermediate packing pass. */
      if (pix->view_w == PIX16_FB_WIDTH)
         return NULL;
      target = own;
      pitch  = row;
   }
   pix->fb        = target;
   pix->fb_stride = pitch / sizeof(uint16_t);
   pix->fb_x      = pix->view_x;
   pix->fb_y      = pix->view_y;
   pix16_clip_reset(pix);
   return own;
}

static void pix16_set_texture(void *data);

static void pix16_finish_view(pix16_t *pix, gfx_display_t *disp, uint16_t *own)
{
   pix->frame_published = own != NULL;
   if (own)
   {
      video_driver_state_t *video = video_state_get_ptr();
      const uint16_t *frame = pix->fb;
      pix->fb        = own;
      pix->fb_stride = PIX16_FB_WIDTH;
      pix->fb_x      = 0;
      pix->fb_y      = 0;
      pix16_clip_reset(pix);
      disp->flags &= ~GFX_DISP_FLAG_FB_DIRTY;
      video->poke->set_texture_frame(video->data, frame, false,
            disp->framebuf_dims, 1.0f);
      pix->media_blank = false;
   }
   else
   {
      disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
      /* Submit the finished private frame before the threaded renderer
       * takes its menu texture, just as for a loan above. Returning from
       * the viewer also needs the browser in the current submission. */
      if (pix->media_blank || (!pix->media_active
               && VIDEO_DRIVER_IS_THREADED_INTERNAL(video_state_get_ptr())
               && !menu_driver_media_startup_token()))
         pix16_set_texture(pix);
   }
}

/* For effects that sample the original image, keep that image in
 * private storage and render the result straight into a full-size loan.
 * Return the private buffer for pix16_finish_view to restore. */
static uint16_t *pix16_launch_effect(pix16_t *pix, gfx_display_t *disp, float t)
{
   uint16_t *scratch = pix->upload;
   uint16_t *drawn   = pix->fb;
   uint16_t *own     = NULL;

   if (pix->launch_kind == PIX16_TRANSITION_DISSOLVE)
   {
      pix16_launch_dissolve(pix, t);
      return NULL;
   }
   if (pix->launch_kind == PIX16_TRANSITION_STATIC)
   {
      pix16_launch_static(pix, t);
      return NULL;
   }

   if (pix->view_w == PIX16_FB_WIDTH && pix->view_h == PIX16_FB_HEIGHT)
      own = pix16_begin_view(pix, disp);
   if (!own)
   {
      if (!pix16_ensure_buffer(&scratch))
         return NULL;
      pix->fb = scratch;
   }
   pix->upload = drawn;

   switch (pix->launch_kind)
   {
      case PIX16_TRANSITION_MOSAIC:
         pix16_launch_mosaic(pix, t);
         break;
      case PIX16_TRANSITION_CRT:
         pix16_launch_crt(pix, t);
         break;
      case PIX16_TRANSITION_ZOOM:
         pix16_launch_zoom(pix, t);
         break;
      case PIX16_TRANSITION_IRIS:
         pix16_launch_iris(pix, t);
         break;
      case PIX16_TRANSITION_WIPE:
         pix16_launch_wipe(pix, t);
         break;
      case PIX16_TRANSITION_SPLIT:
         pix16_launch_split(pix, t);
         break;
      case PIX16_TRANSITION_BLAST:
         pix16_launch_blast(pix, t);
         break;
      case PIX16_TRANSITION_ROLL:
         pix16_launch_roll(pix, t);
         break;
      default:
         pix16_battle_swirl(pix, t);
         break;
   }

   pix->upload = scratch;
   if (!own)
   {
      pix->fb = drawn;
      pix->launch_fx_in_upload = true;
   }
   return own;
}

/* The run loop presents between render and set_texture. Retire the
 * browser texture before publishing the first fullscreen image. */
static void pix16_media_clear_browser(pix16_t *pix)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   static const uint32_t transparent = 0;
   if (!pix->media_blank && video_st->poke && video_st->poke->set_texture_frame)
   {
      video_st->poke->set_texture_frame(video_st->data, &transparent, true,
            VIDEO_SCALE_PACK(1, 1), 1.0f);
      pix->media_blank = true;
   }
}

/* The polling owner publishes values; the render thread never reads a
 * thumbnail session or a menu path while it can be replaced. */
static void pix16_media_publish(pix16_t *pix)
{
   pix16_media_view_t view;
   unsigned slot, i;
   memset(&view, 0, sizeof(view));
   view.active = pix->media_active;
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (view.active && menu_media_placement_active())
   {
      menu_input_pointer_t pointer;
      menu_input_get_pointer_state(&pointer);
      view.editor_mouse = pointer.type == MENU_POINTER_MOUSE;
      view.editor_pointer = VIDEO_POS_PACK(
            VIDEO_POS_X(pointer.pos) * VIDEO_SCALE_W(pix->media_dims) / PIX16_FB_WIDTH,
            VIDEO_POS_Y(pointer.pos) * VIDEO_SCALE_H(pix->media_dims) / PIX16_FB_HEIGHT);
   }
#endif
   view.available = retro_atomic_load_acquire_int(&pix->media_image.status)
      == GFX_THUMBNAIL_STATUS_AVAILABLE;
   view.missing = retro_atomic_load_acquire_int(&pix->media_image.status) == GFX_THUMBNAIL_STATUS_MISSING;
   view.missing_image = view.active && view.missing
         && menu_media_selected_is_image(menu_state_get_ptr());
   view.texture = pix->media_image.texture;
   view.dims = pix->media_image.dims;
   view.flags = pix->media_image.flags;
   strlcpy(view.title, pix->media_title, sizeof(view.title));
   for (slot = 0; slot < 3; slot++)
      if (retro_atomic_cas_int(&pix->media_states[slot], 0, 1)) break;
   if (slot == 3) return;
   if (pix->media_wait_image)
   {
      if (!view.active || view.missing || (view.available && view.texture))
      {
         if (view.active)
            pix16_media_clear_browser(pix);
         pix->media_wait_image = false;
      }
      else
         view.active = false;
   }
   if (pix->previous_picture.texture)
   {
      if (view.missing || (view.available && view.texture))
         gfx_thumbnail_reset(&pix->previous_picture);
      else
      {
         view.available = true;
         view.retained_picture = true;
         view.texture = pix->previous_picture.texture;
         view.dims = pix->previous_picture.dims;
         view.flags = pix->previous_picture.flags;
      }
   }
   if (!view.active && pix->preview && pix->preview->ready)
   {
      gfx_thumbnail_t *source = pix->preview->live ? &pix->media_image : &pix16_poster;
      view.preview = pix->preview->box;
      view.preview_dims = VIDEO_SCALE_PACK(pix->view_w, pix->view_h);
      view.texture = source->texture;
      view.dims = source->dims;
      view.flags = source->flags;
      view.aspect = retro_atomic_load_acquire_int(&source->display_aspect);
   }
   pix->media_views[slot] = view;
   for (i = 0; i < 3; i++)
      if (i != slot) retro_atomic_cas_int(&pix->media_states[i], 2, 0);
   retro_atomic_store_release_int(&pix->media_states[slot], 2);
}

static void pix16_media_close(pix16_t *pix, bool reset)
{
   menu_media_controls_context_reset(&pix->media, reset);
   if (retro_atomic_load_acquire_int(&pix->media_image.status) == GFX_THUMBNAIL_STATUS_PENDING
         || retro_atomic_load_acquire_int(&pix->media_secondary.status) == GFX_THUMBNAIL_STATUS_PENDING)
      gfx_thumbnail_cancel_pending_requests();
   gfx_thumbnail_reset(&pix->previous_picture);
   gfx_thumbnail_reset(&pix->media_image);
   gfx_thumbnail_reset(&pix->media_secondary);
   if (!reset) pix->media_active = false;
   pix16_media_publish(pix);
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* Keep the player in its original slot. Decoder callbacks and their
 * texture loans still refer to it after the fullscreen controls close. */
static void pix16_media_back(pix16_t *pix)
{
   menu_rows_t *stack = pix16_menu_stack();
   menu_rows_t *list = pix16_selection_buf();
   size_t sel = menu_state_get_ptr()->selection_ptr;
   settings_t *settings = config_get_ptr();
   bool tiles = settings->uints.menu_file_browser_view == MENU_FILE_BROWSER_VIEW_TILES;
   gfx_thumbnail_t *image = &pix->media_image;

   bool remote = image->http_movie && menu_driver_http_movie_selected(image);
   bool playing = (GFX_WEB_MOVIE(image) || (image->anim_player
         && (image->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)))
         && !(image->flags & GFX_THUMB_FLAG_MEDIA_ENDED);

   if (stack && stack->size > 1 && list && sel < list->size
         && disp_get_ptr()->dispctx && disp_get_ptr()->dispctx->draw
         && !pix->fmt_565 && image->texture
         && ((tiles && playing) || (!tiles
               && (remote || list->browser_sortable || list->list[0].type == FILE_TYPE_PARENT_DIRECTORY)
               && (playing ? settings->bools.menu_file_browser_list_autoplay
                           : menu_media_selected_is_image(menu_state_get_ptr())))))
   {
      const struct menu_row *top = &stack->list[stack->size - 1];
      if (!string_is_empty(top->path) && !menu_browser_archive_label(top->label))
      {
         struct pix16_preview *p;
         pix16_preview_drop(pix);
         pix16_preview_select(pix, top->path, &list->list[sel], false);
         p = pix->preview;
         if (p && (remote || gfx_thumbnail_has_file(image, p->path)))
         {
            /* A completed still can move straight to the list poster.
             * Leave the normal scroll delay in place if it cannot move. */
            if (!playing)
            {
               gfx_thumbnail_take_still(&pix16_poster, image);
               if (!image->texture)
               {
                  p->gpu = p->ready = true;
                  p->bytes = pix->media_bytes;
                  p->due = 0;
               }
               pix16_media_close(pix, false);
               return;
            }
            menu_media_controls_cancel(&pix->media);
            gfx_thumbnail_reset(&pix->previous_picture);
            gfx_thumbnail_reset(&pix->media_secondary);
            pix->media_active = pix->media_wait_image = false;
            p->live = p->gpu = p->ready = true;
            p->bytes = pix->media_bytes;
            p->due = 0;
            gfx_thumbnail_set_paused(image, false, menu_driver_get_current_time());
            pix16_media_publish(pix);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return;
         }
      }
   }
   pix16_media_close(pix, false);
}

static bool pix16_media_open(pix16_t *pix)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   if (menu_driver_http_movie_row(NULL))
      return false;
   if (pix->media_active && menu_media_selected_is_image(menu_st))
      gfx_thumbnail_take_still(&pix->previous_picture, &pix->media_image);
   else if (pix->previous_picture.texture)
      gfx_thumbnail_reset(&pix->previous_picture);
   if (!menu_media_open_selected_file(menu_st, &pix->media_image,
            &pix->media_secondary, pix->media_title, sizeof(pix->media_title)))
      return false;
   pix->media_bytes = pix->preview && gfx_thumbnail_has_file(&pix->media_image, pix->preview->path)
         ? pix->preview->bytes : 0;
   if (!*pix->media_title && menu_st->thumbnail_path_data)
      strlcpy(pix->media_title, path_basename(menu_st->thumbnail_path_data->content_path), sizeof(pix->media_title));
   if (!pix->media_active)
   {
      pix->media_wait_image = menu_media_selected_is_image(menu_st);
      menu_media_viewer_begin(&pix->media, menu_st);
   }
   pix->media_active = true;
   pix->media_reopen = false;
   pix->boot_active = false;
   pix->flags &= ~PIX16_FLAG_BOOT_PENDING;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   return true;
}

static void pix16_media_settings_show(void *user)
{
   pix16_t *pix = (pix16_t*)user;
   pix->media_active = true;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static void pix16_media_settings_hide(void *user)
{
   pix16_t *pix = (pix16_t*)user;
   pix->media_active = false;
   pix16_media_publish(pix);
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static void pix16_media_update(pix16_t *pix, unsigned dims)
{
   menu_input_pointer_t pointer;
   int64_t now = menu_driver_get_current_time();
   struct menu_state *menu_st = menu_state_get_ptr();
   /* Pix16 has no list cache to restore the cursor after the settings
    * page's asynchronous browser refresh. */
   if (pix->media.settings_open && !menu_dirwalk_pending()
         && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      if (stack && stack->size == pix->media.settings_depth && list
            && pix->media.settings_selection < list->size
            && (uintptr_t)stack->list[stack->size - 1].path == pix->media.settings_parent)
         menu_st->selection_ptr = pix->media.settings_selection;
   }
   menu_media_controls_settings_iterate(&pix->media);
   if (pix->media_reopen && pix->media_active) pix16_media_open(pix);
   if (!pix->media_active && !pix->media.settings_open) return;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      dims = VIDEO_SCALE_PACK(PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
   pix->media_dims = dims;
   menu_input_get_pointer_state(&pointer);
   pointer.pos = VIDEO_POS_PACK(VIDEO_POS_X(pointer.pos) * VIDEO_SCALE_W(dims) / PIX16_FB_WIDTH,
         VIDEO_POS_Y(pointer.pos) * VIDEO_SCALE_H(dims) / PIX16_FB_HEIGHT);
   pix->media.settings_user = pix;
   pix->media.settings_show = pix16_media_settings_show;
   pix->media.settings_hide = pix16_media_settings_hide;
   pix->media.statusbar_height = VIDEO_SCALE_H(dims) / 20;
   menu_media_controls_thumbnail(&pix->media, &pix->media_image,
         &pix->media_secondary, pix->media_active,
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), &pointer, now);
   gfx_thumbnail_animate_group(&pix->media_image, &pix->media_secondary,
         NULL, now);
   gfx_thumbnail_flush_requests();
   pix16_media_publish(pix);
}

static void pix16_media_quad(gfx_display_t *display, void *userdata,
      unsigned dims, int y, unsigned height, float level)
{
   float color[16];
   unsigned i;
   for (i = 0; i < 16; i++) color[i] = i % 4 == 3 ? 1.0f : level;
   gfx_display_draw_quad(display, userdata, dims, 0, y,
         VIDEO_SCALE_PACK(VIDEO_SCALE_W(dims), height), dims, color, NULL);
}

static void pix16_preview_update(pix16_t *pix)
{
   struct pix16_preview *p = pix->preview;
   retro_time_t now = menu_driver_get_current_time();
   video_driver_state_t *video = video_state_get_ptr();
   if (!p)
      return;
   if (p->live)
   {
      if (pix->media_image.http_movie && !menu_driver_http_movie_selected(&pix->media_image))
      {
         pix16_preview_drop(pix);
         return;
      }
      gfx_thumbnail_animate(&pix->media_image, now);
      if (p->box.w)
         pix16_media_publish(pix);
      return;
   }
   if (p->due && now >= p->due)
   {
      p->due = 0;
      if (!pix->fmt_565 && disp_get_ptr()->dispctx && disp_get_ptr()->dispctx->draw
            && video->poke && video->poke->load_texture)
      {
         /* Match the still texture returned by the fullscreen viewer. */
         unsigned cap = image_type_is_movie(image_texture_get_type(p->path))
               ? 192 : gfx_thumbnail_downscale_cap();
         p->gpu = true;
         pix16_poster_bytes = 0;
         gfx_thumbnail_request_poster(p->path, &pix16_poster, cap, NULL, &pix16_poster_bytes);
      }
      else
         p->pending = task_push_image_load_ex(p->path, TASK_IMAGE_LOAD_BORROW_PATHS,
               0, 192, pix16_preview_done, p);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
   if (p->gpu)
   {
      int status = retro_atomic_load_acquire_int(&pix16_poster.status);
      if (gfx_thumbnail_reset_if_orphaned(&pix16_poster))
      {
         p->due = now + 120000;
         return;
      }
      if (!p->ready && status == GFX_THUMBNAIL_STATUS_AVAILABLE
            && !(pix16_poster.flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
            && !path_contains_compressed_file(p->path)
            && config_get_ptr()->bools.menu_file_browser_list_autoplay)
         gfx_thumbnail_play_poster(&pix16_poster, p->path, false);
      if (status == GFX_THUMBNAIL_STATUS_MISSING)
      {
         gfx_thumbnail_reset(&pix16_poster);
         p->gpu = false;
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      }
      if (pix16_poster.flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
      {
         gfx_thumbnail_animate(&pix16_poster, now);
         if (p->box.w)
            pix16_media_publish(pix);
      }
      /* Starting playback may replace the poster surface. Wait for
       * its first texture before opening the software panel. */
      if (!p->ready && status == GFX_THUMBNAIL_STATUS_AVAILABLE && pix16_poster.texture)
      {
         p->ready = true;
         p->bytes = pix16_poster_bytes;
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      }
   }
}

/* The threaded driver applies the runloop's texture enable before
 * menu_driver_frame. A fullscreen request here would only be queued
 * for the next frame, where the runloop sets it back to false. */
static bool pix16_menu_fullscreen(bool wide)
{
   video_driver_state_t *video = video_state_get_ptr();
#ifdef RARCH_MOBILE
   (void)wide;
   return video->poke && video->poke->set_texture_enable;
#else
   return wide && !video_driver_thread_wrapper_active()
      && !pix16_content_running() && video->poke && video->poke->set_texture_enable;
#endif
}

static void pix16_preview_frame(const pix16_media_view_t *view,
      video_frame_info_t *info, bool fullscreen)
{
   video_driver_state_t *video = video_state_get_ptr();
   gfx_display_t *display = disp_get_ptr();
   struct video_viewport vp = {0};
   gfx_thumbnail_t image;
   unsigned dims = info->dims;
   float sx, sy, x, y;
   unsigned box;
   float black[16] = {0,0,0,1, 0,0,0,1, 0,0,0,1, 0,0,0,1};
   if (!view->preview.w || !view->texture || !display->dispctx)
      return;
   if (!fullscreen && video->current_video && video->current_video->viewport_info)
      video->current_video->viewport_info(video->data, &vp);
   if (!vp.dims)
      vp.dims = dims;
   sx = (float)VIDEO_SCALE_W(vp.dims) / VIDEO_SCALE_W(view->preview_dims);
   sy = (float)VIDEO_SCALE_H(vp.dims) / VIDEO_SCALE_H(view->preview_dims);
   x = VIDEO_POS_X(vp.pos) + view->preview.x * sx;
   y = VIDEO_POS_Y(vp.pos) + view->preview.y * sy;
   box = VIDEO_SCALE_PACK((unsigned)(view->preview.w * sx), (unsigned)(view->preview.h * sy));
   gfx_thumbnail_init_blank(&image);
   image.texture = view->texture;
   image.dims = view->dims;
   image.flags = view->flags;
   image.alpha = 1.0f;
   retro_atomic_store_release_int(&image.display_aspect, view->aspect);
   retro_atomic_store_release_int(&image.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
   if (video->current_video && video->current_video->set_viewport)
      video->current_video->set_viewport(video->data, dims, true, false);
   gfx_display_blend_begin(display->dispctx, info->userdata);
   gfx_display_draw_quad(display, info->userdata, dims, (int)x, (int)y, box, dims, black, NULL);
   gfx_thumbnail_draw(info->userdata, dims, &image, x, y, box,
         GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
   gfx_display_blend_end(display->dispctx, info->userdata);
   if (video->current_video && video->current_video->set_viewport)
      video->current_video->set_viewport(video->data, dims, false, true);
}

static bool pix16_media_frame(pix16_t *pix, video_frame_info_t *info,
      bool fullscreen, font_data_t *font)
{
   gfx_display_t *display = disp_get_ptr();
   video_driver_state_t *video = video_state_get_ptr();
   pix16_media_view_t *view = &pix->media_view;
   gfx_thumbnail_t image;
   unsigned i, dims = info->dims, w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   unsigned bar;
   bool bars;
   for (i = 0; i < 3; i++)
      if (retro_atomic_cas_int(&pix->media_states[i], 2, 3))
      {
         *view = pix->media_views[i];
         retro_atomic_store_release_int(&pix->media_states[i], 0);
         break;
      }
   if (!view->active)
   {
      pix16_preview_frame(view, info, fullscreen);
      return false;
   }
   menu_media_controls_frame(&pix->media, view->retained_picture);
   if (view->missing) menu_driver_media_startup_ready(menu_driver_media_startup_token());
   if (!display->dispctx) return true;
   if (video->current_video && video->current_video->set_viewport)
      video->current_video->set_viewport(video->data, dims, true, false);
   gfx_display_blend_begin(display->dispctx, info->userdata);
   pix16_media_quad(display, info->userdata, dims, 0, h, 0.0f);
   bars = !menu_media_view(&pix->media)->statusbars_hidden;
   bar = bars ? h / 20 : 0;
   if (view->available && view->texture)
   {
      gfx_thumbnail_init_blank(&image);
      image.texture = view->texture; image.dims = view->dims;
      image.flags = view->flags; image.alpha = 1.0f;
      retro_atomic_store_release_int(&image.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      menu_media_draw_thumbnail(menu_media_view(&pix->media), false, info->userdata, dims, &image, 0, (float)bar,
            VIDEO_SCALE_PACK(w, h - 2 * bar), 1.0f, NULL);
      menu_driver_media_startup_ready(menu_driver_media_startup_token());
   }
   if (view->missing_image && font)
      gfx_display_draw_text(font, msg_hash_to_str(MSG_UNABLE_TO_DISPLAY_IMAGE),
            w * 0.5f, h * 0.51f, dims, 0xffffffffU, TEXT_ALIGN_CENTER,
            (h / 20) * 0.65f / font->size, false, 0.0f, false);
   if (bars)
   {
      pix16_media_quad(display, info->userdata, dims, 0, bar, 0.12f);
      pix16_media_quad(display, info->userdata, dims, (int)(h - bar), bar, 0.12f);
      if (font)
         gfx_display_draw_text(font, menu_media_view(&pix->media)->external_image
               ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE) : view->title,
               (float)bar, bar * 0.8f, dims, 0xffffffffU,
               TEXT_ALIGN_LEFT, bar * 0.65f / font->size,
               false, 0.0f, false);
   }
   menu_media_controls_draw(&pix->media, display, info->userdata, dims, font);
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   if (menu_media_placement_active())
   {
      /* Composite after the movie, using the editor's input coordinates. */
      int scale = MAX(1, (int)h / 300);
      menu_grid_gpu(display, info->userdata, dims, MENU_GRID_PIX16, font, NULL);
      if (view->editor_mouse)
         for (i = 0; i < ARRAY_SIZE(pix16_glove_rects); i++)
         {
            const pix16_glove_rect_t *r = &pix16_glove_rects[i];
            float tint[16];
            unsigned j;
            for (j = 0; j < 16; j++)
               tint[j] = j % 4 == 3 || r->color != PIX16_C_J_EDGE ? 1.0f : 0.0f;
            gfx_display_draw_quad(display, info->userdata, dims,
                  VIDEO_POS_X(view->editor_pointer) + (r->y - 2) * scale,
                  VIDEO_POS_Y(view->editor_pointer) + (13 - r->x - r->w) * scale,
                  VIDEO_SCALE_PACK(r->h * scale, r->w * scale), dims, tint, NULL);
         }
   }
#endif
   gfx_display_blend_end(display->dispctx, info->userdata);
   if (video->current_video && video->current_video->set_viewport)
      video->current_video->set_viewport(video->data, dims, false, true);
   return true;
}

static int pix16_menu_entry_action(void *userdata, struct menu_row_view *entry,
      size_t i, enum menu_action action);

/* Move and Actions operate on this system. Keep it selected while
 * scrolling, falling back to the closest visible row. */
static int pix16_order_visible(size_t selection, size_t begin, size_t rows)
{
   if (selection < begin)
      return (int)begin;
   if (selection >= begin + rows)
      return (int)(begin + rows - 1);
   return (int)selection;
}

/* Move the viewport with the selection until the list reaches an edge. */
static size_t pix16_list_wheel(pix16_t *pix, size_t *begin, size_t selection,
      size_t count, size_t rows, int notches)
{
   int64_t sel = (int64_t)selection + notches;
   int64_t first = (int64_t)*begin + notches;
   if (!count)
      return 0;
   if (sel < 0)
      sel = 0;
   if (sel >= (int64_t)count)
      sel = (int64_t)count - 1;
   *begin = pix16_scroll_begin((size_t)sel, count, rows,
         first < 0 ? 0 : (size_t)first);
   /* Rows moved, but further wheel events before redraw still belong
    * to this track. A screen change clears both via pix16_clear_hits. */
   pix->hit_count = 0;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   return (size_t)sel;
}

static bool pix16_media_wheel(void *data, int notches)
{
   pix16_t *pix = (pix16_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   unsigned steps, previous_steps;
   bool mouse;
   if (!pix || !notches) return false;
   if (pix->scroll_drag)
      return true;
   pix16_cancel_press(pix);
   if (pix->wiz.open && !pix->media_active)
   {
      pix16_wiz_t *w = &pix->wiz;
      size_t count = w->rows_size.count;
      w->sel = pix16_list_wheel(pix, &w->top, w->sel, count, PIX16_WIZ_ROWS, notches);
      pix16_wiz_fix_sel(pix);
      return true;
   }
   if (pix->arcade_open && !pix->media_active)
   {
      pix->arcade_sel = pix16_list_wheel(pix, &pix->arcade_begin,
            pix->arcade_sel, pix16_picker_count(pix), PIX16_PICK_ROWS, notches);
      return true;
   }
   if (pix->order_open && !pix->media_active)
   {
      if (pix->mg_open)
      {
         int previous = pix->mg_sel;
         size_t count = pix->mg_pick ? pix16_mg_pick_count(pix) : pix16_mg_rows(pix, NULL);
         pix->mg_sel = (int)pix16_list_wheel(pix, &pix->mg_begin,
               (size_t)previous, count, PIX16_MG_ROWS, notches);
         if (!pix->mg_pick && previous != pix->mg_sel)
            pix16_sfx(notches < 0 ? PIX16_SFX_UP : PIX16_SFX_DOWN);
      }
      else
      {
         size_t selected = (size_t)pix->order_sel;
         int64_t requested = (int64_t)pix->order_begin + notches;
         size_t row = pix16_list_wheel(pix, &pix->order_begin, selected,
               pix->order_n, PIX16_ORDER_ROWS, notches);
         /* Once the viewport stops, remaining notches navigate rows. */
         if (pix->order_n > (size_t)PIX16_ORDER_ROWS)
         {
            int64_t visible = pix16_order_visible(selected, pix->order_begin, PIX16_ORDER_ROWS);
            visible += requested - (int64_t)pix->order_begin;
            row = visible < 0 ? 0 : (size_t)visible;
            if (row >= pix->order_n)
               row = pix->order_n - 1;
         }
         pix->order_sel = (int)row;
      }
      return true;
   }
   if (!pix->media_active && !pix->opt_back && !MENU_ENTRIES_NEEDS_REFRESH(menu_st)
         && pix->wheel_list)
   {
      menu_rows_t *list = pix16_selection_buf();
      if (list && list->size == pix->scroll_count)
      {
         menu_st->selection_ptr = pix16_list_wheel(pix, &menu_st->entries.begin,
               menu_st->selection_ptr, list->size, pix->scroll_rows, notches);
         menu_st->input_state.ptr = (unsigned)menu_st->selection_ptr;
         return true;
      }
   }
   mouse = pix->mouse_cursor;
   previous_steps = menu_st->scroll.steps;
   menu_st->scroll.steps = 1;
   steps = notches < 0 ? (unsigned)(-(notches + 1)) + 1 : (unsigned)notches;
   MENU_ENTRY_INITIALIZE(pix->entry);
   /* Shared menu wheel callbacks use negative notches for up. */
   while (steps--)
   {
      enum menu_action action = notches < 0 ? MENU_ACTION_UP : MENU_ACTION_DOWN;
      if (pix->media_active)
      {
         if (!menu_media_step_viewer(&pix->media, menu_st, action,
                  config_get_ptr()->bools.menu_navigation_wraparound_enable))
            generic_menu_entry_action(pix, &pix->entry, menu_st->selection_ptr, action);
      }
      else
         pix16_menu_entry_action(pix, &pix->entry, menu_st->selection_ptr, action);
   }
   menu_st->scroll.steps = previous_steps;
   pix->mouse_cursor = mouse;
   return true;
}

static void pix16_swap_rects(pix16_rect_t **a, pix16_rect_t **b)
{
   pix16_rect_t *tmp = *a;
   *a = *b;
   *b = tmp;
}

/* The software menu needs neither a display font nor playback icons.
 * Prepare them on the menu thread before publishing a browser or viewer
 * frame. Try once per context even if a resource is unavailable. */
static void pix16_prepare_media_resources(pix16_t *pix)
{
   menu_media_icons_init(&pix->media);
   menu_tile_icons_init(&pix->browser_icons, true);
   pix->media_font = gfx_display_font_file(disp_get_ptr(),
         config_get_ptr()->paths.path_font, 24.0f, pix->media_threaded);
   retro_atomic_store_release_int(&pix->media_resources_tried, 1);
}

static void pix16_grid_label(void *ctx, unsigned dims, int x, int y, int height,
      const char *hex, uint32_t argb)
{
   pix16_t *pix = (pix16_t*)ctx;
   if (height >= 9)
      pix16_text(pix, x + pix->view_x - (int)strlen(hex) * PIX16_GLYPH_W / 2,
            y + pix->view_y - 4, hex, pix->conv(argb), 1, (unsigned)strlen(hex));
}

#include "../menu_overlay_blend.h"

static void pix16_canvas_span(void *ctx, unsigned dims, int x, int y,
      unsigned w, uint32_t color)
{
   pix16_t *pix = (pix16_t*)ctx;
   int end;
   x += pix->view_x;
   y += pix->view_y;
   end = MIN(x + (int)w, pix->clip_x1);
   x = MAX(x, pix->clip_x0);
   if (x < end && y >= pix->clip_y0 && y < pix->clip_y1)
      menu_overlay_blend(pix->fb + (size_t)(y - pix->fb_y) * pix->fb_stride
            + (x - pix->fb_x), (unsigned)(end - x), color, pix->conv);
}

static void pix16_grid_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t argb)
{
   pix16_t *pix = (pix16_t*)ctx;
   /* A transparent panel requests the native window frame. */
   if (!argb)
      pix16_window(pix, x + pix->view_x, y + pix->view_y, w, h);
   else
      pix16_fill(pix, x + pix->view_x, y + pix->view_y, w, h, pix->conv(argb));
}

static void pix16_render_frame(void *data, unsigned dims, bool is_idle)
{
   pix16_t *pix               = (pix16_t*)data;
   struct menu_state *menu_st = menu_state_get_ptr();
   gfx_display_t *p_disp      = disp_get_ptr();
   gfx_animation_t *p_anim    = anim_get_ptr();
   size_t depth;
   int tab;
   bool quick, at_root;
   uint16_t *own = NULL;

   if (!pix || !pix->fb)
      return;
   /* Reflow before idle-frame rejection and pointer processing. */
   pix16_apply_size(pix, dims);
#ifdef RARCH_MOBILE
   pix16_update_view(pix, false);
#endif
   if (!retro_atomic_load_relaxed_int(&pix->media_resources_tried)
         && (pix->media_active || pix->media.settings_open || menu_tiles_in_browser()))
      pix16_prepare_media_resources(pix);
   if (menu_tiles_update(&pix->media, dims, pix->media_active, false,
            &pix->media_image, &pix->media_secondary))
   {
      if (!retro_atomic_load_relaxed_int(&pix->media_resources_tried))
         pix16_prepare_media_resources(pix);
      /* Tiles draw directly behind the cached software menu texture. */
      pix->tiles_active = true;
      pix16_preview_reset(pix);
      pix16_media_clear_browser(pix);
      return;
   }
   if (pix->tiles_active)
   {
      pix->tiles_active = false;
      if (!pix->media_active && !pix->media.settings_open && pix->media_image.anim_player)
         gfx_thumbnail_reset(&pix->media_image);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
   pix16_media_update(pix, dims);
   if (pix->media_active)
   {
      pix16_preview_reset(pix);
      if (pix->media_wait_image) return;
      pix->view_x = pix->view_y = 0;
      pix->view_w = PIX16_FB_WIDTH; pix->view_h = PIX16_FB_HEIGHT;
      return;
   }
   pix16_load_settings(pix);
   pix16_pointer_update(pix);

   /* First time the menu comes up with nothing running: open the
    * systems (playlists) list instead of the main menu */
   if (pix->flags & PIX16_FLAG_BOOT_PENDING)
   {
      /* wait for any first-run question to be answered */
      bool dialog = menu_st->dialog_st.confirm_msg
                 && menu_st->dialog_st.confirm_cmd;
      if (     !dialog
            && pix16_stack_depth() == 1
            && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      {
         pix->flags &= ~PIX16_FLAG_BOOT_PENDING;
         if (!pix16_content_running() && pix16_root_tab() == PIX16_TAB_MAIN)
         {
            pix16_switch_tab(PIX16_TAB_LISTS);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW
                       |  PIX16_FLAG_SELECT_SYSTEM;
            return;
         }
      }
   }

   /* Boot screen; a question RetroArch asks (first-run download)
    * or a game starting ends it */
   if (pix->boot_active)
   {
      bool dialog = menu_st->dialog_st.confirm_msg
                 && menu_st->dialog_st.confirm_cmd;
      if (dialog || pix16_content_running() || !string_is_empty(pix->msg))
      {
         pix->boot_active   = false;
         pix->scr_key_valid = false;
         pix->last_n        = 0;
      }
      else
      {
         pix16_update_view(pix, false);
         pix16_clip_reset(pix);
         pix16_clear_hits(pix);
         pix->frame_published = false;
         pix->launch_fx_in_upload = false;
         pix16_draw_boot(pix);
         pix16_mouse_draw(pix);
         pix->flags    |= PIX16_FLAG_FORCE_REDRAW;
         p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
         GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
         return;
      }
   }

   /* A game started with A has been closed: step back out of its
    * options list so the cursor is on that game in its list */
   if (pix->launch_state != PIX16_LAUNCH_NONE)
   {
      bool running = pix16_content_running();
      if (pix->launch_state == PIX16_LAUNCH_STARTING && running)
         pix->launch_state = PIX16_LAUNCH_RUNNING;
      else if (pix->launch_state == PIX16_LAUNCH_RUNNING && !running
            && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      {
         menu_rows_t *list = pix16_selection_buf();
         pix->launch_state = PIX16_LAUNCH_NONE;
         if (     pix16_stack_depth() == pix->auto_run_depth
               && list && list->size > 0
               && list->list[0].type == FILE_TYPE_PLAYLIST_ENTRY)
         {
            MENU_ENTRY_INITIALIZE(pix->entry);
            menu_entry_get(&pix->entry, 0, menu_st->selection_ptr, NULL, true);
            generic_menu_entry_action(pix, &pix->entry, menu_st->selection_ptr,
                  MENU_ACTION_CANCEL);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return;
         }
      }
      else if (pix->launch_state == PIX16_LAUNCH_STARTING && !running
            && pix16_stack_depth() != pix->auto_run_depth)
         pix->launch_state = PIX16_LAUNCH_NONE; /* launch abandoned */
   }

   /* The swirl handed over: keep the menu off the screen until the game
    * is up, so nothing flashes between the two */
   if (pix->handover)
   {
      retro_time_t held = (menu_driver_get_current_time() - pix->handover_t0) / 1000;
      bool done         = pix16_content_running()
                        || pix->launch_state == PIX16_LAUNCH_NONE
                        || !string_is_empty(pix->msg)
                        || (menu_st->dialog_st.confirm_msg
                              && menu_st->dialog_st.confirm_cmd)
                        || held > 10000;
      if (done)
         pix->handover = false;
      else
      {
         pix16_update_view(pix, false);
         pix16_clip_reset(pix);
         pix->launch_fx_in_upload = false;
         own = pix16_begin_view(pix, p_disp);
         pix16_draw_handover(pix);
         pix16_mouse_draw(pix);
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         pix16_finish_view(pix, p_disp, own);
         GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
         return;
      }
   }

   /* The game's options list just opened because A was pressed:
    * choose its first item, "Run", without drawing the list */
   if (pix->flags & PIX16_FLAG_AUTO_RUN)
   {
      bool launch = true;
      if (MENU_ENTRIES_NEEDS_REFRESH(menu_st))
         return;
      if (pix16_stack_depth() == pix->auto_run_depth)
      {
         /* play the battle swirl first, then hand over to the game */
         if (!pix->swirl_active)
         {
            retro_time_t now  = menu_driver_get_current_time();
            pix->swirl_active = true;
            pix->swirl_t0     = now;
            pix->launch_kind  = pix->transition;
            if (pix->launch_kind == PIX16_TRANSITION_RANDOM)
               pix->launch_kind = (unsigned)((now / 7919)
                     % (unsigned)PIX16_TRANSITION_RANDOM);
            pix->flags       |= PIX16_FLAG_FORCE_REDRAW;
            launch            = false;
         }
         else if (pix16_swirl_progress(pix) < 1.0f)
            launch = false;
         else
         {
            /* hold the screen until the game has a frame of its own */
            pix->swirl_active = false;
            pix->handover     = true;
            pix->handover_t0  = menu_driver_get_current_time();
         }
      }
      if (launch)
      {
         pix->flags &= ~PIX16_FLAG_AUTO_RUN;
         if (pix16_stack_depth() == pix->auto_run_depth)
         {
            menu_rows_t *list = pix16_selection_buf();
            if (list && list->size > 0
                  && list->list[0].type == FILE_TYPE_PLAYLIST_ENTRY)
            {
               MENU_ENTRY_INITIALIZE(pix->entry);
               menu_entry_get(&pix->entry, 0, 0, NULL, true);
               menu_st->selection_ptr = 0;
               pix->launch_state      = PIX16_LAUNCH_STARTING;
               if (pix->pending_slot != PIX16_SLOT_NONE && menu_st->driver_data)
               {
                  /* RetroArch loads this slot as the game starts */
                  menu_st->driver_data->state_slot_run         = (int16_t)pix->pending_slot;
                  menu_st->driver_data->state_slot_run_pending = true;
               }
               pix->pending_slot = PIX16_SLOT_NONE;
               generic_menu_entry_action(pix, &pix->entry, 0, MENU_ACTION_OK);
               pix->flags |= PIX16_FLAG_FORCE_REDRAW;
               return;
            }
         }
      }
   }

   /* playlists changed by a scan: rebuild the systems screen once it
    * is the screen showing */
   if (     (pix->flags & PIX16_FLAG_LISTS_CHANGED)
         && !MENU_ENTRIES_NEEDS_REFRESH(menu_st)
         && pix16_stack_depth() <= 1
         && pix16_root_tab() == PIX16_TAB_LISTS
         && !pix16_in_quick_menu()
         && !menu_input_dialog_get_display_kb())
   {
      pix->flags     &= ~PIX16_FLAG_LISTS_CHANGED;
      menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
      pix->flags     |=  PIX16_FLAG_FORCE_REDRAW;
      return;
   }

   if (     (pix->flags & PIX16_FLAG_SELECT_SYSTEM)
         && !MENU_ENTRIES_NEEDS_REFRESH(menu_st))
   {
      pix->flags &= ~PIX16_FLAG_SELECT_SYSTEM;
      if (pix16_stack_depth() == 1 && pix16_root_tab() == PIX16_TAB_LISTS)
         pix16_select_first_system(pix);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }

   pix16_preview_update(pix);
   if (menu_settings_take_redraw())
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_visible())
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
#endif
   if (!(pix->flags & PIX16_FLAG_FORCE_REDRAW))
   {
      if (MENU_ENTRIES_NEEDS_REFRESH(menu_st))
         return;
      if (is_idle && string_is_empty(pix->msg)
            && !menu_input_dialog_get_display_kb())
         return;
   }
   pix->flags &= ~PIX16_FLAG_FORCE_REDRAW;
   pix->preview_family = 0;
   pix16_clear_hits(pix);
   menu_picker_tracks_clear();

   depth   = pix16_stack_depth();
   tab     = pix16_root_tab();
   at_root = (depth <= 1);
   quick   = pix16_in_quick_menu();

   /* the gear only exists on the systems page */
   if (quick || !at_root || tab != PIX16_TAB_LISTS)
   {
      pix->gear_focus  = false;
      pix->power_focus = false;
      pix->add_focus   = false;
      pix->arcade_open = false;
      if (pix->wiz.open)
         pix16_wiz_close(pix);
   }

   if (!MENU_ENTRIES_NEEDS_REFRESH(menu_st))
      pix16_fav_add_entry();

   menu_entries_get_title(pix->title, sizeof(pix->title));
   /* a system's game list: its clean name instead of the playlist's */
   if (!quick && tab == PIX16_TAB_LISTS && depth == 2)
   {
      pix16_system_title(pix->title, pix->system_title, sizeof(pix->system_title));
      pix->shown_title = pix->system_title;
   }
   else
      pix->shown_title = pix->title;

   pix->text_shadow = false;
   pix16_clip_reset(pix);

   /* window transitions: a new screen closes the old windows and opens
    * the new ones; popups grow open / shrink shut on their own */
   {
      retro_time_t now = menu_driver_get_current_time();
      bool jrpg        = (pix->theme == PIX16_THEME_JRPG);
      uint32_t key     = pix16_screen_key(pix, depth, tab, quick);
      int pop          = pix->quit_confirm ? 4
                       : pix->wiz.open ? 5
                       : pix->arcade_open ? (pix->picker_pce ? 2 : 1)
                       : (pix->game_menu_open ? 3 : 0);
      bool opt_now     = !quick && depth <= 1 && tab != PIX16_TAB_LISTS;
      bool grid_now    = !quick && depth <= 1 && tab == PIX16_TAB_LISTS
            && pix16_is_grid_view();
      if (     pix->scr_key_valid && key != pix->scr_key
            && jrpg && !pix->frame_published
            && !pix->reduced_motion
            && (  (opt_now && pix->prev_opt && tab != pix->prev_tab)
               || grid_now)
            && pix16_ensure_buffer(&pix->slide_old))
      {
         /* MAIN / SETUP / NET: same screen, the contents slide over.
          * fb still holds the frame shown last and is redrawn in full,
          * so the two buffers trade places. */
         uint16_t *shown   = pix->fb;
         pix->fb           = pix->slide_old;
         pix->slide_old    = shown;
         pix->scr_key      = key;
         pix->slide_dir    = (pix16_opt_pos(tab) > pix16_opt_pos(pix->prev_tab)) ? 1 : -1;
         pix->slide_t0     = now;
         pix->slide_active = true;
         pix->tr_active    = false;
      }
      else if (!pix->scr_key_valid || key != pix->scr_key)
      {
         pix->slide_active = false;
         pix->tr_old_n = pix->scr_key_valid ? pix->last_n : 0;
         if (pix->tr_old_n)
         {
            pix16_swap_rects(&pix->tr_old, &pix->last);
            pix->last_n = 0;
         }
         /* a list that is still being fetched (the core downloader asks
          * the network first): do not shrink the previous screen's windows
          * over it, or they look like a flash of the wrong menu */
         pix->tr_active     = jrpg && !MENU_ENTRIES_NEEDS_REFRESH(menu_st);
         if (!pix->tr_active)
            pix->tr_old_n = 0;
         pix->tr_t0         = now;
         pix->scr_key       = key;
         pix->scr_key_valid = true;
         pix->popc_active   = false;
         if (pop)
            pix->pop_t0 = now;
      }
      else if (pop != pix->pop_prev)
      {
         if (pop)
            pix->pop_t0 = now;
         if (pix->pop_prev && jrpg && !pix->reduced_motion)
         {
            /* the popup that just closed shrinks away (unless another
             * one replaced it straight away) */
            pix->popc_active = !pop;
            pix->popc_t0     = now;
            pix->popc_rect   = pix->pop_rect;
         }
      }
      pix->pop_prev = pop;
      pix->prev_tab = tab;
      pix->prev_opt = opt_now;
      pix->rec_n    = 0;
      pix->rec_on   = jrpg;
   }

   pix16_update_view(pix, quick && !pix->qm_full);

   /* Build once, before a loan: missing top buttons can append entries.
    * Page animation draws at the current scroll offset. Only a tab slide
    * needs the previous screen, which it captured above. */
   if (at_root && !quick && tab == PIX16_TAB_LISTS)
      pix16_grid_build(pix);
   if (!pix->swirl_active && !pix->slide_active && !pix->game_menu_open
         && ((quick && !pix->qm_full)
            || (at_root && !quick && tab == PIX16_TAB_LISTS
               && !pix->wiz.open && !pix->wiz.resume
               && pix->view_h == PIX16_FB_HEIGHT)))
      own = pix16_begin_view(pix, p_disp);

   if (quick && !pix->qm_full)
      pix16_draw_pause(pix, pix->theme == PIX16_THEME_JRPG);
   else if (     pix->theme == PIX16_THEME_JRPG
         && !(at_root && tab == PIX16_TAB_LISTS && !quick))
   {
      pix->text_shadow = true;
      pix16_j_screen(pix, quick, at_root, tab, depth);
   }
   else if (pix->theme == PIX16_THEME_JRPG)
   {
      /* systems grid keeps its tiles, under a JRPG command window */
      pix16_j_background(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
      pix16_systems_screen(pix, true);
      pix16_j_grid_footer(pix,
            PIX16_SAFE + PIX16_J_BAR_H + 3 + PIX16_GRID_DY
            + PIX16_GRID_ROWS * PIX16_ROW_STRIDE + 2);
   }
   else if (quick)
   {
      /* In-game quick menu: content stays visible behind a scrim */
      int w = PIX16_QUICK_W;
      int h = PIX16_FB_HEIGHT - 2 * PIX16_SAFE;
      pix16_fill(pix, 0, 0, PIX16_FB_WIDTH, PIX16_FB_HEIGHT,
            pix->colors[PIX16_C_SCRIM]);
      pix16_draw_title_bar(pix, pix16_msg(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS), pix->colors[PIX16_C_RED],
            pix->colors[PIX16_C_TEXT], false);
      /* title bar draws full width; trim it back to the panel */
      pix16_fill(pix, PIX16_SAFE + w + PIX16_SHADOW, PIX16_SAFE,
            PIX16_FB_WIDTH, PIX16_BAR_H + PIX16_SHADOW,
            pix->colors[PIX16_C_SCRIM]);
      pix16_fill(pix, PIX16_SAFE + w, PIX16_SAFE + PIX16_SHADOW,
            PIX16_SHADOW, PIX16_BAR_H, pix->colors[PIX16_C_SHADOW]);
      pix16_draw_list(pix, PIX16_SAFE, PIX16_SAFE + PIX16_BAR_H + 2, w,
            h - PIX16_BAR_H - 2,
            pix->colors[PIX16_C_YELLOW], pix->colors[PIX16_C_DARK_TEXT], false);
   }
   else
   {
      int list_y      = PIX16_SAFE + PIX16_BAR_H + PIX16_GAP;
      int footer_y    = PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H;
      int full_w      = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
      bool systems    = at_root && tab == PIX16_TAB_LISTS;
      uint16_t hl_bg  = pix->tab_color[tab];
      uint16_t hl_fg  = pix->tab_fg[tab];

      pix16_checkerboard(pix);

      if (systems)
         ; /* the systems screen draws its own top buttons */
      else if (at_root)
         pix16_draw_tab_bar(pix, tab);
      else
      {
         /* inside a system's game list, the title bar takes that
          * system's colour */
         uint16_t bg = pix->colors[PIX16_C_PANEL];
         uint16_t fg = pix->colors[PIX16_C_YELLOW];
         if (tab == PIX16_TAB_LISTS && depth == 2)
         {
            char scratch[NAME_MAX_LENGTH];
            const char *base = pix16_system_base(pix->title, scratch);
            pix16_system_colors(pix, base, &bg, &fg);
            hl_bg = bg;
            hl_fg = fg;
         }
         pix16_draw_title_bar(pix, pix->shown_title, bg, fg, tab == PIX16_TAB_SETUP);
      }

      if (systems)
         pix16_systems_screen(pix, false);
      else
      {
         int desc_y = footer_y - PIX16_GAP - PIX16_DESC_H;
         size_t sel = menu_st->selection_ptr;
         menu_rows_t *list = pix16_selection_buf();

         int h = desc_y - PIX16_GAP - list_y;
         int side = at_root ? 0 : pix16_browser_panel(pix, PIX16_SAFE,
               list_y, full_w, h, false);
         int column = menu_pad_column() ? full_w / 3
            : menu_setting_has_input_preview(menu_st->stick_preview.id)
               ? full_w / 5 : 0;
         if (PIX16_FB_HEIGHT > PIX16_FB_WIDTH)
            pix16_draw_list(pix, PIX16_SAFE, list_y + side, full_w - column,
                  h - side, hl_bg, hl_fg, side != 0);
         else
            pix16_draw_list(pix, PIX16_SAFE + side, list_y, full_w - side - column,
                  h, hl_bg, hl_fg, side != 0);

#ifdef HAVE_REMOTE_RETROPAD
         if (menu_pad_column() && !menu_pad_binding())
            menu_pad_software(pix, p_disp->framebuf_dims,
                  PIX16_FB_WIDTH - PIX16_SAFE - column, PIX16_FB_WIDTH - PIX16_SAFE,
                  list_y, list_y + h, pix16_grid_rect, pix16_grid_label);
#endif
         menu_stick_preview_draw(NULL, pix, p_disp->framebuf_dims,
               PIX16_FB_WIDTH - PIX16_SAFE, list_y, list_y + h,
               list_y + (int)(sel - menu_st->entries.begin) * PIX16_ROW_H,
               column, pix16_grid_rect);

         if (list && sel < list->size)
         {
            const char *title = pix16_help_label(pix, list, sel);
            /* no help text (e.g. games in a playlist): show the full
             * name instead, since long names get cut in the list */
            pix16_draw_desc(pix, PIX16_SAFE, desc_y, full_w,
                  *pix->entry.sublabel
                  ? pix->entry.sublabel
                  : title);
         }
         else
            pix16_draw_desc(pix, PIX16_SAFE, desc_y, full_w, NULL);
      }

      if (systems)
         pix16_draw_grid_footer(pix);
      else
         pix16_draw_footer(pix, at_root);
   }

#ifdef HAVE_REMOTE_RETROPAD
   if (menu_pad_visible() && !menu_pad_column())
   {
      menu_rows_t *pad_rows = pix16_selection_buf();
      menu_pad_software(pix, p_disp->framebuf_dims,
            0, VIDEO_SCALE_W(p_disp->framebuf_dims),
            PIX16_SAFE + PIX16_BAR_H + PIX16_GAP + (pad_rows ? pad_rows->size : 0) * PIX16_ROW_STRIDE + 6,
            PIX16_FB_HEIGHT - PIX16_SAFE - PIX16_FOOTER_H - PIX16_DESC_H - PIX16_GAP * 2,
            pix16_grid_rect, pix16_grid_label);
   }
#endif
   if (pix->game_menu_open)
   {
      menu_rows_t *gl = pix16_selection_buf();
      if (     !gl || pix->game_menu_idx >= gl->size
            || gl->list[pix->game_menu_idx].type != FILE_TYPE_RPL_ENTRY)
         pix->game_menu_open = false;   /* list changed under us */
      else
         pix16_draw_game_menu(pix, pix->theme == PIX16_THEME_JRPG);
   }

   if (pix->slide_active)
      pix16_tab_slide(pix);

   if (pix->quit_confirm)
   {
      if (!pix->confirm_exit && !pix16_content_running())
         pix->quit_confirm = false;
      else
         pix16_draw_quit_confirm(pix, pix->theme == PIX16_THEME_JRPG);
   }

   if (pix->theme == PIX16_THEME_JRPG)
   {
      /* a popup that just closed, shrinking */
      if (pix->popc_active)
      {
         float t = (float)(menu_driver_get_current_time() - pix->popc_t0)
                 / (PIX16_POP_MS * 1000.0f);
         if (t < 1.0f)
         {
            pix->rec_on = false;
            pix16_rect_scaled(pix, &pix->popc_rect, 1.0f - pix16_ease_out(t));
         }
         else
            pix->popc_active = false;
      }
      pix16_transition_overlay(pix, quick);
      pix->rec_on = false;
      pix16_swap_rects(&pix->last, &pix->rec);
      pix->last_n = pix->rec_n;
      /* A stationary backdrop needs no animation refresh while idle. */
      if (!pix->reduced_motion || pix->swirl_active || pix->popc_active
            || MENU_ENTRIES_NEEDS_REFRESH(menu_st)
            || !string_is_empty(pix->msg) || menu_input_dialog_get_display_kb())
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
   pix->rec_on = false;

   pix->text_shadow = (pix->theme == PIX16_THEME_JRPG);

   if (menu_input_dialog_get_display_kb())
      pix16_draw_osk(pix);

   if (!string_is_empty(pix->msg))
   {
#ifdef HAVE_REMOTE_RETROPAD
      if (menu_pad_binding())
         menu_pad_prompt_software(pix, p_disp->framebuf_dims, PIX16_GLYPH_W, 10,
               pix16_grid_rect, pix16_grid_label, pix16_canvas_span);
      else
#endif
         pix16_draw_messagebox(pix, pix->msg);
      pix->msg[0] = '\0';
   }
   pix->text_shadow = false;

   /* the launch effect post-processes the frame that was just drawn */
   pix->launch_fx_in_upload = false;
   if (pix->swirl_active)
   {
      float t = pix16_swirl_progress(pix);
      if (t >= 1.0f)
         pix->swirl_active = false;   /* the launch takes over next tick */
      else
         own = pix16_launch_effect(pix, p_disp, t);
   }

   menu_grid_draw(pix, p_disp->framebuf_dims, MENU_GRID_PIX16, pix16_grid_rect, pix16_grid_label,
         pix16_canvas_span, &pix->grid_palette);

   /* The sampled launch image, unlike the menu, excludes the cursor. */
   if (!pix->swirl_active || (!own && !pix->launch_fx_in_upload))
      pix16_mouse_draw(pix);
   pix16_finish_view(pix, p_disp, own);
   GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
}

static void pix16_render(void *data, unsigned dims, bool is_idle)
{
   pix16_t *pix = (pix16_t*)data;
   pix16_render_frame(data, dims, is_idle);
   /* The renderer has several early exits. Release the raster only
    * after the last tile, without pinning a full-size icon between frames. */
   if (pix && pix->art_scratch)
   {
      free(pix->art_scratch);
      pix->art_scratch = NULL;
   }
}

static void pix16_render_messagebox(void *data, const char *msg)
{
   pix16_t *pix = (pix16_t*)data;
   if (!pix || string_is_empty(msg))
      return;
   strlcpy(pix->msg, msg, sizeof(pix->msg));
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static void pix16_set_texture(void *data)
{
   pix16_t *pix                   = (pix16_t*)data;
   video_driver_state_t *video_st = video_state_get_ptr();
   gfx_display_t *p_disp          = disp_get_ptr();

   if (!pix || !pix->fb)
      return;

   if (pix->tiles_active || pix->media_active)
   {
      if (pix->tiles_active || !pix->media_wait_image)
         pix16_media_clear_browser(pix);
      return;
   }
   pix->media_blank = false;

   if (menu_driver_media_startup_token())
   {
      memset(pix->fb, 0, PIX16_FB_WIDTH * PIX16_FB_HEIGHT * sizeof(uint16_t));
      pix->frame_published = false;
      pix->launch_fx_in_upload = false;   /* the blank frame is sent */
      p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
   }
   else if (pix->frame_published || !(p_disp->flags & GFX_DISP_FLAG_FB_DIRTY))
      return;
   else
      p_disp->flags &= ~GFX_DISP_FLAG_FB_DIRTY;

   if (video_st->poke && video_st->poke->set_texture_frame)
   {
      /* a launch effect's result is in upload, the frame otherwise */
      const uint16_t *frame = (pix->launch_fx_in_upload && pix->upload)
            ? pix->upload : pix->fb;
      /* full-width rows are contiguous: hand them over in place */
      const uint16_t *src   = frame + (size_t)pix->view_y * PIX16_FB_WIDTH;
      /* a narrower view has a different stride and set_texture_frame
       * takes no pitch, so its rows are packed: straight into the menu
       * memory the video driver lends, at the driver's own pitch, which
       * it then takes without copying; else into upload, whose rows
       * only move toward the start, so it can be packed onto itself */
      if (     pix->view_w && pix->view_w != PIX16_FB_WIDTH
            && pix->view_h)
      {
         size_t view_row   = (size_t)pix->view_w * sizeof(uint16_t);
         size_t lend_pitch = view_row;
         uint16_t *pack    = (uint16_t*)video_driver_get_menu_framebuffer(
               p_disp->framebuf_dims, false, &lend_pitch);
         size_t pack_stride;
         int y;
         if (pack && lend_pitch >= view_row && !(lend_pitch & 1))
            pack_stride = lend_pitch / sizeof(uint16_t);
         else
         {
            if (!pix16_ensure_buffer(&pix->upload))
            {
               p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
               return;
            }
            pack        = pix->upload;
            pack_stride = (size_t)pix->view_w;
            /* packed over: the effect's frame is gone from upload */
            pix->launch_fx_in_upload = false;
         }
         for (y = 0; y < pix->view_h; y++)
            memmove(pack + (size_t)y * pack_stride,
                  frame + (size_t)(pix->view_y + y) * PIX16_FB_WIDTH + pix->view_x,
                  view_row);
         src = pack;
      }
      video_st->poke->set_texture_frame(video_st->data, src, false,
            p_disp->framebuf_dims, 1.0f);

   }
}

static void pix16_frame(void *data, video_frame_info_t *video_info)
{
   pix16_t *pix                   = (pix16_t*)data;
   video_driver_state_t *video_st = video_state_get_ptr();
   font_data_t *font;
   bool fullscreen;
   if (!pix)
      return;
   font = retro_atomic_load_acquire_int(&pix->media_resources_tried)
      ? pix->media_font : NULL;
   if (menu_tiles_begin_frame() && menu_tiles_draw_frame(video_info, font, 0, 0,
            font ? &pix->browser_icons.theme : NULL))
      return;
   fullscreen = pix16_menu_fullscreen(pix->wide_cfg);
   if (pix16_media_frame(pix, video_info, fullscreen, font))
      return;
   if (fullscreen)
      video_st->poke->set_texture_enable(video_st->data, true, true);
}

static void pix16_animation_update_time(float *ticker_pixel_increment,
      unsigned video_dims)
{
   /* framebuffer size is independent of display resolution */
   *ticker_pixel_increment *= 0.25f;
}

static void *pix16_init(void **userdata, bool video_is_threaded)
{
   gfx_display_t *p_disp   = disp_get_ptr();
   gfx_animation_t *p_anim = anim_get_ptr();
   menu_handle_t *menu     = (menu_handle_t*)calloc(1, sizeof(*menu));
   pix16_t *pix;

   if (!menu)
      return NULL;

   pix = (pix16_t*)calloc(1, sizeof(*pix));
   if (!pix)
      goto error;

   pix->fb = (uint16_t*)calloc(PIX16_FB_PIXELS,
         sizeof(uint16_t));
   if (!pix->fb)
      goto error;
   pix16_draw_font((uint8_t*)pix->font8x8);
   pix->fb_stride = PIX16_FB_WIDTH;
   pix->rec    = pix->rects[0];
   pix->last   = pix->rects[1];
   pix->tr_old = pix->rects[2];
   pix->view_w = PIX16_FB_WIDTH;
   pix->view_h = PIX16_FB_HEIGHT;

   pix16_select_pixel_format(pix);
   pix16_prepare_colors(pix);
   {
      settings_t *settings = config_get_ptr();
      pix->theme        = PIX16_THEME_JRPG;
      pix->boot_enabled = settings && settings->bools.menu_pix16_boot_screen;
      pix16_load_settings(pix);
   }
   gfx_thumbnail_init_blank(&pix16_poster);
   gfx_thumbnail_init_blank(&pix->previous_picture);
   gfx_thumbnail_init_blank(&pix->media_image);
   gfx_thumbnail_init_blank(&pix->media_secondary);
   retro_atomic_int_init(&pix->media_resources_tried, 0);
   retro_atomic_int_init(&pix->media_states[0], 0);
   retro_atomic_int_init(&pix->media_states[1], 0);
   retro_atomic_int_init(&pix->media_states[2], 0);
   pix16_groups_load();
   pix->picker_host = PIX16_TOP_NONE;
   pix16_clip_reset(pix);

   p_disp->framebuf_dims  = VIDEO_SCALE_PACK(PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
   p_disp->framebuf_pitch = PIX16_FB_WIDTH * sizeof(uint16_t);
   p_disp->header_height  = PIX16_BAR_H;
   p_disp->flags         |= GFX_DISP_FLAG_FB_DIRTY;

   pix->flags             = PIX16_FLAG_BOOT_PENDING | PIX16_FLAG_FORCE_REDRAW;
   pix->boot_active       = (pix->boot_enabled || pix->start_enabled)
                         && pix->theme == PIX16_THEME_JRPG
                         && !pix16_content_running();
   if (pix->boot_active && !pix->boot_enabled)
   {
      /* the boot screen is off: the start screen comes up on its own */
      pix->boot_phase = 1;
      pix->logo_t0    = menu_driver_get_current_time();
   }
   pix->pending_slot      = PIX16_SLOT_NONE;
   pix->game_menu_slot    = PIX16_SLOT_NONE;
   p_anim->updatetime_cb  = pix16_animation_update_time;

   menu_state_get_ptr()->entries.begin = 0;

#ifdef HAVE_LANGEXTRA
#ifdef HAVE_THREADS
   pix->sheet[PIX16_SHEET_HAN] = bitmapfont_han_take(menu_state_get_ptr()->han_preload);
   if (pix->sheet[PIX16_SHEET_HAN])
      pix->sheet_tried |= (uint8_t)(1 << PIX16_SHEET_HAN);
#endif
   pix16_sheets_preload(pix);
#endif
   *userdata = pix;
   return menu;

error:
   if (pix)
   {
      free(pix->fb);
      free(pix->upload);
      free(pix->slide_old);
      free(pix);
   }
   free(menu);
   return NULL;
}

static void pix16_free(void *data)
{
   pix16_t *pix = (pix16_t*)data;
   if (!pix)
      return;
   pix16_media_close(pix, false);
   menu_media_controls_free_extras(&pix->media);
   font_driver_free(pix->media_font);
   pix->media_font = NULL;
   pix16_art_free_all(pix);
   pix->order_row = NULL;
   free(pix->order_slots);
   free(pix16_order);
   pix16_order = NULL;
   pix16_order_work = NULL;
   pix16_order_cap = pix16_order_n = 0;
   pix16_order_tried = false;
   pix16_preview_reset(pix);
   free(pix->grid_map);
   pix->grid_map = NULL;
   pix->sub_idx = NULL;
   pix->sub_host = NULL;
   pix->grid_cap = 0;
   pix16_boot_count_free(pix);
#ifdef HAVE_LANGEXTRA
   pix16_sheets_free(pix);
#endif
   pix16_icon_close(pix);
   pix16_rules_free(&pix16_groups);
   pix16_rules_free(&pix16_names);
   pix16_rules_free(&pix16_icons);
   pix16_ovr_loaded = false;
   if (pix16_mg_owner == pix)
      pix16_mg_owner = NULL;
   pix16_wiz_close(pix);
   if (pix16_wiz_owner == pix)
      pix16_wiz_owner = NULL;
   pix->arcade_idx = NULL;
   free(pix->fb);
   pix->fb = NULL;
   free(pix->upload);
   pix->upload = NULL;
   free(pix->slide_old);
   pix->slide_old = NULL;
}

static void pix16_context_reset(void *data, bool is_threaded)
{
   pix16_t *pix          = (pix16_t*)data;
   gfx_display_t *p_disp = disp_get_ptr();

   if (!pix)
      return;

   /* the video driver may have changed: re-pick the pixel format
    * (and reconvert art on next use) */
   pix16_select_pixel_format(pix);
   pix16_art_free_all(pix);
   pix16_prepare_colors(pix);
#ifdef HAVE_LANGEXTRA
   /* an assets download rebuilds the context: the font sheets that
    * were missing get another try (the loaded ones are kept) */
   {
      int i;
      for (i = 0; i < PIX16_SHEET_NONE; i++)
         if (!pix->sheet[i])
            pix->sheet_tried &= (uint8_t)~(1u << i);
      pix16_sheets_preload(pix);
   }
#endif

   if (!p_disp->dispctx)
      gfx_display_init_first_driver(p_disp, is_threaded);
   pix->media_threaded = is_threaded;
   if (pix->media_active || pix->tiles_active)
      pix16_prepare_media_resources(pix);
   if (pix->media_active) pix->media_reopen = true;
   video_driver_monitor_reset();
   p_disp->framebuf_dims  = VIDEO_SCALE_PACK(PIX16_FB_WIDTH, PIX16_FB_HEIGHT);
   p_disp->framebuf_pitch = PIX16_FB_WIDTH * sizeof(uint16_t);
   p_disp->flags         |= GFX_DISP_FLAG_FB_DIRTY;
   pix->flags            |= PIX16_FLAG_FORCE_REDRAW;
   pix->view_x = pix->view_y = 0;   /* full view again; next render */
   pix->view_w = PIX16_FB_WIDTH;    /* recomputes it for the mode   */
   pix->view_h = PIX16_FB_HEIGHT;
}

static void pix16_context_destroy(void *data)
{
   pix16_t *pix = (pix16_t*)data;
   if (!pix) return;
   pix16_preview_reset(pix);
   menu_media_icons_free(&pix->media);
   menu_tile_icons_free(&pix->browser_icons);
   pix16_media_close(pix, true);
   pix->media_blank = false;
   font_driver_free(pix->media_font);
   pix->media_font = NULL;
   retro_atomic_store_release_int(&pix->media_resources_tried, 0);
}

static void pix16_populate_entries(void *data, const char *path,
      const char *label, unsigned k)
{
   pix16_t *pix = (pix16_t*)data;
   if (!pix)
      return;
   pix16_preview_reset(pix);
   pix16_cancel_press(pix);
   pix16_clear_hits(pix);
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

/* A content scan finished: its playlists are new or changed, so the
 * systems screen is built again (now if it is showing, else when it
 * next shows) */
static int pix16_environ(enum menu_environ_cb type, void *data,
      void *userdata)
{
   pix16_t *pix = (pix16_t*)userdata;
   if (!pix)
      return -1;
   if (type == MENU_ENVIRON_DROP_HIT_ENTRY)
   {
      const struct menu_drop_row *row = (const struct menu_drop_row*)data;
      struct video_viewport vp;
      const pix16_hit_t *hit;
      if (!video_driver_get_viewport_info(&vp) || !VIDEO_SCALE_W(vp.dims) || !VIDEO_SCALE_H(vp.dims))
         return -1;
#ifdef RARCH_MOBILE
      if (VIDEO_SCALE_W(vp.full_dims) && VIDEO_SCALE_H(vp.full_dims))
      {
         vp.pos  = 0;
         vp.dims = vp.full_dims;
      }
#endif
      hit = pix16_hit_at(pix, pix->view_x + (row->x - VIDEO_POS_X(vp.pos)) * (int)pix->view_w / (int)VIDEO_SCALE_W(vp.dims),
            pix->view_y + (row->y - VIDEO_POS_Y(vp.pos)) * (int)pix->view_h / (int)VIDEO_SCALE_H(vp.dims));
      return hit && hit->kind == PIX16_HIT_ENTRY && hit->value == row->index ? 0 : -1;
   }
   if (type == MENU_ENVIRON_ENABLE_MOUSE_CURSOR)
   {
      pix->mouse_cursor = true;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return 0;
   }
   if (type == MENU_ENVIRON_DISABLE_MOUSE_CURSOR)
   {
      /* The shared inactivity timer hands control back to the selected
       * element. Start its glove there, without a slide from the mouse. */
      pix->mouse_cursor = false;
      pix->glove_valid = false;
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return 0;
   }
   if (type == MENU_ENVIRON_HAS_HTTP_MOVIE)
      return gfx_thumbnail_has_file(&pix->media_image, (const char*)data)
            && pix->media_image.http_movie ? 0 : -1;
   if (type == MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE || type == MENU_ENVIRON_OPEN_HTTP_MOVIE
         || type == MENU_ENVIRON_OPEN_MUSIC)
   {
      if (type == MENU_ENVIRON_OPEN_HTTP_MOVIE)
      {
#ifdef HAVE_NETWORKING
         if (!gfx_thumbnail_request_http_movie((const char*)data, &pix->media_image))
#endif
            return -1;
      }
      else
      if (type == MENU_ENVIRON_OPEN_MUSIC)
      {
#ifdef HAVE_AUDIOMIXER
         if (!gfx_thumbnail_request_music_file((const char*)data, &pix->media_image))
#endif
            return -1;
      }
      else if (!gfx_thumbnail_show_image(&pix->media_image, (struct texture_image*)data))
         return -1;
      gfx_thumbnail_reset(&pix->media_secondary);
      gfx_thumbnail_reset(&pix->previous_picture);
      if (!pix->media_active)
         menu_media_viewer_begin(&pix->media, menu_state_get_ptr());
      pix->media_active = true;
      pix->media_bytes = 0;
      pix->media_wait_image = false;
      strlcpy(pix->media_title, type != MENU_ENVIRON_OPEN_CLIPBOARD_IMAGE
            ? path_basename((const char*)data) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_IMAGE),
            sizeof(pix->media_title));
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return 0;
   }
   if (type == MENU_ENVIRON_QUERY_FULLSCREEN_THUMBNAILS)
      return pix->media_active ? 0 : -1;
   if (type == MENU_ENVIRON_FULLSCREEN_PRESET_APPLIED)
      return menu_media_controls_preset_applied(&pix->media) ? 0 : -1;
   if (type == MENU_ENVIRON_FULLSCREEN_SHADERS)
      return menu_media_controls_toggle_shaders(&pix->media) ? 0 : -1;
   if (type == MENU_ENVIRON_RESET_HORIZONTAL_LIST)
   {
      RARCH_LOG("[pix16] Playlists changed: rebuilding the systems screen.\n");
      pix16_groups_load();
      pix->flags |= PIX16_FLAG_LISTS_CHANGED | PIX16_FLAG_FORCE_REDRAW;
      return 0;
   }
   return -1;
}

static void pix16_toggle(void *userdata, bool menu_on)
{
   pix16_t *pix = (pix16_t*)userdata;
   if (!pix)
      return;
   pix16_preview_reset(pix);
   pix16_cancel_press(pix);
   pix16_clear_hits(pix);
   if (menu_on)
   {
      pix->flags        |= PIX16_FLAG_FORCE_REDRAW;
      /* each time the menu opens in a game: the pause window, on RESUME */
      pix->qm_full       = false;
      pix->qm_sel        = PIX16_QM_RESUME;
      pix->qm_slot_valid = false;
      pix->qm_status[0]  = '\0';
      pix->quit_confirm  = false;
      pix->scr_key_valid = false;   /* windows open fresh, nothing closes */
      pix->last_n        = 0;
      /* opened in a game started from a list: rebuild that list so it
       * becomes the game's in-game menu (Resume, Close...) rather than
       * the stale Run / Load State / Rename list */
      if (pix16_content_running())
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
}

static void pix16_navigation_clear(void *data, bool pending_push)
{
   menu_state_get_ptr()->entries.begin = 0;
}

static void pix16_navigation_set(void *data, bool scroll)
{
   pix16_t *pix = (pix16_t*)data;
   if (pix)
   {
      if (pix->media_active && !menu_media_controls_settings_active(&pix->media))
      {
         /* A skipped file must not complete into the next picture's slot. */
         if (retro_atomic_load_acquire_int(&pix->media_image.status)
               == GFX_THUMBNAIL_STATUS_PENDING)
            gfx_thumbnail_cancel_pending_requests();
         pix16_media_open(pix);
      }
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }
}

/* ------------------------------------------------------------------
 * RUN / LOAD SAVE window
 * ------------------------------------------------------------------ */

struct pix16_state_search
{
   const char *name;
   char *path;
   size_t name_len;
   size_t prefix;
   time_t best;
   int slot;
};

static bool pix16_state_path(struct pix16_state_search *search, const char *entry)
{
   size_t room = PATH_MAX_LENGTH - search->prefix;
   return strlcpy(search->path + search->prefix, entry, room) < room;
}

static bool pix16_visit_state(void *ctx, const char *entry, int type)
{
   struct pix16_state_search *search = (struct pix16_state_search*)ctx;
   const char *base, *suffix;
   struct stat st;
   int slot;
   (void)type;

   /* The iterator lends the name until this callback returns. */
   base = path_basename(entry);
   if (strncmp(base, search->name, search->name_len) ||
         strncmp(base + search->name_len, ".state", 6))
      return true;
   suffix = base + search->name_len + 6;
   if (!*suffix)
      slot = 0;
   else if (string_is_equal(suffix, ".auto"))
      slot = -1;
   else
   {
      char *end;
      long v = strtol(suffix, &end, 10);
      if (*end || v < 0 || v > 999)
         return true;
      slot = (int)v;
   }
   if (pix16_state_path(search, entry) && stat(search->path, &st) == 0 &&
         (search->slot == PIX16_SLOT_NONE || st.st_mtime > search->best))
   {
      search->slot = slot;
      search->best = st.st_mtime;
   }
   return true;
}

static void pix16_scan_states(struct pix16_state_search *search,
      const char *dir, bool subdirs);

static bool pix16_visit_state_subdir(void *ctx, const char *entry, int type)
{
   struct pix16_state_search *search = (struct pix16_state_search*)ctx;
   (void)type;
   if (pix16_state_path(search, entry))
      pix16_scan_states(search, search->path, false);
   return true;
}

static void pix16_scan_states(struct pix16_state_search *search,
      const char *dir, bool subdirs)
{
   dir_list_iter_t *iter;
   size_t saved_prefix = search->prefix;
   size_t len, dir_len;
   if (string_is_empty(dir) || !path_is_directory(dir))
      return;
   dir_len = len = strlen(dir);
   if (len >= PATH_MAX_LENGTH)
      return;
   iter = dir_list_iter_new_sink(dir, NULL, subdirs, false, false,
         subdirs ? pix16_visit_state_subdir : pix16_visit_state, search);
   if (!iter)
      return;
   if (dir != search->path)
      memcpy(search->path, dir, len);
   if (dir[len - 1] != '/' && dir[len - 1] != '\\')
      search->path[len++] = '/';
   search->prefix = len;
   dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   /* Leave the directory ready for the next component. */
   search->path[dir_len] = '\0';
   search->prefix = saved_prefix;
}

/* Borrow the running game's or playlist's paths for this synchronous scan. */
static int pix16_find_last_state(const char *content, const char *core_path)
{
   settings_t *settings = config_get_ptr();
   char name[NAME_MAX_LENGTH];
   char content_dir_name[NAME_MAX_LENGTH];
   const char *core_name = NULL;
   core_info_t *core_info = NULL;
   struct pix16_state_search search = {0};
   const char *base_dir, *hash;
   char *dir;

   if (string_is_empty(content))
      return PIX16_SLOT_NONE;
   base_dir = dir_get_ptr(RARCH_DIR_SAVESTATE);
   if (settings->bools.savestates_in_content_dir)
      base_dir = NULL;

   /* Build candidates directly in the scan buffer. Only a derived
    * base directory needs separate storage across scans. */
   if (!(dir = (char*)malloc((string_is_empty(base_dir) ? 2 : 1) * PATH_MAX_LENGTH)))
      return PIX16_SLOT_NONE;
   search.path = dir;

   /* States for "game.zip#rom.sfc" use the outer archive name. */
   if ((hash = strchr(content, '#')))
   {
      size_t len = (size_t)(hash - content);
      if (len >= PATH_MAX_LENGTH)
         len = PATH_MAX_LENGTH - 1;
      memcpy(dir, content, len);
      dir[len] = '\0';
      content = dir;
   }
   strlcpy(name, path_basename(content), sizeof(name));
   path_remove_extension(name);
   if (string_is_empty(base_dir))
   {
      fill_pathname_basedir(dir + PATH_MAX_LENGTH, content, PATH_MAX_LENGTH);
      base_dir = dir + PATH_MAX_LENGTH;
   }
   fill_pathname_parent_dir_name(content_dir_name, content,
         sizeof(content_dir_name));

   if (!string_is_empty(core_path) && core_info_find(core_path, &core_info)
         && core_info)
      core_name = core_info->core_name;

   search.name = name;
   search.name_len = strlen(name);
   search.slot = PIX16_SLOT_NONE;
   if (settings->bools.sort_savestates_by_content_enable)
   {
      bool core_first = string_is_equal(
            settings->arrays.sort_savestates_precedence, "corename-contentdir");
      bool subfolders = settings->bools.sort_savestates_by_content_subfolders_enable;
      char *sort_dir  = (core_first || subfolders)
            ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
      if (sort_dir)
      {
         strlcpy(sort_dir, base_dir, PATH_MAX_LENGTH);
         runloop_save_sort_dir(settings, sort_dir, PATH_MAX_LENGTH, content,
               settings->bools.sort_savestates_enable ? core_name : NULL,
               core_first, subfolders);
         pix16_scan_states(&search, sort_dir, false);
         free(sort_dir);
      }
   }
   pix16_scan_states(&search, base_dir, false);
   if (*content_dir_name)
   {
      fill_pathname_join_special(dir, base_dir, content_dir_name, PATH_MAX_LENGTH);
      pix16_scan_states(&search, dir, false);
      if (core_name)
      {
         fill_pathname_join(dir, dir, core_name, PATH_MAX_LENGTH);
         pix16_scan_states(&search, dir, false);
      }
   }
   if (core_name)
   {
      fill_pathname_join_special(dir, base_dir, core_name, PATH_MAX_LENGTH);
      pix16_scan_states(&search, dir, false);
   }
   else
   {
      /* core unknown (no core info file): look in every core folder */
      pix16_scan_states(&search, base_dir, true);
      if (*content_dir_name)
      {
         fill_pathname_join_special(dir, base_dir, content_dir_name, PATH_MAX_LENGTH);
         pix16_scan_states(&search, dir, true);
      }
   }
   free(dir);
   return search.slot;
}

/* Opens the window for the game at list index idx */
static void pix16_game_menu_open(pix16_t *pix, size_t idx)
{
   menu_rows_t *list                  = pix16_selection_buf();
   playlist_t *playlist               = playlist_get_cached();
   const struct playlist_entry *pe    = NULL;

   pix->game_menu_open = true;
   pix->game_menu_sel  = 0;
   pix->game_menu_idx  = idx;
   pix->game_menu_slot = PIX16_SLOT_NONE;

   if (playlist && list && idx < list->size)
      playlist_get_index(playlist, list->list[idx].entry_idx, &pe);
   if (pe)
      pix->game_menu_slot = pix16_find_last_state(pe->path, pe->core_path);
}

static void pix16_draw_game_menu(pix16_t *pix, bool jrpg)
{
   const char *title;
   char slot_txt[64];
   bool has_save = (pix->game_menu_slot != PIX16_SLOT_NONE);
   int rows      = has_save ? 2 : 1;
   int w         = PIX16_FB_WIDTH > 320 ? 248 : 176, row_h = 16;
   int h         = 30 + rows * row_h + 6;
   int x         = (PIX16_FB_WIDTH  - w) / 2;
   int y         = (PIX16_FB_HEIGHT - h) / 2;
   int k;

   if (pix->game_menu_slot == -1)
      strlcpy(slot_txt, pix16_msg(MSG_PIX16_AUTO), sizeof(slot_txt));
   else
      snprintf(slot_txt, sizeof(slot_txt), pix16_msg(MSG_PIX16_SLOT), pix->game_menu_slot);

   /* wide enough for the translated rows */
   for (k = 0; k < rows; k++)
   {
      int rw = 42 + pix16_text_w(k == 0 ? pix16_msg(MSG_PIX16_RUN)
            : pix16_msg(MSG_PIX16_LOAD_SAVE));
      if (k == 1)
         rw += pix16_text_w(slot_txt) + 2 * PIX16_GLYPH_W;
      if (rw > w)
         w = rw;
   }
   if (w > PIX16_FB_WIDTH - 2 * PIX16_SAFE)
      w = PIX16_FB_WIDTH - 2 * PIX16_SAFE;
   x = (PIX16_FB_WIDTH - w) / 2;

   pix16_clear_hits(pix);
   if (jrpg)
   {
      if (!pix16_popup_window(pix, x, y, w, h))
         return;
   }
   else
   {
      pix16_panel(pix, x, y, w, h, pix->colors[PIX16_C_PANEL]);
      pix16_fill(pix, x, y, w, 2, pix->tab_color[PIX16_TAB_LISTS]);
   }
   pix->text_shadow = jrpg;
   title = pix16_display_label(pix, pix->game_menu_idx);
   /* Keep the popup's original title limit in the entry scratch space. */
   pix->entry.rich_label[NAME_MAX_LENGTH - 1] = '\0';
   pix16_text_ticker(pix, x + 12, y + 10, title,
         jrpg ? pix->colors[PIX16_C_J_GOLD] : pix->colors[PIX16_C_YELLOW],
         (size_t)((w - 24) / PIX16_GLYPH_W), true);

   for (k = 0; k < rows; k++)
   {
      int ty   = y + 30 + k * row_h + 4;
      bool sel = ((unsigned)k == pix->game_menu_sel);
      uint16_t c = jrpg ? pix->colors[PIX16_C_J_TEXT]
                 : (sel ? pix->colors[PIX16_C_TEXT] : pix->colors[PIX16_C_TEXT_DIM]);
      pix16_hit_add(pix, x + 6, ty - 4, w - 12, row_h, PIX16_HIT_GAME, k);
      pix16_text(pix, x + 30, ty, k == 0 ? pix16_msg(MSG_PIX16_RUN) : pix16_msg(MSG_PIX16_LOAD_SAVE), c, 1, 0);
      if (k == 1)
         pix16_text(pix, x + w - 12 - pix16_text_w(slot_txt), ty,
               slot_txt, jrpg ? pix->colors[PIX16_C_J_VALUE] : pix->colors[PIX16_C_VALUE],
               1, 0);
      if (sel)
      {
         if (jrpg)
         {
            pix->text_shadow = false;
            pix16_glove_at(pix, x + 12, ty - 1, pix16_glove_context(pix, 11));
            pix->text_shadow = true;
         }
         else
            pix16_cursor(pix, x + 16, ty, pix->colors[PIX16_C_TEXT]);
      }
   }
   pix->text_shadow = false;
}

/* Menu sounds for pix16's own moves (RetroArch plays them for its
 * normal list moves; the grid, gear and pickers are ours) */

static void pix16_sfx(enum pix16_sfx which)
{
#ifdef HAVE_AUDIOMIXER
   settings_t *settings = config_get_ptr();
   if (!settings || !settings->bools.audio_enable_menu)
      return;
   switch (which)
   {
      case PIX16_SFX_UP:
      case PIX16_SFX_DOWN:
         audio_driver_mixer_play_scroll_sound(which == PIX16_SFX_UP);
         break;
      case PIX16_SFX_OK:
         if (settings->bools.audio_enable_menu_ok)
            audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_OK);
         break;
      case PIX16_SFX_BACK:
         if (settings->bools.audio_enable_menu_cancel)
            audio_driver_mixer_play_menu_sound(AUDIO_MIXER_SYSTEM_SLOT_CANCEL);
         break;
   }
#else
   (void)which;
#endif
}

/* Cursor tick for a d-pad move: "up" sound for up/left */
static void pix16_sfx_move(enum menu_action action)
{
   pix16_sfx((action == MENU_ACTION_UP || action == MENU_ACTION_LEFT
            || action == MENU_ACTION_SCROLL_UP) ? PIX16_SFX_UP : PIX16_SFX_DOWN);
}

/* First letter or digit of a list entry, upper-cased ('#' if none) */
static char pix16_entry_initial(pix16_t *pix, size_t idx)
{
   const char *l;
   for (l = pix16_display_label(pix, idx); *l; l++)
   {
      unsigned char c = (unsigned char)*l;
      if (c >= 'a' && c <= 'z')
         return (char)(c - 'a' + 'A');
      if ((c >= 'A' && c <= 'Z'))
         return (char)c;
      if (c >= '0' && c <= '9')
         return '#';
   }
   return '#';
}

/* Start of the next (dir > 0) or previous (dir < 0) letter group */
static size_t pix16_letter_jump(pix16_t *pix, size_t sel, size_t n, int dir)
{
   char cur;
   size_t j;

   if (dir > 0)
   {
      cur = pix16_entry_initial(pix, sel);
      for (j = sel + 1; j < n; j++)
         if (pix16_entry_initial(pix, j) != cur)
            return j;
      return 0; /* past the last letter: back to the top */
   }

   /* Backward always goes to the first row in the group containing
    * the preceding entry, even within the current letter group. */
   if (sel == 0)
      return 0;
   j   = sel - 1;
   cur = pix16_entry_initial(pix, j);
   while (j > 0 && pix16_entry_initial(pix, j - 1) == cur)
      j--;
   return j;
}

/* Page and letter jumps in long lists. L/R page; L2/R2 (RetroArch's
 * letter scroll) and Select in a game list jump by first letter. */
static bool pix16_fast_scroll(pix16_t *pix, enum menu_action action)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = pix16_selection_buf();
   size_t sel, n, page;
   bool letters;

   if (!list || list->size == 0)
      return false;
   sel     = menu_st->selection_ptr;
   n       = list->size;
   page    = 8; /* rows visible in a list window */
   letters = (menu_st->scroll.mode == MENU_SCROLL_START_LETTER);

   switch (action)
   {
      case MENU_ACTION_SCROLL_UP:
         if (letters)
            sel = pix16_letter_jump(pix, sel, n, -1);
         else
            sel = (sel > page) ? sel - page : 0;
         break;
      case MENU_ACTION_SCROLL_DOWN:
         if (letters)
            sel = pix16_letter_jump(pix, sel, n, 1);
         else
            sel = (sel + page < n) ? sel + page : n - 1;
         break;
      case MENU_ACTION_INFO:
         /* Select: only in game lists, where Info has little to say */
         if (sel >= n || list->list[sel].type != FILE_TYPE_RPL_ENTRY)
            return false;
         sel = pix16_letter_jump(pix, sel, n, 1);
         break;
      default:
         return false;
   }

   if (sel != menu_st->selection_ptr)
      pix16_sfx_move(action == MENU_ACTION_SCROLL_UP
            ? MENU_ACTION_UP : MENU_ACTION_DOWN);
   menu_st->selection_ptr = sel;
   pix->flags            |= PIX16_FLAG_FORCE_REDRAW;
   return true;
}

static void pix16_select_entry(pix16_t *pix, size_t value)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   pix->gear_focus = pix->power_focus = pix->add_focus = pix->order_focus = pix->opt_back = false;
   menu_st->selection_ptr = value;
   menu_st->input_state.ptr = (unsigned)value;
}

/* Keep the same tile position, clamping on a short final page. */
static void pix16_grid_step(pix16_t *pix, enum menu_action action)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t per = PIX16_GRID_PER_PAGE, n, pages, page, in, target;
   if (pix->order_open || pix->arcade_open || pix->wiz.open || pix->game_menu_open)
      return;

   pix16_grid_build(pix);
   n = pix->grid_count;
   if (n > 0)
   {
      size_t pos = pix16_grid_pos(pix, menu_st->selection_ptr);
      pages = (n + per - 1) / per;
      if (pos < n && !PIX16_BAR_FOCUS(pix))
      {
         page = pos / per;
         in   = pos % per;
      }
      else
      {
         page = pix->grid_page;
         in   = 0;
      }
      if (action == MENU_ACTION_SCROLL_UP ? page > 0 : page + 1 < pages)
      {
         page   = (action == MENU_ACTION_SCROLL_UP) ? page - 1 : page + 1;
         target = page * per + in;
         if (target >= n)
            target = n - 1;
         pix16_select_entry(pix, pix->grid_map[target]);
         pix16_clear_hits(pix);
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         pix16_sfx_move(action);
      }
   }
}

static int pix16_menu_entry_action(void *userdata, struct menu_row_view *entry,
      size_t i, enum menu_action action)
{
   pix16_t *pix = (pix16_t*)userdata;

   if (pix && action != MENU_ACTION_NOOP)
   {
      pix->mouse_cursor = false;
      pix16_cancel_press(pix);
      pix16_clear_hits(pix);
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
   }

   if (pix && pix->media_active)
   {
      if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_SELECT)
      {
         pix16_media_back(pix);
         return MENU_ACTION_NOOP;
      }
      if (menu_media_controls_action(&pix->media, action, menu_driver_get_current_time()))
         return MENU_ACTION_NOOP;
      if (action == MENU_ACTION_SCROLL_HOME)
      {
         menu_media_step_viewer(&pix->media, menu_state_get_ptr(), action, false);
         return MENU_ACTION_NOOP;
      }
      if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN
            || action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         if (menu_media_step_viewer(&pix->media, menu_state_get_ptr(), action,
                  config_get_ptr()->bools.menu_navigation_wraparound_enable))
            return MENU_ACTION_NOOP;
         return generic_menu_entry_action(userdata, entry, i, action);
      }
      return MENU_ACTION_NOOP;
   }
   if (pix && !menu_media_controls_settings_active(&pix->media)
         && (action == MENU_ACTION_OK || action == MENU_ACTION_SELECT || action == MENU_ACTION_START)
         && pix16_media_open(pix)) return MENU_ACTION_NOOP;

   /* the launch swirl owns the screen until it hands over */
   if (pix && pix->swirl_active)
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);

   /* boot screen: any button moves it along */
   if (pix && pix->boot_active)
   {
      if (action != MENU_ACTION_NOOP)
         pix16_boot_press(pix);
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
   }

   /* Add to / Remove from Favorites */
   if (pix && action == MENU_ACTION_OK)
   {
      menu_rows_t *fl = pix16_selection_buf();
      size_t fs       = menu_state_get_ptr()->selection_ptr;
      if (     fl && fs < fl->size && fl->list[fs].label
            && string_is_equal(fl->list[fs].label, PIX16_FAV_LABEL))
      {
         pix16_fav_toggle(pix);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }
   }

   /* QUIT GAME? window takes every button */
   if (pix && pix->quit_confirm && pix16_quit_confirm_input(pix, action))
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);

   /* "Close Content" in RetroArch's full Quick Menu asks first too */
   if (     pix && action == MENU_ACTION_OK && pix->qm_full
         && pix16_in_quick_menu())
   {
      menu_rows_t *ql = pix16_selection_buf();
      size_t qs       = menu_state_get_ptr()->selection_ptr;
      if (     ql && qs < ql->size && ql->list[qs].label
            && string_is_equal(ql->list[qs].label, MENU_ENUM_LABEL_CLOSE_CONTENT_STR))
      {
         pix16_sfx(PIX16_SFX_OK);
         pix->quit_confirm = true;
         pix->confirm_exit = false;
         pix->quit_sel     = 1;
         pix->flags       |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }
   }

   /* in a game: the pause window takes every button */
   if (pix16_pause_active(pix) && pix16_pause_input(pix, action))
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);

   /* B at the top of RetroArch's full Quick Menu: back to the pause
    * window instead of out to the main menu */
   if (     pix && pix->qm_full && action == MENU_ACTION_CANCEL
         && pix16_in_quick_menu())
   {
      pix->qm_full = false;
      pix->flags  |= PIX16_FLAG_FORCE_REDRAW;
      pix16_sfx(PIX16_SFX_BACK);
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
   }

   /* In a game list, A plays the game straight away; Start opens
    * RetroArch's options for it (core, favourites, delete...) */
   if (pix && !pix16_in_quick_menu()
         && (action == MENU_ACTION_OK || action == MENU_ACTION_START))
   {
      menu_rows_t *list = pix16_selection_buf();
      if (     !pix->game_menu_open
            && list && i < list->size
            && list->list[i].type == FILE_TYPE_RPL_ENTRY)
      {
         if (action == MENU_ACTION_OK)
         {
            /* A: the RUN / LOAD SAVE window */
            pix16_sfx(PIX16_SFX_OK);
            pix16_game_menu_open(pix, i);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
         }
         /* Start: RetroArch's full options for the game */
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_OK);
      }
   }

   /* RUN / LOAD SAVE window */
   if (pix && pix->game_menu_open)
   {
      unsigned rows = (pix->game_menu_slot != PIX16_SLOT_NONE) ? 2 : 1;
      switch (action)
      {
         case MENU_ACTION_UP:
            if (pix->game_menu_sel > 0)
            {
               pix->game_menu_sel--;
               pix16_sfx(PIX16_SFX_UP);
            }
            break;
         case MENU_ACTION_DOWN:
            if (pix->game_menu_sel + 1 < rows)
            {
               pix->game_menu_sel++;
               pix16_sfx(PIX16_SFX_DOWN);
            }
            break;
         case MENU_ACTION_CANCEL:
            pix->game_menu_open = false;
            pix16_sfx(PIX16_SFX_BACK);
            break;
         case MENU_ACTION_OK:
         {
            size_t idx          = pix->game_menu_idx;
            pix->game_menu_open = false;
            pix->pending_slot   = (pix->game_menu_sel == 1)
                                ? pix->game_menu_slot : PIX16_SLOT_NONE;
            pix->flags         |= PIX16_FLAG_AUTO_RUN;
            pix->auto_run_depth = pix16_stack_depth() + 1;
            menu_state_get_ptr()->selection_ptr = idx;
            pix16_get_entry(pix, idx);
            return generic_menu_entry_action(userdata, &pix->entry, idx,
                  MENU_ACTION_OK);
         }
         default:
            break;
      }
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
   }

   /* Systems grid: the d-pad moves in 2D, L/R switch tabs */
   if (pix && pix16_is_grid_view())
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      size_t pos, cnt;
      bool moved = false;

      /* Add System wizard */
      if (pix->wiz.open)
      {
         if (menu_input_dialog_get_display_kb())
            return generic_menu_entry_action(userdata, entry, i, action);
         pix16_wiz_input(pix, action);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
      {
         pix16_grid_step(pix, action);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* Actions for one system */
      if (pix->order_open && pix->mg_open)
      {
         pix16_mg_input(pix, action);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* System order window */
      if (pix->order_open)
      {
         switch (action)
         {
            case MENU_ACTION_UP:
               if (pix->order_sel > 0)
               {
                  pix->order_sel--;
                  pix16_sfx(PIX16_SFX_UP);
               }
               break;
            case MENU_ACTION_DOWN:
               if ((size_t)(pix->order_sel + 1) < pix->order_n)
               {
                  pix->order_sel++;
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_LEFT:
               if (pix->order_sel > 0)
               {
                  pix16_order_move(pix, -1);
                  pix16_sfx(PIX16_SFX_UP);
               }
               break;
            case MENU_ACTION_RIGHT:
               if ((size_t)(pix->order_sel + 1) < pix->order_n)
               {
                  pix16_order_move(pix, 1);
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_OK:
            case MENU_ACTION_START:
               {
                  if (!pix16_order_commit(pix))
                  {
                     pix16_save_error("pix16_order.txt");
                     break;
                  }
                  menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
                  pix->order_open  = false;
                  pix->order_focus = false;
                  pix16_sfx(PIX16_SFX_OK);
               }
               break;
            case MENU_ACTION_INFO:   /* Select */
            case MENU_ACTION_SCAN:   /* Y / triangle */
               pix16_mg_open(pix);
               break;
            case MENU_ACTION_CANCEL:
               pix->order_open  = false;
               pix->order_focus = false;
               pix16_sfx(PIX16_SFX_BACK);
               break;
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      pix16_grid_build(pix);
      cnt = pix->grid_count;

      /* Arcade collection / PC Engine picker */
      if (pix->arcade_open)
      {
         switch (action)
         {
            case MENU_ACTION_UP:
               if (pix->arcade_sel > 0)
               {
                  pix->arcade_sel--;
                  pix16_sfx(PIX16_SFX_UP);
               }
               break;
            case MENU_ACTION_DOWN:
               if (pix->arcade_sel + 1 < pix16_picker_count(pix))
               {
                  pix->arcade_sel++;
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_CANCEL:
               pix->arcade_open = false;
               pix16_sfx(PIX16_SFX_BACK);
               break;
            case MENU_ACTION_OK:
               {
                  size_t cursor = pix16_picker_seek(pix, pix->arcade_sel);
                  size_t idx = pix16_picker_next(pix, &cursor);
                  menu_rows_t *list = pix16_selection_buf();
                  if (list && idx < list->size)
                  {
                     pix->arcade_open = false;
                     menu_st->selection_ptr = idx;
                     pix16_get_entry(pix, idx);
                     return generic_menu_entry_action(userdata, &pix->entry, idx,
                           MENU_ACTION_OK);
                  }
               }
               break;
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* On the power button */
      if (pix->power_focus)
      {
         switch (action)
         {
            case MENU_ACTION_RIGHT:
               pix->power_focus = false;
               pix16_sfx(PIX16_SFX_DOWN);
               if (pix->top_idx[0] != PIX16_TOP_NONE)
                  menu_st->selection_ptr = pix->top_idx[0];
               else if (pix->top_idx[1] != PIX16_TOP_NONE)
                  menu_st->selection_ptr = pix->top_idx[1];
               else
                  pix->add_focus = true;
               break;
            case MENU_ACTION_DOWN:
               if (cnt > 0)
               {
                  pix->power_focus       = false;
                  menu_st->selection_ptr = pix->grid_map[pix->grid_page * PIX16_GRID_PER_PAGE];
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_OK:
               pix16_sfx(PIX16_SFX_OK);
               pix->quit_confirm = true;
               pix->confirm_exit = true;
               pix->quit_sel     = 1;      /* cursor on NO */
               break;
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* On the + (Add System) button */
      if (pix->add_focus)
      {
         switch (action)
         {
            case MENU_ACTION_LEFT:
               pix->add_focus   = false;
               pix->order_focus = true;
               pix16_sfx(PIX16_SFX_UP);
               break;
            case MENU_ACTION_RIGHT:
               pix->add_focus  = false;
               pix->gear_focus = true;
               pix16_sfx(PIX16_SFX_DOWN);
               break;
            case MENU_ACTION_DOWN:
               if (cnt > 0)
               {
                  size_t d = pix->grid_page * PIX16_GRID_PER_PAGE + PIX16_GRID_COLS - 2;
                  if (d >= cnt)
                     d = cnt - 1;
                  pix->add_focus         = false;
                  menu_st->selection_ptr = pix->grid_map[d];
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_OK:
               pix16_sfx(PIX16_SFX_OK);
               pix16_wiz_open(pix);
               break;
            case MENU_ACTION_CANCEL:
               if (cnt > 1)
               {
                  pix->add_focus   = false;
                  pix->gear_focus  = false;
                  pix->power_focus = false;
                  pix16_order_fill(pix, false);
                  pix->order_sel  = 0;
                  pix->order_open = pix->order_n > 0;
                  pix16_sfx(PIX16_SFX_OK);
                  break;
               }
               return generic_menu_entry_action(userdata, entry, i, action);
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* A on a tile that has systems inside it: choose one */
      if (     action == MENU_ACTION_OK && !PIX16_BAR_FOCUS(pix)
            && !(pix16_pce_grouped(pix)
                 && pix16_canon(pix, menu_st->selection_ptr) == pix->pce_cart)
            && !(pix16_arcade_grouped(pix)
                 && pix16_canon(pix, menu_st->selection_ptr) == pix->arcade_rep)
            && pix16_has_subs(pix, pix16_canon(pix, menu_st->selection_ptr)))
      {
         pix16_picker_open(pix, false, pix16_canon(pix, menu_st->selection_ptr),
               menu_st->selection_ptr);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* A on the ARCADE tile: choose a collection */
      if (     action == MENU_ACTION_OK && !PIX16_BAR_FOCUS(pix)
            && pix16_arcade_grouped(pix)
            && pix16_canon(pix, menu_st->selection_ptr) == pix->arcade_rep)
      {
         pix16_picker_open(pix, false, PIX16_TOP_NONE,
               menu_st->selection_ptr);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* A on the PC Engine tile: CARTRIDGE or CD-ROM? */
      if (     action == MENU_ACTION_OK && !PIX16_BAR_FOCUS(pix)
            && pix16_pce_grouped(pix)
            && pix16_canon(pix, menu_st->selection_ptr) == pix->pce_cart)
      {
         pix16_picker_open(pix, true, PIX16_TOP_NONE,
               menu_st->selection_ptr);
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* On the options gear */
      if (pix->order_focus)
      {
         switch (action)
         {
            case MENU_ACTION_LEFT:
               pix->order_focus = false;
               pix16_sfx(PIX16_SFX_UP);
               if (pix->top_idx[1] != PIX16_TOP_NONE)
                  menu_st->selection_ptr = pix->top_idx[1];
               else if (pix->top_idx[0] != PIX16_TOP_NONE)
                  menu_st->selection_ptr = pix->top_idx[0];
               else
                  pix->power_focus = true;
               break;
            case MENU_ACTION_RIGHT:
               pix->order_focus = false;
               pix->add_focus   = true;
               pix16_sfx(PIX16_SFX_DOWN);
               break;
            case MENU_ACTION_DOWN:
               if (cnt > 0)
               {
                  size_t d = pix->grid_page * PIX16_GRID_PER_PAGE + PIX16_GRID_COLS - 2;
                  if (d >= cnt)
                     d = cnt - 1;
                  pix->order_focus       = false;
                  menu_st->selection_ptr = pix->grid_map[d];
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_OK:
            case MENU_ACTION_START:
               if (cnt > 1)
               {
                  pix->order_focus = true;
                  pix16_order_fill(pix, false);
                  pix->order_sel  = 0;
                  pix->order_open = pix->order_n > 0;
                  pix16_sfx(PIX16_SFX_OK);
               }
               break;
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }
      if (pix->gear_focus)
      {
         switch (action)
         {
            case MENU_ACTION_LEFT:
               pix->gear_focus = false;
               pix->add_focus  = true;
               pix16_sfx(PIX16_SFX_UP);
               break;
            case MENU_ACTION_DOWN:
               if (cnt > 0)
               {
                  size_t d = pix->grid_page * PIX16_GRID_PER_PAGE + PIX16_GRID_COLS - 1;
                  if (d >= cnt)
                     d = cnt - 1;
                  pix->gear_focus        = false;
                  menu_st->selection_ptr = pix->grid_map[d];
                  pix16_sfx(PIX16_SFX_DOWN);
               }
               break;
            case MENU_ACTION_OK:
               pix->gear_focus = false;
               pix->from_gear  = true;
               pix16_sfx(PIX16_SFX_OK);
               pix16_switch_tab(PIX16_TAB_SETUP);
               break;
            case MENU_ACTION_CANCEL:
               return generic_menu_entry_action(userdata, entry, i, action);
            default:
               break;
         }
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      /* On the HISTORY / FAVORITES buttons */
      if (     (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT
             || action == MENU_ACTION_UP   || action == MENU_ACTION_DOWN)
            && pix16_top_focus(pix, menu_st->selection_ptr) >= 0)
      {
         int f     = pix16_top_focus(pix, menu_st->selection_ptr);
         int other = 1 - f;
         if (     action == MENU_ACTION_LEFT
               && (f == 0 || pix->top_idx[0] == PIX16_TOP_NONE))
         {
            pix->power_focus = true;   /* on to the power button */
            moved            = true;
         }
         else if (action == MENU_ACTION_RIGHT
               && (f == 1 || pix->top_idx[1] == PIX16_TOP_NONE))
         {
            pix->order_focus = true;  /* on to the arrange button */
            moved           = true;
         }
         else if ((action == MENU_ACTION_RIGHT && f == 0)
               || (action == MENU_ACTION_LEFT  && f == 1))
         {
            if (pix->top_idx[other] != PIX16_TOP_NONE)
            {
               menu_st->selection_ptr = pix->top_idx[other];
               moved = true;
            }
         }
         else if (action == MENU_ACTION_DOWN && cnt > 0)
         {
            /* into the grid, on the page that was showing */
            size_t d = pix->grid_page * PIX16_GRID_PER_PAGE
                     + (f == 1 ? PIX16_GRID_COLS / 2 : 0);
            if (d >= cnt)
               d = cnt - 1;
            menu_st->selection_ptr = pix->grid_map[d];
            moved = true;
         }
         if (moved)
         {
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            pix16_sfx_move(action);
         }
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }

      if (     cnt > 0
            && (   action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT
                || action == MENU_ACTION_UP   || action == MENU_ACTION_DOWN))
      {
         size_t per   = PIX16_GRID_PER_PAGE;
         size_t page, in, col, row, pages;
         pos   = pix16_grid_pos(pix, menu_st->selection_ptr);
         if (pos == cnt)
            pos = 0;
         page  = pos / per;
         in    = pos % per;
         col   = in % PIX16_GRID_COLS;
         row   = in / PIX16_GRID_COLS;
         pages = (cnt + per - 1) / per;

         switch (action)
         {
            case MENU_ACTION_LEFT:
               if (col > 0)
               {
                  pos--;
                  moved = true;
               }
               else if (page > 0)
               {
                  /* previous page, same row, right-hand column */
                  pos   = (page - 1) * per + row * PIX16_GRID_COLS
                        + PIX16_GRID_COLS - 1;
                  moved = true;
               }
               break;
            case MENU_ACTION_RIGHT:
               if (col + 1 < pix16_grid_row_count(page, row, cnt)
                     && pos + 1 < cnt)
               {
                  pos++;
                  moved = true;
               }
               else if (page + 1 < pages)
               {
                  /* next page, same row, left-hand column (or its last
                   * tile when that page is short) */
                  pos   = (page + 1) * per + row * PIX16_GRID_COLS;
                  if (pos >= cnt)
                     pos = cnt - 1;
                  moved = true;
               }
               break;
            case MENU_ACTION_UP:
               if (row > 0)
               {
                  size_t n = pix16_grid_row_count(page, row - 1, cnt);
                  if (n)
                  {
                     pos = page * per + (row - 1) * PIX16_GRID_COLS
                         + pix16_grid_col_for(row - 1, n, in, row);
                     moved = true;
                  }
               }
               else
               {
                  /* right-hand column: up to the gear */
                  int want = (col < (size_t)PIX16_GRID_COLS / 2) ? 0 : 1;
                  if (col == (size_t)PIX16_GRID_COLS - 1)
                  {
                     pix16_sfx(PIX16_SFX_UP);
                     pix->gear_focus = true;
                     if (pix->top_idx[1] != PIX16_TOP_NONE)
                        menu_st->selection_ptr = pix->top_idx[1];
                     else if (pix->top_idx[0] != PIX16_TOP_NONE)
                        menu_st->selection_ptr = pix->top_idx[0];
                     pix->flags |= PIX16_FLAG_FORCE_REDRAW;
                     return generic_menu_entry_action(userdata, entry, i,
                           MENU_ACTION_NOOP);
                  }
                  /* up to HISTORY (left half) or FAVORITES (right half) */
                  if (pix->top_idx[want] == PIX16_TOP_NONE)
                     want = 1 - want;
                  if (pix->top_idx[want] != PIX16_TOP_NONE)
                  {
                     pix16_sfx(PIX16_SFX_UP);
                     menu_st->selection_ptr = pix->top_idx[want];
                     pix->flags            |= PIX16_FLAG_FORCE_REDRAW;
                     return generic_menu_entry_action(userdata, entry, i,
                           MENU_ACTION_NOOP);
                  }
               }
               break;
            case MENU_ACTION_DOWN:
               if (row + 1 < (size_t)PIX16_GRID_ROWS)
               {
                  size_t n = pix16_grid_row_count(page, row + 1, cnt);
                  if (n)
                  {
                     pos = page * per + (row + 1) * PIX16_GRID_COLS
                         + pix16_grid_col_for(row + 1, n, in, row);
                     moved = true;
                  }
               }
               break;
            default:
               break;
         }

         if (moved)
         {
            menu_st->selection_ptr = pix->grid_map[pos];
            pix->flags            |= PIX16_FLAG_FORCE_REDRAW;
            pix16_sfx_move(action);
         }
         return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
      }
   }

   /* B at the top of MAIN / SETUP / NET goes back to the systems page */
   if (     pix && action == MENU_ACTION_CANCEL
         && pix16_stack_depth() == 1
         && !pix16_in_quick_menu()
         && pix16_root_tab() != PIX16_TAB_LISTS)
   {
      pix16_sfx(PIX16_SFX_BACK);
      pix->opt_back = false;
      pix16_switch_tab(PIX16_TAB_LISTS);
      pix->flags |= pix->from_gear ? PIX16_FLAG_RETURN_GEAR
                                   : PIX16_FLAG_SELECT_SYSTEM;
      pix->from_gear = false;
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
   }

   /* Inside lists: L/R page, Select jumps to the next letter */
   if (     pix
         && (pix16_stack_depth() > 1 || pix16_in_quick_menu())
         && (   action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN
             || action == MENU_ACTION_INFO)
         && pix16_fast_scroll(pix, action))
      return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);

   /* Options screen (MAIN / SETUP / NET): the top bar */
   if (     pix && pix16_stack_depth() == 1
         && !pix16_in_quick_menu()
         && pix16_root_tab() != PIX16_TAB_LISTS)
   {
      int order[PIX16_TAB_COUNT];
      int n   = pix16_opt_tabs(order);
      int pos = pix16_opt_pos(pix16_root_tab());

      switch (action)
      {
         case MENU_ACTION_SCROLL_UP:     /* L / R: the option tabs only */
         case MENU_ACTION_SCROLL_DOWN:
            pos = (action == MENU_ACTION_SCROLL_UP) ? (pos + n - 1) % n : (pos + 1) % n;
            pix->opt_back = false;
            pix16_switch_tab(order[pos]);
            pix16_sfx_move(action);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
         case MENU_ACTION_LEFT:
            if (pix->opt_back)
               pix->opt_back = false;          /* back onto the last tab */
            else if (pos > 0)
               pix16_switch_tab(order[pos - 1]);
            else
               return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
            pix16_sfx(PIX16_SFX_UP);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
         case MENU_ACTION_RIGHT:
            if (pix->opt_back)
               return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
            if (pos + 1 < n)
               pix16_switch_tab(order[pos + 1]);
            else
               pix->opt_back = true;           /* onto BACK */
            pix16_sfx(PIX16_SFX_DOWN);
            pix->flags |= PIX16_FLAG_FORCE_REDRAW;
            return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
         case MENU_ACTION_UP:
         case MENU_ACTION_DOWN:
            if (pix->opt_back)
            {
               pix->opt_back = false;          /* back into the list */
               pix->flags   |= PIX16_FLAG_FORCE_REDRAW;
               return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
            }
            break;
         case MENU_ACTION_OK:
            if (pix->opt_back)
            {
               pix16_sfx(PIX16_SFX_BACK);
               pix->opt_back = false;
               pix16_switch_tab(PIX16_TAB_LISTS);
               pix->flags |= pix->from_gear ? PIX16_FLAG_RETURN_GEAR
                                            : PIX16_FLAG_SELECT_SYSTEM;
               pix->from_gear = false;
               return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
            }
            break;
         default:
            if (pix->opt_back)   /* nothing else acts on the BACK button */
               return generic_menu_entry_action(userdata, entry, i, MENU_ACTION_NOOP);
            break;
      }
   }

   return generic_menu_entry_action(userdata, entry, i, action);
}

/* Pointer focus shares the selections used by the D-pad actions. */
static void pix16_pointer_focus(pix16_t *pix, const pix16_hit_t *hit)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t value = hit->value;
   switch (hit->kind)
   {
      case PIX16_HIT_ENTRY:
         if (!pix16_selection_buf() || value >= pix16_selection_buf()->size) return;
         pix16_select_entry(pix, value);
         break;
      case PIX16_HIT_GEAR: case PIX16_HIT_POWER: case PIX16_HIT_ADD: case PIX16_HIT_ORDER:
         pix->gear_focus = hit->kind == PIX16_HIT_GEAR;
         pix->power_focus = hit->kind == PIX16_HIT_POWER;
         pix->add_focus = hit->kind == PIX16_HIT_ADD;
         pix->order_focus = hit->kind == PIX16_HIT_ORDER;
         break;
      case PIX16_HIT_BACK: pix->opt_back = true; break;
      case PIX16_HIT_ARCADE: pix->arcade_sel = value; break;
      case PIX16_HIT_MANAGE: pix->mg_sel = (int)value; break;
      case PIX16_HIT_ORDER_ROW: pix->order_sel = (int)value; break;
      case PIX16_HIT_WIZARD: pix->wiz.sel = value; break;
      case PIX16_HIT_GAME: pix->game_menu_sel = (unsigned)value; break;
      case PIX16_HIT_QUIT: pix->quit_sel = (unsigned)value; break;
      case PIX16_HIT_PAUSE: pix->qm_sel = (unsigned)value; break;
      case PIX16_HIT_OSK: menu_st->osk_ptr = (int)value; break;
      default: break;
   }
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static void pix16_scroll_drag_to(pix16_t *pix, int y)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list = pix16_selection_buf();
   int travel = pix->scroll_track - pix->scroll_thumb_h;
   int at = y - pix->scroll_top - pix->scroll_grab;
   size_t begin;
   bool valid;
   switch (pix->scroll_target)
   {
      case PIX16_HIT_WIZARD:
         valid = pix->wiz.open && pix->wiz.rows && pix->wiz.rows_size.count == pix->scroll_count;
         break;
      case PIX16_HIT_ARCADE:
         valid = pix->arcade_open && list && pix16_picker_count(pix) == pix->scroll_count;
         break;
      case PIX16_HIT_MANAGE:
         valid = pix->order_open && pix->mg_open && pix->mg_pick
               && pix16_mg_pick_count(pix) == pix->scroll_count;
         break;
      case PIX16_HIT_ORDER_ROW:
         valid = pix->order_open && !pix->mg_open && pix->order_n == pix->scroll_count;
         break;
      default:
         valid = !pix->order_open && !pix->arcade_open && !pix->wiz.open
               && list && list->size == pix->scroll_count;
         break;
   }
   /* A redraw may have replaced the track and its live row count
    * since the press, even at the same stack depth. */
   if (!valid || travel <= 0 || pix->track_kind != pix->scroll_target
         || pix->scroll_count != pix->scroll_origin_count
         || pix16_stack_depth() != pix->scroll_depth
         || MENU_ENTRIES_NEEDS_REFRESH(menu_st))
   {
      pix16_cancel_press(pix);
      return;
   }
   /* Several rows can share a thumb pixel. Preserve the exact row on
    * grab, but never carry its rounding error to the track endpoints. */
   if (pix->scroll_pan)
   {
      /* Use the original touch, not accumulated frame deltas, so
       * reversing the gesture restores the original viewport. */
      int row_h = pix->scroll_track / (int)pix->scroll_rows;
      int64_t first = (int64_t)pix->scroll_origin
            + (pix->scroll_origin_y - y) / row_h;
      begin = first < 0 ? 0 : (size_t)first;
      if (begin > pix->scroll_count - pix->scroll_rows)
         begin = pix->scroll_count - pix->scroll_rows;
   }
   else if (pix->scroll_origin_y >= 0 && y == pix->scroll_origin_y)
      begin = pix->scroll_origin;
   else if (at <= 0)
      begin = 0;
   else
      begin = pix16_scroll_scale(at, travel, pix->scroll_count - pix->scroll_rows,
            pix->scroll_count - pix->scroll_rows > (size_t)travel);
   if (pix->scroll_target == PIX16_HIT_WIZARD)
   {
      pix->wiz.top = begin;
      pix->wiz.sel = begin + pix->scroll_offset;
      pix16_wiz_fix_sel(pix);
   }
   else if (pix->scroll_target == PIX16_HIT_ARCADE)
   {
      pix->arcade_begin = begin;
      pix->arcade_sel = begin + pix->scroll_offset;
   }
   else if (pix->scroll_target == PIX16_HIT_MANAGE)
   {
      pix->mg_begin = begin;
      pix->mg_sel = (int)(begin + pix->scroll_offset);
   }
   else if (pix->scroll_target == PIX16_HIT_ORDER_ROW)
   {
      pix->order_begin = begin;
      pix->order_sel = pix16_order_visible(pix->scroll_origin + pix->scroll_offset,
            begin, pix->scroll_rows);
   }
   else
   {
      menu_st->entries.begin = begin;
      menu_st->selection_ptr = begin + pix->scroll_offset;
      menu_st->input_state.ptr = (unsigned)menu_st->selection_ptr;
      pix->opt_back = false;
   }
   pix->hit_count = 0;
   pix->flags |= PIX16_FLAG_FORCE_REDRAW;
}

static void pix16_pointer_update(pix16_t *pix)
{
   menu_input_pointer_t pointer;
   const pix16_hit_t *hit;
   bool moved;
   bool keyboard = (menu_state_get_ptr()->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY) != 0;
   bool message = !string_is_empty(pix->msg);
   menu_input_get_pointer_state(&pointer);
   moved = pointer.pos != pix->pointer_pos || pointer.type != pix->pointer_type;
   pix->pointer_pos = pointer.pos;
   pix->pointer_type = pointer.type;
   pix->pointer_x = VIDEO_POS_X(pointer.pos) + pix->view_x;
   pix->pointer_y = VIDEO_POS_Y(pointer.pos) + pix->view_y;
   if (pointer.type == MENU_POINTER_DISABLED || (pointer.flags & MENU_INP_PTR_FLG_RESET))
      pix->mouse_cursor = false;
   else if (pointer.type == MENU_POINTER_MOUSE && (moved || (pointer.flags & MENU_INP_PTR_FLG_PRESSED)))
      pix->mouse_cursor = true;
   else if (pointer.type == MENU_POINTER_TOUCHSCREEN)
      pix->mouse_cursor = false;
   if (menu_grid_captures_pointer())
   {
      pix16_cancel_press(pix);
      if (moved)
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return;
   }
   /* Overlays replace the list hit map later in this frame. Stop any
    * underlying drag before applying this frame's pointer position. */
   if (keyboard || message || pointer.type == MENU_POINTER_DISABLED
         || (pix->press_active && pointer.type != pix->press_type)
         || (pointer.flags & MENU_INP_PTR_FLG_RESET)
         || !(pointer.flags & MENU_INP_PTR_FLG_PRESSED))
   {
      pix16_cancel_press(pix);
   }
   else if (pix->scroll_pan && (pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      pix->scroll_drag = pix->scroll_swallow = true;
   if (pix->scroll_drag)
   {
      pix16_scroll_drag_to(pix, pix->pointer_y);
      return;
   }
   if ((pix->press_active || pix->scroll_swallow)
         && (pointer.flags & MENU_INP_PTR_FLG_PRESSED))
   {
      if (moved && pix->mouse_cursor)
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      return;
   }
   if (moved || (pointer.flags & MENU_INP_PTR_FLG_PRESSED))
   {
      pix->flags |= PIX16_FLAG_FORCE_REDRAW;
      if (!message && !(pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
            && (pix->mouse_cursor || (pointer.flags & MENU_INP_PTR_FLG_PRESSED))
            && (hit = pix16_hit_at(pix, pix->pointer_x, pix->pointer_y))
            /* System Order acts on the selected row from the footer.
             * Crossing other rows to get there must not change it.
             * Select on mouse press or touch tap. */
            && hit->kind != PIX16_HIT_ORDER_ROW
            && (!keyboard || hit->kind == PIX16_HIT_OSK))
         pix16_pointer_focus(pix, hit);
   }
}

static int pix16_osk_ptr_at_pos(void *data, int x, int y, unsigned dims)
{
   pix16_t *pix = (pix16_t*)data;
   const pix16_hit_t *hit;
   if (!pix || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)) return -1;
   hit = pix16_hit_at(pix, x * pix->view_w / VIDEO_SCALE_W(dims) + pix->view_x,
         y * pix->view_h / VIDEO_SCALE_H(dims) + pix->view_y);
   return hit && hit->kind == PIX16_HIT_OSK ? (int)hit->value : -1;
}

static int pix16_pointer_down(void *data, unsigned x, unsigned y,
      unsigned ptr, menu_file_list_cbs_t *cbs, struct menu_row_view *entry, unsigned action)
{
   pix16_t *pix = (pix16_t*)data;
   const pix16_hit_t *hit;
   (void)ptr; (void)cbs; (void)entry; (void)action;
   if (pix && !pix->media_active)
   {
      pix->scroll_drag = pix->scroll_pan = pix->scroll_swallow = false;
      hit = pix16_hit_at(pix, (int)x + pix->view_x, (int)y + pix->view_y);
      /* The next frame rebuilds hits, so remember identity, not a pointer. */
      pix->press_active = true;
#ifdef RARCH_MOBILE
      pix->press_dims = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
#endif
      pix->press_type = menu_state_get_ptr()->input_state.pointer.type;
      pix->press_kind = hit ? hit->kind : PIX16_HIT_NONE;
      pix->press_value = hit ? hit->value : 0;
      if (hit && hit->kind != PIX16_HIT_SCROLL)
      {
         pix->scroll_pan = pix->press_type == MENU_POINTER_TOUCHSCREEN
               && pix->track_kind == hit->kind;
         /* A pan must start with the existing selection offset.
          * A tap focuses the touched row on release. */
         if (!pix->scroll_pan)
            pix16_pointer_focus(pix, hit);
      }
      if (hit && (hit->kind == PIX16_HIT_SCROLL || pix->scroll_pan))
      {
         size_t begin, selection;
         int py = (int)y + pix->view_y;
         bool grabbed = py >= pix->scroll_thumb_y
               && py < pix->scroll_thumb_y + pix->scroll_thumb_h;
         pix->scroll_target = pix->scroll_pan ? hit->kind : (enum pix16_hit_kind)hit->value;
         if (pix->scroll_target == PIX16_HIT_WIZARD)
         {
            begin = pix->wiz.top;
            selection = pix->wiz.sel;
         }
         else if (pix->scroll_target == PIX16_HIT_ARCADE)
         {
            begin = pix->arcade_begin;
            selection = pix->arcade_sel;
         }
         else if (pix->scroll_target == PIX16_HIT_MANAGE)
         {
            begin = pix->mg_begin;
            selection = (size_t)pix->mg_sel;
         }
         else if (pix->scroll_target == PIX16_HIT_ORDER_ROW)
         {
            begin = pix->order_begin;
            selection = (size_t)pix->order_sel;
         }
         else
         {
            begin = menu_state_get_ptr()->entries.begin;
            selection = menu_state_get_ptr()->selection_ptr;
         }
         pix->scroll_origin = begin;
         pix->scroll_origin_count = pix->scroll_count;
         pix->scroll_origin_y = (pix->scroll_pan || grabbed) ? py : -1;
         pix->scroll_depth = pix16_stack_depth();
         pix->scroll_offset = selection - begin;
         if (pix->scroll_offset >= pix->scroll_rows) pix->scroll_offset = 0;
         if (!pix->scroll_pan)
         {
            pix->scroll_drag = pix->scroll_swallow = true;
            if (grabbed)
               pix->scroll_grab = py - pix->scroll_thumb_y;
            else
            {
               /* A track press centres the thumb unless an endpoint
                * clips it. Grab where the pointer actually landed. */
               int top = py - pix->scroll_thumb_h / 2;
               int last = pix->scroll_top + pix->scroll_track - pix->scroll_thumb_h;
               if (top < pix->scroll_top)
                  top = pix->scroll_top;
               else if (top > last)
                  top = last;
               pix->scroll_grab = py - top;
            }
            pix16_scroll_drag_to(pix, py);
         }
      }
   }
   return 0;
}

static int pix16_pointer_up(void *data, unsigned x, unsigned y, unsigned ptr,
      enum menu_input_pointer_gesture gesture,
      menu_file_list_cbs_t *cbs, struct menu_row_view *entry, unsigned action)
{
   pix16_t *pix = (pix16_t*)data;
   const pix16_rect_t *r;
   const pix16_hit_t *hit;
   bool pressed = pix && pix->press_active;

   /* Input dispatch precedes layout. A release can arrive after rotation
    * but before the next render has invalidated the old hit map. */
   if (pressed && (pix->press_type != menu_state_get_ptr()->input_state.pointer.type
#ifdef RARCH_MOBILE
         || pix->press_dims != video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU)
#endif
         ))
   {
      pix16_cancel_press(pix);
      pix->scroll_swallow = false;
      return 0;
   }

   /* The shared driver supplies the last held position for drags, even
    * when the final movement never reached pix16_pointer_update. */
   if (pressed && !pix->media_active && (pix->scroll_drag || pix->scroll_pan))
   {
      const menu_input_pointer_t *pointer = &menu_state_get_ptr()->input_state.pointer;
      if ((pointer->flags & MENU_INP_PTR_FLG_DRAGGED)
            && !(pointer->flags & MENU_INP_PTR_FLG_RESET)
            && pointer->type != MENU_POINTER_DISABLED)
      {
         pix16_scroll_drag_to(pix, (int)y + pix->view_y);
         pix->scroll_swallow = true;
      }
   }
   if (pix)
      pix->press_active = pix->scroll_pan = false;
   (void)ptr;
   (void)cbs;
   (void)entry;
   (void)action;

   if (pix && pix->media_active)
   {
      unsigned dims = pix->media_dims;
      if (menu_media_controls_release(&pix->media,
               x * VIDEO_SCALE_W(dims) / PIX16_FB_WIDTH,
               y * VIDEO_SCALE_H(dims) / PIX16_FB_HEIGHT, menu_driver_get_current_time()))
         return 0;
      return -1;
   }
   if (!pix) return -1;
   if (pix->scroll_swallow)
   {
      pix->scroll_drag = pix->scroll_swallow = false;
      return 0;
   }
   if (pix->boot_active)
   {
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
         pix16_boot_press(pix);
      return 0;
   }
   if (pressed && pix->press_kind == PIX16_HIT_ENTRY
         && (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT || gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT)
         && menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && !MENU_ENTRIES_NEEDS_REFRESH(menu_state_get_ptr())
         && pix16_is_grid_view() && menu_state_get_ptr()->selection_ptr == pix->press_value
         && pix16_grid_pos(pix, pix->press_value) < pix->grid_count)
   {
      pix16_grid_step(pix, gesture == MENU_INPUT_GESTURE_SWIPE_LEFT
            ? MENU_ACTION_SCROLL_DOWN : MENU_ACTION_SCROLL_UP);
      return 0;
   }
   hit = pix16_hit_at(pix, (int)x + pix->view_x, (int)y + pix->view_y);
   if (pressed && (hit ? hit->kind != pix->press_kind || hit->value != pix->press_value
                       : pix->press_kind != PIX16_HIT_NONE))
      return 0;
   if (!pix->empty_show || hit)
   {
      enum menu_action command = MENU_ACTION_OK;
      bool mouse = pix->pointer_type == MENU_POINTER_MOUSE;
      if (MENU_ENTRIES_NEEDS_REFRESH(menu_state_get_ptr())
            || !hit || (gesture != MENU_INPUT_GESTURE_TAP && gesture != MENU_INPUT_GESTURE_SHORT_PRESS)) return 0;
      if (hit->kind == PIX16_HIT_SCROLL) return 0;
      pix16_pointer_focus(pix, hit);
      /* Picking a system must not also invoke Save. */
      if (hit->kind == PIX16_HIT_ORDER_ROW)
         return 0;
      if (hit->kind == PIX16_HIT_PAGE)
      {
         if (!pix16_selection_buf() || hit->value >= pix16_selection_buf()->size)
            return 0;
         pix16_select_entry(pix, hit->value);
         pix16_clear_hits(pix);
         pix->flags |= PIX16_FLAG_FORCE_REDRAW;
         return 0;
      }
      if (hit->kind == PIX16_HIT_TAB)
      {
         pix->opt_back = false;
         pix16_switch_tab((int)hit->value);
         pix16_clear_hits(pix);
         return 0;
      }
      if (hit->kind == PIX16_HIT_ACTION) command = (enum menu_action)hit->value;
      /* OK callbacks consume the path and label, as D-pad activation
       * does. A display-only entry leaves both disabled and can pass
       * a null playlist path to the display-list builder. */
      pix16_get_entry(pix, menu_state_get_ptr()->selection_ptr);
      pix16_menu_entry_action(pix, &pix->entry, menu_state_get_ptr()->selection_ptr, command);
      pix->mouse_cursor = mouse;
      return 0;
   }
   if (     gesture != MENU_INPUT_GESTURE_TAP
         && gesture != MENU_INPUT_GESTURE_SHORT_PRESS)
      return -1;

   r = &pix->empty_rect;
   if (     (int)x < r->x || (int)x >= r->x + r->w
         || (int)y < r->y || (int)y >= r->y + r->h)
      return -1;

   pix16_wiz_open(pix);
   pix->add_focus = true;
   pix->flags    |= PIX16_FLAG_FORCE_REDRAW;
   return 0;
}

menu_ctx_driver_t menu_ctx_pix16 = {   pix16_set_texture,
   pix16_render_messagebox,
   pix16_render,
   pix16_frame,
   pix16_init,
   pix16_free,
   pix16_context_reset,
   pix16_context_destroy,
   pix16_populate_entries,
   pix16_toggle,
   pix16_navigation_clear,
   NULL,                               /* navigation_decrement */
   NULL,                               /* navigation_increment */
   pix16_navigation_set,
   NULL,                               /* navigation_set_last */
   NULL,                               /* navigation_descend_alphabet */
   NULL,                               /* navigation_ascend_alphabet */
   NULL,                               /* lists_init */
   NULL,                               /* list_insert */
   NULL,                               /* list_prepend */
   NULL,                               /* list_free */
   NULL,                               /* list_clear */
   NULL,                               /* list_cache */
   NULL,                               /* list_push */
   NULL,                               /* list_get_selection */
   NULL,                               /* list_get_size */
   NULL,                               /* list_get_entry */
   NULL,                               /* list_set_selection */
   NULL,                               /* bind_init */
   NULL,                               /* load_image */
   "pix16",
   pix16_environ,                      /* environ_cb */
   NULL,                               /* update_thumbnail_path */
   NULL,                               /* update_thumbnail_image */
   NULL,                               /* refresh_thumbnail_image */
   NULL,                               /* set_thumbnail_content */
   pix16_osk_ptr_at_pos,                /* osk_ptr_at_pos */
   NULL,                               /* osk_pointer_over_textbox */
   NULL,                               /* update_savestate_thumbnail_path */
   NULL,                               /* update_savestate_thumbnail_image */
   pix16_pointer_down,                  /* pointer_down */
   pix16_pointer_up,                   /* pointer_up */
   pix16_menu_entry_action,
   pix16_media_wheel                    /* wheel_scroll */
};
