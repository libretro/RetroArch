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
 *   VV_COMPOSE(drv, ctx, p, dst, cut, chain, nearest, again)
 *                                   one stack member. A layer applies its
 *                                   blend after its preset. NULL chain:
 *                                   direct source or BLANK. CUT on @p is
 *                                   in turned source space. Image sampling
 *                                   uses the map's landed image_argb.
 *                                   Restore blend state before returning.
 *   VV_ALPHA(drv, ctx, alpha)       the draws that follow at @alpha,
 *                                   1-255, 255 solid. Undefined: solid.
 *   VV_FILL(drv, ctx, cut, alpha)   @cut filled black at @alpha, for a
 *                                   blank inset. Undefined: not drawn.
 *   VV_VIEW_AT(drv, ctx, v)         select view v from the borrowed chains;
 *                                  NULL chains select no views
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
 *   VV_OWN_RETIRE(drv, chain, slot, gen)
 *                                   an own or image chain, built from
 *                                   @slot's generation @gen (0: from the
 *                                   main preset), let go once nothing
 *                                   draws with it, the driver holding
 *                                   @gen till then; false if not yet.
 *                                   Defined where screens' own chains
 *                                   are kept: the own_ calls below
 *   VV_OWN_FREE(drv, chain)         a chain never drawn freed
 *   VV_OWN_CLONE(drv, tpl)          with VV_OWN_RETIRE, where a slot's
 *                                   load builds a template that views'
 *                                   chains are cloned from: a chain of
 *                                   @tpl, NULL if it can't be made; the
 *                                   own_template calls below. A template
 *                                   is freed with VV_OWN_FREE.
 *   VV_OWN_HELD(drv, tally)         with VV_OWN_CLONE: the generations
 *                                   the driver holds besides its chains
 *                                   (chains retired but not yet let go,
 *                                   files it may still build from), held
 *                                   in @tally with own_hold. Undefined:
 *                                   none
 *   VV_OWN_BEGIN(drv, preset)       with VV_OWN_CLONE, begins a stepped
 *                                   build of a slot's template from its
 *                                   lent @preset: build state, or NULL
 *                                   if it can't begin
 *   VV_OWN_STEP(drv, build, tpl_out, drawable_out)
 *                                   advances @build one step:
 *                                   VV_OWN_STEP_IN_PROGRESS (0) to keep
 *                                   going, VV_OWN_STEP_DONE (1) once
 *                                   @build is consumed (setting
 *                                   *@tpl_out and *@drawable_out), or
 *                                   VV_OWN_STEP_FAILED (-1) so
 *                                   own_build cancels @build and fails
 *                                   the generation
 *   VV_OWN_CANCEL(drv, build)       frees an unfinished or failed @build
 *   VV_OWN_REFUSED(drv)             with VV_OWN_BEGIN:
 *                                   true while the driver runs no
 *                                   screen's file, whose slots
 *                                   own_build then refuses. Undefined:
 *                                   never
 *   VV_WINDOWS                      defined, with VV_OWN_RETIRE, where
 *                                   screen windows draw views: the
 *                                   views_placed and windows_wanted
 *                                   calls below, and with
 *                                   VV_IMAGE_CREATE images_placed and
 *                                   windows_images_wanted
 *   VV_IMAGE_CREATE(drv, screen, xr)
 *                                   image screen @screen's chain from
 *                                   the main preset, the headset's with
 *                                   @xr; NULL, logged, if it can't be
 *                                   made. With VV_OWN_RETIRE: the
 *                                   imaged and image_build calls below
 *   VV_XR                           defined, with VV_OWN_RETIRE, where a
 *                                   headset keeps chains of its own:
 *                                   the xr_ calls below
 * Rectangles are top-left video_views_rect_t's. The macros are undefined
 * again at the end. */

#include <string.h>

#include "video_views.h"
#include "video_defines.h"
#ifdef VV_OWN_RETIRE
#include "video_screen_shaders.h"
#endif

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
            if (     !((set->own_stock | set->own_failed) & bit)
                  && (built || (set->own[i] && (set->drew_own & bit))))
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
#ifdef VV_COMPOSE
         if (nearest && (map->layer & (1u << map->views[i].screen)))
            picks->nearest |= bit;
#endif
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
#if defined(VV_COMPOSE) && defined(VV_IMAGE)
   unsigned images_drawn = 0;
