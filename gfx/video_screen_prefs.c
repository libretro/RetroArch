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

#include <stdio.h>
#include <string.h>

#include <compat/msvc.h>

#include "video_screen_prefs.h"
#include "video_defines.h"

#define PREF_NAME(name) { sizeof(name) - 1, name }
static const struct
{
   unsigned char len;
   char name[sizeof("window_fullscreen")];
} video_screen_prefs_names[VIDEO_SCREEN_PREF_COUNT] = {
   PREF_NAME("display"),
   PREF_NAME("window_fullscreen"),
   PREF_NAME("window_x"),
   PREF_NAME("window_y"),
   PREF_NAME("window_width"),
   PREF_NAME("window_height"),
   PREF_NAME("window_pos_set"),
   PREF_NAME("xr_x"),
   PREF_NAME("xr_y"),
   PREF_NAME("xr_z"),
   PREF_NAME("xr_yaw"),
   PREF_NAME("xr_pitch"),
   PREF_NAME("xr_roll"),
   PREF_NAME("xr_scale"),
   PREF_NAME("xr_visible"),
   PREF_NAME("corner"),
   PREF_NAME("size"),
   PREF_NAME("opacity"),
   PREF_NAME("shader"),
   PREF_NAME("filter"),
   PREF_NAME("integer")
};
#undef PREF_NAME

/* A non-zero share as a percent, at least 1, at most 100 */
static unsigned video_screen_prefs_percent(float f)
{
   unsigned p;
   if (f >= 1.0f)
      return 100;
   p = (unsigned)(f * 100.0f + 0.5f);
   return p ? p : 1;
}

/* Copies @pref from @from into @to; true when it differed */
static bool video_screen_prefs_take(video_screen_values_t *to,
      const video_screen_values_t *from, unsigned pref)
{
   bool changed = false;
   switch (pref)
   {
      case VIDEO_SCREEN_PREF_DISPLAY:
         changed = strncmp(to->display, from->display,
               sizeof(to->display)) != 0;
         memcpy(to->display, from->display, sizeof(to->display));
         to->display[sizeof(to->display) - 1] = '\0';
         break;
      case VIDEO_SCREEN_PREF_WINDOW_FULLSCREEN:
         changed = to->window_fullscreen != from->window_fullscreen;
         to->window_fullscreen = from->window_fullscreen;
         break;
      case VIDEO_SCREEN_PREF_WINDOW_X:
         changed = VIDEO_POS_X(to->window_pos) != VIDEO_POS_X(from->window_pos);
         to->window_pos = VIDEO_POS_PACK(VIDEO_POS_X(from->window_pos),
               VIDEO_POS_Y(to->window_pos));
         break;
      case VIDEO_SCREEN_PREF_WINDOW_Y:
         changed = VIDEO_POS_Y(to->window_pos) != VIDEO_POS_Y(from->window_pos);
         to->window_pos = VIDEO_POS_PACK(VIDEO_POS_X(to->window_pos),
               VIDEO_POS_Y(from->window_pos));
         break;
      case VIDEO_SCREEN_PREF_WINDOW_WIDTH:
         changed = VIDEO_SCALE_W(to->window_dims)
            != VIDEO_SCALE_W(from->window_dims);
         to->window_dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(from->window_dims),
               VIDEO_SCALE_H(to->window_dims));
         break;
      case VIDEO_SCREEN_PREF_WINDOW_HEIGHT:
         changed = VIDEO_SCALE_H(to->window_dims)
            != VIDEO_SCALE_H(from->window_dims);
         to->window_dims = VIDEO_SCALE_PACK(VIDEO_SCALE_W(to->window_dims),
               VIDEO_SCALE_H(from->window_dims));
         break;
      case VIDEO_SCREEN_PREF_WINDOW_POS_SET:
         changed = to->window_pos_set != from->window_pos_set;
         to->window_pos_set = from->window_pos_set;
         break;
      case VIDEO_SCREEN_PREF_XR_X:
         changed = to->xr.x != from->xr.x;
         to->xr.x = from->xr.x;
         break;
      case VIDEO_SCREEN_PREF_XR_Y:
         changed = to->xr.y != from->xr.y;
         to->xr.y = from->xr.y;
         break;
      case VIDEO_SCREEN_PREF_XR_Z:
         changed = to->xr.z != from->xr.z;
         to->xr.z = from->xr.z;
         break;
      case VIDEO_SCREEN_PREF_XR_YAW:
         changed = to->xr.yaw != from->xr.yaw;
         to->xr.yaw = from->xr.yaw;
         break;
      case VIDEO_SCREEN_PREF_XR_PITCH:
         changed = to->xr.pitch != from->xr.pitch;
         to->xr.pitch = from->xr.pitch;
         break;
      case VIDEO_SCREEN_PREF_XR_ROLL:
         changed = to->xr.roll != from->xr.roll;
         to->xr.roll = from->xr.roll;
         break;
      case VIDEO_SCREEN_PREF_XR_SCALE:
         changed = to->xr.scale != from->xr.scale;
         to->xr.scale = from->xr.scale;
         break;
      case VIDEO_SCREEN_PREF_XR_VISIBLE:
         changed = to->xr.visible != from->xr.visible;
         to->xr.visible = from->xr.visible;
         break;
      case VIDEO_SCREEN_PREF_CORNER:
         changed = to->corner != from->corner;
         to->corner = from->corner;
         break;
      case VIDEO_SCREEN_PREF_SIZE:
         changed = to->size != from->size;
         to->size = from->size;
         break;
      case VIDEO_SCREEN_PREF_OPACITY:
         changed = to->opacity != from->opacity;
         to->opacity = from->opacity;
         break;
      case VIDEO_SCREEN_PREF_SHADER:
         changed = to->shader != from->shader;
         to->shader = from->shader;
         break;
      case VIDEO_SCREEN_PREF_FILTER:
         changed = to->filter != from->filter;
         to->filter = from->filter;
         break;
      case VIDEO_SCREEN_PREF_INTEGER:
         changed = to->integer != from->integer;
         to->integer = from->integer;
         break;
      default:
         break;
   }
   return changed;
}

