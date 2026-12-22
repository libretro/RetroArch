/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Jean-André Santoni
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

#ifndef _GFX_ANIMATION_H
#define _GFX_ANIMATION_H

#include <array/array_storage.h>
#include <stdint.h>
#include <stdlib.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "font_driver.h"

#define TICKER_SPACER_DEFAULT "  |  "

/* Stepped (non-smooth) ticker: one character step per
 * TICKER_SPEED us of real time (divided by the user's
 * ticker speed setting) */
#define TICKER_SPEED          333333

/* Smooth ticker baseline speed, in px/s of real time
 * (scaled by the ticker speed setting and, for the
 * horizontal ticker, the menu driver's resolution
 * callback). The increment each frame is
 * delta_time / TICKER_PIXEL_PERIOD, accumulated with
 * fractional carry, so the speed is the same at every
 * refresh rate */
#define TICKER_PIXEL_SPEED  (60.0f)
#define TICKER_PIXEL_PERIOD (1000.0f / TICKER_PIXEL_SPEED)

/* Mean human reading speed for all western languages,
 * characters per minute */
#define TICKER_CPM (1000.0f)

/* Base time for which a line should be shown, in us */
#define TICKER_LINE_DURATION_US(line_len)         ((line_len * 60.0f * 1000.0f * 1000.0f) / TICKER_CPM)
/* Base time for which a line should be shown, in ms */
#define TICKER_LINE_DURATION_MS(line_len)         ((line_len * 60.0f * 1000.0f) / TICKER_CPM)
/* Ticker updates (nominally) once every TICKER_SPEED us
 * > Base number of ticks for which line should be shown */
#define TICKER_LINE_DISPLAY_TICKS(line_len)       ((size_t)(TICKER_LINE_DURATION_US(line_len) / (float)TICKER_SPEED))
/* Smooth ticker updates (nominally) once every TICKER_PIXEL_PERIOD ms
 * > Base number of ticks for which text should scroll
 *   from one line to the next */
#define TICKER_LINE_SMOOTH_SCROLL_TICKS(line_len) ((size_t)(TICKER_LINE_DURATION_MS(line_len) / TICKER_PIXEL_PERIOD))

#define ANIM_IS_ACTIVE(_p) (((_p)->flags & (GFX_ANIM_FLAG_IS_ACTIVE)) || ((_p)->flags & GFX_ANIM_FLAG_TICKER_IS_ACTIVE))

#define GFX_ANIMATION_CLEAR_ACTIVE(anim) ((anim)->flags &= ~(GFX_ANIM_FLAG_IS_ACTIVE | GFX_ANIM_FLAG_TICKER_IS_ACTIVE))
#define GFX_ANIMATION_SET_ACTIVE(anim) ((anim)->flags |= (GFX_ANIM_FLAG_IS_ACTIVE | GFX_ANIM_FLAG_TICKER_IS_ACTIVE))

RETRO_BEGIN_DECLS

enum gfx_animation_easing_type
{
   /* Linear */
   EASING_LINEAR    = 0,
   /* Quad */
   EASING_IN_QUAD,
   EASING_OUT_QUAD,
   EASING_IN_OUT_QUAD,
   EASING_OUT_IN_QUAD,
   /* Cubic */
   EASING_IN_CUBIC,
   EASING_OUT_CUBIC,
   EASING_IN_OUT_CUBIC,
   EASING_OUT_IN_CUBIC,
   /* Quart */
   EASING_IN_QUART,
   EASING_OUT_QUART,
   EASING_IN_OUT_QUART,
   EASING_OUT_IN_QUART,
   /* Quint */
   EASING_IN_QUINT,
   EASING_OUT_QUINT,
   EASING_IN_OUT_QUINT,
   EASING_OUT_IN_QUINT,
   /* Sine */
   EASING_IN_SINE,
   EASING_OUT_SINE,
   EASING_IN_OUT_SINE,
   EASING_OUT_IN_SINE,
   /* Expo */
   EASING_IN_EXPO,
   EASING_OUT_EXPO,
   EASING_IN_OUT_EXPO,
   EASING_OUT_IN_EXPO,
   /* Circ */
   EASING_IN_CIRC,
   EASING_OUT_CIRC,
   EASING_IN_OUT_CIRC,
   EASING_OUT_IN_CIRC,
   /* Bounce */
   EASING_IN_BOUNCE,
   EASING_OUT_BOUNCE,
   EASING_IN_OUT_BOUNCE,
   EASING_OUT_IN_BOUNCE,