#endif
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
#ifdef VV_COMPOSE
      bool layer = (p->flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
      bool blank = (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK) != 0;
      bool compose = layer || (p->flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT)
         || (!(p->flags & VIDEO_VIEWS_PLACEMENT_INSET)
            && VIDEO_VIEWS_PLACEMENT_TURN(p->flags));
#endif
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
      if (image
#ifdef VV_COMPOSE
            && !(layer && blank)
#endif
         )
         continue;
#endif
#ifndef VV_COMPOSE
      if (p->flags & VIDEO_VIEWS_PLACEMENT_LAYER)
         continue;
#endif
#ifdef VV_FILL_AT
      fill = fill && VV_FILL_AT(drv, ctx, i);
#endif
      if (     (!all_areas && p->area != 0)
            || (!fill
#ifdef VV_COMPOSE
                  && !(layer && blank)
#endif
                  && (   (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
#ifdef VV_IMAGE
                          || (image && !image_map->image_tex[p->view])
#endif
#ifdef VV_VIEW_AT
                          || (!image && (!chains || !VV_VIEW_AT(drv, ctx, p->view)))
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
      {
         unsigned next_alpha = VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags);
#ifdef VV_COMPOSE
         if (layer)
            next_alpha = 255;
#endif
         if (next_alpha != alpha)
         {
            alpha = next_alpha;
            VV_ALPHA(drv, ctx, alpha);
         }
      }
#endif
#ifdef VV_FILL
      if (fill)
      {
         VV_FILL(drv, ctx, &cut, VIDEO_VIEWS_PLACEMENT_ALPHA(p->flags));
         continue;
      }
#endif
#ifdef VV_COMPOSE
      if (compose)
      {
         unsigned bit    = 1u << p->view;
         VV_CHAIN *chain = NULL;
         bool nearest    = false;
         bool again      = false;
         if (!blank)
         {
#ifdef VV_IMAGE
            if (image)
            {
               chain = (VV_CHAIN*)picks->image[p->view];
               nearest = (image_map->nearest & bit) != 0;
               again = (images_drawn & bit) != 0;
               if (chain)
                  images_drawn |= bit;
            }
            else
#endif
            {
               nearest = (picks->nearest & bit) != 0;
               if (!(direct & bit))
               {
                  chain = chains[p->view];
                  again = drawn[p->view];
                  drawn[p->view] = true;
               }
            }
         }
         VV_COMPOSE(drv, ctx, p, &dst, &cut, chain, nearest, again);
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

#ifdef VV_OWN_RETIRE
/* Whether view @i of @map is drawn through its screen's own file, and
 * then that file's slot, generation and filter */
static bool VV_FN(own_of)(const video_views_map_t *map,
      const video_views_chains_t *set, unsigned i, unsigned *slot,
      int *gen, bool *nearest)
{
   unsigned screen, s;
   if (i >= map->num_views || i >= set->count)
      return false;
   screen   = map->views[i].screen;
   s        = 1u << screen;
   *slot    = VIDEO_VIEWS_NIBBLE(map->own_slot, screen);
   *gen     = map->own_gen[*slot];
   *nearest = (map->nearest & s) != 0;
   return (map->own & s) && !(map->unshaded & s);
}

/* Whether view @i's own chain is the one for @slot, @gen and @nearest */
static bool VV_FN(own_built)(const video_views_chains_t *set,
      unsigned i, unsigned slot, int gen, bool nearest)
{
   return set->own[i]
      && set->own_slot[i] == slot
      && set->own_gen[i]  == gen
      && ((set->own_nearest & (1u << i)) != 0) == nearest;
}

/* Whether image screen @s of @map is drawn through its own file, and
 * then that file's slot, generation and filter */
static bool VV_FN(image_own_of)(const video_views_map_t *map,
      unsigned s, unsigned *slot, int *gen, bool *nearest)
{
   unsigned bit = 1u << s;
   *slot        = VIDEO_VIEWS_NIBBLE(map->own_slot, s);
   *gen         = map->own_gen[*slot];
   *nearest     = (map->nearest & bit) != 0;
   return s < map->num_screens && (map->image & bit) && (map->own & bit)
      && !(map->unshaded & bit);
}

/* Whether image screen @s's chain is the one for @slot, @gen and, as
 * pick_chains has it, @nearest unless the filter is set at the draw */
static bool VV_FN(image_built)(const video_views_chains_t *set,
      unsigned s, unsigned slot, int gen, bool nearest)
{
#ifdef VV_STOCK_FILTER_AT_DRAW
   (void)nearest;
#endif
   return set->image[s]
      && set->image_slot[s] == slot
      && set->image_gen[s]  == gen
#ifndef VV_STOCK_FILTER_AT_DRAW
      && ((set->image_nearest & (1u << s)) != 0) == nearest
#endif
      ;
}

/* The views, or with @image the image screens, placed in @layout, blank
 * too */
static unsigned VV_FN(own_placed)(const video_views_layout_t *layout,
      bool image)
{
   unsigned i;
   unsigned placed = 0;
   unsigned limit  = image ? RETRO_VIDEO_SCREENS_MAX : RETRO_VIDEO_VIEWS_MAX;
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_placement_t *p = &layout->placements[i];
      if (     ((p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0) == image
            && p->view < limit)
         placed |= 1u << p->view;
   }
   return placed;
}

#ifdef VV_WINDOWS
/* The views of @map whose screens have a place: in @layout, blank too,
 * or in a screen window, @window_screens[w] window w's screens from 1;
 * NULL without windows */
static unsigned VV_FN(views_placed)(const video_views_map_t *map,
      const video_views_layout_t *layout, const unsigned *window_screens)
{
   unsigned i, w;
   unsigned screens = 0;
   unsigned placed  = VV_FN(own_placed)(layout, false);
   if (!window_screens)
      return placed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      screens |= video_views_stack_members(map, window_screens[w]);
   for (i = 0; i < map->num_views; i++)
      if (screens & (1u << map->views[i].screen))
         placed |= 1u << i;
   return placed;
}

/* The views the screen windows' last picks wanted own chains for,
 * @wanted[w] window w's, of the screens each still holds,
 * @window_screens as views_placed has it: a window that kept its image
 * picked none */
static unsigned VV_FN(windows_wanted)(const video_views_map_t *map,
      const unsigned *window_screens, const unsigned *wanted)
{
   unsigned w, i;
   unsigned found = 0;
   if (!window_screens)
      return 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned screens = video_views_stack_members(map, window_screens[w]);
      for (i = 0; i < map->num_views; i++)
         if (     (wanted[w] & (1u << i))
               && (screens & (1u << map->views[i].screen)))
            found |= 1u << i;
   }
   return found;
}

#ifdef VV_IMAGE_CREATE
/* The image screens with a place: in @layout, blank too, or in a screen
 * window, @window_screens as views_placed has it */
static unsigned VV_FN(images_placed)(const video_views_map_t *map,
      const video_views_layout_t *layout, const unsigned *window_screens)
{
   unsigned w;
   unsigned placed = VV_FN(own_placed)(layout, true);
   if (!window_screens)
      return placed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      placed |= video_views_stack_members(map, window_screens[w]) & map->image;
   return placed;
}

/* The image screens the screen windows' last picks wanted chains for,
 * @wanted[w] window w's, of the screens each still holds that still
 * want one, @window_screens as views_placed has it */
static unsigned VV_FN(windows_images_wanted)(const video_views_map_t *map,
      const unsigned *window_screens, const unsigned *wanted)
{
   unsigned w;
   unsigned found = 0;
   if (!window_screens)
      return 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      found |= wanted[w] & video_views_stack_members(map, window_screens[w]);
   return found & map->image & ~map->unshaded;
}
#endif
#endif

/* The first of @own's pending chains for @slot, @gen and @nearest, of
 * the kind @image and @xr, not in @skip; pending_count when none */
static unsigned VV_FN(own_pending_find)(const video_views_own_t *own,
      unsigned slot, int gen, bool nearest, bool image, bool xr,
      unsigned skip)
{
   unsigned p;
   for (p = 0; p < own->pending_count; p++)
      if (     !(skip & (1u << p))
            && own->pending[p].slot    == slot
            && own->pending[p].gen     == gen
            && own->pending[p].nearest == nearest
            && own->pending[p].image   == image
            && own->pending[p].xr      == xr)
         break;
   return p;
}

/* View @i's own chain in @set retired; false while refused, the chain
 * still held */
static bool VV_FN(own_retire)(VV_DRV *drv, video_views_chains_t *set,
      unsigned i)
{
   if (!VV_OWN_RETIRE(drv, (VV_CHAIN*)set->own[i], set->own_slot[i],
            set->own_gen[i]))
      return false;
   set->own[i] = NULL;
   return true;
}

/* Image screen @s's chain in @set likewise */
static bool VV_FN(image_retire)(VV_DRV *drv, video_views_chains_t *set,
      unsigned s)
{
   if (!VV_OWN_RETIRE(drv, (VV_CHAIN*)set->image[s], set->image_slot[s],
            set->image_gen[s]))
      return false;
   set->image[s] = NULL;
   return true;
}

/* View @i's own chain in @set becomes @own's pending chain @p, if found,
 * once the one it replaces is retired */
static void VV_FN(own_adopt)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, unsigned i, unsigned p)
{
   video_views_own_pending_t *pend;
   unsigned bit = 1u << i;
   if (     p >= own->pending_count
         || (set->own[i] && !VV_FN(own_retire)(drv, set, i)))
      return;
   pend             = &own->pending[p];
   set->own[i]      = pend->chain;
   set->own_slot[i] = (uint8_t)pend->slot;
   set->own_gen[i]  = pend->gen;
   set->own_nearest = pend->nearest
      ? set->own_nearest | bit : set->own_nearest & ~bit;
   *pend            = own->pending[--own->pending_count];
}

/* Image screen @s's chain in @set likewise */
static void VV_FN(image_adopt)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, unsigned s, unsigned p)
{
   video_views_own_pending_t *pend;
   unsigned bit = 1u << s;
   if (     p >= own->pending_count
         || (set->image[s] && !VV_FN(image_retire)(drv, set, s)))
      return;
   pend               = &own->pending[p];
   set->image[s]      = pend->chain;
   set->image_slot[s] = (uint8_t)pend->slot;
   set->image_gen[s]  = pend->gen;
   set->image_nearest = pend->nearest
      ? set->image_nearest | bit : set->image_nearest & ~bit;
   *pend              = own->pending[--own->pending_count];
}

/* Before the frame's picks: each @placed view, and each image screen
 * @images_placed, wanting an own chain takes one built for it, and
 * own_failed follows the report. The image screens whose failed chain
 * is still held, its retire refused, which draw stock. */
static unsigned VV_FN(own_take)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned placed, unsigned images_placed)
{
   unsigned i;
   unsigned image_stock = 0;
   if (!map->own_report)
      return 0;
   own->report     = map->own_report;
   set->own_failed = 0;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      unsigned p, slot;
      int gen;
      bool nearest;
      unsigned bit = 1u << i;
      if (     !(placed & bit)
            || !VV_FN(own_of)(map, set, i, &slot, &gen, &nearest))
         continue;
      /* a chain built before its generation failed draws no more */
      if (retro_atomic_load_acquire_int(
               &map->own_report->failed[slot]) == gen)
      {
         set->own_failed |= bit;
         continue;
      }
      if (VV_FN(own_built)(set, i, slot, gen, nearest))
         continue;
      p = VV_FN(own_pending_find)(own, slot, gen, nearest, false, false,
            0);
      VV_FN(own_adopt)(drv, own, set, i, p);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      unsigned p, slot;
      int gen;
      bool nearest;
      unsigned bit = 1u << i;
      if (     !(images_placed & bit)
            || !VV_FN(image_own_of)(map, i, &slot, &gen, &nearest))
         continue;
      if (retro_atomic_load_acquire_int(
               &map->own_report->failed[slot]) == gen)
      {
         if (set->image[i] && !VV_FN(image_retire)(drv, set, i))
            image_stock |= bit;
         continue;
      }
      if (VV_FN(image_built)(set, i, slot, gen, nearest))
         continue;
      p = VV_FN(own_pending_find)(own, slot, gen, nearest, true, false,
            0);
      VV_FN(image_adopt)(drv, own, set, i, p);
   }
   return image_stock;
}