unsigned video_screen_prefs_resolve(const video_screen_prefs_t *prefs,
      const video_views_screens_t *screens,
      const video_screen_values_t *global, unsigned screen,
      video_screen_values_t *out)
{
   unsigned p;
   const video_views_screen_t *core;
   bool layer;
   unsigned set      = 0;
   unsigned defaults = 0;

   if (out != global)
      *out = *global;
   if (screen >= RETRO_VIDEO_VIEWS_MAX)
      return 0;
   if (prefs)
   {
      set = prefs->set[screen];
      for (p = 0; p < VIDEO_SCREEN_PREF_COUNT; p++)
         if (set & VIDEO_SCREEN_PREF_BIT(p))
            video_screen_prefs_take(out, &prefs->values[screen], p);
   }
   /* A lone width or height, as a hand-edited file can give, is no size */
   if (   !VIDEO_SCALE_W(out->window_dims)
       || !VIDEO_SCALE_H(out->window_dims))
      out->window_dims = 0;
   if (!screens || screen >= screens->count)
      return 0;
   core = &screens->screens[screen];
   layer = core->show == RETRO_VIDEO_SCREEN_SHOW_LAYER;
   if (layer)
   {
      if (     !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY))
            && (core->flags & RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF))
      {
         memcpy(out->display, VIDEO_WINDOW_DISPLAY_OFF,
               sizeof(VIDEO_WINDOW_DISPLAY_OFF));
         defaults |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
      }
      else if (strcmp(out->display, VIDEO_WINDOW_DISPLAY_OFF))
         out->display[0] = '\0';
   }
   else if (!(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY)))
   {
      if (core->show == RETRO_VIDEO_SCREEN_SHOW_HIDDEN)
         memcpy(out->display, VIDEO_WINDOW_DISPLAY_OFF,
               sizeof(VIDEO_WINDOW_DISPLAY_OFF));
      else if (core->show == RETRO_VIDEO_SCREEN_SHOW_OVER)
         video_screen_prefs_over_value(core->base, out->display,
               sizeof(out->display));
      if (core->show != RETRO_VIDEO_SCREEN_SHOW_SHOWN)
         defaults |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY);
   }
   if (     !layer
         && !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER))
         && core->anchor)
   {
      out->corner = core->anchor;
      defaults   |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_CORNER);
   }
   if (     !layer
         && !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE))
         && core->size > 0.0f)
   {
      out->size = video_screen_prefs_percent(core->size);
      defaults |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE);
   }
   if (     !layer
         && !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY))
         && core->opacity > 0.0f)
   {
      out->opacity = video_screen_prefs_percent(core->opacity);
      defaults    |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY);
   }
   if (     !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER))
         && (layer || (core->flags & RETRO_VIDEO_SCREEN_FLAG_NO_SHADER)))
   {
      out->shader = VIDEO_SCREEN_SHADER_NONE;
      defaults   |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SHADER);
   }
   if (     !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER))
         && (core->flags & RETRO_VIDEO_SCREEN_FLAG_SHARP))
   {
      out->filter = VIDEO_SCREEN_FILTER_SHARP;
      defaults   |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER);
   }
   if (     !layer
         && !(set & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER))
         && (core->flags & RETRO_VIDEO_SCREEN_FLAG_INTEGER))
   {
      out->integer = VIDEO_SCREEN_INTEGER_ON;
      defaults    |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER);
   }
   return defaults;
}

