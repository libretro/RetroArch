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

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define VIDEO_VIEWS_SSE2
#elif (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(MSB_FIRST) \
   && !defined(__ARM_BIG_ENDIAN)
#include <arm_neon.h>
#define VIDEO_VIEWS_NEON
#endif

#include <string.h>
#include <limits.h>
#include <float.h>
#include <math.h>

#include "video_views.h"
#include "video_defines.h"

/* Hybrid's extra copy of a root */
#define VIDEO_VIEWS_MAX_SLOTS (RETRO_VIDEO_VIEWS_MAX + 1)

typedef struct video_views_stack_fit
{
   video_views_frect_t bounds;   /* after both turns, in root units */
   double aspect;
   double w, h;                 /* bounds at 1x */
   unsigned core_turn;
} video_views_stack_fit_t;

typedef struct video_views_crop_cell
{
   double left, top, right, bottom;
} video_views_crop_cell_t;

typedef struct video_views_stack_eye
{
   video_views_frect_t clip;
   double sx, sy;
   int x, y;
   unsigned area, eye;
   unsigned cdims, fit_dims, turn;
   uint8_t drawn[RETRO_VIDEO_VIEWS_MAX]; /* placement index plus one */
} video_views_stack_eye_t;

void video_views_xr_reset(video_screen_xr_t *screens, unsigned count)
{
   unsigned i;
   if (!screens)
      return;
   if (count > RETRO_VIDEO_VIEWS_MAX)
      count = RETRO_VIDEO_VIEWS_MAX;
   for (i = 0; i < count; i++)
   {
      memset(&screens[i], 0, sizeof(screens[i]));
      screens[i].scale   = 1.0f;
      screens[i].visible = true;
   }
}

static float video_views_xr_value(float value, float low, float high,
      float fallback)
{
   if (!(value >= -FLT_MAX && value <= FLT_MAX))
      return fallback;
   if (value < low)
      return low;
   if (value > high)
      return high;
   return value;
}

void video_views_xr_normalize(video_screen_xr_t *screen)
{
   if (!screen)
      return;
   screen->x = video_views_xr_value(screen->x, -10.0f, 10.0f, 0.0f);
   screen->y = video_views_xr_value(screen->y, -10.0f, 10.0f, 0.0f);
   screen->z = video_views_xr_value(screen->z, -10.0f, 10.0f, 0.0f);
   screen->yaw = video_views_xr_value(screen->yaw, -180.0f, 180.0f, 0.0f);
   screen->pitch = video_views_xr_value(screen->pitch, -180.0f, 180.0f, 0.0f);
   screen->roll = video_views_xr_value(screen->roll, -180.0f, 180.0f, 0.0f);
   screen->scale = video_views_xr_value(screen->scale, 0.1f, 10.0f, 1.0f);
}

/* A core's screen name: cut to fit without splitting a UTF-8
 * sequence, control characters as spaces. */
static void video_views_screen_name(char *s, const char *name)
{
   size_t i;
   size_t len = 0;
   if (name)
   {
      while (len < VIDEO_VIEWS_NAME_SIZE - 1 && name[len])
         len++;
      if (((unsigned char)name[len] & 0xC0) == 0x80)
      {
         while (len && ((unsigned char)name[len - 1] & 0xC0) == 0x80)
            len--;
         if (len && (unsigned char)name[len - 1] >= 0xC0)
            len--;
      }
   }
   for (i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)name[i];
      s[i]            = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
   }
   s[len] = '\0';
}

/* Screen-indexed arrays across the views code are RETRO_VIDEO_VIEWS_MAX
 * long. */
typedef char video_views_screens_fit[
   (RETRO_VIDEO_SCREENS_MAX <= RETRO_VIDEO_VIEWS_MAX) ? 1 : -1];

/* Written so NaN fails. */
static bool video_views_layer_in_extent(float f)
{
   return f >= -VIDEO_VIEWS_LAYER_EXTENT && f <= VIDEO_VIEWS_LAYER_EXTENT;
}

/* The map's rules, with screen information when @num_scr is not 0. */
static bool video_views_screen_validate(
      const struct retro_video_view *views, unsigned num_views,
      const struct retro_video_screen *scr, unsigned num_scr,
      video_views_map_t *out, video_views_screens_t *screens)
{
   unsigned i;
   unsigned num_screens = num_scr;
   unsigned max_screen  = num_scr ? num_scr : RETRO_VIDEO_VIEWS_MAX;
   unsigned no_input    = 0;
   unsigned viewless    = 0;
   unsigned image       = 0;
   unsigned argb        = 0;
   unsigned image_out   = 0;   /* images not taken: no size kept */
   unsigned rules_out   = 0;
   unsigned layer       = 0;
   unsigned upright     = 0;
   unsigned first       = 0;   /* the first screen that is not a LAYER */
   unsigned count_none[RETRO_VIDEO_VIEWS_MAX];
   unsigned count_left[RETRO_VIDEO_VIEWS_MAX];
   unsigned count_right[RETRO_VIDEO_VIEWS_MAX];
   int left[RETRO_VIDEO_VIEWS_MAX];
   int right[RETRO_VIDEO_VIEWS_MAX];
   int partner[RETRO_VIDEO_VIEWS_MAX];

   if (num_views == 0)
   {
      if (out)
         memset(out, 0, sizeof(*out));
      if (screens)
         memset(screens, 0, sizeof(*screens));
      return true;
   }
   if (!views || num_views > RETRO_VIDEO_VIEWS_MAX)
      return false;
   if (num_scr > RETRO_VIDEO_SCREENS_MAX || (num_scr && !scr))
      return false;

   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      count_none [i] = 0;
      count_left [i] = 0;
      count_right[i] = 0;
      partner    [i] = -1;
   }

   for (i = 0; i < num_views; i++)
   {
      const struct retro_video_view *v = &views[i];
      if (!v->width || !v->height)
         return false;
      if (v->x > UINT_MAX - v->width || v->y > UINT_MAX - v->height)
         return false;
      if (v->screen >= max_screen)
         return false;
      /* Rejects infinities too; NaN falls through to width / height. */
      if (     v->aspect_ratio > 0.0f
            && (v->aspect_ratio < 0.01f || v->aspect_ratio > 100.0f))
         return false;
      switch (v->eye)
      {
         case RETRO_VIDEO_VIEW_EYE_NONE:
            count_none[v->screen]++;
            break;
         case RETRO_VIDEO_VIEW_EYE_LEFT:
            count_left[v->screen]++;
            left[v->screen]  = (int)i;
            break;
         case RETRO_VIDEO_VIEW_EYE_RIGHT:
            count_right[v->screen]++;
            right[v->screen] = (int)i;
            break;
         default:
            return false;
      }
      if (!num_scr && v->screen + 1 > num_screens)
         num_screens = v->screen + 1;
   }

   while (     first < num_scr
            && scr[first].show == RETRO_VIDEO_SCREEN_SHOW_LAYER)
      first++;

   for (i = 0; i < num_scr; i++)
   {
      const struct retro_video_screen *s = &scr[i];
      bool is_layer = s->show == RETRO_VIDEO_SCREEN_SHOW_LAYER;
      if (s->image)
      {
         const struct retro_video_screen_image *im = s->image;
         size_t px = 0;
         switch (im->format)
         {
            case RETRO_PIXEL_FORMAT_XRGB8888:
            case RETRO_VIDEO_SCREEN_FORMAT_ARGB8888:
               px = 4;
               break;
            case RETRO_PIXEL_FORMAT_RGB565:
            case RETRO_PIXEL_FORMAT_0RGB1555:
               px = 2;
               break;
            default:
               break;
         }
         if (     !im->width || !im->height
               || (px && im->pitch / px < im->width))
            return false;
         /* As a view's: NaN falls through to width / height. */
         if (     im->aspect_ratio > 0.0f
               && (im->aspect_ratio < 0.01f || im->aspect_ratio > 100.0f))
            return false;
         /* ARGB8888 on a LAYER is the frontend's to judge. */
         if (     (   im->format != RETRO_PIXEL_FORMAT_XRGB8888
                   && im->format != RETRO_PIXEL_FORMAT_RGB565
                   && !(   is_layer
                        && im->format == RETRO_VIDEO_SCREEN_FORMAT_ARGB8888))
               || im->width  > VIDEO_VIEWS_IMAGE_MAX
               || im->height > VIDEO_VIEWS_IMAGE_MAX)
            image_out |= 1u << i;
         image    |= 1u << i;
         no_input |= 1u << i;
         if (is_layer && im->format == RETRO_VIDEO_SCREEN_FORMAT_ARGB8888)
            argb |= 1u << i;
      }
      if (     s->show   > RETRO_VIDEO_SCREEN_SHOW_LAYER
            || s->state  > RETRO_VIDEO_SCREEN_STATE_ABSENT
            || s->base  >= num_scr)
         return false;
      if (!(s->opacity >= 0.0f && s->opacity <= 1.0f))
         return false;
      if ((s->flags & RETRO_VIDEO_SCREEN_FLAG_PRIVATE) && !s->owners)
         return false;
      if (is_layer)
      {
         /* The root is SHOWN or HIDDEN, so not the layer itself. */
         if (     scr[s->base].show > RETRO_VIDEO_SCREEN_SHOW_HIDDEN
               || s->swap_with || s->group)
            return false;
         /* Both sides 0 or both above 0; an image gives a side left 0. */
         if (     !video_views_layer_in_extent(s->x)
               || !video_views_layer_in_extent(s->y)
               || !video_views_layer_in_extent(s->width)
               || !video_views_layer_in_extent(s->height)
               || s->width < 0.0f || s->height < 0.0f
               || (   !s->image
                   && (s->width > 0.0f) != (s->height > 0.0f)))
            return false;
         layer |= 1u << i;
         if (s->blend > RETRO_VIDEO_SCREEN_BLEND_NONE)
            rules_out |= 1u << i;
      }
      else
      {
         if (s->anchor > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT)
            return false;
         /* Written so NaN fails. */
         if (!(s->size >= 0.0f) || s->size > FLT_MAX)
            return false;
         if (     s->show == RETRO_VIDEO_SCREEN_SHOW_OVER
               && (   scr[s->base].show == RETRO_VIDEO_SCREEN_SHOW_OVER
                   || s->size > 1.0f))
            return false;
         /* order is 0 on every screen that is not a LAYER, or on none. */
         if (!s->order != !scr[first].order)
            return false;
      }
      if (s->swap_with)
      {
         unsigned t = s->swap_with - 1;
         if (s->swap_with > num_scr || t == i)
            return false;
         /* One side makes a pair, and a LAYER is in none. */
         if (scr[t].show == RETRO_VIDEO_SCREEN_SHOW_LAYER)
            return false;
         if (     (partner[i] >= 0 && partner[i] != (int)t)
               || (partner[t] >= 0 && partner[t] != (int)i))
            return false;
         partner[i] = (int)t;
         partner[t] = (int)i;
      }
      if (s->flags & RETRO_VIDEO_SCREEN_FLAG_NO_INPUT)
         no_input |= 1u << i;
      if (     (s->flags & RETRO_VIDEO_SCREEN_FLAG_UPRIGHT)
            && (is_layer || !s->image))
         upright |= 1u << i;
   }

   for (i = 0; i < num_screens; i++)
   {
      if (image & (1u << i))
      {
         if (count_none[i] || count_left[i] || count_right[i])
            return false;
         continue;
      }
      if (count_none[i] == 1 && !count_left[i] && !count_right[i])
         continue;
      if (     !count_none[i] && count_left[i] == 1 && count_right[i] == 1
            && views[left[i]].width  == views[right[i]].width
            && views[left[i]].height == views[right[i]].height)
         continue;
      if (     !count_none[i] && !count_left[i] && !count_right[i]
            && num_scr && scr[i].state == RETRO_VIDEO_SCREEN_STATE_ABSENT)
      {
         viewless |= 1u << i;
         continue;
      }
      return false;
   }

   if (out)
   {
      memset(out, 0, sizeof(*out));
      memcpy(out->views, views, num_views * sizeof(*views));
      out->num_views   = num_views;
      out->num_screens = num_screens;
      out->no_input    = no_input;
      out->viewless    = viewless;
      out->image       = image;
      out->rules_out   = rules_out | image_out;
      out->layer       = layer;
      out->upright     = upright;
      out->stack.argb  = argb;
      for (i = 0; i < num_scr; i++)
      {
         const struct retro_video_screen_image *im = scr[i].image;
         if (!im || (image_out & (1u << i)))
            continue;
         out->image_dims[i]   = VIDEO_SCALE_PACK(im->width, im->height);
         out->image_aspect[i] = im->aspect_ratio > 0.0f
               ? im->aspect_ratio
               : (float)im->width / im->height;
      }
   }
   if (screens)
   {
      memset(screens, 0, sizeof(*screens));
      for (i = 0; i < num_scr; i++)
      {
         const struct retro_video_screen *s = &scr[i];
         video_views_screen_t *d            = &screens->screens[i];
         d->flags     = s->flags;
         d->state     = s->state;
         d->show      = s->show;
         d->base      = s->base;
         d->owners    = s->owners;
         d->swap_with = s->swap_with;
         d->group     = s->group;
         d->opacity   = s->opacity;
         /* What a screen's show does not read is kept 0. */
         if (s->show == RETRO_VIDEO_SCREEN_SHOW_LAYER)
         {
            d->blend  = s->blend;
            d->z      = s->z;
            d->x      = s->x;
            d->y      = s->y;
            d->width  = s->width;
            d->height = s->height;
         }
         else
         {
            d->anchor = s->anchor;
            d->order  = s->order;
            d->size   = s->size;
         }
         video_views_screen_name(d->name, s->name);
      }
      screens->count = num_scr;
   }
   return true;
}

bool video_views_validate(const struct retro_video_view *views,
      unsigned num_views, video_views_map_t *out)
{
   return video_views_screen_validate(views, num_views, NULL, 0,
         out, NULL);
}

bool video_views_validate_map(const struct retro_video_views *in,
      video_views_map_t *out, video_views_screens_t *screens)
{
   /* Without the flag, the struct may end at recommended_view_height. */
   if (!(in->flags & RETRO_VIDEO_VIEWS_FLAG_SCREENS))
      return video_views_screen_validate(in->views, in->num_views,
            NULL, 0, out, screens);
   return video_views_screen_validate(in->views, in->num_views,
         in->screens, in->num_screens, out, screens);
}

/* Follow placement through insets and stack ownership, which can give
 * different parents to a layer and its root. */
static unsigned video_views_stack_base(const video_views_map_t *map,
      const video_views_screens_t *screens, unsigned s, unsigned hidden)
{
   unsigned seen = 0;
   while (s < map->num_screens)
   {
      unsigned bit = 1u << s;
      if ((hidden | seen) & bit)
         break;
      seen |= bit;
      if (map->layer & bit)
         s = screens ? screens->screens[s].base : map->stack.layers[s].root;
      else if (map->over & bit)
         s = VIDEO_VIEWS_NIBBLE(map->base, s);
      else
         return s;
   }
   return RETRO_VIDEO_VIEWS_MAX;
}

