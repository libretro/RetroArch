/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __VIDEO_SCREEN_PREFS_H
#define __VIDEO_SCREEN_PREFS_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <libretro.h>

#include "video_defines.h"
#include "video_views.h"
#include "video_windows.h"

RETRO_BEGIN_DECLS

/* The per-screen settings, one bit each in a store's set[] */
enum video_screen_pref
{
   VIDEO_SCREEN_PREF_DISPLAY = 0,
   VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN,
   VIDEO_SCREEN_PREF_WINDOW_X,
   VIDEO_SCREEN_PREF_WINDOW_Y,
   VIDEO_SCREEN_PREF_WINDOW_WIDTH,
   VIDEO_SCREEN_PREF_WINDOW_HEIGHT,
   VIDEO_SCREEN_PREF_WINDOW_POS_SET,
   VIDEO_SCREEN_PREF_XR_X,
   VIDEO_SCREEN_PREF_XR_Y,
   VIDEO_SCREEN_PREF_XR_Z,
   VIDEO_SCREEN_PREF_XR_YAW,
   VIDEO_SCREEN_PREF_XR_PITCH,
   VIDEO_SCREEN_PREF_XR_ROLL,
   VIDEO_SCREEN_PREF_XR_SCALE,
   VIDEO_SCREEN_PREF_XR_VISIBLE,
   VIDEO_SCREEN_PREF_CORNER,
   VIDEO_SCREEN_PREF_SIZE,
   VIDEO_SCREEN_PREF_OPACITY,
   VIDEO_SCREEN_PREF_SHADER,
   VIDEO_SCREEN_PREF_FILTER,
   VIDEO_SCREEN_PREF_INTEGER,
   VIDEO_SCREEN_PREF_COUNT
};

enum video_screen_shader
{
   VIDEO_SCREEN_SHADER_GAME = 0,
   VIDEO_SCREEN_SHADER_NONE,
   VIDEO_SCREEN_SHADER_FILE   /* the path in video_screen_shaders_t */
};

/* Auto is never stored: setting it clears the entry */
enum video_screen_filter
{
   VIDEO_SCREEN_FILTER_AUTO = 0,
   VIDEO_SCREEN_FILTER_SMOOTH,
   VIDEO_SCREEN_FILTER_SHARP
};

enum video_screen_integer
{
   VIDEO_SCREEN_INTEGER_AUTO = 0,
   VIDEO_SCREEN_INTEGER_ON,
   VIDEO_SCREEN_INTEGER_OFF
};

#define VIDEO_SCREEN_PREF_BIT(p)   (1u << (p))
/* The bits of XR_X to XR_SCALE */
#define VIDEO_SCREEN_PREF_XR_PLACE \
   (  VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_SCALE + 1) \
    - VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_X))
#define VIDEO_SCREEN_PREF_XR_ALL \
   (  VIDEO_SCREEN_PREF_XR_PLACE \
    | VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_XR_VISIBLE))

#define VIDEO_SCREEN_SIZE_DEFAULT    25
#define VIDEO_SCREEN_OPACITY_DEFAULT 100

/* The layout settings, one bit each in a layout's set */
enum video_layout_pref
{
   VIDEO_LAYOUT_PREF_LAYOUT = 0,
   VIDEO_LAYOUT_PREF_SWAP,
   VIDEO_LAYOUT_PREF_RATIO,
   VIDEO_LAYOUT_PREF_GAP,
   VIDEO_LAYOUT_PREF_SMALL_POSITION,
   VIDEO_LAYOUT_PREF_SMALL_SIZE,
   VIDEO_LAYOUT_PREF_ROTATION,
   VIDEO_LAYOUT_PREF_COUNT
};

#define VIDEO_LAYOUT_PREF_BIT(p)     (1u << (p))
/* What a display's own layout has: Swap is the default's alone */
#define VIDEO_LAYOUT_DISPLAY_PREFS \
   (  (VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1) \
    & ~VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_SWAP))

#define VIDEO_SCREEN_RATIO_MIN       1.5f
#define VIDEO_SCREEN_RATIO_MAX       5.0f
#define VIDEO_SCREEN_RATIO_DEFAULT   2.0f
#define VIDEO_SMALL_SIZE_MIN         50
#define VIDEO_SMALL_SIZE_MAX         100

/* One display's own layout */
typedef struct video_layout_display
{
   video_layout_values_t values;                /* swap unused */
   unsigned set;                                /* VIDEO_LAYOUT_PREF_BIT()s */
   char name[VIDEO_WINDOW_DISPLAY_NAME_SIZE];   /* its display's key; "" free */
} video_layout_display_t;

typedef struct video_layout_set
{
   video_layout_display_t display[VIDEO_LAYOUT_DISPLAYS_MAX];
   video_layout_values_t values;                /* the default */
   unsigned set;
   bool dirty;                                  /* since loaded or saved */
} video_layout_set_t;

/* One screen's per-screen settings, in the forms settings_t keeps */
typedef struct video_screen_values
{
   unsigned window_pos;    /* VIDEO_POS_PACK */
   unsigned window_dims;   /* VIDEO_SCALE_PACK; 0 automatic */
   unsigned corner;        /* 0 Default, else RETRO_VIDEO_SCREEN_ANCHOR_ 1-8 */
   unsigned size;          /* percent of the base's shown height; 0 Default */
   unsigned opacity;       /* percent; 0 Default */
   video_screen_xr_t xr;   /* headset placement and visible */
   char display[VIDEO_WINDOW_DISPLAY_NAME_SIZE]; /* "" Auto, "off", "main", a key */
   bool window_fullscreen;
   bool window_pos_set;
   unsigned char shader;   /* VIDEO_SCREEN_SHADER_ */
   unsigned char filter;   /* VIDEO_SCREEN_FILTER_; resolved: never AUTO */
   unsigned char integer;  /* VIDEO_SCREEN_INTEGER_; resolved: never AUTO */
} video_screen_values_t;