int video_screen_prefs_over_base(const char *display)
{
   unsigned n = 0;
   const char *p;
   if (strncmp(display, VIDEO_WINDOW_DISPLAY_OVER,
            sizeof(VIDEO_WINDOW_DISPLAY_OVER) - 1))
      return -1;
   p = display + sizeof(VIDEO_WINDOW_DISPLAY_OVER) - 1;
   /* No sign, space or leading zero */
   if (*p < '1' || *p > '9')
      return -1;
   for (; *p >= '0' && *p <= '9'; p++)
   {
      n = n * 10 + (unsigned)(*p - '0');
      if (n > RETRO_VIDEO_VIEWS_MAX)
         return -1;
   }
   return *p ? -1 : (int)n - 1;
}

size_t video_screen_prefs_over_value(unsigned base, char *s, size_t len)
{
   return (size_t)snprintf(s, len, VIDEO_WINDOW_DISPLAY_OVER "%u",
         base + 1);
}

/* Where @s's chain of bases through @insets ends; @s itself when the
 * chain comes back to @s or never ends */
static unsigned video_screen_prefs_root(const unsigned *base,
      unsigned insets, unsigned s, unsigned num_screens)
{
   unsigned i;
   unsigned t = base[s];
   for (i = 0; i < num_screens && t != s; i++)
   {
      if (!(insets & (1u << t)))
         return t;
      t = base[t];
   }
   return s;
}

/* @s as on Auto: the core's own show */
static void video_screen_prefs_auto(const video_views_screen_t *core,
      unsigned s, unsigned num_screens, unsigned *base, unsigned *over,
      unsigned *out)
{
   if (!core)
      return;
   if (core->show == RETRO_VIDEO_SCREEN_SHOW_HIDDEN)
      *out  |= 1u << s;
   else if (   core->show == RETRO_VIDEO_SCREEN_SHOW_OVER
            && core->base < num_screens && core->base != s)
   {
      *over |= 1u << s;
      base[s] = core->base;
   }
}

/* An inset's anchor, size and opacity: the core's own where they are
 * its defaults, else the resolved values, else the built-in defaults */
static void video_screen_prefs_inset(const video_screen_values_t *resolved,
      unsigned defaults, const video_views_screen_t *core, unsigned s,
      video_views_map_t *map)
{
   float size, opacity;
   unsigned anchor = resolved->corner;
   if (!anchor || anchor > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT)
      anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   if (core && (defaults & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_SIZE)))
      size = core->size;
   else
      size = (resolved->size ? resolved->size : VIDEO_SCREEN_SIZE_DEFAULT)
         / 100.0f;
   if (core && (defaults & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_OPACITY)))
      opacity = core->opacity;
   else
      opacity = (resolved->opacity
            ? resolved->opacity : VIDEO_SCREEN_OPACITY_DEFAULT) / 100.0f;
   if (size > 1.0f)
      size = 1.0f;
   if (opacity > 1.0f)
      opacity = 1.0f;
   map->anchor    |= anchor << (s * 4);
   map->size[s]    = size;
   map->opacity[s] = (uint8_t)(opacity * 255.0f + 0.5f);
   if (!map->opacity[s])
      map->opacity[s] = 1;
}

