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

/* The views compositor, instantiated by each driver that draws views:
 * which chain draws each view, the placement loop, and the lifetime of
 * the canvas and UI targets. Written once; the driver's own types and
 * calls are bound in at compile time, so the result is what the driver
 * would have written by hand - no function pointers, no copies.
 *
 * Define before including, then include once per driver:
 *   VV_FN(name)                     the driver's prefix for name
 *   VV_DRV                          the driver's context type
 *   VV_CHAIN                        the driver's shader chain type
 *   VV_PER_SCREEN                   defined where each view takes its
 *                                   screen's choice: a None screen's
 *                                   views drawn stock in its Filter, a
 *                                   file's through their own chains.
 *                                   Undefined: every view takes the
 *                                   game's
 *   VV_CREATE_STOCK(drv, nearest)   a view's stock chain, sampling
 *                                   nearest when @nearest, or NULL
 *   VV_STOCK_FILTER_AT_DRAW         defined where the stock draws pick
 *                                   their sampler: stock, own and image
 *                                   chains are not made again for a
 *                                   filter
 *   VV_RETIRE_CHAIN(drv, chain)     a stock chain let go, to be made
 *                                   again with another filter; false if
 *                                   not yet. Wanted with VV_PER_SCREEN
 *                                   but not VV_STOCK_FILTER_AT_DRAW
 *   VV_SYNC_PARAMS(drv, chain)      the live preset's parameters into
 *                                   @chain's, a preset chain: edits land
 *                                   in the main chain
 *   VV_DRAW                         what the draws below read for one
 *                                   frame, passed through as @ctx
 *   VV_DIRECT(drv, ctx, view, dst, cut, nearest)
 *                                   view @view straight from the frame
 *                                   over @dst, cut to @cut, sampled
 *                                   nearest when @nearest
 *   VV_PASS(drv, ctx, chain, dst, cut, again)
 *                                   @chain's final pass over @dst, cut to
 *                                   @cut; @again for a view placed a
 *                                   second time, which swaps no feedback
 *   VV_ALPHA(drv, ctx, alpha)       the draws that follow at @alpha,
 *                                   1-255, 255 solid. Undefined: solid.
 *   VV_FILL(drv, ctx, cut, alpha)   @cut filled black at @alpha, for a
 *                                   blank inset. Undefined: not drawn.
 *   VV_FILL_AT(drv, ctx, i)         whether this call fills placement
 *                                   @i, a blank inset. Undefined: every
 *                                   one
 *   VV_IMAGE_MAP(drv, ctx)          the frame's map (a const
 *                                   video_views_map_t *) the draws read
 *   VV_IMAGE(drv, ctx, screen, dst, cut, nearest, chain)
 *                                   @screen's picture drawn whole into
 *                                   @dst, clipped to @cut, sampled
 *                                   nearest when @nearest, through
 *                                   @chain unless it is NULL. Undefined:
 *                                   image placements are skipped.
 *   VV_TARGET                       the driver's target type
 *   VV_TARGET_MAKE(drv, t, dims)    @t made at @dims; false if it can't be
 *   VV_TARGET_RETIRE(drv, t)        @t let go; false if not yet
 *   VV_ROWS_UP                      defined where a target's rows can
 *                                   count from its bottom: draw_placements
 *                                   then takes rows_up
 * Rectangles are top-left video_views_rect_t's. The macros are undefined
 * again at the end. */

#include <string.h>

#include "video_views.h"
#include "video_defines.h"

/* For each view drawn into a target of size @dims (@all_areas false:
 * the left eye's area only), its chain in @chains and the rectangle its
 * first draw uses in @rects, which its offscreen passes are sized for;
 * NULL for a view not drawn. @game_stock: the game is drawn without its
 * preset. Stock chains are made on first use; preset, own and image
 * chains only by the driver, which builds the ones @picks wants. @picks:
 * the views given stock chains and each image screen's chain. False
 * when the views can't be drawn, never for an own or image chain. */
static bool VV_FN(pick_chains)(VV_DRV *drv, video_views_chains_t *set,
      const video_views_map_t *map, const video_views_layout_t *layout,
      bool game_stock, bool all_areas, unsigned dims, VV_CHAIN **chains,
      video_views_rect_t *rects, video_views_picks_t *picks)
{
   unsigned i;
#ifdef VV_PER_SCREEN
   unsigned placed = 0;
#endif

   picks->stocked       = 0;
   picks->nearest       = 0;
   picks->wanted        = 0;
   picks->images_wanted = 0;
   set->drew_preset    &= (1u << map->num_views) - 1;
   set->drew_own       &= (1u << map->num_views) - 1;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      chains[i] = NULL;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      picks->image[i] = NULL;
#ifdef VV_PER_SCREEN
      {
         unsigned s    = 1u << i;
         unsigned slot = VIDEO_VIEWS_NIBBLE(map->own_slot, i);
         bool built    = set->image[i] != NULL;
         if (!(map->image & s) || (map->unshaded & s))
            continue;
         if (!(map->own & s))
         {
            if (game_stock)
               continue;
            built = built && !set->image_gen[i];
         }
         else
            built =  built
                  && set->image_slot[i] == slot
                  && set->image_gen[i]  == map->own_gen[slot]
#ifndef VV_STOCK_FILTER_AT_DRAW
                  && !((set->image_nearest ^ map->nearest) & s)
#endif
                  ;
         if (built)
            picks->image[i]       = set->image[i];
         else
            picks->images_wanted |= s;
      }
#endif
   }