/* A want of slot @slot's file since @since, of the kind @image and @xr,
 * sampling nearest with @nearest: one load more in @tally, and the
 * oldest want's kind the one the next load builds for */
static void VV_FN(own_want)(video_views_own_t *own,
      video_views_own_tally_t *tally, unsigned slot, unsigned since,
      bool nearest, bool image, bool xr)
{
   unsigned bit = 1u << slot;
   tally->count[slot]++;
   if (tally->oldest[slot] && tally->oldest[slot] <= since)
      return;
   tally->oldest[slot] = since;
   own->want_known    |= bit;
   own->want_image     = image
      ? own->want_image | bit : own->want_image & ~bit;
   own->want_xr        = xr
      ? own->want_xr | bit : own->want_xr & ~bit;
   own->want_nearest   = nearest
      ? own->want_nearest | bit : own->want_nearest & ~bit;
}

/* The lowest generation of @slot held, in @tally, lowered to @gen */
static void VV_FN(own_hold)(video_views_own_tally_t *tally, unsigned slot,
      int gen)
{
   int *low = &tally->held[slot];
   if (!*low || gen < *low)
      *low = gen;
}

/* After the frame's picks, @wanted their views without an own chain:
 * those @placed still without one want it, and image screens
 * @images_wanted and @images_placed likewise. Own and image chains of
 * views or screens not placed, or that can't be drawn again, are
 * retired. @tally, cleared first, counts the wants and what is held.
 * False, nothing done, for a map without a report. */