unsigned video_screen_prefs_upright_out(const video_views_map_t *map,
      const video_views_screens_t *screens, unsigned caps, bool turned)
{
   unsigned s;
   unsigned out;
   if (!turned || (caps & VIDEO_VIEWS_CAP_UPRIGHT))
      return 0;
   out = map->upright & ~map->layer;
   if (screens && (map->upright & map->layer))
      for (s = 0; s < screens->count; s++)
         if (     ((map->upright & map->layer) & (1u << s))
               && screens->screens[s].base < map->num_screens
               && !((map->image | map->upright)
                  & (1u << screens->screens[s].base)))
            out |= 1u << s;
   return out;
}

void video_screen_prefs_arrange(const video_screen_values_t *resolved,
      const unsigned *defaults, const video_views_screens_t *screens,
      bool images, bool turned, video_views_map_t *map)
{
   unsigned s, i, fall, insets;
   unsigned base[RETRO_VIDEO_VIEWS_MAX];
   unsigned user        = 0;   /* the user's insets */
   unsigned over        = 0;   /* the core's insets */
   unsigned caps        = map->stack.caps;
   unsigned out         = map->rules_out
      | video_screen_prefs_upright_out(map, screens, caps, turned);
   unsigned count       = screens ? screens->count : 0;
   unsigned num_screens = map->num_screens;

   map->blank    = 0;
   map->base     = 0;
   map->anchor   = 0;
   map->integer  = 0;
   map->integer_core = 0;
   memset(map->opacity, 0, sizeof(map->opacity));
   memset(map->size, 0, sizeof(map->size));
   if (num_screens > RETRO_VIDEO_VIEWS_MAX)
      num_screens = RETRO_VIDEO_VIEWS_MAX;

   for (s = 0; s < num_screens; s++)
   {
      /* Entries at or past count are stale */
      const video_views_screen_t *core = s < count
         ? &screens->screens[s] : NULL;
      unsigned bit = 1u << s;
      int b;
      base[s] = s;
      if (core && core->state == RETRO_VIDEO_SCREEN_STATE_BLANK)
         map->blank |= bit;
      if (!images && (map->image & bit))
         out |= bit;
      if (!strcmp(resolved[s].display, VIDEO_WINDOW_DISPLAY_OFF))
      {
         out |= bit;
         continue;
      }
      if (map->layer & bit)
         continue;
      if (core && core->state == RETRO_VIDEO_SCREEN_STATE_ABSENT)
         out |= bit;
      b = video_screen_prefs_over_base(resolved[s].display);
      if (b >= 0)
      {
         /* The user's, naming another screen with a view and no LAYER;
          * else as on Auto, which the core's own Over is */
         if (      (unsigned)b < num_screens && (unsigned)b != s
               && !((map->viewless | map->layer) & (1u << b))
               && !(defaults[s]
                  & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_DISPLAY)))
         {
            user   |= 1u << s;
            base[s] = (unsigned)b;
         }
         else
            video_screen_prefs_auto(core, s, num_screens, base, &over, &out);
      }
   }

   /* The user's first, so the user's choice wins. One whose chain of
    * the user's insets has no root falls back to Auto; a loop's every
    * member does. */
   fall = 0;
   for (s = 0; s < num_screens; s++)
      if (     (user & (1u << s))
            && video_screen_prefs_root(base, user, s, num_screens) == s)
         fall |= 1u << s;
   user &= ~fall;
   for (s = 0; s < num_screens; s++)
      if (fall & (1u << s))
      {
         base[s] = s;
         video_screen_prefs_auto(s < count ? &screens->screens[s] : NULL,
               s, num_screens, base, &over, &out);
      }
   /* The core's with no root are SHOWN */
   fall = 0;
   for (s = 0; s < num_screens; s++)
      if (     (over & (1u << s))
            && video_screen_prefs_root(base, user | over, s, num_screens)
               == s)
         fall |= 1u << s;
   insets = (over & ~fall) | user;
   map->over = insets;
   map->left_out = out & ((1u << num_screens) - 1);

   for (s = 0; s < num_screens; s++)
   {
      unsigned bit                     = 1u << s;
      const video_views_screen_t *core = s < count
         ? &screens->screens[s] : NULL;
      if (map->layer & bit)
         continue;
      if (insets & bit)
      {
         /* One level; left out with any base on the way */
         unsigned t = s;
         for (i = 0; i < num_screens && (insets & (1u << t)); i++)
         {
            t = base[t];
            if (map->left_out & (1u << t))
               map->left_out |= bit;
         }
         map->base |= t << (s * 4);
         video_screen_prefs_inset(&resolved[s], defaults[s], core, s, map);
      }
      else if (core && core->size > 0.0f && core->base < num_screens)
      {
         map->base   |= core->base << (s * 4);
         map->size[s] = core->size;
      }
      /* Without screen information an inset keeps its size */
      if (     resolved[s].integer == VIDEO_SCREEN_INTEGER_ON
            && (count || !(insets & bit)))
         map->integer |= bit;
      if (defaults[s] & VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER))
         map->integer_core |= bit;
   }
   video_views_stack_resolve(map, screens, caps);
   map->blank &= ~map->left_out;
}

