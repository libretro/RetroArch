/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2018 - Jean-André Santoni
 *  Copyright (C) 2011-2018 - Daniel De Matteis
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

#include <math.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/utf.h>
#include <encodings/xxh64.h>
#include <retro_math.h>
#include <retro_miscellaneous.h>
#include <retro_inline.h>
#include <features/features_cpu.h>
#include <array/array_storage.h>
#include <string/stdstring.h>

#include "gfx_animation.h"
#include "../msg_hash.h"
#include "../performance_counters.h"

/* Stepped (non-smooth) slow ticker: one character step per
 * TICKER_SLOW_SPEED us of real time (divided by the user's
 * ticker speed setting) */
#define TICKER_SLOW_SPEED  1666666

static gfx_animation_t anim_st;

/* The widgets' own instance, live only while the threaded video
 * worker owns them; anim_widgets points at whichever instance the
 * widget tweens are in. */
static gfx_animation_t anim_widgets_st;
static gfx_animation_t *anim_widgets = &anim_st;

gfx_animation_t *anim_get_ptr(void)
{
   return &anim_st;
}

gfx_animation_t *anim_widgets_get_ptr(void)
{
   return anim_widgets;
}

/* from https://github.com/kikito/tween.lua/blob/master/tween.lua */
static float easing_linear(float t, float b, float c, float d)
{
   return c * t / d + b;
}

static float easing_in_out_quad(float t, float b, float c, float d)
{
   t = t / d * 2.0f;
   if (t < 1.0f)
      return c / 2.0f * t * t + b;
   return -c / 2.0f * ((t - 1.0f) * (t - 3.0f) - 1.0f) + b;
}

static float easing_in_quad(float t, float b, float c, float d)
{
   float base = t / d;
   return c * (base * base) + b;
}

static float easing_out_quad(float t, float b, float c, float d)
{
   t = t / d;
   return -c * t * (t - 2.0f) + b;
}