/* The running core's choices: only what the user set */
typedef struct video_screen_prefs
{
   video_screen_values_t values[RETRO_VIDEO_VIEWS_MAX];
   unsigned set[RETRO_VIDEO_VIEWS_MAX];  /* VIDEO_SCREEN_PREF_BIT()s */
   video_layout_set_t layouts;           /* with a dirty of its own */
   video_layout_set_t game;              /* the game's own, instead of them */
   unsigned layouts_gen;                 /* new value on each change to layouts,
                                          * or to which set is in use */
   char library_name[NAME_MAX_LENGTH];   /* the core loaded, whose file it is */
   char game_name[NAME_MAX_LENGTH];      /* "" without content; kept, as the
                                          * path goes before the core does */
   bool core_loaded;  /* a core, not the dummy, is loaded: the store is its */
   bool in_use;       /* it uses views: it sent a map since loading, or had a
                       * file with a screen's key, valid or not */
   bool layouts_in_use;  /* its layouts are, whatever in_use says: its frames
                          * were split, or a file had one */
   bool game_in_use;  /* the game has layouts of its own: game holds them */
   bool dirty;        /* changed since loaded or saved */
} video_screen_prefs_t;

/* Pure. @screen's values: each from @prefs where set, else the core's
 * default from @screens, else @global. The core's defaults: Display
 * Off for show HIDDEN and the Over value of its base for OVER; Corner,
 * Size and Opacity its non-zero anchor, size and opacity, the last two
 * as rounded percents; Shader None for NO_SHADER, Filter Sharp for
 * SHARP and Integer Scale On for INTEGER. A LAYER's Display is "" unless
 * it is Off, and its show gives no default. Returns the
 * VIDEO_SCREEN_PREF_BIT()s whose value is the core's default. @prefs and
 * @screens may be NULL. @out may be @global for in-place resolution. */
unsigned video_screen_prefs_resolve(const video_screen_prefs_t *prefs,
      const video_views_screens_t *screens,
      const video_screen_values_t *global, unsigned screen,
      video_screen_values_t *out);

/* Pure. The base an Over value names, from 0; -1 for any other string. */
int video_screen_prefs_over_base(const char *display);

/* Pure. The Over value naming @base into @s. */
size_t video_screen_prefs_over_value(unsigned base, char *s, size_t len);

unsigned video_screen_prefs_upright_out(const video_views_map_t *map,
      const video_views_screens_t *screens, unsigned caps, bool turned);

/* Pure. Arrange @map's screens and stacks from @resolved, @defaults
 * (resolve()'s return per screen) and the core's @screens (NULL: none).
 * Reads validation's masks and map->stack.caps; keeps validation's
 * exclusions. @images permits image screens this frame.
 * @turned: the core's rotation is not 0. UPRIGHT then needs
 * VIDEO_VIEWS_CAP_UPRIGHT, except on a layer whose root stays unturned. */
void video_screen_prefs_arrange(const video_screen_values_t *resolved,
      const unsigned *defaults, const video_views_screens_t *screens,
      bool images, bool turned, video_views_map_t *map);

/* Takes @bits of @values for @screen, marking them set; NULL @values
 * clears those entries, as an Auto Filter or Integer Scale clears its
 * own. dirty only when something changed. */
void video_screen_prefs_set(video_screen_prefs_t *prefs, unsigned screen,
      unsigned bits, const video_screen_values_t *values);

/* @pref's key for @screen, as the global config names it:
 * "video_screen%u_display", "video_screen%u_window_x", "video_screen%u_xr_scale", ... */
size_t video_screen_prefs_key(unsigned screen, unsigned pref,
      char *s, size_t len);

/* Whether @values' @pref is in its range */
bool video_layout_pref_valid(const video_layout_values_t *values,
      unsigned pref);

/* Pure. Copies @pref from @from into @to; true when it differed */
bool video_layout_prefs_take(video_layout_values_t *to,
      const video_layout_values_t *from, unsigned pref);

/* Pure. Each pref of @bits from @from into @to */
void video_layout_prefs_copy(video_layout_values_t *to,
      const video_layout_values_t *from, unsigned bits);

/* Pure. Each of @values out of its range becomes @defaults' */
void video_layout_prefs_check(video_layout_values_t *values,
      const video_layout_values_t *defaults);

/* Pure. @slot's values where set, else the default's, else @global's; -1:
 * the default. Swap is never a slot's. @set may be NULL, @out may be
 * @global. */
void video_layout_set_resolve(const video_layout_set_t *set, int slot,
      const video_layout_values_t *global, video_layout_values_t *out);

/* Pure. The second half of that: @slot's values where set into @values,
 * which holds the default's */
void video_layout_set_own(const video_layout_set_t *set, int slot,
      video_layout_values_t *values);

/* Takes @bits of @values for @slot, -1 the default, marking them set; NULL
 * @values clears @bits. Swap is ignored with a slot. dirty only when
 * something changed. */
void video_layout_set_put(video_layout_set_t *set, int slot, unsigned bits,
      const video_layout_values_t *values);

/* Frees @slot; dirty when it was used */
void video_layout_set_free(video_layout_set_t *set, int slot);

/* Pure. Whether layouts go to the store: a views core's always do */
bool video_screen_prefs_layouts_used(const video_screen_prefs_t *prefs);

/* Main thread, after each change to @prefs' layouts, or to which of them
 * are in use: gives layouts_gen a value it never had */
void video_screen_prefs_layouts_moved(video_screen_prefs_t *prefs);

RETRO_END_DECLS

#endif