void video_views_stack_resolve(video_views_map_t *map,
      const video_views_screens_t *screens, unsigned caps)
{
   unsigned s;
   video_views_stack_t *stack = &map->stack;
   unsigned layers            = map->layer & ((1u << map->num_screens) - 1);
   unsigned candidates        = 0;
   unsigned layer_absent      = 0;
   unsigned hidden;
   stack->caps                = caps;
   stack->bounds              = 0;
   if (stack->count)
   {
      memset(stack->layers, 0, sizeof(stack->layers));
      memset(stack->order, 0, sizeof(stack->order));
      stack->count = 0;
   }
   if (!layers)
      return;
   if (caps && screens)
   {
      unsigned offered = layers & ~map->left_out;
      for (s = 0; s < map->num_screens && s < screens->count; s++)
      {
         unsigned bit = 1u << s;
         const video_views_screen_t *core;
         if (!(offered & bit))
            continue;
         core = &screens->screens[s];
         if (     core->base >= screens->count
               || core->blend > RETRO_VIDEO_SCREEN_BLEND_NONE
               || !(caps & (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
                     << core->blend)))
            continue;
         candidates |= bit;
         if (core->state == RETRO_VIDEO_SCREEN_STATE_ABSENT)
            layer_absent |= bit;
      }
   }
   hidden = map->left_out | (map->viewless & ~layers)
      | (layers & ~candidates) | layer_absent;
   for (s = 0; s < map->num_screens; s++)
   {
      unsigned bit = 1u << s;
      if (candidates & bit)
      {
         unsigned i;
         const video_views_screen_t *core = &screens->screens[s];
         video_views_layer_t *layer;
         if (video_views_stack_base(map, screens, core->base, hidden)
               == RETRO_VIDEO_VIEWS_MAX)
            continue;
         layer          = &stack->layers[s];
         layer->root    = (uint8_t)core->base;
         layer->blend   = (uint8_t)core->blend;
         layer->opacity = core->opacity > 0.0f ? core->opacity : 1.0f;
         layer->x       = core->x;
         layer->y       = core->y;
         layer->width   = core->width;
         layer->height  = core->height;
         stack->bounds |= bit;
         /* Visiting screens in number order makes insertion stable on ties. */
         i = stack->count++;
         while (i && screens->screens[stack->order[i - 1]].z > core->z)
         {
            stack->order[i] = stack->order[i - 1];
            i--;
         }
         stack->order[i] = (uint8_t)s;
      }
      else if (map->over & bit)
      {
         unsigned b = VIDEO_VIEWS_NIBBLE(map->base, s);
         if (     (layers & (1u << b))
               && video_views_stack_base(map, screens, b, hidden)
                     == RETRO_VIDEO_VIEWS_MAX)
            map->left_out |= bit;
      }
   }
   map->left_out |= (layers & ~stack->bounds) | layer_absent;
}

void video_views_stack_restrict(video_views_map_t *map,
      unsigned caps, bool turned)
{
   unsigned i, s, count = 0, supported = 0;
   video_views_stack_t *stack = &map->stack;
   unsigned upright = turned && !(caps & VIDEO_VIEWS_CAP_UPRIGHT)
      ? map->upright : 0;
   stack->caps   = caps;
   stack->bounds = 0;
   map->left_out |= upright & ~map->layer;
   for (i = 0; i < stack->count; i++)
   {
      const video_views_layer_t *layer;
      unsigned bit, root;
      s     = stack->order[i];
      bit   = 1u << s;
      layer = &stack->layers[s];
      root  = 1u << layer->root;
      if (     (map->left_out & root)
            || layer->blend > RETRO_VIDEO_SCREEN_BLEND_NONE
            || !(caps & (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA << layer->blend))
            || ((upright & bit) && !((map->upright | map->image) & root)))
         continue;
      supported |= bit;
   }
   map->left_out |= map->layer & ~supported;
   for (i = 0; i < stack->count; i++)
   {
      s = stack->order[i];
      if (     (supported & (1u << s))
            && video_views_stack_base(map, NULL, stack->layers[s].root,
                  map->left_out) != RETRO_VIDEO_VIEWS_MAX)
      {
         stack->bounds |= 1u << s;
         stack->order[count++] = (uint8_t)s;
      }
   }
   stack->count = (uint8_t)count;
   map->left_out |= map->layer & ~stack->bounds;
   for (s = 0; s < map->num_screens; s++)
      if (     (map->over & (1u << s))
            && video_views_stack_base(map, NULL, s, map->left_out)
                  == RETRO_VIDEO_VIEWS_MAX)
         map->left_out |= 1u << s;
   map->blank &= ~map->left_out;
}

void video_views_names_publish(video_views_names_box_t *box,
      const video_views_names_t *names)
{
   retro_seqlatch_publish(&box->seq, box->words, names, sizeof(*names));
}

int video_views_names_read(video_views_names_box_t *box,
      video_views_names_t *out)
{
   return retro_seqlatch_read(&box->seq, box->words, out, sizeof(*out));
}

bool video_views_fit_frame(const video_views_map_t *map,
      unsigned frame_dims)
{
   unsigned i;
   unsigned frame_width  = VIDEO_SCALE_W(frame_dims);
   unsigned frame_height = VIDEO_SCALE_H(frame_dims);
   if (!map || !map->num_views)
      return false;
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      if (     v->x + v->width  > frame_width
            || v->y + v->height > frame_height)
         return false;
   }
   return true;
}

void video_views_scale(video_views_map_t *map,
      unsigned in_dims, unsigned out_dims)
{
   unsigned i;
   unsigned in_width   = VIDEO_SCALE_W(in_dims);
   unsigned in_height  = VIDEO_SCALE_H(in_dims);
   unsigned out_width  = VIDEO_SCALE_W(out_dims);
   unsigned out_height = VIDEO_SCALE_H(out_dims);
   if (!map || !in_width || !in_height || in_dims == out_dims)
      return;
   for (i = 0; i < map->num_views; i++)
   {
      struct retro_video_view *v = &map->views[i];
      v->aspect_ratio = (float)video_views_aspect(v);
      v->x      = (unsigned)(((double)v->x      * out_width)  / in_width);
      v->width  = (unsigned)(((double)v->width  * out_width)  / in_width);
      v->y      = (unsigned)(((double)v->y      * out_height) / in_height);
      v->height = (unsigned)(((double)v->height * out_height) / in_height);
      if (!v->width)
         v->width  = 1;
      if (!v->height)
         v->height = 1;
   }
}

double video_views_aspect(const struct retro_video_view *v)
{
   /* NaN falls through to width / height, as validate expects. */
   if (v->aspect_ratio > 0.0f)
      return v->aspect_ratio;
   return (double)v->width / v->height;
}

int video_views_find(const video_views_map_t *map,
      unsigned screen, unsigned eye)
{
   unsigned i;
   int left = -1;
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      if (v->screen != screen)
         continue;
      if (v->eye == RETRO_VIDEO_VIEW_EYE_NONE || v->eye == eye)
         return (int)i;
      if (v->eye == RETRO_VIDEO_VIEW_EYE_LEFT)
         left = (int)i;
   }
   return (eye == RETRO_VIDEO_VIEW_EYE_NONE) ? left : -1;
}

bool video_views_has_place(const video_views_map_t *map, unsigned screen)
{
   return (map->image & (1u << screen))
      || video_views_find(map, screen, RETRO_VIDEO_VIEW_EYE_NONE) >= 0;
}

/* @screen's chain of sized bases, from @screen, up to the screen that
 * sets its height: the chain's end, or the lowest-numbered screen
 * of a cycle in it. Returns that screen's place in @chain. Each base is
 * met once: the chain may cycle through sized bases. */
static unsigned video_views_extent_chain(const video_views_map_t *map,
      unsigned screen, unsigned *chain)
{
   unsigned n    = 0;
   unsigned seen = 0;
   unsigned s    = screen;
   for (;;)
   {
      unsigned b, i, low;
      seen     |= 1u << s;
      chain[n]  = s;
      if ((map->over & (1u << s)) || !(map->size[s] > 0.0f))
         return n;
      b = VIDEO_VIEWS_NIBBLE(map->base, s);
      /* An image left out by validation has no size to follow */
      if (     b >= RETRO_VIDEO_VIEWS_MAX || !video_views_has_place(map, b)
            || ((map->image & (1u << b)) && !map->image_dims[b]))
         return n;
      if (!(seen & (1u << b)))
      {
         s = b;
         n++;
         continue;
      }
      for (i = 0; chain[i] != b; i++) { }
      for (low = i; i <= n; i++)
         if (chain[i] < chain[low])
            low = i;
      return low;
   }
}

bool video_views_extent(const video_views_map_t *map, unsigned screen,
      unsigned rotation, double *w, double *h)
{
   unsigned k, root, r;
   unsigned chain[RETRO_VIDEO_VIEWS_MAX];
   double aspect;
   if (!video_views_has_place(map, screen))
      return false;
   root = video_views_extent_chain(map, screen, chain);
   r    = chain[root];
   if (map->image & (1u << r))
      *h = VIDEO_SCALE_H(map->image_dims[r]);
   else
   {
      const struct retro_video_view *v = &map->views[video_views_find(map,
            r, RETRO_VIDEO_VIEW_EYE_NONE)];
      *h = (rotation & 1) ? v->width : v->height;
   }
   for (k = 0; k < root; k++)
      *h *= map->size[chain[k]];
   if (map->image & (1u << screen))
      aspect = map->image_aspect[screen];
   else
   {
      aspect = video_views_aspect(&map->views[video_views_find(map, screen,
            RETRO_VIDEO_VIEW_EYE_NONE)]);
      if (rotation & 1)
         aspect = 1.0 / aspect;
   }
   *w = *h * aspect;
   return true;
}

/* Counter-clockwise about the centre of the unit root rectangle. */
static void video_views_turn_rect(video_views_frect_t *r, unsigned turn)
{
   double x = r->x;
   double w = r->w;
   switch (turn & 3u)
   {
      case 1:
         r->x = r->y;
         r->y = 1.0 - x - w;
         r->w = r->h;
         r->h = w;
         break;
      case 2:
         r->x = 1.0 - x - w;
         r->y = 1.0 - r->y - r->h;
         break;
      case 3:
         r->x = 1.0 - r->y - r->h;
         r->y = x;
         r->w = r->h;
         r->h = w;
         break;
   }
}

/* Counter-clockwise into a destination canvas of @dst_dims. */
static void video_views_turn_frect_in(video_views_frect_t *r,
      unsigned dst_dims, unsigned turn)
{
   double cw = VIDEO_SCALE_W(dst_dims);
   double ch = VIDEO_SCALE_H(dst_dims);
   double x  = r->x;
   double y  = r->y;
   double w  = r->w;
   double h  = r->h;
   switch (turn & 3u)
   {
      case 1:
         r->x = y;
         r->y = ch - x - w;
         r->w = h;
         r->h = w;
         break;
      case 2:
         r->x = cw - x - w;
         r->y = ch - y - h;
         break;
      case 3:
         r->x = cw - y - h;
         r->y = x;
         r->w = h;
         r->h = w;
         break;
   }
}

static void video_views_turn_rect_in(video_views_rect_t *r,
      unsigned dst_dims, unsigned turn)
{
   int cw = (int)VIDEO_SCALE_W(dst_dims);
   int ch = (int)VIDEO_SCALE_H(dst_dims);
   int x  = VIDEO_POS_X(r->pos);
   int y  = VIDEO_POS_Y(r->pos);
   int w  = (int)VIDEO_SCALE_W(r->dims);
   int h  = (int)VIDEO_SCALE_H(r->dims);
   switch (turn & 3u)
   {
      case 1:
         r->pos  = VIDEO_POS_PACK(y, ch - x - w);
         r->dims = VIDEO_SCALE_PACK(h, w);
         break;
      case 2:
         r->pos  = VIDEO_POS_PACK(cw - x - w, ch - y - h);
         break;
      case 3:
         r->pos  = VIDEO_POS_PACK(cw - y - h, x);
         r->dims = VIDEO_SCALE_PACK(h, w);
         break;
   }
}

static void video_views_layer_rect(const video_views_map_t *map, unsigned s,
      double aspect, unsigned core_turn, video_views_frect_t *out)
{
   const video_views_layer_t *layer = &map->stack.layers[s];
   out->x = layer->x;
   out->y = layer->y;
   out->w = layer->width;
   out->h = layer->height;
   if (!out->w && !out->h)
   {
      out->x = out->y = 0.0;
      out->w = out->h = 1.0;
   }
   else if (!out->w || !out->h)
   {
      double image_aspect = map->image_aspect[s];
      /* An upright rectangle is already in the turned root's frame. */
      if ((map->upright & (1u << s)) && (core_turn & 1u))
         aspect = 1.0 / aspect;
      if (!out->w)
      {
         out->w = out->h * image_aspect / aspect;
         if (out->w > VIDEO_VIEWS_LAYER_EXTENT)
            out->w = VIDEO_VIEWS_LAYER_EXTENT;
         out->x -= 0.5 * out->w;
      }
      else
      {
         out->h = out->w * aspect / image_aspect;
         if (out->h > VIDEO_VIEWS_LAYER_EXTENT)
            out->h = VIDEO_VIEWS_LAYER_EXTENT;
         out->y -= 0.5 * out->h;
      }
   }
   if (!(map->upright & (1u << s)))
      video_views_turn_rect(out, core_turn);
}

static bool video_views_measure_bounds(const video_views_map_t *map,
      unsigned root, double aspect, unsigned core_turn,
      video_views_frect_t *out)
{
   unsigned i;
   bool found = false;
   double x0 = 0.0, y0 = 0.0, x1 = 1.0, y1 = 1.0;
   if (     root >= map->num_screens || !(aspect > 0.0)
         || ((map->left_out | map->viewless | map->layer) & (1u << root)))
      return false;

   for (i = 0; i < map->stack.count; i++)
   {
      unsigned s = map->stack.order[i];
      video_views_frect_t r;
      if (map->stack.layers[s].root != root)
         continue;
      found = true;
      video_views_layer_rect(map, s, aspect, core_turn, &r);
      if (r.x < x0)
         x0 = r.x;
      if (r.y < y0)
         y0 = r.y;
      if (r.x + r.w > x1)
         x1 = r.x + r.w;
      if (r.y + r.h > y1)
         y1 = r.y + r.h;
   }
   out->x = x0;
   out->y = y0;
   out->w = x1 - x0;
   out->h = y1 - y0;
   return found;
}

bool video_views_stack_bounds(const video_views_map_t *map, unsigned root,
      float aspect, unsigned core_rotation, video_views_extent_t *out)
{
   video_views_frect_t r;
   if (root >= map->num_screens)
      return false;
   if ((map->upright | map->image) & (1u << root))
      core_rotation = 0;
   if (!video_views_measure_bounds(map, root, aspect, core_rotation, &r))
      return false;
   out->x      = (float)r.x;
   out->y      = (float)r.y;
   out->width  = (float)r.w;
   out->height = (float)r.h;
   return true;
}

static void video_views_anchor_rect(const video_views_frect_t *base,
      unsigned anchor, double w, double h, video_views_frect_t *out)
{
   unsigned cell;
   if (     anchor < RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT
         || anchor > RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT)
      anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   /* The anchors run through a 3x3 grid's cells, skipping its centre. */
   cell   = (anchor < RETRO_VIDEO_SCREEN_ANCHOR_RIGHT) ? anchor - 1 : anchor;
   out->x = base->x + (base->w - w) * (cell % 3) / 2.0;
   out->y = base->y + (base->h - h) * (cell / 3) / 2.0;
   out->w = w;
   out->h = h;
}

void video_views_inset(const video_views_frect_t *base, unsigned anchor,
      double size, double aspect, video_views_frect_t *out)
{
   double w, h;
   if (!(size <= 1.0))   /* NaN too */
      size = 1.0;
   h = base->h * size;
   w = h * aspect;
   if (w > base->w)
   {
      w = base->w;
      h = w / aspect;
   }
   video_views_anchor_rect(base, anchor, w, h, out);
}

bool video_views_eye_pair(const video_views_map_t *map, int eyes[2])
{
   unsigned i;
   eyes[0] = -1;
   eyes[1] = -1;
   for (i = 0; i < map->num_views; i++)
   {
      int e;
      if (map->views[i].eye == RETRO_VIDEO_VIEW_EYE_LEFT)
         e = 0;
      else if (map->views[i].eye == RETRO_VIDEO_VIEW_EYE_RIGHT)
         e = 1;
      else
         continue;
      if (eyes[e] >= 0)
         break;
      eyes[e] = (int)i;
   }
   if (     i < map->num_views || eyes[0] < 0 || eyes[1] < 0
         || (map->left_out & (  (1u << map->views[eyes[0]].screen)
                              | (1u << map->views[eyes[1]].screen))))
   {
      eyes[0] = -1;
      eyes[1] = -1;
      return false;
   }
   return true;
}