static float easing_out_in_quad(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_quad(t * 2.0f, b, c / 2.0f, d);
   return easing_in_quad((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_cubic(float t, float b, float c, float d)
{
   float base =  t / d;
   return c * (base * base * base) + b;
}

static float easing_out_cubic(float t, float b, float c, float d)
{
   float base = t / d - 1.0f;
   return c * ((base * base * base) + 1.0f) + b;
}

static float easing_in_out_cubic(float t, float b, float c, float d)
{
   t = t / d * 2.0f;
   if (t < 1.0f)
      return c / 2.0f * t * t * t + b;
   t = t - 2.0f;
   return c / 2.0f * (t * t * t + 2.0f) + b;
}

static float easing_out_in_cubic(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_cubic(t * 2.0f, b, c / 2.0f, d);
   return easing_in_cubic((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_quart(float t, float b, float c, float d)
{
   float base = t / d;
   return c * (base * base * base * base) + b;
}

static float easing_out_quart(float t, float b, float c, float d)
{
   float base = t / d - 1.0f;
   return -c * ((base * base * base * base) - 1.0f) + b;
}

static float easing_in_out_quart(float t, float b, float c, float d)
{
   float base;
   t = t / d * 2.0f;
   if (t < 1.0f)
      return c / 2.0f * (t * t * t * t) + b;
   base = t - 2.0f;
   return -c / 2.0f * ((base * base * base * base) - 2.0f) + b;
}

static float easing_out_in_quart(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_quart(t * 2.0f, b, c / 2.0f, d);
   return easing_in_quart((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_quint(float t, float b, float c, float d)
{
   float base = t / d;
   return c * (base * base * base * base * base) + b;
}

static float easing_out_quint(float t, float b, float c, float d)
{
   float base = t / d - 1.0f;
   return c * ((base * base * base * base * base) + 1.0f) + b;
}

static float easing_in_out_quint(float t, float b, float c, float d)
{
   float base;
   t = t / d * 2.0f;
   if (t < 1.0f)
      return c / 2.0f * (t * t * t * t * t) + b;
   base = t - 2.0f;
   return c / 2.0f * ((base * base * base * base * base) + 2.0f) + b;
}

static float easing_out_in_quint(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_quint(t * 2.0f, b, c / 2.0f, d);
   return easing_in_quint((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_sine(float t, float b, float c, float d)
{
   return -c * cosf(t / d * ((float)M_PI / 2.0f)) + c + b;
}

static float easing_out_sine(float t, float b, float c, float d)
{
   return c * sinf(t / d * ((float)M_PI / 2.0f)) + b;
}

static float easing_in_out_sine(float t, float b, float c, float d)
{
   return -c / 2.0f * (cosf((float)M_PI * t / d) - 1.0f) + b;
}

static float easing_out_in_sine(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_sine(t * 2.0f, b, c / 2.0f, d);
   return easing_in_sine((t * 2.0f) -d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_expo(float t, float b, float c, float d)
{
   if (t == 0.0f)
      return b;
   return c * powf(2.0f, 10.0f * (t / d - 1.0f)) + b - c * 0.001f;
}

static float easing_out_expo(float t, float b, float c, float d)
{
   if (t == d)
      return b + c;
   return c * 1.001f * (-powf(2.0f, -10.0f * t / d) + 1.0f) + b;
}

static float easing_in_out_expo(float t, float b, float c, float d)
{
   if (t == 0.0f)
      return b;
   if (t == d)
      return b + c;
   t = t / d * 2.0f;
   if (t < 1.0f)
      return c / 2.0f * powf(2.0f, 10.0f * (t - 1.0f)) + b - c * 0.0005f;
   return c / 2.0f * 1.0005f * (-powf(2.0f, -10.0f * (t - 1.0f)) + 2.0f) + b;
}

static float easing_out_in_expo(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_expo(t * 2.0f, b, c / 2.0f, d);
   return easing_in_expo((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_in_circ(float t, float b, float c, float d)
{
   float base = t / d;
   return(-c * (sqrtf(1.0f - (base * base)) - 1.0f) + b);
}

static float easing_out_circ(float t, float b, float c, float d)
{
   float base = t / d - 1.0f;
   return(c * sqrtf(1.0f - (base * base)) + b);
}

static float easing_in_out_circ(float t, float b, float c, float d)
{
   t = t / d * 2.0f;
   if (t < 1.0f)
      return -c / 2.0f * (sqrtf(1.0f - t * t) - 1.0f) + b;
   t = t - 2.0f;
   return c / 2.0f * (sqrtf(1.0f - t * t) + 1.0f) + b;
}

static float easing_out_in_circ(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_circ(t * 2.0f, b, c / 2.0f, d);
   return easing_in_circ((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static float easing_out_bounce(float t, float b, float c, float d)
{
   t = t / d;
   if (t < 1.0f / 2.75f)
      return c * (7.5625f * t * t) + b;
   if (t < 2.0f / 2.75f)
   {
      t = t - (1.5f / 2.75f);
      return c * (7.5625f * t * t + 0.75f) + b;
   }
   else if (t < 2.5f / 2.75f)
   {
      t = t - (2.25f / 2.75f);
      return c * (7.5625f * t * t + 0.9375f) + b;
   }
   t = t - (2.625f / 2.75f);
   return c * (7.5625f * t * t + 0.984375f) + b;
}

static float easing_in_bounce(float t, float b, float c, float d)
{
   return c - easing_out_bounce(d - t, 0.0f, c, d) + b;
}

static float easing_in_out_bounce(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_in_bounce(t * 2.0f, 0.0f, c, d) * 0.5f + b;
   return easing_out_bounce(t * 2.0f - d, 0.0f, c, d) * 0.5f + c * 0.5f + b;
}

static float easing_out_in_bounce(float t, float b, float c, float d)
{
   if (t < d / 2.0f)
      return easing_out_bounce(t * 2.0f, b, c / 2.0f, d);
   return easing_in_bounce((t * 2.0f) - d, b + c / 2.0f, c / 2.0f, d);
}

static size_t gfx_animation_ticker_generic(uint64_t idx,
      size_t old_width)
{
   const int phase_left_stop   = 2;
   int ticker_period           = (int)(2 * old_width + 4);
   int phase                   = idx % ticker_period;
   int phase_left_moving       = (int)(phase_left_stop + old_width);
   int phase_right_stop        = phase_left_moving + 2;

   if (phase < phase_left_stop)
      return 0;
   else if (phase < phase_left_moving) /* left offset? */
      return phase - phase_left_stop;
   else if (phase < phase_right_stop)
      return old_width;
   /* right offset */
   return (int)(old_width - (phase - phase_right_stop));
}

static void gfx_animation_ticker_loop(uint64_t idx,
      size_t max_width, size_t str_width, size_t spacer_width,
      size_t *offset1, size_t *width1,
      size_t *offset2, size_t *width2,
      size_t *offset3, size_t *width3)
{
   int offset;
   int width;
   int ticker_period     = (int)(str_width + spacer_width);
   int phase             = idx % ticker_period;

   /* Output offsets/widths are unsigned size_t, but it's
    * easier to perform the required calculations with ints,
    * so create some temporary variables... */
   /* Looping text is composed of up to three strings,
    * where string 1 and 2 are different regions of the
    * source text and string 2 is a spacer:
    *
    *     |-----max_width-----|
    * [string 1][string 2][string 3]
    *
    * The following implementation could probably be optimised,
    * but any performance gains would be trivial compared with
    * all the string manipulation that has to happen afterwards...
    */

   /* String 1 */
   offset = 0;
   width  = (int)(str_width - phase);
   if (width < 0)
      width   = 0;
   else if ((width > (int)max_width))
      width   = (int)max_width;

   if (phase < (int)str_width)
      offset  = phase;

   *offset1   = offset;
   *width1    = width;

   /* String 2 */
   offset     = (int)(phase - str_width);
   if (offset < 0)
      offset  = 0;
   width      = (int)(max_width - *width1);
   if (width > (int)spacer_width)
      width   = (int)spacer_width;
   width     -= offset;
   /* If the spacer is wider than the field, offset can
    * exceed the clamped width, sending 'width' negative;
    * storing that in an unsigned size_t would wrap to a
    * huge value and produce garbage output downstream */
   if (width < 0)
      width   = 0;

   *offset2   = offset;
   *width2    = width;

   /* String 3 */
   width      = (int)(max_width - (*width1 + *width2));
   if (width < 0)
      width   = 0;

   /* Note: offset is always zero here so offset3 is
    * unnecessary - but include it anyway to preserve
    * symmetry... */
   *offset3   = 0;
   *width3    = width;
}

static unsigned get_ticker_smooth_generic_scroll_offset(
      uint64_t idx, unsigned str_width, unsigned field_width)
{
   const unsigned pause_duration = 32;
   unsigned scroll_width         = str_width - field_width;
   unsigned ticker_period        = 2 * (scroll_width + pause_duration);
   unsigned phase                = idx % ticker_period;

   /* Determine scroll offset */
   if (phase < pause_duration)
      return 0;
   else if (phase < ticker_period >> 1)
      return (phase - pause_duration);
   else if (phase < (ticker_period >> 1) + pause_duration)
      return ((ticker_period - (2 * pause_duration)) >> 1);

   return (ticker_period - phase);
}

/* 'Fixed width' font version of ticker_smooth_scan_characters() */
static void ticker_smooth_scan_string_fw(
      size_t num_chars, unsigned glyph_width,
      unsigned field_width, unsigned scroll_offset,
      unsigned *char_offset, unsigned *num_chars_to_copy,
      unsigned *x_offset)
{
   /* Determine index of first character to copy */
   if (scroll_offset > 0)
   {
      unsigned rem = scroll_offset % glyph_width;

      *char_offset = scroll_offset / glyph_width;

      /* If scroll offset falls part-way through a glyph,
       * skip that glyph and record the visible remainder
       * as the x offset. If it falls exactly on a glyph
       * boundary, the first glyph is drawn in full at
       * x offset zero (previously this case erroneously
       * skipped one extra character and produced a full
       * glyph-width blank at the left edge for one frame
       * per glyph traversed) */
      if (rem > 0)
      {
         (*char_offset)++;
         *x_offset = glyph_width - rem;
      }
   }

   /* Determine number of characters remaining in
    * string once offset has been subtracted */
   if (*char_offset < num_chars)
   {
      size_t chars_remaining = num_chars - *char_offset;
      /* Determine number of characters to copy */
      if ((chars_remaining > 0) && (field_width > *x_offset))
      {
         *num_chars_to_copy = (field_width - *x_offset) / glyph_width;
         if (*num_chars_to_copy > chars_remaining)
            *num_chars_to_copy = (unsigned)chars_remaining;
      }
   }
}

/* 'Fixed width' font version of gfx_animation_ticker_smooth_generic() */
static void gfx_animation_ticker_smooth_generic_fw(uint64_t idx,
      unsigned str_width, size_t num_chars,
      unsigned glyph_width, unsigned field_width,
      unsigned *char_offset, unsigned *num_chars_to_copy, unsigned *x_offset)
{
   /* Initialise output variables to 'sane' values */
   *char_offset       = 0;
   *num_chars_to_copy = 0;
   *x_offset          = 0;

   /* Sanity check */
   if (num_chars >= 1)
   {
      unsigned scroll_offset = get_ticker_smooth_generic_scroll_offset(
            idx, str_width, field_width);
      ticker_smooth_scan_string_fw(
            num_chars, glyph_width, field_width, scroll_offset,
            char_offset, num_chars_to_copy, x_offset);
   }
}

/* 'Fixed width' font version of gfx_animation_ticker_smooth_loop() */
static void gfx_animation_ticker_smooth_loop_fw(uint64_t idx,
      unsigned str_width, size_t num_chars,
      unsigned spacer_width, size_t num_spacer_chars,
      unsigned glyph_width, unsigned field_width,
      unsigned *char_offset1, unsigned *num_chars_to_copy1,
      unsigned *char_offset2, unsigned *num_chars_to_copy2,
      unsigned *char_offset3, unsigned *num_chars_to_copy3,
      unsigned *x_offset)
{
   unsigned ticker_period   = str_width + spacer_width;
   unsigned phase           = idx % ticker_period;

   unsigned remaining_width = field_width;

   /* Initialise output variables to 'sane' values */
   *char_offset1       = 0;
   *num_chars_to_copy1 = 0;
   *char_offset2       = 0;
   *num_chars_to_copy2 = 0;
   *char_offset3       = 0;
   *num_chars_to_copy3 = 0;
   *x_offset           = 0;

   /* Sanity check */
   if ((num_chars < 1) || (num_spacer_chars < 1))
      return;

   /* Looping text is composed of up to three strings,
    * where string 1 and 2 are different regions of the
    * source text and string 2 is a spacer:
    *
    *     |----field_width----|
    * [string 1][string 2][string 3]
    */

   /* String 1 */
   if (phase < str_width)
   {
      unsigned scroll_offset = phase;

      ticker_smooth_scan_string_fw(
            num_chars, glyph_width, remaining_width, scroll_offset,
            char_offset1, num_chars_to_copy1, x_offset);

      /* Update remaining width
       * Note: We can avoid all the display_width shenanigans
       * here (c.f. gfx_animation_ticker_smooth_loop()) because
       * the font width is constant - i.e. we don't have to wrangle
       * out the width of the last 'non-copied' character since it
       * is known a priori, so we can just subtract the string width
       * + offset here, and perform an 'if (remaining_width > glyph_width)'
       * for strings 2 and 3 */
      if (*x_offset >= remaining_width)
         return;
      remaining_width -= (*x_offset + (*num_chars_to_copy1 * glyph_width));
   }

   /* String 2 */
   if (remaining_width > glyph_width)
   {
      unsigned scroll_offset = 0;
      unsigned x_offset2     = 0;

      *char_offset2          = 0;
      *num_chars_to_copy2    = 0;

      /* Check whether we've passed the end of string 1 */
      if (phase > str_width)
         scroll_offset       = phase - str_width;

      ticker_smooth_scan_string_fw(
            num_spacer_chars, glyph_width, remaining_width, scroll_offset,
            char_offset2, num_chars_to_copy2, &x_offset2);

      /* > Update remaining width */
      remaining_width -= (x_offset2 + (*num_chars_to_copy2 * glyph_width));

      /* If scroll_offset is greater than zero, it means
       * string 2 is the first string to be displayed
       * > ticker x offset is therefore string 2's offset */
      if (scroll_offset > 0)
         *x_offset = x_offset2;
   }

   /* String 3 */
   if (remaining_width > glyph_width)
   {
      /* String 3 is only shown when string 2 is shown,
       * so we can take some shortcuts... */
      *char_offset3       = 0;

      /* Determine number of characters to copy */
      *num_chars_to_copy3 = remaining_width / glyph_width;
      if (*num_chars_to_copy3 > num_chars)
         *num_chars_to_copy3 = (unsigned)num_chars;
   }
}

static void ticker_smooth_scan_characters(
      const unsigned *char_widths, size_t num_chars,
      unsigned field_width, unsigned scroll_offset,
      unsigned *char_offset, unsigned *num_chars_to_copy,
      unsigned *x_offset, unsigned *str_width,
      unsigned *display_width)
{
   unsigned first = 0;
   unsigned offset = 0;
   unsigned width = 0;
   unsigned i;

   /* Skip the partially visible glyph at the left edge. */
   if (scroll_offset)
      for (i = 0; i < num_chars; i++)
      {
         if (scroll_offset <= char_widths[i])
         {
            first  = i + 1;
            offset = char_widths[i] - scroll_offset;
            break;
         }
         scroll_offset -= char_widths[i];
      }

   /* Keep the scan local. A clipped glyph reserves the remaining
    * field for layout, but contributes nothing to the drawn width. */
   for (i = first; i < num_chars; i++)
   {
      unsigned next = width + char_widths[i];
      if (offset + next > field_width)
         break;
      width = next;
   }

   *char_offset       = first;
   *num_chars_to_copy = i - first;
   *x_offset          = offset;
   if (str_width)
      *str_width = width;
   if (display_width)
      *display_width = (i < num_chars || offset + width > field_width)
            ? field_width : offset + width;
}

static void gfx_animation_ticker_smooth_generic(uint64_t idx,
      const unsigned *char_widths, size_t num_chars,
      unsigned str_width, unsigned field_width,
      unsigned *char_offset, unsigned *num_chars_to_copy,
      unsigned *x_offset, unsigned *dst_str_width)
{
   /* Initialise output variables to 'sane' values */
   *char_offset       = 0;
   *num_chars_to_copy = 0;
   *x_offset          = 0;
   if (dst_str_width)
      *dst_str_width  = 0;

   /* Sanity check */
   if (num_chars >= 1)
   {
      unsigned scroll_offset = get_ticker_smooth_generic_scroll_offset(
            idx, str_width, field_width);
      ticker_smooth_scan_characters(
            char_widths, num_chars, field_width, scroll_offset,
            char_offset, num_chars_to_copy, x_offset, dst_str_width, NULL);
   }
}

static void gfx_animation_ticker_smooth_loop(uint64_t idx,
      const unsigned *char_widths, size_t num_chars,
      const unsigned *spacer_widths, size_t num_spacer_chars,
      unsigned str_width, unsigned spacer_width, unsigned field_width,
      unsigned *char_offset1, unsigned *num_chars_to_copy1,
      unsigned *char_offset2, unsigned *num_chars_to_copy2,
      unsigned *char_offset3, unsigned *num_chars_to_copy3,
      unsigned *x_offset, unsigned *dst_str_width)

{
   unsigned ticker_period    = str_width + spacer_width;
   unsigned phase            = idx % ticker_period;

   unsigned remaining_width  = field_width;

   /* Initialise output variables to 'sane' values */
   *char_offset1             = 0;
   *num_chars_to_copy1       = 0;
   *char_offset2             = 0;
   *num_chars_to_copy2       = 0;
   *char_offset3             = 0;
   *num_chars_to_copy3       = 0;
   *x_offset                 = 0;
   if (dst_str_width)
      *dst_str_width         = 0;

   /* Sanity check */
   if ((num_chars < 1) || (num_spacer_chars < 1))
      return;

   /* Looping text is composed of up to three strings,
    * where string 1 and 2 are different regions of the
    * source text and string 2 is a spacer:
    *
    *     |----field_width----|
    * [string 1][string 2][string 3]
    */

   /* String 1 */
   if (phase < str_width)
   {
      unsigned scroll_offset = phase;
      unsigned display_width = 0;
      unsigned str1_width    = 0;

      ticker_smooth_scan_characters(
            char_widths, num_chars, remaining_width, scroll_offset,
            char_offset1, num_chars_to_copy1, x_offset, &str1_width, &display_width);

      /* Update remaining width */
      remaining_width       -= display_width;

      /* Update dst_str_width */
      if (dst_str_width)
         *dst_str_width     += str1_width;
   }

   /* String 2 */
   if (remaining_width > 0)
   {
      unsigned scroll_offset = 0;
      unsigned display_width = 0;
      unsigned str2_width    = 0;
      unsigned x_offset2     = 0;

      /* Check whether we've passed the end of string 1 */
      if (phase > str_width)
         scroll_offset = phase - str_width;

      ticker_smooth_scan_characters(
            spacer_widths, num_spacer_chars, remaining_width, scroll_offset,
            char_offset2, num_chars_to_copy2, &x_offset2, &str2_width, &display_width);

      /* > Update remaining width */
      remaining_width -= display_width;

      /* Update dst_str_width */
      if (dst_str_width)
         *dst_str_width += str2_width;

      /* If scroll_offset is greater than zero, it means
       * string 2 is the first string to be displayed
       * > ticker x offset is therefore string 2's offset */
      if (scroll_offset > 0)
         *x_offset = x_offset2;
   }

   /* String 3 */
   if (remaining_width > 0)
   {
      /* String 3 is only shown when string 2 is shown,
       * so we can take some shortcuts... */
      unsigned i;
      unsigned text_width = 0;
      *char_offset3       = 0;

      /* Determine number of characters to copy */
      for (i = 0; i < num_chars; i++)
      {
         text_width += char_widths[i];

         if (text_width > remaining_width)
         {
            if (dst_str_width)
               *dst_str_width += text_width - char_widths[i];
            break;
         }
      }
      *num_chars_to_copy3 = i;
   }
}

static void gfx_delayed_animation_cb(void *userdata)
{
   gfx_delayed_animation_t *delayed_animation =
      (gfx_delayed_animation_t*) userdata;

   gfx_animation_push(&delayed_animation->entry);

   free(delayed_animation);
}

void gfx_animation_push_delayed(
      unsigned delay, gfx_animation_ctx_entry_t *entry)
{
   gfx_timer_ctx_entry_t timer_entry;
   gfx_delayed_animation_t *delayed_animation  = (gfx_delayed_animation_t*)
      malloc(sizeof(gfx_delayed_animation_t));

   if (!delayed_animation)
      return;

   memcpy(&delayed_animation->entry, entry, sizeof(gfx_animation_ctx_entry_t));

   timer_entry.cb       = gfx_delayed_animation_cb;
   timer_entry.duration = delay;
   timer_entry.userdata = delayed_animation;

   gfx_animation_timer_start(&delayed_animation->timer, &timer_entry);
}

/* Easing function lookup table - indexed by enum gfx_animation_easing_type.
 * Order MUST match the enum declaration in gfx_animation.h */
static const easing_cb easing_table[EASING_LAST] = {
   easing_linear,         /* EASING_LINEAR       */
   easing_in_quad,        /* EASING_IN_QUAD      */
   easing_out_quad,       /* EASING_OUT_QUAD     */
   easing_in_out_quad,    /* EASING_IN_OUT_QUAD  */
   easing_out_in_quad,    /* EASING_OUT_IN_QUAD  */
   easing_in_cubic,       /* EASING_IN_CUBIC     */
   easing_out_cubic,      /* EASING_OUT_CUBIC    */
   easing_in_out_cubic,   /* EASING_IN_OUT_CUBIC */
   easing_out_in_cubic,   /* EASING_OUT_IN_CUBIC */
   easing_in_quart,       /* EASING_IN_QUART     */
   easing_out_quart,      /* EASING_OUT_QUART    */
   easing_in_out_quart,   /* EASING_IN_OUT_QUART */
   easing_out_in_quart,   /* EASING_OUT_IN_QUART */
   easing_in_quint,       /* EASING_IN_QUINT     */
   easing_out_quint,      /* EASING_OUT_QUINT    */
   easing_in_out_quint,   /* EASING_IN_OUT_QUINT */
   easing_out_in_quint,   /* EASING_OUT_IN_QUINT */
   easing_in_sine,        /* EASING_IN_SINE      */
   easing_out_sine,       /* EASING_OUT_SINE     */
   easing_in_out_sine,    /* EASING_IN_OUT_SINE  */
   easing_out_in_sine,    /* EASING_OUT_IN_SINE  */
   easing_in_expo,        /* EASING_IN_EXPO      */
   easing_out_expo,       /* EASING_OUT_EXPO     */
   easing_in_out_expo,    /* EASING_IN_OUT_EXPO  */
   easing_out_in_expo,    /* EASING_OUT_IN_EXPO  */
   easing_in_circ,        /* EASING_IN_CIRC      */
   easing_out_circ,       /* EASING_OUT_CIRC     */
   easing_in_out_circ,    /* EASING_IN_OUT_CIRC  */
   easing_out_in_circ,    /* EASING_OUT_IN_CIRC  */
   easing_in_bounce,      /* EASING_IN_BOUNCE    */
   easing_out_bounce,     /* EASING_OUT_BOUNCE   */
   easing_in_out_bounce,  /* EASING_IN_OUT_BOUNCE*/
   easing_out_in_bounce   /* EASING_OUT_IN_BOUNCE*/
};

static bool gfx_animation_push_in(gfx_animation_t *p_anim,
      gfx_animation_ctx_entry_t *entry, bool widget)
{
   struct tween t;

   t.duration           = entry->duration;
   /* p_anim->cur_time is the timestamp of the current (or most
    * recent) update frame; using it as the tween start point
    * reproduces the previous delta-accumulation semantics,
    * where a freshly pushed tween's first evaluated time was
    * the full delta of the following update frame. Before the
    * first ever update this is zero, which the update loop
    * treats as 'start now' */
   t.start_time         = p_anim->cur_time;
   t.initial_value      = *entry->subject;
   t.target_value       = entry->target_value;
   t.subject            = entry->subject;
   t.tag                = entry->tag;
   t.cb                 = entry->cb;
   t.userdata           = entry->userdata;
   t.deleted            = false;
   t.widget             = widget;

   /* Resolve easing via table lookup */
   if (entry->easing_enum < EASING_LAST)
      t.easing          = easing_table[entry->easing_enum];
   else
      t.easing          = NULL;

   /* ignore born dead tweens */
   if (!t.easing || t.duration == 0 || t.initial_value == t.target_value)
      return false;

   if (p_anim->flags & GFX_ANIM_FLAG_IN_UPDATE)
   {
      if (!RETRO_ARRAY_RESERVE(struct tween, p_anim->pending,
               p_anim->pending_size, p_anim->pending_size.count + 1))
         return false;
      p_anim->pending[p_anim->pending_size.count++] = t;
   }
   else
   {
      if (!RETRO_ARRAY_RESERVE(struct tween, p_anim->list,
               p_anim->list_size, p_anim->list_size.count + 1))
         return false;
      p_anim->list[p_anim->list_size.count++] = t;
   }

   return true;
}

bool gfx_animation_push(gfx_animation_ctx_entry_t *entry)
{
   return gfx_animation_push_in(&anim_st, entry, false);
}

bool gfx_animation_push_widget(gfx_animation_ctx_entry_t *entry)
{
   return gfx_animation_push_in(anim_widgets, entry, true);
}

/* Keep tween order: multiple animations may write the same subject.
 * A NULL tag collects deferred deletions after the update callbacks. */
static void gfx_animation_compact(struct tween *list, struct retro_array_size *size,
      const uintptr_t *tag)
{
   size_t i, kept = 0, count = size->count;
   if (tag)
   {
      while (kept < count && list[kept].tag != *tag)
         kept++;
   }
   else
   {
      while (kept < count && !list[kept].deleted)
         kept++;
   }
   if (kept == count)
      return;

   for (i = kept + 1; i < count; i++)
      if (tag ? list[i].tag != *tag : !list[i].deleted)
         list[kept++] = list[i];
   size->count = kept;
}

static bool gfx_animation_update_in(
      gfx_animation_t *p_anim,
      retro_time_t current_time,
      bool timedate_enable,
      float _ticker_speed,
      unsigned video_dims)
{
   unsigned i;
   const bool ticker_is_active                 = (p_anim->flags & GFX_ANIM_FLAG_TICKER_IS_ACTIVE) ? true : false;

   /* Horizontal smooth ticker parameters */
   unsigned ticker_pixel_accumulator_uint      = 0;
   float ticker_pixel_increment                = 0.0f;

   /* Vertical (line) smooth ticker parameters */
   unsigned ticker_pixel_line_accumulator_uint = 0;
   float ticker_pixel_line_increment           = 0.0f;

   /* Adjust ticker speed */
   float speed_factor                          =
         (_ticker_speed > 0.0001f) ? _ticker_speed : 1.0f;
   unsigned ticker_speed                       =
      (unsigned)(((float)TICKER_SPEED / speed_factor) + 0.5);
   unsigned ticker_slow_speed                  =
      (unsigned)(((float)TICKER_SLOW_SPEED / speed_factor) + 0.5);

   /* Note: cur_time & old_time are in us (microseconds),
    * delta_time is in ms */
   p_anim->cur_time                            = current_time;
   p_anim->delta_time                          = (p_anim->old_time == 0)
      ? 0.0f
      : (float)(p_anim->cur_time - p_anim->old_time) / 1000.0f;
   p_anim->old_time                            = p_anim->cur_time;

   if (((p_anim->cur_time - p_anim->last_clock_update) > 1000000) /* 1000000 us == 1 second */
         && timedate_enable)
   {
      p_anim->flags                |= GFX_ANIM_FLAG_IS_ACTIVE;
      p_anim->last_clock_update             = p_anim->cur_time;
   }

   if (ticker_is_active)
   {
      /* Update non-smooth ticker indices */
      if (p_anim->cur_time - p_anim->last_ticker_update >= ticker_speed)
      {
         p_anim->ticker_idx++;
         p_anim->last_ticker_update = p_anim->cur_time;
      }

      if (p_anim->cur_time - p_anim->last_ticker_slow_update >= ticker_slow_speed)
      {
         p_anim->ticker_slow_idx++;
         p_anim->last_ticker_slow_update = p_anim->cur_time;
      }

      /* Pixel tickers (horizontal + vertical/line) update
       * every frame (regardless of time delta), so require
       * special handling */

      /* > Get base increment size (+1 every TICKER_PIXEL_PERIOD ms) */
      ticker_pixel_increment = p_anim->delta_time / TICKER_PIXEL_PERIOD;

      /* > Apply ticker speed adjustment */
      ticker_pixel_increment *= speed_factor;

      /* At this point we diverge:
       * > Vertical (line) ticker is based upon text
       *   characteristics (number of characters per
       *   line) - it is therefore independent of display
       *   size/scaling, so speed-adjusted pixel increment
       *   is used directly */
      ticker_pixel_line_increment = ticker_pixel_increment;

      /* > Horizontal ticker is based upon physical line
       *   width - it is therefore very much dependent upon
       *   display size/scaling. Each menu driver is free
       *   to handle video scaling as it pleases - a callback
       *   function set by the menu driver is thus used to
       *   perform menu-specific scaling adjustments */
      if (p_anim->updatetime_cb)
         p_anim->updatetime_cb(&ticker_pixel_increment, video_dims);

      /* > Update accumulators */
      p_anim->ticker_pixel_accumulator           += ticker_pixel_increment;
      ticker_pixel_accumulator_uint       = (unsigned)p_anim->ticker_pixel_accumulator;

      p_anim->ticker_pixel_line_accumulator      += ticker_pixel_line_increment;
      ticker_pixel_line_accumulator_uint  = (unsigned)p_anim->ticker_pixel_line_accumulator;

      /* > Check whether we've accumulated enough
       *   for an idx update */
      if (ticker_pixel_accumulator_uint > 0)
      {
         p_anim->ticker_pixel_idx        += ticker_pixel_accumulator_uint;
         p_anim->ticker_pixel_accumulator        -= (float)ticker_pixel_accumulator_uint;
      }

      if (ticker_pixel_line_accumulator_uint > 0)
      {
         p_anim->ticker_pixel_line_idx   += ticker_pixel_line_accumulator_uint;
         p_anim->ticker_pixel_line_accumulator   -= (float)ticker_pixel_line_accumulator_uint;
      }
   }

   p_anim->flags           |=  GFX_ANIM_FLAG_IN_UPDATE;
   p_anim->flags           &= ~GFX_ANIM_FLAG_PENDING_DELETES;

   for (i = 0; i < p_anim->list_size.count; i++)
   {
      float elapsed_ms;
      struct tween *tween   = &p_anim->list[i];

      if (tween->deleted)
         continue;

      /* Lazy start: covers tweens pushed before the first
       * ever update frame (cur_time was still zero at push) */
      if (tween->start_time == 0)
         tween->start_time  = p_anim->cur_time;

      /* Elapsed time is derived exactly from the two int64
       * microsecond timestamps every frame, rather than by
       * summing per-frame float millisecond deltas into the
       * tween - the tween's position is a pure function of
       * the clock, with no accumulated rounding history */
      elapsed_ms            = (float)(p_anim->cur_time - tween->start_time)
            / 1000.0f;

      /* Check completion *before* evaluating the easing:
       * > On the completion frame the subject is snapped to
       *   target_value anyway, so evaluating the easing first
       *   was a wasted indirect call whose result was always
       *   overwritten
       * > It also evaluated easings outside their supported
       *   domain: after a frame hitch elapsed time can
       *   overshoot duration by an arbitrary amount, and e.g.
       *   easing_out_circ()/easing_in_out_circ() then take
       *   sqrtf() of a negative value, transiently writing
       *   NaN to the subject before the snap */
      if (elapsed_ms >= tween->duration)
      {
         *tween->subject = tween->target_value;

         if (tween->cb)
            tween->cb(tween->userdata);

         /* Mark for deferred removal - do not move other tweens here,
          * since tween->cb may have modified the list via
          * kill_by_tag or push */
         tween->deleted              = true;
         p_anim->flags              |= GFX_ANIM_FLAG_PENDING_DELETES;
      }
      else
         *tween->subject = tween->easing(
               elapsed_ms,
               tween->initial_value,
               tween->target_value - tween->initial_value,
               tween->duration);
   }

   /* Single cleanup pass: remove all tweens marked as deleted
    * (both from completion above and from kill_by_tag callbacks) */
   if (p_anim->flags & GFX_ANIM_FLAG_PENDING_DELETES)
   {
      gfx_animation_compact(p_anim->list, &p_anim->list_size, NULL);
      p_anim->flags &= ~GFX_ANIM_FLAG_PENDING_DELETES;
   }

   if (p_anim->pending_size.count > 0)
   {
      size_t list_len    = p_anim->list_size.count;
      size_t pending_len = p_anim->pending_size.count;
      if (!list_len)
      {
         struct tween *list = p_anim->list;
         struct retro_array_size size = p_anim->list_size;
         p_anim->list = p_anim->pending;
         p_anim->list_size = p_anim->pending_size;
         p_anim->pending = list;
         p_anim->pending_size = size;
      }
      else if (pending_len <= SIZE_MAX - list_len &&
            RETRO_ARRAY_RESERVE(struct tween, p_anim->list, p_anim->list_size,
               list_len + pending_len))
      {
         memcpy(p_anim->list + list_len, p_anim->pending,
               sizeof(*p_anim->pending) * pending_len);
         p_anim->list_size.count += pending_len;
         p_anim->pending_size.count = 0;
      }
   }

   p_anim->flags              &= ~GFX_ANIM_FLAG_IN_UPDATE;
   if (p_anim->list_size.count > 0)
      p_anim->flags           |=  GFX_ANIM_FLAG_IS_ACTIVE;
   else
      p_anim->flags           &= ~GFX_ANIM_FLAG_IS_ACTIVE;

   return ((p_anim->flags & GFX_ANIM_FLAG_IS_ACTIVE) > 0);
}

bool gfx_animation_update(
      retro_time_t current_time,
      bool timedate_enable,
      float ticker_speed,
      unsigned video_dims)
{
   return gfx_animation_update_in(&anim_st, current_time, timedate_enable,
         ticker_speed, video_dims);
}

void gfx_animation_update_widgets(retro_time_t current_time,
      float ticker_speed, unsigned video_dims)
{
   /* Nothing to do while the widget tweens tick with the main list */
   if (anim_widgets == &anim_widgets_st)
      gfx_animation_update_in(&anim_widgets_st, current_time, false,
            ticker_speed, video_dims);
}

/* Moves every widget tween in 'from' to the end of 'to' */
static void gfx_animation_move_widgets(gfx_animation_t *from,
      gfx_animation_t *to)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      struct retro_array_size *size = pass ? &from->pending_size : &from->list_size;
      struct tween *list = pass ? from->pending : from->list;
      size_t i, kept = 0, count = size->count;
      for (i = 0; i < count; i++)
      {
         if (list[i].widget)
         {
            if (pass || !list[i].deleted)
               RETRO_ARRAY_APPEND(struct tween, to->list, to->list_size, list[i]);
         }
         else
         {
            if (kept != i)
               list[kept] = list[i];
            kept++;
         }
      }
      if (kept != count)
         size->count = kept;
   }
}

void gfx_animation_widgets_own(bool worker)
{
   gfx_animation_t *to = worker ? &anim_widgets_st : &anim_st;

   if (anim_widgets == to)
      return;

   /* Start times are absolute on the shared clock, so a tween carries
    * on where it was. The worker's instance starts its clock afresh:
    * its first update has no delta. */
   if (worker)
   {
      anim_widgets_st.cur_time = anim_st.cur_time;
      anim_widgets_st.old_time = 0;
   }
   gfx_animation_move_widgets(anim_widgets, to);
   anim_widgets = to;

   if (!worker)
   {
      RETRO_ARRAY_FREE(anim_widgets_st.list, anim_widgets_st.list_size);
      RETRO_ARRAY_FREE(anim_widgets_st.pending, anim_widgets_st.pending_size);
      memset(&anim_widgets_st, 0, sizeof(anim_widgets_st));
   }
}

/* utf8cpy() for a run of n one-byte characters: copies what fits of
 * them to s, len bytes, terminates it and returns the bytes copied */
static size_t ticker_cpy_bytes(char *s, size_t len, const char *in,
      size_t n)
{
   if (!len)
      return 0;
   if (n > len - 1)
      n = len - 1;
   memcpy(s, in, n);
   s[n] = '\0';
   return n;
}

static size_t build_ticker_loop_string(
      const char* src_str, const char *spacer, bool spacer_is_bytes,
      size_t char_offset1, size_t num_chars1,
      size_t char_offset2, size_t num_chars2,
      size_t char_offset3, size_t num_chars3,
      char *s, size_t len)
{
   size_t _len = 0;
   /* Copy 'trailing' chunk of source string, if required */
   if (num_chars1 > 0)
      _len += utf8cpy(s + _len, len - _len,
            utf8skip(src_str, char_offset1), num_chars1);
   /* Copy chunk of spacer string, if required */
   if (num_chars2 > 0)
      _len += spacer_is_bytes
            ? ticker_cpy_bytes(s + _len, len - _len, spacer + char_offset2, num_chars2)
            : utf8cpy(s + _len, len - _len,
                  char_offset2 ? utf8skip(spacer, char_offset2) : spacer, num_chars2);
   /* Copy 'leading' chunk of source string, if required */
   if (num_chars3 > 0)
      _len += utf8cpy(s + _len, len - _len,
            char_offset3 ? utf8skip(src_str, char_offset3) : src_str, num_chars3);
   return _len;
}

/* utf8cpy() of the characters of in that end n bytes in, n at a
 * character boundary: what fits of them copied to s, len bytes, and
 * terminated; returns the bytes copied */
static size_t ticker_cpy_cut(char *s, size_t len, const char *in, size_t n)
{
   if (!len)
      return 0;
   if (n > len - 1)
   {
      n = len - 1;
      while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80)
         n--;
   }
   memcpy(s, in, n);
   s[n] = '\0';
   return n;
}

/* build_ticker_loop_string() for a source and spacer of one-byte
 * characters, whose character offsets are byte offsets */
static INLINE void build_ticker_loop_bytes(
      const char* src_str, const char *spacer,
      size_t char_offset1, size_t num_chars1,
      size_t char_offset2, size_t num_chars2,
      size_t char_offset3, size_t num_chars3,
      char *s, size_t len)
{
   size_t _len = 0;
   if (num_chars1 > 0)
      _len += ticker_cpy_bytes(s, len, src_str + char_offset1,
            num_chars1);
   if (num_chars2 > 0)
      _len += ticker_cpy_bytes(s + _len, len - _len,
            spacer + char_offset2, num_chars2);
   if (num_chars3 > 0)
      ticker_cpy_bytes(s + _len, len - _len, src_str + char_offset3,
            num_chars3);
}

/* ticker_scan() flags: a byte at or above 0x80, and a Hebrew or Arabic
 * lead byte (0xD6 - 0xDB) */
#define TICKER_SCAN_HIGH 1
#define TICKER_SCAN_RTL  2

/* The characters of s, its bytes in *len and TICKER_SCAN_* in *flags.
 * Words with no byte at or above 0x80 are counted whole. */
static INLINE size_t ticker_scan(const char *s, size_t *len,
      unsigned *flags)
{
   const unsigned char *p     = (const unsigned char*)s;
   const size_t         mask  = (size_t)~(size_t)0 / 0xFF * 0x80;
   size_t               n     = strlen(s);
   size_t               chars = 0;
   unsigned             f     = 0;
   const unsigned char *e     = p + n;

   while (p + sizeof(size_t) <= e)
   {
      size_t w;
      memcpy(&w, p, sizeof(w));
      if (w & mask)
         break;
      chars += sizeof(size_t);
      p     += sizeof(size_t);
   }
   for (; p < e; p++)
   {
      if (flags && (*p & 0x80))
      {
         f |= TICKER_SCAN_HIGH;
         if (*p - 0xD6u < 6)
            f |= TICKER_SCAN_RTL;
      }
      chars += ((*p & 0xC0) != 0x80);
   }
   *len   = n;
   if (flags)
      *flags = f;
   return chars;
}

#ifdef HAVE_LANGEXTRA
static int ticker_stepped_rtl(gfx_animation_ctx_ticker_t *ticker);
#endif

/* Write the two visible spans directly into the ticker destination.
 * Reserve roughly two fifths for the distinguishing filename suffix.
 * Proportional fonts reuse the ticker's cached glyph advances. */
static bool ticker_filename(char *dst, size_t cap, const char *src,
      size_t room, const unsigned *widths, size_t count, unsigned *used,
      size_t bytes)
{
   const char *end = src + bytes;
   const char *tail = end;
   const char *head = src;
   size_t left = 0, right = 0, i = 0;
   size_t a, b;
   /* For fixed columns and single-byte glyphs both cuts are offsets.
    * Reuse the scan that established overflow. */
   if (!widths && count == bytes)
   {
      b = room * 2 / 5;
      if (src[bytes - b] == '.')
         b++;
      a = room - b;
      tail = end - b;
      goto emit;
   }
   if (!widths)
   {
      while (tail > src && (right < room * 2 / 5 || *tail == '.') && right < room)
      {
         right++;
         do { tail--; } while (tail > src && ((unsigned char)*tail & 0xc0) == 0x80);
      }
      while (head < tail && i < room - right)
      {
         i++;
         do { head++; } while (((unsigned char)*head & 0xc0) == 0x80);
      }
   }
   else if (count == bytes)
   {
      /* Width indices are byte offsets. Only the extension boundary
       * needs a string read. */
      while (count && (right < room * 2 / 5 || src[count] == '.'))
      {
         unsigned w = widths[count - 1];
         if (w > room - right)
            break;
         right += w;
         count--;
      }
      while (i < count && widths[i] <= room - right - left)
         left += widths[i++];
      head = src + i;
      tail = src + count;
   }
   else
   {
      while (tail > src && count && (right < room * 2 / 5 || *tail == '.'))
      {
         unsigned w = widths[--count];
         if (w > room - right)
            break;
         right += w;
         do { tail--; } while (tail > src && ((unsigned char)*tail & 0xc0) == 0x80);
      }
      while (head < tail && i < count && widths[i] <= room - right - left)
      {
         left += widths[i++];
         do { head++; } while (((unsigned char)*head & 0xc0) == 0x80);
      }
   }
   a = head - src;
   b = end - tail;
   if (i < 3 || !b)
      return false;
emit:
   if (a + b + 4 > cap)
      return false;
   memcpy(dst, src, a);
   memcpy(dst + a, "...", 3);
   memcpy(dst + a + 3, tail, b + 1);
   if (used)
      *used = (unsigned)(left + right);
   return true;
}

static bool gfx_animation_ticker_in(gfx_animation_t *p_anim,
      gfx_animation_ctx_ticker_t *ticker, const char **text, bool filename)
{
   size_t   str_len = 0;
   size_t   bytes   = 0;
   unsigned flags   = TICKER_SCAN_HIGH;
   /* Below 13 columns there is no filename suffix to locate. */
   bool keep_suffix = filename && ticker->len >= 13;

   if (text)
      *text = ticker->s;

   /* utf8cpy() computes its clamp as (len - 1), so a zero here
    * underflows to SIZE_MAX and the clamp never fires.  A caller that
    * forgot to set s_len gets nothing written rather than an
    * unbounded write. */
   if (ticker->s_len < 1)
      return false;

   if (!ticker->str)
      ;
   else if (ticker->selected)
      str_len = ticker_scan(ticker->str, &bytes, &flags);
   else if (keep_suffix)
      str_len = ticker_scan(ticker->str, &bytes, NULL);
   else
   {
      const unsigned char *p = (const unsigned char*)ticker->str;
      /* Clipped labels only need to know whether the field overflows */
      while (*p)
      {
         if ((*p++ & 0xc0) != 0x80 && ++str_len > ticker->len)
            break;
      }
      bytes = (size_t)(p - (const unsigned char*)ticker->str);
   }

   if (!ticker->spacer)
      ticker->spacer       = TICKER_SPACER_DEFAULT;

   /* Characters are counted from their lead bytes, which a string
    * opening on a continuation byte does not have for its first one:
    * that one goes through utf8cpy(), which counts it */
   if ((size_t)str_len <= ticker->len)
   {
      if (     ticker->str
            && ((unsigned char)*ticker->str & 0xC0) != 0x80)
      {
         if (text && bytes < ticker->s_len)
            *text = ticker->str;
         else
            ticker_cpy_cut(ticker->s, ticker->s_len, ticker->str, bytes);
      }
      else
         utf8cpy(ticker->s,
               ticker->s_len,
               ticker->str,
               ticker->len);
      return false;
   }

   if (!ticker->selected)
   {
      size_t _len;
      if (filename && ticker->len < 3)
      {
         utf8cpy(ticker->s, ticker->s_len, ticker->str, ticker->len);
         return false;
      }
      if (keep_suffix && ticker_filename(ticker->s,
               ticker->s_len, ticker->str, ticker->len - 3, NULL, str_len, NULL,
               bytes))
         return false;
      if (     !keep_suffix && ticker->len >= 3
            && ((unsigned char)*ticker->str & 0xC0) != 0x80)
      {
         /* The count stopped past the lead byte of character len + 1;
          * three characters back is where the first len - 3 end */
         const char *q = ticker->str + bytes - 1;
         unsigned    k;
         for (k = 0; k < 3; k++)
         {
            q--;
            while (q > ticker->str && ((unsigned char)*q & 0xC0) == 0x80)
               q--;
         }
         _len = ticker_cpy_cut(ticker->s, ticker->s_len, ticker->str,
               (size_t)(q - ticker->str));
      }
      else
         _len = utf8cpy(ticker->s,
               ticker->s_len, ticker->str, ticker->len - 3);
      if (_len + 4 <= ticker->s_len)
      {
         ticker->s[  _len] = '.';
         ticker->s[++_len] = '.';
         ticker->s[++_len] = '.';
         ticker->s[++_len] = '\0';
      }
      else
         ticker->s[ticker->s_len - 1] = '\0';
      return false;
   }

#ifdef HAVE_LANGEXTRA
   /* A label holding right-to-left text steps over the glyphs it
    * draws */
   if (flags & TICKER_SCAN_RTL)
   {
      int r = ticker_stepped_rtl(ticker);
      if (r == 0)
         return false;
      if (r > 0)
      {
         p_anim->flags |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;
         return true;
      }
   }
#endif

   /* Note: If we reach this point then str_len > ticker->len
    * (previously had an unnecessary 'if (str_len > ticker->len)'
    * check here...) */
   switch (ticker->type_enum)
   {
      case TICKER_TYPE_LOOP:
         {
            size_t   offset1, offset2, offset3;
            size_t   width1, width2, width3;
            size_t   spacer_bytes;
            unsigned spacer_flags;
            size_t   spacer_len = ticker_scan(ticker->spacer,
                  &spacer_bytes, &spacer_flags);

            gfx_animation_ticker_loop(
                  ticker->idx,
                  ticker->len,
                  str_len, spacer_len,
                  &offset1, &width1,
                  &offset2, &width2,
                  &offset3, &width3);

            /* A field no character wide has nothing in it */
            if (!(width1 | width2 | width3))
               ticker->s[0] = '\0';
            else if (!flags && !spacer_flags)
               build_ticker_loop_bytes(
                     ticker->str, ticker->spacer,
                     offset1, width1,
                     offset2, width2,
                     offset3, width3,
                     ticker->s, ticker->s_len);
            else
               build_ticker_loop_string(
                     ticker->str, ticker->spacer, spacer_len == spacer_bytes,
                     offset1, width1,
                     offset2, width2,
                     offset3, width3,
                     ticker->s, ticker->s_len);
         }
         break;
      case TICKER_TYPE_BOUNCE:
      default:
         {
            size_t offset = gfx_animation_ticker_generic(
                  ticker->idx,
                  str_len - ticker->len);

            str_len       = ticker->len;

            if (!flags)
               ticker_cpy_bytes(ticker->s, ticker->s_len,
                     ticker->str + offset, str_len);
            else
               utf8cpy(
                     ticker->s,
                     ticker->s_len,
                     utf8skip(ticker->str, offset),
                     str_len);
         }
         break;
   }

   p_anim->flags |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;

   return true;
}

bool gfx_animation_ticker(gfx_animation_ctx_ticker_t *ticker)
{
   return gfx_animation_ticker_in(&anim_st, ticker, NULL, false);
}

bool gfx_animation_ticker_view(gfx_animation_ctx_ticker_t *ticker, const char **text)
{
   return gfx_animation_ticker_in(&anim_st, ticker, text, false);
}

bool gfx_animation_ticker_filename(gfx_animation_ctx_ticker_t *ticker, const char **text)
{
   return gfx_animation_ticker_in(&anim_st, ticker, text, true);
}

bool gfx_animation_ticker_widget(gfx_animation_ctx_ticker_t *ticker)
{
   return gfx_animation_ticker_in(anim_widgets, ticker, NULL, false);
}

/* Smooth ticker glyph width cache
 *
 * With a proportional font, the smooth ticker previously called
 * font_driver_get_message_width() once per glyph, per label, per
 * frame - an indirect call chain into the video backend's font
 * raster (which itself performs a fallback '?' glyph lookup and a
 * glyph table search per call) for values that only change when
 * the string, font or scale change. Cache the per-character width
 * arrays instead: steady-state frames reduce to a hash + string
 * compare per label.
 *
 * Structure: direct-mapped sets, two ways per set. Two ways are
 * required for correctness, not just hit rate - a single
 * gfx_animation_ticker_smooth() call performs up to two lookups
 * (source string + spacer, or source string + ".") whose results
 * are used simultaneously; with the sequence-stamped eviction
 * below, the second lookup can never evict the first even when
 * both strings map to the same set.
 *
 * Entries are validated by exact string compare plus font
 * pointer, scale and the font driver generation counter. The
 * generation check makes pointer recycling safe: a font freed
 * and reallocated at the same address bumps the generation, so
 * stale entries miss and are evicted. entry->font is only ever
 * compared, never dereferenced. */

#define TICKER_WCACHE_SETS      64 /* must be a power of two */
#define TICKER_WCACHE_WAYS      2

typedef struct
{
   char *str;             /* source copy after the padded widths */
   unsigned *widths;      /* allocation base, also owns str and layout */
   font_data_t *font;     /* compared, never dereferenced */
   size_t num_chars;
   size_t len;            /* bytes in str */
   uint32_t hash;
   uint32_t generation;
   uint32_t last_use;     /* lookup sequence stamp for eviction */
   unsigned total_width;
   float font_scale;
   uint16_t capacity;     /* bytes reusable on eviction, zero for oversized blocks */
   bool has_vis;          /* laid out as drawn: see ticker_vis_t */
   /* Short keys and their advances fit here. Visual layout always
    * uses a separate, suitably aligned heap block. */
   unsigned local[16];
} ticker_wcache_entry_t;

/* Every character of the entry's string is one byte, so a run of
 * characters is a run of bytes */
#define TICKER_WCACHE_IS_BYTES(e) ((e)->len == (e)->num_chars)

#ifdef HAVE_LANGEXTRA
/* A line holding right-to-left text scrolls over the glyphs it draws,
 * laid out once when its entry is made: its widths, num_chars and
 * total_width are those of the drawn glyphs in reading order (right to
 * left for a right-to-left line), a mark counted with the glyph it
 * sits on. This sits in the allocation of the entry's str, after its
 * terminator, and is followed by unsigned offs[num + 1], the byte
 * offset of each drawn glyph left to right and then their end, and the
 * drawn bytes. */
typedef struct
{
   size_t num;            /* drawn glyphs */
   bool rtl;              /* read right to left */
} ticker_vis_t;

#define TICKER_VIS(e) ((const ticker_vis_t*)((e)->str \
      + (((e)->len + sizeof(size_t)) & ~(sizeof(size_t) - 1))))
#define TICKER_VIS_OFFS(v)   ((const unsigned*)((v) + 1))
#define TICKER_VIS_BYTES(v)  ((const char*)(TICKER_VIS_OFFS(v) + (v)->num + 1))

/* Kept out of line: the layout runs once per label and the writer only
 * for right-to-left labels, and neither belongs on the fall-through
 * path of gfx_animation_ticker_smooth() or ticker_wcache_get(). Follows
 * the RXML_NOINLINE precedent in libretro-common/formats/xml/rxml.c. */
#if defined(__OPTIMIZE_SIZE__)
#define TICKER_NOINLINE
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define TICKER_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define TICKER_NOINLINE __declspec(noinline)
#else
#define TICKER_NOINLINE
#endif
#endif

static ticker_wcache_entry_t ticker_wcache
      [TICKER_WCACHE_SETS][TICKER_WCACHE_WAYS];
static uint32_t ticker_wcache_seq = 0;
static const char ticker_default_spacer[] = TICKER_SPACER_DEFAULT;
static ticker_wcache_entry_t *ticker_spacer_entry;
static ticker_wcache_entry_t *ticker_period_entry;

/* FNV-1a for the spacers and ellipses, XXH64 for the labels */
static uint32_t ticker_wcache_hash(const char *s, size_t len)
{
   uint32_t h = 0x811c9dc5u;
   size_t   i;
   if (len >= 8)
      return (uint32_t)xxh64(s, len, 0);
   for (i = 0; i < len; i++)
      h = (h ^ (uint8_t)s[i]) * 0x01000193u;
   return h;
}

static void ticker_wcache_entry_clear(ticker_wcache_entry_t *e)
{
   if (e == ticker_spacer_entry)
      ticker_spacer_entry = NULL;
   if (e == ticker_period_entry)
      ticker_period_entry = NULL;
   if (e->widths && e->widths != e->local)
      free(e->widths);
   memset(e, 0, sizeof(*e));
}

static void ticker_wcache_flush(void)
{
   size_t i, j;
   for (i = 0; i < TICKER_WCACHE_SETS; i++)
      for (j = 0; j < TICKER_WCACHE_WAYS; j++)
         ticker_wcache_entry_clear(&ticker_wcache[i][j]);
}

#ifdef HAVE_LANGEXTRA
/* Lays out the line of an entry holding right-to-left text as it is
 * drawn. Every other line, and any failure, leaves the entry as typed. */
static TICKER_NOINLINE void ticker_wcache_layout(
      ticker_wcache_entry_t *e, size_t prefix)
{
   char          buf[FONT_LAYOUT_LINE_SIZE];
   bool          rtl   = false;
   size_t        i, n, cap, hdr, extra;
   unsigned      total = 0;
   const char   *p;
   unsigned     *block;
   ticker_vis_t *v;
   unsigned     *offs;
   unsigned     *widths;

   if (!(n = font_driver_layout_line(e->str, e->len, buf, sizeof(buf),
               &rtl)))
      return;

   /* Each character typed draws at most one */
   for (i = 0, cap = 0; i < n; i++)
      cap += ((buf[i] & 0xC0) != 0x80);
   if (cap > e->num_chars)
      return;
   /* Keep the original widths valid if layout fails after resizing. */
   extra  = sizeof(ticker_vis_t) + (2 * cap + 1) * sizeof(unsigned) + n;
   if ((size_t)-1 - prefix - e->len < sizeof(size_t) + extra)
      return;
   hdr = (e->len + sizeof(size_t)) & ~(sizeof(size_t) - 1);
   if (prefix + hdr + extra > e->capacity)
   {
      size_t size = prefix + hdr + extra;
      if (e->widths == e->local)
      {
         if (!(block = (unsigned*)malloc(size)))
            return;
         memcpy(block, e->local, prefix + e->len + 1);
      }
      else if (!(block = (unsigned*)realloc(e->widths, size)))
         return;
      e->widths   = block;
      e->str      = (char*)block + prefix;
      e->capacity = size <= UINT16_MAX ? (uint16_t)size : 0;
   }
   v         = (ticker_vis_t*)(e->str + hdr);
   offs      = (unsigned*)(v + 1);
   widths    = offs + cap + 1;

   /* A glyph with no advance, a mark, stays with the glyph before it.
    * Without a font every other glyph is one cell wide. */
   for (i = 0, p = buf; p < buf + n; p = utf8skip(p, 1))
   {
      int w = e->font
         ? font_driver_get_message_width(e->font, p, 1, e->font_scale)
         : !font_driver_is_mark(p, (size_t)(utf8skip(p, 1) - p));
      if (w < 0)
         return;
      if (w > 0 || !i)
      {
         offs[i]     = (unsigned)(p - buf);
         widths[i++] = 0;
      }
      widths[i - 1] += (unsigned)w;
      total         += (unsigned)w;
   }
   offs[i] = (unsigned)n;

   for (n = 0; n < i; n++)
      e->widths[n] = widths[rtl ? i - 1 - n : n];
   memcpy(offs + i + 1, buf, offs[i]);

   v->num         = i;
   v->rtl         = rtl;
   e->num_chars   = i;
   e->total_width = total;
   e->has_vis     = true;
}

/* Appends the drawn glyphs of v from reading-order glyph first, count
 * of them (at most v->num - first), to dst at *pos: one run of the
 * drawn bytes either way */
static INLINE void ticker_vis_run(const ticker_vis_t *v, unsigned first,
      unsigned count, char *dst, size_t dst_len, size_t *pos)
{
   size_t          a, b;
   const unsigned *offs   = TICKER_VIS_OFFS(v);
   const char     *bytes  = TICKER_VIS_BYTES(v);
   if (v->rtl)
   {
      a = offs[v->num - first - count];
      b = offs[v->num - first];
   }
   else
   {
      a = offs[first];
      b = offs[first + count];
   }
   if (b - a > dst_len - 1 - *pos)
   {
      b = a + (dst_len - 1 - *pos);
      while (b > a && (bytes[b] & 0xC0) == 0x80)
         b--;
   }
   memcpy(dst + *pos, bytes + a, b - a);
   *pos += b - a;
}

/* ticker_vis_run(), returning the glyphs' advances, from widths */
static unsigned ticker_vis_put(const ticker_vis_t *v,
      const unsigned *widths, unsigned first, unsigned count, char *dst,
      size_t dst_len, size_t *pos)
{
   size_t   i;
   unsigned width = 0;
   if (!count || first + count > v->num)
      return 0;
   for (i = first; i < first + count; i++)
      width += widths[i];
   ticker_vis_run(v, first, count, dst, dst_len, pos);
   return width;
}

/* Appends spacer characters first to first + count to dst at *pos,
 * last to first for a right-to-left line. Returns their advances. */
static unsigned ticker_vis_put_spacer(const char *spacer,
      const unsigned *widths, size_t num, bool rtl, unsigned first,
      unsigned count, char *dst, size_t dst_len, size_t *pos)
{
   unsigned i;
   unsigned width = 0;
   for (i = 0; i < count && first + count <= num; i++)
   {
      unsigned    j = rtl ? first + count - 1 - i : first + i;
      const char *c = utf8skip(spacer, j);
      size_t      k = (size_t)(utf8skip(c, 1) - c);
      if (k > dst_len - 1 - *pos)
         break;
      memcpy(dst + *pos, c, k);
      *pos  += k;
      width += widths[j];
   }
   return width;
}

/* Writes the ticker's pieces of a line holding right-to-left text,
 * drawn behind FONT_LRO so the reshaper does not lay them out again,
 * and turns its x offset to the left edge of what is drawn: the
 * offsets found run from the field's reading start, which is its
 * right edge for a right-to-left line. Pieces are given in reading
 * order; a bouncing ticker passes count2 and count3 0. */
static TICKER_NOINLINE void ticker_vis_write(
      gfx_animation_ctx_ticker_smooth_t *ticker,
      const ticker_wcache_entry_t *src, const unsigned *spacer_widths,
      size_t spacer_len, unsigned first1, unsigned count1,
      unsigned first2, unsigned count2, unsigned count3)
{
   const ticker_vis_t *v = TICKER_VIS(src);
   size_t   i;
   unsigned width = 0;
   size_t   pos   = sizeof(FONT_LRO) - 1;
   char    *dst   = ticker->dst_str;
   size_t   len   = ticker->dst_str_len;
   bool     mark  = false;

   if (len <= pos + 1)
   {
      if (len)
         dst[0] = '\0';
      return;
   }

   /* Read right to left, the first piece is drawn rightmost */
   if (v->rtl)
   {
      width += ticker_vis_put(v, src->widths, 0, count3, dst, len, &pos);
      width += ticker_vis_put_spacer(ticker->spacer, spacer_widths,
            spacer_len, true, first2, count2, dst, len, &pos);
      width += ticker_vis_put(v, src->widths, first1, count1, dst, len,
            &pos);
   }
   else
   {
      width += ticker_vis_put(v, src->widths, first1, count1, dst, len,
            &pos);
      width += ticker_vis_put_spacer(ticker->spacer, spacer_widths,
            spacer_len, false, first2, count2, dst, len, &pos);
      width += ticker_vis_put(v, src->widths, 0, count3, dst, len, &pos);
   }

   /* The mark only goes in front of a piece the reshaper would lay
    * out; any other piece is drawn as given anyway */
   for (i = sizeof(FONT_LRO) - 1; i < pos && !mark; i++)
      mark = (     ((unsigned char)dst[i] & 0xFE) == 0xD6
               || ((unsigned char)dst[i] & 0xFC) == 0xD8);
   if (mark)
      memcpy(dst, FONT_LRO, sizeof(FONT_LRO) - 1);
   else
   {
      pos -= sizeof(FONT_LRO) - 1;
      memmove(dst, dst + sizeof(FONT_LRO) - 1, pos);
   }
   dst[pos] = '\0';

   if (v->rtl && *ticker->x_offset + width <= ticker->field_width)
      *ticker->x_offset = ticker->field_width - *ticker->x_offset - width;
}

#endif

/* Returns the cached (or freshly computed and inserted) per
 * character width data for 'str' rendered with 'font' at
 * 'font_scale', or NULL on failure (empty string, allocation
 * failure, or the font driver reporting a negative width).
 * Failures are never cached. The returned entry remains valid
 * until the second-next lookup at the earliest; callers may
 * safely hold the results of two consecutive lookups. */
static ticker_wcache_entry_t *ticker_wcache_get(
      font_data_t *font, float font_scale, const char *str)
{
   size_t i;
   const char *str_ptr;
   ticker_wcache_entry_t *victim;
   size_t num_chars, prefix, size;
   unsigned *widths;
   unsigned total     = 0;
   size_t len         = strlen(str);
   uint32_t hash      = ticker_wcache_hash(str, len);
   uint32_t gen       = font_driver_get_generation();
   ticker_wcache_entry_t *set =
         ticker_wcache[hash & (TICKER_WCACHE_SETS - 1)];

   ticker_wcache_seq++;

   /* Lookup */
   for (i = 0; i < TICKER_WCACHE_WAYS; i++)
   {
      ticker_wcache_entry_t *e = &set[i];
      if (     (e->str)
            && (e->hash       == hash)
            && (e->font       == font)
            && (e->generation == gen)
            && (e->font_scale == font_scale)
            && (e->len        == len)
            && (memcmp(e->str, str, len) == 0))
      {
         e->last_use = ticker_wcache_seq;
         return e;
      }
   }

   /* Miss - compute widths exactly as the previous per-glyph
    * loop did, so rendered output is bit-identical */
   if ((num_chars = utf8len(str)) < 1)
      return NULL;

   /* A cache miss needs both the advances and a stable string key.
    * Align the string so an optional ticker_vis_t can follow it. */
   if (num_chars > ((size_t)-1 - (sizeof(size_t) - 1)) / sizeof(unsigned))
      return NULL;
   prefix = (num_chars * sizeof(unsigned) + sizeof(size_t) - 1)
         & ~(sizeof(size_t) - 1);
   if (len >= (size_t)-1 - prefix)
      return NULL;
   size = prefix + len + 1;

   /* Choose the least recently stamped way. The way
    * touched by the immediately preceding lookup carries the
    * previous sequence value and is therefore never selected */
   victim = &set[0];
   for (i = 1; i < TICKER_WCACHE_WAYS; i++)
      if (set[i].last_use < victim->last_use)
         victim = &set[i];

   /* Reuse similarly sized blocks while scrolling. Limit slack to
    * 64 bytes per way so one long title cannot pin a large allocation. */
   if (size <= sizeof(victim->local))
      widths = victim->local;
   else if (size <= victim->capacity && victim->capacity - size <= 64)
   {
      widths = victim->widths;
      size   = victim->capacity;
      victim->widths = NULL;
   }
   else if (!(widths = (unsigned*)malloc(size)))
      return NULL;
   ticker_wcache_entry_clear(victim);

   /* Without a font, as for the stepped ticker, a character is a cell */
   str_ptr = str;
   for (i = 0; i < num_chars; i++)
   {
      int glyph_width = font ? font_driver_get_message_width(
            font, str_ptr, 1, font_scale) : 1;

      if (glyph_width < 0)
      {
         if (widths != victim->local)
            free(widths);
         return NULL;
      }

      widths[i]  = (unsigned)glyph_width;
      total     += (unsigned)glyph_width;

      /* The cache key already gives us the byte limit. Match utf8skip
       * for short tails and malformed leads without stepping past NUL. */
      if (str + len - str_ptr >= 4 && (unsigned char)*str_ptr < 0xf8)
      {
         unsigned char c = (unsigned char)*str_ptr;
         str_ptr += c < 0xc0 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
      }
      else
         str_ptr = utf8skip(str_ptr, 1);
   }

   victim->str = (char*)widths + prefix;
   memcpy(victim->str, str, len + 1);

   victim->widths      = widths;
   victim->capacity    = size <= UINT16_MAX ? (uint16_t)size : 0;
   victim->font        = font;
   victim->num_chars   = num_chars;
   victim->len         = len;
   victim->hash        = hash;
   victim->generation  = gen;
   victim->last_use    = ticker_wcache_seq;
   victim->total_width = total;
   victim->font_scale  = font_scale;

#ifdef HAVE_LANGEXTRA
   ticker_wcache_layout(victim, prefix);
#endif

   return victim;
}

/* Borrow a fixed string's slot until eviction. The source lookup
 * already sampled the font generation for this frame. */
static INLINE const ticker_wcache_entry_t *ticker_wcache_literal(
      const ticker_wcache_entry_t *src, const char *literal,
      ticker_wcache_entry_t **slot)
{
   ticker_wcache_entry_t *e = *slot;

   if (e && e->font == src->font && e->generation == src->generation
         && e->font_scale == src->font_scale)
      e->last_use = ++ticker_wcache_seq;
   else
      *slot = ticker_wcache_get(src->font, src->font_scale, literal);
   return *slot;
}

#ifdef HAVE_LANGEXTRA
/* Spacer characters first to first + count to dst at *pos, last to
 * first for a right-to-left line */
static void ticker_cells_put_spacer(const char *spacer, bool rtl,
      size_t first, size_t count, char *dst, size_t dst_len, size_t *pos)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      const char *c = utf8skip(spacer, rtl ? first + count - 1 - i
            : first + i);
      size_t      k = (size_t)(utf8skip(c, 1) - c);
      if (!*c || k > dst_len - 1 - *pos)
         break;
      memcpy(dst + *pos, c, k);
      *pos += k;
   }
}

/* The stepped ticker of a selected label holding right-to-left text,
 * one cell per glyph of the whole line as drawn: 0 when every glyph
 * fits and the label is copied whole, 1 when a window of it is
 * written, behind FONT_LRO when the reshaper would lay it out again,
 * and -1 to step over the typed characters instead */
static TICKER_NOINLINE int ticker_stepped_rtl(
      gfx_animation_ctx_ticker_t *ticker)
{
   const ticker_wcache_entry_t *e   = ticker_wcache_get(NULL, 0.0f,
         ticker->str);
   const ticker_vis_t          *v;
   char                        *dst = ticker->s;
   size_t                       len = ticker->s_len;
   size_t                       pos = sizeof(FONT_LRO) - 1;
   size_t                       i;
   bool                         mark = false;

   if (!e || !e->has_vis)
      return -1;
   v = TICKER_VIS(e);
   if (v->num <= ticker->len)
   {
      utf8cpy(dst, len, ticker->str, (size_t)-1);
      return 0;
   }
   if (len <= pos + 1)
   {
      dst[0] = '\0';
      return 1;
   }

   if (ticker->type_enum == TICKER_TYPE_LOOP)
   {
      size_t o1, w1, o2, w2, o3, w3;
      gfx_animation_ticker_loop(ticker->idx, ticker->len, v->num,
            utf8len(ticker->spacer), &o1, &w1, &o2, &w2, &o3, &w3);
      /* Read right to left, the first piece is drawn rightmost */
      if (v->rtl)
      {
         if (w3)
            ticker_vis_run(v, 0, (unsigned)w3, dst, len, &pos);
         ticker_cells_put_spacer(ticker->spacer, true, o2, w2, dst, len,
               &pos);
         if (w1)
            ticker_vis_run(v, (unsigned)o1, (unsigned)w1, dst, len, &pos);
      }
      else
      {
         if (w1)
            ticker_vis_run(v, (unsigned)o1, (unsigned)w1, dst, len, &pos);
         ticker_cells_put_spacer(ticker->spacer, false, o2, w2, dst, len,
               &pos);
         if (w3)
            ticker_vis_run(v, 0, (unsigned)w3, dst, len, &pos);
      }
   }
   else
      ticker_vis_run(v, (unsigned)gfx_animation_ticker_generic(
               ticker->idx, v->num - ticker->len),
            (unsigned)ticker->len, dst, len, &pos);

   /* The mark only goes in front of a piece the reshaper would lay
    * out; any other piece is drawn as given anyway */
   for (i = sizeof(FONT_LRO) - 1; i < pos && !mark; i++)
      mark = (     ((unsigned char)dst[i] & 0xFE) == 0xD6
               || ((unsigned char)dst[i] & 0xFC) == 0xD8);
   if (mark)
      memcpy(dst, FONT_LRO, sizeof(FONT_LRO) - 1);
   else
   {
      pos -= sizeof(FONT_LRO) - 1;
      memmove(dst, dst + sizeof(FONT_LRO) - 1, pos);
   }
   dst[pos] = '\0';
   return 1;
}
#endif

/* Fixed-width scrolling only needs byte and character counts.
 * Check the final word against the end of the string so an ASCII
 * tail need not be counted one byte at a time. */
static INLINE size_t ticker_fixed_length(const char *s, size_t *bytes)
{
   const size_t mask = (size_t)-1 / 0xff * 0x80;
   size_t n = strlen(s);
   size_t i = 0;
   size_t count = n;
   *bytes = n;
   while (n - i >= sizeof(size_t))
   {
      size_t w;
      memcpy(&w, s + i, sizeof(w));
      if (w & mask)
         goto scan_bytes;
      i += sizeof(w);
   }
   if (i && i < n)
   {
      size_t w;
      memcpy(&w, s + n - sizeof(w), sizeof(w));
      if (!(w & mask))
         return n;
   }
scan_bytes:
   for (; i < n; i++)
      count -= ((unsigned char)s[i] & 0xc0) == 0x80;
   return count;
}

/* 'Fixed width' font version of gfx_animation_ticker_smooth() */
static bool gfx_animation_ticker_smooth_fw(
      gfx_animation_t *p_anim,
      gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text, bool filename)
{
   size_t src_str_len, bytes;
   unsigned glyph_width         = ticker->glyph_width;
   unsigned src_str_width       = 0;
   bool success                 = false;
   bool is_active               = false;

   /* Sanity check has already been performed by
    * gfx_animation_ticker_smooth() - no need to
    * repeat */

   /* Get length + width of src string */
   src_str_len = ticker_fixed_length(ticker->src_str, &bytes);
   if (src_str_len < 1)
      goto end;

   src_str_width = (unsigned)(src_str_len * glyph_width);

   /* If src string width is <= text field width, we
    * can just copy the entire string */
   if (src_str_width <= ticker->field_width)
   {
      if (text && bytes < ticker->dst_str_len)
         *text = ticker->src_str;
      else
         utf8cpy(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, src_str_len);
      if (ticker->dst_str_width)
         *ticker->dst_str_width = src_str_width;
      *ticker->x_offset         = 0;
      success                   = true;
      goto end;
   }

   /* If entry is not selected, just clip input string
    * and add '...' suffix */
   if (!ticker->selected)
   {
      size_t _len;
      unsigned num_chars    = 0;
      unsigned suffix_len   = 3;
      unsigned suffix_width = suffix_len * glyph_width;

      /* Sanity check */
      if (ticker->field_width < suffix_width)
         goto end;

      /* Determine number of characters to copy */
      num_chars = (ticker->field_width - suffix_width) / glyph_width;
      if (filename && num_chars >= 10 && ticker_filename(ticker->dst_str,
               ticker->dst_str_len, ticker->src_str, num_chars, NULL, src_str_len, NULL,
               bytes))
         goto fixed_done;
      /* Copy string segment + add suffix */
      _len = src_str_len == bytes
         ? ticker_cpy_bytes(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, num_chars)
         : utf8cpy(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, num_chars);
      if (_len + 4 <= ticker->dst_str_len)
      {
         ticker->dst_str[  _len] = '.';
         ticker->dst_str[++_len] = '.';
         ticker->dst_str[++_len] = '.';
         ticker->dst_str[++_len] = '\0';
      }
      else if (ticker->dst_str_len > 0)
         ticker->dst_str[ticker->dst_str_len - 1] = '\0';

fixed_done:
      if (ticker->dst_str_width)
         *ticker->dst_str_width = (num_chars * glyph_width) + suffix_width;
      *ticker->x_offset         = 0;
      success                   = true;
      goto end;
   }

   /* If we get this far, then a scrolling animation
    * is required... */

   /* Determine animation type */
   switch (ticker->type_enum)
   {
      case TICKER_TYPE_LOOP:
      {
         unsigned char_offset1 = 0;
         unsigned num_chars1   = 0;
         unsigned char_offset2 = 0;
         unsigned num_chars2   = 0;
         unsigned char_offset3 = 0;
         unsigned num_chars3   = 0;

         const char *spacer = ticker->spacer;
         size_t spacer_len = sizeof(TICKER_SPACER_DEFAULT) - 1;
         size_t spacer_bytes = spacer_len;
         unsigned spacer_flags;
         unsigned spacer_width;
         if (spacer)
            spacer_len = ticker_scan(spacer, &spacer_bytes, &spacer_flags);
         else
            spacer = TICKER_SPACER_DEFAULT;
         spacer_width = (unsigned)(spacer_len * glyph_width);
         if (!spacer_len)
            goto end;

         gfx_animation_ticker_smooth_loop_fw(
               ticker->idx,
               src_str_width, src_str_len, spacer_width, spacer_len,
               glyph_width, ticker->field_width,
               &char_offset1, &num_chars1,
               &char_offset2, &num_chars2,
               &char_offset3, &num_chars3,
               ticker->x_offset);

         /* The scans already establish when character offsets are bytes. */
         if (!(num_chars1 | num_chars2 | num_chars3))
            ticker->dst_str[0] = 0;
         else if (src_str_len == bytes && spacer_len == spacer_bytes)
            build_ticker_loop_bytes(
                  ticker->src_str, spacer,
                  char_offset1, num_chars1,
                  char_offset2, num_chars2,
                  char_offset3, num_chars3,
                  ticker->dst_str, ticker->dst_str_len);
         else
            build_ticker_loop_string(
                  ticker->src_str, spacer, spacer_len == spacer_bytes,
                  char_offset1, num_chars1,
                  char_offset2, num_chars2,
                  char_offset3, num_chars3,
                  ticker->dst_str, ticker->dst_str_len);

         if (ticker->dst_str_width)
            *ticker->dst_str_width = (num_chars1 + num_chars2 + num_chars3) * glyph_width;

         break;
      }
      case TICKER_TYPE_BOUNCE:
      default:
      {
         unsigned char_offset = 0;
         unsigned num_chars   = 0;

         gfx_animation_ticker_smooth_generic_fw(
               ticker->idx,
               src_str_width, src_str_len, glyph_width, ticker->field_width,
               &char_offset, &num_chars, ticker->x_offset);

         /* Copy required substring */
         if (src_str_len == bytes)
            ticker_cpy_bytes(ticker->dst_str, ticker->dst_str_len,
                  ticker->src_str + char_offset, num_chars);
         else if (num_chars > 0)
            utf8cpy(
                  ticker->dst_str, ticker->dst_str_len,
                  utf8skip(ticker->src_str, char_offset), num_chars);
         else
            ticker->dst_str[0] = '\0';

         if (ticker->dst_str_width)
            *ticker->dst_str_width = num_chars * glyph_width;

         break;
      }
   }

   success                  = true;
   is_active                = true;
   p_anim->flags           |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;

end:
   if (!success)
   {
      *ticker->x_offset = 0;
      if (ticker->dst_str_width)
         *ticker->dst_str_width = 0;

      if (ticker->dst_str_len > 0)
         ticker->dst_str[0] = '\0';
   }

   return is_active;
}

static bool ticker_smooth_view(gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text, bool filename)
{
   size_t src_str_len           = 0;
   unsigned src_str_width       = 0;
   const unsigned *src_char_widths    = NULL;
   const ticker_wcache_entry_t *src_entry    = NULL;
   bool success                 = false;
   bool is_active               = false;
   gfx_animation_t *p_anim      = &anim_st;

   if (text)
      *text = ticker->dst_str;

   /* Sanity check */
   if (    (!ticker->src_str || !*ticker->src_str)
       || (ticker->dst_str_len < 1)
       || (ticker->field_width < 1)
       || (!ticker->font && (ticker->glyph_width < 1)))
      goto end;

   /* If we are using a fixed width font (ticker->font == NULL),
    * switch to optimised code path */
   if (!ticker->font)
      return gfx_animation_ticker_smooth_fw(p_anim, ticker, text, filename);

   /* Get the display width of each character in the src
    * string + total width (cached across frames) */
   if (!(src_entry = ticker_wcache_get(
         ticker->font, ticker->font_scale, ticker->src_str)))
      goto end;

   src_str_len     = src_entry->num_chars;
   src_char_widths = src_entry->widths;
   src_str_width   = src_entry->total_width;

   /* If total src string width is <= text field width, we
    * can just copy the entire string */
   if (src_str_width <= ticker->field_width)
   {
      if (text && src_entry->len < ticker->dst_str_len)
         *text = ticker->src_str;
      else if (TICKER_WCACHE_IS_BYTES(src_entry))
         ticker_cpy_bytes(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, src_entry->len);
      else
         utf8cpy(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, (size_t)-1);

      if (ticker->dst_str_width)
         *ticker->dst_str_width = src_str_width;
      *ticker->x_offset = 0;
      success = true;
      goto end;
   }

   /* If entry is not selected, just clip input string
    * and add '...' suffix */
   if (!ticker->selected)
   {
      size_t _len;
      unsigned text_width;
      unsigned current_width = 0;
      unsigned num_chars     = 0;
      unsigned period_width;
      const ticker_wcache_entry_t *period_entry =
            ticker_wcache_literal(src_entry, ".", &ticker_period_entry);

      /* Sanity check */
      if (!period_entry)
         goto end;

      period_width = period_entry->total_width;

      if (ticker->field_width < (3 * period_width))
         goto end;

      /* Determine number of characters to copy */
      text_width = ticker->field_width - (3 * period_width);

      if (filename && text_width >= 10 * period_width &&
            ticker_filename(ticker->dst_str, ticker->dst_str_len, ticker->src_str,
               text_width, src_char_widths, src_str_len, &current_width, src_entry->len))
         goto variable_done;

      for (;;)
      {
         current_width += src_char_widths[num_chars];

         if (current_width > text_width)
         {
            /* Have to go back one in order to get 'actual'
             * value for dst_str_width */
            current_width -= src_char_widths[num_chars];
            break;
         }

         num_chars++;
      }

      /* Copy string segment + add suffix */
      _len = TICKER_WCACHE_IS_BYTES(src_entry)
         ? ticker_cpy_bytes(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, num_chars)
         : utf8cpy(ticker->dst_str, ticker->dst_str_len,
               ticker->src_str, num_chars);
      if (_len + 4 <= ticker->dst_str_len)
      {
         ticker->dst_str[  _len] = '.';
         ticker->dst_str[++_len] = '.';
         ticker->dst_str[++_len] = '.';
         ticker->dst_str[++_len] = '\0';
      }
      else if (ticker->dst_str_len > 0)
         ticker->dst_str[ticker->dst_str_len - 1] = '\0';

variable_done:
      if (ticker->dst_str_width)
         *ticker->dst_str_width = current_width + (3 * period_width);
      *ticker->x_offset = 0;
      success = true;
      goto end;
   }

   /* If we get this far, then a scrolling animation
    * is required... */

   /* Use default spacer, if none is provided */
   if (!ticker->spacer)
      ticker->spacer = ticker_default_spacer;

   /* Determine animation type */
   switch (ticker->type_enum)
   {
      case TICKER_TYPE_LOOP:
      {
         unsigned char_offset1 = 0;
         unsigned num_chars1   = 0;
         unsigned char_offset2 = 0;
         unsigned num_chars2   = 0;
         unsigned char_offset3 = 0;
         unsigned num_chars3   = 0;

         const ticker_wcache_entry_t *spacer_entry =
               ticker->spacer == ticker_default_spacer
               ? ticker_wcache_literal(src_entry, ticker_default_spacer,
                     &ticker_spacer_entry)
               : ticker_wcache_get(ticker->font, ticker->font_scale, ticker->spacer);
         if (!spacer_entry)
            goto end;

         gfx_animation_ticker_smooth_loop(
               ticker->idx,
               src_char_widths, src_str_len,
               spacer_entry->widths, spacer_entry->num_chars,
               src_str_width, spacer_entry->total_width, ticker->field_width,
               &char_offset1, &num_chars1,
               &char_offset2, &num_chars2,
               &char_offset3, &num_chars3,
               ticker->x_offset, ticker->dst_str_width);

         if (!(num_chars1 | num_chars2 | num_chars3))
            ticker->dst_str[0] = '\0';
         else if (TICKER_WCACHE_IS_BYTES(src_entry)
               && TICKER_WCACHE_IS_BYTES(spacer_entry))
            build_ticker_loop_bytes(
                  ticker->src_str, ticker->spacer,
                  char_offset1, num_chars1,
                  char_offset2, num_chars2,
                  char_offset3, num_chars3,
                  ticker->dst_str, ticker->dst_str_len);
#ifdef HAVE_LANGEXTRA
         /* A line holding right-to-left text scrolls over what it
          * draws */
         else if (src_entry->has_vis)
            ticker_vis_write(ticker, src_entry, spacer_entry->widths,
                  spacer_entry->num_chars, char_offset1, num_chars1, char_offset2,
                  num_chars2, num_chars3);
#endif
         else
            build_ticker_loop_string(
               ticker->src_str, ticker->spacer, TICKER_WCACHE_IS_BYTES(spacer_entry),
               char_offset1, num_chars1,
               char_offset2, num_chars2,
               char_offset3, num_chars3,
               ticker->dst_str, ticker->dst_str_len);

         break;
      }
      case TICKER_TYPE_BOUNCE:
      default:
      {
         unsigned char_offset = 0;
         unsigned num_chars   = 0;

         gfx_animation_ticker_smooth_generic(
               ticker->idx,
               src_char_widths, src_str_len,
               src_str_width, ticker->field_width,
               &char_offset, &num_chars,
               ticker->x_offset, ticker->dst_str_width);

         /* Copy required substring */
         if (TICKER_WCACHE_IS_BYTES(src_entry))
            ticker_cpy_bytes(ticker->dst_str, ticker->dst_str_len,
                  ticker->src_str + char_offset, num_chars);
#ifdef HAVE_LANGEXTRA
         else if (src_entry->has_vis)
            ticker_vis_write(ticker, src_entry, NULL, 0,
                  char_offset, num_chars, 0, 0, 0);
#endif
         else if (num_chars > 0)
            utf8cpy(
                  ticker->dst_str, ticker->dst_str_len,
                  utf8skip(ticker->src_str, char_offset), num_chars);
         else
            ticker->dst_str[0] = '\0';

         break;
      }
   }

   success                  = true;
   is_active                = true;
   p_anim->flags           |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;

end:
   /* Width arrays are owned by the cache - nothing to free */
   if (!success)
   {
      *ticker->x_offset = 0;
      if (ticker->dst_str_width)
         *ticker->dst_str_width = 0;

      if (ticker->dst_str_len > 0)
         ticker->dst_str[0] = '\0';
   }

   return is_active;
}

bool gfx_animation_ticker_smooth_view(gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text)
{
   return ticker_smooth_view(ticker, text, false);
}

bool gfx_animation_ticker_smooth_filename(gfx_animation_ctx_ticker_smooth_t *ticker,
      const char **text)
{
   return ticker_smooth_view(ticker, text, true);
}

bool gfx_animation_ticker_smooth(gfx_animation_ctx_ticker_smooth_t *ticker)
{
   return gfx_animation_ticker_smooth_view(ticker, NULL);
}

static bool gfx_animation_kill_by_tag_in(gfx_animation_t *p_anim,
      uintptr_t *tag)
{
   unsigned i;

   if (!tag || *tag == (uintptr_t)-1)
      return false;

   if (p_anim->flags & GFX_ANIM_FLAG_IN_UPDATE)
   {
      /* Callbacks can cancel both active and newly queued tweens.
       * Keep active entries in place until the update loop ends. */
      for (i = 0; i < p_anim->list_size.count; i++)
      {
         struct tween *t = &p_anim->list[i];
         if (t->tag == *tag)
         {
            t->deleted     = true;
            p_anim->flags |= GFX_ANIM_FLAG_PENDING_DELETES;
         }
      }
      gfx_animation_compact(p_anim->pending, &p_anim->pending_size, tag);
   }
   else
      gfx_animation_compact(p_anim->list, &p_anim->list_size, tag);

   return true;
}

bool gfx_animation_kill_by_tag(uintptr_t *tag)
{
   return gfx_animation_kill_by_tag_in(&anim_st, tag);
}

bool gfx_animation_kill_widget_by_tag(uintptr_t *tag)
{
   return gfx_animation_kill_by_tag_in(anim_widgets, tag);
}

#define GFX_LINE_TICKER_MAX_LINES 256
#define TICKER_LCACHE_SETS 8
#define TICKER_LCACHE_WAYS 2

typedef struct
{
   const char *start;
   size_t len;
} ticker_line_t;

typedef struct
{
   ticker_line_t *lines;
   char *str;
   char *wrapped;
   font_data_t *font;
   size_t str_len;
   size_t num_lines;
   size_t wrapped_len;
   size_t line_len;
   size_t wrap_capacity;
   uint32_t hash;
   uint32_t generation;
   uint32_t last_use;
   float font_scale;
   int wideglyph_width;
   bool wideglyph;
} ticker_lcache_entry_t;

static ticker_lcache_entry_t ticker_lcache
      [TICKER_LCACHE_SETS][TICKER_LCACHE_WAYS];
static uint32_t ticker_lcache_seq;

static void ticker_lcache_flush(void)
{
   size_t i, j;
   for (i = 0; i < TICKER_LCACHE_SETS; i++)
      for (j = 0; j < TICKER_LCACHE_WAYS; j++)
      {
         free(ticker_lcache[i][j].lines);
         memset(&ticker_lcache[i][j], 0, sizeof(ticker_lcache[i][j]));
      }
}

/* The line views of a layout the cache does not take, until the next one */
static ticker_line_t ticker_line_scratch[GFX_LINE_TICKER_MAX_LINES];

/* Owns source text and line views; oversized layouts use caller scratch. */
static const ticker_lcache_entry_t *ticker_lcache_get(
      font_data_t *font, float font_scale, const char *str,
      size_t src_len, size_t wrap_capacity, size_t line_len,
      int wideglyph_width, bool wideglyph, const char *wrapped)
{
   const char *p;
   size_t i, num_lines = 1, wrapped_len, storage_len;
   uint32_t hash, generation;
   ticker_lcache_entry_t *set, *victim;
   ticker_line_t *lines;
   char *owned_str, *owned_wrapped;

   if (src_len + 11 > PATH_MAX_LENGTH
         || wrap_capacity > PATH_MAX_LENGTH)
      return NULL;
   hash       = ticker_wcache_hash(str, src_len);
   generation = font_driver_get_generation();
   set        = ticker_lcache[hash & (TICKER_LCACHE_SETS - 1)];
   victim     = &set[0];
   ticker_lcache_seq++;
   for (i = 0; i < TICKER_LCACHE_WAYS; i++)
   {
      ticker_lcache_entry_t *e = &set[i];
      if (e->str && e->hash == hash && e->font == font
            && e->generation == generation && e->font_scale == font_scale
            && e->line_len == line_len && e->wrap_capacity == wrap_capacity
            && e->wideglyph_width == wideglyph_width
            && e->wideglyph == wideglyph && e->str_len == src_len
            && memcmp(e->str, str, src_len) == 0)
      {
         e->last_use = ticker_lcache_seq;
         return e;
      }
      if (e->last_use < victim->last_use)
         victim = e;
   }
   if (!wrapped || !*wrapped)
      return NULL;
   wrapped_len = strlen(wrapped);
   for (p = wrapped; *p; p++)
      if (*p == '\n')
         num_lines++;
   storage_len = num_lines * sizeof(*lines) + src_len + 1 + wrapped_len + 1;
   if (num_lines > GFX_LINE_TICKER_MAX_LINES
         || storage_len > PATH_MAX_LENGTH * 4
         || !(lines = (ticker_line_t*)malloc(storage_len)))
      return NULL;
   owned_str     = (char*)(lines + num_lines);
   owned_wrapped = owned_str + src_len + 1;
   memcpy(owned_str, str, src_len + 1);
   memcpy(owned_wrapped, wrapped, wrapped_len + 1);
   p = owned_wrapped;
   for (i = 0; i < num_lines; i++)
   {
      const char *nl = strchr(p, '\n');
      lines[i].start = p;
      lines[i].len   = nl ? (size_t)(nl - p) : strlen(p);
      if (nl)
         p = nl + 1;
   }
   free(victim->lines);
   victim->lines           = lines;
   victim->str             = owned_str;
   victim->wrapped         = owned_wrapped;
   victim->font            = font;
   victim->str_len         = src_len;
   victim->num_lines       = num_lines;
   victim->wrapped_len     = wrapped_len;
   victim->line_len        = line_len;
   victim->wrap_capacity   = wrap_capacity;
   victim->hash            = hash;
   victim->generation      = generation;
   victim->last_use        = ticker_lcache_seq;
   victim->font_scale      = font_scale;
   victim->wideglyph_width = wideglyph_width;
   victim->wideglyph       = wideglyph;
   return victim;
}

static size_t gfx_animation_line_ticker_loop(uint64_t idx,
      size_t line_len, size_t num_lines)
{
   size_t line_ticks    = MAX((size_t)1, TICKER_LINE_DISPLAY_TICKS(line_len));
   size_t ticker_period = num_lines + 1;
   size_t phase         = (idx / line_ticks) % ticker_period;
   /* In this case, line_offset is simply equal to the phase */
   return phase;
}

static size_t gfx_animation_line_ticker_generic(uint64_t idx,
      size_t line_len, size_t max_lines, size_t num_lines)
{
   size_t line_ticks    = MAX((size_t)1, TICKER_LINE_DISPLAY_TICKS(line_len));
   /* Note: This function is only called if num_lines > max_lines */
   size_t excess_lines  = num_lines - max_lines;
   /* Ticker will pause for one line duration when the first
    * or last line is reached (this is mostly required for the
    * case where num_lines == (max_lines + 1), since otherwise
    * the text flicks rapidly up and down in disconcerting
    * fashion...) */
   size_t ticker_period = (excess_lines * 2) + 2;
   size_t phase         = (idx / line_ticks) % ticker_period;

   /* Pause on first line */
   if (phase > 0)
      phase--;
   /* Pause on last line */
   if (phase > excess_lines)
      phase--;

   /* Lines scrolling upwards */
   if (phase <= excess_lines)
      return phase;
   /* Lines scrolling downwards */
   return (excess_lines * 2) - phase;
}

/* A fitting cached layout already includes its terminating byte. */
static void ticker_copy_wrapped(char *dst, size_t capacity,
      const char *wrapped, const ticker_lcache_entry_t *layout)
{
   if (layout && layout->wrapped_len < capacity)
      memcpy(dst, wrapped, layout->wrapped_len + 1);
   else
      strlcpy(dst, wrapped, capacity);
}

bool gfx_animation_line_ticker(gfx_animation_t *p_anim, gfx_animation_ctx_line_ticker_t *line_ticker)
{
   const ticker_lcache_entry_t *layout = NULL;
   const char *wrapped_str      = NULL;
   size_t wrapped_str_len       = 0;
   size_t line_ticker_str_len   = 0;
   size_t line_offset           = 0;
   size_t total_lines           = 0;
   bool ret                     = false;
   bool is_active               = false;

   /* Sanity check */
   if (!line_ticker)
      return false;
   if (    (!line_ticker->str || !*line_ticker->str)
       || (line_ticker->line_len  < 1)
       || (line_ticker->max_lines < 1)
       || (line_ticker->len       < 1)
       || !line_ticker->wrap_scratch
       || !line_ticker->wrap_scratch_cap)
      goto end;

   /* Line wrap input string */
   line_ticker_str_len = strlen(line_ticker->str);
   wrapped_str_len     = line_ticker_str_len + 1 + 10; /* 10 bytes use for inserting '\n' */
   layout = ticker_lcache_get(NULL, 1.0f, line_ticker->str,
         line_ticker_str_len, wrapped_str_len, line_ticker->line_len,
         100, false, NULL);
   if (!layout)
   {
      if (wrapped_str_len > *line_ticker->wrap_scratch_cap)
      {
         char *grown = (char*)realloc(*line_ticker->wrap_scratch, wrapped_str_len);
         if (!grown)
            goto end;
         *line_ticker->wrap_scratch     = grown;
         *line_ticker->wrap_scratch_cap = wrapped_str_len;
      }
      wrapped_str         = *line_ticker->wrap_scratch;

      (*line_ticker->wrap_scratch)[0] = '\0';

      word_wrap(
            *line_ticker->wrap_scratch,
            wrapped_str_len,
            line_ticker->str,
            line_ticker_str_len,
            (int)line_ticker->line_len,
            100, 0);

      if (!wrapped_str || !*wrapped_str)
         goto end;

      layout = ticker_lcache_get(NULL, 1.0f, line_ticker->str,
            line_ticker_str_len, wrapped_str_len, line_ticker->line_len,
            100, false, wrapped_str);
   }
   if (layout)
   {
      wrapped_str = layout->wrapped;
      total_lines = layout->num_lines;
   }
   else
   {
      /* Only scan the wrapped text here if caching failed. */
      size_t slen      = strlen(wrapped_str);
      const char *p    = wrapped_str;
      size_t remaining = slen;
      total_lines      = 1;

      while (remaining > 0)
      {
         const char *nl = (const char *)memchr(p, '\n', remaining);
         if (!nl)
            break;
         total_lines++;
         nl++;
         remaining -= (size_t)(nl - p);
         p = nl;
      }
   }

   /* Check whether total number of lines fits within
    * the set limit */
   if (total_lines <= line_ticker->max_lines)
   {
      ticker_copy_wrapped(line_ticker->s, line_ticker->len,
            wrapped_str, layout);
      ret = true;
      goto end;
   }

   /* Determine offset of first line in wrapped string */
   switch (line_ticker->type_enum)
   {
      case TICKER_TYPE_LOOP:
         line_offset = gfx_animation_line_ticker_loop(
               line_ticker->idx,
               line_ticker->line_len,
               total_lines);
         break;
      case TICKER_TYPE_BOUNCE:
      default:
         line_offset = gfx_animation_line_ticker_generic(
               line_ticker->idx,
               line_ticker->line_len,
               line_ticker->max_lines,
               total_lines);
         break;
   }

   /* Build output string from required lines */
   if (layout)
   {
      size_t first = line_offset < total_lines ? line_offset : total_lines - 1;
      size_t available = total_lines - first;
      size_t count = line_ticker->max_lines < available
            ? line_ticker->max_lines : available;
      const ticker_line_t *last = &layout->lines[first + count - 1];
      const char *end_p = count < available ? last->start + last->len
            : wrapped_str + layout->wrapped_len;
      size_t copy_len = (size_t)(end_p - layout->lines[first].start);
      if (copy_len >= line_ticker->len)
         copy_len = line_ticker->len - 1;
      memcpy(line_ticker->s, layout->lines[first].start, copy_len);
      line_ticker->s[copy_len] = '\0';
   }
   else
   {
      const char *p    = wrapped_str;
      size_t remaining = strlen(wrapped_str);
      size_t cur_line  = 0;

      /* Skip to the starting line */
      while (cur_line < line_offset && remaining > 0)
      {
         const char *nl = (const char *)memchr(p, '\n', remaining);
         if (!nl)
            break;
         nl++;
         remaining -= (size_t)(nl - p);
         p = nl;
         cur_line++;
      }

      /* Find the end of the visible window */
      {
         const char *end_p    = p;
         size_t end_remaining = remaining;
         size_t lines_found   = 0;

         while (lines_found < line_ticker->max_lines && end_remaining > 0)
         {
            const char *nl = (const char *)memchr(end_p, '\n', end_remaining);
            if (!nl)
            {
               end_p = end_p + end_remaining;
               break;
            }
            lines_found++;
            if (lines_found >= line_ticker->max_lines)
            {
               end_p = nl;
               break;
            }
            nl++;
            end_remaining -= (size_t)(nl - end_p);
            end_p = nl;
         }

         /* Single memcpy for the whole block */
         {
            size_t copy_len = (size_t)(end_p - p);
            size_t max_copy = line_ticker->len - 1;
            if (copy_len > max_copy)
               copy_len = max_copy;
            memcpy(line_ticker->s, p, copy_len);
            line_ticker->s[copy_len] = '\0';
         }
      }
   }

   ret                      = true;
   is_active                = true;
   p_anim->flags           |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;

end:
   if (!ret)
      if (line_ticker->len > 0)
         line_ticker->s[0] = '\0';

   return is_active;
}

static void gfx_animation_set_line_smooth_fade_parameters(
      bool scroll_up,
      size_t scroll_ticks, size_t line_phase, size_t line_height,
      size_t num_lines, size_t num_display_lines, size_t line_offset,
      float y_offset,
      size_t *top_fade_line_offset,
      float *top_fade_y_offset, float *top_fade_alpha,
      size_t *bottom_fade_line_offset,
      float *bottom_fade_y_offset, float *bottom_fade_alpha)
{
   /* When a line fades out, alpha transitions from
    * 1 to 0 over the course of one half of the
    * scrolling line height. When a line fades in,
    * it's the other way around */
   float fade_out_alpha     = ((float)scroll_ticks - ((float)line_phase * 2.0f)) / (float)scroll_ticks;
   float fade_in_alpha      = -1.0f * fade_out_alpha;
   if (fade_out_alpha < 0.0f)
      fade_out_alpha        = 0.0f;
   if (fade_in_alpha  < 0.0f)
      fade_in_alpha         = 0.0f;

   *top_fade_line_offset    = (line_offset > 0) ? line_offset - 1 : num_lines;
   *top_fade_y_offset       = y_offset - (float)line_height;
   if (scroll_up)
   {
      *top_fade_alpha       = fade_out_alpha;
      *bottom_fade_alpha    = fade_in_alpha;
   }
   else
   {
      *top_fade_alpha       = fade_in_alpha;
      *bottom_fade_alpha    = fade_out_alpha;
   }
   *bottom_fade_line_offset = line_offset + num_display_lines;
   *bottom_fade_y_offset    = y_offset + (float)(line_height * num_display_lines);
}

static void gfx_animation_set_line_smooth_fade_parameters_default(
      size_t *top_fade_line_offset, float *top_fade_y_offset, float *top_fade_alpha,
      size_t *bottom_fade_line_offset, float *bottom_fade_y_offset, float *bottom_fade_alpha)
{
   *top_fade_line_offset    = 0;
   *top_fade_y_offset       = 0.0f;
   *top_fade_alpha          = 0.0f;

   *bottom_fade_line_offset = 0;
   *bottom_fade_y_offset    = 0.0f;
   *bottom_fade_alpha       = 0.0f;
}


static void gfx_animation_line_ticker_smooth_generic(uint64_t idx,
      bool fade_enabled, size_t line_len, size_t line_height,
      size_t max_display_lines, size_t num_lines,
      size_t *num_display_lines, size_t *line_offset,
      float *y_offset,
      bool *fade_active,
      size_t *top_fade_line_offset, float *top_fade_y_offset,
      float *top_fade_alpha,
      size_t *bottom_fade_line_offset, float *bottom_fade_y_offset,
      float *bottom_fade_alpha)
{
   size_t scroll_ticks  = TICKER_LINE_SMOOTH_SCROLL_TICKS(line_len);
   /* Note: This function is only called if num_lines > max_display_lines */
   size_t excess_lines  = num_lines - max_display_lines;
   /* Ticker will pause for one line duration when the first
    * or last line is reached */
   size_t ticker_period = ((excess_lines * 2) + 2) * scroll_ticks;
   size_t phase         = idx % ticker_period;
   size_t line_phase    = 0;
   bool pause           = false;
   bool scroll_up       = true;

   if (phase >= scroll_ticks)
      phase            -= scroll_ticks;
   else
   {
      /* Pause on first line */
      pause             = true;
      phase             = 0;
   }

   /* Pause on last line and change direction */
   if (phase >= excess_lines * scroll_ticks)
   {
      scroll_up = false;

      if (phase < (excess_lines + 1) * scroll_ticks)
      {
         pause = true;
         phase = 0;
      }
      else
         phase -= (excess_lines + 1) * scroll_ticks;
   }

   line_phase = phase % scroll_ticks;

   if (pause)
   {
      /* Static display of max_display_lines
       * (no animation) */
      *num_display_lines = max_display_lines;
      *y_offset          = 0.0f;
      *fade_active       = false;
      *line_offset       = scroll_up ? 0 : excess_lines;
   }
   else if (line_phase == 0)
   {
      /* Static display of max_display_lines
       * (no animation) */
      *num_display_lines = max_display_lines;
      *y_offset          = 0.0f;
      *fade_active       = false;
      *line_offset       = scroll_up ? (phase / scroll_ticks) : (excess_lines - (phase / scroll_ticks));
   }
   else
   {
      /* Scroll animation is active */
      *num_display_lines = (max_display_lines > 1) ? max_display_lines - 1 : 1;
      *fade_active       = fade_enabled;

      if (scroll_up)
      {
         *line_offset    = (phase / scroll_ticks) + 1;
         *y_offset       = (float)line_height * (float)(scroll_ticks - line_phase) / (float)scroll_ticks;
      }
      else
      {
         *line_offset    = excess_lines - (phase / scroll_ticks);
         *y_offset       = (float)line_height * (1.0f - (float)(scroll_ticks - line_phase) / (float)scroll_ticks);
      }

      /* Set fade parameters if fade animation is active */
      if (*fade_active)
         gfx_animation_set_line_smooth_fade_parameters(
               scroll_up, scroll_ticks, line_phase, line_height,
               num_lines, *num_display_lines, *line_offset, *y_offset,
               top_fade_line_offset, top_fade_y_offset, top_fade_alpha,
               bottom_fade_line_offset, bottom_fade_y_offset, bottom_fade_alpha);
   }

   /* Set 'default' fade parameters if fade animation
    * is inactive */
   if (!*fade_active)
      gfx_animation_set_line_smooth_fade_parameters_default(
            top_fade_line_offset, top_fade_y_offset, top_fade_alpha,
            bottom_fade_line_offset, bottom_fade_y_offset, bottom_fade_alpha);
}


static void gfx_animation_line_ticker_smooth_loop(uint64_t idx,
      bool fade_enabled, size_t line_len, size_t line_height,
      size_t max_display_lines, size_t num_lines,
      size_t *num_display_lines, size_t *line_offset, float *y_offset,
      bool *fade_active,
      size_t *top_fade_line_offset, float *top_fade_y_offset, float *top_fade_alpha,
      size_t *bottom_fade_line_offset, float *bottom_fade_y_offset, float *bottom_fade_alpha)
{
   size_t scroll_ticks  = TICKER_LINE_SMOOTH_SCROLL_TICKS(line_len);
   size_t ticker_period = (num_lines + 1) * scroll_ticks;
   size_t phase         = idx % ticker_period;
   size_t line_phase    = phase % scroll_ticks;

   *line_offset         = phase / scroll_ticks;

   if (line_phase == (scroll_ticks - 1))
   {
      /* Static display of max_display_lines
       * (no animation) */
      *num_display_lines = max_display_lines;
      *fade_active       = false;
   }
   else
   {
      *num_display_lines = (max_display_lines > 1) ? max_display_lines - 1 : 1;
      *fade_active       = fade_enabled;
   }

   *y_offset             = (float)line_height * (float)(scroll_ticks - line_phase) / (float)scroll_ticks;

   /* Set fade parameters */
   if (*fade_active)
      gfx_animation_set_line_smooth_fade_parameters(
            true, scroll_ticks, line_phase, line_height,
            num_lines, *num_display_lines, *line_offset, *y_offset,
            top_fade_line_offset, top_fade_y_offset, top_fade_alpha,
            bottom_fade_line_offset, bottom_fade_y_offset, bottom_fade_alpha);
   else
      gfx_animation_set_line_smooth_fade_parameters_default(
            top_fade_line_offset, top_fade_y_offset, top_fade_alpha,
            bottom_fade_line_offset, bottom_fade_y_offset, bottom_fade_alpha);
}

bool gfx_animation_line_ticker_smooth(gfx_animation_t *p_anim, gfx_animation_ctx_line_ticker_smooth_t *line_ticker)
{
   char wrapped_buf[PATH_MAX_LENGTH];
   const char *wrapped_str = wrapped_buf;
   const ticker_lcache_entry_t *layout = NULL;
   const char *wideglyph_str      = NULL;
   size_t line_ticker_src_len     = 0;
   size_t wrapped_str_len         = 0;
   int glyph_width                = 0;
   int glyph_height               = 0;
   size_t line_len                = 0;
   size_t max_display_lines       = 0;
   size_t num_display_lines       = 0;
   size_t line_offset             = 0;
   size_t top_fade_line_offset    = 0;
   size_t bottom_fade_line_offset = 0;
   bool fade_active               = false;
   int wideglyph_width            = 100;

   const ticker_line_t *lines     = ticker_line_scratch;
   size_t num_lines               = 0;

   size_t (*word_wrap_func)(char *dst, size_t dst_size,
         const char *src, size_t src_len,
         int line_width, int wideglyph_width, unsigned max_lines);

   /* Sanity check */
   if (!line_ticker)
      return false;

   if (  !line_ticker->font
       || (!line_ticker->src_str || !*line_ticker->src_str)
       || (VIDEO_SCALE_W(line_ticker->field_dims) < 1)
       || (VIDEO_SCALE_H(line_ticker->field_dims) < 1))
   {
      if (line_ticker->dst_str_len > 0)
         line_ticker->dst_str[0] = '\0';

      if (line_ticker->fade_enabled)
      {
         if (line_ticker->top_fade_str_len > 0)
            line_ticker->top_fade_str[0] = '\0';

         if (line_ticker->bottom_fade_str_len > 0)
            line_ticker->bottom_fade_str[0] = '\0';

         *line_ticker->top_fade_alpha = 0.0f;
         *line_ticker->bottom_fade_alpha = 0.0f;
      }

      return false;
   }

   /* Get font dimensions */
   if ((glyph_width = font_driver_get_message_width(
         line_ticker->font, "a", 1, line_ticker->font_scale)) <= 0)
      goto fail;

   if ((wideglyph_str = msg_hash_get_wideglyph_str()))
   {
      int new_glyph_width = font_driver_get_message_width(
         line_ticker->font, wideglyph_str, strlen(wideglyph_str),
         line_ticker->font_scale);

      if (new_glyph_width > 0)
         wideglyph_width  = new_glyph_width * 100 / glyph_width;
      word_wrap_func      = word_wrap_wideglyph;
   }
   else
      word_wrap_func      = word_wrap;

   /* > Height */
   if ((glyph_height = (int)roundf(line_ticker->font->metrics.height
               * line_ticker->font_scale)) <= 0)
      goto fail;

   /* Determine line wrap parameters */
   line_len          = (size_t)(VIDEO_SCALE_W(line_ticker->field_dims)
         / glyph_width);
   max_display_lines = (size_t)(VIDEO_SCALE_H(line_ticker->field_dims)
         / glyph_height);

   if ((line_len < 1) || (max_display_lines < 1))
      goto fail;

   /* Line wrap input string */
   line_ticker_src_len = strlen(line_ticker->src_str);
   wrapped_str_len     = sizeof(wrapped_buf);

   if (line_ticker_src_len + 11 > wrapped_str_len)
      goto fail;

   layout = ticker_lcache_get(line_ticker->font, line_ticker->font_scale,
         line_ticker->src_str, line_ticker_src_len, wrapped_str_len,
         line_len, wideglyph_width, wideglyph_str != NULL, NULL);
   if (!layout)
   {
      wrapped_buf[0] = '\0';

      (word_wrap_func)(
            wrapped_buf,
            wrapped_str_len,
            line_ticker->src_str,
            line_ticker_src_len,
            (int)line_len,
            wideglyph_width, 0);

      if (!*wrapped_str)
         goto fail;

      layout = ticker_lcache_get(line_ticker->font, line_ticker->font_scale,
            line_ticker->src_str, line_ticker_src_len, wrapped_str_len,
            line_len, wideglyph_width, wideglyph_str != NULL, wrapped_str);
   }
   if (layout)
   {
      wrapped_str = layout->wrapped;
      lines       = layout->lines;
      num_lines   = layout->num_lines;
      if (wrapped_str[layout->wrapped_len - 1] == '\n')
         num_lines--;
   }
   else
   {
      /* Only scan the wrapped text here if caching failed. */
      const char *p       = wrapped_str;
      const char *end_ptr = wrapped_str + strlen(wrapped_str);

      while (p < end_ptr)
      {
         const char *nl = (const char*)memchr(p, '\n', end_ptr - p);
         if (!nl)
            nl = end_ptr;

         if (num_lines >= GFX_LINE_TICKER_MAX_LINES)
            break;

         ticker_line_scratch[num_lines].start = p;
         ticker_line_scratch[num_lines].len   = (size_t)(nl - p);
         num_lines++;

         p = nl + 1;
      }
   }

   if (num_lines < 1)
      goto fail;

   /* Check whether total number of lines fits within
    * the set field limit */
   if (num_lines <= max_display_lines)
   {
      ticker_copy_wrapped(line_ticker->dst_str, line_ticker->dst_str_len,
            wrapped_str, layout);
      *line_ticker->y_offset = 0.0f;

      if (line_ticker->fade_enabled)
      {
         if (line_ticker->top_fade_str_len > 0)
            line_ticker->top_fade_str[0]    = '\0';

         if (line_ticker->bottom_fade_str_len > 0)
            line_ticker->bottom_fade_str[0] = '\0';

         *line_ticker->top_fade_y_offset    = 0.0f;
         *line_ticker->bottom_fade_y_offset = 0.0f;

         *line_ticker->top_fade_alpha       = 0.0f;
         *line_ticker->bottom_fade_alpha    = 0.0f;
      }

      return true;
   }

   /* Determine which lines should be shown, along with
    * y axis draw offset */
   switch (line_ticker->type_enum)
   {
      case TICKER_TYPE_LOOP:
         gfx_animation_line_ticker_smooth_loop(
               line_ticker->idx,
               line_ticker->fade_enabled,
               line_len, (size_t)glyph_height,
               max_display_lines, num_lines,
               &num_display_lines, &line_offset, line_ticker->y_offset,
               &fade_active,
               &top_fade_line_offset, line_ticker->top_fade_y_offset, line_ticker->top_fade_alpha,
               &bottom_fade_line_offset, line_ticker->bottom_fade_y_offset, line_ticker->bottom_fade_alpha);
         break;
      case TICKER_TYPE_BOUNCE:
      default:
         gfx_animation_line_ticker_smooth_generic(
               line_ticker->idx,
               line_ticker->fade_enabled,
               line_len, (size_t)glyph_height,
               max_display_lines, num_lines,
               &num_display_lines, &line_offset, line_ticker->y_offset,
               &fade_active,
               &top_fade_line_offset, line_ticker->top_fade_y_offset, line_ticker->top_fade_alpha,
               &bottom_fade_line_offset, line_ticker->bottom_fade_y_offset, line_ticker->bottom_fade_alpha);
         break;
   }

   if (!num_display_lines)
      goto fail;

   /* Build output string from required lines */
   {
      size_t i;
      size_t dst_offset = 0;
      bool is_loop      = (line_ticker->type_enum == TICKER_TYPE_LOOP);

      /* Adjacent lines already have newlines between them. Keep the
       * per-line path for wrapping and short destination buffers. */
      if (num_display_lines > 1 && line_offset + num_display_lines <= num_lines)
      {
         const ticker_line_t *last = &lines[line_offset + num_display_lines - 1];
         const char *start = lines[line_offset].start;
         size_t len = (size_t)(last->start + last->len - start);
         if (len < line_ticker->dst_str_len)
         {
            memcpy(line_ticker->dst_str, start, len);
            dst_offset = len;
         }
      }

      if (!dst_offset)
      {
         for (i = 0; i < num_display_lines; i++)
         {
            size_t line_idx = line_offset + i;
            size_t copy_len;

            /* Only wrap around for loop ticker mode;
             * for bounce/generic mode, clamp to valid range */
            if (is_loop)
               line_idx %= num_lines;
            else if (line_idx >= num_lines)
               break;

            copy_len = lines[line_idx].len;

            if (dst_offset + copy_len + 2 > line_ticker->dst_str_len)
               break;

            if (i > 0)
               line_ticker->dst_str[dst_offset++] = '\n';

            memcpy(line_ticker->dst_str + dst_offset,
                  lines[line_idx].start, copy_len);
            dst_offset += copy_len;
         }
      }

      if (dst_offset < line_ticker->dst_str_len)
         line_ticker->dst_str[dst_offset] = '\0';
      else if (line_ticker->dst_str_len > 0)
         line_ticker->dst_str[line_ticker->dst_str_len - 1] = '\0';
   }

   /* Extract top/bottom fade strings, if required */
   if (fade_active)
   {
      size_t top_fade_line_index        = top_fade_line_offset;
      size_t bottom_fade_line_index     = bottom_fade_line_offset;

      if (line_ticker->type_enum == TICKER_TYPE_LOOP)
      {
         /* For the top fade, use (num_lines + 1) so that the
          * sentinel value 'num_lines' (set when line_offset == 0)
          * correctly maps to >= num_lines and suppresses the
          * fade string during the loop gap */
         top_fade_line_index    %= (num_lines + 1);
         /* For the bottom fade, use num_lines so that the index
          * wraps to the correct next line at the loop boundary
          * instead of duplicating a line already in the main
          * display */
         bottom_fade_line_index %= num_lines;
      }

      if (top_fade_line_index < num_lines
            && line_ticker->top_fade_str_len > 0)
      {
         size_t copy_len = lines[top_fade_line_index].len;
         if (copy_len >= line_ticker->top_fade_str_len)
            copy_len = line_ticker->top_fade_str_len - 1;
         memcpy(line_ticker->top_fade_str,
               lines[top_fade_line_index].start, copy_len);
         line_ticker->top_fade_str[copy_len] = '\0';
      }

      if (bottom_fade_line_index < num_lines
            && line_ticker->bottom_fade_str_len > 0)
      {
         size_t copy_len = lines[bottom_fade_line_index].len;
         if (copy_len >= line_ticker->bottom_fade_str_len)
            copy_len = line_ticker->bottom_fade_str_len - 1;
         memcpy(line_ticker->bottom_fade_str,
               lines[bottom_fade_line_index].start, copy_len);
         line_ticker->bottom_fade_str[copy_len] = '\0';
      }
   }

   p_anim->flags     |= GFX_ANIM_FLAG_TICKER_IS_ACTIVE;

   return true;

fail:
   if (line_ticker->dst_str_len > 0)
      line_ticker->dst_str[0] = '\0';

   if (line_ticker->fade_enabled)
   {
      if (line_ticker->top_fade_str_len > 0)
         line_ticker->top_fade_str[0] = '\0';

      if (line_ticker->bottom_fade_str_len > 0)
         line_ticker->bottom_fade_str[0] = '\0';

      *line_ticker->top_fade_alpha = 0.0f;
      *line_ticker->bottom_fade_alpha = 0.0f;
   }

   return false;
}

void gfx_animation_deinit(void)
{
   gfx_animation_t *p_anim                   = &anim_st;
   /* The update bookkeeping outlives a deinit, as it did when it was
    * function-static in gfx_animation_update() */
   retro_time_t last_clock_update            = p_anim->last_clock_update;
   retro_time_t last_ticker_update           = p_anim->last_ticker_update;
   retro_time_t last_ticker_slow_update      = p_anim->last_ticker_slow_update;
   float ticker_pixel_accumulator            = p_anim->ticker_pixel_accumulator;
   float ticker_pixel_line_accumulator       = p_anim->ticker_pixel_line_accumulator;
   RETRO_ARRAY_FREE(p_anim->list, p_anim->list_size);
   RETRO_ARRAY_FREE(p_anim->pending, p_anim->pending_size);
   memset(p_anim, 0, sizeof(*p_anim));
   p_anim->last_clock_update                 = last_clock_update;
   p_anim->last_ticker_update                = last_ticker_update;
   p_anim->last_ticker_slow_update           = last_ticker_slow_update;
   p_anim->ticker_pixel_accumulator          = ticker_pixel_accumulator;
   p_anim->ticker_pixel_line_accumulator     = ticker_pixel_line_accumulator;
   ticker_wcache_flush();
   ticker_lcache_flush();
}

static bool gfx_animation_timer_start_in(gfx_animation_t *p_anim,
      float *timer, gfx_timer_ctx_entry_t *timer_entry, bool widget)
{
   gfx_animation_ctx_entry_t entry;
   uintptr_t tag        = (uintptr_t)timer;

   gfx_animation_kill_by_tag_in(p_anim, &tag);

   *timer               = 0.0f;

   entry.easing_enum    = EASING_LINEAR;
   entry.tag            = tag;
   entry.duration       = timer_entry->duration;
   entry.target_value   = 1.0f;
   entry.subject        = timer;
   entry.cb             = timer_entry->cb;
   entry.userdata       = timer_entry->userdata;

   return gfx_animation_push_in(p_anim, &entry, widget);
}

void gfx_animation_timer_start(float *timer, gfx_timer_ctx_entry_t *timer_entry)
{
   gfx_animation_timer_start_in(&anim_st, timer, timer_entry, false);
}

bool gfx_animation_timer_start_widget(float *timer,
      gfx_timer_ctx_entry_t *timer_entry)
{
   return gfx_animation_timer_start_in(anim_widgets, timer, timer_entry, true);
}