void video_screen_prefs_set(video_screen_prefs_t *prefs, unsigned screen,
      unsigned bits, const video_screen_values_t *values)
{
   unsigned p, was;
   bool changed;
   unsigned cleared = 0;

   if (!prefs || screen >= RETRO_VIDEO_VIEWS_MAX)
      return;
   bits &= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_COUNT) - 1;
   if (!values)
      cleared = bits;
   else
   {
      if (values->filter == VIDEO_SCREEN_FILTER_AUTO)
         cleared |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_FILTER);
      if (values->integer == VIDEO_SCREEN_INTEGER_AUTO)
         cleared |= VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_INTEGER);
      cleared &= bits;
   }
   bits   &= ~cleared;
   was     = prefs->set[screen];
   changed = (was & cleared) != 0 || (bits & ~was) != 0;
   was    &= ~cleared;
   if (values)
      for (p = 0; p < VIDEO_SCREEN_PREF_COUNT; p++)
         if (   (bits & VIDEO_SCREEN_PREF_BIT(p))
             && video_screen_prefs_take(&prefs->values[screen], values, p))
            changed = true;
   prefs->set[screen] = was | bits;
   if (changed)
      prefs->dirty = true;
}

size_t video_screen_prefs_key(unsigned screen, unsigned pref,
      char *s, size_t len)
{
   if (pref >= VIDEO_SCREEN_PREF_COUNT)
   {
      if (len)
         *s = '\0';
      return 0;
   }
   /* A single digit covers all current screens. Keep snprintf's
    * truncation and length semantics for short buffers and wider IDs. */
   if (screen < 9 && len > sizeof("video_screen1_") - 1
         + video_screen_prefs_names[pref].len)
   {
      size_t prefix = sizeof("video_screen1_") - 1;
      size_t suffix = video_screen_prefs_names[pref].len;
      memcpy(s, "video_screen1_", prefix);
      s[sizeof("video_screen") - 1] = (char)('1' + screen);
      memcpy(s + prefix, video_screen_prefs_names[pref].name, suffix + 1);
      return prefix + suffix;
   }
   return (size_t)snprintf(s, len, "video_screen%u_%s", screen + 1,
         video_screen_prefs_names[pref].name);
}

bool video_layout_pref_valid(const video_layout_values_t *values,
      unsigned pref)
{
   switch (pref)
   {
      case VIDEO_LAYOUT_PREF_LAYOUT:
         return values->layout < VIDEO_SCREEN_LAYOUT_LAST;
      case VIDEO_LAYOUT_PREF_SWAP:
         return true;
      case VIDEO_LAYOUT_PREF_RATIO:
         return    values->ratio >= VIDEO_SCREEN_RATIO_MIN
                && values->ratio <= VIDEO_SCREEN_RATIO_MAX;
      case VIDEO_LAYOUT_PREF_GAP:
         return values->gap <= VIDEO_SCREEN_GAP_MAX;
      case VIDEO_LAYOUT_PREF_SMALL_POSITION:
         return values->small_position < VIDEO_SMALL_POSITION_LAST;
      case VIDEO_LAYOUT_PREF_SMALL_SIZE:
         return    values->small_size >= VIDEO_SMALL_SIZE_MIN
                && values->small_size <= VIDEO_SMALL_SIZE_MAX;
      case VIDEO_LAYOUT_PREF_ROTATION:
         return values->rotation < 4;
      default:
         break;
   }
   return false;
}