/* @s's rank in the layout, by number where none is given. */
static unsigned video_views_rank(const video_views_map_t *map, unsigned s)
{
   unsigned place = VIDEO_VIEWS_NIBBLE(map->place, s);
   return place ? place : s + 1;
}

bool video_views_select_screens(const video_views_map_t *map,
      unsigned roots, video_views_map_t *out, unsigned *index)
{
   unsigned i, s, sel, large, n = 0;
   unsigned num[RETRO_VIDEO_VIEWS_MAX];
   memset(out, 0, sizeof(*out));
   if (!map)
      return false;
   /* An inset only with its base */
   sel = video_views_with_insets(map, roots & ~map->over)
         & ((1u << map->num_screens) - 1);
   for (s = 0; s < map->num_screens; s++)
      if (sel & (1u << s))
         num[s] = n++;
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      if (!(sel & (1u << v->screen)))
         continue;
      index[out->num_views]               = i;
      out->views[out->num_views]          = *v;
      out->views[out->num_views++].screen = num[v->screen];
   }
   if (!out->num_views && !(sel & map->image))
      return false;
   /* Selected screens with no view count too; viewless marks them. */
   out->num_screens = n;
   /* Only the lowest-numbered emphasised one: a screen in its partner's
    * place has another number. */
   large  = video_views_swapped(map, video_views_roots(map) & sel)
         & map->emphasis;
   large &= ~large + 1;
   for (s = 0; s < map->num_screens; s++)
   {
      unsigned j, b, partner;
      unsigned held = s;   /* whose place it takes */
      if (!(sel & (1u << s)))
         continue;
      j              = num[s];
      b              = VIDEO_VIEWS_NIBBLE(map->base, s);
      if ((partner = VIDEO_VIEWS_NIBBLE(map->swap, s)))
      {
         if (sel & (1u << (partner - 1)))
            out->swap |= (uint32_t)(num[partner - 1] + 1) << (j * 4);
         else
            held = partner - 1;
      }
      out->place    |= (uint32_t)video_views_rank(map, held) << (j * 4);
      out->emphasis |= ((large >> held) & 1u) << j;
      out->no_input |= ((map->no_input >> s) & 1u) << j;
      out->viewless |= ((map->viewless >> s) & 1u) << j;
      out->left_out |= ((map->left_out >> s) & 1u) << j;
      out->blank    |= ((map->blank    >> s) & 1u) << j;
      out->over     |= ((map->over     >> s) & 1u) << j;
      out->image    |= ((map->image    >> s) & 1u) << j;
      out->image_argb |= ((map->image_argb >> s) & 1u) << j;
      out->nearest  |= ((map->nearest  >> s) & 1u) << j;
      out->integer  |= ((map->integer  >> s) & 1u) << j;
      out->integer_core |= ((map->integer_core >> s) & 1u) << j;
      /* A sized root's base on another display: it sizes itself. */
      out->base     |= (uint32_t)((sel & (1u << b)) ? num[b] : j) << (j * 4);
      out->anchor   |= (uint32_t)VIDEO_VIEWS_NIBBLE(map->anchor, s)
            << (j * 4);
      out->opacity[j]      = map->opacity[s];
      out->size[j]         = map->size[s];
      out->image_dims[j]   = map->image_dims[s];
      out->image_aspect[j] = map->image_aspect[s];
      out->image_tex[j]    = map->image_tex[s];
      out->image_gen[j]    = map->image_gen[s];
   }
   return true;
}

bool video_views_split(unsigned mode, unsigned gap, unsigned frame_dims,
      float pixel_aspect, video_views_map_t *out)
{
   unsigned i;
   struct retro_video_view v[2];
   unsigned w = VIDEO_SCALE_W(frame_dims);
   unsigned h = VIDEO_SCALE_H(frame_dims);
   bool stacked = (mode == VIDEO_SPLIT_SCREENS_STACKED);
   unsigned len = stacked ? h : w;

   memset(out, 0, sizeof(*out));
   if (     (mode != VIDEO_SPLIT_SCREENS_STACKED
          && mode != VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE)
         || !w || !h || gap >= len || (len - gap) < 2)
      return false;
   len = (len - gap) / 2;
   for (i = 0; i < 2; i++)
   {
      v[i].x            = stacked ? 0 : i * (len + gap);
      v[i].y            = stacked ? i * (len + gap) : 0;
      v[i].width        = stacked ? w : len;
      v[i].height       = stacked ? len : h;
      v[i].screen       = i;
      v[i].eye          = RETRO_VIDEO_VIEW_EYE_NONE;
      v[i].aspect_ratio = 0.0f;
      if (pixel_aspect > 0.0f)
      {
         float aspect = pixel_aspect * (float)v[i].width
            / (float)v[i].height;
         /* the range video_views_validate() takes */
         if (aspect >= 0.01f && aspect <= 100.0f)
            v[i].aspect_ratio = aspect;
      }
   }
   return video_views_validate(v, 2, out);
}

bool video_views_snapshot(const video_views_map_t *map,
      unsigned frame_dims, unsigned out_dims,
      video_views_map_t *out)
{
   if (!video_views_fit_frame(map, frame_dims))
   {
      memset(out, 0, sizeof(*out));
      return false;
   }
   *out = *map;
   video_views_scale(out, frame_dims, out_dims);
   return true;
}

static int video_views_round(double v)
{
   return (int)floor(v + 0.5);
}

/* The scale at which screens of w x h in all, with gaps_w gaps across and
 * gaps_h down between them, fit an area of size dims. With @hold, a gap
 * that alone keeps them under 1x shrinks to the room they leave there. */
static double video_views_fit_scale(double w, double h, unsigned gaps_w,
      unsigned gaps_h, double *gap, unsigned dims, bool integer, bool hold)
{
   double cw    = VIDEO_SCALE_W(dims);
   double ch    = VIDEO_SCALE_H(dims);
   double scale = cw / (w + gaps_w * *gap);
   if (ch / (h + gaps_h * *gap) < scale)
      scale = ch / (h + gaps_h * *gap);
   /* As in video_views_whole_scale(), a rounding error over still fits */
   if (     hold && *gap > 0.0 && scale < 1.0
         && w <= cw * (1.0 + 1e-6) && h <= ch * (1.0 + 1e-6))
   {
      if (gaps_w && gaps_w * *gap > cw - w)
         *gap = (cw - w) / gaps_w;
      if (gaps_h && gaps_h * *gap > ch - h)
         *gap = (ch - h) / gaps_h;
      if (*gap < 0.0)
         *gap = 0.0;
      return 1.0;
   }
   if (integer && scale >= 1.0)
      scale = floor(scale);
   return scale;
}

/* The screens' extents in one pass: the sums and the largest of their
 * widths and heights. */
typedef struct video_views_fit_extent
{
   double sum_w;
   double sum_h;
   double max_w;
   double max_h;
   unsigned count;
} video_views_fit_extent_t;

/* The grid Auto picked: rows x cols cells of max_w x max_h at scale. */
typedef struct video_views_grid
{
   double scale;
   unsigned rows;
   unsigned cols;
} video_views_grid_t;

static void video_views_fit_measure(unsigned count, const double *disp_w,
      const double *disp_h, video_views_fit_extent_t *e)
{
   unsigned i;

   e->sum_w = 0.0;
   e->sum_h = 0.0;
   e->max_w = 0.0;
   e->max_h = 0.0;
   e->count = count;
   for (i = 0; i < count; i++)
   {
      e->sum_w += disp_w[i];
      e->sum_h += disp_h[i];
      if (disp_w[i] > e->max_w)
         e->max_w = disp_w[i];
      if (disp_h[i] > e->max_h)
         e->max_h = disp_h[i];
   }
}

/* Rows of the grid that shows count cells biggest in an area of dims;
 * a tie goes to fewer empty cells, then fewer rows. */
static unsigned video_views_grid_rows(unsigned count, double cell_w,
      double cell_h, double gap, unsigned dims, bool integer, bool hold,
      double *best_scale)
{
   unsigned r;
   unsigned rows  = 0;
   unsigned empty = 0;
   double best    = 0.0;

   for (r = 1; r <= count; r++)
   {
      unsigned cols = (count + r - 1) / r;
      unsigned e    = r * cols - count;
      double held   = gap;
      double scale  = video_views_fit_scale(cols * cell_w, r * cell_h,
            cols - 1, r - 1, &held, dims, integer, hold);
      if (     rows
            && (   scale < best * (1.0 - 1e-6)
               || (scale <= best * (1.0 + 1e-6) && e >= empty)))
         continue;
      rows  = r;
      empty = e;
      best  = scale;
   }
   *best_scale = best;
   return rows;
}

/* The grid of count items in an area of size cdims: their extent in e
 * and the grid that shows them biggest in g; its scale, 0 with no
 * item. */
static double video_views_grid_measure(unsigned count,
      const double *disp_w, const double *disp_h, unsigned cdims,
      bool integer, video_views_fit_extent_t *e, video_views_grid_t *g)
{
   video_views_fit_measure(count, disp_w, disp_h, e);
   g->scale = 0.0;
   g->rows  = 0;
   g->cols  = 0;
   if (!count)
      return 0.0;

   g->rows = video_views_grid_rows(count, e->max_w, e->max_h, 0.0, cdims,
         integer, false, &g->scale);
   g->cols = (count + g->rows - 1) / g->rows;
   return g->scale;
}

/* The e->count items as grid g within an area of size cdims: equal
 * cells of the largest item's size, gap apart, each item centred in its
 * own, a short last row centred. */
static void video_views_fit_grid(const double *disp_w,
      const double *disp_h, double gap, unsigned cdims,
      const video_views_fit_extent_t *e, const video_views_grid_t *g,
      video_views_frect_t *fit)
{
   unsigned i;
   unsigned last   = (e->count - 1) / g->cols;
   unsigned in_end = e->count - last * g->cols;
   double cell_w   = e->max_w * g->scale;
   double cell_h   = e->max_h * g->scale;
   double space    = gap * g->scale;
   double step_w   = cell_w + space;
   double step_h   = cell_h + space;
   double ox       = ((double)VIDEO_SCALE_W(cdims)
         - (g->cols * cell_w + (g->cols - 1) * space)) / 2.0;
   double oy       = ((double)VIDEO_SCALE_H(cdims)
         - (g->rows * cell_h + (g->rows - 1) * space)) / 2.0;

   for (i = 0; i < e->count; i++)
   {
      double x, y, w, h;
      unsigned row, in_row;
      row         = i / g->cols;
      in_row      = (row == last) ? in_end : g->cols;
      w           = disp_w[i] * g->scale;
      h           = disp_h[i] * g->scale;
      x           = ox + (i % g->cols) * step_w
                       + (g->cols - in_row) * step_w / 2.0
                       + (cell_w - w) / 2.0;
      y           = oy + row * step_h + (cell_h - h) / 2.0;
      fit[i].x    = x;
      fit[i].y    = y;
      fit[i].w    = w;
      fit[i].h    = h;
   }
}

/* How Auto shows screens of extent e in an area of size cdims: as a row,
 * a column, or a grid of equal cells (VIDEO_SCREEN_LAYOUT_AUTO, filling
 * g). The biggest wins; a tie goes to fewer empty cells, then fewer
 * rows. */
static unsigned video_views_auto_layout(const video_views_fit_extent_t *e,
      double gap, unsigned cdims, bool integer, bool hold,
      video_views_grid_t *g)
{
   double scale;
   double held    = gap;
   unsigned empty = 0;
   unsigned pick  = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   double best    = video_views_fit_scale(e->sum_w, e->max_h, e->count - 1,
         0, &held, cdims, integer, hold);
   unsigned rows  = video_views_grid_rows(e->count, e->max_w, e->max_h, gap,
         cdims, integer, hold, &scale);

   if (rows > 1 && rows < e->count && scale > best * (1.0 + 1e-6))
   {
      g->rows  = rows;
      g->cols  = (e->count + rows - 1) / rows;
      g->scale = scale;
      empty    = g->rows * g->cols - e->count;
      best     = scale;
      pick     = VIDEO_SCREEN_LAYOUT_AUTO;
   }
   held  = gap;
   scale = video_views_fit_scale(e->max_w, e->sum_h, 0, e->count - 1, &held,
         cdims, integer, hold);
   if (     scale > best * (1.0 + 1e-6)
         || (scale >= best * (1.0 - 1e-6) && empty))
      pick = VIDEO_SCREEN_LAYOUT_VERTICAL;
   return pick;
}

/* A merged map's consoles as the grid's items, each console's slots
 * arranged by the layout within its item; Auto and the layouts after it
 * take the arrangement the grid shows bigger, a tie to Column. */
static void video_views_fit_units(const video_views_layout_params_t *p,
      unsigned cdims, const unsigned *slots, unsigned count,
      const double *disp_w, const double *disp_h, video_views_frect_t *fit)
{
   unsigned i, u, a;
   /* [0] stacks a console's screens, [1] lines them up */
   double unit_w[2][RETRO_VIDEO_VIEWS_MAX];
   double unit_h[2][RETRO_VIDEO_VIEWS_MAX];
   double pos[RETRO_VIDEO_VIEWS_MAX];
   video_views_fit_extent_t e;
   video_views_grid_t g;
   video_views_frect_t item[RETRO_VIDEO_VIEWS_MAX];
   unsigned at[VIDEO_VIEWS_MAX_SLOTS];   /* a slot's item */
   const video_views_map_t *map = p->map;
   unsigned units               = 0;

   /* A console with nothing here takes no item */
   for (u = 0; u < map->num_units; u++)
   {
      unsigned n   = units;
      unit_w[0][n] = unit_h[0][n] = 0.0;
      unit_w[1][n] = unit_h[1][n] = 0.0;
      pos[n]       = 0.0;
      for (i = 0; i < count; i++)
      {
         if (map->unit[video_views_find(map, slots[i],
                  RETRO_VIDEO_VIEW_EYE_NONE)] != u)
            continue;
         at[i] = n;
         units = n + 1;
         if (disp_w[i] > unit_w[0][n])
            unit_w[0][n] = disp_w[i];
         unit_h[0][n] += disp_h[i];
         unit_w[1][n] += disp_w[i];
         if (disp_h[i] > unit_h[1][n])
            unit_h[1][n] = disp_h[i];
      }
   }

   a = (p->screen_layout == VIDEO_SCREEN_LAYOUT_HORIZONTAL) ? 1 : 0;
   if (p->screen_layout >= VIDEO_SCREEN_LAYOUT_AUTO)
   {
      double col = video_views_grid_measure(units, unit_w[0],
            unit_h[0], cdims, p->scale_integer, &e, &g);
      double row = video_views_grid_measure(units, unit_w[1],
            unit_h[1], cdims, p->scale_integer, &e, &g);
      a = (row > col * (1.0 + 1e-6)) ? 1 : 0;
   }

   video_views_grid_measure(units, unit_w[a], unit_h[a], cdims,
         p->scale_integer, &e, &g);
   video_views_fit_grid(unit_w[a], unit_h[a], 0.0, cdims, &e, &g, item);

   for (i = 0; i < count; i++)
   {
      int x0, y0;
      double sx, sy, x, y, w, h;
      u  = at[i];
      x0 = video_views_round(item[u].x);
      y0 = video_views_round(item[u].y);
      sx = VIDEO_SCALE_CLAMP(video_views_round(item[u].x + item[u].w) - x0)
         / unit_w[a][u];
      sy = VIDEO_SCALE_CLAMP(video_views_round(item[u].y + item[u].h) - y0)
         / unit_h[a][u];
      w  = disp_w[i] * sx;
      h  = disp_h[i] * sy;
      x  = VIDEO_POS_CLAMP(x0);
      y  = VIDEO_POS_CLAMP(y0);
      if (a)
      {
         x      += pos[u];
         y      += (unit_h[a][u] - disp_h[i]) * sy / 2.0;
         pos[u] += w;
      }
      else
      {
         x      += (unit_w[a][u] - disp_w[i]) * sx / 2.0;
         y      += pos[u];
         pos[u] += h;
      }
      fit[i].x = x;
      fit[i].y = y;
      fit[i].w = w;
      fit[i].h = h;
   }
}