static bool VV_FN(own_settle)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned wanted, unsigned placed, unsigned images_wanted,
      unsigned images_placed, video_views_own_tally_t *tally)
{
   unsigned i;
   if (!map->own_report)
      return false;
   memset(tally, 0, sizeof(*tally));
   wanted &= ~set->own_failed;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      unsigned slot = 0;
      int gen       = 0;
      bool nearest  = false;
      unsigned bit  = 1u << i;
      bool is_own   = VV_FN(own_of)(map, set, i, &slot, &gen, &nearest);
      if (     !is_own || !(wanted & placed & bit)
            || VV_FN(own_built)(set, i, slot, gen, nearest))
         own->want_since[i] = 0;
      else
      {
         /* one refused a retire this frame waits for it */
         unsigned p = VV_FN(own_pending_find)(own, slot, gen, nearest,
               false, false, tally->claimed);
         if (!own->want_since[i])
            own->want_since[i] = ++own->want_clock;
         if (p < own->pending_count)
            tally->claimed |= 1u << p;
         else
            VV_FN(own_want)(own, tally, slot, own->want_since[i],
                  nearest, false, false);
      }
      if (!set->own[i])
         continue;
      /* An old one draws on until its successor is built */
      if (     !is_own || !(placed & bit)
            || (   (set->own_slot[i] != slot || set->own_gen[i] != gen
                   || ((set->own_nearest & bit) != 0) != nearest)
                && (!(set->drew_own & bit) || (set->own_failed & bit))))
         VV_FN(own_retire)(drv, set, i);
      if (set->own[i])
         VV_FN(own_hold)(tally, set->own_slot[i], set->own_gen[i]);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      unsigned slot = 0;
      int gen       = 0;
      bool nearest  = false;
      unsigned bit  = 1u << i;
      bool is_own   = VV_FN(image_own_of)(map, i, &slot, &gen, &nearest);
      bool built    = is_own
         && VV_FN(image_built)(set, i, slot, gen, nearest);
      bool failed   = is_own && retro_atomic_load_acquire_int(
            &map->own_report->failed[slot]) == gen;
      if (     !is_own || failed || built
            || !(images_wanted & images_placed & bit))
         own->image_want_since[i] = 0;
      else
      {
         unsigned p = VV_FN(own_pending_find)(own, slot, gen, nearest,
               true, false, tally->claimed);
         if (!own->image_want_since[i])
            own->image_want_since[i] = ++own->want_clock;
         if (p < own->pending_count)
            tally->claimed |= 1u << p;
         else
            VV_FN(own_want)(own, tally, slot, own->image_want_since[i],
                  nearest, true, false);
      }
      if (!set->image[i])
         continue;
      /* A file's chain goes once it is not the one to draw; one from
       * the main preset while its screen stays Same as Game */
      if (     !(images_placed & bit) || !(map->image & bit)
            || (map->unshaded & bit)
            || (set->image_gen[i] ? !built : (map->own & bit) != 0))
         VV_FN(image_retire)(drv, set, i);
      if (set->image[i] && set->image_gen[i])
         VV_FN(own_hold)(tally, set->image_slot[i], set->image_gen[i]);
   }
   return true;
}