   EASING_LAST
};

/* TODO:
 * Add a reverse loop ticker for languages
 * that read right to left */
enum gfx_animation_ticker_type
{
   TICKER_TYPE_BOUNCE = 0,
   TICKER_TYPE_LOOP,
   TICKER_TYPE_LAST
};

enum gfx_animation_flags
{
   GFX_ANIM_FLAG_PENDING_DELETES    = (1 << 0),
   GFX_ANIM_FLAG_IN_UPDATE          = (1 << 1),
   GFX_ANIM_FLAG_IS_ACTIVE          = (1 << 2),
   GFX_ANIM_FLAG_TICKER_IS_ACTIVE   = (1 << 3)
};

typedef void  (*tween_cb)  (void*);

/* @dims: both axes in one word, VIDEO_SCALE_PACK's layout. */
typedef void (*update_time_cb) (float *ticker_pixel_increment,
      unsigned dims);

typedef struct gfx_animation_ctx_entry
{
   float *subject;
   void *userdata;
   tween_cb cb;
   uintptr_t tag;
   float duration;
   float target_value;
   enum gfx_animation_easing_type easing_enum;
} gfx_animation_ctx_entry_t;

typedef struct gfx_animation_ctx_ticker
{
   uint64_t idx;
   char *s;
   const char *str;
   const char *spacer;
   /* Size of the buffer @s points at, in BYTES.  Must be set; a
    * ticker with s_len == 0 is rejected rather than guessed at.
    * Distinct from @len below, and the distinction matters: one
    * glyph of CJK or emoji is three or four bytes, so a string that
    * fits @len glyphs can be several times @s_len bytes long. */
   size_t s_len;
   /* Width of the field to fit the string into, in GLYPHS. */
   size_t len;
   enum gfx_animation_ticker_type type_enum;
   bool selected;
} gfx_animation_ctx_ticker_t;

typedef struct gfx_animation_ctx_ticker_smooth
{
   uint64_t idx;
   const char *src_str;
   const char *spacer;
   char *dst_str;
   unsigned *dst_str_width; /* May be set to NULL
                               (RGUI + XMB do not require this info) */
   unsigned *x_offset;
   font_data_t *font;
   size_t dst_str_len;
   unsigned glyph_width; /* Fallback if font == NULL */
   unsigned field_width;
   float font_scale;
   enum gfx_animation_ticker_type type_enum;
   bool selected;
} gfx_animation_ctx_ticker_smooth_t;

typedef struct gfx_animation_ctx_line_ticker
{
   uint64_t idx;
   const char *str;
   char *s;
   size_t len;
   size_t line_len;
   size_t max_lines;
   enum gfx_animation_ticker_type type_enum;
   /* Caller-owned scratch storage, retained between calls. */
   char **wrap_scratch;
   size_t *wrap_scratch_cap;
} gfx_animation_ctx_line_ticker_t;

typedef struct gfx_animation_ctx_line_ticker_smooth
{
   uint64_t idx;
   font_data_t *font;
   const char *src_str;
   float *y_offset;
   char *dst_str;
   size_t dst_str_len;
   char *top_fade_str;
   size_t top_fade_str_len;
   float *top_fade_y_offset;
   float *top_fade_alpha;
   float *bottom_fade_y_offset;
   float *bottom_fade_alpha;
   char *bottom_fade_str;
   size_t bottom_fade_str_len;
   /* Both axes in one word, VIDEO_SCALE_PACK's layout. */
   unsigned field_dims;
   float font_scale;
   enum gfx_animation_ticker_type type_enum;
   bool fade_enabled;
} gfx_animation_ctx_line_ticker_smooth_t;

typedef struct gfx_timer_ctx_entry
{
   tween_cb cb;
   void *userdata;
   float duration;
} gfx_timer_ctx_entry_t;

typedef struct gfx_delayed_animation
{
   gfx_animation_ctx_entry_t entry; /* pointer alignment */
   float timer;
} gfx_delayed_animation_t;

typedef float (*easing_cb) (float, float, float, float);