bool video_layout_prefs_take(video_layout_values_t *to,
      const video_layout_values_t *from, unsigned pref)
{
   bool changed = false;
   switch (pref)
   {
      case VIDEO_LAYOUT_PREF_LAYOUT:
         changed = to->layout != from->layout;
         to->layout = from->layout;
         break;
      case VIDEO_LAYOUT_PREF_SWAP:
         changed = to->swap != from->swap;
         to->swap = from->swap;
         break;
      case VIDEO_LAYOUT_PREF_RATIO:
         changed = to->ratio != from->ratio;
         to->ratio = from->ratio;
         break;
      case VIDEO_LAYOUT_PREF_GAP:
         changed = to->gap != from->gap;
         to->gap = from->gap;
         break;
      case VIDEO_LAYOUT_PREF_SMALL_POSITION:
         changed = to->small_position != from->small_position;
         to->small_position = from->small_position;
         break;
      case VIDEO_LAYOUT_PREF_SMALL_SIZE:
         changed = to->small_size != from->small_size;
         to->small_size = from->small_size;
         break;
      case VIDEO_LAYOUT_PREF_ROTATION:
         changed = to->rotation != from->rotation;
         to->rotation = from->rotation;
         break;
      default:
         break;
   }
   return changed;
}

void video_layout_prefs_check(video_layout_values_t *values,
      const video_layout_values_t *defaults)
{
   unsigned p;
   for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
      if (!video_layout_pref_valid(values, p))
         video_layout_prefs_take(values, defaults, p);
}

void video_layout_prefs_copy(video_layout_values_t *to,
      const video_layout_values_t *from, unsigned bits)
{
   unsigned p;
   for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
      if (bits & VIDEO_LAYOUT_PREF_BIT(p))
         video_layout_prefs_take(to, from, p);
}

void video_layout_set_own(const video_layout_set_t *set, int slot,
      video_layout_values_t *values)
{
   if (set && slot >= 0 && slot < VIDEO_LAYOUT_DISPLAYS_MAX)
      video_layout_prefs_copy(values, &set->display[slot].values,
            set->display[slot].set & VIDEO_LAYOUT_DISPLAY_PREFS);
}

void video_layout_set_resolve(const video_layout_set_t *set, int slot,
      const video_layout_values_t *global, video_layout_values_t *out)
{
   if (out != global)
      *out = *global;
   if (set)
      video_layout_prefs_copy(out, &set->values, set->set);
   video_layout_set_own(set, slot, out);
}

void video_layout_set_put(video_layout_set_t *set, int slot, unsigned bits,
      const video_layout_values_t *values)
{
   unsigned p, was;
   video_layout_values_t *to = &set->values;
   unsigned *to_set          = &set->set;

   if (slot >= VIDEO_LAYOUT_DISPLAYS_MAX)
      return;
   bits &= VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_COUNT) - 1;
   if (slot >= 0)
   {
      to     = &set->display[slot].values;
      to_set = &set->display[slot].set;
      bits  &= VIDEO_LAYOUT_DISPLAY_PREFS;
   }
   was = *to_set;
   if (values)
   {
      *to_set |= bits;
      for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
         if (   (bits & VIDEO_LAYOUT_PREF_BIT(p))
             && video_layout_prefs_take(to, values, p))
            set->dirty = true;
   }
   else
      *to_set &= ~bits;
   if (*to_set != was)
      set->dirty = true;
}

void video_layout_set_free(video_layout_set_t *set, int slot)
{
   if (slot < 0 || slot >= VIDEO_LAYOUT_DISPLAYS_MAX)
      return;
   if (set->display[slot].name[0])
      set->dirty = true;
   memset(&set->display[slot], 0, sizeof(set->display[slot]));
}

bool video_screen_prefs_layouts_used(const video_screen_prefs_t *prefs)
{
   return prefs->in_use || prefs->layouts_in_use;
}

void video_screen_prefs_layouts_moved(video_screen_prefs_t *prefs)
{
   /* Counted here: a core's load and unload zero @prefs */
   static unsigned gen;
   prefs->layouts_gen = ++gen;
}