#ifdef VV_PER_SCREEN
   /* A blank placement draws no picture */
   for (i = 0; i < layout->num_placements; i++)
      if ((layout->placements[i].flags & (VIDEO_VIEWS_PLACEMENT_IMAGE
                  | VIDEO_VIEWS_PLACEMENT_BLANK))
            == VIDEO_VIEWS_PLACEMENT_IMAGE)
         placed |= 1u << layout->placements[i].view;
   picks->images_wanted &= placed;
#endif
   for (i = 0; i < map->num_views; i++)
   {
      unsigned bit = 1u << i;
      bool stock   = game_stock;
      bool nearest = false;
      if (!video_views_first_drawn(layout, i, all_areas, dims, &rects[i]))
         continue;
      /* A threaded frame queued before the count shrank: the driver
       * keeps no chain past the count. */
      if (i >= set->count)
         return false;
#ifdef VV_PER_SCREEN
      {
         unsigned screen = map->views[i].screen;
         unsigned s      = 1u << screen;
         nearest         = (map->nearest & s) != 0;
         if (map->unshaded & s)
            stock = true;
         else if (map->own & s)
         {
            unsigned slot = VIDEO_VIEWS_NIBBLE(map->own_slot, screen);
            bool built    =  set->own[i]
                  && set->own_slot[i] == slot
                  && set->own_gen[i]  == map->own_gen[slot]
#ifndef VV_STOCK_FILTER_AT_DRAW
                  && ((set->own_nearest & bit) != 0) == nearest
#endif
                  ;
            if (!built)
               picks->wanted |= bit;
            /* Until it is built, what the view drew the frame before:
             * its old chain, the preset, or stock. A failed one, or one
             * its output can't draw, draws stock. */
            if (     !(set->own_stock & bit)
                  && (built || (   set->own[i] && (set->drew_own & bit)
                                && !(set->own_failed & bit))))
            {
               chains[i]         = (VV_CHAIN*)set->own[i];
               set->drew_own    |= bit;
               set->drew_preset &= ~bit;
               if (nearest)
                  picks->nearest |= bit;
               continue;
            }
            stock =   game_stock
                  || ((set->own_failed | set->own_stock) & bit)
                  || !(set->drew_preset & bit) || !set->preset[i];
         }
      }
#endif
      set->drew_own &= ~bit;
      if (!stock)
      {
         set->drew_preset |= bit;
         if (!set->preset[i])
            return false;
         chains[i] = (VV_CHAIN*)set->preset[i];
         VV_SYNC_PARAMS(drv, chains[i]);
         continue;
      }
      set->drew_preset &= ~bit;
#if defined(VV_PER_SCREEN) && !defined(VV_STOCK_FILTER_AT_DRAW)
      /* Refused, the old filter's chain draws on until it can go; kept
       * while a stock build has failed, as none could replace it. */
      if (     set->stock[i] && !set->stock_failed
            && ((set->stock_nearest & bit) != 0) != nearest
            && VV_RETIRE_CHAIN(drv, (VV_CHAIN*)set->stock[i]))
         set->stock[i] = NULL;
#endif
      if (!set->stock[i] && !set->stock_failed)
      {
         set->stock[i]       = VV_CREATE_STOCK(drv, nearest);
         set->stock_failed   = !set->stock[i];
         set->stock_nearest &= ~bit;
         if (nearest)
            set->stock_nearest |= bit;
      }
      if (!set->stock[i])
         return false;
      chains[i]       = (VV_CHAIN*)set->stock[i];
      picks->stocked |= bit;
      if (nearest)
         picks->nearest |= bit;
   }
   return true;
}

/* Draws @layout's placements into a target of size @dims, with the
 * @all_areas and @dims the chains were picked with: the views in
 * @direct straight from the frame, sampled as @picks says, the others
 * through their chains. @rows_up: the target's rows count from its
 * bottom, where the interlaced blend of a canvas of even height would
 * take the eyes the wrong way round. */