/* A screen's own Integer Scale. A quotient a rounding error short of a
 * whole number is that number. */
static double video_views_whole_scale(double scale)
{
   double whole = floor(scale + 1e-6);
   return whole >= 1.0 ? whole : scale;
}

/* The sizes of slots at scales k in fit; those after the first as a
 * group, gap apart in a column or a row; and the box around the first
 * and that group beside it. */
static void video_views_measure_large(const double *disp_w,
      const double *disp_h, const double *k, unsigned count, bool column,
      double gap, video_views_frect_t *fit, video_views_frect_t *group,
      video_views_frect_t *box)
{
   unsigned i;

   group->w = 0.0;
   group->h = 0.0;
   for (i = 0; i < count; i++)
   {
      double w = disp_w[i] * k[i];
      double h = disp_h[i] * k[i];
      fit[i].w = w;
      fit[i].h = h;
      if (!i)
         continue;
      if (column)
      {
         group->h += (i > 1) ? gap + h : h;
         if (w > group->w)
            group->w = w;
      }
      else
      {
         group->w += (i > 1) ? gap + w : w;
         if (h > group->h)
            group->h = h;
      }
   }
   if (column)
   {
      box->w = fit[0].w + gap + group->w;
      box->h = (group->h > fit[0].h) ? group->h : fit[0].h;
   }
   else
   {
      box->w = (group->w > fit[0].w) ? group->w : fit[0].w;
      box->h = fit[0].h + gap + group->h;
   }
}

/* Large + Small and Hybrid: the first slot at ratio times the scale of
 * the others, each then floored where its screen is in @on. */
static void video_views_fit_large(const video_views_layout_params_t *p,
      unsigned cdims, const unsigned *slots, unsigned count, unsigned on,
      const double *disp_w, const double *disp_h, video_views_frect_t *fit)
{
   unsigned i;
   double k[VIDEO_VIEWS_MAX_SLOTS];
   video_views_frect_t group, box;
   double scale;
   double cw         = VIDEO_SCALE_W(cdims);
   double ch         = VIDEO_SCALE_H(cdims);
   double gap        = p->gap;
   unsigned position = p->small_position;
   bool column       = position < VIDEO_SMALL_POSITION_ABOVE;
   bool before       = position == VIDEO_SMALL_POSITION_ABOVE
         || (column && position >= VIDEO_SMALL_POSITION_LEFT_TOP);

   for (i = 0; i < count; i++)
      k[i] = (i && p->ratio > 1.0f) ? 1.0 / p->ratio : 1.0;
   video_views_measure_large(disp_w, disp_h, k, count, column, gap,
         fit, &group, &box);
   scale = cw / box.w;
   if (ch / box.h < scale)
      scale = ch / box.h;
   /* As in video_views_fit(): no rectangles */
   if (!(scale > 0.0) || scale > DBL_MAX)
   {
      for (i = 0; i < count; i++)
         fit[i].x = fit[i].y = fit[i].w = fit[i].h = 0.0;
      return;
   }
   for (i = 0; i < count; i++)
   {
      k[i] *= scale;
      if (on & (1u << slots[i]))
         k[i] = video_views_whole_scale(k[i]);
   }
   gap  *= k[0];
   video_views_measure_large(disp_w, disp_h, k, count, column, gap,
         fit, &group, &box);

   box.x = (cw - box.w) / 2.0;
   box.y = (ch - box.h) / 2.0;
   if (column)
   {
      /* Top, middle or bottom */
      double align = (position % 3) / 2.0;
      fit[0].x = box.x + (before ? group.w + gap : 0.0);
      fit[0].y = box.y + (box.h - fit[0].h) * align;
      group.x  = box.x + (before ? 0.0 : fit[0].w + gap);
      group.y  = box.y + (box.h - group.h) * align;
   }
   else
   {
      fit[0].x = box.x + (box.w - fit[0].w) / 2.0;
      fit[0].y = box.y + (before ? group.h + gap : 0.0);
      group.x  = box.x + (box.w - group.w) / 2.0;
      group.y  = box.y + (before ? 0.0 : fit[0].h + gap);
   }
   for (i = 1; i < count; i++)
   {
      fit[i].x = group.x;
      fit[i].y = group.y;
      if (column)
      {
         fit[i].x += (group.w - fit[i].w) / 2.0;
         group.y  += fit[i].h + gap;
      }
      else
      {
         fit[i].y += (group.h - fit[i].h) / 2.0;
         group.x  += fit[i].w + gap;
      }
   }
}

/* At 1x, cropping an asymmetric stack must not push the game out of
 * the area. Centre the root on the axes where it would be cropped. */
static void video_views_keep_cropped_root(const video_views_frect_t *area,
      const video_views_frect_t *bounds, video_views_frect_t *fit)
{
   double w = fit->w / bounds->w;
   double h = fit->h / bounds->h;
   double x = fit->x - bounds->x * w;
   double y = fit->y - bounds->y * h;
   if (x < area->x || x + w > area->x + area->w)
      fit->x = area->x + (area->w - w) / 2.0 + bounds->x * w;
   if (y < area->y || y + h > area->y + area->h)
      fit->y = area->y + (area->h - h) / 2.0 + bounds->y * h;
}

/* At the shared 1x fallback, allocate disjoint cells from the roots
 * alone: art outside its own cell cannot displace the next root. */
static void video_views_fit_shared_crop(const unsigned *slots, unsigned count,
      unsigned cdims, bool vertical, const video_views_grid_t *grid,
      const double *disp_w, const double *disp_h,
      const video_views_stack_fit_t *stacks, video_views_frect_t *fit,
      video_views_crop_cell_t *cells)
{
   unsigned i;
   double total = 0.0, pos = 0.0;
   double cw = VIDEO_SCALE_W(cdims);
   double ch = VIDEO_SCALE_H(cdims);
   if (!grid)
      for (i = 0; i < count; i++)
      {
         const video_views_stack_fit_t *stack = &stacks[slots[i]];
         double extent = vertical ? disp_h[i] : disp_w[i];
         if (stack->w > 0.0)
            extent /= vertical ? stack->bounds.h : stack->bounds.w;
         total += extent;
      }
   for (i = 0; i < count; i++)
   {
      const video_views_stack_fit_t *stack = &stacks[slots[i]];
      video_views_crop_cell_t *cell = &cells[i];
      video_views_frect_t *r = &fit[i];
      video_views_frect_t area;
      double w = disp_w[i];
      double h = disp_h[i];
      if (stack->w > 0.0)
      {
         w /= stack->bounds.w;
         h /= stack->bounds.h;
      }
      if (grid)
      {
         unsigned row   = i / grid->cols;
         unsigned used  = count - row * grid->cols;
         double col     = i % grid->cols;
         if (used < grid->cols)
            col += (grid->cols - used) / 2.0;
         cell->left   = cw * col / grid->cols;
         cell->top    = ch * row / grid->rows;
         cell->right  = cw * (col + 1.0) / grid->cols;
         cell->bottom = ch * (row + 1u) / grid->rows;
      }
      else if (vertical)
      {
         cell->left   = 0.0;
         cell->top    = ch * pos / total;
         cell->right  = cw;
         pos         += h;
         cell->bottom = ch * pos / total;
      }
      else
      {
         cell->left   = cw * pos / total;
         cell->top    = 0.0;
         pos         += w;
         cell->right  = cw * pos / total;
         cell->bottom = ch;
      }
      area.x = cell->left;
      area.y = cell->top;
      area.w = cell->right - cell->left;
      area.h = cell->bottom - cell->top;
      r->w = disp_w[i];
      r->h = disp_h[i];
      r->x = area.x + (area.w - r->w) / 2.0;
      r->y = area.y + (area.h - r->h) / 2.0;
      if (stack->w > 0.0)
         video_views_keep_cropped_root(&area, &stack->bounds, r);
   }
}

/* Fit the @count @slots in order: @fit and @cells are by slot, @stacks by
 * screen. Return the arrangement of the clipping cells at the shared 1x
 * fallback, or LAST if no cells are needed. */