#ifdef VV_XR
/* The headset's own and image chains, kept in a set of its own and
 * taken from the pending chains built for the headset */

/* Whether the headset draws view @i through its own chain in @set:
 * built for its screen's file as @map has it, and not failed */
static bool VV_FN(xr_own_ready)(const video_views_map_t *map,
      const video_views_chains_t *set, unsigned i)
{
   unsigned slot;
   int gen;
   bool nearest;
   return map->own_report
      && VV_FN(own_of)(map, set, i, &slot, &gen, &nearest)
      && VV_FN(own_built)(set, i, slot, gen, nearest)
      && retro_atomic_load_acquire_int(&map->own_report->failed[slot]) != gen;
}

/* Whether the headset draws image screen @s through its chain in @set:
 * one built for its file, or with @shaded from the main preset */
static bool VV_FN(xr_image_ready)(const video_views_map_t *map,
      const video_views_chains_t *set, unsigned s, bool shaded)
{
   unsigned slot;
   int gen;
   bool nearest;
   unsigned bit = 1u << s;
   if (     s >= map->num_screens || !(map->image & bit)
         || (map->unshaded & bit) || !set->image[s])
      return false;
   if (!(map->own & bit))
      return shaded && !set->image_gen[s];
   return map->own_report
      && VV_FN(image_own_of)(map, s, &slot, &gen, &nearest)
      && VV_FN(image_built)(set, s, slot, gen, nearest)
      && retro_atomic_load_acquire_int(&map->own_report->failed[slot]) != gen;
}

/* The screens the headset draws through its chains in @set this frame,
 * none unless @shader_active; @shaded: it draws the main preset */
static unsigned VV_FN(xr_chained)(const video_views_map_t *map,
      const video_views_chains_t *set, bool shaded, bool shader_active)
{
   unsigned i;
   unsigned chained = 0;
   if (!shader_active)
      return 0;
   for (i = 0; i < map->num_views && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (VV_FN(xr_own_ready)(map, set, i))
         chained |= 1u << map->views[i].screen;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (VV_FN(xr_image_ready)(map, set, i, shaded))
         chained |= 1u << i;
   return chained;
}

/* Before the headset's picks: @set's count becomes @count, the window
 * set's, which the xr_ calls read; then each view @placed and image
 * screen @images_placed by its plan takes into @set a chain built for
 * it, as own_take */
static void VV_FN(xr_own_take)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned count, unsigned placed, unsigned images_placed)
{
   unsigned i, p, slot;
   int gen;
   bool nearest;
   set->count = count;
   if (!map->own_report)
      return;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      unsigned bit = 1u << i;
      if (     !(placed & bit)
            || !VV_FN(own_of)(map, set, i, &slot, &gen, &nearest)
            || VV_FN(own_built)(set, i, slot, gen, nearest)
            || retro_atomic_load_acquire_int(
               &map->own_report->failed[slot]) == gen)
         continue;
      p = VV_FN(own_pending_find)(own, slot, gen, nearest, false, true, 0);
      VV_FN(own_adopt)(drv, own, set, i, p);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      unsigned bit = 1u << i;
      if (     !(images_placed & bit)
            || !VV_FN(image_own_of)(map, i, &slot, &gen, &nearest)
            || VV_FN(image_built)(set, i, slot, gen, nearest)
            || retro_atomic_load_acquire_int(
               &map->own_report->failed[slot]) == gen)
         continue;
      p = VV_FN(own_pending_find)(own, slot, gen, nearest, false, true, 0);
      VV_FN(image_adopt)(drv, own, set, i, p);
   }
}

/* The settle's part for the headset's chains in @set, into @tally after
 * own_settle: those its last plan placed (@placed, @images_placed)
 * without a chain want one, since @want_since or @image_want_since; one
 * placed nowhere, failed or not the one to draw goes, the stock chain
 * drawing until its successor is built */
static void VV_FN(xr_own_settle)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned placed, unsigned images_placed, unsigned *want_since,
      unsigned *image_want_since, video_views_own_tally_t *tally)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX + RETRO_VIDEO_SCREENS_MAX; i++)
   {
      unsigned slot = 0;
      int gen       = 0;
      bool nearest  = false;
      bool image    = i >= RETRO_VIDEO_VIEWS_MAX;
      unsigned j    = image ? i - RETRO_VIDEO_VIEWS_MAX : i;
      unsigned bit  = 1u << j;
      unsigned *since = image ? &image_want_since[j] : &want_since[j];
      bool is_own   = image
         ? VV_FN(image_own_of)(map, j, &slot, &gen, &nearest)
         : VV_FN(own_of)(map, set, j, &slot, &gen, &nearest);
      bool built    = is_own && (image
         ? VV_FN(image_built)(set, j, slot, gen, nearest)
         : VV_FN(own_built)(set, j, slot, gen, nearest));
      bool failed   = is_own && retro_atomic_load_acquire_int(
            &map->own_report->failed[slot]) == gen;
      if (     !is_own || failed || built
            || !((image ? images_placed : placed) & bit))
         *since = 0;
      else
      {
         unsigned p = VV_FN(own_pending_find)(own, slot, gen, nearest,
               false, true, tally->claimed);
         if (!*since)
            *since = ++own->want_clock;
         if (p < own->pending_count)
            tally->claimed |= 1u << p;
         else
            VV_FN(own_want)(own, tally, slot, *since, nearest, false, true);
      }
      if (image)
      {
         /* A Same as Game chain goes with the preset, or as the
          * window's does */
         if (     set->image[j]
               && (   !(images_placed & bit) || !(map->image & bit)
                   || (map->unshaded & bit) || failed
                   || (set->image_gen[j] ? !built : (map->own & bit) != 0)))
            VV_FN(image_retire)(drv, set, j);
         if (set->image[j] && set->image_gen[j])
            VV_FN(own_hold)(tally, set->image_slot[j], set->image_gen[j]);
         continue;
      }
      if (set->own[j] && (!built || failed || !(placed & bit)))
         VV_FN(own_retire)(drv, set, j);
      if (set->own[j])
         VV_FN(own_hold)(tally, set->own_slot[j], set->own_gen[j]);
   }
}
#endif