struct tween
{
   easing_cb   easing;
   tween_cb    cb;
   void        *userdata;
   uintptr_t   tag;
   /* Timestamp (us) of the update frame on which the tween
    * became live. Zero means 'not yet started' - the field is
    * lazily initialised on the tween's first update frame
    * (gfx_animation timestamps use zero as a sentinel, and
    * the monotonic microsecond clock never legitimately
    * returns it) */
   retro_time_t start_time;
   float       duration;
   float       initial_value;
   float       target_value;
   float       *subject;
   bool        deleted;
   /* Pushed by a widget: moves with the widgets when the threaded
    * video worker takes them over */
   bool        widget;
};

struct gfx_animation
{
   uint64_t ticker_idx;            /* updated every TICKER_SPEED us */
   uint64_t ticker_slow_idx;       /* updated every TICKER_SLOW_SPEED us */
   uint64_t ticker_pixel_idx;      /* updated every frame */
   uint64_t ticker_pixel_line_idx; /* updated every frame */
   retro_time_t cur_time;
   retro_time_t old_time;
   update_time_cb updatetime_cb;   /* ptr alignment */
                                   /* By default, this should be a NOOP */
   struct tween* list;
   struct retro_array_size list_size;
   struct tween* pending;
   struct retro_array_size pending_size;

   float delta_time;

   uint8_t flags;

   /* Update bookkeeping, one set per instance: the widgets' instance
    * is ticked on the threaded video worker */
   retro_time_t last_clock_update;
   retro_time_t last_ticker_update;
   retro_time_t last_ticker_slow_update;
   float ticker_pixel_accumulator;
   float ticker_pixel_line_accumulator;
};

typedef struct gfx_animation gfx_animation_t;

void gfx_animation_timer_start(float *timer,
      gfx_timer_ctx_entry_t *timer_entry);

bool gfx_animation_update(
      retro_time_t current_time,
      bool timedate_enable,
      float ticker_speed,
      unsigned video_dims);

bool gfx_animation_ticker(gfx_animation_ctx_ticker_t *ticker);

/* Same activity result as gfx_animation_ticker(). Draw text immediately
 * while both the borrowed source and the scratch buffer are valid. */
/* Like the view variants, but retain both ends of clipped filenames. */
bool gfx_animation_ticker_filename(gfx_animation_ctx_ticker_t *ticker,
      const char **text);
bool gfx_animation_ticker_smooth_filename(gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text);

bool gfx_animation_ticker_view(gfx_animation_ctx_ticker_t *ticker, const char **text);

bool gfx_animation_ticker_smooth(gfx_animation_ctx_ticker_smooth_t *ticker);

/* Same activity result as gfx_animation_ticker_smooth(). For immediate
 * drawing, text may borrow src_str when it fits, leaving dst_str
 * untouched. Otherwise it points to dst_str. */
bool gfx_animation_ticker_smooth_view(gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text);

bool gfx_animation_line_ticker(gfx_animation_t *p_anim,
      gfx_animation_ctx_line_ticker_t *line_ticker);

bool gfx_animation_line_ticker_smooth(gfx_animation_t *p_anim,
      gfx_animation_ctx_line_ticker_smooth_t *line_ticker);

bool gfx_animation_kill_by_tag(uintptr_t *tag);

bool gfx_animation_push(gfx_animation_ctx_entry_t *entry);

void gfx_animation_push_delayed(unsigned delay, gfx_animation_ctx_entry_t *entry);

void gfx_animation_deinit(void);

/* Widget tweens. Without the threaded video wrapper they share the
 * main instance and tick with it; with it the worker owns them in an
 * instance of their own, ticked by gfx_animation_update_widgets(). */
bool gfx_animation_push_widget(gfx_animation_ctx_entry_t *entry);

bool gfx_animation_kill_widget_by_tag(uintptr_t *tag);

void gfx_animation_timer_start_widget(float *timer,
      gfx_timer_ctx_entry_t *timer_entry);

bool gfx_animation_ticker_widget(gfx_animation_ctx_ticker_t *ticker);

gfx_animation_t *anim_widgets_get_ptr(void);

/* Hands the widget tweens to the worker's instance or back to the
 * main one. Neither thread may be touching them. */
void gfx_animation_widgets_own(bool worker);

void gfx_animation_update_widgets(retro_time_t current_time,
      float ticker_speed, unsigned video_dims);

gfx_animation_t *anim_get_ptr(void);

RETRO_END_DECLS

#endif