static enum video_screen_layout video_views_fit(
      const video_views_layout_params_t *p, unsigned cdims,
      const unsigned *slots, unsigned count,
      const video_views_stack_fit_t *stacks, video_views_frect_t *fit,
      video_views_crop_cell_t *cells)
{
   unsigned i;
   double disp_w[VIDEO_VIEWS_MAX_SLOTS];
   double disp_h[VIDEO_VIEWS_MAX_SLOTS];
   double tw, th, scale, ox, oy, pos = 0.0;
   video_views_fit_extent_t e;
   const video_views_map_t *map = p->map;
   unsigned cw   = VIDEO_SCALE_W(cdims);
   unsigned ch   = VIDEO_SCALE_H(cdims);
   unsigned first = slots[0];
   bool vertical = (p->screen_layout != VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   /* The one-screen settings; an image keeps its aspect */
   bool single   = count == 1 && (!(map->image & (1u << first))
         || (stacks && stacks[first].w > 0.0));
   /* A root alone takes its own Integer Scale; roots sharing the area
    * are integer when each is On without the core's INTEGER */
   unsigned on   = count == 1 ? map->integer
      : (map->integer & ~map->integer_core)
      | (p->scale_integer ? map->integer_core : 0u);
   bool integer  = true;
   bool has_stack = false;
   double gap    = p->gap;
   /* Small Screen Size applies; such a layout never crops */
   bool reduced  = count > 1 && p->small_size && p->small_size < 100
         && p->screen_layout <= VIDEO_SCREEN_LAYOUT_HORIZONTAL;

   for (i = 0; i < count; i++)
      if (!(on & (1u << slots[i])))
         integer = false;

   if (single && p->stretch && !integer)
   {
      fit[0].x = fit[0].y = 0.0;
      fit[0].w = cw;
      fit[0].h = ch;
      return VIDEO_SCREEN_LAYOUT_LAST;
   }

   /* A capped canvas still uses the window's custom viewport. A full
    * side-by-side layout fits in one eye's own smaller viewport. */
   if (     single && p->custom_vp
         && (cdims == p->dims
            || (stacks && p->stereo_mode != VIDEO_STEREO_MODE_SBS_FULL)))
   {
      double sx = (double)cw / VIDEO_SCALE_W(p->dims);
      double sy = (double)ch / VIDEO_SCALE_H(p->dims);
      fit[0].x = VIDEO_POS_X(p->custom_vp->pos) * sx;
      fit[0].y = VIDEO_POS_Y(p->custom_vp->pos) * sy;
      fit[0].w = VIDEO_SCALE_W(p->custom_vp->dims) * sx;
      fit[0].h = VIDEO_SCALE_H(p->custom_vp->dims) * sy;
      return VIDEO_SCREEN_LAYOUT_LAST;
   }

   for (i = 0; i < count; i++)
   {
      unsigned s = slots[i];
      if (stacks && stacks[s].w > 0.0)
      {
         disp_w[i] = stacks[s].w;
         disp_h[i] = stacks[s].h;
         has_stack = true;
      }
      else
      {
         video_views_extent(map, s, p->rotation, &disp_w[i], &disp_h[i]);
         if (single && p->single_aspect > 0.0f)
            disp_w[i] = disp_h[i] * ((p->rotation & 1)
                  ? 1.0 / p->single_aspect : p->single_aspect);
      }
   }

   if (map->num_units >= 2)
   {
      video_views_fit_units(p, cdims, slots, count, disp_w, disp_h, fit);
      return VIDEO_SCREEN_LAYOUT_LAST;
   }

   if (count > 1 && p->screen_layout >= VIDEO_SCREEN_LAYOUT_LARGE_SMALL)
   {
      video_views_fit_large(p, cdims, slots, count, on, disp_w, disp_h, fit);
      return VIDEO_SCREEN_LAYOUT_LAST;
   }

   for (i = 1; reduced && i < count; i++)
   {
      disp_w[i] = disp_w[i] * p->small_size / 100.0;
      disp_h[i] = disp_h[i] * p->small_size / 100.0;
   }
   video_views_fit_measure(count, disp_w, disp_h, &e);

   if (p->screen_layout == VIDEO_SCREEN_LAYOUT_AUTO)
   {
      video_views_grid_t g = {0};
      unsigned pick = video_views_auto_layout(&e, gap, cdims,
            p->scale_integer, integer, &g);
      if (pick == VIDEO_SCREEN_LAYOUT_AUTO)
      {
         /* Again, for the gap this grid keeps */
         g.scale = video_views_fit_scale(g.cols * e.max_w, g.rows * e.max_h,
               g.cols - 1, g.rows - 1, &gap, cdims,
               p->scale_integer || (integer && has_stack), integer);
         if (integer && has_stack && g.scale > 0.0 && g.scale < 1.0)
         {
            video_views_fit_shared_crop(slots, count, cdims, false, &g,
                  disp_w, disp_h, stacks, fit, cells);
            return VIDEO_SCREEN_LAYOUT_AUTO;
         }
         video_views_fit_grid(disp_w, disp_h, gap, cdims, &e, &g, fit);
         return VIDEO_SCREEN_LAYOUT_LAST;
      }
      vertical = (pick != VIDEO_SCREEN_LAYOUT_HORIZONTAL);
   }

   tw = vertical ? e.max_w : e.sum_w;
   th = vertical ? e.sum_h : e.max_h;

   scale = video_views_fit_scale(tw, th, vertical ? 0 : count - 1,
         vertical ? count - 1 : 0, &gap, cdims, integer, integer);
   if (integer && has_stack && !reduced && scale > 0.0 && scale < 1.0)
   {
      if (count > 1)
      {
         video_views_fit_shared_crop(slots, count, cdims, vertical, NULL,
               disp_w, disp_h, stacks, fit, cells);
         return vertical ? VIDEO_SCREEN_LAYOUT_VERTICAL
            : VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      }
      scale = 1.0;
   }
   /* Extents a double cannot scale (NaN too): no rectangles */
   if (!(scale > 0.0) || scale > DBL_MAX)
   {
      for (i = 0; i < count; i++)
         fit[i].x = fit[i].y = fit[i].w = fit[i].h = 0.0;
      return VIDEO_SCREEN_LAYOUT_LAST;
   }
   if (reduced)
   {
      /* Each reduced screen by its own Integer Scale, then measured
       * again so that the whole stays centred */
      double own  = scale * (p->small_size / 100.0);
      double part = video_views_whole_scale(own) / own;
      for (i = 1; i < count; i++)
         if (on & (1u << slots[i]))
         {
            disp_w[i] *= part;
            disp_h[i] *= part;
         }
      video_views_fit_measure(count, disp_w, disp_h, &e);
      tw = vertical ? e.max_w : e.sum_w;
      th = vertical ? e.sum_h : e.max_h;
   }
   if (vertical)
      th += (count - 1) * gap;
   else
      tw += (count - 1) * gap;
   ox = ((double)cw - tw * scale) / 2.0;
   oy = ((double)ch - th * scale) / 2.0;

   for (i = 0; i < count; i++)
   {
      double x, y;
      double w = disp_w[i] * scale;
      double h = disp_h[i] * scale;
      if (vertical)
      {
         x    = ox + (tw - disp_w[i]) * scale / 2.0;
         y    = oy + pos;
         pos += h + gap * scale;
      }
      else
      {
         x    = ox + pos;
         y    = oy + (th - disp_h[i]) * scale / 2.0;
         pos += w + gap * scale;
      }
      fit[i].x = x;
      fit[i].y = y;
      fit[i].w = w;
      fit[i].h = h;
   }
   if (     single && integer && has_stack && scale == 1.0
         && (tw > cw || th > ch))
   {
      video_views_frect_t area;
      area.x = area.y = 0.0;
      area.w = cw;
      area.h = ch;
      video_views_keep_cropped_root(&area, &stacks[first].bounds, &fit[0]);
   }
   return VIDEO_SCREEN_LAYOUT_LAST;
}

static bool video_views_uses_custom_vp(const video_views_layout_params_t *p,
      unsigned cdims, const unsigned *slots, unsigned count,
      const video_views_stack_fit_t *stacks)
{
   unsigned first = slots[0];
   bool single    = count == 1 && (!(p->map->image & (1u << first))
         || (stacks && stacks[first].w > 0.0));
   if (!single || !p->custom_vp)
      return false;
   if (p->stretch && !(p->map->integer & (1u << first)))
      return false;
   return cdims == p->dims
      || (stacks && p->stereo_mode != VIDEO_STEREO_MODE_SBS_FULL);
}

/* Inset @s's floating rectangle over its base's, @b, in the same units. */
static void video_views_fit_inset_frect(const video_views_layout_params_t *p,
      unsigned s, const video_views_frect_t *b, video_views_frect_t *r)
{
   double w = 1.0, h = 1.0;
   const video_views_map_t *map = p->map;
   video_views_extent(map, s, p->rotation, &w, &h);
   video_views_inset(b, VIDEO_VIEWS_NIBBLE(map->anchor, s), map->size[s],
         w / h, r);
   /* Its Integer Scale: a whole multiple of its height; the anchor's
    * point does not move with the size */
   if ((map->integer & (1u << s)) && r->h >= h)
      video_views_inset(b, VIDEO_VIEWS_NIBBLE(map->anchor, s),
            floor(r->h / h) * h / b->h, w / h, r);
}

static void video_views_round_inset(const video_views_frect_t *r,
      video_views_rect_t *out)
{
   int x0 = video_views_round(r->x);
   int y0 = video_views_round(r->y);
   int x1 = video_views_round(r->x + r->w);
   int y1 = video_views_round(r->y + r->h);
   if (x1 <= x0)
      x1 = x0 + 1;
   if (y1 <= y0)
      y1 = y0 + 1;
   out->pos  = VIDEO_POS_PACK(x0, y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
}

/* Inset @s's rectangle over its base's, @br, in the same units. */
static void video_views_fit_inset(const video_views_layout_params_t *p,
      unsigned s, const video_views_rect_t *br, video_views_rect_t *out)
{
   video_views_frect_t b, r;
   b.x = VIDEO_POS_X(br->pos);
   b.y = VIDEO_POS_Y(br->pos);
   b.w = VIDEO_SCALE_W(br->dims);
   b.h = VIDEO_SCALE_H(br->dims);
   video_views_fit_inset_frect(p, s, &b, &r);
   video_views_round_inset(&r, out);
}

/* Map r from an area of size cdims into area, scaling as needed. */
static void video_views_place(const video_views_rect_t *r,
      unsigned cdims, const video_views_rect_t *area,
      video_views_rect_t *out)
{
   int rx    = VIDEO_POS_X(r->pos);
   int ry    = VIDEO_POS_Y(r->pos);
   double sx = (double)VIDEO_SCALE_W(area->dims) / VIDEO_SCALE_W(cdims);
   double sy = (double)VIDEO_SCALE_H(area->dims) / VIDEO_SCALE_H(cdims);
   int x0    = video_views_round(rx * sx);
   int y0    = video_views_round(ry * sy);
   int x1    = video_views_round((rx + (int)VIDEO_SCALE_W(r->dims)) * sx);
   int y1    = video_views_round((ry + (int)VIDEO_SCALE_H(r->dims)) * sy);
   out->pos  = VIDEO_POS_PACK(VIDEO_POS_X(area->pos) + x0,
         VIDEO_POS_Y(area->pos) + y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
}

unsigned video_views_roots(const video_views_map_t *map)
{
   return ((1u << map->num_screens) - 1)
         & ~(map->viewless | map->left_out | map->over | map->layer);
}

unsigned video_views_with_insets(const video_views_map_t *map,
      unsigned roots)
{
   unsigned s;
   unsigned insets = map->over & ~(map->viewless | map->left_out);
   unsigned out    = roots & ~map->layer;
   roots           = out;
   for (s = 0; s < map->num_screens; s++)
      if (insets & (1u << s))
      {
         unsigned b = VIDEO_VIEWS_NIBBLE(map->base, s);
         if (map->layer & (1u << b))
         {
            unsigned hidden = map->left_out | (map->layer & ~map->stack.bounds);
            b = video_views_stack_base(map, NULL, b, hidden);
         }
         if (b < RETRO_VIDEO_VIEWS_MAX && (roots & (1u << b)))
            out |= 1u << s;
      }
   return out;
}

/* Adds @s to the @count screens of @list, kept by @key, then number. */
static void video_views_insert(unsigned *list, unsigned count,
      const unsigned *key, unsigned s)
{
   for (; count && key[list[count - 1]] > key[s]; count--)
      list[count] = list[count - 1];
   list[count] = s;
}

static void video_views_pair(video_views_map_t *map, unsigned a, unsigned b)
{
   map->swap |= (uint32_t)(b + 1) << (a * 4);
   map->swap |= (uint32_t)(a + 1) << (b * 4);
}

void video_views_places(video_views_map_t *map,
      const video_views_screens_t *screens, unsigned screen_layout,
      bool swap, unsigned emphasis)
{
   unsigned i, s, roots, first;
   unsigned order[RETRO_VIDEO_VIEWS_MAX];
   unsigned ranked[RETRO_VIDEO_VIEWS_MAX];
   unsigned count = 0;

   map->place     = 0;
   map->swap      = 0;
   map->emphasis  = 0;
   if (map->num_units >= 2)
      return;
   map->emphasis  = emphasis;

   for (s = 0; s < map->num_screens; s++)
   {
      order[s] = (screens && s < screens->count)
         ? screens->screens[s].order : 0;
      if (!(map->layer & (1u << s)))
         video_views_insert(ranked, count++, order, s);
   }
   for (i = 0; i < count; i++)
      map->place |= (uint32_t)(i + 1) << (ranked[i] * 4);
   if (!swap)
      return;

   roots = video_views_roots(map);
   for (s = 0; screens && s < screens->count; s++)
   {
      unsigned partner = screens->screens[s].swap_with;
      if (     partner && (roots & (1u << s))
            && (roots & (1u << (partner - 1))))
         video_views_pair(map, s, partner - 1);
   }
   if (map->swap && screen_layout < VIDEO_SCREEN_LAYOUT_HYBRID)
      return;

   /* The large screen, or the first, with the first of the others */
   first = map->num_screens;
   if (screen_layout >= VIDEO_SCREEN_LAYOUT_LARGE_SMALL)
      for (first = 0; first < map->num_screens; first++)
         if (roots & emphasis & (1u << first))
            break;
   for (i = 0; i < count; i++)
   {
      s = ranked[i];
      if (!(roots & (1u << s)) || s == first)
         continue;
      if (first < map->num_screens)
      {
         /* Hybrid and Single show no trade of two others */
         if (!VIDEO_VIEWS_NIBBLE(map->swap, first))
         {
            map->swap = 0;
            video_views_pair(map, first, s);
         }
         return;
      }
      first = s;
   }
}

unsigned video_views_emphasis_take(video_views_emphasis_t *e,
      unsigned want)
{
   if (!e->valid || want == e->held)
   {
      e->valid  = true;
      e->held   = want;
      e->frames = 0;
      return want;
   }
   if (want != e->want)
   {
      e->want   = want;
      e->frames = 0;
   }
   if (++e->frames >= VIDEO_VIEWS_EMPHASIS_HOLD)
   {
      e->held   = want;
      e->frames = 0;
   }
   return e->held;
}

unsigned video_views_next_layout(unsigned now, unsigned ticked)
{
   unsigned i;
   for (i = 1; i < VIDEO_SCREEN_LAYOUT_LAST; i++)
   {
      unsigned next = (now + i) % VIDEO_SCREEN_LAYOUT_LAST;
      if (ticked & (1u << next))
         return next;
   }
   return now;
}

unsigned video_views_swapped(const video_views_map_t *map,
      unsigned screens)
{
   unsigned s;
   unsigned out = 0;
   for (s = 0; s < map->num_screens; s++)
      if (screens & (1u << s))
      {
         unsigned partner = VIDEO_VIEWS_NIBBLE(map->swap, s);
         out |= 1u << (partner ? partner - 1 : s);
      }
   return out;
}

unsigned video_views_stack_members(const video_views_map_t *map,
      unsigned roots)
{
   unsigned i, out;
   if (!map)
      return 0;
   out = video_views_with_insets(map, roots);
   for (i = 0; i < map->stack.count; i++)
   {
      unsigned s   = map->stack.order[i];
      unsigned bit = 1u << s;
      unsigned r   = map->stack.layers[s].root;
      if (     !(map->left_out & bit)
            && (map->stack.bounds & bit)
            && r < map->num_screens
            && !(map->left_out & (1u << r))
            && (out & (1u << r)))
         out |= bit;
   }
   return out;
}

static void video_views_measure_stack(const video_views_layout_params_t *p,
      unsigned s, bool single, video_views_stack_fit_t *stack)
{
   double unused, h;
   const video_views_map_t *map = p->map;
   unsigned user_turn = (p->rotation - p->core_rotation) & 3u;
   unsigned bit       = 1u << s;
   unsigned turn;
   stack->w = 0.0;
   stack->core_turn = ((map->upright | map->image) & bit)
      ? 0 : p->core_rotation & 3u;
   if (single && p->single_aspect > 0.0f)
      stack->aspect = p->single_aspect;
   else if (map->image & bit)
      stack->aspect = map->image_aspect[s];
   else
      stack->aspect = video_views_aspect(&map->views[video_views_find(map, s,
            RETRO_VIDEO_VIEW_EYE_NONE)]);
   if (!video_views_measure_bounds(map, s, stack->aspect, stack->core_turn,
            &stack->bounds)
         && !(p->core_rotation && (map->upright & bit)
            && (map->stack.caps & VIDEO_VIEWS_CAP_UPRIGHT)))
      return;
   turn = (stack->core_turn + user_turn) & 3u;
   video_views_turn_rect(&stack->bounds, user_turn);
   video_views_extent(map, s, turn, &unused, &h);
   /* A stack's image root turns with the user, unlike a standalone image. */
   if ((map->image & bit) && (turn & 1u))
      h *= stack->aspect;
   stack->w = h * stack->bounds.w * ((turn & 1u)
         ? 1.0 / stack->aspect : stack->aspect);
   stack->h = h * stack->bounds.h;
}

/* Intersect in canvas coordinates before narrowing to the packed
 * destination. Keep the cut in the turned source's own units. */
static bool video_views_place_member(const video_views_frect_t *r,
      const video_views_stack_eye_t *eye,
      video_views_placement_t *pl)
{
   double x0, y0, x1, y1, l, t, rr, b;
   double bx = eye->clip.x;
   double by = eye->clip.y;
   double ex = bx + eye->clip.w;
   double ey = by + eye->clip.h;
   if (!(r->w > 0.0 && r->h > 0.0 && ex > bx && ey > by))
      return false;
   x0 = eye->x + r->x * eye->sx;
   y0 = eye->y + r->y * eye->sy;
   x1 = eye->x + (r->x + r->w) * eye->sx;
   y1 = eye->y + (r->y + r->h) * eye->sy;
   if (!(x1 > bx && y1 > by && x0 < ex && y0 < ey))
      return false;
   x0 = floor(x0 + 0.5);
   y0 = floor(y0 + 0.5);
   x1 = floor(x1 + 0.5);
   y1 = floor(y1 + 0.5);
   /* A visible subpixel member can still occupy one pixel. */
   if (x1 <= x0)
   {
      if (x0 == ex)
         x0--;
      x1 = x0 + 1;
   }
   if (y1 <= y0)
   {
      if (y0 == ey)
         y0--;
      y1 = y0 + 1;
   }
   l  = x0 < bx ? bx : x0;
   t  = y0 < by ? by : y0;
   rr = x1 > ex ? ex : x1;
   b  = y1 > ey ? ey : y1;
   if (!(rr > l && b > t) || l > VIDEO_POS_MAX || t > VIDEO_POS_MAX)
      return false;
   pl->dst.pos  = VIDEO_POS_PACK((int)l, (int)t);
   pl->dst.dims = VIDEO_SCALE_PACK((unsigned)(rr - l), (unsigned)(b - t));
   if (l != x0 || t != y0 || rr != x1 || b != y1)
   {
      pl->flags |= VIDEO_VIEWS_PLACEMENT_CUT;
      pl->src.x      = (float)((l - x0) / (x1 - x0));
      pl->src.y      = (float)((t - y0) / (y1 - y0));
      pl->src.width  = (float)((rr - l) / (x1 - x0));
      pl->src.height = (float)((b - t) / (y1 - y0));
   }
   return true;
}

static bool video_views_emit_member(const video_views_map_t *map,
      unsigned s, unsigned flags, const video_views_frect_t *r,
      video_views_stack_eye_t *eye, video_views_layout_t *out)
{
   video_views_placement_t *pl;
   video_views_frect_t tr = *r;
   unsigned bit   = 1u << s;
   int view;
   if (out->num_placements >= VIDEO_VIEWS_MAX_PLACEMENTS)
      return false;
   if (map->image & bit)
   {
      view   = (int)s;
      flags |= VIDEO_VIEWS_PLACEMENT_IMAGE;
   }
   else if ((view = video_views_find(map, s, eye->eye)) < 0)
      return false;
   if (map->layer & bit)
   {
      const video_views_layer_t *layer = &map->stack.layers[s];
      flags |= VIDEO_VIEWS_PLACEMENT_LAYER
         | VIDEO_VIEWS_PLACEMENT_BLEND_BITS(layer->blend)
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(
               (unsigned)(layer->opacity * 255.0f + 0.5f));
   }
   else if (map->over & bit)
      flags |= VIDEO_VIEWS_PLACEMENT_INSET
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(map->opacity[s]);
   if (map->blank & bit)
      flags |= VIDEO_VIEWS_PLACEMENT_BLANK;
   if (eye->turn)
      video_views_turn_frect_in(&tr, eye->cdims, eye->turn);
   pl = &out->placements[out->num_placements];
   pl->flags = flags;
   if (video_views_place_member(&tr, eye, pl))
   {
      pl->view = (unsigned)view;
      pl->area = eye->area;
      eye->drawn[s] = (uint8_t)++out->num_placements;
   }
   /* A cropped root can still have a visible layer. */
   return true;
}

static void video_views_emit_stack(const video_views_layout_params_t *p,
      unsigned root, const video_views_stack_fit_t *stack,
      const video_views_frect_t *fit, video_views_stack_eye_t *eye,
      video_views_layout_t *out)
{
   unsigned i;
   video_views_frect_t base;
   const video_views_map_t *map = p->map;
   unsigned user_turn = (p->rotation - p->core_rotation) & 3u;
   if (!(stack->w > 0.0))
   {
      unsigned flags = 0;
      /* Non-stacked insets keep TURN == 0 and take layout->turn in draw/touch. */
      if (!(map->over & (1u << root)))
         flags = (map->image & (1u << root))
            ? VIDEO_VIEWS_PLACEMENT_TURN_BITS(eye->turn)
            : VIDEO_VIEWS_PLACEMENT_TURN_BITS(p->rotation + eye->turn);
      video_views_emit_member(map, root, flags, fit, eye, out);
      return;
   }
   base.w = fit->w / stack->bounds.w;
   base.h = fit->h / stack->bounds.h;
   base.x = fit->x - stack->bounds.x * base.w;
   base.y = fit->y - stack->bounds.y * base.h;
   if (!video_views_emit_member(map, root, VIDEO_VIEWS_PLACEMENT_STACK_ROOT
            | VIDEO_VIEWS_PLACEMENT_TURN_BITS(
                  stack->core_turn + user_turn + eye->turn),
            &base, eye, out))
      return;
   for (i = 0; i < map->stack.count; i++)
   {
      unsigned s   = map->stack.order[i];
      unsigned bit = 1u << s;
      unsigned turn;
      video_views_frect_t r;
      if ((map->left_out & bit) || map->stack.layers[s].root != root)
         continue;
      video_views_layer_rect(map, s, stack->aspect, stack->core_turn, &r);
      video_views_turn_rect(&r, user_turn);
      r.x = base.x + r.x * base.w;
      r.y = base.y + r.y * base.h;
      r.w *= base.w;
      r.h *= base.h;
      turn = user_turn + ((map->upright & bit) ? 0 : stack->core_turn)
         + eye->turn;
      video_views_emit_member(map, s, VIDEO_VIEWS_PLACEMENT_TURN_BITS(turn),
            &r, eye, out);
   }
}

static void video_views_fit_stack_inset(const video_views_layout_params_t *p,
      unsigned s, const video_views_stack_fit_t *stack,
      const video_views_rect_t *drawn, const video_views_stack_eye_t *eye,
      video_views_frect_t *fit)
{
   double w = 1.0, h = 1.0;
   const video_views_map_t *map = p->map;
   unsigned anchor = VIDEO_VIEWS_NIBBLE(map->anchor, s);
   double size = map->size[s];
   video_views_frect_t base;

   /* Use this eye's drawn base, undoing just the eye area's stretch. */
   base.x = (VIDEO_POS_X(drawn->pos) - eye->x) / eye->sx;
   base.y = (VIDEO_POS_Y(drawn->pos) - eye->y) / eye->sy;
   base.w = VIDEO_SCALE_W(drawn->dims) / eye->sx;
   base.h = VIDEO_SCALE_H(drawn->dims) / eye->sy;
   if (eye->turn)
      video_views_turn_frect_in(&base, eye->fit_dims, (4u - eye->turn) & 3u);
   if (stack->w > 0.0)
   {
      w     = stack->w;
      h     = stack->h;
      size *= stack->bounds.h;
   }
   else
      video_views_extent(map, s, p->rotation, &w, &h);
   video_views_inset(&base, anchor, size, w / h, fit);
   if ((map->integer & (1u << s)) && h > 0.0)
   {
      double scale = floor(fit->h / h);
      if (scale >= 1.0)
         video_views_anchor_rect(&base, anchor, w * scale, h * scale, fit);
      else if (stack->w > 0.0 && fit->h > 0.0)
      {
         video_views_anchor_rect(&base, anchor, w, h, fit);
         video_views_keep_cropped_root(&base, &stack->bounds, fit);
      }
   }
}

static void video_views_layout_stacks(const video_views_layout_params_t *p,
      unsigned cdims, unsigned fit_dims, unsigned roots,
      const unsigned *slots, unsigned count, video_views_layout_t *out)
{
   unsigned a, n, s;
   video_views_stack_fit_t stacks[RETRO_VIDEO_VIEWS_MAX] = {0};
   video_views_frect_t fit[VIDEO_VIEWS_MAX_SLOTS];
   video_views_crop_cell_t cells[VIDEO_VIEWS_MAX_SLOTS];
   const video_views_map_t *map = p->map;
   unsigned drawn = video_views_with_insets(map, roots);
   double cw = VIDEO_SCALE_W(cdims);
   double ch = VIDEO_SCALE_H(cdims);
   unsigned turn = out->turn;
   bool raw_vp;
   enum video_screen_layout crop_layout;

   if (!(cw > 0.0 && ch > 0.0))
      return;
   for (s = 0; s < map->num_screens; s++)
      if (drawn & (1u << s))
         video_views_measure_stack(p, s, count == 1 && s == slots[0],
               &stacks[s]);
   raw_vp = video_views_uses_custom_vp(p, cdims, slots, count, stacks);
   crop_layout = video_views_fit(p, raw_vp ? cdims : fit_dims, slots, count,
         stacks, fit, cells);

   for (a = 0; a < out->num_areas; a++)
   {
      video_views_stack_eye_t eye;
      const video_views_rect_t *area = &out->areas[a];
      unsigned aw = VIDEO_SCALE_W(area->dims);
      unsigned ah = VIDEO_SCALE_H(area->dims);
      unsigned remaining = count;
      bool column = crop_layout == VIDEO_SCREEN_LAYOUT_VERTICAL;
      double fit_sx, fit_sy;
      unsigned fit_aw, fit_ah, span;
      double next = 0.0;
      if (!aw || !ah)
         continue;
      eye.x        = VIDEO_POS_X(area->pos);
      eye.y        = VIDEO_POS_Y(area->pos);
      eye.sx       = aw / cw;
      eye.sy       = ah / ch;
      eye.area     = a;
      eye.cdims    = cdims;
      eye.fit_dims = fit_dims;
      eye.turn     = turn;
      eye.eye      = (out->num_areas == 2 && ((a == 1) != p->swap_eyes))
         ? RETRO_VIDEO_VIEW_EYE_RIGHT : RETRO_VIDEO_VIEW_EYE_LEFT;
      eye.clip.x   = eye.x;
      eye.clip.y   = eye.y;
      eye.clip.w   = aw;
      eye.clip.h   = ah;
      fit_sx = (turn & 1u) ? eye.sy : eye.sx;
      fit_sy = (turn & 1u) ? eye.sx : eye.sy;
      fit_aw = (turn & 1u) ? ah : aw;
      fit_ah = (turn & 1u) ? aw : ah;
      span   = column ? fit_ah
         : (crop_layout == VIDEO_SCREEN_LAYOUT_HORIZONTAL ? fit_aw : 0);
      for (n = 0; n < count; n++)
      {
         unsigned prev, pending;
         video_views_frect_t adjusted, root_r;
         const video_views_frect_t *root_fit = &fit[n];
         s = slots[n];
         if (crop_layout != VIDEO_SCREEN_LAYOUT_LAST)
         {
            const video_views_crop_cell_t *cell = &cells[n];
            video_views_frect_t fcell;
            double x = floor(cell->left * fit_sx + 0.5);
            double y = floor(cell->top  * fit_sy + 0.5);
            double right  = floor(cell->right  * fit_sx + 0.5);
            double bottom = floor(cell->bottom * fit_sy + 0.5);
            if (span >= count)
            {
               const video_views_stack_fit_t *stack = &stacks[s];
               double *lo = column ? &y : &x;
               double *hi = column ? &bottom : &right;
               double end = *hi;
               double last = span - (remaining - 1);
               double scale  = column ? fit_sy : fit_sx;
               double length = column ? root_fit->h : root_fit->w;
               double origin = column ? root_fit->y : root_fit->x;
               double offset = 0.0;
               if (stack->w > 0.0)
               {
                  length /= column ? stack->bounds.h : stack->bounds.w;
                  offset  = column ? stack->bounds.y : stack->bounds.x;
                  origin -= offset * length;
               }
               /* Preserve rounded edges unless they would deprive
                * this root or a later one of its last pixel. */
               if (end < next + 1.0)
                  end = next + 1.0;
               if (end > last)
                  end = last;
               /* A nonempty cell can still lose a subpixel root. */
               if (     *lo != next || *hi != end
                     || (origin + length) * scale <= next || origin * scale >= end)
               {
                  double position = (next + end) / (2.0 * scale)
                     + (offset - 0.5) * length;
                  adjusted = *root_fit;
                  if (column)
                     adjusted.y = position;
                  else
                     adjusted.x = position;
                  root_fit = &adjusted;
               }
               *lo = next;
               *hi = end;
               next = end;
               remaining--;
            }
            fcell.x = x;
            fcell.y = y;
            fcell.w = right - x;
            fcell.h = bottom - y;
            if (turn)
               video_views_turn_frect_in(&fcell,
                     VIDEO_SCALE_PACK(aw, ah), turn);
            eye.clip.x = eye.x + fcell.x;
            eye.clip.y = eye.y + fcell.y;
            eye.clip.w = fcell.w;
            eye.clip.h = fcell.h;
         }
         else if (raw_vp && turn)
         {
            root_r = *root_fit;
            video_views_turn_frect_in(&root_r, fit_dims, (4u - turn) & 3u);
            root_fit = &root_r;
         }
         memset(eye.drawn, 0, sizeof(eye.drawn));
         video_views_emit_stack(p, s, &stacks[s], root_fit, &eye, out);
         /* An inset can itself own a stack. Visit each of this root's
          * insets once per slot, after the base has emitted its clipped
          * destination. */
         pending = video_views_with_insets(map, 1u << s) & ~(1u << s);
         do
         {
            unsigned i;
            prev = pending;
            for (i = 0; i < map->num_screens; i++)
            {
               unsigned bit = 1u << i;
               unsigned b, idx;
               video_views_frect_t r;
               if (!(pending & bit))
                  continue;
               b = VIDEO_VIEWS_NIBBLE(map->base, i);
               if (b >= map->num_screens || !(idx = eye.drawn[b]))
                  continue;
               pending &= ~bit;
               video_views_fit_stack_inset(p, i, &stacks[i],
                     &out->placements[idx - 1].dst, &eye, &r);
               video_views_emit_stack(p, i, &stacks[i], &r, &eye, out);
            }
         } while (pending != prev);
      }
   }
}

/* The screens of @roots in layout order, one a slot: for Single the
 * first alone, for Hybrid the first and then all of them. */
static unsigned video_views_slots(const video_views_layout_params_t *p,
      unsigned roots, unsigned slots[VIDEO_VIEWS_MAX_SLOTS])
{
   unsigned i, s;
   unsigned rank[RETRO_VIDEO_VIEWS_MAX];
   unsigned count = 0;
   const video_views_map_t *map = p->map;
   /* Whose places these are; they can be on another display */
   unsigned held   = video_views_swapped(map, roots);
   /* A session has no large screen */
   unsigned layout = (map->num_units >= 2) ? VIDEO_SCREEN_LAYOUT_AUTO
         : p->screen_layout;
   bool first      = layout >= VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   for (s = 0; s < map->num_screens; s++)
   {
      unsigned bit = 1u << s;
      if (!(held & bit))
         continue;
      rank[s] = video_views_rank(map, s);
      /* The lowest-numbered emphasised one is the large screen */
      if (first && (map->emphasis & bit))
      {
         rank[s] = 0;
         first   = false;
      }
      video_views_insert(slots, count++, rank, s);
   }
   /* Then who holds them */
   for (i = 0; i < count; i++)
   {
      unsigned partner = VIDEO_VIEWS_NIBBLE(map->swap, slots[i]);
      if (partner)
         slots[i] = partner - 1;
   }
   if (layout == VIDEO_SCREEN_LAYOUT_SINGLE && count)
      return 1;
   if (layout != VIDEO_SCREEN_LAYOUT_HYBRID || count < 2)
      return count;
   /* Beside the large one each is in its own place, or in that of a
    * partner on another display. */
   for (i = 0, s = 0; s < map->num_screens; s++)
   {
      unsigned partner = VIDEO_VIEWS_NIBBLE(map->swap, s);
      if (!(roots & (1u << s)))
         continue;
      rank[s] = video_views_rank(map,
            (partner && !(roots & (1u << (partner - 1)))) ? partner - 1 : s);
      video_views_insert(slots + 1, i++, rank, s);
   }
   return count + 1;
}

/* Screen @s at @r, of an area of size @cdims, into area @a. */
static void video_views_emit_screen(const video_views_layout_params_t *p,
      unsigned s, unsigned flags, const video_views_rect_t *r,
      unsigned cdims, unsigned a, video_views_layout_t *out)
{
   const video_views_map_t *map = p->map;
   unsigned eye = (out->num_areas == 2 && ((a == 1) != p->swap_eyes))
      ? RETRO_VIDEO_VIEW_EYE_RIGHT : RETRO_VIDEO_VIEW_EYE_LEFT;
   video_views_placement_t *pl;
   if (out->num_placements >= VIDEO_VIEWS_MAX_PLACEMENTS)
      return;
   pl       = &out->placements[out->num_placements++];
   pl->area = a;
   if (map->image & (1u << s))
   {
      pl->view = s;
      flags   |= VIDEO_VIEWS_PLACEMENT_IMAGE;
   }
   else
      pl->view = (unsigned)video_views_find(map, s, eye);
   if (map->blank & (1u << s))
      flags |= VIDEO_VIEWS_PLACEMENT_BLANK;
   pl->flags = flags;
   video_views_place(r, cdims, &out->areas[a], &pl->dst);
}

void video_views_layout(const video_views_layout_params_t *p,
      video_views_layout_t *out)
{
   unsigned a, i, s, count;
   unsigned w, h, cdims, fit_dims, roots, insets;
   unsigned turn = p->layout_rotation & 3u;
   unsigned slots[VIDEO_VIEWS_MAX_SLOTS];
   video_views_rect_t fit[VIDEO_VIEWS_MAX_SLOTS];
   video_views_frect_t wide[VIDEO_VIEWS_MAX_SLOTS];
   const video_views_map_t *map = p->map;
   bool stacks = false;
   bool raw_vp = false;

   memset(out, 0, sizeof(*out));
   w = VIDEO_SCALE_W(p->dims);
   h = VIDEO_SCALE_H(p->dims);
   if (!map || !(map->num_views || map->image) || !w || !h)
      return;

   roots = video_views_roots(map) & ~p->exclude_screens;
   if (!(count = video_views_slots(p, roots, slots)))
      return;
   /* Single: what is over the others goes with them */
   if (count == 1)
      roots = 1u << slots[0];
   if (     p->core_rotation && (map->stack.caps & VIDEO_VIEWS_CAP_UPRIGHT)
         && (map->upright & video_views_with_insets(map, roots)))
      stacks = true;
   for (i = 0; !stacks && i < map->stack.count; i++)
   {
      s = video_views_stack_base(map, NULL,
            map->stack.layers[map->stack.order[i]].root, map->left_out);
      if (roots & (1u << s))
      {
         stacks = true;
         break;
      }
   }

   if (stacks)
   {
      /* Every member origin must fit, including on the far eye's edge. */
      unsigned limit = VIDEO_POS_MAX + 1u;
      unsigned limit_w = (     p->stereo_mode == VIDEO_STEREO_MODE_ANAGLYPH
                            || p->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
         ? limit / 2 : limit;
      if (w > limit_w)
         w = limit_w;
      if (h > limit)
         h = limit;
   }
   out->stereo_mode   = p->stereo_mode;
   cdims              = VIDEO_SCALE_PACK(w, h);
   out->num_areas     = 2;
   out->canvas_dims   = cdims;
   out->ui_dims       = cdims;

   switch (p->stereo_mode)
   {
      case VIDEO_STEREO_MODE_SBS_HALF:
      case VIDEO_STEREO_MODE_SBS_FULL:
         out->areas[0].dims = VIDEO_SCALE_PACK(w / 2, h);
         out->areas[1].pos  = VIDEO_POS_PACK(w / 2, 0);
         out->areas[1].dims = VIDEO_SCALE_PACK(w - w / 2, h);
         out->ui_per_eye    = true;
         if (p->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
         {
            cdims        = out->areas[0].dims;
            if (stacks && w == 1)
               cdims = out->areas[1].dims;
            out->ui_dims = cdims;
         }
         break;
      case VIDEO_STEREO_MODE_TOP_BOTTOM:
         out->areas[0].dims = VIDEO_SCALE_PACK(w, h / 2);
         out->areas[1].pos  = VIDEO_POS_PACK(0, h / 2);
         out->areas[1].dims = VIDEO_SCALE_PACK(w, h - h / 2);
         out->ui_per_eye    = true;
         break;
      case VIDEO_STEREO_MODE_ANAGLYPH:
      case VIDEO_STEREO_MODE_INTERLACED:
         out->areas[0].dims = cdims;
         out->areas[1].pos  = VIDEO_POS_PACK(w, 0);
         out->areas[1].dims = cdims;
         out->canvas_dims   = VIDEO_SCALE_PACK(w * 2, h);
         out->offscreen     = true;
         break;
      default:
         out->num_areas     = 1;
         out->areas[0].dims = cdims;
         break;
   }

   out->turn       = (uint8_t)turn;
   out->has_stacks = stacks;
   fit_dims        = (turn & 1u)
      ? VIDEO_SCALE_PACK(VIDEO_SCALE_H(cdims), VIDEO_SCALE_W(cdims))
      : cdims;

   if (stacks)
   {
      video_views_layout_stacks(p, cdims, fit_dims, roots, slots, count, out);
      return;
   }
   raw_vp = video_views_uses_custom_vp(p, cdims, slots, count, NULL);
   video_views_fit(p, raw_vp ? cdims : fit_dims, slots, count, NULL,
         wide, NULL);
   for (i = 0; i < count; i++)
   {
      int x = video_views_round(wide[i].x);
      int y = video_views_round(wide[i].y);
      fit[i].pos  = VIDEO_POS_PACK(x, y);
      fit[i].dims = VIDEO_SCALE_PACK(
            video_views_round(wide[i].x + wide[i].w) - x,
            video_views_round(wide[i].y + wide[i].h) - y);
   }

   /* Each slot, then the insets over it in screen order. */
   insets = video_views_with_insets(map, roots) & ~roots;
   for (a = 0; a < out->num_areas; a++)
      for (i = 0; i < count; i++)
      {
         video_views_rect_t rr = fit[i];
         if (!raw_vp && turn)
            video_views_turn_rect_in(&rr, cdims, turn);
         video_views_emit_screen(p, slots[i], 0, &rr, cdims, a, out);
         for (s = 0; s < map->num_screens; s++)
         {
            video_views_rect_t r;
            if (     !(insets & (1u << s))
                  || VIDEO_VIEWS_NIBBLE(map->base, s) != slots[i])
               continue;
            if (raw_vp && turn)
            {
               video_views_frect_t base_fit = wide[i];
               video_views_frect_t inset_fit;
               video_views_turn_frect_in(&base_fit, fit_dims,
                     (4u - turn) & 3u);
               video_views_fit_inset_frect(p, s, &base_fit, &inset_fit);
               video_views_turn_frect_in(&inset_fit, cdims, turn);
               video_views_round_inset(&inset_fit, &r);
            }
            else
            {
               video_views_fit_inset(p, s, &fit[i], &r);
               if (turn)
                  video_views_turn_rect_in(&r, cdims, turn);
            }
            video_views_emit_screen(p, s, VIDEO_VIEWS_PLACEMENT_INSET
                  | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(map->opacity[s]),
                  &r, cdims, a, out);
         }
      }
}

unsigned video_views_placement_screen(const video_views_map_t *map,
      const video_views_placement_t *p)
{
   if (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
      return p->view;
   return map->views[p->view].screen;
}

bool video_views_layout_same(const video_views_layout_t *a,
      const video_views_layout_t *b)
{
   return a->num_placements == b->num_placements
      && a->num_areas       == b->num_areas
      && a->canvas_dims     == b->canvas_dims
      && a->ui_dims         == b->ui_dims
      && a->stereo_mode     == b->stereo_mode
      && a->offscreen       == b->offscreen
      && a->ui_per_eye      == b->ui_per_eye
      && a->turn            == b->turn
      && a->has_stacks      == b->has_stacks
      && !memcmp(a->placements, b->placements,
            a->num_placements * sizeof(a->placements[0]))
      && !memcmp(a->areas, b->areas, a->num_areas * sizeof(a->areas[0]));
}

void video_views_touch_publish(video_views_touch_t *t,
      const video_views_map_t *map, const video_views_layout_t *layout,
      const unsigned *index, unsigned dims, unsigned frame_dims)
{
   unsigned i;
   retro_atomic_fetch_add_seq_cst_int(&t->seq, 1);
   t->count    = 0;
   t->no_input = 0;
   t->turn     = layout ? (layout->turn & 3u) : 0;
   for (i = 0; layout && i < layout->num_placements
         && t->count < VIDEO_VIEWS_MAX_SHOWN; i++)
   {
      const video_views_placement_t *p = &layout->placements[i];
      unsigned n                       = t->count;
      if (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
         continue;
      t->dst[n] = p->dst;
      t->src[n] = map->views[index[p->view]];
      if (map->no_input & (1u << t->src[n].screen))
         t->no_input |= 1u << n;
      t->count++;
   }
   t->dims       = dims;
   t->frame_dims = frame_dims;
   retro_atomic_fetch_add_seq_cst_int(&t->seq, 1);
}

bool video_views_touch_point(video_views_touch_t *t, int x, int y,
      int16_t *res_x, int16_t *res_y)
{
   unsigned i, tries;
   for (tries = 0; tries < 4; tries++)
   {
      long px, py;
      int16_t rx        = -0x8000;
      int16_t ry        = -0x8000;
      int seq           = retro_atomic_load_acquire_int(&t->seq);
      unsigned count    = t->count;
      unsigned no_input = t->no_input;
      unsigned dims     = t->dims;
      unsigned fdims    = t->frame_dims;
      unsigned turn     = t->turn & 3u;
      bool valid;
      if (seq & 1)
         continue;
      valid  = count && count <= VIDEO_VIEWS_MAX_SHOWN
            && VIDEO_SCALE_W(fdims) && VIDEO_SCALE_H(fdims);
      /* The touch in the display's pixels */
      px     = ((long)x + 0x7fff) * (long)VIDEO_SCALE_W(dims) / 0xfffe;
      py     = ((long)y + 0x7fff) * (long)VIDEO_SCALE_H(dims) / 0xfffe;
      /* Read where they are published, topmost first; only the view
       * hit is read */
      for (i = count; valid && i-- > 0; )
      {
         long fx, fy;
         unsigned tw, th, tx, ty, sx, sy;
         const struct retro_video_view *src;
         long dx = VIDEO_POS_X(t->dst[i].pos);
         long dy = VIDEO_POS_Y(t->dst[i].pos);
         long dw = (long)VIDEO_SCALE_W(t->dst[i].dims);
         long dh = (long)VIDEO_SCALE_H(t->dst[i].dims);
         if (no_input & (1u << i))
            continue;
         if (px < dx || py < dy || px >= dx + dw || py >= dy + dh)
            continue;
         /* That point of the view, in the packed frame */
         src = &t->src[i];
         tw  = (turn & 1u) ? src->height : src->width;
         th  = (turn & 1u) ? src->width  : src->height;
         tx  = (unsigned)((px - dx) * (long)tw / dw);
         ty  = (unsigned)((py - dy) * (long)th / dh);
         switch (turn)
         {
            case 1: sx = th - 1 - ty; sy = tx; break;
            case 2: sx = tw - 1 - tx; sy = th - 1 - ty; break;
            case 3: sx = ty; sy = tw - 1 - tx; break;
            default: sx = tx; sy = ty; break;
         }
         fx  = (long)src->x + (long)sx;
         fy  = (long)src->y + (long)sy;
         rx  = (int16_t)(fx * 0xfffe / (long)VIDEO_SCALE_W(fdims) - 0x7fff);
         ry  = (int16_t)(fy * 0xfffe / (long)VIDEO_SCALE_H(fdims) - 0x7fff);
         break;
      }
      /* A full barrier: what was read is read before the count is again */
      if (retro_atomic_fetch_add_seq_cst_int(&t->seq, 0) != seq)
         continue;
      if (!valid)
         return false;
      *res_x = rx;
      *res_y = ry;
      return true;
   }
   return false;
}

/* What each of a pixel's channels takes of the left eye's red, green and
 * blue and of the right's, in 1/16384ths: the shaders' matrix */
static const int16_t views_anaglyph[3][6] = {
   { 7473, 8200, 2890,  -712, -1441,   -25 },
   { -657, -620, -258,  6201, 12020,  -302 },
   { -249, -337,  -90, -1182, -1851, 20093 }
};

/* @w pixels of the left eye at @l and the right at @r, as anaglyph: the
 * same pixels with and without vectors */
static void video_views_anaglyph_row(const uint32_t *l, const uint32_t *r,
      uint32_t *out, unsigned w)
{
   unsigned k;
   unsigned x = 0;
#if defined(VIDEO_VIEWS_SSE2)
   __m128i m[3][3];
   const __m128i rb    = _mm_set1_epi32(0x00ff00ff);
   const __m128i g     = _mm_set1_epi32(0x0000ff00);
   const __m128i half  = _mm_set1_epi32(1 << 13);
   const __m128i full  = _mm_set1_epi32(0xff);
   const __m128i zero  = _mm_setzero_si128();
   for (k = 0; k < 3; k++)
   {
      const int16_t *c = views_anaglyph[k];
      m[k][0] = _mm_set_epi16(c[0], c[2], c[0], c[2], c[0], c[2], c[0], c[2]);
      m[k][1] = _mm_set_epi16(c[3], c[5], c[3], c[5], c[3], c[5], c[3], c[5]);
      m[k][2] = _mm_set_epi16(c[4], c[1], c[4], c[1], c[4], c[1], c[4], c[1]);
   }
   for (; x + 4 <= w; x += 4)
   {
      __m128i px  = zero;
      __m128i vl  = _mm_loadu_si128((const __m128i*)(l + x));
      __m128i vr  = _mm_loadu_si128((const __m128i*)(r + x));
      __m128i lrb = _mm_and_si128(vl, rb);
      __m128i rrb = _mm_and_si128(vr, rb);
      __m128i gg  = _mm_or_si128(_mm_srli_epi32(_mm_and_si128(vl, g), 8),
            _mm_slli_epi32(_mm_and_si128(vr, g), 8));
      for (k = 0; k < 3; k++)
      {
         __m128i v = _mm_add_epi32(_mm_add_epi32(
                  _mm_madd_epi16(lrb, m[k][0]), _mm_madd_epi16(rrb, m[k][1])),
               _mm_add_epi32(_mm_madd_epi16(gg, m[k][2]), half));
         /* Within 16 bits, so their minimum and maximum serve */
         v  = _mm_srai_epi32(v, 14);
         v  = _mm_min_epi16(_mm_max_epi16(v, zero), full);
         px = _mm_or_si128(_mm_slli_epi32(px, 8), v);
      }
      _mm_storeu_si128((__m128i*)(out + x), px);
   }
#elif defined(VIDEO_VIEWS_NEON)
   for (; x + 8 <= w; x += 8)
   {
      uint8x8x4_t px;
      int16x8_t v[6];
      uint8x8x4_t vl = vld4_u8((const uint8_t*)(l + x));
      uint8x8x4_t vr = vld4_u8((const uint8_t*)(r + x));
      for (k = 0; k < 3; k++)
      {
         v[k]     = vreinterpretq_s16_u16(vmovl_u8(vl.val[2 - k]));
         v[k + 3] = vreinterpretq_s16_u16(vmovl_u8(vr.val[2 - k]));
      }
      for (k = 0; k < 3; k++)
      {
         unsigned i;
         const int16_t *c = views_anaglyph[k];
         int32x4_t lo     = vmull_n_s16(vget_low_s16(v[0]), c[0]);
         int32x4_t hi     = vmull_n_s16(vget_high_s16(v[0]), c[0]);
         for (i = 1; i < 6; i++)
         {
            lo = vmlal_n_s16(lo, vget_low_s16(v[i]), c[i]);
            hi = vmlal_n_s16(hi, vget_high_s16(v[i]), c[i]);
         }
         px.val[2 - k] = vqmovun_s16(vcombine_s16(vrshrn_n_s32(lo, 14),
                  vrshrn_n_s32(hi, 14)));
      }
      px.val[3] = vdup_n_u8(0);
      vst4_u8((uint8_t*)(out + x), px);
   }
#endif
   for (; x < w; x++)
   {
      uint32_t px = 0;
      for (k = 0; k < 3; k++)
      {
         const int16_t *c = views_anaglyph[k];
         int v = c[0] * (int)((l[x] >> 16) & 0xff)
               + c[1] * (int)((l[x] >>  8) & 0xff)
               + c[2] * (int)( l[x]        & 0xff)
               + c[3] * (int)((r[x] >> 16) & 0xff)
               + c[4] * (int)((r[x] >>  8) & 0xff)
               + c[5] * (int)( r[x]        & 0xff) + (1 << 13);
         v  = (v < 0) ? 0 : v >> 14;
         px = (px << 8) | (uint32_t)(v > 255 ? 255 : v);
      }
      out[x] = px;
   }
}

void video_views_mix_row(uint32_t *out, const uint32_t *in, unsigned w,
      unsigned alpha)
{
   unsigned x = 0;
#if defined(VIDEO_VIEWS_SSE2)
   const __m128i zero = _mm_setzero_si128();
   const __m128i rgb  = _mm_set1_epi32(0x00ffffff);
   const __m128i over = _mm_set1_epi16((short)alpha);
   const __m128i kept = _mm_set1_epi16((short)(256 - alpha));
   for (; x + 4 <= w; x += 4)
   {
      __m128i s  = _mm_loadu_si128((const __m128i*)(in + x));
      __m128i d  = _mm_loadu_si128((const __m128i*)(out + x));
      __m128i lo = _mm_add_epi16(
            _mm_mullo_epi16(_mm_unpacklo_epi8(s, zero), over),
            _mm_mullo_epi16(_mm_unpacklo_epi8(d, zero), kept));
      __m128i hi = _mm_add_epi16(
            _mm_mullo_epi16(_mm_unpackhi_epi8(s, zero), over),
            _mm_mullo_epi16(_mm_unpackhi_epi8(d, zero), kept));
      _mm_storeu_si128((__m128i*)(out + x), _mm_and_si128(rgb,
               _mm_packus_epi16(_mm_srli_epi16(lo, 8),
                  _mm_srli_epi16(hi, 8))));
   }
#elif defined(VIDEO_VIEWS_NEON)
   const uint32x4_t rgb = vdupq_n_u32(0x00ffffff);
   for (; x + 4 <= w; x += 4)
   {
      uint8x16_t s  = vreinterpretq_u8_u32(vld1q_u32(in + x));
      uint8x16_t d  = vreinterpretq_u8_u32(vld1q_u32(out + x));
      uint16x8_t lo = vmlaq_n_u16(
            vmulq_n_u16(vmovl_u8(vget_low_u8(s)), (uint16_t)alpha),
            vmovl_u8(vget_low_u8(d)), (uint16_t)(256 - alpha));
      uint16x8_t hi = vmlaq_n_u16(
            vmulq_n_u16(vmovl_u8(vget_high_u8(s)), (uint16_t)alpha),
            vmovl_u8(vget_high_u8(d)), (uint16_t)(256 - alpha));
      vst1q_u32(out + x, vandq_u32(rgb, vreinterpretq_u32_u8(
                  vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8)))));
   }
#endif
   for (; x < w; x++)
   {
      uint32_t rb = (in[x] & 0xff00ff) * alpha
         + (out[x] & 0xff00ff) * (256 - alpha);
      uint32_t g  = (in[x] & 0x00ff00) * alpha
         + (out[x] & 0x00ff00) * (256 - alpha);
      out[x]      = ((rb >> 8) & 0xff00ff) | ((g >> 8) & 0x00ff00);
   }
}

void video_views_blend_xrgb8888(const uint32_t *canvas,
      size_t canvas_stride, uint32_t *out, size_t out_stride,
      unsigned dims, unsigned stereo_mode)
{
   unsigned y;
   unsigned w = VIDEO_SCALE_W(dims);
   unsigned h = VIDEO_SCALE_H(dims);
   for (y = 0; y < h; y++, canvas += canvas_stride, out += out_stride)
   {
      const uint32_t *l = canvas;
      const uint32_t *r = canvas + w;
      if (stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
      {
         memcpy(out, (y & 1) ? r : l, (size_t)w * sizeof(uint32_t));
         continue;
      }
      video_views_anaglyph_row(l, r, out, w);
   }
}

unsigned video_views_ui_dims(const video_views_layout_t *layout,
      unsigned dims)
{
   if (layout && layout->ui_per_eye)
      return layout->ui_dims;
   return dims;
}

/* The part of r inside the w x h rectangle at (x, y). */
static bool video_views_cut(const video_views_rect_t *r,
      int x, int y, int w, int h, video_views_rect_t *out)
{
   int x0 = VIDEO_POS_X(r->pos);
   int y0 = VIDEO_POS_Y(r->pos);
   int x1 = x0 + (int)VIDEO_SCALE_W(r->dims);
   int y1 = y0 + (int)VIDEO_SCALE_H(r->dims);
   if (x0 < x)
      x0 = x;
   if (y0 < y)
      y0 = y;
   if (x1 > x + w)
      x1 = x + w;
   if (y1 > y + h)
      y1 = y + h;
   if (x1 <= x0 || y1 <= y0)
      return false;
   out->pos  = VIDEO_POS_PACK(x0, y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
   return true;
}

bool video_views_clip(const video_views_rect_t *r,
      unsigned dims, video_views_rect_t *out)
{
   return video_views_cut(r, 0, 0, (int)VIDEO_SCALE_W(dims),
         (int)VIDEO_SCALE_H(dims), out);
}

bool video_views_visible(const video_views_layout_t *layout,
      const video_views_placement_t *p, unsigned dims,
      video_views_rect_t *out)
{
   video_views_rect_t r;
   const video_views_rect_t *a = &layout->areas[p->area];
   return video_views_cut(&p->dst, VIDEO_POS_X(a->pos), VIDEO_POS_Y(a->pos),
            (int)VIDEO_SCALE_W(a->dims), (int)VIDEO_SCALE_H(a->dims), &r)
      && video_views_clip(&r, dims, out);
}

void video_views_cut_source(const struct retro_video_view *v,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      video_views_rect_t *out)
{
   unsigned long dw = VIDEO_SCALE_W(dst->dims);
   unsigned long dh = VIDEO_SCALE_H(dst->dims);
   long dx          = (long)VIDEO_POS_X(cut->pos) - VIDEO_POS_X(dst->pos);
   long dy          = (long)VIDEO_POS_Y(cut->pos) - VIDEO_POS_Y(dst->pos);
   unsigned long x0, y0, x1, y1;

   if (!dw || !dh)
   {
      out->pos  = VIDEO_POS_PACK(v->x, v->y);
      out->dims = VIDEO_SCALE_PACK(v->width, v->height);
      return;
   }
   if (dx < 0)
      dx = 0;
   if (dy < 0)
      dy = 0;
   /* The cut's edges through the scale, kept within the view */
   x0 = (unsigned long)dx * v->width  / dw;
   y0 = (unsigned long)dy * v->height / dh;
   x1 = ((unsigned long)dx + VIDEO_SCALE_W(cut->dims)) * v->width  / dw;
   y1 = ((unsigned long)dy + VIDEO_SCALE_H(cut->dims)) * v->height / dh;
   if (x1 > v->width)
      x1 = v->width;
   if (y1 > v->height)
      y1 = v->height;
   if (x0 >= x1)
      x0 = x1 ? x1 - 1 : 0;
   if (y0 >= y1)
      y0 = y1 ? y1 - 1 : 0;
   if (x1 <= x0)
      x1 = x0 + 1;
   if (y1 <= y0)
      y1 = y0 + 1;
   out->pos  = VIDEO_POS_PACK(v->x + x0, v->y + y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
}

bool video_views_first_drawn(const video_views_layout_t *layout,
      unsigned view, bool all_areas, unsigned dims,
      video_views_rect_t *out)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t r;
      const video_views_placement_t *p = &layout->placements[i];
      if (     p->view == view
            && !(p->flags & (VIDEO_VIEWS_PLACEMENT_BLANK
                  | VIDEO_VIEWS_PLACEMENT_IMAGE))
            && (all_areas || p->area == 0)
            && video_views_visible(layout, p, dims, &r))
      {
         *out = p->dst;
         return true;
      }
   }
   return false;
}

static int16_t video_views_norm(unsigned p, unsigned size)
{
   if (p == 0 || size < 2)
      return -0x7fff;
   if (p >= size - 1)
      return 0x7fff;
   return (int16_t)((int)(((unsigned long)p * 0xffffUL) / (size - 1)) - 0x8000);
}

/* Squared distance from a point to r, 0 inside it. */
static double video_views_rect_dist(const video_views_rect_t *r,
      int x, int y)
{
   int x0    = VIDEO_POS_X(r->pos);
   int y0    = VIDEO_POS_Y(r->pos);
   int w     = (int)VIDEO_SCALE_W(r->dims);
   int h     = (int)VIDEO_SCALE_H(r->dims);
   double dx = 0.0, dy = 0.0;
   if (x < x0)
      dx = x0 - x;
   else if (x >= x0 + w)
      dx = x - (x0 + w - 1);
   if (y < y0)
      dy = y0 - y;
   else if (y >= y0 + h)
      dy = y - (y0 + h - 1);
   return dx * dx + dy * dy;
}

bool video_views_map_point(const video_views_layout_t *layout,
      const video_views_map_t *map, unsigned frame_dims,
      int x, int y, bool report_oob, uint32_t *res_pos)
{
   unsigned i, turn, tw, th, tx, ty, sx, sy;
   int best      = -1;
   double best_d = 0.0;
   bool no_input = false;
   const video_views_placement_t *pl;
   const struct retro_video_view *ref;
   int cx, cy, r, dst_w, dst_h;
   int16_t px, py;

   if (!map->num_views)
      return false;
   /* Topmost first; it keeps a tie. */
   for (i = layout->num_placements; i-- > 0; )
   {
      const video_views_rect_t *d = &layout->placements[i].dst;
      double dist;
      /* The offscreen canvas's right half never reaches the window. */
      if (layout->offscreen && layout->placements[i].area != 0)
         continue;
      if (!VIDEO_SCALE_W(d->dims) || !VIDEO_SCALE_H(d->dims))
         continue;
      if (     (layout->placements[i].flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
            || (map->no_input
               & (1u << map->views[layout->placements[i].view].screen)))
      {
         no_input = true;
         continue;
      }
      dist = video_views_rect_dist(d, x, y);
      if (best < 0 || dist < best_d)
      {
         best   = (int)i;
         best_d = dist;
         if (dist == 0.0)
            break;
      }
   }
   if (best < 0 && !no_input)
      return false;
   /* Off every view, or only NO_INPUT screens placed */
   if (best < 0 || (best_d > 0.0 && report_oob))
   {
      *res_pos = VIDEO_POS_PACK(-0x8000, -0x8000);
      return true;
   }

   pl = &layout->placements[best];
   r  = video_views_find(map, map->views[pl->view].screen,
         RETRO_VIDEO_VIEW_EYE_NONE);
   if (r < 0)
      return false;
   ref = &map->views[r];

   dst_w = (int)VIDEO_SCALE_W(pl->dst.dims);
   dst_h = (int)VIDEO_SCALE_H(pl->dst.dims);
   cx    = x - VIDEO_POS_X(pl->dst.pos);
   cy    = y - VIDEO_POS_Y(pl->dst.pos);
   if (cx < 0)
      cx = 0;
   if (cx >= dst_w)
      cx = dst_w - 1;
   if (cy < 0)
      cy = 0;
   if (cy >= dst_h)
      cy = dst_h - 1;

   turn = (layout->has_stacks
            && (!(pl->flags & VIDEO_VIEWS_PLACEMENT_INSET)
               || (pl->flags & (VIDEO_VIEWS_PLACEMENT_STACK_ROOT
                     | VIDEO_VIEWS_PLACEMENT_LAYER))))
      ? VIDEO_VIEWS_PLACEMENT_TURN(pl->flags)
      : (layout->turn & 3u);
   tw   = (turn & 1u) ? ref->height : ref->width;
   th   = (turn & 1u) ? ref->width : ref->height;
   if (pl->flags & VIDEO_VIEWS_PLACEMENT_CUT)
   {
      /* The cut is in turned space; undo it before the turn, sampling
       * at output pixel center so non-binary float crops do not truncate
       * below their start texel. */
      double ux = (pl->src.x + pl->src.width  * ((double)cx + 0.5) / dst_w) * tw;
      double uy = (pl->src.y + pl->src.height * ((double)cy + 0.5) / dst_h) * th;
      tx = ux <= 0.0 ? 0 : (unsigned)ux;
      ty = uy <= 0.0 ? 0 : (unsigned)uy;
      if (tx >= tw)
         tx = tw - 1;
      if (ty >= th)
         ty = th - 1;
   }
   else
   {
      tx = (unsigned)cx * tw / (unsigned)dst_w;
      ty = (unsigned)cy * th / (unsigned)dst_h;
   }
   switch (turn)
   {
      case 1: sx = th - 1 - ty; sy = tx; break;
      case 2: sx = tw - 1 - tx; sy = th - 1 - ty; break;
      case 3: sx = ty; sy = tw - 1 - tx; break;
      default: sx = tx; sy = ty; break;
   }
   px = video_views_norm(ref->x + sx, VIDEO_SCALE_W(frame_dims));
   py = video_views_norm(ref->y + sy, VIDEO_SCALE_H(frame_dims));
   *res_pos = VIDEO_POS_PACK(px, py);
   return true;
}

void video_views_session_cells(unsigned units, unsigned cell_dims,
      unsigned *frame_dims, unsigned *origins)
{
   unsigned k, cols;
   double scale;
   unsigned w    = VIDEO_SCALE_W(cell_dims);
   unsigned h    = VIDEO_SCALE_H(cell_dims);
   unsigned rows = video_views_grid_rows(units, w, h, 0.0,
         VIDEO_VIEWS_SESSION_AREA, false, false, &scale);

   if (!rows)
   {
      *frame_dims = 0;
      return;
   }
   cols = (units + rows - 1) / rows;
   for (k = 0; k < units; k++)
      origins[k] = VIDEO_POS_PACK(
            (k % cols) * (w + VIDEO_VIEWS_SESSION_GAP),
            (k / cols) * (h + VIDEO_VIEWS_SESSION_GAP));
   *frame_dims = VIDEO_SCALE_PACK(
         cols * w + (cols - 1) * VIDEO_VIEWS_SESSION_GAP,
         rows * h + (rows - 1) * VIDEO_VIEWS_SESSION_GAP);
}

bool video_views_merge(video_views_map_t *out,
      const video_views_map_t *maps, const unsigned *frame_dims,
      const float *aspects, const unsigned *origins, unsigned units)
{
   unsigned k, i;

   memset(out, 0, sizeof(*out));
   for (k = 0; k < units; k++)
   {
      const video_views_map_t *m = &maps[k];
      unsigned num_views         = m->num_views ? m->num_views   : 1;
      unsigned num_screens       = m->num_views ? m->num_screens : 1;

      if (     out->num_views   + num_views   > RETRO_VIDEO_VIEWS_MAX
            || out->num_screens + num_screens > RETRO_VIDEO_VIEWS_MAX)
      {
         memset(out, 0, sizeof(*out));
         return false;
      }
      for (i = 0; i < num_views; i++)
      {
         struct retro_video_view *v = &out->views[out->num_views + i];
         if (m->num_views)
            *v = m->views[i];
         else
         {
            v->x            = 0;
            v->y            = 0;
            v->width        = VIDEO_SCALE_W(frame_dims[k]);
            v->height       = VIDEO_SCALE_H(frame_dims[k]);
            v->screen       = 0;
            v->eye          = RETRO_VIDEO_VIEW_EYE_NONE;
            v->aspect_ratio = 0.0f;
            /* the range video_views_validate() takes */
            if (     aspects
                  && aspects[k] >= 0.01f && aspects[k] <= 100.0f)
               v->aspect_ratio = aspects[k];
         }
         v->x      += (unsigned)VIDEO_POS_X(origins[k]);
         v->y      += (unsigned)VIDEO_POS_Y(origins[k]);
         v->screen += out->num_screens;
         out->unit[out->num_views + i] = (uint8_t)k;
      }
      out->num_views   += num_views;
      out->num_screens += num_screens;
   }
   out->num_units = units;
   return true;
}

/* @p of @size pixels as a pointer reads it. */
static int16_t video_views_pointer_norm(double p, unsigned size)
{
   int v = video_views_round(p * 0xfffe / size) - 0x7fff;
   if (v < -0x7fff)
      return -0x7fff;
   if (v > 0x7fff)
      return 0x7fff;
   return (int16_t)v;
}

bool video_views_unit_point(const video_views_map_t *map, unsigned unit,
      unsigned origin, unsigned unit_dims, unsigned frame_dims,
      int16_t *x, int16_t *y)
{
   unsigned i;
   double fx = (*x + 0x7fff) * (double)VIDEO_SCALE_W(frame_dims) / 0xfffe;
   double fy = (*y + 0x7fff) * (double)VIDEO_SCALE_H(frame_dims) / 0xfffe;

   if (!VIDEO_SCALE_W(unit_dims) || !VIDEO_SCALE_H(unit_dims))
      return false;
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      if (     map->unit[i] != unit
            || fx < v->x || fx > (double)v->x + v->width
            || fy < v->y || fy > (double)v->y + v->height)
         continue;
      *x = video_views_pointer_norm(fx - VIDEO_POS_X(origin),
            VIDEO_SCALE_W(unit_dims));
      *y = video_views_pointer_norm(fy - VIDEO_POS_Y(origin),
            VIDEO_SCALE_H(unit_dims));
      return true;
   }
   return false;
}

bool video_views_point_no_input(const video_views_map_t *map, int x, int y)
{
   unsigned i;
   bool no_input = false;
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      if (     x <  (int)v->x || y <  (int)v->y
            || x >= (int)(v->x + v->width) || y >= (int)(v->y + v->height))
         continue;
      if (!(map->no_input & (1u << v->screen)))
         return false;
      no_input = true;
   }
   return no_input;
}

void video_views_ui_point(const video_views_layout_t *layout,
      int x, int y, int *res_x, int *res_y)
{
   unsigned i;
   const video_views_rect_t *best = NULL;
   double best_d                  = 0.0;

   *res_x = x;
   *res_y = y;
   if (!layout || !layout->ui_per_eye)
      return;

   for (i = 0; i < layout->num_areas; i++)
   {
      const video_views_rect_t *a = &layout->areas[i];
      double dist;
      if (!VIDEO_SCALE_W(a->dims) || !VIDEO_SCALE_H(a->dims))
         continue;
      dist = video_views_rect_dist(a, x, y);
      if (!best || dist < best_d)
      {
         best   = a;
         best_d = dist;
      }
   }
   if (!best)
      return;

   *res_x = (int)floor((double)(x - VIDEO_POS_X(best->pos))
         * VIDEO_SCALE_W(layout->ui_dims) / VIDEO_SCALE_W(best->dims));
   *res_y = (int)floor((double)(y - VIDEO_POS_Y(best->pos))
         * VIDEO_SCALE_H(layout->ui_dims) / VIDEO_SCALE_H(best->dims));
}