/* After an own_settle that returned true, and any other settle of the
 * frame into @tally: the pending chains no view waits for freed, and
 * @map's report told, per slot, the loads wanted and the generations no
 * chain holds */
static void VV_FN(own_release)(VV_DRV *drv, video_views_own_t *own,
      const video_views_map_t *map, video_views_own_tally_t *tally)
{
   unsigned i;
   for (i = own->pending_count; i-- > 0; )
   {
      video_views_own_pending_t *p = &own->pending[i];
      if (!(tally->claimed & (1u << i)))
      {
         VV_OWN_FREE(drv, (VV_CHAIN*)p->chain);
         *p = own->pending[--own->pending_count];
      }
      else
         VV_FN(own_hold)(tally, p->slot, p->gen);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      int held     = tally->held[i];
      int released = held ? held - 1 : map->own_gen[i];
      if (released > 0)
         retro_atomic_store_release_int(&map->own_report->released[i],
               released);
      retro_atomic_store_release_int(&map->own_report->wanted[i],
            (int)tally->count[i]);
   }
}

/* Screen load chain @chain, of @slot's generation @gen, its passes that
 * set no filter sampling nearest with @nearest, for an image screen with
 * @image, the headset with @xr: pending till a view takes it, the main
 * thread told it was built. The caller has seen there is room. */
static void VV_FN(own_load_built)(video_views_own_t *own, VV_CHAIN *chain,
      unsigned slot, int gen, bool nearest, bool image, bool xr)
{
   struct video_screen_shaders_report *report = own->report;
   video_views_own_pending_t *p = &own->pending[own->pending_count++];
   p->chain   = chain;
   p->slot    = slot;
   p->gen     = gen;
   p->nearest = nearest;
   p->image   = image;
   p->xr      = xr;
   if (report)
   {
      int wanted = retro_atomic_load_acquire_int(&report->wanted[slot]);
      /* held from now, before the main thread hears it was built */
      if (retro_atomic_load_acquire_int(&report->released[slot]) >= gen)
         retro_atomic_store_release_int(&report->released[slot], gen - 1);
      if (wanted > 0)
         retro_atomic_store_release_int(&report->wanted[slot], wanted - 1);
      retro_atomic_store_release_int(&report->built[slot], gen);
   }
}

/* Screen load chain @chain, never drawn, freed, and @slot's generation
 * @gen failed */
static void VV_FN(own_load_failed)(VV_DRV *drv, video_views_own_t *own,
      VV_CHAIN *chain, unsigned slot, int gen)
{
   VV_OWN_FREE(drv, chain);
   if (own->report)
      retro_atomic_store_release_int(&own->report->failed[slot], gen);
}

#ifdef VV_OWN_CLONE
/* After an own_settle that returned true into @tally, before its
 * own_release: each slot's template stays, drawn or not, till @map
 * names a newer generation of its slot, names its own without a preset
 * (retired) or it failed; held, not cloned, while @map names an older
 * one or none. While @map names its generation, its oldest want, of
 * that want's filter and kind, is cloned, one clone a frame for every
 * slot, and the slot's wants are spent: no load is asked for them. A
 * clone that can't be made fails the generation. */
static void VV_FN(own_templates)(VV_DRV *drv, video_views_own_t *own,
      const video_views_map_t *map, video_views_own_tally_t *tally)
{
   unsigned s;
   bool cloned = false;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      VV_CHAIN *tpl = (VV_CHAIN*)own->tpl[s];
      int gen       = own->tpl_gen[s];
      if (!tpl)
         continue;
      if (     map->own_gen[s] > gen
            || (map->own_gen[s] == gen && !map->own_preset[s])
            || retro_atomic_load_acquire_int(
               &map->own_report->failed[s]) == gen)
      {
         VV_OWN_FREE(drv, tpl);
         own->tpl[s] = NULL;
         continue;
      }
      VV_FN(own_hold)(tally, s, gen);
      if (map->own_gen[s] != gen)
         continue;
      if (     tally->count[s] && !cloned
            && own->pending_count < VIDEO_VIEWS_OWN_PENDING)
      {
         VV_CHAIN *c = VV_OWN_CLONE(drv, tpl);
         cloned      = true;
         if (c)
         {
            tally->claimed |= 1u << own->pending_count;
            VV_FN(own_load_built)(own, c, s, gen,
                  (own->want_nearest & (1u << s)) != 0,
                  (own->want_image & (1u << s)) != 0, false);
         }
         /* its views draw stock, the user told once, and want no more */
         else if (own->report)
            retro_atomic_store_release_int(&own->report->failed[s], gen);
      }
      tally->count[s] = 0;
   }
   if (own->build)
      VV_FN(own_hold)(tally, own->build_slot, own->build_gen);
}