static void VV_FN(draw_placements)(VV_DRV *drv, const VV_DRAW *ctx,
      const video_views_layout_t *layout, VV_CHAIN *const *chains,
      bool all_areas, unsigned dims, const video_views_picks_t *picks,
      unsigned direct
#ifdef VV_ROWS_UP
      , bool rows_up
#endif
      )
{
   unsigned i;
   bool drawn[RETRO_VIDEO_VIEWS_MAX];
#ifdef VV_ALPHA
   unsigned alpha = 255;
#endif
#ifdef VV_ROWS_UP
   /* With an even height the bottom row is an odd one from the top, so
    * the eyes change halves. */
   int shift = (rows_up
         && layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED
         && !(VIDEO_SCALE_H(dims) & 1))
      ? (int)(VIDEO_SCALE_W(dims) / 2) : 0;
#endif

   memset(drawn, 0, sizeof(drawn));
   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t dst, cut;
      const video_views_placement_t *p = &layout->placements[i];
      bool image = (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0;
#ifdef VV_IMAGE
      const video_views_map_t *image_map = image
            ? VV_IMAGE_MAP(drv, ctx) : NULL;
#endif
#ifdef VV_FILL
      bool fill = (p->flags & (VIDEO_VIEWS_PLACEMENT_BLANK
               | VIDEO_VIEWS_PLACEMENT_INSET))
            == (VIDEO_VIEWS_PLACEMENT_BLANK | VIDEO_VIEWS_PLACEMENT_INSET);
#else
      bool fill = false;
#endif
#ifndef VV_IMAGE
      if (image)
         continue;
#endif
#ifdef VV_FILL_AT
      fill = fill && VV_FILL_AT(drv, ctx, i);
#endif
      if (     (!all_areas && p->area != 0)
            || (!fill && (   (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
#ifdef VV_IMAGE
                          || (image && !image_map->image_tex[p->view])
#endif
                          || (!image && !chains[p->view])))
            || !video_views_visible(layout, p, dims, &cut))
         continue;
      dst = p->dst;
#ifdef VV_ROWS_UP
      if (shift)
      {
         int move = (p->area == 0) ? shift : -shift;
         VIDEO_POS_PUT_X(dst.pos, VIDEO_POS_X(dst.pos) + move);
         VIDEO_POS_PUT_X(cut.pos, VIDEO_POS_X(cut.pos) + move);
      }
#endif
#ifdef VV_ALPHA
      if (VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags) != alpha)
      {
         alpha = VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags);
         VV_ALPHA(drv, ctx, alpha);
      }
#endif
#ifdef VV_FILL
      if (fill)
      {
         VV_FILL(drv, ctx, &cut, VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags));
         continue;
      }
#endif
#ifdef VV_IMAGE
      if (image)
      {
         VV_IMAGE(drv, ctx, p->view, &dst, &cut,
               (image_map->nearest & (1u << p->view)) != 0,
               (VV_CHAIN*)picks->image[p->view]);
         continue;
      }
#endif
      if (direct & (1u << p->view))
      {
         VV_DIRECT(drv, ctx, p->view, &dst, &cut,
               (picks->nearest & (1u << p->view)) != 0);
         continue;
      }
      VV_PASS(drv, ctx, chains[p->view], &dst, &cut, drawn[p->view]);
      drawn[p->view] = true;
   }
#ifdef VV_ALPHA
   if (alpha != 255)
      VV_ALPHA(drv, ctx, 255);
#endif
}

/* @target at @dims, made or remade as the size changes. */
static bool VV_FN(target_ensure)(VV_DRV *drv, video_views_target_t *t,
      VV_TARGET *target, unsigned dims)
{
   if (t->dims == dims)
      return t->made;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return false;
   if (t->made && !VV_TARGET_RETIRE(drv, target))
      return false;
   t->dims = dims;
   t->made = VV_TARGET_MAKE(drv, target, dims);
   return t->made;
}

/* @target let go, so the next ensure makes it again. */
static void VV_FN(target_drop)(VV_DRV *drv, video_views_target_t *t,
      VV_TARGET *target)
{
   if (t->made && !VV_TARGET_RETIRE(drv, target))
      return;
   t->dims = 0;
   t->made = false;
}

#undef VV_FN
#undef VV_DRV
#undef VV_CHAIN
#undef VV_PER_SCREEN
#undef VV_CREATE_STOCK
#undef VV_STOCK_FILTER_AT_DRAW
#undef VV_RETIRE_CHAIN
#undef VV_SYNC_PARAMS
#undef VV_DRAW
#undef VV_DIRECT
#undef VV_PASS
#undef VV_ALPHA
#undef VV_FILL
#undef VV_FILL_AT
#undef VV_IMAGE_MAP
#undef VV_IMAGE
#undef VV_TARGET
#undef VV_TARGET_MAKE
#undef VV_TARGET_RETIRE
#undef VV_ROWS_UP