/* Slot @slot's load of generation @gen built template @tpl: it takes the
 * place of the slot's last one, and its first clone, for the oldest
 * want's filter and kind, waits pending. False, @tpl freed and the
 * generation failed, when no clone can be made. */
static bool VV_FN(own_template_built)(VV_DRV *drv, video_views_own_t *own,
      VV_CHAIN *tpl, unsigned slot, int gen)
{
   VV_CHAIN *c = NULL;
   if (     own->pending_count >= VIDEO_VIEWS_OWN_PENDING
         || !(c = VV_OWN_CLONE(drv, tpl)))
   {
      VV_FN(own_load_failed)(drv, own, tpl, slot, gen);
      return false;
   }
   if (own->tpl[slot])
      VV_OWN_FREE(drv, (VV_CHAIN*)own->tpl[slot]);
   own->tpl[slot]     = tpl;
   own->tpl_gen[slot] = gen;
   VV_FN(own_load_built)(own, c, slot, gen,
         (own->want_nearest & (1u << slot)) != 0,
         (own->want_image & (1u << slot)) != 0, false);
   return true;
}

/* A load's last step: slot @slot's generation @gen built template @tpl,
 * which views can draw with @drawable, as own_template_built; else @tpl
 * freed and the generation failed. False when it failed. */
static bool VV_FN(own_finalize)(VV_DRV *drv, video_views_own_t *own,
      VV_CHAIN *tpl, unsigned slot, int gen, bool drawable)
{
   if (drawable)
      return VV_FN(own_template_built)(drv, own, tpl, slot, gen);
   VV_FN(own_load_failed)(drv, own, tpl, slot, gen);
   return false;
}

#ifdef VV_OWN_BEGIN
/* The generations own_build named in @named, held in @tally: for the
 * driver's VV_OWN_HELD */
static void VV_FN(own_named_hold)(const int *named,
      video_views_own_tally_t *tally)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      if (named[s])
         VV_FN(own_hold)(tally, s, named[s]);
}

/* Before the frame's take: each slot @map names a file of, of a
 * generation not failed, refused or released, is named in @named (one
 * a slot), for VV_OWN_HELD to hold through the frame's settle, so the
 * table frees no preset a frame may build from; refused while
 * VV_OWN_REFUSED says so; an active stepped build that is stale or no
 * longer drawn is cancelled; otherwise at most one build begins and/or
 * runs one VV_OWN_STEP this frame. True when any build work ran. */
static bool VV_FN(own_build)(VV_DRV *drv, video_views_own_t *own,
      const video_views_map_t *map, int *named, bool views)
{
   unsigned s;
   bool did_work                              = false;
   struct video_screen_shaders_report *report = map->own_report;
   memset(named, 0, RETRO_VIDEO_SCREENS_MAX * sizeof(*named));
   if (!report)
   {
      if (own->build)
      {
         VV_OWN_CANCEL(drv, own->build);
         own->build      = NULL;
         own->build_slot = 0;
         own->build_gen  = 0;
         did_work        = true;
      }
      return did_work;
   }
   own->report = report;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      int gen = map->own_gen[s];
      if (     !map->own_preset[s] || gen <= 0
            || retro_atomic_load_acquire_int(&report->released[s]) >= gen
            || retro_atomic_load_acquire_int(&report->failed[s])   >= gen
            || retro_atomic_load_acquire_int(&report->refused[s])  >= gen)
         continue;
#ifdef VV_OWN_REFUSED
      if (VV_OWN_REFUSED(drv))
      {
         retro_atomic_store_release_int(&report->refused[s], gen);
         continue;
      }
#endif
      named[s] = gen;
   }
   if (     own->build
         && (   !views || named[own->build_slot] != own->build_gen
             || (   own->tpl[own->build_slot]
                 && own->tpl_gen[own->build_slot] == own->build_gen)))
   {
      VV_OWN_CANCEL(drv, own->build);
      own->build      = NULL;
      own->build_slot = 0;
      own->build_gen  = 0;
      did_work        = true;
   }
   if (!own->build && views)
      for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      {
         int gen = named[s];
         if (     !gen
               || (own->tpl[s] && own->tpl_gen[s] == gen)
               || (   retro_atomic_load_acquire_int(&report->built[s]) >= gen
                   && retro_atomic_load_acquire_int(&report->wanted[s]) <= 0))
            continue;
         own->build = VV_OWN_BEGIN(drv, map->own_preset[s]);
         if (!own->build)
         {
            VV_FN(own_load_failed)(drv, own, NULL, s, gen);
            return true;
         }
         own->build_slot = s;
         own->build_gen  = gen;
         break;
      }
   if (own->build)
   {
      VV_CHAIN *tpl = NULL;
      bool drawable = false;
      unsigned slot = own->build_slot;
      int gen       = own->build_gen;
      switch (VV_OWN_STEP(drv, own->build, &tpl, &drawable))
      {
         case VV_OWN_STEP_IN_PROGRESS:
            break;
         case VV_OWN_STEP_DONE:
            own->build      = NULL;
            own->build_slot = 0;
            own->build_gen  = 0;
            VV_FN(own_finalize)(drv, own, tpl, slot, gen, tpl && drawable);
            break;
         default:
            VV_OWN_CANCEL(drv, own->build);
            own->build      = NULL;
            own->build_slot = 0;
            own->build_gen  = 0;
            VV_FN(own_load_failed)(drv, own, NULL, slot, gen);
            break;
      }
      return true;
   }
   return did_work;
}
#endif

/* After the frame's picks: own_settle, then the slots' templates kept
 * and cloned as own_templates says, then own_release */
static void VV_FN(own_settle_templates)(VV_DRV *drv,
      video_views_own_t *own, video_views_chains_t *set,
      const video_views_map_t *map, unsigned wanted, unsigned placed,
      unsigned images_wanted, unsigned images_placed)
{
   video_views_own_tally_t tally;
   if (!VV_FN(own_settle)(drv, own, set, map, wanted, placed,
            images_wanted, images_placed, &tally))
      return;
   VV_FN(own_templates)(drv, own, map, &tally);
#ifdef VV_OWN_HELD
   VV_OWN_HELD(drv, &tally);
#endif
   VV_FN(own_release)(drv, own, map, &tally);
}

/* Every own, image and pending chain and every template freed, with
 * nothing drawing: the driver's teardown */
static void VV_FN(own_clear)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (set->own[i])
         VV_OWN_FREE(drv, (VV_CHAIN*)set->own[i]);
      set->own[i] = NULL;
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      if (set->image[i])
         VV_OWN_FREE(drv, (VV_CHAIN*)set->image[i]);
      set->image[i] = NULL;
   }
   for (i = 0; i < own->pending_count; i++)
      VV_OWN_FREE(drv, (VV_CHAIN*)own->pending[i].chain);
   own->pending_count = 0;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      if (own->tpl[i])
         VV_OWN_FREE(drv, (VV_CHAIN*)own->tpl[i]);
      own->tpl[i] = NULL;
   }
#ifdef VV_OWN_CANCEL
   if (own->build)
      VV_OWN_CANCEL(drv, own->build);
#endif
   own->build      = NULL;
   own->build_slot = 0;
   own->build_gen  = 0;
}
#endif

#ifdef VV_IMAGE_CREATE
/* The image screens @layout draws into a target of size @dims through
 * the chains @picks gives, as draw_placements() picks placements
 * (@all_areas false: the first area only): each one's chain in @chains,
 * NULL for the others, and its first drawn placement in @rects, which
 * its offscreen passes are sized for */
static unsigned VV_FN(imaged)(const video_views_layout_t *layout,
      const video_views_map_t *map, bool all_areas, unsigned dims,
      const video_views_picks_t *picks, VV_CHAIN **chains,
      video_views_rect_t *rects)
{
   unsigned i;
   unsigned imaged = 0;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      chains[i] = NULL;
   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t cut;
      const video_views_placement_t *p = &layout->placements[i];
      if (     !(p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
            || (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
            || (!all_areas && p->area != 0)
            || p->view >= RETRO_VIDEO_SCREENS_MAX
            || (imaged & (1u << p->view))
            || !picks->image[p->view] || !map->image_tex[p->view]
            || !video_views_visible(layout, p, dims, &cut))
         continue;
      imaged         |= 1u << p->view;
      chains[p->view] = (VV_CHAIN*)picks->image[p->view];
      rects[p->view]  = p->dst;
   }
   return imaged;
}

/* After the frame's picks: the first Same as Game image screen of
 * @wanted in @set, the window's or with @xr the headset's, gets its
 * chain, one a frame; a file's chain it held goes first. One whose
 * chain failed is not tried again until @own's image_failed is
 * cleared, as the main preset changes. False when none was tried. */
static bool VV_FN(image_build)(VV_DRV *drv, video_views_own_t *own,
      video_views_chains_t *set, const video_views_map_t *map,
      unsigned wanted, bool xr)
{
   unsigned i;
   wanted &= ~(map->own | own->image_failed);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      /* A window that kept its image wants what it wanted before */
      if (!(wanted & (1u << i)) || (set->image[i] && !set->image_gen[i]))
         continue;
      if (set->image[i] && !VV_FN(image_retire)(drv, set, i))
         return true;
      if (!(set->image[i] = VV_IMAGE_CREATE(drv, i, xr)))
      {
         own->image_failed |= 1u << i;
         return true;
      }
      set->image_gen[i]  = 0;
      set->image_slot[i] = 0;
      return true;
   }
   return false;
}
#endif
#endif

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
#undef VV_COMPOSE
#undef VV_ALPHA
#undef VV_FILL
#undef VV_VIEW_AT
#undef VV_FILL_AT
#undef VV_IMAGE_MAP
#undef VV_IMAGE
#undef VV_TARGET
#undef VV_TARGET_MAKE
#undef VV_TARGET_RETIRE
#undef VV_ROWS_UP
#undef VV_OWN_RETIRE
#undef VV_OWN_FREE
#undef VV_OWN_CLONE
#undef VV_OWN_HELD
#undef VV_OWN_BEGIN
#undef VV_OWN_STEP
#undef VV_OWN_CANCEL
#undef VV_OWN_REFUSED
#undef VV_WINDOWS
#undef VV_IMAGE_CREATE
#undef VV_XR
