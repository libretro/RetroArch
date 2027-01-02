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

/* Harness for gfx/video_views.c: map validation, frame helpers,
 * layout, and touch and UI pointer mapping. Exit 0 on pass, 1 on any
 * failure. */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <limits.h>
#include <math.h>

#include "gfx/video_views.h"
#include "gfx/video_defines.h"
#include "gfx/video_views_cpu.h"
#include "gfx/video_screen_prefs.h"

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { \
   printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
   failures++; } } while (0)

/* "dsi": DS packing with screens, and a VMU, screen 2, drawn from a
 * 48x32 XRGB8888 image. Frame 256x384. */
static struct retro_video_view         t_dsi_views[3];
static struct retro_video_screen       t_dsi_screens[3];
static struct retro_video_screen_image t_dsi_image;
static uint32_t t_dsi_pixels[48 * 32];

/* "dsl": dsi plus "Gel", screen 3, a MULTIPLY LAYER over Top drawn from
 * a 48x32 XRGB8888 image. A fifth screen is spare. */
static struct retro_video_screen       t_dsl_screens[5];
static struct retro_video_screen_image t_dsl_image;

/* The "full" map: two stacked screens and a VMU, screen 2, with no
 * view. */
static struct retro_video_view   t_full_views[2];
static struct retro_video_screen t_full_screens[3];

typedef struct fake_chain
{
   int id;
} fake_chain_t;

typedef struct fake_drv
{
   int stock_made, stock_fail, synced;
   int synced_other;   /* synced chains that are no preset's */
   int made, retired, retire_refuses, make_fails;
   int chains_retired, chain_refuses, last_nearest;
   /* Own and image chains retired and pending ones freed; the last
    * one, and its generation when retired */
   int own_refuses, own_retired, own_freed, own_last_gen;
   fake_chain_t *own_last;
   /* Clones of a template tried, whether they fail, the last template */
   int own_cloned, clone_fails;
   fake_chain_t *clone_tpl;
   /* Image chains made from the main preset: tries, the last one's xr,
    * and whether they fail */
   int image_made, image_last_xr, image_fails;
   int images_later, images_asked;   /* a load builds them */
   /* A retired chain's slot and generation (0: none) still held */
   int held_slot, held_gen;
} fake_drv_t;

static fake_chain_t own_objs[RETRO_VIDEO_VIEWS_MAX];
static fake_chain_t image_objs[RETRO_VIDEO_SCREENS_MAX];

static const video_views_map_t *fake_map;

static fake_chain_t clone_objs[RETRO_VIDEO_SCREENS_MAX];

static const video_views_picks_t t_no_picks = { 0, 0 };

/* The preset a map lends for a file; never read */
static const char t_own_preset = 0;

/* The arrange step's inputs: the core's screens, the user's store for
 * this core and the global values, resolved as the frame resolves them */
typedef struct
{
   video_views_screens_t scr;
   video_screen_prefs_t prefs;
   video_screen_values_t global[RETRO_VIDEO_VIEWS_MAX];
   video_screen_values_t resolved[RETRO_VIDEO_VIEWS_MAX];
   unsigned defaults[RETRO_VIDEO_VIEWS_MAX];
   video_views_map_t map;
   bool images;
   bool turned;
} t_arrange_t;

/* The own-chain bookkeeping of the instantiations above that keep own
 * chains */
typedef struct t_own_fns
{
   const char *name;
   unsigned (*placed)(const video_views_layout_t *layout, bool image);
   unsigned (*take)(fake_drv_t *d, video_views_own_t *own,
         video_views_chains_t *set, const video_views_map_t *map,
         unsigned placed, unsigned images_placed);
   bool (*settle)(fake_drv_t *d, video_views_own_t *own,
         video_views_chains_t *set, const video_views_map_t *map,
         unsigned wanted, unsigned placed, unsigned images_wanted,
         unsigned images_placed, video_views_own_tally_t *tally);
   void (*release)(fake_drv_t *d, video_views_own_t *own,
         const video_views_map_t *map, video_views_own_tally_t *tally);
   void (*load_built)(video_views_own_t *own, fake_chain_t *chain,
         unsigned slot, int gen, bool nearest, bool image, bool xr);
   void (*load_failed)(fake_drv_t *d, video_views_own_t *own,
         fake_chain_t *chain, unsigned slot, int gen);
   unsigned (*imaged)(const video_views_layout_t *layout,
         const video_views_map_t *map, bool all_areas, unsigned dims,
         const video_views_picks_t *picks, fake_chain_t **chains,
         video_views_rect_t *rects);
   bool (*image_build)(fake_drv_t *d, video_views_own_t *own,
         video_views_chains_t *set, const video_views_map_t *map,
         unsigned wanted, bool xr);
   bool (*pick)(fake_drv_t *d, video_views_chains_t *set,
         const video_views_map_t *map, const video_views_layout_t *layout,
         bool game_stock, bool all_areas, unsigned dims,
         fake_chain_t **chains, video_views_rect_t *rects,
         video_views_picks_t *picks);
   void (*templates)(fake_drv_t *d, video_views_own_t *own,
         const video_views_map_t *map, video_views_own_tally_t *tally);
   bool (*template_built)(fake_drv_t *d, video_views_own_t *own,
         fake_chain_t *tpl, unsigned slot, int gen);
   bool (*finalize)(fake_drv_t *d, video_views_own_t *own,
         fake_chain_t *tpl, unsigned slot, int gen, bool drawable);
   void (*settle_templates)(fake_drv_t *d, video_views_own_t *own,
         video_views_chains_t *set, const video_views_map_t *map,
         unsigned wanted, unsigned placed, unsigned images_wanted,
         unsigned images_placed);
   void (*clear)(fake_drv_t *d, video_views_own_t *own,
         video_views_chains_t *set);
   bool at_draw;
   bool held;   /* VV_OWN_HELD bound */
} t_own_fns_t;

static fake_chain_t t_own_objs[8];

static fake_chain_t t_tpl_objs[2];

static void test_screen_defaults(void)
{
   video_screen_xr_t screens[RETRO_VIDEO_VIEWS_MAX + 1];
   unsigned i;
   memset(screens, 0, sizeof(screens));
   screens[RETRO_VIDEO_VIEWS_MAX].scale = 7.0f;
   video_views_xr_reset(screens, RETRO_VIDEO_VIEWS_MAX + 1);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      CHECK(screens[i].x == 0.0f && screens[i].y == 0.0f
            && screens[i].z == 0.0f);
      CHECK(screens[i].yaw == 0.0f && screens[i].pitch == 0.0f
            && screens[i].roll == 0.0f);
      CHECK(screens[i].scale == 1.0f && screens[i].visible);
   }
   CHECK(screens[RETRO_VIDEO_VIEWS_MAX].scale == 7.0f);
   screens[1].scale = 3.0f;
   video_views_xr_reset(screens, 1);
   CHECK(screens[1].scale == 3.0f);
   video_views_xr_reset(NULL, RETRO_VIDEO_VIEWS_MAX);
   video_views_xr_normalize(NULL);
}

static void test_screen_normalize(void)
{
   video_screen_xr_t s;
   float invalid[3];
   unsigned i;
   video_views_xr_reset(&s, 1);
   s.x = -10.0f;
   s.y = 10.0f;
   s.z = 2.5f;
   s.yaw = -180.0f;
   s.pitch = 180.0f;
   s.roll = 45.0f;
   s.scale = 0.1f;
   s.visible = false;
   video_views_xr_normalize(&s);
   CHECK(s.x == -10.0f && s.y == 10.0f && s.z == 2.5f);
   CHECK(s.yaw == -180.0f && s.pitch == 180.0f && s.roll == 45.0f);
   CHECK(s.scale == 0.1f && !s.visible);
   s.x = -11.0f;
   s.y = 11.0f;
   s.z = -11.0f;
   s.yaw = -181.0f;
   s.pitch = 181.0f;
   s.roll = -181.0f;
   s.scale = 11.0f;
   video_views_xr_normalize(&s);
   CHECK(s.x == -10.0f && s.y == 10.0f && s.z == -10.0f);
   CHECK(s.yaw == -180.0f && s.pitch == 180.0f && s.roll == -180.0f);
   CHECK(s.scale == 10.0f);
   s.scale = 0.0f;
   video_views_xr_normalize(&s);
   CHECK(s.scale == 0.1f);
   invalid[0] = (float)HUGE_VAL;
   invalid[1] = -(float)HUGE_VAL;
   invalid[2] = (float)sqrt(-1.0);
   for (i = 0; i < 3; i++)
   {
      s.x = s.y = s.z = invalid[i];
      s.yaw = s.pitch = s.roll = s.scale = invalid[i];
      video_views_xr_normalize(&s);
      CHECK(s.x == 0.0f && s.y == 0.0f && s.z == 0.0f);
      CHECK(s.yaw == 0.0f && s.pitch == 0.0f && s.roll == 0.0f);
      CHECK(s.scale == 1.0f && !s.visible);
   }
}

static struct retro_video_view mkview(unsigned x, unsigned y,
      unsigned w, unsigned h, unsigned screen, unsigned eye)
{
   struct retro_video_view v;
   v.x            = x;
   v.y            = y;
   v.width        = w;
   v.height       = h;
   v.screen       = screen;
   v.eye          = eye;
   v.aspect_ratio = 0.0f;
   return v;
}

/* 3DS packing: both top eyes side by side, bottom centred below.
 * Frame 800x480. */
static void map_3ds(video_views_map_t *map)
{
   struct retro_video_view v[3];
   v[0] = mkview(  0,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(400,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[2] = mkview(240, 240, 320, 240, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, 3, map);
}

/* DS packing: two 256x192 screens stacked. Frame 256x384. */
static void map_ds(video_views_map_t *map)
{
   struct retro_video_view v[2];
   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, 2, map);
}

/* Virtual Boy packing: one screen, eyes side by side. Frame 768x224. */
static void map_vb(video_views_map_t *map)
{
   struct retro_video_view v[2];
   v[0] = mkview(  0, 0, 384, 224, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(384, 0, 384, 224, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   video_views_validate(v, 2, map);
}

static void t_dsi(struct retro_video_views *in)
{
   t_dsi_views[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   t_dsi_views[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   memset(t_dsi_screens, 0, sizeof(t_dsi_screens));
   t_dsi_screens[0].name    = "Top";
   t_dsi_screens[1].name    = "Bottom";
   t_dsi_screens[2].name    = "VMU";
   t_dsi_screens[2].image   = &t_dsi_image;
   t_dsi_image.data         = t_dsi_pixels;
   t_dsi_image.width        = 48;
   t_dsi_image.height       = 32;
   t_dsi_image.pitch        = 48 * sizeof(uint32_t);
   t_dsi_image.format       = RETRO_PIXEL_FORMAT_XRGB8888;
   t_dsi_image.aspect_ratio = 0.0f;
   t_dsi_image.serial       = 1;
   memset(in, 0, sizeof(*in));
   in->views       = t_dsi_views;
   in->num_views   = 2;
   in->flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in->screens     = t_dsi_screens;
   in->num_screens = 3;
}

static void map_dsi(video_views_map_t *map)
{
   struct retro_video_views in;
   t_dsi(&in);
   video_views_validate_map(&in, map, NULL);
}

static void t_dsl(struct retro_video_views *in)
{
   t_dsi(in);
   memset(t_dsl_screens, 0, sizeof(t_dsl_screens));
   memcpy(t_dsl_screens, t_dsi_screens, sizeof(t_dsi_screens));
   t_dsl_image            = t_dsi_image;
   t_dsl_screens[3].name  = "Gel";
   t_dsl_screens[3].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[3].base  = 0;
   t_dsl_screens[3].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   t_dsl_screens[3].z     = 1;
   t_dsl_screens[3].image = &t_dsl_image;
   in->screens     = t_dsl_screens;
   in->num_screens = 4;
}

/* dsi with Bottom left out and the VMU an inset a quarter of Top's
 * height in its bottom right. */
static void map_dsi_inset(video_views_map_t *map)
{
   map_dsi(map);
   map->left_out   = 0x2;
   map->over       = 0x4;
   map->base       = 0;
   map->anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 8;
   map->size[2]    = 0.25f;
   map->opacity[2] = 255;
}

/* dsi with Top a stereo pair and Bottom left out, so the image's
 * screen 2 is also a view's index: Bottom's. */
static bool map_dsi_index(video_views_map_t *map)
{
   struct retro_video_views in;
   t_dsi(&in);
   t_dsi_views[0] = mkview(  0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   t_dsi_views[1] = mkview(256,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   t_dsi_views[2] = mkview(  0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   in.num_views   = 3;
   if (!video_views_validate_map(&in, map, NULL))
      return false;
   map->left_out = 0x2;
   return true;
}

static void map_ds_inset(video_views_map_t *map);
static void map_three(video_views_map_t *map);

/* n screens of w x h side by side. Frame (n * w) x h. */
static void map_row(video_views_map_t *map, unsigned n, unsigned w,
      unsigned h)
{
   unsigned i;
   struct retro_video_view v[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < n; i++)
      v[i] = mkview(i * w, 0, w, h, i, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, n, map);
}

static void test_validate(void)
{
   video_views_map_t map;
   struct retro_video_view v[RETRO_VIDEO_VIEWS_MAX + 1];
   unsigned i;

   CHECK(video_views_validate(NULL, 0, &map));
   CHECK(map.num_views == 0);

   v[0] = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(v, 1, &map));
   CHECK(map.num_views == 1 && map.num_screens == 1);

   map_3ds(&map);
   CHECK(map.num_views == 3 && map.num_screens == 2);

   /* Zero size. */
   v[0] = mkview(0, 0, 0, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(!video_views_validate(v, 1, &map));
   /* Unknown eye. */
   v[0] = mkview(0, 0, 256, 192, 0, 3);
   CHECK(!video_views_validate(v, 1, &map));
   /* Gap in screen numbers. */
   v[0] = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 0, 256, 192, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(!video_views_validate(v, 2, &map));
   /* A mono view and an eye on one screen. */
   v[1] = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   CHECK(!video_views_validate(v, 2, &map));
   /* A left eye alone. */
   v[0] = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   CHECK(!video_views_validate(v, 1, &map));
   /* Eyes of different sizes. */
   v[1] = mkview(256, 0, 255, 192, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   CHECK(!video_views_validate(v, 2, &map));
   /* Too many views. */
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX + 1; i++)
      v[i] = mkview(0, 0, 1, 1, i, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(!video_views_validate(v, RETRO_VIDEO_VIEWS_MAX + 1, &map));
   CHECK(video_views_validate(v, RETRO_VIDEO_VIEWS_MAX, &map));
   /* Overflowing rectangle. */
   v[0] = mkview(UINT_MAX, 0, 2, 1, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(!video_views_validate(v, 1, &map));
   /* Absurd aspect ratio; zero is fine. */
   v[0] = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[0].aspect_ratio = 1000.0f;
   CHECK(!video_views_validate(v, 1, &map));
   v[0].aspect_ratio = 0.0f;
   CHECK(video_views_validate(v, 1, &map));
}

static int view_is(const struct retro_video_view *v, unsigned x,
      unsigned y, unsigned w, unsigned h, unsigned screen)
{
   return v->x == x && v->y == y && v->width == w && v->height == h
      && v->screen == screen && v->eye == RETRO_VIDEO_VIEW_EYE_NONE;
}

/* Split Frame Into Screens: a frame cut in two, a gap left out */
static void test_split(void)
{
   video_views_map_t map;

   map.num_views = 5;
   CHECK(!video_views_split(VIDEO_SPLIT_SCREENS_OFF, 0,
            VIDEO_SCALE_PACK(256, 384), 0.0f, &map));
   CHECK(map.num_views == 0);
   CHECK(!video_views_split(VIDEO_SPLIT_SCREENS_LAST, 0,
            VIDEO_SCALE_PACK(256, 384), 0.0f, &map));

   /* DS stacking, no gap: two 256x192 screens */
   CHECK(video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 0,
            VIDEO_SCALE_PACK(256, 384), 0.0f, &map));
   CHECK(map.num_views == 2 && map.num_screens == 2);
   CHECK(view_is(&map.views[0], 0,   0, 256, 192, 0));
   CHECK(view_is(&map.views[1], 0, 192, 256, 192, 1));
   CHECK(map.views[0].aspect_ratio == 0.0f);
   CHECK(video_views_fit_frame(&map, VIDEO_SCALE_PACK(256, 384)));

   /* a gap: neither screen shows it */
   CHECK(video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 16,
            VIDEO_SCALE_PACK(256, 400), 0.0f, &map));
   CHECK(view_is(&map.views[0], 0,   0, 256, 192, 0));
   CHECK(view_is(&map.views[1], 0, 208, 256, 192, 1));
   /* an odd row left over goes below */
   CHECK(video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 0,
            VIDEO_SCALE_PACK(256, 385), 0.0f, &map));
   CHECK(view_is(&map.views[1], 0, 192, 256, 192, 1));
   CHECK(video_views_fit_frame(&map, VIDEO_SCALE_PACK(256, 385)));

   /* side by side */
   CHECK(video_views_split(VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE, 2,
            VIDEO_SCALE_PACK(514, 192), 0.0f, &map));
   CHECK(view_is(&map.views[0],   0, 0, 256, 192, 0));
   CHECK(view_is(&map.views[1], 258, 0, 256, 192, 1));

   /* a pixel aspect ratio: each screen's display aspect from it */
   CHECK(video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 0,
            VIDEO_SCALE_PACK(256, 384), 1.5f, &map));
   CHECK(map.views[0].aspect_ratio == 1.5f * 256.0f / 192.0f
      && map.views[1].aspect_ratio == map.views[0].aspect_ratio);

   /* nothing left for a screen */
   CHECK(!video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 384,
            VIDEO_SCALE_PACK(256, 384), 0.0f, &map));
   CHECK(map.num_views == 0);
   CHECK(!video_views_split(VIDEO_SPLIT_SCREENS_STACKED, 1,
            VIDEO_SCALE_PACK(256, 2), 0.0f, &map));
   CHECK(!video_views_split(VIDEO_SPLIT_SCREENS_SIDE_BY_SIDE, 0,
            0, 0.0f, &map));
}

static void test_frame_helpers(void)
{
   video_views_map_t map, out;
   struct retro_video_view v[2];

   map_3ds(&map);
   CHECK(video_views_fit_frame(&map, VIDEO_SCALE_PACK(800, 480)));
   CHECK(!video_views_fit_frame(&map, VIDEO_SCALE_PACK(799, 480)));
   CHECK(!video_views_fit_frame(&map, VIDEO_SCALE_PACK(800, 479)));

   /* A 2x filter doubles every rectangle. */
   v[0] = mkview(100, 0, 100, 50, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, 1, &map);
   video_views_scale(&map, VIDEO_SCALE_PACK(200, 50),
         VIDEO_SCALE_PACK(400, 100));
   CHECK(map.views[0].x == 200 && map.views[0].width  == 200);
   CHECK(map.views[0].y == 0   && map.views[0].height == 100);

   /* An NTSC-style 512 -> 602 stretch keeps the eyes the same size. */
   v[0] = mkview(  0, 0, 256, 224, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(256, 0, 256, 224, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   video_views_validate(v, 2, &map);
   video_views_scale(&map, VIDEO_SCALE_PACK(512, 224),
         VIDEO_SCALE_PACK(602, 224));
   CHECK(map.views[0].width == map.views[1].width);
   CHECK(map.views[0].width == 301 && map.views[1].x == 301);
   CHECK(video_views_fit_frame(&map, VIDEO_SCALE_PACK(602, 224)));
   /* ... and keeps each view's display aspect. */
   CHECK(fabs(video_views_aspect(&map.views[0]) - 256.0 / 224.0) < 1e-5);
   CHECK(fabs(video_views_aspect(&map.views[1]) - 256.0 / 224.0) < 1e-5);

   /* A view's own aspect ratio wins over its shape; zero or below doesn't. */
   v[0] = mkview(0, 0, 400, 200, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_aspect(&v[0]) == 2.0);
   v[0].aspect_ratio = 1.5f;
   CHECK(video_views_aspect(&v[0]) == 1.5);
   v[0].aspect_ratio = -1.0f;
   CHECK(video_views_aspect(&v[0]) == 2.0);

   map_3ds(&map);
   CHECK(video_views_find(&map, 0, RETRO_VIDEO_VIEW_EYE_LEFT)  == 0);
   CHECK(video_views_find(&map, 0, RETRO_VIDEO_VIEW_EYE_RIGHT) == 1);
   CHECK(video_views_find(&map, 0, RETRO_VIDEO_VIEW_EYE_NONE)  == 0);
   CHECK(video_views_find(&map, 1, RETRO_VIDEO_VIEW_EYE_LEFT)  == 2);
   CHECK(video_views_find(&map, 1, RETRO_VIDEO_VIEW_EYE_RIGHT) == 2);
   CHECK(video_views_find(&map, 2, RETRO_VIDEO_VIEW_EYE_LEFT)  == -1);

   /* Snapshot: copied and scaled when it fits, empty when not. */
   map_3ds(&map);
   CHECK(video_views_snapshot(&map, VIDEO_SCALE_PACK(800, 480),
            VIDEO_SCALE_PACK(1600, 960), &out));
   CHECK(out.num_views == 3 && out.views[2].x == 480 && out.views[2].width == 640);
   CHECK(!video_views_snapshot(&map, VIDEO_SCALE_PACK(640, 480),
            VIDEO_SCALE_PACK(640, 480), &out));
   CHECK(out.num_views == 0);
   map.num_views = 0;
   CHECK(!video_views_snapshot(&map, VIDEO_SCALE_PACK(800, 480),
            VIDEO_SCALE_PACK(800, 480), &out));
}

/* Scaling the views leaves an image's size and aspect alone. */
static void test_snapshot_image(void)
{
   video_views_map_t map, out;

   map_dsi(&map);
   CHECK(video_views_snapshot(&map, VIDEO_SCALE_PACK(256, 384),
            VIDEO_SCALE_PACK(512, 768), &out));
   CHECK(out.views[1].y == 384 && out.views[1].width == 512);
   CHECK(out.image == 0x4);
   CHECK(out.image_dims[2] == VIDEO_SCALE_PACK(48, 32));
   CHECK(out.image_aspect[2] == 1.5f);
}

static void params_init(video_views_layout_params_t *p,
      const video_views_map_t *map, unsigned w, unsigned h)
{
   memset(p, 0, sizeof(*p));
   p->map  = map;
   p->dims = VIDEO_SCALE_PACK(w, h);
}

static int rect_is(const video_views_rect_t *r, int x, int y,
      unsigned w, unsigned h)
{
   if (     r->pos  == VIDEO_POS_PACK(x, y)
         && r->dims == VIDEO_SCALE_PACK(w, h))
      return 1;
   printf("    got (%d,%d %ux%u), want (%d,%d %ux%u)\n",
         VIDEO_POS_X(r->pos), VIDEO_POS_Y(r->pos),
         VIDEO_SCALE_W(r->dims), VIDEO_SCALE_H(r->dims), x, y, w, h);
   return 0;
}

/* @map side by side in 1600x960. The DS map's screens land at (0,180)
 * and (800,180), each 800x600. */
static void t_side_layout(const video_views_map_t *map, unsigned mode,
      video_views_layout_t *l)
{
   video_views_layout_params_t p;
   params_init(&p, map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.stereo_mode   = mode;
   video_views_layout(&p, l);
}

static int t_dst_same(const video_views_placement_t *a,
      const video_views_placement_t *b)
{
   return a->dst.pos == b->dst.pos && a->dst.dims == b->dst.dims;
}

static void test_layout_screens(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   /* DS stacked in 1024x768: scale 2, centred. */
   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   video_views_layout(&p, &l);
   CHECK(l.num_areas == 1 && l.num_placements == 2 && !l.offscreen);
   CHECK(l.canvas_dims == VIDEO_SCALE_PACK(1024, 768));
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 256,   0, 512, 384));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 256, 384, 512, 384));
   CHECK(!l.ui_per_eye && l.ui_dims == VIDEO_SCALE_PACK(1024, 768));

   /* DS side by side. */
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst,   0, 192, 512, 384));
   CHECK(rect_is(&l.placements[1].dst, 512, 192, 512, 384));

   /* Non-integer fit, and rounding that leaves no seam. */
   p.screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   p.dims          = VIDEO_SCALE_PACK(1100, 800);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 283,   0, 534, 400));
   CHECK(rect_is(&l.placements[1].dst, 283, 400, 534, 400));

   /* Integer scaling floors the factor to 2. */
   p.scale_integer = true;
   map.integer     = 0x3;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 294,  16, 512, 384));
   CHECK(rect_is(&l.placements[1].dst, 294, 400, 512, 384));

   /* Rotated 90 degrees: each screen is 192x256 on screen. */
   p.scale_integer = false;
   map.integer     = 0;
   p.dims          = VIDEO_SCALE_PACK(1024, 768);
   p.rotation      = 1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 368,   0, 288, 384));
   CHECK(rect_is(&l.placements[1].dst, 368, 384, 288, 384));

   /* The view's own aspect ratio. */
   map_ds(&map);
   map.views[0].aspect_ratio = 2.0f;
   map.num_views   = 1;
   map.num_screens = 1;
   params_init(&p, &map, 800, 800);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 0, 200, 800, 400));

   /* An empty map places nothing. */
   map.num_views = 0;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 0);
}

/* n screens of w[i] x h[i] side by side. */
static void map_sizes(video_views_map_t *map, unsigned n,
      const unsigned *w, const unsigned *h)
{
   unsigned i;
   unsigned x = 0;
   struct retro_video_view v[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < n; i++)
   {
      v[i] = mkview(x, 0, w[i], h[i], i, RETRO_VIDEO_VIEW_EYE_NONE);
      x   += w[i];
   }
   video_views_validate(v, n, map);
}

/* Lays p out as Auto into l: whether that is what layout gives. */
static int auto_is(video_views_layout_params_t *p, video_views_layout_t *l,
      unsigned layout)
{
   unsigned i;
   video_views_layout_t ref;
   p->screen_layout = layout;
   video_views_layout(p, &ref);
   p->screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(p, l);
   if (l->num_placements != ref.num_placements)
      return 0;
   for (i = 0; i < ref.num_placements; i++)
      if (     l->placements[i].view     != ref.placements[i].view
            || l->placements[i].dst.pos  != ref.placements[i].dst.pos
            || l->placements[i].dst.dims != ref.placements[i].dst.dims)
         return 0;
   return 1;
}

static void test_layout_auto(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   uint32_t pos;
   unsigned f = VIDEO_SCALE_PACK(720, 160);
   static const unsigned tall_w[2]  = { 400, 320 };
   static const unsigned tall_h[2]  = { 240, 480 };
   static const unsigned mixed_w[3] = { 400, 320, 320 };
   static const unsigned mixed_h[3] = { 240, 240, 240 };
   static const unsigned short_w[3] = { 400, 400, 400 };
   static const unsigned short_h[3] = { 240, 120, 120 };
   static const unsigned wide_w[4]  = { 400, 200, 200, 200 };
   static const unsigned wide_h[4]  = { 240, 240, 240, 240 };

   /* Two GBAs: a row. */
   map_row(&map, 2, 240, 160);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 220, 960, 640));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960, 220, 960, 640));

   /* Three: two rows, the third centred under the first two. */
   map_row(&map, 3, 240, 160);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 150,   0, 810, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 810, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 555, 540, 810, 540));

   /* The empty cell beside the third is off every screen. */
   CHECK(video_views_map_point(&l, &map, f, 300, 810, true, &pos));
   CHECK(VIDEO_POS_X(pos) == -0x8000 && VIDEO_POS_Y(pos) == -0x8000);
   /* The third screen's middle: the last third of the packed frame. */
   CHECK(video_views_map_point(&l, &map, f, 960, 810, true, &pos));
   CHECK(VIDEO_POS_X(pos) > 0x7fff / 3 && VIDEO_POS_X(pos) < 0x7fff);

   /* Four: two by two. */
   map_row(&map, 4, 240, 160);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 150,   0, 810, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 810, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 150, 540, 810, 540));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 810, 540));

   /* Five: three, then two centred under them. */
   map_row(&map, 5, 240, 160);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 5);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,    0, 113, 640, 427));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst,  640, 113, 640, 427));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 1280, 113, 640, 427));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst,  320, 540, 640, 427));
   CHECK(l.placements[4].view == 4 && rect_is(&l.placements[4].dst,  960, 540, 640, 427));

   /* Four DS screens. */
   map_row(&map, 4, 256, 192);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240,   0, 720, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 720, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 240, 540, 720, 540));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 720, 540));

   /* A lone DS: its two screens in a row. */
   map_ds(&map);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 180, 960, 720));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960, 180, 960, 720));

   /* Two rows and a column fit the same size, and two rows leave a cell
    * empty: the column. */
   map_row(&map, 3, 240, 160);
   params_init(&p, &map, 960, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240,   0, 480, 320));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 240, 320, 480, 320));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 240, 640, 480, 320));

   /* 3DS: screens of different sizes in one row sit as Horizontal has
    * them. */
   map_3ds(&map);
   params_init(&p, &map, 1600, 960);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 213, 889, 534));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 889, 213, 711, 534));

   params_init(&p, &map, 1920, 1080);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,    0, 220, 1067, 640));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 1067, 220,  853, 640));

   params_init(&p, &map, 1280, 800);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 187, 711, 426));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 711, 187, 569, 426));

   /* Different sizes in one column sit as Vertical has them. */
   map_sizes(&map, 2, tall_w, tall_h);
   params_init(&p, &map, 800, 1440);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_VERTICAL));
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,  0,   0, 800, 480));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 80, 480, 640, 960));

   /* Different sizes in two rows: each cell is the largest screen's, a
    * smaller screen centred in its own. */
   map_sizes(&map, 3, mixed_w, mixed_h);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   60,   0, 900, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 1050,   0, 720, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst,  600, 540, 720, 540));

   /* A column fits the same size as a grid with an empty cell: the
    * column. */
   map_sizes(&map, 3, short_w, short_h);
   params_init(&p, &map, 1600, 960);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_VERTICAL));
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 400,   0, 800, 480));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 400, 480, 800, 240));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 400, 720, 800, 240));

   /* A row fits the same size as a full grid: the row. */
   map_sizes(&map, 4, wide_w, wide_h);
   params_init(&p, &map, 2000, 960);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,    0, 240, 800, 480));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst,  800, 240, 400, 480));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 1200, 240, 400, 480));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 1600, 240, 400, 480));

   /* Integer scaling: the floored factor picks the grid and places it. */
   map_row(&map, 3, 240, 160);
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   p.scale_integer = true;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240,  60, 720, 480));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,  60, 720, 480));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 600, 540, 720, 480));

   /* A screen in its own window: the rest regrid. */
   p.scale_integer   = false;
   p.exclude_screens = 1u << 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 220, 960, 640));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 960, 220, 960, 640));

   /* A float aspect ratio still ties: a row and a column fit the same
    * size, so the row. */
   map_ds(&map);
   map.views[0].aspect_ratio = 4.0f / 3.0f;
   map.views[1].aspect_ratio = 4.0f / 3.0f;
   params_init(&p, &map, 1024, 768);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 192, 512, 384));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 512, 192, 512, 384));
}

/* The same views in the same places with the same flags, whatever lies
 * past the count; a blank screen, one left out or another size is
 * another layout. */
static void test_layout_same(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t a, b;

   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   video_views_layout(&p, &a);
   video_views_layout(&p, &b);
   b.placements[2].flags = VIDEO_VIEWS_PLACEMENT_BLANK;
   CHECK(video_views_layout_same(&a, &b));
   map.blank = 1u << 1;
   video_views_layout(&p, &b);
   CHECK(!video_views_layout_same(&a, &b));
   map.blank    = 0;
   map.left_out = 1u << 1;
   video_views_layout(&p, &b);
   CHECK(!video_views_layout_same(&a, &b));
   map.left_out = 0;
   p.dims       = VIDEO_SCALE_PACK(1100, 800);
   video_views_layout(&p, &b);
   CHECK(!video_views_layout_same(&a, &b));
   video_views_layout(&p, &a);
   b = a;
   b.turn = 1;
   CHECK(!video_views_layout_same(&a, &b));
   b.turn = a.turn;
   b.has_stacks = true;
   CHECK(!video_views_layout_same(&a, &b));
}

static void test_layout_stereo(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_3ds(&map);

   /* 2D shows the left eye and the bottom screen. */
   params_init(&p, &map, 800, 960);
   video_views_layout(&p, &l);
   CHECK(l.num_areas == 1 && l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,  0,   0, 800, 480));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 80, 480, 640, 480));

   /* Full side by side: each half laid out at its own shape. */
   params_init(&p, &map, 1600, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(l.num_areas == 2 && l.num_placements == 4);
   CHECK(rect_is(&l.areas[0],   0, 0, 800, 960));
   CHECK(rect_is(&l.areas[1], 800, 0, 800, 960));
   CHECK(l.placements[0].area == 0 && l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0,   0, 800, 480));
   CHECK(l.placements[1].area == 0 && l.placements[1].view == 2 && rect_is(&l.placements[1].dst,  80, 480, 640, 480));
   CHECK(l.placements[2].area == 1 && l.placements[2].view == 1 && rect_is(&l.placements[2].dst, 800,   0, 800, 480));
   CHECK(l.placements[3].area == 1 && l.placements[3].view == 2 && rect_is(&l.placements[3].dst, 880, 480, 640, 480));
   CHECK(l.ui_per_eye && l.ui_dims == VIDEO_SCALE_PACK(800, 960));
   CHECK(video_views_ui_dims(&l, VIDEO_SCALE_PACK(1600, 960))
         == VIDEO_SCALE_PACK(800, 960));
   CHECK(video_views_ui_dims(NULL, VIDEO_SCALE_PACK(1600, 960))
         == VIDEO_SCALE_PACK(1600, 960));

   /* Swap Eyes exchanges the eyes, not the mono screen. */
   p.swap_eyes = true;
   video_views_layout(&p, &l);
   CHECK(l.placements[0].view == 1 && l.placements[2].view == 0);
   CHECK(l.placements[1].view == 2 && l.placements[3].view == 2);
   p.swap_eyes = false;

   /* Half side by side: laid out for the window, then squeezed. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst,  200,   0, 400, 480));
   CHECK(rect_is(&l.placements[1].dst,  240, 480, 320, 480));
   CHECK(rect_is(&l.placements[2].dst, 1000,   0, 400, 480));
   CHECK(rect_is(&l.placements[3].dst, 1040, 480, 320, 480));
   CHECK(l.ui_per_eye && l.ui_dims == VIDEO_SCALE_PACK(1600, 960));

   /* Top-bottom: squeezed vertically. */
   params_init(&p, &map, 800, 1920);
   p.stereo_mode = VIDEO_STEREO_MODE_TOP_BOTTOM;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.areas[0], 0,   0, 800, 960));
   CHECK(rect_is(&l.areas[1], 0, 960, 800, 960));
   CHECK(rect_is(&l.placements[0].dst,  0,  240, 800, 240));
   CHECK(rect_is(&l.placements[1].dst, 80,  480, 640, 240));
   CHECK(rect_is(&l.placements[2].dst,  0, 1200, 800, 240));
   CHECK(rect_is(&l.placements[3].dst, 80, 1440, 640, 240));

   /* Anaglyph: an offscreen canvas twice the window's width. */
   params_init(&p, &map, 800, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_ANAGLYPH;
   video_views_layout(&p, &l);
   CHECK(l.offscreen && l.canvas_dims == VIDEO_SCALE_PACK(1600, 960));
   CHECK(l.stereo_mode == VIDEO_STEREO_MODE_ANAGLYPH);
   CHECK(!l.ui_per_eye && l.ui_dims == VIDEO_SCALE_PACK(800, 960));
   /* Not the layout's UI size, so ignoring ui_per_eye fails here. */
   CHECK(video_views_ui_dims(&l, VIDEO_SCALE_PACK(640, 480))
         == VIDEO_SCALE_PACK(640, 480));
   CHECK(rect_is(&l.placements[0].dst,   0,   0, 800, 480));
   CHECK(rect_is(&l.placements[1].dst,  80, 480, 640, 480));
   CHECK(rect_is(&l.placements[2].dst, 800,   0, 800, 480));
   CHECK(rect_is(&l.placements[3].dst, 880, 480, 640, 480));
   p.stereo_mode = VIDEO_STEREO_MODE_INTERLACED;
   video_views_layout(&p, &l);
   CHECK(l.offscreen && VIDEO_SCALE_W(l.canvas_dims) == 1600);
}

static void test_layout_one_screen(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t custom;

   map_vb(&map);

   /* A 4:3 aspect setting overrides the view's own. */
   params_init(&p, &map, 1200, 900);
   p.single_aspect = 4.0f / 3.0f;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1 && rect_is(&l.placements[0].dst, 0, 0, 1200, 900));

   /* A custom viewport applies when the area is the whole window... */
   custom.pos  = VIDEO_POS_PACK(100, 50);
   custom.dims = VIDEO_SCALE_PACK(640, 480);
   params_init(&p, &map, 1024, 768);
   p.custom_vp = &custom;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 50, 640, 480));

   /* ...and is squeezed with it in half side by side... */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst,  50, 50, 320, 480));
   CHECK(rect_is(&l.placements[1].dst, 562, 50, 320, 480));

   /* ...but not in full side by side, where the area has its own shape. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(     VIDEO_POS_X(l.placements[0].dst.pos)    == 0
         && VIDEO_SCALE_W(l.placements[0].dst.dims) == 512);

   /* Custom viewports are one-screen only. */
   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   p.custom_vp = &custom;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 256, 0, 512, 384));

   /* Stretched, one screen fills its area, custom viewport or not... */
   map_vb(&map);
   params_init(&p, &map, 1000, 400);
   p.stretch   = true;
   p.custom_vp = &custom;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 0, 0, 1000, 400));
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst,   0, 0, 500, 400));
   CHECK(rect_is(&l.placements[1].dst, 500, 0, 500, 400));
   /* ...unless the scale is an integer one... */
   params_init(&p, &map, 1000, 400);
   p.scale_integer = true;
   map.integer     = 0x1;
   video_views_layout(&p, &l);
   custom = l.placements[0].dst;
   p.stretch = true;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, VIDEO_POS_X(custom.pos),
            VIDEO_POS_Y(custom.pos), VIDEO_SCALE_W(custom.dims),
            VIDEO_SCALE_H(custom.dims)));
   /* ...and several screens keep their shapes. */
   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   p.stretch = true;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 256, 0, 512, 384));
}

static void test_clip(void)
{
   video_views_rect_t r, out, custom;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   /* Inside, cut at the right and bottom edges, and outside. */
   r.pos  = VIDEO_POS_PACK(100, 50);
   r.dims = VIDEO_SCALE_PACK(200, 100);
   CHECK(video_views_clip(&r, VIDEO_SCALE_PACK(1000, 1000), &out));
   CHECK(rect_is(&out, 100, 50, 200, 100));
   CHECK(video_views_clip(&r, VIDEO_SCALE_PACK(250, 120), &out));
   CHECK(rect_is(&out, 100, 50, 150, 70));
   CHECK(!video_views_clip(&r, VIDEO_SCALE_PACK(100, 1000), &out));
   CHECK(!video_views_clip(&r, VIDEO_SCALE_PACK(1000, 50), &out));
   /* Cut at the left and top edges too; an empty rectangle is not
    * drawn. */
   VIDEO_POS_PUT_X(r.pos, -1);
   CHECK(video_views_clip(&r, VIDEO_SCALE_PACK(1000, 1000), &out));
   CHECK(rect_is(&out, 0, 50, 199, 100));
   r.pos = VIDEO_POS_PACK(0, -1);
   CHECK(video_views_clip(&r, VIDEO_SCALE_PACK(1000, 1000), &out));
   CHECK(rect_is(&out, 0, 0, 200, 99));
   r.pos = VIDEO_POS_PACK(-200, 0);
   CHECK(!video_views_clip(&r, VIDEO_SCALE_PACK(1000, 1000), &out));
   r.pos = VIDEO_POS_PACK(0, 0);
   VIDEO_SCALE_PUT_W(r.dims, 0);
   CHECK(!video_views_clip(&r, VIDEO_SCALE_PACK(1000, 1000), &out));

   /* 3DS anaglyph in 800x960: a canvas of both eyes side by side. */
   map_3ds(&map);
   params_init(&p, &map, 800, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_ANAGLYPH;
   video_views_layout(&p, &l);

   /* The mono bottom screen is placed in both eyes; the first sizes it. */
   CHECK(video_views_first_drawn(&l, 2, true,
            VIDEO_SCALE_PACK(1600, 960), &out));
   CHECK(rect_is(&out, 80, 480, 640, 480));
   /* The right eye's view is in the second area only. */
   CHECK(video_views_first_drawn(&l, 1, true,
            VIDEO_SCALE_PACK(1600, 960), &out));
   CHECK(rect_is(&out, 800, 0, 800, 480));
   CHECK(!video_views_first_drawn(&l, 1, false,
            VIDEO_SCALE_PACK(1600, 960), &out));
   CHECK(!video_views_first_drawn(&l, 3, true,
            VIDEO_SCALE_PACK(1600, 960), &out));
   /* A target shrunk since the layout: whole while part of it shows,
    * or not drawn. */
   CHECK(video_views_first_drawn(&l, 0, true,
            VIDEO_SCALE_PACK(700, 300), &out));
   CHECK(rect_is(&out, 0, 0, 800, 480));
   CHECK(video_views_visible(&l, &l.placements[0],
            VIDEO_SCALE_PACK(700, 300), &out));
   CHECK(rect_is(&out, 0, 0, 700, 300));
   CHECK(!video_views_first_drawn(&l, 2, true,
            VIDEO_SCALE_PACK(1600, 400), &out));
   /* The first placement off the target, the second on it. */
   VIDEO_POS_PUT_X(l.placements[1].dst.pos, 1600);
   CHECK(video_views_first_drawn(&l, 2, true,
            VIDEO_SCALE_PACK(1600, 960), &out));
   CHECK(rect_is(&out, 880, 480, 640, 480));

   /* A custom viewport larger than the window keeps its size and is cut
    * at the window... */
   map_vb(&map);
   custom.pos  = VIDEO_POS_PACK(-100, -50);
   custom.dims = VIDEO_SCALE_PACK(2000, 1500);
   params_init(&p, &map, 1024, 768);
   p.custom_vp = &custom;
   video_views_layout(&p, &l);
   CHECK(video_views_first_drawn(&l, 0, true,
            VIDEO_SCALE_PACK(1024, 768), &out));
   CHECK(rect_is(&out, -100, -50, 2000, 1500));
   CHECK(video_views_visible(&l, &l.placements[0],
            VIDEO_SCALE_PACK(1024, 768), &out));
   CHECK(rect_is(&out, 0, 0, 1024, 768));
   /* ...and in side by side at each eye's half. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(video_views_visible(&l, &l.placements[0],
            VIDEO_SCALE_PACK(1024, 768), &out));
   CHECK(rect_is(&out, 0, 0, 512, 768));
   CHECK(video_views_visible(&l, &l.placements[1],
            VIDEO_SCALE_PACK(1024, 768), &out));
   CHECK(rect_is(&out, 512, 0, 512, 768));
}

static void test_map_point(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   uint32_t pos;

   /* DS stacked in 1024x768: screens at (256,0) and (256,384), 512x384. */
   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   video_views_layout(&p, &l);

   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 256, 0, true, &pos));
   CHECK(VIDEO_POS_X(pos) == -0x7fff && VIDEO_POS_Y(pos) == -0x7fff);

   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 767, 767, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 0x7fff && VIDEO_POS_Y(pos) == 0x7fff);

   /* Middle of the bottom screen: packed pixel (128, 288). */
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 512, 576, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == 16511);

   /* Beside both screens. */
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 100, 100, true, &pos));
   CHECK(VIDEO_POS_X(pos) == -0x8000 && VIDEO_POS_Y(pos) == -0x8000);
   /* Confined: clamps into the nearest screen, packed pixel (0, 50). */
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 100, 100, false, &pos));
   CHECK(VIDEO_POS_X(pos) == -0x7fff && VIDEO_POS_Y(pos) == -24213);

   /* Hybrid, the middle of either copy of the top screen: packed pixel
    * (128, 96). */
   params_init(&p, &map, 1536, 768);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_HYBRID;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 512, 384, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == -16342);
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(256, 384), 1280, 192, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == -16342);

   /* 3DS, full side by side: a tap on the right eye maps to the left eye's
    * rectangle, packed pixel (200, 120). */
   map_3ds(&map);
   params_init(&p, &map, 1600, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(800, 480), 1200, 240, true, &pos));
   CHECK(VIDEO_POS_X(pos) == -16364 && VIDEO_POS_Y(pos) == -16351);
   /* The bottom screen in the left half: packed pixel (400, 360). */
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(800, 480), 400, 720, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 40 && VIDEO_POS_Y(pos) == 16485);

   /* Anaglyph: the window is the left half of the canvas. */
   params_init(&p, &map, 800, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_ANAGLYPH;
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &map, VIDEO_SCALE_PACK(800, 480), 400, 240, true, &pos));
   CHECK(VIDEO_POS_X(pos) == -16364 && VIDEO_POS_Y(pos) == -16351);

   /* Nothing to map. */
   map.num_views = 0;
   video_views_layout(&p, &l);
   CHECK(!video_views_map_point(&l, &map, VIDEO_SCALE_PACK(800, 480), 400, 240, true, &pos));
}

/* A pixel position as a frame-normalised pointer reads it. */
static int16_t norm_px(unsigned px, unsigned size)
{
   return (int16_t)((int)((px * 65534L) / size) - 32767);
}

static void test_session_cells(void)
{
   unsigned f;
   unsigned o[4];

   /* Two GBAs side by side. */
   video_views_session_cells(2, VIDEO_SCALE_PACK(240, 160), &f, o);
   CHECK(f == VIDEO_SCALE_PACK(482, 160) && o[0] == 0
         && o[1] == VIDEO_POS_PACK(242, 0));
   /* Three GBAs two by two. */
   video_views_session_cells(3, VIDEO_SCALE_PACK(240, 160), &f, o);
   CHECK(f == VIDEO_SCALE_PACK(482, 322) && o[2] == VIDEO_POS_PACK(0, 162));
   /* Four GBAs two by two. */
   video_views_session_cells(4, VIDEO_SCALE_PACK(240, 160), &f, o);
   CHECK(o[3] == VIDEO_POS_PACK(242, 162));
   /* Two DSes side by side. */
   video_views_session_cells(2, VIDEO_SCALE_PACK(256, 384), &f, o);
   CHECK(f == VIDEO_SCALE_PACK(514, 384) && o[1] == VIDEO_POS_PACK(258, 0));
   /* frontend_overhead's harness core. */
   video_views_session_cells(3, VIDEO_SCALE_PACK(320, 240), &f, o);
   CHECK(f == VIDEO_SCALE_PACK(642, 482) && o[1] == VIDEO_POS_PACK(322, 0)
         && o[2] == VIDEO_POS_PACK(0, 242));
}

static void test_session_merge(void)
{
   video_views_map_t maps[4];
   video_views_map_t out;
   float aspects[4];
   unsigned dims[4];
   unsigned o[4];
   unsigned f;
   unsigned i;

   /* Two GBAs without maps: each shows its whole frame. */
   memset(maps, 0, sizeof(maps));
   dims[0] = dims[1] = VIDEO_SCALE_PACK(240, 160);
   video_views_session_cells(2, dims[0], &f, o);
   CHECK(video_views_merge(&out, maps, dims, NULL, o, 2));
   CHECK(out.num_views == 2 && out.num_screens == 2 && out.num_units == 2);
   CHECK(view_is(&out.views[0], 0, 0, 240, 160, 0) && out.unit[0] == 0);
   CHECK(view_is(&out.views[1], 242, 0, 240, 160, 1) && out.unit[1] == 1);
   CHECK(out.views[0].aspect_ratio == 0.0f
         && out.views[1].aspect_ratio == 0.0f);

   /* Two 4:3 consoles at 256x224 keep the core's aspect, not 8:7; one
    * without an aspect, or past validate's range, keeps the view's. */
   aspects[0] = aspects[1] = 4.0f / 3.0f;
   aspects[2] = 0.0f;
   aspects[3] = 1000.0f;
   dims[0] = dims[1] = dims[2] = dims[3] = VIDEO_SCALE_PACK(256, 224);
   video_views_session_cells(4, dims[0], &f, o);
   CHECK(video_views_merge(&out, maps, dims, aspects, o, 4));
   CHECK(view_is(&out.views[1], 258, 0, 256, 224, 1));
   CHECK(   out.views[0].aspect_ratio > 1.333f
         && out.views[0].aspect_ratio < 1.334f
         && out.views[1].aspect_ratio == out.views[0].aspect_ratio);
   CHECK(   out.views[2].aspect_ratio == 0.0f
         && out.views[3].aspect_ratio == 0.0f);

   /* Two DSes, screens console-major. */
   for (i = 0; i < 4; i++)
   {
      map_ds(&maps[i]);
      dims[i] = VIDEO_SCALE_PACK(256, 384);
   }
   video_views_session_cells(2, dims[0], &f, o);
   CHECK(video_views_merge(&out, maps, dims, NULL, o, 2));
   CHECK(out.num_views == 4 && out.num_screens == 4 && out.num_units == 2);
   CHECK(view_is(&out.views[0],   0,   0, 256, 192, 0) && out.unit[0] == 0);
   CHECK(view_is(&out.views[1],   0, 192, 256, 192, 1) && out.unit[1] == 0);
   CHECK(view_is(&out.views[2], 258,   0, 256, 192, 2) && out.unit[2] == 1);
   CHECK(view_is(&out.views[3], 258, 192, 256, 192, 3) && out.unit[3] == 1);

   /* Four DSes: eight views, the limit. */
   video_views_session_cells(4, dims[0], &f, o);
   CHECK(video_views_merge(&out, maps, dims, NULL, o, 4));
   CHECK(out.num_views == 8 && out.num_screens == 8 && out.num_units == 4);
   CHECK(view_is(&out.views[7], 774, 192, 256, 192, 7) && out.unit[7] == 3);

   /* Three rows of three screens: a ninth screen. */
   for (i = 0; i < 3; i++)
   {
      map_row(&maps[i], 3, 240, 160);
      dims[i] = VIDEO_SCALE_PACK(720, 160);
   }
   video_views_session_cells(3, dims[0], &f, o);
   CHECK(!video_views_merge(&out, maps, dims, NULL, o, 3));
   CHECK(out.num_views == 0 && out.num_screens == 0 && out.num_units == 0);
}

static void test_session_point(void)
{
   video_views_map_t maps[2];
   video_views_map_t map;
   unsigned dims[2];
   unsigned o[2];
   unsigned f;
   int16_t x, y;

   memset(maps, 0, sizeof(maps));
   dims[0] = dims[1] = VIDEO_SCALE_PACK(240, 160);
   video_views_session_cells(2, dims[0], &f, o);
   video_views_merge(&map, maps, dims, NULL, o, 2);
   CHECK(f == VIDEO_SCALE_PACK(482, 160));

   /* The middle of console 2's screen is the middle of its frame. */
   x = norm_px(362, 482);
   y = norm_px(80, 160);
   CHECK(video_views_unit_point(&map, 1, o[1], dims[1], f, &x, &y));
   CHECK(x >= -1 && x <= 1 && y >= -1 && y <= 1);
   x = norm_px(362, 482);
   y = norm_px(80, 160);
   CHECK(!video_views_unit_point(&map, 0, o[0], dims[0], f, &x, &y));
   CHECK(x == norm_px(362, 482) && y == norm_px(80, 160));

   /* The gap between the cells is neither console's. */
   x = norm_px(241, 482);
   CHECK(!video_views_unit_point(&map, 0, o[0], dims[0], f, &x, &y));
   CHECK(!video_views_unit_point(&map, 1, o[1], dims[1], f, &x, &y));

   x = norm_px(120, 482);
   CHECK(video_views_unit_point(&map, 0, o[0], dims[0], f, &x, &y));
   CHECK(x >= -1 && x <= 1);
}

/* A session's consoles are the grid's units; the layout arranges each
 * console's screens in its own. */
static void test_layout_session(void)
{
   video_views_map_t maps[4];
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned dims[4];
   unsigned o[4];
   unsigned f;
   unsigned i;

   /* GBAs without maps, under Column: still a grid. */
   memset(maps, 0, sizeof(maps));
   for (i = 0; i < 4; i++)
      dims[i] = VIDEO_SCALE_PACK(240, 160);
   video_views_session_cells(2, dims[0], &f, o);
   CHECK(video_views_merge(&map, maps, dims, NULL, o, 2));
   params_init(&p, &map, 1920, 1080);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 220, 960, 640));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960, 220, 960, 640));

   video_views_session_cells(3, dims[0], &f, o);
   CHECK(video_views_merge(&map, maps, dims, NULL, o, 3));
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 150,   0, 810, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 810, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 555, 540, 810, 540));

   /* A console whose screens are all excluded leaves the grid. */
   p.exclude_screens = 1u << 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 220, 960, 640));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 960, 220, 960, 640));
   p.exclude_screens = 0;

   video_views_session_cells(4, dims[0], &f, o);
   CHECK(video_views_merge(&map, maps, dims, NULL, o, 4));
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 150,   0, 810, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 810, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 150, 540, 810, 540));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 810, 540));

   /* Two DSes, Column: each console's screens stacked in its cell. */
   for (i = 0; i < 2; i++)
   {
      map_ds(&maps[i]);
      dims[i] = VIDEO_SCALE_PACK(256, 384);
   }
   video_views_session_cells(2, dims[0], &f, o);
   CHECK(video_views_merge(&map, maps, dims, NULL, o, 2));
   params_init(&p, &map, 1920, 1080);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240,   0, 720, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 240, 540, 720, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 960,   0, 720, 540));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 720, 540));

   /* Its bottom screen excluded, the first console's top screen is
    * centred in a cell the second console's height. */
   p.exclude_screens = 1u << 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240, 270, 720, 540));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 960,   0, 720, 540));
   CHECK(l.placements[2].view == 3 && rect_is(&l.placements[2].dst, 960, 540, 720, 540));
   p.exclude_screens = 0;

   /* A screen left out leaves its console's cell as an excluded one
    * does. */
   map.left_out = 1u << 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240, 270, 720, 540));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 960,   0, 720, 540));
   CHECK(l.placements[2].view == 3 && rect_is(&l.placements[2].dst, 960, 540, 720, 540));

   /* Both its screens left out, the first console leaves the grid. */
   map.left_out = 3;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 2 && rect_is(&l.placements[0].dst, 600,   0, 720, 540));
   CHECK(l.placements[1].view == 3 && rect_is(&l.placements[1].dst, 600, 540, 720, 540));
   map.left_out = 0;

   /* Integer scaling: each screen at twice its size. */
   p.scale_integer = true;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 448, 156, 512, 384));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 448, 540, 512, 384));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 960, 156, 512, 384));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 512, 384));
   p.scale_integer = false;

   /* Row: each console's screens in a line, the consoles one above the
    * other. */
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 240,   0, 720, 540));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 960,   0, 720, 540));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 240, 540, 720, 540));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 960, 540, 720, 540));

   /* Auto: Column and Row fit the same size, so Column. */
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_VERTICAL));
   CHECK(l.num_placements == 4);

   /* The same four screens without units: one column. */
   map.num_units = 0;
   params_init(&p, &map, 1920, 1080);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst, 780,   0, 360, 270));
   CHECK(l.placements[1].view == 1 && rect_is(&l.placements[1].dst, 780, 270, 360, 270));
   CHECK(l.placements[2].view == 2 && rect_is(&l.placements[2].dst, 780, 540, 360, 270));
   CHECK(l.placements[3].view == 3 && rect_is(&l.placements[3].dst, 780, 810, 360, 270));

   /* Two 3DSes, Column: the narrower bottom screen centred under the
    * top. */
   for (i = 0; i < 2; i++)
   {
      map_3ds(&maps[i]);
      dims[i] = VIDEO_SCALE_PACK(800, 480);
   }
   video_views_session_cells(2, dims[0], &f, o);
   CHECK(video_views_merge(&map, maps, dims, NULL, o, 2));
   params_init(&p, &map, 1440, 1080);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0, 108, 720, 432));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst,  72, 540, 576, 432));
   CHECK(l.placements[2].view == 3 && rect_is(&l.placements[2].dst, 720, 108, 720, 432));
   CHECK(l.placements[3].view == 5 && rect_is(&l.placements[3].dst, 792, 540, 576, 432));

   /* Auto: here two consoles of Row, one above the other, are bigger. */
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0,  60, 800, 480));
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst, 800,  60, 640, 480));
   CHECK(l.placements[2].view == 3 && rect_is(&l.placements[2].dst,   0, 540, 800, 480));
   CHECK(l.placements[3].view == 5 && rect_is(&l.placements[3].dst, 800, 540, 640, 480));

   /* Large + Small, Hybrid and Single are Auto here, and the gap and
    * the small screens' settings do nothing. */
   p.ratio      = 2.0f;
   p.gap        = 64;
   p.small_size = 50;
   for (i = VIDEO_SCREEN_LAYOUT_LARGE_SMALL; i < VIDEO_SCREEN_LAYOUT_LAST; i++)
   {
      CHECK(auto_is(&p, &l, i));
      CHECK(l.num_placements == 4);
      CHECK(l.placements[0].view == 0 && rect_is(&l.placements[0].dst,   0,  60, 800, 480));
      CHECK(l.placements[3].view == 5 && rect_is(&l.placements[3].dst, 800, 540, 640, 480));
   }
   p.screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   video_views_layout(&p, &l);
   CHECK(l.placements[1].view == 2 && rect_is(&l.placements[1].dst,  72, 540, 576, 432));
}

static int ui_point_is(const video_views_layout_t *l, int x, int y,
      int want_x, int want_y)
{
   int rx = INT_MIN, ry = INT_MIN;
   video_views_ui_point(l, x, y, &rx, &ry);
   if (rx == want_x && ry == want_y)
      return 1;
   printf("    (%d,%d) got (%d,%d), want (%d,%d)\n",
         x, y, rx, ry, want_x, want_y);
   return 0;
}

static void test_ui_point(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_3ds(&map);

   /* A frame drawn whole, and 2D: the UI is the window. */
   CHECK(ui_point_is(NULL, 1200, 300, 1200, 300));
   params_init(&p, &map, 1600, 960);
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l, 1200, 300, 1200, 300));
   CHECK(ui_point_is(&l, -10, 2000, -10, 2000));

   /* Full side by side: one eye's size, so each copy maps as it is. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  400, 300, 400, 300));
   CHECK(ui_point_is(&l, 1200, 300, 400, 300));
   CHECK(ui_point_is(&l,  799, 959, 799, 959));
   CHECK(ui_point_is(&l,  800,   0,   0,   0));
   CHECK(ui_point_is(&l, 1599, 959, 799, 959));
   /* Outside the window stays outside the UI, by the nearer copy. */
   CHECK(ui_point_is(&l,  -10,  50, -10,  50));
   CHECK(ui_point_is(&l, 1700,  -5, 900,  -5));
   CHECK(ui_point_is(&l, 1200, 970, 400, 970));

   /* Swap Eyes moves the views, not the areas. */
   p.swap_eyes = true;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  400, 300, 400, 300));
   CHECK(ui_point_is(&l, 1200, 300, 400, 300));
   p.swap_eyes = false;

   /* An odd width: the right copy is a pixel wider than the UI. */
   p.dims = VIDEO_SCALE_PACK(1601, 960);
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  799, 0, 799, 0));
   CHECK(ui_point_is(&l,  800, 0,   0, 0));
   CHECK(ui_point_is(&l,  801, 0,   0, 0));
   CHECK(ui_point_is(&l, 1600, 0, 799, 0));
   p.dims = VIDEO_SCALE_PACK(1600, 960);

   /* Half side by side: the window's size, squeezed into each half. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  300, 300,  600, 300));
   CHECK(ui_point_is(&l, 1100, 300,  600, 300));
   CHECK(ui_point_is(&l,  799, 959, 1598, 959));
   CHECK(ui_point_is(&l,  800,   0,    0,   0));
   CHECK(ui_point_is(&l,   -1,   0,   -2,   0));
   CHECK(ui_point_is(&l, 1700,  -5, 1800,  -5));

   /* Top-bottom: squeezed into each half's height. */
   p.stereo_mode = VIDEO_STEREO_MODE_TOP_BOTTOM;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  400, 200,  400,  400));
   CHECK(ui_point_is(&l,  400, 680,  400,  400));
   CHECK(ui_point_is(&l, 1599, 479, 1599,  958));
   CHECK(ui_point_is(&l,    0, 480,    0,    0));
   CHECK(ui_point_is(&l,  100,  -3,  100,   -6));
   CHECK(ui_point_is(&l,  100, 1000, 100, 1040));
   p.swap_eyes = true;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l,  400, 680,  400,  400));
   p.swap_eyes = false;

   /* Areas with a gap between them: the nearer one, the first on a
    * tie, and the point stays outside the UI. */
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   l.areas[0].dims = VIDEO_SCALE_PACK(700, 960);
   l.areas[1].pos  = VIDEO_POS_PACK(900, 0);
   l.areas[1].dims = VIDEO_SCALE_PACK(700, 960);
   l.ui_dims       = VIDEO_SCALE_PACK(700, 960);
   CHECK(ui_point_is(&l,  750, 10, 750, 10));
   CHECK(ui_point_is(&l,  860, 10, -40, 10));
   l.areas[1].pos  = VIDEO_POS_PACK(901, 0);
   CHECK(ui_point_is(&l,  800, 10, 800, 10));
   CHECK(ui_point_is(&l,  801, 10, -100, 10));

   /* Anaglyph and interlaced blend both eyes into the window and draw
    * the UI once, over it. */
   params_init(&p, &map, 800, 960);
   p.stereo_mode = VIDEO_STEREO_MODE_ANAGLYPH;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l, 400, 240, 400, 240));
   CHECK(ui_point_is(&l, 799, 959, 799, 959));
   CHECK(ui_point_is(&l, 1200, 240, 1200, 240));
   p.stereo_mode = VIDEO_STEREO_MODE_INTERLACED;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l, 400, 241, 400, 241));

   /* Nothing laid out, and areas without a size. */
   map.num_views = 0;
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(ui_point_is(&l, 400, 240, 400, 240));
   memset(&l, 0, sizeof(l));
   l.ui_per_eye = true;
   l.num_areas  = 2;
   l.ui_dims    = VIDEO_SCALE_PACK(800, 960);
   CHECK(ui_point_is(&l, 400, 240, 400, 240));
}

static void test_eye_pair(void)
{
   video_views_map_t map;
   struct retro_video_view v[4];
   int eyes[2];

   map_3ds(&map);
   CHECK(video_views_eye_pair(&map, eyes) && eyes[0] == 0 && eyes[1] == 1);
   map_vb(&map);
   CHECK(video_views_eye_pair(&map, eyes) && eyes[0] == 0 && eyes[1] == 1);
   map_ds(&map);
   CHECK(!video_views_eye_pair(&map, eyes) && eyes[0] == -1 && eyes[1] == -1);

   /* Two pairs are not one. */
   v[0] = mkview(  0,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(400,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[2] = mkview(  0, 240, 400, 240, 1, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[3] = mkview(400, 240, 400, 240, 1, RETRO_VIDEO_VIEW_EYE_RIGHT);
   CHECK(video_views_validate(v, 4, &map));
   CHECK(!video_views_eye_pair(&map, eyes) && eyes[0] == -1 && eyes[1] == -1);

   /* The right eye first. */
   v[0] = mkview(400, 0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[1] = mkview(  0, 0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   CHECK(video_views_validate(v, 2, &map));
   CHECK(video_views_eye_pair(&map, eyes) && eyes[0] == 1 && eyes[1] == 0);

   /* Eyes on a screen left out are no pair; the other screen's Off
    * leaves them. */
   map_3ds(&map);
   map.left_out = 0x1u;
   CHECK(!video_views_eye_pair(&map, eyes) && eyes[0] == -1 && eyes[1] == -1);
   map.left_out = 0x2u;
   CHECK(video_views_eye_pair(&map, eyes) && eyes[0] == 0 && eyes[1] == 1);
}

/* A screen's views as a map of their own: the 3DS driver's top and
 * bottom screens. */
static void test_select_screens_roots(void)
{
   video_views_map_t map, sub;
   struct retro_video_view v[4];
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   map_3ds(&map);
   CHECK(video_views_select_screens(&map, 0x1, &sub, index));
   CHECK(sub.num_views == 2 && sub.num_screens == 1);
   CHECK(index[0] == 0 && index[1] == 1);
   CHECK(sub.views[1].eye == RETRO_VIDEO_VIEW_EYE_RIGHT);
   CHECK(video_views_find(&sub, 0, RETRO_VIDEO_VIEW_EYE_RIGHT) == 1);

   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   CHECK(sub.num_views == 1 && sub.num_screens == 1);
   CHECK(index[0] == 2 && sub.views[0].screen == 0);
   CHECK(sub.views[0].x == 240 && sub.views[0].y == 240);

   /* Bits past the map's screens select nothing. */
   CHECK(video_views_select_screens(&map, 0x3e, &sub, index));
   CHECK(sub.num_screens == 1 && sub.num_views == 1);
   CHECK(!video_views_select_screens(&map, 0x4, &sub, index));
   CHECK(sub.num_views == 0 && sub.num_screens == 0);
   CHECK(!video_views_select_screens(&map, 0, &sub, index));

   /* Screens 1 and 2 of three, in the map's order, which needn't be the
    * screens'. */
   v[0] = mkview(0,   0, 100, 50, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0,  50, 100, 50, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(0, 100, 100, 50, 1, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[3] = mkview(100, 100, 100, 50, 1, RETRO_VIDEO_VIEW_EYE_RIGHT);
   CHECK(video_views_validate(v, 4, &map));
   CHECK(video_views_select_screens(&map, 0x6, &sub, index));
   CHECK(sub.num_views == 3 && sub.num_screens == 2);
   CHECK(index[0] == 0 && sub.views[0].screen == 1);
   CHECK(index[1] == 2 && sub.views[1].screen == 0);
   CHECK(index[2] == 3 && sub.views[2].screen == 0);
   /* A layout of the selection places its screens like a map of two. */
   {
      video_views_layout_params_t p;
      video_views_layout_t l;
      memset(&p, 0, sizeof(p));
      p.map         = &sub;
      p.dims        = VIDEO_SCALE_PACK(320, 240);
      p.stereo_mode = VIDEO_STEREO_MODE_2D;
      video_views_layout(&p, &l);
      CHECK(l.num_placements == 2);
      CHECK(l.placements[0].view == 1 && l.placements[1].view == 0);
   }

   /* An inset comes with its root, its arrangement renumbered. */
   map_three(&map);
   map.over       = 0x4;
   map.anchor     = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT << 8;
   map.size[2]    = 0.5f;
   map.opacity[2] = 128;
   CHECK(video_views_select_screens(&map, 0x1, &sub, index));
   CHECK(sub.num_screens == 2 && sub.num_views == 2 && sub.over == 0x2);
   CHECK(VIDEO_VIEWS_NIBBLE(sub.base, 1) == 0);
   CHECK(index[1] == 2 && sub.views[1].screen == 1);
   CHECK(   VIDEO_VIEWS_NIBBLE(sub.anchor, 1)
         == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT);
   CHECK(sub.size[1] == 0.5f && sub.opacity[1] == 128);
   CHECK(sub.size[0] == 0.0f && sub.opacity[0] == 0);
   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   CHECK(sub.num_screens == 1 && sub.over == 0 && index[0] == 1);

   /* Over screen 1: the base is renumbered with it. */
   map.base = 1u << 8;
   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   CHECK(sub.num_screens == 2 && sub.over == 0x2);
   CHECK(index[0] == 1 && index[1] == 2);
   CHECK(VIDEO_VIEWS_NIBBLE(sub.base, 1) == 0);
   CHECK(   VIDEO_VIEWS_NIBBLE(sub.anchor, 1)
         == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT);
   CHECK(sub.size[1] == 0.5f && sub.opacity[1] == 128);
   /* An inset asked for without its base is not taken. */
   CHECK(!video_views_select_screens(&map, 0x4, &sub, index));
   CHECK(sub.num_screens == 0 && sub.over == 0);

   /* A sized root on another display than its base: based on itself. */
   map.over = 0;
   map.base = 0;
   CHECK(video_views_select_screens(&map, 0x6, &sub, index));
   CHECK(sub.num_screens == 2 && sub.size[1] == 0.5f);
   CHECK(VIDEO_VIEWS_NIBBLE(sub.base, 1) == 1);
   CHECK(video_views_select_screens(&map, 0x5, &sub, index));
   CHECK(VIDEO_VIEWS_NIBBLE(sub.base, 1) == 0);
}

static struct retro_video_screen t_screen(const char *name,
      unsigned flags, unsigned state, unsigned show, unsigned base,
      float size, unsigned anchor, float opacity, unsigned order,
      unsigned owners, unsigned swap_with, unsigned group)
{
   struct retro_video_screen s;
   s.name      = name;
   s.flags     = flags;
   s.state     = state;
   s.show      = show;
   s.base      = base;
   s.size      = size;
   s.anchor    = anchor;
   s.opacity   = opacity;
   s.order     = order;
   s.owners    = owners;
   s.swap_with = swap_with;
   s.group     = group;
   s.image     = NULL;
   return s;
}

static void t_screens_full(struct retro_video_views *in)
{
   t_full_views[0]   = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   t_full_views[1]   = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   t_full_screens[0] = t_screen("Top",
         RETRO_VIDEO_SCREEN_FLAG_GROUP_VERTICAL
         | RETRO_VIDEO_SCREEN_FLAG_EMPHASIS,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         0, 0.0f, 0, 0.0f, 2, 0, 2, 1);
   t_full_screens[1] = t_screen("Bottom",
         RETRO_VIDEO_SCREEN_FLAG_NO_INPUT | RETRO_VIDEO_SCREEN_FLAG_SHARP
         | RETRO_VIDEO_SCREEN_FLAG_INTEGER,
         RETRO_VIDEO_SCREEN_STATE_BLANK, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         0, 0.5f, 0, 0.0f, 1, 0, 0, 1);
   t_full_screens[2] = t_screen("VMU A1",
         RETRO_VIDEO_SCREEN_FLAG_PRIVATE | RETRO_VIDEO_SCREEN_FLAG_NO_INPUT
         | RETRO_VIDEO_SCREEN_FLAG_SHARP,
         RETRO_VIDEO_SCREEN_STATE_ABSENT, RETRO_VIDEO_SCREEN_SHOW_OVER,
         0, 0.25f, 8, 0.75f, 3, 0x1, 0, 0);
   memset(in, 0, sizeof(*in));
   in->views       = t_full_views;
   in->num_views   = 2;
   in->flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in->screens     = t_full_screens;
   in->num_screens = 3;
}

static int t_screen_is(const video_views_screen_t *o,
      const struct retro_video_screen *s)
{
   return o->flags == s->flags && o->state == s->state
      && o->show == s->show && o->base == s->base
      && o->size == s->size && o->anchor == s->anchor
      && o->opacity == s->opacity && o->order == s->order
      && o->owners == s->owners && o->swap_with == s->swap_with
      && o->group == s->group && !strcmp(o->name, s->name);
}

static int t_all_a5(const void *p, size_t len)
{
   const unsigned char *b = (const unsigned char*)p;
   size_t i;
   for (i = 0; i < len; i++)
      if (b[i] != 0xA5)
         return 0;
   return 1;
}

static void test_screens_full(void)
{
   struct retro_video_views in;
   video_views_map_t map, plain;
   video_views_screens_t scr;
   unsigned i;

   t_screens_full(&in);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.count == 3);
   for (i = 0; i < 3; i++)
      CHECK(t_screen_is(&scr.screens[i], &t_full_screens[i]));
   CHECK(scr.screens[0].flags == 0x22 && scr.screens[1].flags == 0x19
         && scr.screens[2].flags == 0xd);
   CHECK(!strcmp(scr.screens[0].name, "Top")
         && !strcmp(scr.screens[1].name, "Bottom")
         && !strcmp(scr.screens[2].name, "VMU A1"));
   CHECK(map.num_screens == 3);
   CHECK(map.no_input == 0x6 && map.viewless == 0x4);
   CHECK(video_views_validate(t_full_views, 2, &plain));
   CHECK(map.num_views == plain.num_views);
   CHECK(!memcmp(map.views, plain.views, sizeof(map.views)));
}

/* Without the flag, or with no screens, the screens are not read. */
static void test_screens_absent_flag(void)
{
   struct retro_video_views in;
   struct retro_video_screen junk[2];
   video_views_map_t map;
   video_views_screens_t scr;

   memset(junk, 0, sizeof(junk));
   junk[0].anchor = 99;
   junk[1].anchor = 99;
   t_screens_full(&in);
   in.flags       = 0;
   in.num_screens = 99;
   in.screens     = junk;
   memset(&scr, 0xA5, sizeof(scr));
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.count == 0 && map.num_screens == 2);
   CHECK(map.no_input == 0 && map.viewless == 0);

   t_screens_full(&in);
   in.num_screens = 0;
   in.screens     = NULL;
   memset(&scr, 0xA5, sizeof(scr));
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.count == 0 && map.num_screens == 2);
   CHECK(map.no_input == 0 && map.viewless == 0);
}

/* A core built with the earlier header: its struct ends before
 * num_screens. */
static void test_screens_old_struct(void)
{
   struct retro_video_views in;
   struct retro_video_views *old;
   video_views_map_t map;
   video_views_screens_t scr;
   size_t size = offsetof(struct retro_video_views, num_screens);

   t_screens_full(&in);
   in.flags = 0;
   old      = (struct retro_video_views*)malloc(size);
   CHECK(old != NULL);
   if (!old)
      return;
   memcpy(old, &in, size);
   CHECK(video_views_validate_map(old, &map, &scr));
   CHECK(map.num_views == 2 && map.num_screens == 2 && scr.count == 0);
   free(old);
}

static void t_too_many(struct retro_video_views *in)
{
   in->num_screens = RETRO_VIDEO_SCREENS_MAX + 1;
}

static void t_null_screens(struct retro_video_views *in)
{
   in->screens     = NULL;
   in->num_screens = 2;
}

static void t_view_past_count(struct retro_video_views *in)
{
   in->num_screens             = 1;
   t_full_screens[0].swap_with = 0;
}

static void t_active_viewless(struct retro_video_views *in)
{
   t_full_screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
}

static void t_blank_viewless(struct retro_video_views *in)
{
   t_full_screens[2].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
}

static void t_eye_unpaired(struct retro_video_views *in)
{
   t_full_views[1].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
}

static void t_base_past_count(struct retro_video_views *in)
{
   t_full_screens[1].base = 3;
}

static void t_over_self(struct retro_video_views *in)
{
   t_full_screens[2].base = 2;
}

static void t_over_over(struct retro_video_views *in)
{
   t_full_screens[0].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_full_screens[0].base = 1;
}

static void t_size_negative(struct retro_video_views *in)
{
   t_full_screens[1].size = -0.5f;
}

static void t_size_nan(struct retro_video_views *in)
{
   t_full_screens[1].size = (float)sqrt(-1.0);
}

static void t_size_inf(struct retro_video_views *in)
{
   t_full_screens[1].size = (float)HUGE_VAL;
}

static void t_anchor(struct retro_video_views *in)
{
   t_full_screens[2].anchor = 9;
}

static void t_over_size(struct retro_video_views *in)
{
   t_full_screens[2].size = 1.5f;
}

static void t_opacity(struct retro_video_views *in)
{
   t_full_screens[2].opacity = 1.5f;
}

static void t_opacity_negative(struct retro_video_views *in)
{
   t_full_screens[2].opacity = -0.1f;
}

static void t_opacity_nan(struct retro_video_views *in)
{
   t_full_screens[2].opacity = (float)sqrt(-1.0);
}

static void t_private_owners(struct retro_video_views *in)
{
   t_full_screens[2].owners = 0;
}

static void t_swap_self(struct retro_video_views *in)
{
   t_full_screens[0].swap_with = 1;
}

static void t_swap_past_count(struct retro_video_views *in)
{
   t_full_screens[0].swap_with = 4;
}

static void t_swap_disagree(struct retro_video_views *in)
{
   t_full_screens[0].swap_with = 2;
   t_full_screens[1].swap_with = 3;
}

static void t_show_unknown(struct retro_video_views *in)
{
   t_full_screens[2].show = 4;
}

static void t_state_unknown(struct retro_video_views *in)
{
   t_full_screens[2].state = 3;
}

/* Screen 2 has no view, so state-unknown breaks the viewless rule too. */
static void t_state_unknown_viewed(struct retro_video_views *in)
{
   t_full_screens[0].state = 3;
}

static void t_order_mixed(struct retro_video_views *in)
{
   t_full_screens[2].order = 0;
}

static void t_order_mixed_first(struct retro_video_views *in)
{
   t_full_screens[0].order = 0;
}

/* The full map with one rule broken: refused, with out and screens
 * untouched. */
static void test_screens_refused(void)
{
   static const struct
   {
      const char *name;
      void (*change)(struct retro_video_views *in);
   } cases[] = {
      { "too-many",             t_too_many             },
      { "null-screens",         t_null_screens         },
      { "view-past-count",      t_view_past_count      },
      { "active-viewless",      t_active_viewless      },
      { "blank-viewless",       t_blank_viewless       },
      { "eye-unpaired",         t_eye_unpaired         },
      { "base-past-count",      t_base_past_count      },
      { "over-self",            t_over_self            },
      { "over-over",            t_over_over            },
      { "size-negative",        t_size_negative        },
      { "size-nan",             t_size_nan             },
      { "size-inf",             t_size_inf             },
      { "anchor",               t_anchor               },
      { "over-size",            t_over_size            },
      { "opacity",              t_opacity              },
      { "opacity-negative",     t_opacity_negative     },
      { "opacity-nan",          t_opacity_nan          },
      { "private-owners",       t_private_owners       },
      { "swap-self",            t_swap_self            },
      { "swap-past-count",      t_swap_past_count      },
      { "swap-disagree",        t_swap_disagree        },
      { "show-unknown",         t_show_unknown         },
      { "state-unknown",        t_state_unknown        },
      { "state-unknown-viewed", t_state_unknown_viewed },
      { "order-mixed",          t_order_mixed          },
      { "order-mixed-first",    t_order_mixed_first    }
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      struct retro_video_views in;
      video_views_map_t map;
      video_views_screens_t scr;
      t_screens_full(&in);
      cases[i].change(&in);
      memset(&map, 0xA5, sizeof(map));
      memset(&scr, 0xA5, sizeof(scr));
      if (     video_views_validate_map(&in, &map, &scr)
            || !t_all_a5(&map, sizeof(map))
            || !t_all_a5(&scr, sizeof(scr)))
      {
         printf("  FAIL refused case %s\n", cases[i].name);
         failures++;
      }
   }
}

/* An image screen needs no view; validation keeps its size and aspect,
 * and makes it NO_INPUT. */
static void test_screens_image(void)
{
   struct retro_video_views in;
   video_views_map_t map;
   video_views_screens_t scr;
   unsigned i;

   t_dsi(&in);
   memset(&map, 0xA5, sizeof(map));
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.num_views == 2 && map.num_screens == 3 && scr.count == 3);
   CHECK(map.image == 0x4);
   CHECK(map.image_dims[2] == VIDEO_SCALE_PACK(48, 32));
   CHECK(map.image_aspect[2] == 1.5f);
   CHECK(map.no_input == 0x4 && map.viewless == 0);
   CHECK(!map.nearest);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!map.image_tex[i] && !map.image_gen[i]);

   t_dsi_image.aspect_ratio = 2.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.image_aspect[2] == 2.0f);

   /* NaN gives width over height, as for a view. */
   t_dsi_image.aspect_ratio = (float)sqrt(-1.0);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.image_aspect[2] == 1.5f);

   t_dsi(&in);
   t_dsi_image.format = RETRO_PIXEL_FORMAT_RGB565;
   t_dsi_image.pitch  = 96;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.image == 0x4 && map.image_dims[2] == VIDEO_SCALE_PACK(48, 32));
}

static void t_img_viewed(struct retro_video_views *in)
{
   t_dsi_views[2] = mkview(0, 384, 48, 32, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   in->num_views  = 3;
}

static void t_img_width_zero(struct retro_video_views *in)
{
   t_dsi_image.width = 0;
}

static void t_img_height_zero(struct retro_video_views *in)
{
   t_dsi_image.height = 0;
}

static void t_img_format(struct retro_video_views *in)
{
   t_dsi_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   t_dsi_image.pitch  = 96;
}

static void t_img_format_unknown(struct retro_video_views *in)
{
   t_dsi_image.format = 0x200;
}

static void t_img_argb(struct retro_video_views *in)
{
   t_dsi_image.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
}

static void t_img_pitch_argb(struct retro_video_views *in)
{
   t_dsi_image.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   t_dsi_image.pitch  = 191;
}

static void t_img_pitch_1555(struct retro_video_views *in)
{
   t_dsi_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   t_dsi_image.pitch  = 95;
}

static void t_img_pitch(struct retro_video_views *in)
{
   t_dsi_image.pitch = 191;
}

static void t_img_pitch_565(struct retro_video_views *in)
{
   t_dsi_image.format = RETRO_PIXEL_FORMAT_RGB565;
   t_dsi_image.pitch  = 95;
}

static void t_img_width_max(struct retro_video_views *in)
{
   t_dsi_image.width = VIDEO_VIEWS_IMAGE_MAX + 1;
   t_dsi_image.pitch = (VIDEO_VIEWS_IMAGE_MAX + 1) * sizeof(uint32_t);
}

static void t_img_height_max(struct retro_video_views *in)
{
   t_dsi_image.height = VIDEO_VIEWS_IMAGE_MAX + 1;
}

static void t_img_aspect_low(struct retro_video_views *in)
{
   t_dsi_image.aspect_ratio = 0.005f;
}

static void t_img_aspect_high(struct retro_video_views *in)
{
   t_dsi_image.aspect_ratio = 101.0f;
}

/* dsi with one image rule broken: refused, with out and screens
 * untouched. */
static void test_screens_image_refused(void)
{
   static const struct
   {
      const char *name;
      void (*change)(struct retro_video_views *in);
   } cases[] = {
      { "viewed",      t_img_viewed      },
      { "width-zero",  t_img_width_zero  },
      { "height-zero", t_img_height_zero },
      { "pitch",       t_img_pitch       },
      { "pitch-565",   t_img_pitch_565   },
      { "pitch-argb",  t_img_pitch_argb  },
      { "pitch-1555",  t_img_pitch_1555  },
      { "aspect-low",  t_img_aspect_low  },
      { "aspect-high", t_img_aspect_high }
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      struct retro_video_views in;
      video_views_map_t map;
      video_views_screens_t scr;
      t_dsi(&in);
      cases[i].change(&in);
      memset(&map, 0xA5, sizeof(map));
      memset(&scr, 0xA5, sizeof(scr));
      if (     video_views_validate_map(&in, &map, &scr)
            || !t_all_a5(&map, sizeof(map))
            || !t_all_a5(&scr, sizeof(scr)))
      {
         printf("  FAIL refused image case %s\n", cases[i].name);
         failures++;
      }
   }
}

/* dsi with an image the frontend does not take: accepted, the screen in
 * rules_out with no size kept. */
static void test_screens_image_left_out(void)
{
   static const struct
   {
      const char *name;
      void (*change)(struct retro_video_views *in);
   } cases[] = {
      { "format",         t_img_format         },
      { "format-unknown", t_img_format_unknown },
      { "argb",           t_img_argb           },
      { "width-max",      t_img_width_max      },
      { "height-max",     t_img_height_max     }
   };
   struct retro_video_views in;
   video_views_map_t map;
   video_views_screens_t scr;
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      t_dsi(&in);
      cases[i].change(&in);
      memset(&map, 0xA5, sizeof(map));
      memset(&scr, 0xA5, sizeof(scr));
      if (     !video_views_validate_map(&in, &map, &scr)
            || map.rules_out != 0x4 || map.image != 0x4
            || !(map.no_input & 0x4)
            || map.image_dims[2] || map.image_aspect[2] != 0.0f)
      {
         printf("  FAIL left-out image case %s\n", cases[i].name);
         failures++;
      }
   }

   /* Up to VIDEO_VIEWS_IMAGE_MAX each side is accepted (bezel/backdrop). */
   t_dsi(&in);
   t_dsi_image.width  = 1200;
   t_dsi_image.height = 1000;
   t_dsi_image.pitch  = 1200 * sizeof(uint32_t);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0 && map.image == 0x4
         && map.image_dims[2] == VIDEO_SCALE_PACK(1200, 1000));
   t_dsi(&in);
   t_dsi_image.width  = VIDEO_VIEWS_IMAGE_MAX;
   t_dsi_image.height = 2;
   t_dsi_image.pitch  = VIDEO_VIEWS_IMAGE_MAX * sizeof(uint32_t);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0 && map.image == 0x4
         && map.image_dims[2] == VIDEO_SCALE_PACK(VIDEO_VIEWS_IMAGE_MAX, 2));
   t_dsi(&in);
   t_dsi_image.width  = 2;
   t_dsi_image.height = VIDEO_VIEWS_IMAGE_MAX;
   t_dsi_image.pitch  = 2 * sizeof(uint32_t);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0 && map.image == 0x4
         && map.image_dims[2] == VIDEO_SCALE_PACK(2, VIDEO_VIEWS_IMAGE_MAX));

   /* On a LAYER, ARGB8888 is the frontend's to judge. */
   t_dsl(&in);
   t_dsl_image.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0 && map.image == 0xc);
   CHECK(map.image_dims[3] == VIDEO_SCALE_PACK(48, 32));
   t_dsl_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   t_dsl_image.pitch  = 96;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0x8 && !map.image_dims[3]);
}

/* A LAYER: its rectangle, blend and z kept, size, anchor and order not
 * read. */
static void test_screens_layer(void)
{
   struct retro_video_views in;
   video_views_map_t map;
   video_views_screens_t scr;
   struct retro_video_screen *gel = &t_dsl_screens[3];

   t_dsl(&in);
   memset(&map, 0xA5, sizeof(map));
   memset(&scr, 0xA5, sizeof(scr));
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.num_views == 2 && map.num_screens == 4 && scr.count == 4);
   CHECK(map.layer == 0x8 && map.rules_out == 0 && map.upright == 0);
   CHECK(map.image == 0xc && (map.no_input & 0x8) && !map.viewless);
   CHECK(map.image_dims[3] == VIDEO_SCALE_PACK(48, 32));
   CHECK(scr.screens[3].show == RETRO_VIDEO_SCREEN_SHOW_LAYER);
   CHECK(scr.screens[3].blend == 2 && scr.screens[3].z == 1);
   CHECK(   scr.screens[3].x == 0.0f && scr.screens[3].y == 0.0f
         && scr.screens[3].width == 0.0f && scr.screens[3].height == 0.0f);

   /* A blend the frontend does not know */
   gel->blend = 7;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.rules_out == 0x8 && map.layer == 0x8 && map.image == 0xc);
   CHECK(scr.screens[3].blend == 7);
   gel->blend = RETRO_VIDEO_SCREEN_BLEND_NONE;
   CHECK(video_views_validate_map(&in, &map, &scr) && !map.rules_out);

   /* The placeholder */
   t_dsl(&in);
   gel->image = NULL;
   gel->state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK((map.viewless & 0x8) && map.layer == 0x8 && map.image == 0x4);

   /* One side from the image's aspect */
   t_dsl(&in);
   gel->height = 1.0f;
   gel->x      = 0.5f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[3].x == 0.5f && scr.screens[3].height == 1.0f);
   gel->width  = 0.5f;
   gel->height = 0.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   /* The bounds are in */
   gel->x      = VIDEO_VIEWS_LAYER_EXTENT;
   gel->y      = -VIDEO_VIEWS_LAYER_EXTENT;
   gel->width  = VIDEO_VIEWS_LAYER_EXTENT;
   gel->height = VIDEO_VIEWS_LAYER_EXTENT;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(   scr.screens[3].y == -64.0f && scr.screens[3].width == 64.0f
         && scr.screens[3].height == 64.0f);

   /* Flags are copied; UPRIGHT counts on a LAYER and on a screen with
    * no image */
   t_dsl(&in);
   gel->flags = RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF
         | RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   t_dsl_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[3].flags == gel->flags && map.upright == 0x8);
   CHECK(scr.screens[1].flags == RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF);
   t_dsl(&in);
   t_dsl_screens[2].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(video_views_validate_map(&in, &map, &scr) && map.upright == 0);
   t_dsl_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.upright == 0x2);

   /* order: a LAYER's is not counted */
   t_dsl(&in);
   t_dsl_screens[0].order = 2;
   t_dsl_screens[1].order = 1;
   t_dsl_screens[2].order = 3;
   CHECK(video_views_validate_map(&in, &map, &scr));
   t_dsl(&in);
   gel->order = 5;
   CHECK(video_views_validate_map(&in, &map, &scr));
   /* nor is screen 0's when it is the LAYER */
   t_dsl(&in);
   t_dsl_screens[0]       = *gel;
   t_dsl_screens[0].base  = 3;
   t_dsl_screens[3]       = t_dsi_screens[0];
   t_dsl_screens[3].order = 2;
   t_dsl_screens[1].order = 1;
   t_dsl_screens[2].order = 3;
   t_dsi_views[0].screen  = 3;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.layer == 0x1 && map.image == 0x5);

   /* blend, z and the rectangle are a LAYER's alone: 0 on any other
    * screen */
   t_dsl(&in);
   gel->x      = 0.25f;
   gel->y      = -0.5f;
   gel->width  = 0.5f;
   gel->height = 0.75f;
   t_dsl_screens[1].blend  = 7;
   t_dsl_screens[1].z      = 3;
   t_dsl_screens[1].x      = 0.25f;
   t_dsl_screens[1].y      = -0.5f;
   t_dsl_screens[1].width  = (float)HUGE_VAL;
   t_dsl_screens[1].height = -1.0f;
   CHECK(video_views_validate_map(&in, &map, &scr) && !map.rules_out);
   CHECK(   scr.screens[1].blend == 0 && scr.screens[1].z == 0
         && scr.screens[1].x == 0.0f && scr.screens[1].y == 0.0f
         && scr.screens[1].width == 0.0f && scr.screens[1].height == 0.0f);
   CHECK(   scr.screens[3].blend == 2 && scr.screens[3].z == 1
         && scr.screens[3].x == 0.25f && scr.screens[3].y == -0.5f
         && scr.screens[3].width == 0.5f && scr.screens[3].height == 0.75f);

   /* anchor and size are not read, and kept as 0 */
   t_dsl(&in);
   gel->anchor = 99;
   gel->size   = -1.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[3].anchor == 0 && scr.screens[3].size == 0.0f);
   gel->size   = (float)HUGE_VAL;
   gel->order  = 5;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[3].size == 0.0f && scr.screens[3].order == 0);
   /* opacity is */
   gel->opacity = 1.5f;
   CHECK(!video_views_validate_map(&in, &map, &scr));
}

static void t_layer_self(struct retro_video_views *in)
{
   t_dsl_screens[3].base = 3;
}

static void t_layer_on_layer(struct retro_video_views *in)
{
   t_dsl_screens[4].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[4].base  = 3;
   t_dsl_screens[4].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   in->num_screens        = 5;
}

static void t_layer_on_over(struct retro_video_views *in)
{
   t_dsl_screens[2].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_dsl_screens[3].base = 2;
}

static void t_layer_x(struct retro_video_views *in)
{
   t_dsl_screens[3].x = 64.5f;
}

static void t_layer_y(struct retro_video_views *in)
{
   t_dsl_screens[3].y = -65.0f;
}

static void t_layer_width_nan(struct retro_video_views *in)
{
   t_dsl_screens[3].width = (float)sqrt(-1.0);
}

static void t_layer_height_inf(struct retro_video_views *in)
{
   t_dsl_screens[3].height = (float)HUGE_VAL;
}

static void t_layer_one_side(struct retro_video_views *in)
{
   t_dsl_screens[3].image = NULL;
   t_dsl_screens[3].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_dsl_screens[3].width = 0.5f;
}

static void t_layer_width_negative(struct retro_video_views *in)
{
   t_dsl_screens[3].width  = -0.5f;
   t_dsl_screens[3].height = 0.5f;
}

static void t_layer_swap(struct retro_video_views *in)
{
   t_dsl_screens[3].swap_with = 1;
}

static void t_layer_group(struct retro_video_views *in)
{
   t_dsl_screens[3].group = 1;
}

static void t_layer_swap_named(struct retro_video_views *in)
{
   t_dsl_screens[0].swap_with = 4;
}

static void t_layer_show_unknown(struct retro_video_views *in)
{
   t_dsl_screens[3].show = 4;
}

/* dsl with one LAYER rule broken: refused, with out and screens
 * untouched. */
static void test_screens_layer_refused(void)
{
   static const struct
   {
      const char *name;
      void (*change)(struct retro_video_views *in);
   } cases[] = {
      { "self",           t_layer_self           },
      { "on-layer",       t_layer_on_layer       },
      { "on-over",        t_layer_on_over        },
      { "x",              t_layer_x              },
      { "y",              t_layer_y              },
      { "width-nan",      t_layer_width_nan      },
      { "height-inf",     t_layer_height_inf     },
      { "one-side",       t_layer_one_side       },
      { "width-negative", t_layer_width_negative },
      { "swap",           t_layer_swap           },
      { "group",          t_layer_group          },
      { "swap-named",     t_layer_swap_named     },
      { "show-unknown",   t_layer_show_unknown   }
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      struct retro_video_views in;
      video_views_map_t map;
      video_views_screens_t scr;
      t_dsl(&in);
      cases[i].change(&in);
      memset(&map, 0xA5, sizeof(map));
      memset(&scr, 0xA5, sizeof(scr));
      if (     video_views_validate_map(&in, &map, &scr)
            || !t_all_a5(&map, sizeof(map))
            || !t_all_a5(&scr, sizeof(scr)))
      {
         printf("  FAIL refused layer case %s\n", cases[i].name);
         failures++;
      }
   }
}

static void test_screens_accepted(void)
{
   struct retro_video_views in;
   video_views_map_t map;
   video_views_screens_t scr;

   /* An empty map clears, whatever its screens. */
   t_screens_full(&in);
   in.num_views = 0;
   memset(&map, 0xA5, sizeof(map));
   memset(&scr, 0xA5, sizeof(scr));
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.num_views == 0 && map.num_screens == 0 && scr.count == 0);
   CHECK(map.no_input == 0 && map.viewless == 0);

   /* Screen 0 absent, with no view. */
   t_screens_full(&in);
   t_full_screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   in.views     = &t_full_views[1];
   in.num_views = 1;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.num_screens == 3 && map.viewless == 0x5);

   /* An absent screen with no view between two with views. */
   t_screens_full(&in);
   t_full_views[1].screen  = 2;
   t_full_screens[1].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_full_screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(map.num_screens == 3 && map.viewless == 0x2);

   /* A swap declared by both sides. */
   t_screens_full(&in);
   t_full_screens[1].swap_with = 1;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[0].swap_with == 2 && scr.screens[1].swap_with == 1);

   /* OVER a shown screen other than 0. */
   t_screens_full(&in);
   t_full_screens[2].base = 1;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[2].base == 1);

   /* The bounds themselves. */
   t_screens_full(&in);
   t_full_screens[2].size = 1.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   t_full_screens[2].opacity = 0.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   t_full_screens[2].opacity = 1.0f;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[2].size == 1.0f && scr.screens[2].opacity == 1.0f);

   /* order 0 on every screen, and ties. */
   t_screens_full(&in);
   t_full_screens[0].order = 0;
   t_full_screens[1].order = 0;
   t_full_screens[2].order = 0;
   CHECK(video_views_validate_map(&in, &map, &scr));
   t_full_screens[0].order = 1;
   t_full_screens[1].order = 1;
   t_full_screens[2].order = 1;
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[2].order == 1);

   /* Flag bits the frontend does not know are ignored; UPRIGHT is kept. */
   t_screens_full(&in);
   in.flags                |= 1u << 31;
   t_full_screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_UPRIGHT | (1u << 31);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.count == 3 && map.no_input == 0x6);
   CHECK(scr.screens[1].flags == (0x59u | (1u << 31)));
}

/* Screen 2's name as validate_map keeps it, or NULL if refused. */
static const char *t_name_kept(const char *name, video_views_screens_t *scr)
{
   struct retro_video_views in;
   video_views_map_t map;
   t_screens_full(&in);
   t_full_screens[2].name = name;
   if (!video_views_validate_map(&in, &map, scr))
      return NULL;
   return scr->screens[2].name;
}

static void test_screens_names(void)
{
   video_views_screens_t scr;
   char longer[41];
   char cut[33];
   const char *got;

   got = t_name_kept(NULL, &scr);
   CHECK(got && !strcmp(got, ""));
   got = t_name_kept("VMU A1", &scr);
   CHECK(got && !strcmp(got, "VMU A1"));

   memset(longer, 'a', 40);
   longer[40] = '\0';
   got = t_name_kept(longer, &scr);
   CHECK(got && strlen(got) == 31 && !strncmp(got, longer, 31));

   /* 30 'a' then U+00E9: the cut lands inside it, so it goes. */
   memset(cut, 'a', 30);
   strcpy(cut + 30, "\xc3\xa9");
   got = t_name_kept(cut, &scr);
   CHECK(got && strlen(got) == 30 && !strncmp(got, cut, 30));
   /* With one 'a' less it fits whole. */
   got = t_name_kept(cut + 1, &scr);
   CHECK(got && !strcmp(got, cut + 1));

   got = t_name_kept("A\nB\tC\x7f", &scr);
   CHECK(got && !strcmp(got, "A B C "));
}

static void test_screens_select_masks(void)
{
   struct retro_video_views in;
   video_views_map_t full, sub;
   video_views_screens_t scr;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   t_screens_full(&in);
   CHECK(video_views_validate_map(&in, &full, &scr));
   CHECK(video_views_select_screens(&full, 0x6, &sub, index));
   CHECK(sub.num_screens == 2 && sub.num_views == 1);
   CHECK(sub.no_input == 0x3 && sub.viewless == 0x2);
   CHECK(video_views_select_screens(&full, 0x3, &sub, index));
   CHECK(sub.no_input == 0x2 && sub.viewless == 0);
   /* A screen with no view, alone, selects nothing. */
   CHECK(!video_views_select_screens(&full, 0x4, &sub, index));
   CHECK(sub.num_screens == 0 && sub.no_input == 0 && sub.viewless == 0);
}

/* The frontend's masks follow the selected screens too. */
static void test_select_screens_left_out(void)
{
   struct retro_video_views in;
   video_views_map_t full, out;
   video_views_screens_t scr;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   t_screens_full(&in);
   CHECK(video_views_validate_map(&in, &full, &scr));
   CHECK(full.left_out == 0 && full.blank == 0);
   full.left_out = 0x5;
   full.blank    = 0x2;
   full.integer  = 0x6;
   full.integer_core = 0x4;
   CHECK(video_views_select_screens(&full, 0x6, &out, index));
   CHECK(out.left_out == 0x2 && out.blank == 0x1);
   CHECK(out.integer == 0x3 && out.integer_core == 0x2);
}

/* A console's touchscreen through the views it shows: the 3DS's bottom
 * screen showing the DS map's second screen. */
static void test_touch(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t t;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   int16_t x = 123, y = 456;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   memset(&t, 0, sizeof(t));
   CHECK(!video_views_touch_point(&t, 0, 0, &x, &y));
   CHECK(x == 123 && y == 456);

   map_ds(&map);
   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   memset(&p, 0, sizeof(p));
   p.map         = &sub;
   p.dims        = VIDEO_SCALE_PACK(320, 240);
   p.stereo_mode = VIDEO_STEREO_MODE_2D;
   video_views_layout(&p, &l);
   /* 256x192 into 320x240: the whole screen, aspect kept. */
   CHECK(l.num_placements == 1
         && l.placements[0].dst.dims == VIDEO_SCALE_PACK(320, 240));
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   CHECK(!(retro_atomic_load_acquire_int(&t.seq) & 1));

   /* The display's middle is the second screen's: (128, 288) packed. */
   CHECK(video_views_touch_point(&t, 0, 0, &x, &y));
   CHECK(x >= -2 && x <= 2);
   CHECK(y >= 16383 - 200 && y <= 16383 + 200);
   /* The top left corner is the second screen's: (0, 192). */
   CHECK(video_views_touch_point(&t, -0x7fff, -0x7fff, &x, &y));
   CHECK(x == -0x7fff && y >= -2 && y <= 2);

   /* Pillarboxed: off the view is off the frame. */
   p.dims = VIDEO_SCALE_PACK(400, 240);
   video_views_layout(&p, &l);
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   CHECK(video_views_touch_point(&t, -0x7fff, 0, &x, &y));
   CHECK(x == -0x8000 && y == -0x8000);

   /* A publish under way: no answer, the outputs as they were. */
   retro_atomic_fetch_add_seq_cst_int(&t.seq, 1);
   x = 7;
   y = 8;
   CHECK(!video_views_touch_point(&t, 0, 0, &x, &y) && x == 7 && y == 8);
   retro_atomic_fetch_add_seq_cst_int(&t.seq, 1);
   CHECK(video_views_touch_point(&t, -0x7fff, 0, &x, &y));
   CHECK(x == -0x8000 && y == -0x8000);

   /* Taken back: none. */
   video_views_touch_publish(&t, NULL, NULL, NULL, 0, 0);
   x = 7;
   CHECK(!video_views_touch_point(&t, 0, 0, &x, &y) && x == 7);
}

/* The CPU drivers' composer: a layout made for a screen twice the DS
 * map's size is composed at half that, each view copied as it is, for
 * display hardware to enlarge; and side by side at full size. */
/* What a blitter scales into each placement's visible part */
static void test_cut_source(void)
{
   struct retro_video_view v = { 0 };
   video_views_rect_t dst, cut, out;

   v.x = 10; v.y = 20; v.width = 100; v.height = 50;
   /* Drawn whole, at twice its size: all of it */
   dst.pos  = VIDEO_POS_PACK(4, 6);
   dst.dims = VIDEO_SCALE_PACK(200, 100);
   video_views_cut_source(&v, &dst, &dst, &out);
   CHECK(VIDEO_POS_X(out.pos) == 10 && VIDEO_POS_Y(out.pos) == 20);
   CHECK(VIDEO_SCALE_W(out.dims) == 100 && VIDEO_SCALE_H(out.dims) == 50);
   /* Its right half and bottom half cut away */
   cut.pos  = dst.pos;
   cut.dims = VIDEO_SCALE_PACK(100, 50);
   video_views_cut_source(&v, &dst, &cut, &out);
   CHECK(VIDEO_POS_X(out.pos) == 10 && VIDEO_POS_Y(out.pos) == 20);
   CHECK(VIDEO_SCALE_W(out.dims) == 50 && VIDEO_SCALE_H(out.dims) == 25);
   /* Off the left and top of the screen: the view's far quarter */
   dst.pos  = VIDEO_POS_PACK(-150, -75);
   cut.pos  = VIDEO_POS_PACK(0, 0);
   cut.dims = VIDEO_SCALE_PACK(50, 25);
   video_views_cut_source(&v, &dst, &cut, &out);
   CHECK(VIDEO_POS_X(out.pos) == 85 && VIDEO_POS_Y(out.pos) == 57);
   CHECK(VIDEO_SCALE_W(out.dims) == 25 && VIDEO_SCALE_H(out.dims) == 13);
   /* Shrunk to less than a pixel's worth: still a pixel */
   dst.pos  = VIDEO_POS_PACK(0, 0);
   dst.dims = VIDEO_SCALE_PACK(10, 5);
   cut.pos  = VIDEO_POS_PACK(9, 4);
   cut.dims = VIDEO_SCALE_PACK(1, 1);
   video_views_cut_source(&v, &dst, &cut, &out);
   CHECK(VIDEO_POS_X(out.pos) == 100 && VIDEO_POS_Y(out.pos) == 60);
   CHECK(VIDEO_SCALE_W(out.dims) == 10 && VIDEO_SCALE_H(out.dims) == 10);
   /* A one-pixel view stays one pixel */
   v.width  = 1;
   v.height = 1;
   dst.dims = VIDEO_SCALE_PACK(40, 40);
   cut.pos  = VIDEO_POS_PACK(39, 39);
   video_views_cut_source(&v, &dst, &cut, &out);
   CHECK(VIDEO_POS_X(out.pos) == 10 && VIDEO_POS_Y(out.pos) == 20);
   CHECK(VIDEO_SCALE_W(out.dims) == 1 && VIDEO_SCALE_H(out.dims) == 1);
}

static void test_cpu_compose(void)
{
   unsigned i, x, y;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_cpu_t cpu;
   static uint32_t frame[256 * 384];
   static uint32_t out[512 * 384];
   unsigned dims;
   float scale;
   bool ok = true;

   memset(&cpu, 0, sizeof(cpu));
   for (y = 0; y < 384; y++)
      for (x = 0; x < 256; x++)
         frame[y * 256 + x] = (y << 12) | (x << 1) | (y >= 192);

   map_ds(&map);
   memset(&p, 0, sizeof(p));
   p.map         = &map;
   p.dims        = VIDEO_SCALE_PACK(512, 768);
   p.stereo_mode = VIDEO_STEREO_MODE_2D;
   video_views_layout(&p, &l);
   scale = video_views_cpu_scale(&map, &l);
   CHECK(scale == 0.5f);
   dims  = video_views_cpu_dims(p.dims, scale);
   CHECK(dims == VIDEO_SCALE_PACK(256, 384));
   video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
         SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, scale, dims, out, 256);
   /* The screens stacked as they are packed: the frame itself */
   for (i = 0; i < 256 * 384; i++)
      if ((out[i] & 0xffffff) != (frame[i] & 0xffffff))
         ok = false;
   CHECK(ok);

   /* Side by side, full: each eye's half its own. */
   p.dims        = VIDEO_SCALE_PACK(512, 384);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
         SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f, p.dims, out, 512);
   /* Both halves show the top screen at their top left */
   CHECK((out[0] & 0xffffff) == (frame[0] & 0xffffff));
   CHECK((out[256] & 0xffffff) == (frame[0] & 0xffffff));

   /* Turned a quarter counter-clockwise, each view in its own place:
    * the top screen's right column read downward becomes its top row */
   p.dims        = VIDEO_SCALE_PACK(384, 512);
   p.stereo_mode = VIDEO_STEREO_MODE_2D;
   p.stretch     = true;
   p.rotation    = 1;
   video_views_layout(&p, &l);
   cpu.rot       = 1;
   memset(out, 0, sizeof(out));
   video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
         SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f, p.dims, out, 384);
   {
      video_views_rect_t r = l.placements[0].dst;
      int px = VIDEO_POS_X(r.pos), py = VIDEO_POS_Y(r.pos);
      unsigned rw = VIDEO_SCALE_W(r.dims), rh = VIDEO_SCALE_H(r.dims);
      /* Turned, the view stands taller than it is wide */
      CHECK(rw > 0 && rh > rw);
      /* Its top left is the view's top right; its bottom left the
       * view's top left */
      CHECK((out[(size_t)py * 384 + px] & 0xffffff)
            == (frame[255] & 0xffffff));
      CHECK((out[(size_t)(py + rh - 1) * 384 + px] & 0xffffff)
            == (frame[0] & 0xffffff));
   }
   cpu.rot       = 0;
   p.rotation    = 0;
   p.stretch     = false;

   /* Interlaced is composed at the screen's own size. */
   p.dims        = VIDEO_SCALE_PACK(512, 384);
   p.stereo_mode = VIDEO_STEREO_MODE_INTERLACED;
   video_views_layout(&p, &l);
   CHECK(video_views_cpu_scale(&map, &l) == 1.0f);
   video_views_cpu_free(&cpu);
}

/* A blank screen's place is cleared and nothing drawn in it. */
static void test_cpu_draw_blank(void)
{
   unsigned i, x, y;
   video_views_map_t map;
   video_views_layout_t l;
   video_views_cpu_t cpu;
   const video_views_rect_t *r;
   static uint32_t frame[256 * 384];
   static uint32_t out[1600 * 960];
   bool ok = true;

   memset(&cpu, 0, sizeof(cpu));
   for (i = 0; i < 256 * 384; i++)
      frame[i] = (i < 256 * 192) ? 0x336699 : 0xcc9966;
   for (i = 0; i < 1600 * 960; i++)
      out[i] = 0xffffffff;
   map_ds(&map);
   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
         SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f,
         VIDEO_SCALE_PACK(1600, 960), out, 1600);
   r = &l.placements[1].dst;
   for (y = 0; y < VIDEO_SCALE_H(r->dims); y++)
      for (x = 0; x < VIDEO_SCALE_W(r->dims); x++)
         if (out[(size_t)(VIDEO_POS_Y(r->pos) + y) * 1600
               + VIDEO_POS_X(r->pos) + x])
            ok = false;
   CHECK(ok);
   r = &l.placements[0].dst;
   CHECK((out[(size_t)(VIDEO_POS_Y(r->pos) + VIDEO_SCALE_H(r->dims) / 2)
            * 1600 + VIDEO_POS_X(r->pos) + VIDEO_SCALE_W(r->dims) / 2]
         & 0xffffff) == 0x336699);
   video_views_cpu_free(&cpu);
}

/* A blank inset is black over its base. */
static void test_cpu_draw_blank_inset(void)
{
   unsigned i, x, y;
   video_views_map_t map;
   video_views_layout_t l;
   video_views_cpu_t cpu;
   const video_views_rect_t *base, *in;
   static uint32_t frame[256 * 384];
   static uint32_t out[1600 * 960];
   bool black = true, around = true;

   memset(&cpu, 0, sizeof(cpu));
   for (i = 0; i < 256 * 384; i++)
      frame[i] = (i < 256 * 192) ? 0x336699 : 0xcc9966;
   map_ds_inset(&map);
   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
         SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f,
         VIDEO_SCALE_PACK(1600, 960), out, 1600);
   base = &l.placements[0].dst;
   in   = &l.placements[1].dst;
   CHECK(rect_is(in, 1120, 720, 320, 240));
   for (y = 0; y < VIDEO_SCALE_H(base->dims); y++)
      for (x = 0; x < VIDEO_SCALE_W(base->dims); x++)
      {
         int px     = VIDEO_POS_X(base->pos) + (int)x;
         int py     = VIDEO_POS_Y(base->pos) + (int)y;
         uint32_t c = out[(size_t)py * 1600 + px];
         if (     px >= VIDEO_POS_X(in->pos)
               && px <  VIDEO_POS_X(in->pos) + (int)VIDEO_SCALE_W(in->dims)
               && py >= VIDEO_POS_Y(in->pos)
               && py <  VIDEO_POS_Y(in->pos) + (int)VIDEO_SCALE_H(in->dims))
         {
            if (c)
               black = false;
         }
         else if ((c & 0xffffff) != 0x336699)
            around = false;
      }
   CHECK(black);
   CHECK(around);
   video_views_cpu_free(&cpu);
}

/* What no rectangle covers is black, what one covers is not written, and
 * the rows' padding is left alone. */
static void test_cpu_clear_around(void)
{
   enum { W = 61, H = 47, STRIDE = 64 };
   static uint32_t out[STRIDE * H];
   unsigned round, seed = 1;
   bool ok = true;

   for (round = 0; round < 2000; round++)
   {
      video_views_rect_t r[6];
      unsigned i;
      unsigned count = round % 7;
      int x, y;
      for (i = 0; i < count; i++)
      {
         unsigned left, top;
         seed      = seed * 1103515245u + 12345u;
         left      = (seed >> 16) % W;
         top       = (seed >> 22) % H;
         seed      = seed * 1103515245u + 12345u;
         r[i].pos  = VIDEO_POS_PACK(left, top);
         r[i].dims = VIDEO_SCALE_PACK(1 + (seed >> 16) % (W - left),
               1 + (seed >> 22) % (H - top));
      }
      memset(out, 0xa5, sizeof(out));
      video_views_cpu_clear_around(out, STRIDE, W, H, r, count, 0);
      for (y = 0; y < H; y++)
         for (x = 0; x < STRIDE; x++)
         {
            bool kept = x >= W;
            for (i = 0; i < count; i++)
               if (     x >= VIDEO_POS_X(r[i].pos)
                     && y >= VIDEO_POS_Y(r[i].pos)
                     && x <  VIDEO_POS_X(r[i].pos)
                        + (int)VIDEO_SCALE_W(r[i].dims)
                     && y <  VIDEO_POS_Y(r[i].pos)
                        + (int)VIDEO_SCALE_H(r[i].dims))
                  kept = true;
            if (out[y * STRIDE + x] != (kept ? 0xa5a5a5a5u : 0u))
               ok = false;
         }
   }
   CHECK(ok);
}

/* Over a surface that held something else, every layout composes to what
 * it does over a black one. */
static void test_cpu_compose_over(void)
{
   enum { W = 200, H = 150 };
   static uint32_t frame[256 * 384];
   static uint32_t black[W * H];
   static uint32_t over[W * H];
   unsigned i, layout, turn;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_cpu_t cpu;

   memset(&cpu, 0, sizeof(cpu));
   for (i = 0; i < 256 * 384; i++)
      frame[i] = 0xff000000u | (i * 2654435761u >> 8);
   for (layout = 0; layout < 2 * VIDEO_SCREEN_LAYOUT_LAST; layout++)
      for (turn = 0; turn < 2; turn++)
      {
         if (layout < VIDEO_SCREEN_LAYOUT_LAST)
            map_ds(&map);
         else
            map_ds_inset(&map);
         memset(&p, 0, sizeof(p));
         p.map            = &map;
         p.dims           = VIDEO_SCALE_PACK(W, H);
         p.screen_layout  = layout % VIDEO_SCREEN_LAYOUT_LAST;
         p.ratio          = 2.0f;
         p.gap            = 7;
         p.small_position = VIDEO_SMALL_POSITION_LEFT_TOP;
         p.rotation       = turn;
         cpu.rot          = turn;
         video_views_layout(&p, &l);
         memset(black, 0, sizeof(black));
         memset(over, 0xa5, sizeof(over));
         video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
               SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f, p.dims,
               black, W);
         video_views_cpu_compose(&cpu, &map, &l, frame, 256 * 4,
               SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, 1.0f, p.dims,
               over, W);
         CHECK(!memcmp(black, over, sizeof(over)));
      }
   video_views_cpu_free(&cpu);
}

/* A copy takes the placements in use and writes nothing past them. */
static void test_layout_copy(void)
{
   video_views_map_t map;
   video_views_layout_t l, copy;
   const unsigned char *b = (const unsigned char*)&copy;
   size_t i;
   bool past = true;

   map_ds(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   memset(&copy, 0xa5, sizeof(copy));
   video_views_layout_copy(&copy, &l);
   CHECK(video_views_layout_same(&copy, &l));
   for (i = VIDEO_VIEWS_LAYOUT_BYTES(2); i < sizeof(copy); i++)
      if (b[i] != 0xa5)
         past = false;
   CHECK(past);
   video_views_layout_clear(&copy);
   CHECK(!copy.num_placements && !copy.num_areas && !copy.offscreen);
   CHECK(!copy.turn && !copy.has_stacks);
   l.turn       = 3;
   l.has_stacks = true;
   memset(&copy, 0x5a, sizeof(copy));
   video_views_layout_copy(&copy, &l);
   CHECK(copy.turn == 3 && copy.has_stacks
         && video_views_layout_same(&copy, &l));
   past = true;
   for (i = VIDEO_VIEWS_LAYOUT_BYTES(2); i < sizeof(copy); i++)
      if (b[i] != 0x5a)
         past = false;
   CHECK(past);
}

/* Nothing drawn: composed at the window's size. */
static void test_cpu_scale_none(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   float scale;

   map_ds(&map);
   map.left_out = 0x3;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 0);
   CHECK(video_views_cpu_scale(&map, &l) == 1.0f);

   /* The only placement blank. */
   map.left_out = 0x2;
   map.blank    = 0x1;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 1);
   scale = video_views_cpu_scale(&map, &l);
   CHECK(scale == 1.0f);
   CHECK(video_views_cpu_dims(VIDEO_SCALE_PACK(1600, 960), scale)
         == VIDEO_SCALE_PACK(1600, 960));
}

/* Odd-rotated non-square view picks the 1:1 composed scale, not the
 * unswapped source axis. */
static void test_views_cpu_odd_rot_scale(void)
{
   unsigned x, y;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_cpu_t cpu;
   static uint32_t frame[320 * 240];
   static uint32_t out[240 * 320];
   float scale;
   unsigned dims;
   bool ok = true;

   memset(&cpu, 0, sizeof(cpu));
   memset(&map, 0, sizeof(map));
   map.num_views      = 1;
   map.num_screens    = 1;
   map.views[0].width  = 320;
   map.views[0].height = 240;
   map.views[0].screen = 0;

   for (y = 0; y < 240; y++)
      for (x = 0; x < 320; x++)
         frame[y * 320 + x] = (y << 12) | (x << 1);

   memset(&p, 0, sizeof(p));
   p.map             = &map;
   p.dims            = VIDEO_SCALE_PACK(480, 640);
   p.stereo_mode     = VIDEO_STEREO_MODE_2D;
   p.layout_rotation = 1;
   video_views_layout(&p, &l);
   CHECK(l.turn == 1);
   CHECK(l.num_placements == 1);
   CHECK(l.placements[0].dst.dims == VIDEO_SCALE_PACK(480, 640));

   scale = video_views_cpu_scale(&map, &l);
   CHECK(scale == 0.5f);
   dims  = video_views_cpu_dims(p.dims, scale);
   CHECK(dims == VIDEO_SCALE_PACK(240, 320));

   cpu.rot = l.turn;
   memset(out, 0, sizeof(out));
   if (dims == VIDEO_SCALE_PACK(240, 320))
   {
      video_views_cpu_compose(&cpu, &map, &l, frame, 320 * 4,
            SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, scale, dims, out, 240);
      for (y = 0; y < 320; y++)
         for (x = 0; x < 240; x++)
            if ((out[y * 240 + x] & 0xffffff)
                  != (frame[x * 320 + (319 - y)] & 0xffffff))
               ok = false;
      CHECK(ok);
   }

   /* Base rotation without layout turn, and net-0 cancellation */
   p.dims            = VIDEO_SCALE_PACK(480, 640);
   p.rotation        = 1;
   p.layout_rotation = 0;
   video_views_layout(&p, &l);
   CHECK(l.turn == 0);
   scale = video_views_cpu_scale_rot(&map, &l, 1);
   CHECK(scale == 0.5f);
   dims  = video_views_cpu_dims(p.dims, scale);
   CHECK(dims == VIDEO_SCALE_PACK(240, 320));
   cpu.rot = 1;
   memset(out, 0, sizeof(out));
   ok = true;
   if (dims == VIDEO_SCALE_PACK(240, 320))
   {
      video_views_cpu_compose(&cpu, &map, &l, frame, 320 * 4,
            SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, scale, dims, out, 240);
      for (y = 0; y < 320; y++)
         for (x = 0; x < 240; x++)
            if ((out[y * 240 + x] & 0xffffff)
                  != (frame[x * 320 + (319 - y)] & 0xffffff))
               ok = false;
      CHECK(ok);
   }

   p.dims            = VIDEO_SCALE_PACK(640, 480);
   p.rotation        = 1;
   p.layout_rotation = 3;
   video_views_layout(&p, &l);
   CHECK(l.turn == 3);
   scale = video_views_cpu_scale_rot(&map, &l, (1 + l.turn) & 3u);
   CHECK(scale == 0.5f);
   dims  = video_views_cpu_dims(p.dims, scale);
   CHECK(dims == VIDEO_SCALE_PACK(320, 240));
   cpu.rot = (1 + l.turn) & 3u;
   memset(out, 0, sizeof(out));
   ok = true;
   if (dims == VIDEO_SCALE_PACK(320, 240))
   {
      video_views_cpu_compose(&cpu, &map, &l, frame, 320 * 4,
            SCALER_FMT_ARGB8888, SCALER_TYPE_POINT, scale, dims, out, 320);
      for (y = 0; y < 240; y++)
         for (x = 0; x < 320; x++)
            if ((out[y * 320 + x] & 0xffffff)
                  != (frame[y * 320 + x] & 0xffffff))
               ok = false;
      CHECK(ok);
   }

   p.rotation        = 0;
   p.layout_rotation = 1;
   p.dims            = VIDEO_SCALE_PACK(240, 320);
   video_views_layout(&p, &l);
   scale  = video_views_cpu_scale(&map, &l);
   CHECK(scale == 1.0f);
   dims   = video_views_cpu_dims(p.dims, scale);
   CHECK(dims == VIDEO_SCALE_PACK(240, 320));
   video_views_cpu_free(&cpu);
}

/* At its own size a view is turned, or cut, straight into the surface:
 * every pixel the view's, none past the cut, and no buffer made aside. */
static void test_cpu_own_size(void)
{
   enum { VW = 301, VH = 37, PITCH = 320, W = 320, H = 320 };
   static uint32_t frame[PITCH * (VH + 2)];
   static uint32_t out[W * H];
   unsigned i, x, y, rot, cut565;

   for (rot = 0; rot < 4; rot++)
      for (cut565 = 0; cut565 < 4; cut565++)
      {
         video_views_cpu_t cpu;
         struct retro_video_view v;
         video_views_rect_t dst, cut;
         bool is565  = (cut565 & 1) != 0;
         bool ok     = true;
         unsigned tw = (rot & 1) ? VH : VW;
         unsigned th = (rot & 1) ? VW : VH;
         int l       = (cut565 & 2) ? 5 : 0;
         int t       = (cut565 & 2) ? 3 : 0;
         int r       = (cut565 & 2) ? 7 : 0;

         memset(&cpu, 0, sizeof(cpu));
         memset(&v, 0, sizeof(v));
         v.x      = 2;
         v.y      = 1;
         v.width  = VW;
         v.height = VH;
         cpu.rot  = rot;
         dst.pos  = VIDEO_POS_PACK(4, 6);
         dst.dims = VIDEO_SCALE_PACK(tw, th);
         cut.pos  = VIDEO_POS_PACK(4 + l, 6 + t);
         cut.dims = VIDEO_SCALE_PACK(tw - l - r, th - t);
         for (i = 0; i < PITCH * (VH + 2); i++)
            if (is565)
               ((uint16_t*)frame)[i] = (uint16_t)(i * 40503u);
            else
               frame[i] = 0xff000000u | (i * 2654435761u >> 8);
         for (i = 0; i < W * H; i++)
            out[i] = 0x12345678;
         CHECK(video_views_cpu_draw_view(&cpu,
                  is565 ? SCALER_FMT_RGB565 : SCALER_FMT_ARGB8888,
                  SCALER_TYPE_BILINEAR, &v, frame,
                  PITCH * (is565 ? 2 : 4), (uint8_t*)out, W * 4,
                  &dst, &cut));
         for (y = 0; y < H; y++)
            for (x = 0; x < W; x++)
            {
               uint32_t want = 0x12345678;
               int ox = (int)x - 4, oy = (int)y - 6;
               if (     ox >= l && oy >= t
                     && ox < (int)tw - r && oy < (int)th)
               {
                  int sx = ox, sy = oy;
                  if (rot == 1)
                  {
                     sx = VW - 1 - oy;
                     sy = ox;
                  }
                  else if (rot == 2)
                  {
                     sx = VW - 1 - ox;
                     sy = VH - 1 - oy;
                  }
                  else if (rot == 3)
                  {
                     sx = oy;
                     sy = VH - 1 - ox;
                  }
                  i = (unsigned)((sy + 1) * PITCH + sx + 2);
                  if (is565)
                  {
                     uint32_t c = ((uint16_t*)frame)[i];
                     uint32_t cr = c >> 11, cg = (c >> 5) & 63, cb = c & 31;
                     want = 0xff000000u
                        | ((cr << 3 | cr >> 2) << 16)
                        | ((cg << 2 | cg >> 4) << 8)
                        |  (cb << 3 | cb >> 2);
                  }
                  else
                     want = frame[i];
               }
               if (out[y * W + x] != want)
                  ok = false;
            }
         CHECK(ok);
         CHECK(!cpu.turned);
         video_views_cpu_free(&cpu);
      }
}

/* One the surface cuts is scaled as the whole is, only the part shown */
static void test_cpu_scaled_cut(void)
{
   enum { VW = 64, VH = 48, W = 240, H = 240 };
   static uint32_t frame[VW * VH];
   static uint32_t whole[W * H];
   static uint32_t out[W * H];
   unsigned i, x, y, n;
   for (i = 0; i < VW * VH; i++)
      frame[i] = i * 2654435761u;
   for (n = 0; n < 16; n++)
   {
      video_views_cpu_t cpu;
      struct retro_video_view v;
      video_views_rect_t dst, cut;
      bool ok = true;
      enum scaler_type type   = (n & 1) ? SCALER_TYPE_BILINEAR
         : SCALER_TYPE_POINT;
      enum scaler_pix_fmt fmt = (n & 2) ? SCALER_FMT_RGB565
         : SCALER_FMT_ARGB8888;
      unsigned pitch          = VW * ((n & 2) ? 2 : 4);
      memset(&cpu, 0, sizeof(cpu));
      memset(&v, 0, sizeof(v));
      v.width  = VW;
      v.height = VH;
      cpu.rot  = n >> 2;
      dst.pos  = VIDEO_POS_PACK(5, 3);
      dst.dims = (n >> 2 & 1) ? VIDEO_SCALE_PACK(149, 211)
         : VIDEO_SCALE_PACK(211, 149);
      for (i = 0; i < W * H; i++)
         whole[i] = out[i] = 0x12345678;
      CHECK(video_views_cpu_draw_view(&cpu, fmt, type, &v, frame, pitch,
               (uint8_t*)whole, W * 4, &dst, &dst));
      cut.pos  = VIDEO_POS_PACK(22, 14);
      cut.dims = VIDEO_SCALE_PACK(101, 98);
      CHECK(video_views_cpu_draw_view(&cpu, fmt, type, &v, frame, pitch,
               (uint8_t*)out, W * 4, &dst, &cut));
      for (y = 0; y < H; y++)
         for (x = 0; x < W; x++)
            if (out[y * W + x] != ((x >= 22 && x < 123 && y >= 14 && y < 112)
                     ? whole[y * W + x] : 0x12345678))
               ok = false;
      CHECK(ok);
      /* The whole's scaler, not one more, and a row turned at most */
      CHECK(cpu.next == 1);
      CHECK(cpu.turned_size <= VW * 4);
      video_views_cpu_free(&cpu);
   }
}

/* Interlaced, its eyes' rows drawn in place, and anaglyph, blended a band
 * at a time, are what a whole canvas of both eyes gives, over whatever
 * the surface held, and hold no more than a band */
static void test_cpu_eyes(unsigned stereo_mode)
{
   enum { W = 211, H = 149 };
   static uint32_t frame[1024 * 1024];
   static uint32_t canvas[2 * W * H];
   static uint32_t want[W * H];
   static uint32_t out[W * H];
   unsigned i, n;
   unsigned drawn = 0;
   for (i = 0; i < 1024 * 1024; i++)
      frame[i] = 0xff000000u | (i * 2654435761u >> 8);
   for (n = 0; n < 4 * 4 * 3 * VIDEO_SCREEN_LAYOUT_LAST; n++)
   {
      video_views_map_t map;
      video_views_layout_params_t p;
      video_views_layout_t l;
      video_views_cpu_t cpu;
      enum scaler_type type   = (n & 1) ? SCALER_TYPE_BILINEAR
         : SCALER_TYPE_POINT;
      enum scaler_pix_fmt fmt = (n & 2) ? SCALER_FMT_RGB565
         : SCALER_FMT_ARGB8888;
      unsigned layout         = n / 48;
      unsigned kind           = n / 16 % 3;
      memset(&cpu, 0, sizeof(cpu));
      map_3ds(&map);
      if (kind == 1)
         map.blank |= 2;
      memset(&p, 0, sizeof(p));
      p.map             = &map;
      p.dims            = VIDEO_SCALE_PACK(W, H - (kind == 2));
      p.stereo_mode     = stereo_mode;
      p.screen_layout   = layout;
      p.ratio           = 2.0f;
      p.layout_rotation = n >> 2 & 3;
      video_views_layout(&p, &l);
      CHECK(l.offscreen && video_views_cpu_ready(&cpu, &l, p.dims));
      CHECK(cpu.canvas_size == (stereo_mode == VIDEO_STEREO_MODE_ANAGLYPH
               ? 2 * W * VIDEO_VIEWS_CPU_BAND * sizeof(uint32_t) : 0));
      cpu.rot           = l.turn;
      /* The second view a see-through inset, over the first's edge */
      cpu.translucent   = kind == 2;
      for (i = 0; kind == 2 && i < l.num_placements; i++)
         if (l.placements[i].view == 1)
         {
            l.placements[i].flags   |= VIDEO_VIEWS_PLACEMENT_INSET
               | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(n & 1 ? 90u : 200u);
            l.placements[i].dst.pos  = VIDEO_POS_PACK(
                  VIDEO_POS_X(l.placements[i].dst.pos) - 9,
                  VIDEO_POS_Y(l.placements[i].dst.pos) - 21);
         }
      memset(want, 0xa5, sizeof(want));
      memset(out, 0xa5, sizeof(out));
      video_views_cpu_draw_placements(&cpu, &map, &l, frame, 2048 * 2,
            fmt, type, 1.0f, p.dims, true, canvas, 2 * W);
      video_views_blend_xrgb8888(canvas, 2 * W, want, W, p.dims,
            l.stereo_mode);
      video_views_cpu_compose(&cpu, &map, &l, frame, 2048 * 2, fmt, type,
            1.0f, p.dims, out, W);
      CHECK(!memcmp(want, out, sizeof(out)));
      CHECK(!cpu.lines && !cpu.rows && !cpu.top);
      for (i = 0; i < W * 2; i++)
         if (out[(H / 2) * W + i] & 0xffffff)
            drawn++;
      video_views_cpu_free(&cpu);
   }
   CHECK(drawn > 0);
}

/* A translucent view is the solid one mixed into what is there, pixel by
 * pixel, and a blank one is black so mixed; past its part, and between
 * an interlaced eye's rows, nothing is written. */
static void test_cpu_translucent(void)
{
   enum { W = 97, H = 131 };
   static uint32_t frame[64 * 64];
   static uint32_t solid[W * H];
   static uint32_t back[W * H];
   static uint32_t out[W * H];
   unsigned i, n;
   for (i = 0; i < 64 * 64; i++)
      frame[i] = i * 2654435761u >> 8;
   for (i = 0; i < W * H; i++)
      back[i] = (i + 7) * 2246822519u >> 8;
   for (n = 0; n < 2 * 3 * 4 * 2 * 9; n++)
   {
      video_views_cpu_t cpu;
      struct retro_video_view v;
      video_views_rect_t dst, cut;
      unsigned bad   = 0;
      unsigned alpha = (n * 37 + 1) % 255;
      bool blank     = n % 9 == 8;
      unsigned odd   = n % 9 & 1;
      memset(&cpu, 0, sizeof(cpu));
      memset(&v, 0, sizeof(v));
      v.x = 3; v.y = 5; v.width = 40; v.height = 30;
      cpu.lines = n / 18 % 3;
      cpu.rot   = n / 54 % 4;
      dst.pos   = VIDEO_POS_PACK(-5, (int)odd - 4);
      dst.dims  = VIDEO_SCALE_PACK(90, 120);
      cut.pos   = VIDEO_POS_PACK(2, odd + n % 5);
      cut.dims  = VIDEO_SCALE_PACK(71, 1 + n * 7 % 110);
      memcpy(out, back, sizeof(out));
      memcpy(solid, back, sizeof(solid));
      if (blank)
         video_views_cpu_black(solid, W, &cut, cpu.lines);
      else
         CHECK(video_views_cpu_draw_view(&cpu, SCALER_FMT_ARGB8888,
                  n / 9 & 1 ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT, &v,
                  frame, 64 * 4, (uint8_t*)solid, W * 4, &dst, &cut));
      CHECK(video_views_cpu_blend(&cpu, SCALER_FMT_ARGB8888,
               n / 9 & 1 ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT,
               blank ? NULL : &v, frame, 64 * 4, out, W, &dst, &cut,
               alpha));
      for (i = 0; i < W * H; i++)
      {
         unsigned c;
         int x = (int)(i % W);
         int y = (int)(i / W);
         if (     x < 2 || x >= 73 || y < VIDEO_POS_Y(cut.pos)
               || y >= VIDEO_POS_Y(cut.pos) + (int)VIDEO_SCALE_H(cut.dims)
               || (cpu.lines && (y & 1) != (int)cpu.lines - 1))
         {
            bad += out[i] != back[i];
            continue;
         }
         for (c = 0; c < 24; c += 8)
         {
            double a    = alpha / 256.0;
            double want = (back[i] >> c & 0xff) * (1 - a)
               + (solid[i] >> c & 0xff) * a;
            double off  = want - (out[i] >> c & 0xff);
            bad += off < -0.01 || off > 1.01;
         }
      }
      CHECK(!bad);
      video_views_cpu_free(&cpu);
   }
}

/* The CPU drivers' blend of a canvas's halves. */
static void test_blend(void)
{
   /* Two 2x2 halves side by side, and an output wider than the eye. */
   uint32_t canvas[2 * 4];
   uint32_t out[2 * 3];
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      canvas[i * 4 + 0] = 0xffffff;
      canvas[i * 4 + 1] = 0x000000;
      canvas[i * 4 + 2] = 0x000000;
      canvas[i * 4 + 3] = 0xffffff;
   }
   for (i = 0; i < 6; i++)
      out[i] = 0x123456;

   video_views_blend_xrgb8888(canvas, 4, out, 3, VIDEO_SCALE_PACK(2, 2),
         VIDEO_STEREO_MODE_ANAGLYPH);
   /* White left only is red, white right only cyan. */
   CHECK(out[0] == 0xff0000 && out[1] == 0x00ffff);
   CHECK(out[3] == 0xff0000 && out[4] == 0x00ffff);
   /* Past the eye's width is left alone. */
   CHECK(out[2] == 0x123456 && out[5] == 0x123456);

   canvas[4] = 0x0000ff;
   canvas[6] = 0x00ff00;
   video_views_blend_xrgb8888(canvas, 4, out, 3, VIDEO_SCALE_PACK(2, 2),
         VIDEO_STEREO_MODE_INTERLACED);
   /* Row 0 from the left half, row 1 from the right. */
   CHECK(out[0] == 0xffffff && out[1] == 0x000000);
   CHECK(out[3] == 0x00ff00 && out[4] == 0xffffff);
}

/* A row of any length is its pixels blended one by one, with vectors or
 * without, each within one step of the shaders' matrix */
static void test_cpu_anaglyph(void)
{
   enum { W = 67 };
   static const float m[3][6] = {
      {  0.456100f,   0.500484f,   0.176381f,
        -0.0434706f, -0.0879388f, -0.00155529f },
      { -0.0400822f, -0.0378246f, -0.0157589f,
         0.378476f,   0.73364f,   -0.0184503f },
      { -0.0152161f, -0.0205971f, -0.00546856f,
        -0.0721527f, -0.112961f,   1.2264f }
   };
   uint32_t canvas[2 * W];
   uint32_t row[W + 1];
   uint32_t seed = 1;
   unsigned n, w, x, k;
   for (n = 0; n < 2000; n++)
   {
      w = n % W + 1;
      for (x = 0; x < 2 * w; x++)
      {
         seed      = seed * 1664525u + 1013904223u;
         canvas[x] = seed ^ (seed >> 15);
         /* The ends of the range, which clamp */
         if (n & 1)
            canvas[x] = ((seed >> 24) & 1 ? 0xff0000ffu : 0)
               | ((seed >> 25) & 1 ? 0xff00u : 0)
               | ((seed >> 26) & 1 ? 0xff0000u : 0);
      }
      row[w] = 0x123456;
      video_views_blend_xrgb8888(canvas, 2 * w, row, w,
            VIDEO_SCALE_PACK(w, 1), VIDEO_STEREO_MODE_ANAGLYPH);
      CHECK(row[w] == 0x123456);
      for (x = 0; x < w; x++)
      {
         uint32_t one[2];
         uint32_t px;
         one[0] = canvas[x];
         one[1] = canvas[w + x];
         video_views_blend_xrgb8888(one, 2, &px, 1, VIDEO_SCALE_PACK(1, 1),
               VIDEO_STEREO_MODE_ANAGLYPH);
         CHECK(px == row[x] && !(px >> 24));
         for (k = 0; k < 3; k++)
         {
            float v = m[k][0] * ((one[0] >> 16) & 0xff)
                    + m[k][1] * ((one[0] >>  8) & 0xff)
                    + m[k][2] * ( one[0]        & 0xff)
                    + m[k][3] * ((one[1] >> 16) & 0xff)
                    + m[k][4] * ((one[1] >>  8) & 0xff)
                    + m[k][5] * ( one[1]        & 0xff);
            float d = (float)((px >> (16 - 8 * k)) & 0xff);
            v       = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v;
            CHECK(d - v < 0.55f && v - d < 0.55f);
         }
      }
   }
}

/* ---- the compositor, instantiated over fakes ---- */

typedef struct fake_target
{
   int made;
} fake_target_t;

typedef struct fake_ctx
{
   int tag;
} fake_ctx_t;

static const fake_ctx_t fake_ctx = { 42 };
static int bad_ctx;

#define MAX_DRAWS 32
static struct
{
   char kind;             /* D direct, P pass, A alpha, F fill, I image */
   int view;              /* -1: a pass; an image's screen */
   fake_chain_t *chain;
   video_views_rect_t dst, cut;
   int again;
   int nearest;
   unsigned alpha;
   unsigned flags;
   bool argb;
   float src_x;
} draws[MAX_DRAWS];
static int num_draws;
static unsigned fake_draw_alpha = 255;
/* Presets' first, then stock */
static fake_chain_t chain_objs[RETRO_VIDEO_VIEWS_MAX * 2];

static void *fake_stock(fake_drv_t *d, bool nearest)
{
   if (d->stock_fail)
      return NULL;
   d->last_nearest = nearest ? 1 : 0;
   return &chain_objs[RETRO_VIDEO_VIEWS_MAX
         + (d->stock_made++ % RETRO_VIDEO_VIEWS_MAX)];
}

static void fake_sync(fake_drv_t *d, fake_chain_t *c)
{
   int i;
   d->synced++;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (c == &chain_objs[i])
         return;
   d->synced_other++;
}

static void fake_direct(fake_drv_t *d, const fake_ctx_t *x, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind  = 'D';
   draws[num_draws].view  = (int)view;
   draws[num_draws].chain = NULL;
   draws[num_draws].dst   = *dst;
   draws[num_draws].cut   = *cut;
   draws[num_draws].again = 0;
   draws[num_draws].nearest = nearest ? 1 : 0;
   draws[num_draws].alpha = fake_draw_alpha;
   num_draws++;
}

static void fake_pass(fake_drv_t *d, const fake_ctx_t *x, fake_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool again)
{
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind  = 'P';
   draws[num_draws].view  = -1;
   draws[num_draws].chain = c;
   draws[num_draws].dst   = *dst;
   draws[num_draws].cut   = *cut;
   draws[num_draws].again = again ? 1 : 0;
   num_draws++;
}

static void fake_alpha(fake_drv_t *d, const fake_ctx_t *x, unsigned alpha)
{
   fake_draw_alpha = alpha;
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind  = 'A';
   draws[num_draws].alpha = alpha;
   num_draws++;
}

static void fake_fill(fake_drv_t *d, const fake_ctx_t *x,
      const video_views_rect_t *cut, unsigned alpha)
{
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind  = 'F';
   draws[num_draws].cut   = *cut;
   draws[num_draws].alpha = alpha;
   num_draws++;
}

static const video_views_map_t *fake_image_map(fake_drv_t *d,
      const fake_ctx_t *x)
{
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   return fake_map;
}

static void fake_image(fake_drv_t *d, const fake_ctx_t *x, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, fake_chain_t *chain)
{
   (void)d;
   if (x != &fake_ctx)
      bad_ctx++;
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind    = 'I';
   draws[num_draws].view    = (int)screen;
   draws[num_draws].chain   = chain;
   draws[num_draws].dst     = *dst;
   draws[num_draws].cut     = *cut;
   draws[num_draws].nearest = nearest ? 1 : 0;
   num_draws++;
}

static void fake_views_compose(fake_drv_t *d, const fake_ctx_t *x,
      const video_views_placement_t *p, const video_views_rect_t *dst,
      const video_views_rect_t *cut, fake_chain_t *chain, bool nearest,
      bool again)
{
   bool layer = (p->flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
   bool image = (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0;
   if (layer && chain)
      fake_pass(d, x, chain, dst, cut, again);
   if (num_draws >= MAX_DRAWS)
      return;
   draws[num_draws].kind    = !layer ? 'R'
      : (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK) ? 'K' : 'B';
   draws[num_draws].view    = (int)p->view;
   draws[num_draws].flags   = p->flags;
   draws[num_draws].chain   = chain;
   draws[num_draws].dst     = *dst;
   draws[num_draws].cut     = *cut;
   draws[num_draws].nearest = nearest;
   draws[num_draws].again   = again;
   draws[num_draws].alpha   = fake_draw_alpha;
   draws[num_draws].src_x   = (p->flags & VIDEO_VIEWS_PLACEMENT_CUT)
      ? p->src.x : 0.0f;
   draws[num_draws].argb    = image && !(p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
      && (x == &fake_ctx) && (fake_map->image_argb & (1u << p->view));
   num_draws++;
}

/* The calls logged, one letter each, are @want */
static int t_calls_are(const char *want)
{
   int i;
   if ((int)strlen(want) != num_draws)
      return 0;
   for (i = 0; i < num_draws; i++)
      if (draws[i].kind != want[i])
         return 0;
   return 1;
}

static bool fake_make(fake_drv_t *d, fake_target_t *t, unsigned dims)
{
   (void)dims;
   d->made++;
   t->made = !d->make_fails;
   return !d->make_fails;
}

static bool fake_retire(fake_drv_t *d, fake_target_t *t)
{
   if (d->retire_refuses)
      return false;
   d->retired++;
   t->made = 0;
   return true;
}

static bool fake_retire_chain(fake_drv_t *d, fake_chain_t *c)
{
   (void)c;
   if (d->chain_refuses)
      return false;
   d->chains_retired++;
   return true;
}

static bool fake_own_retire(fake_drv_t *d, fake_chain_t *c, unsigned slot,
      int gen)
{
   (void)slot;
   if (d->own_refuses)
      return false;
   d->own_retired++;
   d->own_last     = c;
   d->own_last_gen = gen;
   return true;
}

static void fake_own_free(fake_drv_t *d, fake_chain_t *c)
{
   d->own_freed++;
   d->own_last = c;
}

static fake_chain_t *fake_own_clone(fake_drv_t *d, fake_chain_t *tpl)
{
   d->clone_tpl = tpl;
   if (d->clone_fails)
      return NULL;
   return &clone_objs[d->own_cloned++ % RETRO_VIDEO_SCREENS_MAX];
}

static fake_chain_t *fake_image_create(fake_drv_t *d, unsigned screen,
      bool xr)
{
   d->image_made++;
   d->image_last_xr = xr ? 1 : 0;
   return d->image_fails ? NULL : &image_objs[screen];
}

static bool fake_image_later(fake_drv_t *d)
{
   d->images_asked++;
   return d->images_later != 0;
}

#define VV_FN(name)                     fake_vv_##name
#define VV_DRV                          fake_drv_t
#define VV_CHAIN                        fake_chain_t
#define VV_PER_SCREEN
#define VV_CREATE_STOCK(drv, n)         fake_stock(drv, n)
#define VV_RETIRE_CHAIN(drv, c)         fake_retire_chain(drv, c)
#define VV_SYNC_PARAMS(drv, c)          fake_sync(drv, c)
#define VV_DRAW                         fake_ctx_t
#define VV_DIRECT(drv, x, v, dst, cut, n) fake_direct(drv, x, v, dst, cut, n)
#define VV_PASS(drv, x, c, dst, cut, a) fake_pass(drv, x, c, dst, cut, a)
#define VV_COMPOSE                     fake_views_compose
#define VV_ALPHA(drv, x, a)             fake_alpha(drv, x, a)
#define VV_FILL(drv, x, cut, a)         fake_fill(drv, x, cut, a)
#define VV_IMAGE_MAP(drv, x)            fake_image_map(drv, x)
#define VV_IMAGE(drv, x, s, dst, cut, n, c) \
      fake_image(drv, x, s, dst, cut, n, c)
#define VV_TARGET                       fake_target_t
#define VV_TARGET_MAKE(drv, t, dims)    fake_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        fake_retire(drv, t)
#define VV_OWN_RETIRE(drv, c, s, g)     fake_own_retire(drv, c, s, g)
#define VV_OWN_FREE(drv, c)             fake_own_free(drv, c)
#define VV_OWN_CLONE(drv, t)            fake_own_clone(drv, t)
#define VV_OWN_HELD(drv, t)             fake_own_held(drv, t)
#define VV_WINDOWS
#define VV_IMAGE_CREATE(drv, s, xr)     fake_image_create(drv, s, xr)
#define VV_IMAGE_LATER(drv)             fake_image_later(drv)
#define VV_ROWS_UP
static void fake_own_held(fake_drv_t *d, video_views_own_tally_t *tally);
#include "gfx/video_views_draw.h"
#ifdef VV_COMPOSE
#error VV_COMPOSE must not leak into the other instances
#endif

static void fake_own_held(fake_drv_t *d, video_views_own_tally_t *tally)
{
   if (d->held_gen)
      fake_vv_own_hold(tally, (unsigned)d->held_slot, d->held_gen);
}

/* The same driver without the alpha, fill, image and own-chain hooks,
 * and without screens' own choices, as the drivers that keep no own
 * chains */
#define VV_FN(name)                     plain_vv_##name
#define VV_DRV                          fake_drv_t
#define VV_CHAIN                        fake_chain_t
#define VV_CREATE_STOCK(drv, n)         fake_stock(drv, n)
#define VV_SYNC_PARAMS(drv, c)          fake_sync(drv, c)
#define VV_DRAW                         fake_ctx_t
#define VV_DIRECT(drv, x, v, dst, cut, n) fake_direct(drv, x, v, dst, cut, n)
#define VV_PASS(drv, x, c, dst, cut, a) fake_pass(drv, x, c, dst, cut, a)
#define VV_TARGET                       fake_target_t
#define VV_TARGET_MAKE(drv, t, dims)    fake_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        fake_retire(drv, t)
#define VV_ROWS_UP
#include "gfx/video_views_draw.h"

/* A driver that picks the stock sampler per draw */
#define VV_FN(name)                     atdraw_vv_##name
#define VV_DRV                          fake_drv_t
#define VV_CHAIN                        fake_chain_t
#define VV_PER_SCREEN
#define VV_STOCK_FILTER_AT_DRAW
#define VV_CREATE_STOCK(drv, n)         fake_stock(drv, n)
#define VV_SYNC_PARAMS(drv, c)          fake_sync(drv, c)
#define VV_DRAW                         fake_ctx_t
#define VV_DIRECT(drv, x, v, dst, cut, n) fake_direct(drv, x, v, dst, cut, n)
#define VV_PASS(drv, x, c, dst, cut, a) fake_pass(drv, x, c, dst, cut, a)
#define VV_TARGET                       fake_target_t
#define VV_TARGET_MAKE(drv, t, dims)    fake_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        fake_retire(drv, t)
#define VV_OWN_RETIRE(drv, c, s, g)     fake_own_retire(drv, c, s, g)
#define VV_OWN_FREE(drv, c)             fake_own_free(drv, c)
#define VV_OWN_CLONE(drv, t)            fake_own_clone(drv, t)
#define VV_IMAGE_CREATE(drv, s, xr)     fake_image_create(drv, s, xr)
#define VV_IMAGE_LATER(drv)             fake_image_later(drv)
#include "gfx/video_views_draw.h"

static void layout_3ds(video_views_map_t *map, video_views_layout_t *l,
      unsigned w, unsigned h, unsigned mode)
{
   video_views_layout_params_t p;
   map_3ds(map);
   params_init(&p, map, w, h);
   p.stereo_mode = mode;
   video_views_layout(&p, l);
}

static void test_pick_chains(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_SBS_FULL);
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   set.count = 3;

   /* Stock chains made on first use, once each, and nothing synced. */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(d.stock_made == 3 && d.synced == 0);
   CHECK(chains[0] && chains[1] && chains[2] && chains[0] != chains[1]);
   CHECK(rect_is(&rects[1], 800, 0, 800, 480));
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(d.stock_made == 3);

   /* The left area only: the right eye isn't drawn, so has no chain. */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, false, full, chains,
            rects, &picks));
   CHECK(chains[0] && !chains[1] && chains[2]);

   /* Preset chains are the driver's: none made here, each synced. */
   CHECK(!fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   set.preset[0] = &chain_objs[0];
   set.preset[1] = &chain_objs[1];
   set.preset[2] = &chain_objs[2];
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(d.synced == 3 && chains[2] == &chain_objs[2] && d.stock_made == 3);
   CHECK(!video_views_chains_behind(&set, &map));

   /* A frame queued before the count shrank: behind, so it keeps the
    * last FALLBACK. */
   set.count = 2;
   CHECK(!fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(video_views_chains_behind(&set, &map));

   /* A stock chain that can't be made is not tried every frame. */
   memset(&set, 0, sizeof(set));
   set.count    = 3;
   d.stock_fail = 1;
   CHECK(!fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(set.stock_failed);
   d.stock_fail = 0;
   CHECK(!fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(d.stock_made == 3);
}

/* Three views on screens 0-2 side by side, each with a preset chain */
static void t_three_set(video_views_map_t *map, video_views_layout_t *l,
      video_views_chains_t *set, fake_drv_t *d)
{
   map_three(map);
   t_side_layout(map, VIDEO_STEREO_MODE_2D, l);
   memset(set, 0, sizeof(*set));
   memset(d, 0, sizeof(*d));
   set->count     = 3;
   set->preset[0] = &chain_objs[0];
   set->preset[1] = &chain_objs[1];
   set->preset[2] = &chain_objs[2];
}

/* Screen @s takes the file in @slot at @gen. */
static void t_own(video_views_map_t *map, unsigned s, unsigned slot, int gen)
{
   map->own              |= 1u << s;
   map->own_slot         &= ~(0xfu << (s * 4));
   map->own_slot         |= slot << (s * 4);
   map->own_gen[slot]     = gen;
   map->own_preset[slot]  = (const struct video_shader*)&t_own_preset;
}

/* View @i's own chain @c, as built from @slot at @gen. */
static void t_own_built(video_views_chains_t *set, unsigned i,
      fake_chain_t *c, unsigned slot, int gen)
{
   set->own[i]      = c;
   set->own_slot[i] = (uint8_t)slot;
   set->own_gen[i]  = gen;
}

/* Each view takes its screen's choice: None drawn stock in its Filter,
 * Same as Game through the preset without it, a file through its own
 * chain. With the game drawn stock every Same as Game view is too,
 * each in its own Filter. */
static void test_pick_chains_per_view(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *none;
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   map.unshaded = 0x2;
   map.nearest  = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[2] == &chain_objs[2]);
   CHECK(chains[1] && chains[1] == set.stock[1] && !set.stock[0]);
   CHECK(picks.stocked == 0x2 && picks.nearest == 0x2);
   CHECK(d.synced == 2 && d.stock_made == 1 && d.last_nearest == 1);
   CHECK(set.drew_preset == 0x5);
   none = chains[1];

   /* Shaders off */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[0] && chains[0] == set.stock[0] && chains[1] == none
         && chains[2] && chains[2] == set.stock[2]);
   CHECK(picks.stocked == 0x7 && picks.nearest == 0x7);
   CHECK(d.synced == 2 && d.stock_made == 3 && !set.drew_preset);

   /* On again: the None screen as it was */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[1] == none
         && chains[2] == &chain_objs[2]);
   CHECK(picks.stocked == 0x2 && picks.nearest == 0x2);
   CHECK(d.stock_made == 3 && !d.chains_retired && set.drew_preset == 0x5);

   /* Screen 2's file, built for its slot and generation: its own chain
    * in its Filter, never synced */
   t_own(&map, 2, 3, 7);
   t_own_built(&set, 2, &own_objs[2], 3, 7);
   set.own_nearest = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[1] == none
         && chains[2] == &own_objs[2]);
   CHECK(picks.stocked == 0x2 && picks.nearest == 0x6 && !picks.wanted);
   CHECK(set.drew_preset == 0x1 && set.drew_own == 0x4);
   CHECK(d.synced == 5 && !d.synced_other && d.stock_made == 3);
   /* Kept while no main preset is loaded */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[0] && chains[0] == set.stock[0] && chains[1] == none
         && chains[2] == &own_objs[2]);
   CHECK(picks.stocked == 0x3 && picks.nearest == 0x7 && !picks.wanted);
   CHECK(!set.drew_preset && set.drew_own == 0x4);
   /* Shaders off: the frame fill names it unshaded */
   map.own      = 0;
   map.unshaded = 0x6;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && picks.stocked == 0x6);
   CHECK(!set.drew_own && !picks.wanted);

   /* A stereo screen's two views take its file: a chain each */
   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_SBS_FULL);
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   set.count     = 3;
   set.preset[0] = &chain_objs[0];
   set.preset[1] = &chain_objs[1];
   set.preset[2] = &chain_objs[2];
   t_own(&map, 0, 2, 5);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.wanted == 0x3 && picks.stocked == 0x3);
   CHECK(chains[2] == &chain_objs[2] && set.drew_preset == 0x4);
   t_own_built(&set, 0, &own_objs[0], 2, 5);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == set.stock[1]);
   CHECK(picks.wanted == 0x2 && picks.stocked == 0x2);
   t_own_built(&set, 1, &own_objs[1], 2, 5);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == &own_objs[1]);
   CHECK(!picks.wanted && !picks.stocked && set.drew_own == 0x3);
}

/* A preset that could not be made stops only the views that draw it;
 * drew_preset records whether one does. */
static void test_pick_chains_preset_failed(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   memset(set.preset, 0, sizeof(set.preset));
   set.preset_failed = true;
   map.unshaded      = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.stocked == 0x7 && !set.drew_preset);
   map.unshaded = 0x5;
   CHECK(!fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(set.drew_preset == 0x2);

   /* Views gone from the map are not counted */
   set.drew_preset = 0xf8;
   set.drew_own    = 0xf8;
   map.unshaded    = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!set.drew_preset && !set.drew_own);
}

/* A stereo screen's two views take its choice. */
static void test_pick_chains_stereo(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_SBS_FULL);
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   set.count     = 3;
   set.preset[0] = &chain_objs[0];
   set.preset[1] = &chain_objs[1];
   set.preset[2] = &chain_objs[2];
   map.unshaded  = 0x1;
   map.nearest   = 0x1;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] && chains[0] == set.stock[0]
         && chains[1] && chains[1] == set.stock[1] && chains[0] != chains[1]);
   CHECK(chains[2] == &chain_objs[2]);
   CHECK(picks.stocked == 0x3 && picks.nearest == 0x3);
   CHECK(set.drew_preset == 0x4);

   map.unshaded = 0x2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[1] == &chain_objs[1]);
   CHECK(chains[2] && chains[2] == set.stock[2]);
   CHECK(picks.stocked == 0x4 && !picks.nearest && set.drew_preset == 0x3);
}

/* A None screen's stock chain made again as its Filter flips, the old
 * one retired first, one held at the end. A retire
 * refused keeps the old one a frame more. Kept where the sampler is
 * picked per draw. */
static void test_pick_chains_stock_filter(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *old;
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);
   int i;

   /* Only pick_chains is wanted of this instantiation */
   (void)atdraw_vv_draw_placements;
   (void)atdraw_vv_target_ensure;
   (void)atdraw_vv_target_drop;

   t_three_set(&map, &l, &set, &d);
   map.unshaded = 0x2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(d.stock_made == 1 && !d.last_nearest && !d.chains_retired);
   for (i = 0; i < 30; i++)
   {
      old          = chains[1];
      map.nearest ^= 0x2;
      CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full,
               chains, rects, &picks));
      CHECK(chains[1] && chains[1] != old && chains[1] == set.stock[1]);
      CHECK(d.chains_retired == i + 1 && d.stock_made == i + 2);
      CHECK(d.last_nearest == (map.nearest ? 1 : 0));
      CHECK(set.stock_nearest == map.nearest
            && picks.nearest == map.nearest);
   }
   CHECK(d.chains_retired == 30 && d.stock_made == 31);
   CHECK(set.stock[1] && !set.stock[0] && !set.stock[2]);

   old             = chains[1];
   d.chain_refuses = 1;
   map.nearest    ^= 0x2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[1] == old && d.chains_retired == 30 && d.stock_made == 31);
   CHECK(set.stock_nearest != map.nearest);
   d.chain_refuses = 0;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[1] && chains[1] != old && chains[1] == set.stock[1]);
   CHECK(d.chains_retired == 31 && d.stock_made == 32);
   CHECK(set.stock_nearest == map.nearest);
   /* Kept while a stock build has failed: none could replace it */
   old              = chains[1];
   set.stock_failed = true;
   map.nearest     ^= 0x2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[1] == old && d.chains_retired == 31 && d.stock_made == 32);
   set.stock_failed = false;

   t_three_set(&map, &l, &set, &d);
   map.unshaded = 0x2;
   CHECK(atdraw_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   old         = chains[1];
   map.nearest = 0x2;
   CHECK(atdraw_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(old && chains[1] == old && d.stock_made == 1 && !d.chains_retired);
   CHECK(picks.stocked == 0x2 && picks.nearest == 0x2);
}

/* Without VV_PER_SCREEN every view takes the game's chain. */
static void test_pick_chains_plain(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   map.unshaded = 0x2;
   map.nearest  = 0x7;
   CHECK(plain_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[1] == &chain_objs[1]
         && chains[2] == &chain_objs[2]);
   CHECK(!picks.stocked && !picks.nearest && d.synced == 3 && !d.stock_made);
   CHECK(set.drew_preset == 0x7);
   CHECK(plain_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[0] && chains[0] == set.stock[0]
         && chains[1] && chains[1] == set.stock[1]
         && chains[2] && chains[2] == set.stock[2]);
   CHECK(picks.stocked == 0x7 && !picks.nearest);
   CHECK(d.stock_made == 3 && !d.last_nearest && !set.drew_preset);
   map.nearest = 0;
   CHECK(plain_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(d.stock_made == 3 && !d.chains_retired);

   /* A screen's file is not looked at either */
   t_own(&map, 2, 3, 7);
   t_own_built(&set, 2, &own_objs[2], 3, 7);
   CHECK(plain_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &chain_objs[0] && chains[1] == &chain_objs[1]
         && chains[2] == &chain_objs[2]);
   CHECK(!picks.stocked && !picks.wanted && !picks.images_wanted);
   CHECK(set.drew_preset == 0x7 && !set.drew_own && d.synced == 6);
   CHECK(plain_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && picks.stocked == 0x7);
   CHECK(!picks.wanted && !set.drew_own);
}

/* An own chain not built for the map's slot and generation is wanted.
 * Until it is, the view draws what it drew the frame before: its old
 * own chain, the preset, or stock. */
static void test_pick_chains_own_pending(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);
   int synced;

   t_three_set(&map, &l, &set, &d);
   t_own(&map, 2, 3, 7);
   t_own_built(&set, 2, &own_objs[2], 3, 6);
   set.drew_own = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && picks.wanted == 0x4);
   CHECK(set.drew_own == 0x4 && set.drew_preset == 0x3 && !picks.stocked);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && picks.wanted == 0x4 && !d.stock_made);
   /* Another slot's likewise */
   t_own_built(&set, 2, &own_objs[2], 4, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && picks.wanted == 0x4);
   /* Built */
   t_own_built(&set, 2, &own_objs[3], 3, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[3] && !picks.wanted && set.drew_own == 0x4);

   /* It drew no own chain the frame before: stock */
   t_own_built(&set, 2, &own_objs[2], 3, 6);
   set.drew_own = 0;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && picks.wanted == 0x4);
   CHECK(picks.stocked == 0x4 && !set.drew_own && set.drew_preset == 0x3);

   /* It drew the preset: the preset, synced, frame after frame, and
    * never in its Filter */
   set.drew_preset = 0x7;
   map.nearest     = 0x4;
   synced          = d.synced;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &chain_objs[2] && picks.wanted == 0x4);
   CHECK(set.drew_preset == 0x7 && !picks.stocked && !picks.nearest);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &chain_objs[2] && set.drew_preset == 0x7);
   CHECK(d.synced == synced + 6 && !d.synced_other && !set.drew_own);
   /* Then its own, and the preset's turn is over */
   t_own_built(&set, 2, &own_objs[3], 3, 7);
   set.own_nearest = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[3] && !picks.wanted);
   CHECK(set.drew_preset == 0x3 && set.drew_own == 0x4);
   CHECK(picks.nearest == 0x4);

   /* The preset gone under a pending view: stock, never false */
   t_own_built(&set, 2, &own_objs[2], 3, 6);
   set.drew_own    = 0;
   set.drew_preset = 0x7;
   set.preset[2]   = NULL;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && set.drew_preset == 0x3);
   /* No main preset: stock for a pending view that drew it */
   set.preset[2]   = &chain_objs[2];
   set.drew_preset = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && !set.drew_preset);
   CHECK(picks.wanted == 0x4 && picks.stocked == 0x7);
}

/* A failed own chain draws stock: not the game's preset, not its old
 * chain or one built before its generation failed, not whole. */
static void test_pick_chains_own_failed(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   t_own(&map, 2, 3, 7);
   t_own_built(&set, 2, &own_objs[2], 3, 6);
   set.own_failed  = 0x4;
   set.drew_own    = 0x4;
   set.drew_preset = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && picks.stocked == 0x4);
   CHECK(picks.wanted == 0x4 && !set.drew_own && set.drew_preset == 0x3);
   CHECK(d.synced == 2 && !d.synced_other);

   /* A failed preset stops nothing while only own and None views are
    * drawn */
   memset(set.preset, 0, sizeof(set.preset));
   set.preset_failed = true;
   set.drew_preset   = 0x7;
   map.unshaded      = 0x3;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.stocked == 0x7 && !set.drew_preset);
   set.own_failed  = 0;
   set.drew_preset = 0x7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.stocked == 0x7 && picks.wanted == 0x4 && !set.drew_preset);
   t_own_built(&set, 2, &own_objs[2], 3, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && picks.stocked == 0x3
         && !set.drew_preset);
   /* Its generation failed once it was built */
   set.own_failed = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] && chains[2] == set.stock[2] && picks.stocked == 0x7);
   CHECK(!picks.wanted && !set.drew_own);
}

/* One file on two screens with different Filters: a chain each, built
 * with its screen's. A Filter flipped wants that screen's chain again
 * and leaves the other's. Where the sampler is picked per draw nothing
 * is wanted. */
static void test_pick_chains_own_filter(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   t_own(&map, 0, 3, 7);
   t_own(&map, 1, 3, 7);
   map.nearest = 0x1;
   t_own_built(&set, 0, &own_objs[0], 3, 7);
   t_own_built(&set, 1, &own_objs[1], 3, 7);
   set.own_nearest = 0x1;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == &own_objs[1]);
   CHECK(!picks.wanted && picks.nearest == 0x1 && set.drew_own == 0x3);

   map.nearest ^= 0x2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == &own_objs[1]);
   CHECK(picks.wanted == 0x2 && picks.nearest == 0x3);
   CHECK(!d.chains_retired && !d.stock_made && !picks.stocked);
   t_own_built(&set, 1, &own_objs[4], 3, 7);
   set.own_nearest = 0x3;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == &own_objs[4]);
   CHECK(!picks.wanted);

   set.own_nearest = 0;
   CHECK(atdraw_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[0] == &own_objs[0] && chains[1] == &own_objs[4]);
   CHECK(!picks.wanted && picks.nearest == 0x3);
}

/* An image screen's chain by its screen's choice: None the stock quad,
 * Same as Game the chain built from the main preset, a file the chain
 * built from its slot and generation in its Filter. Not built: the
 * stock quad, and wanted. */
static void test_pick_chains_images(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);
   unsigned i;

   map_dsi_inset(&map);
   map.image_tex[2] = 77;
   fake_map         = &map;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   set.count     = 2;
   set.preset[0] = &chain_objs[0];
   set.preset[1] = &chain_objs[1];
   CHECK(map.image == 0x4);

   /* Same as Game */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   set.image[2] = &image_objs[2];
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   CHECK(!picks.image[0] && !picks.image[1] && !picks.wanted);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full, &picks, 0,
         false);
   CHECK(t_calls_are("PI") && draws[1].view == 2
         && draws[1].chain == &image_objs[2]);
   /* Its Filter is not applied */
   map.nearest = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   map.nearest = 0;
   /* No main preset */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && !picks.images_wanted);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full, &picks, 0,
         false);
   CHECK(t_calls_are("PI") && !draws[1].chain);

   /* None */
   map.unshaded = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && !picks.images_wanted);

   /* A file: the main preset's chain is not its own */
   map.unshaded = 0;
   t_own(&map, 2, 3, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   /* Not placed: not wanted */
   map.left_out = 0x6;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && !picks.images_wanted);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   set.image_slot[2] = 3;
   set.image_gen[2]  = 7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   /* Kept with no main preset */
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   /* Its Filter flipped */
   map.nearest = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   CHECK(atdraw_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   set.image_nearest = 0x4;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && !picks.images_wanted);
   /* The next generation, and another slot */
   map.own_gen[3] = 8;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   t_own(&map, 2, 4, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   /* Same as Game again: the file's chain is not the main preset's */
   map.own = 0;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && picks.images_wanted == 0x4);
   /* Placed blank: not wanted */
   for (i = 0; i < l.num_placements; i++)
      if (     (l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
            && l.placements[i].view == 2)
         l.placements[i].flags |= VIDEO_VIEWS_PLACEMENT_BLANK;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(!picks.image[2] && !picks.images_wanted);
   CHECK(d.synced_other == 0);
   fake_map = NULL;
   CHECK(!bad_ctx);
}

/* The live preset's parameters go into preset chains only: an own
 * chain, new or kept, and an image screen's keep their file's. */
static void test_sync_params_preset_only(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   t_three_set(&map, &l, &set, &d);
   map.unshaded = 0x2;
   t_own(&map, 2, 3, 7);
   t_own_built(&set, 2, &own_objs[2], 3, 7);
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && d.synced == 1 && !d.synced_other);
   map.own_gen[3] = 8;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(chains[2] == &own_objs[2] && d.synced == 2 && !d.synced_other);

   map_dsi_inset(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   set.count     = 2;
   set.preset[0] = &chain_objs[0];
   set.preset[1] = &chain_objs[1];
   set.image[2]  = &image_objs[2];
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && d.synced == 1
         && !d.synced_other);
   t_own(&map, 2, 3, 7);
   set.image_slot[2] = 3;
   set.image_gen[2]  = 7;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, false, true, full, chains,
            rects, &picks));
   CHECK(picks.image[2] == &image_objs[2] && d.synced == 2
         && !d.synced_other);
}

static void test_draw_placements(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_SBS_FULL);
   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];
   chains[2] = &chain_objs[2];

   /* Each placement through its chain; the bottom screen, in both eyes,
    * the second time again. */
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(num_draws == 4);
   CHECK(draws[0].chain == chains[0] && !draws[0].again);
   CHECK(draws[1].chain == chains[2] && !draws[1].again);
   CHECK(draws[2].chain == chains[1] && !draws[2].again);
   CHECK(draws[3].chain == chains[2] && draws[3].again);
   CHECK(rect_is(&draws[3].dst, 880, 480, 640, 480));

   /* The left area only, and a view without a chain left out. */
   num_draws = 0;
   chains[2] = NULL;
   fake_vv_draw_placements(&d, &fake_ctx, &l,
         chains, false, full, &t_no_picks, 0, false);
   CHECK(num_draws == 1 && draws[0].chain == chains[0]);
   chains[2] = &chain_objs[2];

   /* Straight from the frame: by view, never through a chain. */
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(num_draws == 4 && draws[0].view == 0 && draws[2].view == 1
         && draws[3].view == 2);

   /* A placement cut to its target. */
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l,
         chains, true, VIDEO_SCALE_PACK(1200, 960),
         &t_no_picks, 0, false);
   CHECK(num_draws == 4 && rect_is(&draws[3].cut, 880, 480, 320, 480)
         && rect_is(&draws[3].dst, 880, 480, 640, 480));

   /* Interlaced into a 3200x960 canvas whose rows count from the bottom:
    * with an even height the eyes trade halves - the left eye's top
    * screen at 400, the right's at 2000. */
   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_INTERLACED);
   CHECK(l.offscreen);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l,
         chains, true, l.canvas_dims, &t_no_picks, 0, true);
   CHECK(num_draws == 4);
   CHECK(VIDEO_POS_X(draws[0].dst.pos) == 2000
         && VIDEO_POS_X(draws[0].cut.pos) == 2000);
   CHECK(VIDEO_POS_X(draws[2].dst.pos) == 400
         && VIDEO_POS_X(draws[2].cut.pos) == 400);
   /* From the top they stay. */
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l,
         chains, true, l.canvas_dims, &t_no_picks, 0, false);
   CHECK(num_draws == 4 && VIDEO_POS_X(draws[0].dst.pos) == 400);
   /* And with an odd height. */
   layout_3ds(&map, &l, 1600, 961, VIDEO_STEREO_MODE_INTERLACED);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l,
         chains, true, l.canvas_dims, &t_no_picks, 0, true);
   CHECK(num_draws == 4
         && VIDEO_POS_X(draws[0].dst.pos)
            == VIDEO_POS_X(l.placements[0].dst.pos));
   CHECK(!bad_ctx);
}

/* Views in the direct mask straight from the frame, sampled as picked;
 * the others through their chains. */
static void test_draw_placements_direct_mask(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   map_three(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0]     = &chain_objs[0];
   chains[1]     = &chain_objs[RETRO_VIDEO_VIEWS_MAX];
   chains[2]     = &chain_objs[2];
   picks.stocked = 0x2;
   picks.nearest = 0x2;
   num_draws     = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full, &picks,
         picks.stocked, false);
   CHECK(t_calls_are("PDP"));
   CHECK(draws[0].chain == chains[0] && draws[2].chain == chains[2]);
   CHECK(draws[1].view == 1 && draws[1].nearest == 1);
   picks.nearest = 0;
   num_draws     = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full, &picks,
         picks.stocked, false);
   CHECK(t_calls_are("PDP") && draws[1].view == 1 && !draws[1].nearest);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full, &picks,
         0, false);
   CHECK(t_calls_are("PPP") && draws[1].chain == chains[1]);
   CHECK(!bad_ctx);
}

/* A blank screen is not drawn, through its chain or straight. */
static void test_draw_placements_blank(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *picked[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   map_ds(&map);
   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];

   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(num_draws == 2);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(num_draws == 2);

   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(num_draws == 1 && draws[0].chain == chains[0] && !draws[0].again);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(num_draws == 1 && draws[0].view == 0);
   CHECK(!bad_ctx);
   /* Nor is its view given a chain: nothing reads its pixels */
   memset(&set, 0, sizeof(set));
   set.count = 2;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, picked,
            rects, &picks));
   CHECK(picked[0] && !picked[1] && d.stock_made == 1);
   CHECK(!video_views_first_drawn(&l, 1, true, full, &rects[1]));
}

/* An inset drawn at its opacity, and the driver left solid after. */
static void test_draw_placements_alpha(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];
   chains[2] = &chain_objs[2];

   map_ds_inset(&map);
   map.opacity[1] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DADA"));
   CHECK(   draws[0].view == 0 && draws[1].alpha == 128
         && draws[2].view == 1 && draws[3].alpha == 255);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("PAPA"));
   CHECK(   draws[0].chain == chains[0] && draws[1].alpha == 128
         && draws[2].chain == chains[1] && draws[3].alpha == 255);

   /* Two insets at one opacity: set once. */
   map_three(&map);
   map.over       = 0x6;
   map.base       = 0;
   map.anchor     = (RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 4)
                  | (RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT  << 8);
   map.size[1]    = 0.25f;
   map.size[2]    = 0.25f;
   map.opacity[1] = 128;
   map.opacity[2] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DADDA"));
   CHECK(draws[1].alpha == 128 && draws[4].alpha == 255);

   /* All solid: no alpha set. */
   map_ds_inset(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DD"));
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("PP"));
   CHECK(!bad_ctx);
}

/* A blank inset filled black at its opacity, without a chain; a blank
 * root left alone. */
static void test_draw_placements_fill(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_rect_t want;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];

   map_ds_inset(&map);
   map.blank      = 0x2;
   map.opacity[1] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(   video_views_visible(&l, &l.placements[1], full, &want)
         && rect_is(&want, 1120, 720, 320, 240));
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DAFA"));
   CHECK(   draws[0].view == 0 && draws[1].alpha == 128
         && draws[2].alpha == 128
         && rect_is(&draws[2].cut, 1120, 720, 320, 240)
         && draws[3].alpha == 255);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("PAFA"));
   CHECK(draws[2].alpha == 128 && rect_is(&draws[2].cut, 1120, 720, 320, 240));

   /* Solid: filled with no alpha set. */
   map.opacity[1] = 255;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DF") && draws[1].alpha == 255);

   /* Interlaced from the bottom: the fill trades halves with its eye. */
   {
      video_views_layout_params_t p;
      int shift;
      params_init(&p, &map, 1600, 960);
      p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.stereo_mode   = VIDEO_STEREO_MODE_INTERLACED;
      video_views_layout(&p, &l);
      shift = (int)VIDEO_SCALE_W(l.canvas_dims) / 2;
      num_draws = 0;
      fake_vv_draw_placements(&d, &fake_ctx, &l,
            chains, true, l.canvas_dims, &t_no_picks, 0, true);
      CHECK(t_calls_are("PFPF"));
      CHECK(l.placements[1].area == 0 && l.placements[3].area == 1);
      CHECK(video_views_visible(&l, &l.placements[1], l.canvas_dims, &want));
      CHECK(VIDEO_POS_X(draws[1].cut.pos) == VIDEO_POS_X(want.pos) + shift);
      CHECK(video_views_visible(&l, &l.placements[3], l.canvas_dims, &want));
      CHECK(VIDEO_POS_X(draws[3].cut.pos) == VIDEO_POS_X(want.pos) - shift);
   }

   /* A blank root is not filled. */
   map_ds_inset(&map);
   map.blank = 0x1;
   chains[1] = &chain_objs[1];
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("D") && draws[0].view == 1);
   CHECK(!bad_ctx);
}

/* Without the hooks an inset is drawn solid and a blank one not at all. */
static void test_draw_placements_no_hooks(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   /* Its targets are not wanted */
   (void)plain_vv_target_ensure;
   (void)plain_vv_target_drop;
   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];

   map_ds_inset(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DD") && draws[0].view == 0 && draws[1].view == 1);
   map.opacity[1] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(   t_calls_are("PP") && draws[0].chain == chains[0]
         && draws[1].chain == chains[1]);

   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("D") && draws[0].view == 0);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("P") && draws[0].chain == chains[0]);
   CHECK(!bad_ctx);
}

static void test_targets(void)
{
   video_views_target_t t;
   fake_target_t obj;
   fake_drv_t d;
   memset(&t, 0, sizeof(t));
   memset(&obj, 0, sizeof(obj));
   memset(&d, 0, sizeof(d));

   CHECK(!fake_vv_target_ensure(&d, &t, &obj, 0) && d.made == 0);
   CHECK(fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(64, 32))
         && d.made == 1);
   /* The same size is kept. */
   CHECK(fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(64, 32))
         && d.made == 1 && d.retired == 0);
   /* Another is remade, the old one let go first. */
   CHECK(fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(80, 32))
         && d.made == 2 && d.retired == 1);
   /* Not while it can't be let go. */
   d.retire_refuses = 1;
   CHECK(!fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(96, 32))
         && d.made == 2);
   fake_vv_target_drop(&d, &t, &obj);
   CHECK(t.made && t.dims == VIDEO_SCALE_PACK(80, 32));
   d.retire_refuses = 0;
   /* A size that failed isn't tried again until the size changes. */
   d.make_fails = 1;
   CHECK(!fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(96, 32))
         && d.made == 3);
   CHECK(!fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(96, 32))
         && d.made == 3 && d.retired == 2);
   d.make_fails = 0;
   CHECK(fake_vv_target_ensure(&d, &t, &obj, VIDEO_SCALE_PACK(64, 64))
         && d.made == 4 && d.retired == 2);
   fake_vv_target_drop(&d, &t, &obj);
   CHECK(!t.made && !t.dims && d.retired == 3);
   fake_vv_target_drop(&d, &t, &obj);
   CHECK(d.retired == 3);
}

static int widget_polls;
static bool poll_widgets(void)
{
   widget_polls++;
   return true;
}

static void test_ui_helpers(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_ui_dims_t saved;
   unsigned dims = 11, video_dims = 22;
   const char *none = NULL;

   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_SBS_FULL);
   CHECK(video_views_ui_per_eye(&map, &l, true));
   CHECK(!video_views_ui_per_eye(&map, &l, false));
   layout_3ds(&map, &l, 1600, 960, VIDEO_STEREO_MODE_2D);
   CHECK(!video_views_ui_per_eye(&map, &l, true));

   CHECK(!VIDEO_VIEWS_UI_WANTED(true, false, none, false, false));
   CHECK(!VIDEO_VIEWS_UI_WANTED(true, false, "", false, false));
   CHECK(VIDEO_VIEWS_UI_WANTED(true, false, "msg", false, false));
   CHECK(VIDEO_VIEWS_UI_WANTED(true, true, none, false, false));
   CHECK(VIDEO_VIEWS_UI_WANTED(true, false, none, true, false));
   CHECK(VIDEO_VIEWS_UI_WANTED(true, false, none, false, true));
   CHECK(!VIDEO_VIEWS_UI_WANTED(false, true, "msg", true, true));
   /* The widgets aren't asked when something else already wants it. */
   CHECK(VIDEO_VIEWS_UI_WANTED(true, true, none, false, poll_widgets())
         && !widget_polls);
   CHECK(!VIDEO_VIEWS_UI_WANTED(false, false, none, false, poll_widgets())
         && !widget_polls);
   CHECK(VIDEO_VIEWS_UI_WANTED(true, false, none, false, poll_widgets())
         && widget_polls == 1);

   video_views_ui_enter(&saved, &dims, &video_dims, 33);
   CHECK(dims == 33 && video_dims == 33);
   video_views_ui_leave(&saved, &dims, &video_dims);
   CHECK(dims == 11 && video_dims == 22);
}

static void test_screen_api(void)
{
   CHECK(RETRO_VIDEO_VIEWS_FLAG_SCREENS == 2);
   CHECK(RETRO_VIDEO_VIEWS_STATUS_SCREENS == 8 && RETRO_VIDEO_VIEWS_STATUS_IMAGES == 16);
   CHECK(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER == (108 | RETRO_ENVIRONMENT_EXPERIMENTAL));
   CHECK(RETRO_VIDEO_SCREEN_SHOW_OVER == 2 && RETRO_VIDEO_SCREEN_STATE_ABSENT == 2);
   CHECK(RETRO_VIDEO_SCREEN_ANCHOR_DEFAULT == 0 && RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT == 8);
   CHECK(RETRO_VIDEO_SCREEN_FLAG_NO_INPUT == 1 && RETRO_VIDEO_SCREEN_FLAG_GROUP_VERTICAL == 32);
   CHECK(RETRO_VIDEO_SCREEN_FLAG_UPRIGHT == 64);
   CHECK(RETRO_VIDEO_SCREENS_MAX == RETRO_VIDEO_VIEWS_MAX);
   CHECK(offsetof(struct retro_video_views, num_screens)
         > offsetof(struct retro_video_views, recommended_view_height));
   CHECK(offsetof(struct retro_video_views, screens)
         > offsetof(struct retro_video_views, num_screens));
   /* No padding inside */
   CHECK(sizeof(struct retro_video_views) == 3 * sizeof(void*)
         + 5 * sizeof(unsigned) + sizeof(enum retro_vr_reference_space));
   CHECK(offsetof(struct retro_video_screen, image)
         > offsetof(struct retro_video_screen, group));
   CHECK(offsetof(struct retro_video_screen_buffer, pitch)
         > offsetof(struct retro_video_screen_buffer, data));
}

/* @num_scr screens around @views, those in @absent ABSENT, as
 * video_views_validate_map makes them. */
static void t_absent_map(const struct retro_video_view *views,
      unsigned num_views, unsigned num_scr, unsigned absent,
      video_views_map_t *map)
{
   struct retro_video_views in;
   struct retro_video_screen scr[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;
   memset(scr, 0, sizeof(scr));
   for (i = 0; i < num_scr; i++)
      if (absent & (1u << i))
         scr[i].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   memset(&in, 0, sizeof(in));
   in.views       = views;
   in.num_views   = num_views;
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens     = scr;
   in.num_screens = num_scr;
   CHECK(video_views_validate_map(&in, map, NULL));
}

/* A screen without views takes no place: the others lay out as if
 * it were not there. */
static void test_layout_viewless(void)
{
   struct retro_video_view v[2];
   video_views_map_t map, plain;
   video_views_layout_params_t p;
   video_views_layout_t l, want;
   unsigned layout, i, n;

   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   t_absent_map(v, 2, 3, 0x2, &map);
   CHECK(map.num_screens == 3 && map.viewless == 0x2);
   map_ds(&plain);
   for (layout = 0; layout < VIDEO_SCREEN_LAYOUT_LAST; layout++)
   {
      params_init(&p, &plain, 1600, 960);
      p.screen_layout = layout;
      video_views_layout(&p, &want);
      p.map = &map;
      video_views_layout(&p, &l);
      n = (layout == VIDEO_SCREEN_LAYOUT_HYBRID) ? 3
         : (layout == VIDEO_SCREEN_LAYOUT_SINGLE) ? 1 : 2;
      CHECK(want.num_placements == n && l.num_placements == n);
      for (i = 0; i < n; i++)
         CHECK(   l.placements[i].dst.pos  == want.placements[i].dst.pos
               && l.placements[i].dst.dims == want.placements[i].dst.dims);
   }

   /* Screen 0 without views: one placement, a one-screen map's. */
   v[0] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   t_absent_map(v, 1, 2, 0x1, &map);
   CHECK(map.num_screens == 2 && map.viewless == 0x1);
   v[0].screen = 0;
   CHECK(video_views_validate(v, 1, &plain));
   params_init(&p, &plain, 1600, 960);
   video_views_layout(&p, &want);
   p.map = &map;
   video_views_layout(&p, &l);
   CHECK(want.num_placements == 1 && l.num_placements == 1);
   CHECK(   l.placements[0].view     == 0
         && l.placements[0].dst.pos  == want.placements[0].dst.pos
         && l.placements[0].dst.dims == want.placements[0].dst.dims);
}

/* A screen left out takes no place: the others lay out as a map of
 * their own. */
static void test_layout_left_out(void)
{
   struct retro_video_view v;
   video_views_map_t map, alone;
   video_views_layout_t l, want;

   map_ds(&map);
   v = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(&v, 1, &alone));
   t_side_layout(&alone, VIDEO_STEREO_MODE_2D, &want);
   CHECK(rect_is(&want.placements[0].dst, 160, 0, 1280, 960));
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(want.num_placements == 1 && l.num_placements == 1);
   CHECK(l.placements[0].view == 0
         && t_dst_same(&l.placements[0], &want.placements[0]));

   v = mkview(0, 192, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(&v, 1, &alone));
   t_side_layout(&alone, VIDEO_STEREO_MODE_2D, &want);
   map.left_out = 0x1;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(want.num_placements == 1 && l.num_placements == 1);
   CHECK(l.placements[0].view == 1
         && t_dst_same(&l.placements[0], &want.placements[0]));

   /* Every screen left out: a window that shows no screen. */
   map.left_out = 0x3;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 0 && l.ui_dims == 0 && l.num_areas == 0);

   /* Side by side, full: screen 0 in each eye. */
   v = mkview(0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(&v, 1, &alone));
   t_side_layout(&alone, VIDEO_STEREO_MODE_SBS_FULL, &want);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_SBS_FULL, &l);
   CHECK(want.num_placements == 2 && l.num_placements == 2);
   CHECK(   l.placements[0].view == 0 && l.placements[0].area == 0
         && l.placements[1].view == 0 && l.placements[1].area == 1);
   CHECK(   t_dst_same(&l.placements[0], &want.placements[0])
         && t_dst_same(&l.placements[1], &want.placements[1]));
}

/* A blank screen keeps its place, marked to be drawn black. */
static void test_layout_blank(void)
{
   video_views_map_t map;
   video_views_layout_t l, want;
   unsigned i;

   map_ds(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &want);
   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(want.num_placements == 2 && l.num_placements == 2);
   for (i = 0; i < 2; i++)
      CHECK(t_dst_same(&l.placements[i], &want.placements[i]));
   CHECK(l.placements[0].flags == 0);
   CHECK(l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_BLANK);

   /* In each eye. */
   t_side_layout(&map, VIDEO_STEREO_MODE_SBS_FULL, &l);
   CHECK(l.num_placements == 4);
   CHECK(   l.placements[0].flags == 0
         && l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_BLANK
         && l.placements[2].flags == 0
         && l.placements[3].flags == VIDEO_VIEWS_PLACEMENT_BLANK);

   /* Left out wins. */
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 1 && l.placements[0].view == 0
         && l.placements[0].flags == 0);
}

/* NO_INPUT: the DS map stacked in 1600x960, screen 0 at (480,0) and
 * screen 1 at (480,480), each 640x480. */
static void test_map_point_no_input(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   uint32_t pos, want;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds(&map);
   params_init(&p, &map, 1600, 960);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 480,   0, 640, 480));
   CHECK(rect_is(&l.placements[1].dst, 480, 480, 640, 480));

   /* Control: the bottom screen's centre is packed pixel (128, 288). */
   CHECK(video_views_map_point(&l, &map, frame, 800, 720, false, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == 16511);

   /* NO_INPUT on screen 1: its centre clamps into screen 0, to the same
    * bottom-row point as (800, 479), packed pixel (128, 191). */
   CHECK(video_views_map_point(&l, &map, frame, 800, 479, false, &want));
   CHECK(VIDEO_POS_X(want) == 128 && VIDEO_POS_Y(want) == -87);
   map.no_input = 0x2;
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 800, 720, false, &pos));
   CHECK(pos == want);
   CHECK(video_views_map_point(&l, &map, frame, 800, 720, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));

   /* Screen 0 is as it was. */
   map.no_input = 0;
   CHECK(video_views_map_point(&l, &map, frame, 800, 240, true, &want));
   map.no_input = 0x2;
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 800, 240, true, &pos));
   CHECK(pos == want);

   /* Only the NO_INPUT screen placed: off every view. */
   p.exclude_screens = 0x1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 800, 720, false, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 800, 720, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
}

/* A blank screen still takes input. */
static void test_map_point_blank(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos, want;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(video_views_map_point(&l, &map, frame, 1200, 480, true, &want));
   CHECK(VIDEO_POS_X(want) == 128 && VIDEO_POS_Y(want) == 16511);
   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1200, 480, true, &pos));
   CHECK(pos == want);
}

static void test_touch_no_input(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t t;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   int16_t x, y, top_x, top_y;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   memset(&t, 0, sizeof(t));
   map_ds(&map);
   CHECK(video_views_select_screens(&map, 0x3, &sub, index));
   params_init(&p, &sub, 1600, 960);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);

   /* Without the flag: the bottom screen's centre, and the top's. */
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   CHECK(video_views_touch_point(&t, 0, 16384, &x, &y));
   CHECK(x != -0x8000 && y > 0);
   CHECK(video_views_touch_point(&t, 0, -16384, &top_x, &top_y));
   CHECK(top_x != -0x8000 && top_y < 0);

   map.no_input = 0x2;
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   x = y = 0;
   CHECK(video_views_touch_point(&t, 0, 16384, &x, &y));
   CHECK(x == -0x8000 && y == -0x8000);
   x = y = 0;
   CHECK(video_views_touch_point(&t, 0, -16384, &x, &y));
   CHECK(x == top_x && y == top_y);
}

/* A packed-frame point on a NO_INPUT screen, the DS map's bottom one. */
static void test_point_no_input(void)
{
   video_views_map_t map;

   map_ds(&map);
   CHECK(!video_views_point_no_input(&map, 128, 288));
   map.no_input = 0x2;
   CHECK(video_views_point_no_input(&map, 128, 288));
   CHECK(video_views_point_no_input(&map, 0, 192));
   CHECK(video_views_point_no_input(&map, 255, 383));
   CHECK(!video_views_point_no_input(&map, 128, 96));
   CHECK(!video_views_point_no_input(&map, 128, 191));
   /* Off both */
   CHECK(!video_views_point_no_input(&map, 256, 288));
   CHECK(!video_views_point_no_input(&map, 128, 384));
   CHECK(!video_views_point_no_input(&map, -1, 288));

   /* Over a view that takes input, in either order. */
   map.views[1].y = 96;
   CHECK(!video_views_point_no_input(&map, 128, 150));
   CHECK(video_views_point_no_input(&map, 128, 200));
   map.no_input = 0x1;
   CHECK(!video_views_point_no_input(&map, 128, 150));
   CHECK(video_views_point_no_input(&map, 128, 50));
}

/* Every name of @n the letter @c plus its index, @len long. */
static void t_names_fill(video_views_names_t *n, char c, size_t len)
{
   unsigned i;
   memset(n, 0, sizeof(*n));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      memset(n->name[i], c + (char)i, len);
}

static int t_names_are(const video_views_names_t *got,
      const video_views_names_t *want)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (strcmp(got->name[i], want->name[i]))
         return 0;
   return 1;
}

static void test_names_box(void)
{
   static video_views_names_box_t box;
   video_views_names_t a, b, none, got;
   unsigned i;

   memset(&box, 0, sizeof(box));
   memset(&none, 0, sizeof(none));
   t_names_fill(&a, 'a', VIDEO_VIEWS_NAME_SIZE - 1);
   t_names_fill(&b, 'A', 5);

   memset(&got, 0xA5, sizeof(got));
   CHECK(video_views_names_read(&box, &got) == 0);
   CHECK(t_names_are(&got, &none));

   video_views_names_publish(&box, &a);
   CHECK(video_views_names_read(&box, &got) == 2);
   CHECK(t_names_are(&got, &a));
   video_views_names_publish(&box, &b);
   CHECK(video_views_names_read(&box, &got) == 4);
   CHECK(t_names_are(&got, &b));

   /* Alternating: each read is one whole set. */
   for (i = 0; i < 8; i++)
   {
      const video_views_names_t *want = (i & 1) ? &b : &a;
      video_views_names_publish(&box, want);
      CHECK(video_views_names_read(&box, &got) == (int)(6 + 2 * i));
      CHECK(t_names_are(&got, want));
   }

   /* A writer stopped while it stores copy 0: a reader takes copy 1,
    * the last whole set. */
   retro_atomic_store_release_int(&box.seq, 21);
   for (i = 0; i < VIDEO_VIEWS_NAMES_WORDS; i++)
      retro_atomic_store_relaxed_int(&box.words[i], 0x5A5A5A5A);
   CHECK(video_views_names_read(&box, &got) == 21);
   CHECK(t_names_are(&got, &b));
}

/* Resolved and global values start as the built-in defaults. */
static void t_prefs_values(video_screen_values_t *v)
{
   memset(v, 0, sizeof(*v));
   video_views_xr_reset(&v->xr, 1);
}

#define T_PREF(p) VIDEO_SCREEN_PREF_BIT(VIDEO_SCREEN_PREF_##p)

static void test_prefs_resolve_order(void)
{
   video_screen_prefs_t prefs;
   video_views_screens_t scr;
   video_screen_values_t global, mine, out;

   memset(&prefs, 0, sizeof(prefs));
   memset(&scr, 0, sizeof(scr));
   t_prefs_values(&global);
   scr.count             = 2;
   scr.screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   /* The core's default beats the global setting. */
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == T_PREF(DISPLAY));
   CHECK(!strcmp(out.display, VIDEO_WINDOW_DISPLAY_OFF));
   /* The user's choice beats the core's. */
   t_prefs_values(&mine);
   video_screen_prefs_set(&prefs, 1, T_PREF(DISPLAY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(!strcmp(out.display, ""));
   /* SHOWN gives no default. */
   memset(&prefs, 0, sizeof(prefs));
   scr.screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   strcpy(global.display, VIDEO_WINDOW_DISPLAY_OFF);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(!strcmp(out.display, VIDEO_WINDOW_DISPLAY_OFF));
   /* No screen information, and a stale entry past count. */
   scr.screens[1].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   global.display[0]   = '\0';
   CHECK(video_screen_prefs_resolve(NULL, NULL, &global, 1, &out) == 0);
   CHECK(!strcmp(out.display, ""));
   scr.count = 1;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(!strcmp(out.display, ""));
}

static void test_prefs_resolve_over(void)
{
   video_screen_prefs_t prefs;
   video_views_screens_t scr;
   video_screen_values_t global, mine, out;
   const unsigned all = T_PREF(DISPLAY) | T_PREF(CORNER) | T_PREF(SIZE)
      | T_PREF(OPACITY);

   memset(&prefs, 0, sizeof(prefs));
   memset(&scr, 0, sizeof(scr));
   t_prefs_values(&global);
   scr.count           = 3;
   scr.screens[1].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   CHECK(video_screen_prefs_resolve(NULL, &scr, &global, 1, &out)
         == T_PREF(DISPLAY));
   CHECK(!strcmp(out.display, "over:1"));
   CHECK(!out.corner && !out.size && !out.opacity);
   scr.screens[1].base = 2;
   video_screen_prefs_resolve(NULL, &scr, &global, 1, &out);
   CHECK(!strcmp(out.display, "over:3"));
   /* The global values where the core gives none */
   global.corner  = RETRO_VIDEO_SCREEN_ANCHOR_LEFT;
   global.size    = 30;
   global.opacity = 20;
   video_screen_prefs_resolve(NULL, &scr, &global, 1, &out);
   CHECK(out.corner == RETRO_VIDEO_SCREEN_ANCHOR_LEFT && out.size == 30
         && out.opacity == 20);
   /* The core's, as rounded percents */
   scr.screens[1].base    = 0;
   scr.screens[1].anchor  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   scr.screens[1].size    = 0.5f;
   scr.screens[1].opacity = 0.75f;
   CHECK(video_screen_prefs_resolve(NULL, &scr, &global, 1, &out) == all);
   CHECK(out.corner == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT && out.size == 50
         && out.opacity == 75);
   scr.screens[1].opacity = 0.334f;
   video_screen_prefs_resolve(NULL, &scr, &global, 1, &out);
   CHECK(out.opacity == 33);
   /* A non-zero value stays non-zero */
   scr.screens[1].opacity = 0.001f;
   video_screen_prefs_resolve(NULL, &scr, &global, 1, &out);
   CHECK(out.opacity == 1);
   /* A store entry beats each */
   t_prefs_values(&mine);
   strcpy(mine.display, VIDEO_WINDOW_DISPLAY_MAIN);
   mine.corner  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT;
   mine.size    = 40;
   mine.opacity = 60;
   video_screen_prefs_set(&prefs, 1, T_PREF(DISPLAY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == (all & ~T_PREF(DISPLAY)));
   CHECK(!strcmp(out.display, VIDEO_WINDOW_DISPLAY_MAIN));
   video_screen_prefs_set(&prefs, 1, T_PREF(CORNER), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == (T_PREF(SIZE) | T_PREF(OPACITY)));
   CHECK(out.corner == RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT && out.size == 50);
   video_screen_prefs_set(&prefs, 1, T_PREF(SIZE), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == T_PREF(OPACITY));
   CHECK(out.size == 40 && out.opacity == 1);
   video_screen_prefs_set(&prefs, 1, T_PREF(OPACITY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.opacity == 60);
}

static void test_prefs_over_value(void)
{
   static const char *const bad[] = {
      "over:0", "over:9", "over:x", "over:", "off", "", "main",
      "over:01", "over:1x", "over:-1", "over:10", "over: 1", "Over:1"
   };
   char s[16];
   unsigned i;

   CHECK(video_screen_prefs_over_base("over:1") == 0);
   CHECK(video_screen_prefs_over_base("over:8") == 7);
   for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(video_screen_prefs_over_base(bad[i]) == -1);
   CHECK(video_screen_prefs_over_value(0, s, sizeof(s)) == strlen("over:1"));
   CHECK(!strcmp(s, "over:1"));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_screen_prefs_over_value(i, s, sizeof(s));
      CHECK(video_screen_prefs_over_base(s) == (int)i);
   }
}

static void test_prefs_resolve_fields(void)
{
   video_screen_prefs_t prefs;
   video_screen_values_t global, mine, out;

   memset(&prefs, 0, sizeof(prefs));
   t_prefs_values(&global);
   t_prefs_values(&mine);
   global.window_pos   = VIDEO_POS_PACK(5, 6);
   global.window_dims  = VIDEO_SCALE_PACK(320, 240);
   global.xr.x         = 0.5f;
   global.xr.pitch     = 10.0f;
   mine.window_pos     = VIDEO_POS_PACK(100, 77);
   mine.window_dims    = VIDEO_SCALE_PACK(640, 480);
   mine.xr.x           = 9.0f;
   mine.xr.scale       = 2.0f;
   mine.xr.visible     = false;
   /* X and Y, width and height, each from its own layer. */
   video_screen_prefs_set(&prefs, 0, T_PREF(WINDOW_X) | T_PREF(WINDOW_WIDTH),
         &mine);
   CHECK(video_screen_prefs_resolve(&prefs, NULL, &global, 0, &out) == 0);
   CHECK(out.window_pos == VIDEO_POS_PACK(100, 6));
   CHECK(out.window_dims == VIDEO_SCALE_PACK(640, 240));
   /* A lone width is no saved size. */
   global.window_dims = 0;
   video_screen_prefs_resolve(&prefs, NULL, &global, 0, &out);
   CHECK(out.window_dims == 0);

   video_screen_prefs_set(&prefs, 0, T_PREF(XR_SCALE), &mine);
   video_screen_prefs_resolve(&prefs, NULL, &global, 0, &out);
   CHECK(out.xr.scale == 2.0f);
   CHECK(out.xr.x == 0.5f && out.xr.y == 0.0f && out.xr.z == 0.0f);
   CHECK(out.xr.yaw == 0.0f && out.xr.pitch == 10.0f && out.xr.roll == 0.0f);
   CHECK(out.xr.visible);
   video_screen_prefs_set(&prefs, 0, T_PREF(XR_VISIBLE), &mine);
   video_screen_prefs_resolve(&prefs, NULL, &global, 0, &out);
   CHECK(!out.xr.visible && out.xr.scale == 2.0f);
}

/* Shader: the user's, else None for NO_SHADER, else Same as Game */
static void test_resolve_shader(void)
{
   video_screen_prefs_t prefs;
   video_views_screens_t scr;
   video_screen_values_t global, mine, out;

   memset(&prefs, 0, sizeof(prefs));
   memset(&scr, 0, sizeof(scr));
   t_prefs_values(&global);
   t_prefs_values(&mine);
   scr.count = 2;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.shader == VIDEO_SCREEN_SHADER_GAME);
   scr.screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == T_PREF(SHADER));
   CHECK(out.shader == VIDEO_SCREEN_SHADER_NONE);
   mine.shader = VIDEO_SCREEN_SHADER_GAME;
   video_screen_prefs_set(&prefs, 1, T_PREF(SHADER), &mine);
   CHECK(prefs.set[1] == T_PREF(SHADER));
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.shader == VIDEO_SCREEN_SHADER_GAME);
   scr.screens[1].flags = 0;
   mine.shader          = VIDEO_SCREEN_SHADER_NONE;
   video_screen_prefs_set(&prefs, 1, T_PREF(SHADER), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.shader == VIDEO_SCREEN_SHADER_NONE);
   /* A file of the user's over NO_SHADER */
   scr.screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
   mine.shader          = VIDEO_SCREEN_SHADER_FILE;
   video_screen_prefs_set(&prefs, 1, T_PREF(SHADER), &mine);
   CHECK(prefs.set[1] == T_PREF(SHADER));
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.shader == VIDEO_SCREEN_SHADER_FILE);
}

/* Filter: the user's, else Sharp for SHARP, else the global */
static void test_resolve_filter(void)
{
   video_screen_prefs_t prefs;
   video_views_screens_t scr;
   video_screen_values_t global, mine, out;

   memset(&prefs, 0, sizeof(prefs));
   memset(&scr, 0, sizeof(scr));
   t_prefs_values(&global);
   t_prefs_values(&mine);
   global.filter = VIDEO_SCREEN_FILTER_SMOOTH;
   scr.count     = 2;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.filter == VIDEO_SCREEN_FILTER_SMOOTH);
   scr.screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_SHARP;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == T_PREF(FILTER));
   CHECK(out.filter == VIDEO_SCREEN_FILTER_SHARP);
   mine.filter = VIDEO_SCREEN_FILTER_SMOOTH;
   video_screen_prefs_set(&prefs, 1, T_PREF(FILTER), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.filter == VIDEO_SCREEN_FILTER_SMOOTH);
   memset(&prefs, 0, sizeof(prefs));
   scr.screens[1].flags = 0;
   global.filter        = VIDEO_SCREEN_FILTER_SHARP;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.filter == VIDEO_SCREEN_FILTER_SHARP);
}

/* Integer Scale: the user's, else On for INTEGER, else the global */
static void test_resolve_integer(void)
{
   video_screen_prefs_t prefs;
   video_views_screens_t scr;
   video_screen_values_t global, mine, out;

   memset(&prefs, 0, sizeof(prefs));
   memset(&scr, 0, sizeof(scr));
   t_prefs_values(&global);
   t_prefs_values(&mine);
   global.integer       = VIDEO_SCREEN_INTEGER_OFF;
   scr.count            = 2;
   scr.screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_INTEGER;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out)
         == T_PREF(INTEGER));
   CHECK(out.integer == VIDEO_SCREEN_INTEGER_ON);
   mine.integer = VIDEO_SCREEN_INTEGER_OFF;
   video_screen_prefs_set(&prefs, 1, T_PREF(INTEGER), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.integer == VIDEO_SCREEN_INTEGER_OFF);
   memset(&prefs, 0, sizeof(prefs));
   scr.screens[1].flags = 0;
   global.integer       = VIDEO_SCREEN_INTEGER_ON;
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 1, &out) == 0);
   CHECK(out.integer == VIDEO_SCREEN_INTEGER_ON);
}

/* @n screens, each SHOWN and ACTIVE, nothing set */
static void t_arrange_begin(t_arrange_t *a, unsigned n)
{
   unsigned i;
   memset(a, 0, sizeof(*a));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      t_prefs_values(&a->global[i]);
   a->scr.count       = n;
   a->map.num_screens = n;
   a->images          = true;
}

static void t_arrange_user(t_arrange_t *a, unsigned s, const char *display)
{
   video_screen_values_t v;
   t_prefs_values(&v);
   strcpy(v.display, display);
   video_screen_prefs_set(&a->prefs, s, T_PREF(DISPLAY), &v);
}

static void t_arrange_core_over(t_arrange_t *a, unsigned s, unsigned base)
{
   a->scr.screens[s].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   a->scr.screens[s].base = base;
}

/* Junk in every field the step writes, so it must write them all */
static void t_arrange_junk(video_views_map_t *map)
{
   unsigned i;
   map->left_out = map->blank = map->over = ~0u;
   map->integer  = map->integer_core = ~0u;
   map->base     = map->anchor = 0xffffffffu;
   memset(map->opacity, 0xa5, sizeof(map->opacity));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      map->size[i] = 9.0f;
}

static void t_arrange_run(t_arrange_t *a)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      a->defaults[s] = video_screen_prefs_resolve(&a->prefs, &a->scr,
            &a->global[s], s, &a->resolved[s]);
   t_arrange_junk(&a->map);
   video_screen_prefs_arrange(a->resolved, a->defaults, &a->scr, a->images,
         a->turned, &a->map);
}

/* Nothing at or past @n */
static int t_arrange_clear_past(const video_views_map_t *map, unsigned n)
{
   unsigned s;
   unsigned high = ~((1u << n) - 1u);
   if ((map->over | map->left_out | map->blank | map->integer
            | map->integer_core) & high)
      return 0;
   for (s = n; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (     VIDEO_VIEWS_NIBBLE(map->base, s)
            || VIDEO_VIEWS_NIBBLE(map->anchor, s)
            || map->opacity[s] || map->size[s] != 0.0f)
         return 0;
   return 1;
}

static void test_arrange_masks(void)
{
   video_views_screens_t scr;
   video_views_map_t map;
   video_screen_values_t resolved[RETRO_VIDEO_VIEWS_MAX];
   unsigned defaults[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;

   memset(&scr, 0, sizeof(scr));
   memset(&map, 0, sizeof(map));
   memset(defaults, 0, sizeof(defaults));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      t_prefs_values(&resolved[i]);
   scr.count            = 4;
   scr.screens[1].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   scr.screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   strcpy(resolved[3].display, VIDEO_WINDOW_DISPLAY_OFF);
   map.num_screens = 4;
   t_arrange_junk(&map);
   video_screen_prefs_arrange(resolved, defaults, &scr, true, false, &map);
   CHECK(map.left_out == 0xC && map.blank == 0x2 && !map.over);
   CHECK(t_arrange_clear_past(&map, 4));
   map.num_screens = 2;
   t_arrange_junk(&map);
   video_screen_prefs_arrange(resolved, defaults, &scr, true, false, &map);
   CHECK(map.left_out == 0 && map.blank == 0x2);
   CHECK(t_arrange_clear_past(&map, 2));
   /* Entries past count are stale. */
   map.num_screens        = 4;
   scr.count              = 2;
   scr.screens[3].state   = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   resolved[3].display[0] = '\0';
   t_arrange_junk(&map);
   video_screen_prefs_arrange(resolved, defaults, &scr, true, false, &map);
   CHECK(map.left_out == 0 && map.blank == 0x2);
   /* No screen information. */
   strcpy(resolved[1].display, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_junk(&map);
   video_screen_prefs_arrange(resolved, defaults, NULL, true, false, &map);
   CHECK(map.left_out == 0x2 && map.blank == 0);
   scr.count = 0;
   t_arrange_junk(&map);
   video_screen_prefs_arrange(resolved, defaults, &scr, true, false, &map);
   CHECK(map.left_out == 0x2 && map.blank == 0);
   CHECK(t_arrange_clear_past(&map, 4));
}

static void test_prefs_set(void)
{
   video_screen_prefs_t prefs;
   video_screen_values_t v;
   unsigned both = T_PREF(WINDOW_FULLSCREEN) | T_PREF(XR_SCALE);

   CHECK(VIDEO_SCREEN_PREF_XR_PLACE == (T_PREF(XR_X) | T_PREF(XR_Y)
         | T_PREF(XR_Z) | T_PREF(XR_YAW) | T_PREF(XR_PITCH)
         | T_PREF(XR_ROLL) | T_PREF(XR_SCALE)));
   CHECK(VIDEO_SCREEN_PREF_XR_ALL
         == (VIDEO_SCREEN_PREF_XR_PLACE | T_PREF(XR_VISIBLE)));

   memset(&prefs, 0, sizeof(prefs));
   t_prefs_values(&v);
   v.window_fullscreen = true;
   video_screen_prefs_set(&prefs, 2, both, &v);
   CHECK(prefs.set[2] == both && prefs.dirty);
   CHECK(prefs.values[2].window_fullscreen && prefs.values[2].xr.scale == 1.0f);
   CHECK(!prefs.set[0] && !prefs.set[1] && !prefs.set[3]);
   /* The same values again change nothing. */
   prefs.dirty = false;
   video_screen_prefs_set(&prefs, 2, both, &v);
   CHECK(!prefs.dirty);
   v.xr.scale = 3.0f;
   video_screen_prefs_set(&prefs, 2, T_PREF(XR_SCALE), &v);
   CHECK(prefs.dirty && prefs.values[2].xr.scale == 3.0f);
   /* Clearing an unset bit changes nothing; a set one is cleared. */
   prefs.dirty = false;
   video_screen_prefs_set(&prefs, 2, T_PREF(DISPLAY), NULL);
   CHECK(!prefs.dirty && prefs.set[2] == both);
   video_screen_prefs_set(&prefs, 2, T_PREF(XR_SCALE), NULL);
   CHECK(prefs.dirty && prefs.set[2] == T_PREF(WINDOW_FULLSCREEN));
}

/* Shader, Filter and Integer Scale entries; Auto is no entry */
static void test_prefs_set_new_bits(void)
{
   static const unsigned bits[3] = {
      T_PREF(SHADER), T_PREF(FILTER), T_PREF(INTEGER)
   };
   static const char *const keys[3] = {
      "video_screen2_shader", "video_screen2_filter", "video_screen2_integer"
   };
   video_screen_prefs_t prefs;
   video_screen_values_t v;
   char key[64];
   unsigned i;

   memset(&prefs, 0, sizeof(prefs));
   t_prefs_values(&v);
   v.shader  = VIDEO_SCREEN_SHADER_NONE;
   v.filter  = VIDEO_SCREEN_FILTER_SHARP;
   v.integer = VIDEO_SCREEN_INTEGER_OFF;
   for (i = 0; i < 3; i++)
   {
      prefs.dirty = false;
      video_screen_prefs_set(&prefs, 1, bits[i], &v);
      CHECK(prefs.dirty && (prefs.set[1] & bits[i]));
      prefs.dirty = false;
      video_screen_prefs_set(&prefs, 1, bits[i], &v);
      CHECK(!prefs.dirty);
   }
   CHECK(prefs.set[1] == (bits[0] | bits[1] | bits[2]));
   CHECK(prefs.values[1].shader == VIDEO_SCREEN_SHADER_NONE);
   CHECK(prefs.values[1].filter == VIDEO_SCREEN_FILTER_SHARP);
   CHECK(prefs.values[1].integer == VIDEO_SCREEN_INTEGER_OFF);
   v.shader  = VIDEO_SCREEN_SHADER_GAME;
   v.filter  = VIDEO_SCREEN_FILTER_SMOOTH;
   v.integer = VIDEO_SCREEN_INTEGER_ON;
   for (i = 0; i < 3; i++)
   {
      prefs.dirty = false;
      video_screen_prefs_set(&prefs, 1, bits[i], &v);
      CHECK(prefs.dirty);
   }
   CHECK(prefs.values[1].shader == VIDEO_SCREEN_SHADER_GAME);
   CHECK(prefs.values[1].filter == VIDEO_SCREEN_FILTER_SMOOTH);
   CHECK(prefs.values[1].integer == VIDEO_SCREEN_INTEGER_ON);
   /* Auto clears its entry and takes the others */
   v.filter    = VIDEO_SCREEN_FILTER_AUTO;
   v.integer   = VIDEO_SCREEN_INTEGER_OFF;
   prefs.dirty = false;
   video_screen_prefs_set(&prefs, 1, bits[1] | bits[2], &v);
   CHECK(prefs.dirty && prefs.set[1] == (bits[0] | bits[2]));
   CHECK(prefs.values[1].integer == VIDEO_SCREEN_INTEGER_OFF);
   v.integer   = VIDEO_SCREEN_INTEGER_AUTO;
   prefs.dirty = false;
   video_screen_prefs_set(&prefs, 1, bits[2], &v);
   CHECK(prefs.dirty && prefs.set[1] == bits[0]);
   prefs.dirty = false;
   video_screen_prefs_set(&prefs, 1, bits[1] | bits[2], &v);
   CHECK(!prefs.dirty && prefs.set[1] == bits[0]);
   video_screen_prefs_set(&prefs, 1, bits[0], NULL);
   CHECK(prefs.dirty && !prefs.set[1]);
   for (i = 0; i < 3; i++)
   {
      video_screen_prefs_key(1, VIDEO_SCREEN_PREF_SHADER + i, key,
            sizeof(key));
      CHECK(!strcmp(key, keys[i]));
   }
}

#define T_LAYOUT(p) VIDEO_LAYOUT_PREF_BIT(VIDEO_LAYOUT_PREF_##p)

/* Whether @a and @b hold the same layout values */
static bool t_layout_is(const video_layout_values_t *a,
      const video_layout_values_t *b)
{
   return     a->layout         == b->layout
           && a->swap           == b->swap
           && a->ratio          == b->ratio
           && a->gap            == b->gap
           && a->small_position == b->small_position
           && a->small_size     == b->small_size
           && a->rotation       == b->rotation;
}

static void test_layout_prefs(void)
{
   video_screen_prefs_t prefs;
   video_layout_values_t global, mine, want, out;
   unsigned p;

   memset(&prefs, 0, sizeof(prefs));
   memset(&global, 0, sizeof(global));
   global.layout         = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   global.ratio          = 3.0f;
   global.gap            = 8;
   global.small_position = VIDEO_SMALL_POSITION_BELOW;
   global.small_size     = 75;
   video_layout_set_resolve(NULL, -1, &global, &out);
   CHECK(t_layout_is(&out, &global));
   video_layout_set_resolve(&prefs.layouts, -1, &global, &out);
   CHECK(t_layout_is(&out, &global));

   /* The two set from the store, the rest global */
   memset(&mine, 0, sizeof(mine));
   mine.layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   mine.swap   = true;
   video_layout_set_put(&prefs.layouts, -1,
         T_LAYOUT(LAYOUT) | T_LAYOUT(SWAP), &mine);
   CHECK(prefs.layouts.set == (T_LAYOUT(LAYOUT) | T_LAYOUT(SWAP)));
   CHECK(prefs.layouts.dirty);
   want        = global;
   want.layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   want.swap   = true;
   video_layout_set_resolve(&prefs.layouts, -1, &global, &out);
   CHECK(t_layout_is(&out, &want));
   /* In place, as the driver resolves */
   out = global;
   video_layout_set_resolve(&prefs.layouts, -1, &out, &out);
   CHECK(t_layout_is(&out, &want));

   /* The same values again change nothing */
   prefs.layouts.dirty = false;
   video_layout_set_put(&prefs.layouts, -1,
         T_LAYOUT(LAYOUT) | T_LAYOUT(SWAP), &mine);
   CHECK(!prefs.layouts.dirty);
   mine.layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   video_layout_set_put(&prefs.layouts, -1, T_LAYOUT(LAYOUT), &mine);
   CHECK(prefs.layouts.dirty);
   CHECK(prefs.layouts.values.layout == VIDEO_SCREEN_LAYOUT_SINGLE);

   /* Clearing one unset changes nothing; one set shows the global value */
   prefs.layouts.dirty = false;
   video_layout_set_put(&prefs.layouts, -1, T_LAYOUT(GAP), NULL);
   CHECK(!prefs.layouts.dirty);
   video_layout_set_put(&prefs.layouts, -1, T_LAYOUT(LAYOUT), NULL);
   CHECK(prefs.layouts.dirty && prefs.layouts.set == T_LAYOUT(SWAP));
   video_layout_set_resolve(&prefs.layouts, -1, &global, &out);
   want.layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   CHECK(t_layout_is(&out, &want));

   /* A value stored equal to a cleared one's is a change too */
   prefs.layouts.dirty = false;
   video_layout_set_put(&prefs.layouts, -1, T_LAYOUT(LAYOUT), &mine);
   CHECK(prefs.layouts.dirty && (prefs.layouts.set & T_LAYOUT(LAYOUT)));

   /* Each from the store, alone */
   mine.swap           = true;
   mine.ratio          = 4.5f;
   mine.gap            = 40;
   mine.small_position = VIDEO_SMALL_POSITION_LEFT_TOP;
   mine.small_size     = 50;
   mine.rotation       = 2;
   for (p = 0; p < VIDEO_LAYOUT_PREF_COUNT; p++)
   {
      memset(&prefs, 0, sizeof(prefs));
      video_layout_set_put(&prefs.layouts, -1, VIDEO_LAYOUT_PREF_BIT(p), &mine);
      want = global;
      switch (p)
      {
         case VIDEO_LAYOUT_PREF_LAYOUT:
            want.layout         = mine.layout;
            break;
         case VIDEO_LAYOUT_PREF_SWAP:
            want.swap           = mine.swap;
            break;
         case VIDEO_LAYOUT_PREF_RATIO:
            want.ratio          = mine.ratio;
            break;
         case VIDEO_LAYOUT_PREF_GAP:
            want.gap            = mine.gap;
            break;
         case VIDEO_LAYOUT_PREF_SMALL_POSITION:
            want.small_position = mine.small_position;
            break;
         case VIDEO_LAYOUT_PREF_ROTATION:
            want.rotation       = mine.rotation;
            break;
         default:
            want.small_size     = mine.small_size;
            break;
      }
      video_layout_set_resolve(&prefs.layouts, -1, &global, &out);
      CHECK(t_layout_is(&out, &want));
   }
}

static void test_layout_pref_valid(void)
{
   static const struct
   {
      unsigned pref;
      double value;
      bool valid;
   } cases[] = {
      { VIDEO_LAYOUT_PREF_LAYOUT,         0,    true  },
      { VIDEO_LAYOUT_PREF_LAYOUT,         5,    true  },
      { VIDEO_LAYOUT_PREF_LAYOUT,         6,    false },
      { VIDEO_LAYOUT_PREF_SWAP,           1,    true  },
      { VIDEO_LAYOUT_PREF_RATIO,          1.5,  true  },
      { VIDEO_LAYOUT_PREF_RATIO,          5,    true  },
      { VIDEO_LAYOUT_PREF_RATIO,          1.25, false },
      { VIDEO_LAYOUT_PREF_RATIO,          5.5,  false },
      { VIDEO_LAYOUT_PREF_GAP,            0,    true  },
      { VIDEO_LAYOUT_PREF_GAP,            256,  true  },
      { VIDEO_LAYOUT_PREF_GAP,            257,  false },
      { VIDEO_LAYOUT_PREF_SMALL_POSITION, 7,    true  },
      { VIDEO_LAYOUT_PREF_SMALL_POSITION, 8,    false },
      { VIDEO_LAYOUT_PREF_SMALL_SIZE,     50,   true  },
      { VIDEO_LAYOUT_PREF_SMALL_SIZE,     100,  true  },
      { VIDEO_LAYOUT_PREF_SMALL_SIZE,     49,   false },
      { VIDEO_LAYOUT_PREF_SMALL_SIZE,     101,  false },
      { VIDEO_LAYOUT_PREF_ROTATION,       0,    true  },
      { VIDEO_LAYOUT_PREF_ROTATION,       3,    true  },
      { VIDEO_LAYOUT_PREF_ROTATION,       4,    false },
      { VIDEO_LAYOUT_PREF_COUNT,          0,    false }
   };
   unsigned i;
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      /* Every other value out of its range */
      video_layout_values_t v;
      unsigned value   = (unsigned)cases[i].value;
      v.layout         = v.gap = v.small_position = v.small_size = 9999;
      v.rotation       = 9999;
      v.ratio          = 0.0f;
      v.swap           = false;
      switch (cases[i].pref)
      {
         case VIDEO_LAYOUT_PREF_LAYOUT:
            v.layout         = value;
            break;
         case VIDEO_LAYOUT_PREF_SWAP:
            v.swap           = value != 0;
            break;
         case VIDEO_LAYOUT_PREF_RATIO:
            v.ratio          = (float)cases[i].value;
            break;
         case VIDEO_LAYOUT_PREF_GAP:
            v.gap            = value;
            break;
         case VIDEO_LAYOUT_PREF_SMALL_POSITION:
            v.small_position = value;
            break;
         case VIDEO_LAYOUT_PREF_SMALL_SIZE:
            v.small_size     = value;
            break;
         case VIDEO_LAYOUT_PREF_ROTATION:
            v.rotation       = value;
            break;
         default:
            break;
      }
      CHECK(video_layout_pref_valid(&v, cases[i].pref) == cases[i].valid);
   }
}

static void test_emphasis_hold(void)
{
   video_views_emphasis_t e;
   unsigned i;

   memset(&e, 0, sizeof(e));
   CHECK(video_views_emphasis_take(&e, 1) == 1);
   for (i = 0; i < 50; i++)
   {
      CHECK(video_views_emphasis_take(&e, 2) == 1);
      CHECK(video_views_emphasis_take(&e, 1) == 1);
   }
   for (i = 1; i < VIDEO_VIEWS_EMPHASIS_HOLD; i++)
      CHECK(video_views_emphasis_take(&e, 2) == 1);
   CHECK(video_views_emphasis_take(&e, 2) == 2);
   /* A third value starts the count again */
   for (i = 1; i < VIDEO_VIEWS_EMPHASIS_HOLD; i++)
      CHECK(video_views_emphasis_take(&e, 4) == 2);
   for (i = 1; i < VIDEO_VIEWS_EMPHASIS_HOLD; i++)
      CHECK(video_views_emphasis_take(&e, 0) == 2);
   CHECK(video_views_emphasis_take(&e, 0) == 0);
   /* None emphasised is a first value too */
   memset(&e, 0, sizeof(e));
   CHECK(video_views_emphasis_take(&e, 0) == 0);
   CHECK(video_views_emphasis_take(&e, 1) == 0);
}

static void test_prefs_key(void)
{
   static const char *const suffix[VIDEO_SCREEN_PREF_COUNT] = {
      "display", "window_fullscreen", "window_x", "window_y",
      "window_width", "window_height", "window_pos_set", "xr_x", "xr_y",
      "xr_z", "xr_yaw", "xr_pitch", "xr_roll", "xr_scale", "xr_visible",
      "corner", "size", "opacity", "shader", "filter", "integer"
   };
   char key[64], want[64];
   unsigned p;

   CHECK(video_screen_prefs_key(1, VIDEO_SCREEN_PREF_XR_VISIBLE, key,
         sizeof(key)) == strlen("video_screen2_xr_visible"));
   CHECK(!strcmp(key, "video_screen2_xr_visible"));
   video_screen_prefs_key(0, VIDEO_SCREEN_PREF_WINDOW_POS_SET, key, sizeof(key));
   CHECK(!strcmp(key, "video_screen1_window_pos_set"));
   video_screen_prefs_key(7, VIDEO_SCREEN_PREF_DISPLAY, key, sizeof(key));
   CHECK(!strcmp(key, "video_screen8_display"));
   video_screen_prefs_key(0, VIDEO_SCREEN_PREF_WINDOW_WIDTH, key, sizeof(key));
   CHECK(!strcmp(key, "video_screen1_window_width"));
   video_screen_prefs_key(0, VIDEO_SCREEN_PREF_CORNER, key, sizeof(key));
   CHECK(!strcmp(key, "video_screen1_corner"));
   video_screen_prefs_key(7, VIDEO_SCREEN_PREF_OPACITY, key, sizeof(key));
   CHECK(!strcmp(key, "video_screen8_opacity"));
   CHECK(video_screen_prefs_key(9, VIDEO_SCREEN_PREF_DISPLAY, key,
         sizeof(key)) == sizeof("video_screen10_display") - 1);
   CHECK(!strcmp(key, "video_screen10_display"));
   CHECK(video_screen_prefs_key(7, VIDEO_SCREEN_PREF_DISPLAY, key,
         sizeof("video_screen8_displa")) == sizeof("video_screen8_display") - 1);
   CHECK(!strcmp(key, "video_screen8_displa"));
   /* Every key as configuration.c names it. */
   for (p = 0; p < VIDEO_SCREEN_PREF_COUNT; p++)
   {
      strcpy(want, "video_screen3_");
      strcat(want, suffix[p]);
      video_screen_prefs_key(2, p, key, sizeof(key));
      CHECK(!strcmp(key, want));
   }
   CHECK(video_screen_prefs_key(0, VIDEO_SCREEN_PREF_COUNT, key,
         sizeof(key)) == 0 && !*key);
}

#define T_NIB(bits, s) VIDEO_VIEWS_NIBBLE(bits, s)

static void test_arrange_core_over(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && !a.map.left_out && !a.map.blank);
   CHECK(T_NIB(a.map.base, 1) == 0);
   CHECK(T_NIB(a.map.anchor, 1) == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT);
   CHECK(a.map.size[1] == 0.25f && a.map.opacity[1] == 255);
   /* The root has none of an inset's fields */
   CHECK(!T_NIB(a.map.anchor, 0) && !a.map.opacity[0] && !a.map.size[0]);
   CHECK(t_arrange_clear_past(&a.map, 2));
   a.scr.screens[1].anchor  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   a.scr.screens[1].size    = 0.5f;
   a.scr.screens[1].opacity = 0.75f;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2);
   CHECK(T_NIB(a.map.anchor, 1) == RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT);
   CHECK(a.map.size[1] == 0.5f && a.map.opacity[1] == 191);
   /* The core's own opacity, not its rounded percent (33 %: 84) */
   a.scr.screens[1].opacity = 0.334f;
   t_arrange_run(&a);
   CHECK(a.map.opacity[1] == 85);
   /* Sent with opacity 0: the default */
   a.scr.screens[1].opacity = 0.0f;
   t_arrange_run(&a);
   CHECK(a.map.opacity[1] == 255);
   /* Never invisible */
   a.scr.screens[1].opacity = 0.001f;
   t_arrange_run(&a);
   CHECK(a.map.opacity[1] == 1);
}

static void test_arrange_user_values(void)
{
   static t_arrange_t a;
   video_screen_values_t v;
   const unsigned three = T_PREF(CORNER) | T_PREF(SIZE) | T_PREF(OPACITY);

   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   a.scr.screens[1].anchor  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   a.scr.screens[1].size    = 0.5f;
   a.scr.screens[1].opacity = 0.75f;
   t_prefs_values(&v);
   v.corner  = RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT;
   v.size    = 40;
   v.opacity = 50;
   video_screen_prefs_set(&a.prefs, 1, three, &v);
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2);
   CHECK(T_NIB(a.map.anchor, 1) == RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT);
   CHECK(a.map.size[1] == 0.40f && a.map.opacity[1] == 128);
   v.size = 150;
   video_screen_prefs_set(&a.prefs, 1, T_PREF(SIZE), &v);
   t_arrange_run(&a);
   CHECK(a.map.size[1] == 1.0f);
   /* The global values where neither the user nor the core gives one */
   video_screen_prefs_set(&a.prefs, 1, three, NULL);
   a.scr.screens[1].anchor  = 0;
   a.scr.screens[1].size    = 0.0f;
   a.scr.screens[1].opacity = 0.0f;
   a.global[1].corner       = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT;
   a.global[1].size         = 30;
   a.global[1].opacity      = 20;
   t_arrange_run(&a);
   CHECK(T_NIB(a.map.anchor, 1) == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT);
   CHECK(a.map.size[1] == 0.3f && a.map.opacity[1] == 51);
}

static void test_arrange_user_over(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_user(&a, 1, "over:1");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && !a.map.left_out);
   CHECK(T_NIB(a.map.base, 1) == 0);
   CHECK(T_NIB(a.map.anchor, 1) == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT);
   CHECK(a.map.size[1] == 0.25f && a.map.opacity[1] == 255);
   CHECK(t_arrange_clear_past(&a.map, 2));
   /* The global setting too */
   memset(&a.prefs, 0, sizeof(a.prefs));
   strcpy(a.global[1].display, "over:1");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && T_NIB(a.map.base, 1) == 0);
}

/* A hand-edited or stale Over value is laid out as on Auto */
static void test_arrange_user_over_invalid(void)
{
   static t_arrange_t a;
   static const char *const bad[] = { "over:2", "over:9", "over:3", "over:x" };
   unsigned i;

   for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      t_arrange_begin(&a, 2);
      t_arrange_user(&a, 1, bad[i]);
      t_arrange_run(&a);
      CHECK(a.map.over == 0 && !a.map.left_out);
      CHECK(!T_NIB(a.map.anchor, 1) && !a.map.opacity[1] && !a.map.size[1]);
      CHECK(!strcmp(a.resolved[1].display, bad[i]));
   }
   /* A base with no view */
   t_arrange_begin(&a, 2);
   t_arrange_user(&a, 1, "over:1");
   a.map.viewless = 0x1;
   t_arrange_run(&a);
   CHECK(a.map.over == 0);
   /* Auto is the core's own show: its OVER, its HIDDEN */
   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   t_arrange_user(&a, 1, "over:2");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && T_NIB(a.map.base, 1) == 0);
   CHECK(a.map.size[1] == 0.25f && a.map.opacity[1] == 255);
   a.scr.screens[1].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   t_arrange_run(&a);
   CHECK(a.map.over == 0 && a.map.left_out == 0x2);
   /* A stale entry past count is SHOWN */
   a.scr.screens[1].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   a.scr.count           = 1;
   t_arrange_run(&a);
   CHECK(a.map.over == 0 && !a.map.left_out);
}

/* One level: an inset over an inset goes over that one's root */
static void test_arrange_flatten(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 3);
   t_arrange_core_over(&a, 1, 0);
   t_arrange_user(&a, 0, "over:3");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x3 && !a.map.left_out);
   CHECK(T_NIB(a.map.base, 0) == 2 && T_NIB(a.map.base, 1) == 2);
   CHECK(a.map.opacity[0] == 255 && a.map.opacity[1] == 255);
   /* A chain of the user's own */
   t_arrange_begin(&a, 3);
   t_arrange_user(&a, 0, "over:2");
   t_arrange_user(&a, 1, "over:3");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x3);
   CHECK(T_NIB(a.map.base, 0) == 2 && T_NIB(a.map.base, 1) == 2);
}

static void test_arrange_mutual(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_user(&a, 0, "over:2");
   t_arrange_user(&a, 1, "over:1");
   t_arrange_run(&a);
   CHECK(a.map.over == 0 && !a.map.left_out);
   /* Both on Auto: the core's OVER, flattened again */
   t_arrange_core_over(&a, 1, 0);
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && T_NIB(a.map.base, 1) == 0);
   /* A chain into a loop has no root */
   t_arrange_begin(&a, 3);
   t_arrange_user(&a, 0, "over:2");
   t_arrange_user(&a, 1, "over:3");
   t_arrange_user(&a, 2, "over:2");
   t_arrange_run(&a);
   CHECK(a.map.over == 0);
}

static void test_arrange_user_wins(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_user(&a, 0, "over:2");
   t_arrange_core_over(&a, 1, 0);
   t_arrange_run(&a);
   CHECK(a.map.over == 0x1 && T_NIB(a.map.base, 0) == 1);
   CHECK(!T_NIB(a.map.anchor, 1) && !a.map.opacity[1]);
}

static void test_arrange_base_left_out(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x3 && a.map.over == 0x2);
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   a.scr.screens[0].show  = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x3);
   t_arrange_begin(&a, 2);
   t_arrange_user(&a, 0, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 1, "over:1");
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x3 && a.map.over == 0x2);
   /* Re-based past a base left out: still left out with it */
   t_arrange_begin(&a, 3);
   t_arrange_core_over(&a, 1, 0);
   t_arrange_user(&a, 0, "over:3");
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x3 && T_NIB(a.map.base, 1) == 2);
}

static void test_arrange_blank_inset(void)
{
   static t_arrange_t a;

   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   a.scr.screens[1].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && a.map.blank == 0x2 && !a.map.left_out);
   /* Over a blank base, drawn */
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   a.scr.screens[1].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && a.map.blank == 0x1 && !a.map.left_out);
}

/* A shown screen keeps the core's base and size; the user's Size is an
 * inset's */
static void test_arrange_shown_sized(void)
{
   static t_arrange_t a;
   video_screen_values_t v;

   t_arrange_begin(&a, 3);
   a.scr.screens[1].size = 0.25f;
   t_arrange_run(&a);
   CHECK(a.map.over == 0 && T_NIB(a.map.base, 1) == 0);
   CHECK(a.map.size[1] == 0.25f && !a.map.opacity[1]);
   CHECK(!T_NIB(a.map.anchor, 1));
   a.scr.screens[1].base = 2;
   t_prefs_values(&v);
   v.size = 40;
   video_screen_prefs_set(&a.prefs, 1, T_PREF(SIZE), &v);
   video_screen_prefs_set(&a.prefs, 0, T_PREF(SIZE), &v);
   t_arrange_run(&a);
   CHECK(T_NIB(a.map.base, 1) == 2 && a.map.size[1] == 0.25f);
   CHECK(!a.map.size[0] && !a.map.size[2]);
   CHECK(t_arrange_clear_past(&a.map, 3));
}

/* @l's IMAGE placements */
static unsigned t_images_placed(const video_views_layout_t *l)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < l->num_placements; i++)
      if (l->placements[i].flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
         n++;
   return n;
}

/* Without IMAGES an image screen, root or inset, is left out as ABSENT,
 * and an inset over it with it; the others keep their values. */
static void test_arrange_images_off(void)
{
   static t_arrange_t a;
   video_views_map_t on;
   video_views_layout_t l;
   unsigned s;

   t_arrange_begin(&a, 3);
   map_dsi(&a.map);
   t_arrange_run(&a);
   on = a.map;
   CHECK(on.left_out == 0);
   t_side_layout(&a.map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(t_images_placed(&l) == 1);
   a.images = false;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x4);
   CHECK(!((a.map.over ^ on.over) & 0x3));
   CHECK(!((a.map.blank ^ on.blank) & 0x3));
   for (s = 0; s < 2; s++)
      CHECK(   T_NIB(a.map.base, s) == T_NIB(on.base, s)
            && T_NIB(a.map.anchor, s) == T_NIB(on.anchor, s)
            && a.map.size[s] == on.size[s]
            && a.map.opacity[s] == on.opacity[s]);
   CHECK(t_arrange_clear_past(&a.map, 3));
   t_side_layout(&a.map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2 && !t_images_placed(&l));

   /* The user's Over Top on the VMU */
   a.images = true;
   t_arrange_user(&a, 2, "over:1");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && a.map.left_out == 0);
   t_side_layout(&a.map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3 && t_images_placed(&l) == 1);
   a.images = false;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && a.map.left_out == 0x4);
   t_side_layout(&a.map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2 && !t_images_placed(&l));

   /* Bottom over the VMU */
   t_arrange_begin(&a, 3);
   map_dsi(&a.map);
   t_arrange_user(&a, 1, "over:3");
   a.images = false;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && a.map.left_out == 0x6);
}

/* A screen in the map's rules_out is left out as ABSENT, an image or
 * not, and an inset over it with it; the others keep their values. */
static void test_arrange_rules_out(void)
{
   static t_arrange_t a;
   video_views_map_t on;
   video_views_layout_t l;
   unsigned s;

   t_arrange_begin(&a, 3);
   map_dsi(&a.map);
   t_arrange_run(&a);
   on = a.map;
   CHECK(on.left_out == 0);
   a.map.rules_out = 0x4;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x4 && a.map.rules_out == 0x4);
   CHECK(!((a.map.over ^ on.over) & 0x3));
   CHECK(!((a.map.blank ^ on.blank) & 0x3));
   for (s = 0; s < 2; s++)
      CHECK(   T_NIB(a.map.base, s) == T_NIB(on.base, s)
            && T_NIB(a.map.anchor, s) == T_NIB(on.anchor, s)
            && a.map.size[s] == on.size[s]
            && a.map.opacity[s] == on.opacity[s]);
   CHECK(t_arrange_clear_past(&a.map, 3));
   t_side_layout(&a.map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2 && !t_images_placed(&l));

   /* Bottom over the VMU */
   t_arrange_begin(&a, 3);
   map_dsi(&a.map);
   a.map.rules_out = 0x4;
   t_arrange_user(&a, 1, "over:3");
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && a.map.left_out == 0x6);

   /* A screen with a view, BLANK: no place, so not drawn black */
   t_arrange_begin(&a, 2);
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   a.map.rules_out        = 0x1;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x1 && !a.map.blank && !a.map.over);

   /* An inset that is itself in rules_out */
   t_arrange_begin(&a, 2);
   t_arrange_core_over(&a, 1, 0);
   a.map.rules_out = 0x2;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x2 && a.map.left_out == 0x2);

   /* A bit at or past num_screens is not a screen */
   t_arrange_begin(&a, 2);
   a.map.rules_out = 0x4;
   t_arrange_run(&a);
   CHECK(!a.map.left_out && t_arrange_clear_past(&a.map, 2));
}

/* Without compositor support a LAYER has no place of its own. */
static void test_arrange_layer(void)
{
   static t_arrange_t a;
   struct retro_video_views in;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   CHECK(a.map.layer == 0x8 && !a.map.rules_out);
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0x8 && !a.map.over && a.map.layer == 0x8);
   CHECK(t_arrange_clear_past(&a.map, 4));
   a.images = false;
   t_arrange_run(&a);
   CHECK(a.map.left_out == 0xc);

   /* Over a LAYER is laid out as on Auto */
   a.images = true;
   t_arrange_user(&a, 1, "over:4");
   t_arrange_run(&a);
   CHECK(!a.map.over && a.map.left_out == 0x8);

   /* The core's OVER can name a layer; the user's picker cannot. */
   t_dsl_screens[2].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_dsl_screens[2].base = 3;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && a.map.left_out == 0xc);
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_run(&a);
   CHECK(a.map.stack.bounds == 0x8 && !a.map.left_out);
   CHECK(a.map.over == 0x4 && VIDEO_VIEWS_NIBBLE(a.map.base, 2) == 3);
   CHECK(video_views_roots(&a.map) == 0x3);
   CHECK(video_views_with_insets(&a.map, 0x9) == 0x5);
   CHECK(video_views_with_insets(&a.map, 0x8) == 0);

   /* Top's stack follows it over Bottom; the inset on Gel follows too. */
   t_arrange_user(&a, 1, "");
   t_arrange_user(&a, 0, "over:2");
   t_arrange_run(&a);
   CHECK(a.map.stack.bounds == 0x8 && !a.map.left_out);
   CHECK(a.map.stack.layers[3].root == 0
         && a.map.over == 0x5 && VIDEO_VIEWS_NIBBLE(a.map.base, 2) == 3);
   CHECK(video_views_roots(&a.map) == 0x2);
   CHECK(video_views_with_insets(&a.map, 0x2) == 0x7);
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   CHECK(!a.map.stack.bounds && a.map.left_out == 0xf);
   CHECK(!a.map.rules_out && !video_views_roots(&a.map));

   t_arrange_user(&a, 1, "");
   t_arrange_user(&a, 3, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   CHECK(!a.map.stack.bounds && a.map.left_out == 0xc);
}

static void test_stack_bounds(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_extent_t bounds;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_screen_t *art = &a.scr.screens[3];

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_image.aspect_ratio = 16.0f / 9.0f;
   t_dsl_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY
      | VIDEO_VIEWS_CAP_UPRIGHT;
   a.turned = true;
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   art->x = 0.5f;
   art->height = 1.0f;
   t_arrange_run(&a);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 1, &bounds));
   CHECK(fabs(bounds.x + 37.0 / 54.0) < 1e-6
         && fabs(bounds.width - 64.0 / 27.0) < 1e-6
         && bounds.y == 0.0f && bounds.height == 1.0f);
   params_init(&p, &a.map, 640, 360);
   p.rotation = p.core_rotation = 1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 185, 0, 270, 360));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 640, 360));
   CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == 1
         && VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags) == 0);
   p.single_aspect = 2.0f;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 230, 0, 180, 360));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 640, 360));
   p.single_aspect = 0.0f;

   art->x = 0.0f;
   art->y = 0.5f;
   art->width = 3.0f;
   art->height = 0.0f;
   t_arrange_run(&a);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 3, &bounds));
   CHECK(bounds.x == 0.0f && bounds.width == 3.0f
         && fabs(bounds.y + 17.0 / 128.0) < 1e-6
         && fabs(bounds.height - 81.0 / 64.0) < 1e-6);
   art->width = 0.0f;
   art->height = 64.0f;
   art->x = 0.5f;
   art->y = 0.0f;
   t_arrange_run(&a);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 1, &bounds));
   CHECK(bounds.x == -31.5f && bounds.width == 64.0f && bounds.height == 64.0f);

   art->x = art->y = 64.0f;
   art->height = 0.0f;
   t_arrange_run(&a);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 1, &bounds));
   CHECK(bounds.x == 0.0f && bounds.y == 0.0f
         && bounds.width == 1.0f && bounds.height == 1.0f);
   p.dims = VIDEO_SCALE_PACK(1, 1);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 0, 0, 1, 1));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 1, 1));
   art->state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 1, &bounds));
   CHECK(bounds.x == 0.0f && bounds.y == 0.0f
         && bounds.width == 1.0f && bounds.height == 1.0f);
   t_arrange_user(&a, 3, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   CHECK(!video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 1, &bounds));
   CHECK(!video_views_stack_bounds(&a.map, 8, 4.0f / 3.0f, 1, &bounds));
}

static void test_stack_turns(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x      = 0.25f;
   t_dsl_screens[3].width  = 0.5f;
   t_dsl_screens[3].height = 0.25f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY
      | VIDEO_VIEWS_CAP_UPRIGHT;
   a.turned = true;
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   params_init(&p, &a.map, 300, 400);
   p.core_rotation = p.rotation = 1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 0, 100, 75, 200));
   p.core_rotation = p.rotation = 3;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 225, 100, 75, 200));
   a.map.upright = 1u << 3;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 75, 0, 150, 100));
   p.rotation = 0; /* user adds one CCW turn */
   p.dims = VIDEO_SCALE_PACK(400, 300);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 0, 75, 100, 150));
   CHECK(!VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags)
         && VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags) == 1);

   a.map.upright |= 1u;
   p.rotation = p.core_rotation;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 100, 0, 200, 75));
   CHECK(!VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags)
         && !VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags));

   t_dsl_screens[3].base = 2;
   t_dsl_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 0, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 2, "");
   t_arrange_run(&a);
   p.dims = VIDEO_SCALE_PACK(300, 200);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2 && l.placements[0].view == 2
         && (l.placements[0].flags & VIDEO_VIEWS_PLACEMENT_IMAGE));
   CHECK(rect_is(&l.placements[1].dst, 75, 0, 150, 50));
   CHECK(!VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags)
         && !VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags));
}

static void test_stack_layout(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l, before;
   video_views_rect_t vp;
   video_views_extent_t bounds;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x      = -0.25f;
   t_dsl_screens[3].y      = -0.5f;
   t_dsl_screens[3].width  = 1.5f;
   t_dsl_screens[3].height = 2.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD;
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   params_init(&p, &a.map, 600, 600);
   CHECK(video_views_stack_bounds(&a.map, 0, 4.0f / 3.0f, 0, &bounds));
   CHECK(fabs(4.0 / 3.0 * bounds.width / bounds.height - 1.0) < 1e-6);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 100, 150, 400, 300));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 600, 600));
   CHECK(video_views_placement_screen(&a.map, &l.placements[1]) == 3);
   CHECK(l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_LAYER);
   CHECK(VIDEO_VIEWS_PLACEMENT_BLEND(l.placements[1].flags)
         == RETRO_VIDEO_SCREEN_BLEND_MULTIPLY);
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 255);
   before = l;
   a.scr.screens[3].blend = RETRO_VIDEO_SCREEN_BLEND_ADD;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(!video_views_layout_same(&before, &l));
   a.scr.screens[3].opacity = 0.5f;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 128
         && VIDEO_VIEWS_PLACEMENT_BLEND(l.placements[1].flags)
               == RETRO_VIDEO_SCREEN_BLEND_ADD);

   a.scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2
         && (l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_BLANK));
   a.scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 100, 150, 400, 300));
   t_arrange_user(&a, 3, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 0, 75, 600, 450));
   t_arrange_user(&a, 3, "");
   a.scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   t_arrange_run(&a);

   p.single_aspect = 2.0f;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 200, 400, 200));
   p.single_aspect = 0.0f;
   p.stretch = true;
   p.dims = VIDEO_SCALE_PACK(600, 400);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 100, 400, 200));
   p.stretch = false;
   p.custom_vp = &vp;
   vp.pos = VIDEO_POS_PACK(12, 10);
   vp.dims = VIDEO_SCALE_PACK(480, 320);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 92, 90, 320, 160));

   p.custom_vp = NULL;
   a.global[0].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   p.dims = VIDEO_SCALE_PACK(850, 850);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 169, 233, 512, 384));
   p.dims = VIDEO_SCALE_PACK(300, 300);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 22, 54, 256, 192));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 300, 300));
   CHECK(l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   CHECK(l.placements[1].src.x == 42.0f / 384.0f
         && l.placements[1].src.y == 42.0f / 384.0f
         && l.placements[1].src.width == 300.0f / 384.0f
         && l.placements[1].src.height == 300.0f / 384.0f);

   a.scr.screens[3].x = -63.5f;
   a.scr.screens[3].width = 64.0f;
   p.single_aspect = 10.0f;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2
         && (l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_LAYER));
   CHECK(rect_is(&l.placements[0].dst, 0, 54, 300, 192));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 150, 300));
   CHECK(l.placements[1].src.width == 150.0f / 122880.0f);
   a.scr.screens[3].x = -63.0f;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 300, 300));
   before = l;
   a.scr.screens[3].x = -62.75f;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 300, 300));
   CHECK(!video_views_layout_same(&before, &l));
   a.scr.screens[3].x = 64.0f;
   p.single_aspect = 0.0f;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 22, 54, 256, 192));

   p.exclude_screens = 1;
   video_views_layout(&p, &l);
   CHECK(!l.num_placements);
   p.exclude_screens = 0;
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(!l.num_placements);
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   a.scr.screens[0].show = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(!l.num_placements);
}

static void test_stack_insets(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l, before;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[0].base   = 1;
   t_dsl_screens[0].size   = 0.5f;
   t_dsl_screens[3].x      = -0.25f;
   t_dsl_screens[3].y      = -0.5f;
   t_dsl_screens[3].width  = 1.5f;
   t_dsl_screens[3].height = 2.0f;
   t_dsl_screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_dsl_screens[2].base   = 3;
   t_dsl_screens[2].size   = 0.25f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_run(&a);
   params_init(&p, &a.map, 448, 192);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(rect_is(&l.placements[0].dst, 32, 48, 128, 96));
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 192, 192));
   CHECK(rect_is(&l.placements[2].dst, 120, 144, 72, 48));
   CHECK(video_views_placement_screen(&a.map, &l.placements[2]) == 2);

   t_arrange_user(&a, 0, "over:2");
   t_arrange_run(&a);
   p.dims = VIDEO_SCALE_PACK(400, 300);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.placements[0].view == 1 && l.placements[1].view == 0);
   CHECK(l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(rect_is(&l.placements[1].dst, 150, 75, 200, 150));
   CHECK(rect_is(&l.placements[2].dst, 100, 0, 300, 300));
   CHECK(rect_is(&l.placements[3].dst, 288, 225, 112, 75));

   /* An OVER over a layer goes away when its base stops drawing. */
   a.scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[1].dst, 150, 75, 200, 150));

   a.global[0].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 80, 12, 256, 192));
   a.global[0].integer = VIDEO_SCREEN_INTEGER_OFF;

   /* Only z changes between these two otherwise identical layouts. */
   t_arrange_user(&a, 0, "");
   t_dsl_screens[2].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[2].base = 0;
   t_dsl_screens[2].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_run(&a);
   video_views_layout(&p, &before);
   a.scr.screens[2].z = 2;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(before.num_placements == 4 && l.num_placements == 4);
   CHECK(before.placements[1].view == 2 && l.placements[1].view == 3);
   CHECK(!video_views_layout_same(&before, &l));
}

static void test_stack_shared_crop(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[8];
   struct retro_video_screen scr[8];
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x = t_dsl_screens[3].y = 64.0f;
   t_dsl_screens[3].width = t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[0].integer = a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   params_init(&p, &a.map, 300, 300);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 0, 54, 150, 192));
   CHECK(rect_is(&l.placements[1].dst, 150, 54, 150, 192));
   p.screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 22, 0, 256, 150));
   CHECK(rect_is(&l.placements[1].dst, 22, 150, 256, 150));
   a.scr.screens[3].x = 0.5f;
   a.scr.screens[3].y = 0.0f;
   a.scr.screens[3].width = 64.0f;
   t_arrange_run(&a);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(rect_is(&l.placements[0].dst, 0, 54, 150, 192));
   CHECK(rect_is(&l.placements[1].dst, 75, 54, 75, 192));
   CHECK(l.placements[1].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   CHECK(rect_is(&l.placements[2].dst, 150, 54, 150, 192));

   t_arrange_begin(&a, 8);
   memset(scr, 0, sizeof(scr));
   for (i = 0; i < 8; i++)
   {
      v[i] = mkview(256 * i, 0, 256, 256, i, RETRO_VIDEO_VIEW_EYE_NONE);
      a.global[i].integer = VIDEO_SCREEN_INTEGER_ON;
      if (i < 4)
         continue;
      scr[i].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
      scr[i].base = i - 4;
      scr[i].x = scr[i].y = 64.0f;
      scr[i].width = scr[i].height = 1.0f;
   }
   in.views = v;
   in.num_views = 8;
   in.screens = scr;
   in.num_screens = 8;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(&a);
   params_init(&p, &a.map, 601, 301);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 8);
   for (i = 0; i < 8; i++)
   {
      const video_views_placement_t *pl = &l.placements[i];
      unsigned eye  = i / 4;
      unsigned col  = i % 2;
      unsigned row  = (i % 4) / 2;
      CHECK(pl->view == i % 4 && pl->area == eye);
      CHECK(rect_is(&pl->dst, eye * 300 + col * (150 + eye), row * 151,
               150 + (col ? 0 : eye), row ? 150 : 151));
      CHECK(pl->flags & VIDEO_VIEWS_PLACEMENT_CUT);
   }
}

static void test_stack_narrow_cells(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned axis, last;

   for (axis = 0; axis < 2; axis++)
      for (last = 0; last < 2; last++)
      {
         unsigned i;
         t_arrange_begin(&a, 4);
         t_dsl(&in);
         for (i = 0; i < 2; i++)
         {
            unsigned side = (i == last) ? 1 : 256;
            t_dsi_views[i] = mkview(0, 256 * i, axis ? 128 : side,
                  axis ? side : 128, i, RETRO_VIDEO_VIEW_EYE_NONE);
         }
         t_dsl_screens[3].base = last;
         t_dsl_screens[3].x = t_dsl_screens[3].y = 64.0f;
         t_dsl_screens[3].width = t_dsl_screens[3].height = 1.0f;
         CHECK(video_views_validate_map(&in, &a.map, &a.scr));
         a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
         t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
         a.global[0].integer = a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
         t_arrange_run(&a);
         params_init(&p, &a.map, axis ? 256 : 200, axis ? 200 : 256);
         p.screen_layout = axis ? VIDEO_SCREEN_LAYOUT_VERTICAL
            : VIDEO_SCREEN_LAYOUT_HORIZONTAL;
         p.stereo_mode = axis ? VIDEO_STEREO_MODE_TOP_BOTTOM
            : VIDEO_STEREO_MODE_SBS_FULL;
         video_views_layout(&p, &l);
         CHECK(l.num_placements == 4);
         for (i = 0; i < 4; i++)
         {
            const video_views_placement_t *pl = &l.placements[i];
            unsigned s = i % 2;
            unsigned start = (i / 2) * 100 + (s ? (last ? 99 : 1) : 0);
            unsigned extent = s == last ? 1 : 99;
            CHECK(pl->view == s && pl->area == i / 2);
            CHECK(rect_is(&pl->dst, axis ? 64 : start, axis ? start : 64,
                     axis ? 128 : extent, axis ? extent : 128));
         }

         p.dims = axis ? VIDEO_SCALE_PACK(256, 2) : VIDEO_SCALE_PACK(2, 256);
         video_views_layout(&p, &l);
         CHECK(l.num_placements == 2);
         CHECK(l.placements[0].view == 1 - last && l.placements[0].area == 0);
         CHECK(l.placements[1].view == 1 - last && l.placements[1].area == 1);
      }

   /* The first cell rounds to one pixel already, but its subpixel
    * root falls on the part of that cell lost to rounding. */
   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsi_views[0] = mkview(0, 0, 1, 1, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   t_dsi_views[1] = mkview(1, 0, 1, 1, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   t_dsi_views[0].aspect_ratio = 0.01f;
   t_dsi_views[1].aspect_ratio = 0.665f;
   t_dsl_screens[3].x = -64.0f;
   t_dsl_screens[3].y = 64.0f;
   t_dsl_screens[3].width = 64.0f;
   t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[0].integer = a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   params_init(&p, &a.map, 200, 32);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(rect_is(&l.placements[0].dst, 0, 16, 1, 1));
   CHECK(rect_is(&l.placements[2].dst, 100, 16, 1, 1));
}

static void test_stack_image_integer_turn(void)
{
   static t_arrange_t a;
   static uint32_t pixels[400 * 200];
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].base = 2;
   t_dsi_image.data   = pixels;
   t_dsi_image.width  = 400;
   t_dsi_image.height = 200;
   t_dsi_image.pitch  = 400 * sizeof(uint32_t);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 0, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[2].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   params_init(&p, &a.map, 300, 600);
   p.rotation = 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 50, 100, 200, 400));
   CHECK(rect_is(&l.placements[1].dst, 50, 100, 200, 400));
}

static void test_stack_cropped_over(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[2].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_dsl_screens[2].base = 3;
   t_dsl_screens[2].size = 0.1f;
   t_dsl_screens[3].x = -0.25f;
   t_dsl_screens[3].y = -0.5f;
   t_dsl_screens[3].width  = 1.5f;
   t_dsl_screens[3].height = 2.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[0].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   params_init(&p, &a.map, 601, 300);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 6);
   CHECK(rect_is(&l.placements[1].dst, 0, 0, 300, 300));
   CHECK(rect_is(&l.placements[2].dst, 255, 270, 45, 30));
   CHECK(l.placements[2].flags & VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(rect_is(&l.placements[4].dst, 300, 0, 301, 300));
   CHECK(rect_is(&l.placements[5].dst, 556, 270, 45, 30));
   CHECK(l.placements[5].area == 1 && l.placements[5].view == 2);
}

static void test_stack_wide_stereo(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t vp;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x = 0.75f;
   t_dsl_screens[3].width = 0.25f;
   t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 1, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   params_init(&p, &a.map, 20000, 300);
   p.stereo_mode = VIDEO_STEREO_MODE_INTERLACED;
   p.stretch = true;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.canvas_dims == VIDEO_SCALE_PACK(32768, 300));
   CHECK(rect_is(&l.areas[0], 0, 0, 16384, 300));
   CHECK(rect_is(&l.areas[1], 16384, 0, 16384, 300));
   CHECK(rect_is(&l.placements[1].dst, 12288, 0, 4096, 300));
   CHECK(rect_is(&l.placements[3].dst, 28672, 0, 4096, 300));
   CHECK(l.placements[3].area == 1 && l.placements[3].view == 3);

   p.stretch   = false;
   p.custom_vp = &vp;
   p.dims      = VIDEO_SCALE_PACK(20000, 40000);
   vp.pos      = VIDEO_POS_PACK(-2500, 5000);
   vp.dims     = VIDEO_SCALE_PACK(10000, 20000);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4);
   CHECK(l.canvas_dims == VIDEO_SCALE_PACK(32768, 32768));
   CHECK(rect_is(&l.placements[0].dst, 0, 4096, 6144, 16384));
   CHECK(rect_is(&l.placements[1].dst, 4096, 4096, 2048, 16384));
   CHECK(rect_is(&l.placements[2].dst, 16384, 4096, 6144, 16384));
   CHECK(rect_is(&l.placements[3].dst, 20480, 4096, 2048, 16384));
   CHECK(l.placements[0].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   CHECK(l.placements[2].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   CHECK(l.placements[0].src.x == 0.25f && l.placements[0].src.width == 0.75f);
   CHECK(l.placements[2].src.x == 0.25f && l.placements[2].src.width == 0.75f);

   p.stretch = true;
   p.custom_vp = NULL;
   p.dims = VIDEO_SCALE_PACK(20000, 300);
   a.map.stack.caps = 0;
   t_arrange_run(&a);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2 && l.canvas_dims == VIDEO_SCALE_PACK(40000, 300));
   CHECK(rect_is(&l.placements[0].dst, 0, 0, 20000, 300));
   CHECK(rect_is(&l.placements[1].dst, 20000, 0, 20000, 300));
}

static void test_stack_stereo(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[8];
   struct retro_video_screen scr[8];
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i;

   t_arrange_begin(&a, 8);
   memset(scr, 0, sizeof(scr));
   for (i = 0; i < 8; i++)
   {
      v[i] = mkview(64 * i, 0, 64, 64, i, RETRO_VIDEO_VIEW_EYE_NONE);
      if (i)
         scr[i].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   }
   memset(&in, 0, sizeof(in));
   in.flags = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.views = v;
   in.num_views = 8;
   in.screens = scr;
   in.num_screens = 8;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(&a);
   params_init(&p, &a.map, 641, 320);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 16);
   for (i = 0; i < l.num_placements; i++)
   {
      CHECK(l.placements[i].view == i % 8 && l.placements[i].area == i / 8);
      CHECK(rect_is(&l.placements[i].dst, i < 8 ? 0 : 320, 0,
               i < 8 ? 320 : 321, 320));
   }
   p.dims = VIDEO_SCALE_PACK(1, 1);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 8);
   CHECK(l.placements[0].area == 1 && l.placements[7].area == 1);
   CHECK(rect_is(&l.placements[7].dst, 0, 0, 1, 1));
   a.global[0].integer = VIDEO_SCREEN_INTEGER_ON;
   a.scr.screens[7].x = a.scr.screens[7].y = -0.5f;
   a.scr.screens[7].width = a.scr.screens[7].height = 2.0f;
   t_arrange_run(&a);
   p.dims = VIDEO_SCALE_PACK(101, 50);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 16);
   CHECK(rect_is(&l.placements[7].dst, 0, 0, 50, 50));
   CHECK(rect_is(&l.placements[15].dst, 50, 0, 51, 50));
   CHECK(l.placements[7].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   CHECK(l.placements[15].flags & VIDEO_VIEWS_PLACEMENT_CUT);
   a.global[0].integer = VIDEO_SCREEN_INTEGER_OFF;

   for (i = 0; i < 4; i++)
      v[i] = mkview(64 * i, 0, 64, 64, i / 2,
            i % 2 ? RETRO_VIDEO_VIEW_EYE_RIGHT : RETRO_VIDEO_VIEW_EYE_LEFT);
   {
      struct retro_video_views image;
      t_dsi(&image);
   }
   scr[2].image = &t_dsi_image;
   in.num_views = 4;
   in.num_screens = 3;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(&a);
   p.dims = VIDEO_SCALE_PACK(320, 320);
   p.stereo_mode = VIDEO_STEREO_MODE_INTERLACED;
   p.swap_eyes = true;
   video_views_layout(&p, &l);
   CHECK(l.offscreen && l.canvas_dims == VIDEO_SCALE_PACK(640, 320));
   CHECK(l.num_placements == 6);
   CHECK(l.placements[0].view == 1 && l.placements[1].view == 3);
   CHECK(l.placements[3].view == 0 && l.placements[4].view == 2);
   CHECK(l.placements[2].view == 2 && l.placements[5].view == 2
         && (l.placements[5].flags & VIDEO_VIEWS_PLACEMENT_IMAGE));
   CHECK(rect_is(&l.placements[5].dst, 320, 0, 320, 320));
}

/* One root under seven insets, in both eyes */
static void test_placements_limit(void)
{
   struct retro_video_view v[8];
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i;

   CHECK(VIDEO_VIEWS_MAX_PLACEMENTS == 32);
   for (i = 0; i < 8; i++)
      v[i] = mkview(64 * i, 0, 64, 64, i, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(v, 8, &map));
   map.over = 0xfe;
   for (i = 1; i < 8; i++)
   {
      map.anchor    |= i << (i * 4);
      map.size[i]    = 0.25f;
      map.opacity[i] = 255;
   }
   params_init(&p, &map, 1280, 640);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 16);
   for (i = 0; i < l.num_placements; i++)
      CHECK(     l.placements[i].view == i % 8
            && l.placements[i].area == i / 8
            && !(l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_INSET)
                  == !(i % 8));
}

static void test_stack_input(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[5];
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t vp;
   uint32_t pos;
   unsigned frame = VIDEO_SCALE_PACK(500, 100);

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   v[0] = mkview(  0, 0, 100, 100, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(100, 0, 100, 100, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[2] = mkview(200, 0, 100, 100, 1, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[3] = mkview(300, 0, 100, 100, 1, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[4] = mkview(400, 0, 100, 100, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   in.views     = v;
   in.num_views = 5;
   t_dsl_screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[1].x      = 0.5f;
   t_dsl_screens[1].width  = 0.5f;
   t_dsl_screens[1].height = 1.0f;
   t_dsl_screens[2].image  = NULL;
   t_dsl_screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[2].flags  = RETRO_VIDEO_SCREEN_FLAG_NO_INPUT;
   t_dsl_screens[3].x      = -0.5f;
   t_dsl_screens[3].width  = 1.5f;
   t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY | VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_run(&a);
   params_init(&p, &a.map, 600, 200);
   p.stretch     = true;
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_HALF;
   video_views_layout(&p, &l);

   /* Each eye is 300x200: 100px of bezel, 200px of game. Both eyes
    * hit the left packed view at (225,25) through the two top layers. */
   CHECK(video_views_map_point(&l, &a.map, frame, 225, 50, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-3219, -16219));
   CHECK(video_views_map_point(&l, &a.map, frame, 525, 50, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-3219, -16219));
   CHECK(video_views_map_point(&l, &a.map, frame, 150, 50, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-29485, -16219));
   CHECK(video_views_map_point(&l, &a.map, frame, 0, 50, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
   CHECK(video_views_map_point(&l, &a.map, frame, 0, 50, false, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x7fff, -16219));

   a.scr.screens[1].x = a.scr.screens[3].x = 0.0f;
   a.scr.screens[1].width = a.scr.screens[3].width = 1.0f;
   t_arrange_run(&a);
   p.stereo_mode = VIDEO_STEREO_MODE_2D;
   p.dims = VIDEO_SCALE_PACK(200, 200);
   p.rotation = p.core_rotation = 1;
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &a.map, frame, 50, 100, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-67, -16219)); /* (249,25) */

   p.rotation = p.core_rotation = 3;
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &a.map, frame, 50, 100, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(65, 16217)); /* (250,74) */

   a.map.upright = 1u << 1;
   p.rotation = 0; /* One user turn; the root's total turn is zero. */
   video_views_layout(&p, &l);
   CHECK(video_views_map_point(&l, &a.map, frame, 50, 100, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-67, -16219));

   a.map.no_input |= 1u << 1;
   p.rotation = p.core_rotation = 1;
   p.stretch = false;
   vp.pos = VIDEO_POS_PACK(-50, 0);
   vp.dims = VIDEO_SCALE_PACK(200, 200);
   p.custom_vp = &vp;
   video_views_layout(&p, &l);
   /* The root starts a quarter of the way across the turned source. */
   CHECK(video_views_map_point(&l, &a.map, frame, 0, 50, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-23050, -16219)); /* (74,25) */

   /* An image root does not take input and does not pass the core
    * turn on to its packed layer. The user turn still applies. */
   a.map.layer &= ~(1u << 3);
   a.scr.screens[3].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   a.scr.screens[1].base = 3;
   a.map.no_input &= ~(1u << 1);
   a.map.upright = 0;
   t_arrange_user(&a, 0, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   p.custom_vp = NULL;
   p.stretch = true;
   p.rotation = 2;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].flags & VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(video_views_map_point(&l, &a.map, frame, 50, 100, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-67, -16219));
}

/* Inverse CUT sampling uses output pixel centers so non-binary float
 * crops (e.g. 0.7f * 10 = 6.99999988...) map cx=0 to texel 7, not 6. */
static void test_map_point_cut_nonbinary(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_placement_t *pl;
   uint32_t pos;
   unsigned frame = VIDEO_SCALE_PACK(10, 10);

   memset(&map, 0, sizeof(map));
   map.num_views   = 1;
   map.num_screens = 1;
   map.views[0]    = mkview(0, 0, 10, 10, 0, RETRO_VIDEO_VIEW_EYE_NONE);

   memset(&l, 0, sizeof(l));
   l.num_placements = 1;
   pl               = &l.placements[0];
   pl->view         = 0;
   pl->flags        = VIDEO_VIEWS_PLACEMENT_CUT;
   pl->dst.pos      = VIDEO_POS_PACK(0, 0);
   pl->dst.dims     = VIDEO_SCALE_PACK(3, 3);
   pl->src.x        = 0.7f;
   pl->src.y        = 0.7f;
   pl->src.width    = 0.3f;
   pl->src.height   = 0.3f;

   CHECK(video_views_map_point(&l, &map, frame, 0, 0, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(18203, 18203)); /* (7,7) in 10x10 */
   CHECK(video_views_map_point(&l, &map, frame, 1, 1, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(25485, 25485)); /* (8,8) in 10x10 */
   CHECK(video_views_map_point(&l, &map, frame, 2, 2, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(0x7fff, 0x7fff)); /* (9,9) in 10x10 */
}

/* video_views_stack_members includes stack layers whose root is a
 * user-placed OVER inset, and omits them when the inset root is left_out. */
static void test_stack_members_over_root(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[3];

   t_arrange_begin(&a, 3);
   t_dsl(&in);
   v[0] = mkview(  0, 0, 100, 100, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(100, 0, 100, 100, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(200, 0, 100, 100, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   in.views     = v;
   in.num_views = 3;
   in.num_screens = 3;
   t_dsl_screens[1].show   = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   t_dsl_screens[2].image  = NULL;
   t_dsl_screens[2].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[2].base   = 1;
   t_dsl_screens[2].x      = 0.0f;
   t_dsl_screens[2].y      = 0.0f;
   t_dsl_screens[2].width  = 1.0f;
   t_dsl_screens[2].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_user(&a, 1, "over:1");
   t_arrange_run(&a);
   CHECK((a.map.over & (1u << 1)) != 0);
   CHECK((a.map.layer & (1u << 2)) != 0);
   CHECK(a.map.stack.layers[2].root == 1);
   CHECK(video_views_stack_members(&a.map, 1u << 0) == 0x7u);

   /* When the OVER inset root is left_out, its stack layer is excluded. */
   a.map.left_out |= 1u << 1;
   CHECK(video_views_stack_members(&a.map, 1u << 0) == 0x1u);
}

static void test_arrange_layer_order(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_stack_t *stack = &a.map.stack;
   unsigned caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[1].show    = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[1].z       = 9;
   t_dsl_screens[1].opacity = 0.013f;
   t_dsl_screens[1].x       = -0.25f;
   t_dsl_screens[1].width   = 1.5f;
   t_dsl_screens[1].height  = 1.0f;
   t_dsl_screens[1].flags   = RETRO_VIDEO_SCREEN_FLAG_INTEGER
      | RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   t_dsl_screens[2].show    = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   t_dsl_screens[2].z       = 1;
   t_dsl_screens[2].base    = 0;
   t_dsl_image.format       = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   CHECK(stack->argb == 0x8 && !stack->caps);
   stack->caps = caps;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0xc && a.map.left_out == 0x2);
   t_arrange_user(&a, 1, "");
   a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0xe && !a.map.left_out);
   CHECK(stack->count == 3 && stack->order[0] == 2
         && stack->order[1] == 3 && stack->order[2] == 1);
   CHECK(stack->layers[1].x == -0.25f && stack->layers[1].y == 0.0f
         && stack->layers[1].width == 1.5f && stack->layers[1].height == 1.0f);
   CHECK(stack->layers[1].root == 0
         && stack->layers[1].blend == RETRO_VIDEO_SCREEN_BLEND_ALPHA
         && stack->layers[1].opacity == 0.013f
         && stack->layers[2].opacity == 1.0f);
   CHECK(!(a.map.integer | a.map.integer_core | a.map.anchor)
         && a.map.size[1] == 0.0f);

   a.scr.screens[2].z = 65537;
   t_arrange_run(&a);
   CHECK(stack->count == 3 && stack->order[0] == 3
         && stack->order[1] == 1 && stack->order[2] == 2);
   a.scr.screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   a.scr.screens[3].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0xe && a.map.left_out == 0x4 && a.map.blank == 0x8);
   stack->caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0x6 && a.map.left_out == 0xc && !a.map.blank);
   stack->caps = caps;
   a.map.rules_out = 0x2;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0xc && a.map.left_out == 0x6 && a.map.blank == 0x8);
   a.map.rules_out = 0;
   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   t_arrange_run(&a);
   CHECK(!stack->bounds && !stack->count && a.map.left_out == 0xf);
   CHECK(!a.map.rules_out && !a.map.blank);

   a.scr.screens[0].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0xe && stack->order[0] == 3);
   a.map.num_screens = 3;
   t_arrange_run(&a);
   CHECK(stack->bounds == 0x6 && stack->count == 2
         && stack->order[0] == 1 && stack->order[1] == 2
         && !stack->order[2] && !stack->layers[3].opacity);
   CHECK(t_arrange_clear_past(&a.map, 3));
   stack->caps = 0;
   t_arrange_run(&a);
   CHECK(!stack->bounds && !stack->count && a.map.left_out == 0x6);
}

/* A LAYER's Display is Auto or Off whoever placed its screen, and the
 * stored value is kept for a map where it is no LAYER. */
static void test_resolve_layer(void)
{
   static const char *const placed[] = {
      "over:1", VIDEO_WINDOW_DISPLAY_MAIN, "DP-2"
   };
   static video_screen_prefs_t prefs, kept;
   static video_views_map_t map;
   static video_views_screens_t scr;
   struct retro_video_views in;
   video_screen_values_t global, mine, out;
   unsigned i;
   unsigned defaults;
   bool default_off, explicit_auto_visible, saved_auto_visible;

   t_dsl(&in);
   CHECK(video_views_validate_map(&in, &map, &scr));
   CHECK(scr.screens[3].show == RETRO_VIDEO_SCREEN_SHOW_LAYER);
   t_prefs_values(&global);
   t_prefs_values(&mine);
   defaults = video_screen_prefs_resolve(NULL, &scr, &global, 3, &out);
   CHECK(defaults == T_PREF(SHADER));
   CHECK(!out.display[0] && out.shader == VIDEO_SCREEN_SHADER_NONE);
   t_dsl_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   t_dsl_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   CHECK(video_views_validate_map(&in, &map, &scr));
   defaults = video_screen_prefs_resolve(NULL, &scr, &global, 3, &out);
   default_off = (defaults & T_PREF(DISPLAY))
      && !strcmp(out.display, VIDEO_WINDOW_DISPLAY_OFF);
   memset(&prefs, 0, sizeof(prefs));
   video_screen_prefs_set(&prefs, 3, T_PREF(DISPLAY), &mine);
   video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out);
   explicit_auto_visible = !out.display[0];
   kept = prefs;
   video_screen_prefs_resolve(&kept, &scr, &global, 3, &out);
   saved_auto_visible = (kept.set[3] & T_PREF(DISPLAY)) && !out.display[0];
   CHECK(default_off && explicit_auto_visible && saved_auto_visible);
   CHECK(video_screen_prefs_resolve(NULL, &scr, &global, 1, &out) == 0);
   CHECK(!out.display[0]);
   mine.shader = VIDEO_SCREEN_SHADER_GAME;
   video_screen_prefs_set(&prefs, 3, T_PREF(SHADER), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out) == 0);
   CHECK(out.shader == VIDEO_SCREEN_SHADER_GAME);
   scr.screens[3].flags = 0;
   for (i = 0; i < sizeof(placed) / sizeof(placed[0]); i++)
   {
      memset(&prefs, 0, sizeof(prefs));
      strcpy(mine.display, placed[i]);
      video_screen_prefs_set(&prefs, 3, T_PREF(DISPLAY), &mine);
      memcpy(&kept, &prefs, sizeof(kept));
      CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out)
            == T_PREF(SHADER));
      CHECK(!out.display[0]);
      CHECK(!memcmp(&prefs, &kept, sizeof(prefs)));
      CHECK(!strcmp(prefs.values[3].display, placed[i]));
      /* The global setting's */
      strcpy(global.display, placed[i]);
      CHECK(video_screen_prefs_resolve(NULL, &scr, &global, 3, &out)
            == T_PREF(SHADER));
      CHECK(!out.display[0]);
      global.display[0] = '\0';
   }
   /* Off stays, the user's and the global setting's */
   memset(&prefs, 0, sizeof(prefs));
   strcpy(mine.display, VIDEO_WINDOW_DISPLAY_OFF);
   video_screen_prefs_set(&prefs, 3, T_PREF(DISPLAY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out)
         == T_PREF(SHADER));
   CHECK(!strcmp(out.display, VIDEO_WINDOW_DISPLAY_OFF));
   strcpy(global.display, VIDEO_WINDOW_DISPLAY_OFF);
   CHECK(video_screen_prefs_resolve(NULL, &scr, &global, 3, &out)
         == T_PREF(SHADER));
   CHECK(!strcmp(out.display, VIDEO_WINDOW_DISPLAY_OFF));
   /* Auto chosen over a global Off */
   mine.display[0] = '\0';
   video_screen_prefs_set(&prefs, 3, T_PREF(DISPLAY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out)
         == T_PREF(SHADER));
   CHECK(!out.display[0]);
   global.display[0] = '\0';

   /* The same screen SHOWN */
   t_dsl(&in);
   t_dsl_screens[3].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   CHECK(video_views_validate_map(&in, &map, &scr));
   strcpy(mine.display, "over:1");
   video_screen_prefs_set(&prefs, 3, T_PREF(DISPLAY), &mine);
   CHECK(video_screen_prefs_resolve(&prefs, &scr, &global, 3, &out) == 0);
   CHECK(!strcmp(out.display, "over:1"));
}

/* UPRIGHT is left out only while the core is turned, and the core's
 * inset over it with it. */
static void test_arrange_upright(void)
{
   static t_arrange_t a;
   struct retro_video_views in;

   t_arrange_begin(&a, 3);
   map_dsi(&a.map);
   t_arrange_core_over(&a, 2, 1);
   a.map.upright = 0x2;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && !a.map.left_out);
   a.turned = true;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && a.map.left_out == 0x6);
   CHECK(a.map.upright == 0x2 && !a.map.rules_out);
   CHECK(t_arrange_clear_past(&a.map, 3));
   a.map.stack.caps = VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_run(&a);
   CHECK(a.map.over == 0x4 && !a.map.left_out);
   a.map.stack.caps = 0;
   a.turned = false;
   t_arrange_run(&a);
   CHECK(!a.map.left_out);

   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   t_dsl_screens[3].base  = 2;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   a.turned = true;
   t_arrange_run(&a);
   CHECK(a.map.stack.bounds == 0x8 && !a.map.left_out);

   a.scr.screens[3].base = 0;
   t_arrange_run(&a);
   CHECK(!a.map.stack.bounds && a.map.left_out == 0x8);
   a.map.stack.caps |= VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_run(&a);
   CHECK(a.map.stack.bounds == 0x8 && !a.map.left_out);
}

/* Each screen's Integer Scale, and which came from the core's INTEGER */
static void test_arrange_integer(void)
{
   static t_arrange_t a;
   video_screen_values_t v;
   unsigned s, on;

   for (on = 0; on < 2; on++)
   {
      t_arrange_begin(&a, 4);
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         a.global[s].integer = on
            ? VIDEO_SCREEN_INTEGER_ON : VIDEO_SCREEN_INTEGER_OFF;
      a.scr.screens[0].flags = RETRO_VIDEO_SCREEN_FLAG_INTEGER;
      a.scr.screens[2].flags = RETRO_VIDEO_SCREEN_FLAG_INTEGER;
      t_prefs_values(&v);
      v.integer = VIDEO_SCREEN_INTEGER_ON;
      video_screen_prefs_set(&a.prefs, 1, T_PREF(INTEGER), &v);
      v.integer = VIDEO_SCREEN_INTEGER_OFF;
      video_screen_prefs_set(&a.prefs, 2, T_PREF(INTEGER), &v);
      t_arrange_run(&a);
      CHECK(a.map.integer == (on ? 0xBu : 0x3u));
      CHECK(a.map.integer_core == 0x1);
      CHECK(t_arrange_clear_past(&a.map, 4));
   }
}

/* One 256x192 screen in 1000x600 */
static void test_layout_integer_alone(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds(&map);
   map.num_views   = 1;
   map.num_screens = 1;
   params_init(&p, &map, 1000, 600);
   map.integer     = 0x1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 116, 12, 768, 576));
   map.integer_core = 0x1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 116, 12, 768, 576));
   map.integer      = 0;
   map.integer_core = 0;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 0, 800, 600));
   /* Its own Off beats the global On */
   p.scale_integer = true;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 0, 800, 600));
}

/* @l's two DS screens stacked in 1000x800, at 2x or as the area allows */
static int t_ds_shared(const video_views_layout_t *l, bool integer)
{
   if (integer)
      return rect_is(&l->placements[0].dst, 244,  16, 512, 384)
         &&  rect_is(&l->placements[1].dst, 244, 400, 512, 384);
   return rect_is(&l->placements[0].dst, 233,   0, 534, 400)
      &&  rect_is(&l->placements[1].dst, 233, 400, 534, 400);
}

static void test_layout_integer_shared(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds(&map);
   params_init(&p, &map, 1000, 800);
   /* INTEGER on screen 0 only, the global off */
   map.integer      = 0x1;
   map.integer_core = 0x1;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, false));
   /* INTEGER on both: the hint does not count in a shared area */
   map.integer      = 0x3;
   map.integer_core = 0x3;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, false));
   /* INTEGER on screen 0, the user's On on screen 1 */
   map.integer_core = 0x1;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, false));
   /* The user's On on both */
   map.integer      = 0x3;
   map.integer_core = 0;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, true));
   /* The global on, INTEGER on screen 0, no user entries */
   p.scale_integer  = true;
   map.integer_core = 0x1;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, true));
   /* ...and the user's Off on screen 1 */
   map.integer      = 0x1;
   video_views_layout(&p, &l);
   CHECK(t_ds_shared(&l, false));
}

/* A 48x32 screen 1 over a 256x192 screen 0, at @anchor, @size of its
 * height */
static void t_map_small_inset(video_views_map_t *map, unsigned anchor,
      float size)
{
   struct retro_video_view v[2];
   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192,  48,  32, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, 2, map);
   map->over       = 0x2;
   map->anchor     = anchor << 4;
   map->size[1]    = size;
   map->opacity[1] = 255;
}

static void test_layout_integer_inset(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t whole;

   t_map_small_inset(&map, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 0.3f);
   params_init(&p, &map, 1024, 768);
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 678, 538, 346, 230));
   /* 7x, its bottom-right corner where it was */
   map.integer = 0x2;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 0, 0, 1024, 768));
   CHECK(rect_is(&l.placements[1].dst, 688, 544, 336, 224));
   /* An edge's midpoint stays too */
   t_map_small_inset(&map, RETRO_VIDEO_SCREEN_ANCHOR_RIGHT, 0.3f);
   map.integer = 0x2;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 688, 272, 336, 224));
   /* Below 1x it is left as it was */
   t_map_small_inset(&map, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 0.03f);
   video_views_layout(&p, &l);
   whole       = l.placements[1].dst;
   CHECK(VIDEO_SCALE_H(whole.dims) < 32);
   map.integer = 0x2;
   video_views_layout(&p, &l);
   CHECK(   l.placements[1].dst.pos  == whole.pos
         && l.placements[1].dst.dims == whole.dims);
}

/* Screen 1 alone, as in a window of its own */
static void test_layout_integer_window(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds(&map);
   params_init(&p, &map, 1000, 600);
   p.exclude_screens = 0x1;
   map.integer       = 0x2;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1 && l.placements[0].view == 1);
   CHECK(rect_is(&l.placements[0].dst, 116, 12, 768, 576));
   /* Screen 1's own Off, the global and screen 0 On */
   map.integer     = 0x1;
   p.scale_integer = true;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[0].dst, 100, 0, 800, 600));
}

/* Without the core's screens every screen takes the global value: the
 * layout is the global setting's */
static void test_layout_integer_no_screens(void)
{
   static t_arrange_t a;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t inset;
   video_screen_values_t v;
   unsigned s, on;

   for (on = 0; on < 2; on++)
   {
      t_arrange_begin(&a, 2);
      a.scr.count = 0;
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         a.global[s].integer = on
            ? VIDEO_SCREEN_INTEGER_ON : VIDEO_SCREEN_INTEGER_OFF;
      map_ds(&a.map);
      t_arrange_run(&a);
      params_init(&p, &a.map, 1000, 800);
      p.scale_integer = on != 0;
      video_views_layout(&p, &l);
      CHECK(t_ds_shared(&l, on != 0));
      p.dims            = VIDEO_SCALE_PACK(1000, 600);
      p.exclude_screens = 0x2;
      video_views_layout(&p, &l);
      CHECK(on
            ? rect_is(&l.placements[0].dst, 116, 12, 768, 576)
            : rect_is(&l.placements[0].dst, 100,  0, 800, 600));
      /* A user's inset at 40 %, over 1x: not floored */
      t_prefs_values(&v);
      strcpy(v.display, "over:1");
      v.size = 40;
      video_screen_prefs_set(&a.prefs, 1, T_PREF(DISPLAY) | T_PREF(SIZE),
            &v);
      t_arrange_run(&a);
      CHECK(a.map.over == 0x2u);
      p.exclude_screens = 0;
      video_views_layout(&p, &l);
      CHECK(l.num_placements == 2);
      inset = l.placements[1].dst;
      a.map.integer &= ~0x2u;
      video_views_layout(&p, &l);
      CHECK(   l.placements[1].dst.pos  == inset.pos
            && l.placements[1].dst.dims == inset.dims);
   }
}

#undef T_NIB

#undef T_PREF

/* On a quarter turn a view's width stands tall at the inverse aspect:
 * a 256x224 view at 4:3 takes the place of a 256x192 one. */
static void test_layout_rotated_nonsquare(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   struct retro_video_view v[2];

   v[0] = mkview(0,   0, 256, 224, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 224, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[0].aspect_ratio = 4.0f / 3.0f;
   CHECK(video_views_validate(v, 2, &map));
   params_init(&p, &map, 1024, 768);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.rotation      = 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst,   0, 43, 512, 682));
   CHECK(rect_is(&l.placements[1].dst, 512, 43, 512, 682));

   /* One screen: the aspect setting turns with it. */
   map.num_views   = 1;
   map.num_screens = 1;
   p.single_aspect = 16.0f / 9.0f;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1
         && rect_is(&l.placements[0].dst, 296, 0, 432, 768));
}

/* A shown screen with a size is a root sized off its base. */
static void test_layout_shown_sized(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_ds(&map);
   map.over    = 0;
   map.base    = 0;
   map.size[1] = 0.25f;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst,    0,   0, 1280, 960));
   CHECK(rect_is(&l.placements[1].dst, 1280, 360,  320, 240));
}

static int extent_is(const video_views_map_t *map, unsigned screen,
      unsigned rotation, double w, double h)
{
   double gw = 0.0, gh = 0.0;
   if (     video_views_extent(map, screen, rotation, &gw, &gh)
         && fabs(gw - w) < 1e-9 && fabs(gh - h) < 1e-9)
      return 1;
   printf("    screen %u: got %gx%g, want %gx%g\n", screen, gw, gh, w, h);
   return 0;
}

/* Three 256x192 screens. */
static void map_three(video_views_map_t *map)
{
   struct retro_video_view v[3];
   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(0, 384, 256, 192, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   video_views_validate(v, 3, map);
}

static void test_extent_view_rule(void)
{
   video_views_map_t map;
   double w, h;

   map_ds(&map);
   CHECK(extent_is(&map, 0, 0, 256.0, 192.0));
   CHECK(extent_is(&map, 0, 1, 192.0, 256.0));
   map.num_views = 1;
   CHECK(!video_views_extent(&map, 1, 0, &w, &h));
}

static void test_extent_base_size(void)
{
   video_views_map_t map;

   map_ds(&map);
   map.base    = 0;
   map.size[1] = 0.25f;
   CHECK(extent_is(&map, 1, 0, 64.0, 48.0));
   /* Turned: a quarter of the base's turned height, at its own turned
    * aspect. */
   CHECK(extent_is(&map, 1, 1, 48.0, 64.0));
   /* An inset is sized by the inset rule, not here. */
   map.over = 0x2;
   CHECK(extent_is(&map, 1, 0, 256.0, 192.0));
   /* A base with no view, or the screen itself, gives the view rule. */
   map.over = 0;
   map.base = 0x30;
   CHECK(extent_is(&map, 1, 0, 256.0, 192.0));
   map.base = 0x10;
   CHECK(extent_is(&map, 1, 0, 256.0, 192.0));
}

static void test_extent_chain_cycle(void)
{
   video_views_map_t map;

   /* 2 at half of 1, 1 at half of 0. */
   map_three(&map);
   map.base    = 0x100;
   map.size[1] = 0.5f;
   map.size[2] = 0.5f;
   CHECK(extent_is(&map, 2, 0, 64.0, 48.0));
   CHECK(extent_is(&map, 1, 0, 128.0, 96.0));
   CHECK(extent_is(&map, 0, 0, 256.0, 192.0));

   /* 0 and 1 at half of each other: 0, the lowest, takes the view rule. */
   map.base    = 0x101;
   map.size[0] = 0.5f;
   CHECK(extent_is(&map, 0, 0, 256.0, 192.0));
   CHECK(extent_is(&map, 1, 0, 128.0, 96.0));
   /* 2 leads into the cycle. */
   CHECK(extent_is(&map, 2, 0, 64.0, 48.0));
}

/* Screen 2 at half of 1, then its base cleared as arranging clears it,
 * then 0 made its own base: each walk ends, at half of 192. */
static void test_extent_torn_base(void)
{
   video_views_map_t map;

   map_three(&map);
   map.base    = 0x100;
   map.size[2] = 0.5f;
   CHECK(extent_is(&map, 2, 0, 128.0, 96.0));
   map.base    = 0;
   CHECK(extent_is(&map, 2, 0, 128.0, 96.0));
   map.size[0] = 0.5f;
   CHECK(extent_is(&map, 0, 0, 256.0, 192.0));
   CHECK(extent_is(&map, 2, 0, 128.0, 96.0));
}

static void test_extent_image(void)
{
   video_views_map_t map;
   struct retro_video_views in;

   map_dsi(&map);
   CHECK(extent_is(&map, 2, 0, 48.0, 32.0));
   /* Never turned */
   CHECK(extent_is(&map, 2, 1, 48.0, 32.0));
   CHECK(extent_is(&map, 2, 3, 48.0, 32.0));

   /* Screen 1 at half the picture's height, at its own aspect */
   map.base    = 0x20;
   map.size[1] = 0.5f;
   CHECK(extent_is(&map, 1, 0, 64.0 / 3.0, 16.0));
   /* The picture at half of Top's: screen 1's chain passes through it. */
   map.size[2] = 0.5f;
   CHECK(extent_is(&map, 2, 0, 144.0, 96.0));
   CHECK(extent_is(&map, 1, 0, 64.0, 48.0));

   t_dsi(&in);
   t_dsi_image.aspect_ratio = 2.0f;
   CHECK(video_views_validate_map(&in, &map, NULL));
   CHECK(extent_is(&map, 2, 0, 64.0, 32.0));
}

/* Bottom sized against the VMU, whose picture is left out with no size
 * kept: Bottom takes its own view's, alone or beside Top. */
static void test_extent_image_left_out(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   struct retro_video_views in;

   t_dsi(&in);
   t_dsi_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   CHECK(video_views_validate_map(&in, &map, NULL) && map.rules_out == 0x4);
   map.base     = 0x20;
   map.size[1]  = 1.0f;
   map.left_out = 0x5;
   CHECK(extent_is(&map, 1, 0, 256.0, 192.0));
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 1 && l.placements[0].view == 1);
   CHECK(rect_is(&l.placements[0].dst, 160, 0, 1280, 960));
   map.left_out = 0x4;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[1].dst, 800, 180, 800, 600));
}

/* A chain of sizes too small for a scale a double holds: no rectangle,
 * and no NaN. */
static void test_layout_extent_underflow(void)
{
   struct retro_video_view v[8];
   video_views_map_t map;
   video_views_layout_t l;
   unsigned i;

   for (i = 0; i < 8; i++)
      v[i] = mkview(0, 0, 256, 192, i, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(v, 8, &map));
   for (i = 1; i < 8; i++)
   {
      map.base   |= (uint32_t)(i - 1) << (i * 4);
      map.size[i] = 1e-45f;
   }
   map.left_out = 0x7f;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 0, 0, 0, 0));
}

static int frect_is(const video_views_frect_t *r, double x, double y,
      double w, double h)
{
   if (     fabs(r->x - x) < 1e-9 && fabs(r->y - y) < 1e-9
         && fabs(r->w - w) < 1e-9 && fabs(r->h - h) < 1e-9)
      return 1;
   printf("    got (%g,%g %gx%g), want (%g,%g %gx%g)\n",
         r->x, r->y, r->w, r->h, x, y, w, h);
   return 0;
}

static void test_inset_anchors(void)
{
   /* Top left to bottom right, as libretro.h numbers them. */
   static const double at[8][2] = {
      {  0.0,   0.0 }, { 480.0,   0.0 }, { 960.0,   0.0 },
      {  0.0, 360.0 },                   { 960.0, 360.0 },
      {  0.0, 720.0 }, { 480.0, 720.0 }, { 960.0, 720.0 }
   };
   video_views_frect_t base, out;
   unsigned a;

   base.x = 0.0;
   base.y = 0.0;
   base.w = 1280.0;
   base.h = 960.0;
   for (a = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
         a <= RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT; a++)
   {
      video_views_inset(&base, a, 0.25, 4.0 / 3.0, &out);
      CHECK(frect_is(&out, at[a - 1][0], at[a - 1][1], 320.0, 240.0));
   }
   video_views_inset(&base, RETRO_VIDEO_SCREEN_ANCHOR_DEFAULT, 0.25,
         4.0 / 3.0, &out);
   CHECK(frect_is(&out, 960.0, 720.0, 320.0, 240.0));
   video_views_inset(&base, 9, 0.25, 4.0 / 3.0, &out);
   CHECK(frect_is(&out, 960.0, 720.0, 320.0, 240.0));
   /* In the base's units, from its origin. */
   base.x = 100.0;
   base.y = 50.0;
   video_views_inset(&base, RETRO_VIDEO_SCREEN_ANCHOR_TOP, 0.25,
         4.0 / 3.0, &out);
   CHECK(frect_is(&out, 580.0, 50.0, 320.0, 240.0));
}

static void test_inset_shrink(void)
{
   video_views_frect_t base, out;

   base.x = 0.0;
   base.y = 0.0;
   base.w = 400.0;
   base.h = 300.0;
   video_views_inset(&base, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 1.0,
         2.0, &out);
   CHECK(frect_is(&out, 0.0, 100.0, 400.0, 200.0));
   video_views_inset(&base, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 1.5,
         2.0, &out);
   CHECK(frect_is(&out, 0.0, 100.0, 400.0, 200.0));
}

/* The ds map with screen 1 an inset over screen 0's bottom right, a
 * quarter of its height. */
static void map_ds_inset(video_views_map_t *map)
{
   map_ds(map);
   map->over       = 0x2;
   map->base       = 0;
   map->anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 4;
   map->size[1]    = 0.25f;
   map->opacity[1] = 255;
}

/* @in sits in @base's bottom-right corner. */
static int t_bottom_right(const video_views_rect_t *in,
      const video_views_rect_t *base)
{
   return VIDEO_POS_X(in->pos) + (int)VIDEO_SCALE_W(in->dims)
         == VIDEO_POS_X(base->pos) + (int)VIDEO_SCALE_W(base->dims)
      && VIDEO_POS_Y(in->pos) + (int)VIDEO_SCALE_H(in->dims)
         == VIDEO_POS_Y(base->pos) + (int)VIDEO_SCALE_H(base->dims);
}

static void test_layout_inset(void)
{
   video_views_map_t map;
   video_views_layout_t l, want;

   map_ds_inset(&map);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &want);
   CHECK(want.num_placements == 1
         && rect_is(&want.placements[0].dst, 160, 0, 1280, 960));
   map.left_out = 0;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(   l.placements[0].view == 0 && l.placements[0].flags == 0
         && t_dst_same(&l.placements[0], &want.placements[0]));
   CHECK(   l.placements[1].view == 1
         && rect_is(&l.placements[1].dst, 1120, 720, 320, 240));
   CHECK(l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 255);
}

/* The one-screen rules see the base alone. */
static void test_layout_inset_rules(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t vp;

   map_ds_inset(&map);
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.stretch       = true;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst,    0,   0, 1600, 960));
   CHECK(rect_is(&l.placements[1].dst, 1280, 720,  320, 240));

   p.stretch   = false;
   vp.pos      = VIDEO_POS_PACK(100, 100);
   vp.dims     = VIDEO_SCALE_PACK(800, 600);
   p.custom_vp = &vp;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 100, 100, 800, 600));
   CHECK(rect_is(&l.placements[1].dst, 700, 550, 200, 150));

   /* The inset keeps its own aspect. */
   p.custom_vp     = NULL;
   p.single_aspect = 16.0f / 9.0f;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst,    0,  30, 1600, 900));
   CHECK(rect_is(&l.placements[1].dst, 1300, 705,  300, 225));
}

static void test_layout_inset_exclude(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds_inset(&map);
   params_init(&p, &map, 1600, 960);
   p.screen_layout   = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.exclude_screens = 0x1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 0);
   /* An inset goes where its base goes. */
   p.exclude_screens = 0x2;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(   l.placements[1].view == 1
         && rect_is(&l.placements[1].dst, 1120, 720, 320, 240));
}

static void test_layout_inset_order(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_three(&map);
   map.over       = 0x6;
   map.base       = 0;
   map.anchor     = (RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 4)
                  | (RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT  << 8);
   map.size[1]    = 0.25f;
   map.size[2]    = 0.25f;
   map.opacity[1] = 255;
   map.opacity[2] = 255;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3);
   CHECK(   l.placements[0].view == 0 && l.placements[1].view == 1
         && l.placements[2].view == 2);

   /* 2 over 0, 1 beside 0: 2 comes right after its base. */
   map.over    = 0x4;
   map.size[1] = 0.0f;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3);
   CHECK(   l.placements[0].view == 0 && l.placements[1].view == 2
         && l.placements[2].view == 1);
   CHECK(   l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_INSET
         && l.placements[2].flags == 0);
}

static void test_layout_inset_alpha(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_ds_inset(&map);
   map.opacity[0] = 10;
   map.opacity[1] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(   l.placements[0].flags == 0
         && VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[0].flags) == 255);
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 128);

   map.blank = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[1].flags == (VIDEO_VIEWS_PLACEMENT_BLANK
         | VIDEO_VIEWS_PLACEMENT_INSET
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(128)));
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 128);
}

/* A mono inset over a stereo base: once in each eye, after the base. */
static void test_layout_inset_stereo(void)
{
   struct retro_video_view v[3];
   video_views_map_t map;
   video_views_layout_t l;
   unsigned i;

   v[0] = mkview(  0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   v[1] = mkview(256,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   v[2] = mkview(  0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   CHECK(video_views_validate(v, 3, &map));
   map.over       = 0x2;
   map.base       = 0;
   map.anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 4;
   map.size[1]    = 0.25f;
   map.opacity[1] = 255;
   t_side_layout(&map, VIDEO_STEREO_MODE_SBS_FULL, &l);
   CHECK(l.num_placements == 4);
   CHECK(   l.placements[0].view == 0 && l.placements[0].area == 0
         && l.placements[1].view == 2 && l.placements[1].area == 0
         && l.placements[2].view == 1 && l.placements[2].area == 1
         && l.placements[3].view == 2 && l.placements[3].area == 1);
   for (i = 0; i < 4; i += 2)
   {
      CHECK(l.placements[i].flags == 0);
      CHECK(l.placements[i + 1].flags == VIDEO_VIEWS_PLACEMENT_INSET);
      CHECK(t_bottom_right(&l.placements[i + 1].dst,
               &l.placements[i].dst));
   }
   CHECK(rect_is(&l.placements[0].dst,    0, 180, 800, 600));
   CHECK(rect_is(&l.placements[1].dst,  600, 630, 200, 150));
   CHECK(rect_is(&l.placements[2].dst,  800, 180, 800, 600));
   CHECK(rect_is(&l.placements[3].dst, 1400, 630, 200, 150));

   /* Half width: squeezed with its base. */
   t_side_layout(&map, VIDEO_STEREO_MODE_SBS_HALF, &l);
   CHECK(l.num_placements == 4);
   CHECK(rect_is(&l.placements[0].dst,   80,   0, 640, 960));
   CHECK(rect_is(&l.placements[1].dst,  560, 720, 160, 240));
   CHECK(rect_is(&l.placements[2].dst,  880,   0, 640, 960));
   CHECK(rect_is(&l.placements[3].dst, 1360, 720, 160, 240));
}

/* A quarter turn: the inset turns too and stays in the turned base's
 * corner. */
static void test_layout_inset_rotated(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds_inset(&map);
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.rotation      = 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 440,   0, 720, 960));
   CHECK(rect_is(&l.placements[1].dst, 980, 720, 180, 240));
   CHECK(   VIDEO_SCALE_W(l.placements[1].dst.dims) * 4
         == VIDEO_SCALE_H(l.placements[1].dst.dims) * 3);
   CHECK(t_bottom_right(&l.placements[1].dst, &l.placements[0].dst));
}

static void test_layout_inset_integer(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_frect_t base, in;
   const video_views_rect_t *d;

   map_ds_inset(&map);
   params_init(&p, &map, 1600, 1000);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.scale_integer = true;
   map.integer     = 0x1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   d = &l.placements[0].dst;
   CHECK(VIDEO_SCALE_H(d->dims) % 192 == 0);
   CHECK(rect_is(d, 160, 20, 1280, 960));
   base.x = VIDEO_POS_X(d->pos);
   base.y = VIDEO_POS_Y(d->pos);
   base.w = VIDEO_SCALE_W(d->dims);
   base.h = VIDEO_SCALE_H(d->dims);
   video_views_inset(&base, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 0.25,
         4.0 / 3.0, &in);
   CHECK(rect_is(&l.placements[1].dst, (int)in.x, (int)in.y,
            (unsigned)in.w, (unsigned)in.h));
}

/* @r is @aspect times as wide as tall, within a pixel. */
static int t_aspect_near(const video_views_rect_t *r, double aspect)
{
   double w = VIDEO_SCALE_W(r->dims);
   double h = VIDEO_SCALE_H(r->dims);
   if (fabs(w - h * aspect) <= 1.0)
      return 1;
   printf("    got %gx%g, want w:h %g\n", w, h, aspect);
   return 0;
}

/* @r is @frac of @base's height tall, within a pixel. */
static int t_height_near(const video_views_rect_t *r,
      const video_views_rect_t *base, double frac)
{
   double h    = VIDEO_SCALE_H(r->dims);
   double want = VIDEO_SCALE_H(base->dims) * frac;
   if (fabs(h - want) <= 1.0)
      return 1;
   printf("    got height %g, want %g\n", h, want);
   return 0;
}

/* The picture beside Top, at the one scale. */
static void test_layout_image_root(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_dsi(&map);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && l.placements[0].flags == 0);
   CHECK(   l.placements[1].view == 2
         && l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(t_aspect_near(&l.placements[1].dst, 1.5));
   CHECK(t_height_near(&l.placements[1].dst, &l.placements[0].dst,
            32.0 / 192.0));
   CHECK(rect_is(&l.placements[1].dst, 1320, 400, 240, 160));
}

static void test_layout_image_sized(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_dsi(&map);
   map.base    = 0;
   map.size[2] = 0.25f;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3);
   CHECK(   l.placements[2].view == 2
         && l.placements[2].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(t_height_near(&l.placements[2].dst, &l.placements[0].dst, 0.25));
   CHECK(t_aspect_near(&l.placements[2].dst, 1.5));
}

static void test_layout_image_inset(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   const video_views_placement_t *img = &l.placements[1];

   map_dsi(&map);
   map.over       = 0x4;
   map.base       = 0;
   map.anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT << 8;
   map.size[2]    = 0.25f;
   map.opacity[2] = 128;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3);
   CHECK(   l.placements[0].view == 0 && img->view == 2
         && l.placements[2].view == 1);
   CHECK(img->flags == (VIDEO_VIEWS_PLACEMENT_IMAGE
         | VIDEO_VIEWS_PLACEMENT_INSET
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(128)));
   CHECK(t_bottom_right(&img->dst, &l.placements[0].dst));
   CHECK(t_height_near(&img->dst, &l.placements[0].dst, 0.25));
   CHECK(t_aspect_near(&img->dst, 1.5));
   CHECK(rect_is(&img->dst, 575, 630, 225, 150));

   map.blank = 0x4;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3 && img->view == 2);
   CHECK(img->flags == (VIDEO_VIEWS_PLACEMENT_IMAGE
         | VIDEO_VIEWS_PLACEMENT_INSET | VIDEO_VIEWS_PLACEMENT_BLANK
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(128)));
}

/* Stretch, the aspect setting and a custom viewport leave the picture
 * its aspect. */
static void test_layout_image_alone(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t vp;

   map_dsi(&map);
   map.left_out = 0x3;
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.stretch       = true;
   video_views_layout(&p, &l);
   CHECK(   l.num_placements == 1 && l.placements[0].view == 2
         && l.placements[0].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(rect_is(&l.placements[0].dst, 80, 0, 1440, 960));

   p.stretch       = false;
   p.single_aspect = 16.0f / 9.0f;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 80, 0, 1440, 960));

   p.single_aspect = 0.0f;
   vp.pos          = VIDEO_POS_PACK(100, 100);
   vp.dims         = VIDEO_SCALE_PACK(800, 600);
   p.custom_vp     = &vp;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(rect_is(&l.placements[0].dst, 80, 0, 1440, 960));

   /* A map of the picture alone, with no view, as a selection of it
    * gives */
   memset(&map, 0, sizeof(map));
   map.num_screens     = 1;
   map.image           = 0x1;
   map.image_dims[0]   = VIDEO_SCALE_PACK(48, 32);
   map.image_aspect[0] = 1.5f;
   p.custom_vp         = NULL;
   video_views_layout(&p, &l);
   CHECK(   l.num_placements == 1 && l.placements[0].view == 0
         && l.placements[0].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(rect_is(&l.placements[0].dst, 80, 0, 1440, 960));
}

/* An image beside a stereo screen: one placement in each eye's area. */
static void test_layout_image_stereo(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   struct retro_video_views in;
   const video_views_rect_t *a, *b;

   t_dsi(&in);
   t_dsi_views[0]   = mkview(  0, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
   t_dsi_views[1]   = mkview(256, 0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
   t_dsi_screens[1] = t_dsi_screens[2];
   in.num_screens   = 2;
   CHECK(video_views_validate_map(&in, &map, NULL));
   CHECK(map.image == 0x2);
   t_side_layout(&map, VIDEO_STEREO_MODE_SBS_FULL, &l);
   CHECK(l.num_placements == 4);
   CHECK(   l.placements[0].view == 0 && l.placements[0].area == 0
         && l.placements[0].flags == 0
         && l.placements[2].view == 1 && l.placements[2].area == 1
         && l.placements[2].flags == 0);
   CHECK(   l.placements[1].view == 1 && l.placements[1].area == 0
         && l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(   l.placements[3].view == 1 && l.placements[3].area == 1
         && l.placements[3].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(video_views_placement_screen(&map, &l.placements[2]) == 0);
   CHECK(video_views_placement_screen(&map, &l.placements[3]) == 1);
   /* The same spot in each eye */
   a = &l.placements[1].dst;
   b = &l.placements[3].dst;
   CHECK(   b->dims == a->dims
         && b->pos  == VIDEO_POS_PACK(VIDEO_POS_X(a->pos) + 800,
               VIDEO_POS_Y(a->pos)));
}

/* An IMAGE placement's view is its screen, here also a view's index. */
static void test_layout_image_view_index(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_rect_t r;

   CHECK(map_dsi_index(&map));
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   CHECK(l.placements[0].view == 0 && l.placements[0].flags == 0);
   CHECK(   l.placements[1].view == 2
         && l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(video_views_placement_screen(&map, &l.placements[0]) == 0);
   CHECK(video_views_placement_screen(&map, &l.placements[1]) == 2);
   CHECK(!video_views_first_drawn(&l, 2, true,
            VIDEO_SCALE_PACK(1600, 960), &r));
   CHECK(   video_views_first_drawn(&l, 0, true,
            VIDEO_SCALE_PACK(1600, 960), &r)
         && r.pos == l.placements[0].dst.pos
         && r.dims == l.placements[0].dst.dims);
}

/* Top an inset over the picture: after it, in its bottom-right corner. */
static void test_layout_view_over_image(void)
{
   video_views_map_t map;
   video_views_layout_t l;

   map_dsi(&map);
   map.over       = 0x1;
   map.base       = 2;
   map.anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   map.size[0]    = 0.5f;
   map.opacity[0] = 255;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 3);
   CHECK(l.placements[0].view == 1 && l.placements[0].flags == 0);
   CHECK(   l.placements[1].view == 2
         && l.placements[1].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   CHECK(   l.placements[2].view == 0
         && l.placements[2].flags == VIDEO_VIEWS_PLACEMENT_INSET);
   CHECK(t_bottom_right(&l.placements[2].dst, &l.placements[1].dst));
   CHECK(rect_is(&l.placements[1].dst, 1320, 400, 240, 160));
   CHECK(rect_is(&l.placements[2].dst, 1453, 480, 107, 80));
}

/* An image screen comes with its fields, renumbered; selected alone it
 * has a place without a view. */
static void test_select_screens_image(void)
{
   video_views_map_t map, out;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   map_dsi(&map);
   map.image_tex[2] = 77;
   map.image_gen[2] = 3;
   map.image_argb   = 0x4;
   map.nearest      = 0x4;
   CHECK(video_views_select_screens(&map, 0x5, &out, index));
   CHECK(out.num_screens == 2 && out.num_views == 1 && index[0] == 0);
   CHECK(out.image == 0x2 && out.no_input == 0x2 && out.nearest == 0x2);
   CHECK(out.image_dims[1] == VIDEO_SCALE_PACK(48, 32));
   CHECK(out.image_aspect[1] == 1.5f);
   CHECK(out.image_tex[1] == 77 && out.image_gen[1] == 3);
   CHECK(out.image_argb == 0x2);
   CHECK(out.image_dims[0] == 0 && out.image_tex[0] == 0);

   CHECK(video_views_select_screens(&map, 0x4, &out, index));
   CHECK(out.num_screens == 1 && out.num_views == 0);
   CHECK(out.image == 0x1 && out.nearest == 0x1);
   CHECK(out.image_argb == 0x1);
   CHECK(   out.image_dims[0] == VIDEO_SCALE_PACK(48, 32)
         && out.image_aspect[0] == 1.5f && out.image_tex[0] == 77);
   params_init(&p, &out, 1600, 960);
   video_views_layout(&p, &l);
   CHECK(   l.num_placements == 1 && l.placements[0].view == 0
         && l.placements[0].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);

   /* No view and no image: nothing selected. */
   map.image = 0;
   CHECK(!video_views_select_screens(&map, 0x4, &out, index));
   CHECK(out.num_screens == 0 && out.image == 0);
}

/* A touch never lands on an image, which takes none of the entries. */
static void test_touch_publish_image(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t t;
   unsigned i, index[RETRO_VIDEO_VIEWS_MAX];
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   memset(&t, 0, sizeof(t));
   memset(index, 0, sizeof(index));
   map_dsi(&map);
   CHECK(video_views_select_screens(&map, 0x5, &sub, index));
   params_init(&p, &sub, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   CHECK(t.count == 1 && t.no_input == 0 && t.src[0].screen == 0);
   CHECK(t.dst[0].pos == l.placements[0].dst.pos);

   /* Placement view 2 is the image's screen, not Bottom's view. */
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      index[i] = i;
   CHECK(map_dsi_index(&map));
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   video_views_touch_publish(&t, &map, &l, index, p.dims,
         VIDEO_SCALE_PACK(512, 384));
   CHECK(t.count == 1);
   for (i = 0; i < t.count; i++)
      CHECK(t.src[i].y != 192);
}

/* A point on an image inset reaches its base; with the base NO_INPUT
 * too, it is off every view. */
static void test_map_point_image_inset(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos, want;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_dsi_inset(&map);
   map.left_out = 0x6;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(video_views_map_point(&l, &map, frame, 1260, 840, true, &want));
   CHECK(VIDEO_POS_Y(want) < 0 && VIDEO_POS_Y(want) != -0x8000);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(   l.num_placements == 2
         && rect_is(&l.placements[1].dst, 1080, 720, 360, 240));
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1260, 840, true, &pos));
   CHECK(pos == want);

   map.no_input |= 0x1;
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1260, 840, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
}

/* An image root alone: every point is off every view. */
static void test_map_point_image_root(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos;
   int cx, cy;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_dsi(&map);
   map.left_out = 0x3;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(   l.num_placements == 1
         && l.placements[0].flags == VIDEO_VIEWS_PLACEMENT_IMAGE);
   cx = VIDEO_POS_X(l.placements[0].dst.pos)
      + (int)VIDEO_SCALE_W(l.placements[0].dst.dims) / 2;
   cy = VIDEO_POS_Y(l.placements[0].dst.pos)
      + (int)VIDEO_SCALE_H(l.placements[0].dst.dims) / 2;
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, cx, cy, true, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, cx, cy, false, &pos));
   CHECK(pos == VIDEO_POS_PACK(-0x8000, -0x8000));
}

/* An image placement drawn through VV_IMAGE at its opacity, never
 * through its view number's chain or view. */
static void test_draw_placements_image(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   video_views_chains_t set;
   video_views_picks_t picks;
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];
   chains[2] = &chain_objs[2];

   map_dsi_inset(&map);
   map.opacity[2]   = 128;
   map.image_tex[2] = 77;
   map.nearest      = 0x4;
   fake_map         = &map;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DAIA"));
   CHECK(   draws[0].view == 0 && draws[1].alpha == 128
         && draws[2].view == 2 && draws[2].nearest == 1
         && draws[3].alpha == 255);
   CHECK(   rect_is(&draws[2].dst, 1080, 720, 360, 240)
         && rect_is(&draws[2].cut, 1080, 720, 360, 240));
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("PAIA"));
   CHECK(draws[0].chain == chains[0] && draws[2].view == 2);
   map.nearest = 0x1;
   num_draws   = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DAIA") && draws[2].nearest == 0);

   /* No picture yet: not drawn. */
   map.image_tex[2] = 0;
   num_draws        = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("D") && draws[0].view == 0);

   /* Blank: an inset filled, with or without a picture; a root left
    * alone. */
   map.image_tex[2] = 77;
   map.blank        = 0x4;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DAFA"));
   CHECK(   draws[2].alpha == 128
         && rect_is(&draws[2].cut, 1080, 720, 360, 240));
   map.image_tex[2] = 0;
   num_draws        = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("DAFA"));
   map_dsi(&map);
   map.left_out     = 0x3;
   map.blank        = 0x4;
   map.image_tex[2] = 77;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 1);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(num_draws == 0);

   /* Placement view 2 is the image's screen: view 2, Bottom's, gets no
    * chain, and the image is drawn without one. */
   CHECK(map_dsi_index(&map));
   map.image_tex[2] = 77;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   memset(&set, 0, sizeof(set));
   set.count = 3;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &l, true, true, full, chains,
            rects, &picks));
   CHECK(chains[0] && !chains[1] && !chains[2] && d.stock_made == 1);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("PI") && draws[0].chain == chains[0]
         && draws[1].view == 2);
   fake_map = NULL;
   CHECK(!bad_ctx);
}

static void test_stack_draw(void)
{
   video_views_map_t map;
   video_views_layout_t layout;
   video_views_chains_t set;
   video_views_picks_t picks;
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   fake_drv_t d;
   unsigned eye, i;
   unsigned dims = VIDEO_SCALE_PACK(80, 40);

   memset(&map, 0, sizeof(map));
   memset(&layout, 0, sizeof(layout));
   memset(&set, 0, sizeof(set));
   memset(&d, 0, sizeof(d));
   map.num_views      = set.count = 4;
   map.num_screens    = 6;
   map.views[1].screen = 1;
   map.views[2].screen = 4;
   map.views[3].screen = 5;
   map.layer          = 0xe;
   map.image          = 0xc;
   map.image_tex[2]   = 71;
   map.stack.argb     = 0x8;
   map.image_argb     = 0x4;
   map.nearest        = 0x6;
   map.own            = 0x2;
   map.unshaded       = 0x4;
   map.own_gen[0]     = set.own_gen[1] = 7;
   set.own[1]        = &t_own_objs[1];
   set.own_nearest   = 0x2;
   for (i = 0; i < map.num_views; i++)
      set.preset[i] = &chain_objs[i];
   layout.num_areas      = 2;
   layout.canvas_dims    = dims;
   layout.num_placements = 12;
   for (eye = 0; eye < 2; eye++)
   {
      video_views_placement_t *p = &layout.placements[eye * 6];
      layout.areas[eye].pos  = VIDEO_POS_PACK(eye * 40, 0);
      layout.areas[eye].dims = VIDEO_SCALE_PACK(40, 40);
      for (i = 0; i < 6; i++)
      {
         p[i].area = eye;
         p[i].dst  = layout.areas[eye];
      }
      p[0].flags = VIDEO_VIEWS_PLACEMENT_STACK_ROOT
         | VIDEO_VIEWS_PLACEMENT_TURN_BITS(1 - eye);
      p[1].view  = 1;
      p[1].flags = VIDEO_VIEWS_PLACEMENT_LAYER
         | VIDEO_VIEWS_PLACEMENT_BLEND_BITS(RETRO_VIDEO_SCREEN_BLEND_ADD)
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(71) | VIDEO_VIEWS_PLACEMENT_CUT;
      p[1].src.x = 0.25f;
      p[1].src.width = 0.75f;
      p[1].src.height = 1.0f;
      p[1].dst.pos = VIDEO_POS_PACK(eye * 40, -4);
      p[2].view  = 2;
      p[2].flags = VIDEO_VIEWS_PLACEMENT_LAYER | VIDEO_VIEWS_PLACEMENT_IMAGE;
      p[3].view  = 3;
      p[3].flags = p[2].flags | VIDEO_VIEWS_PLACEMENT_BLANK;
      p[4].view  = 2;
      p[4].flags = VIDEO_VIEWS_PLACEMENT_INSET
         | VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(93);
      p[5].view  = 3;
   }
   fake_map = &map;
   CHECK(fake_vv_pick_chains(&d, &set, &map, &layout, false, true,
            dims, chains, rects, &picks));
   CHECK(chains[1] == &t_own_objs[1] && !picks.image[2]);
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &layout, chains, true, dims,
         &picks, 0xcu, false);
   CHECK(t_calls_are("RPBBKADADRPBBKADAD"));
   if (num_draws == 18)
      for (eye = 0; eye < 2; eye++)
      {
         unsigned step = eye * 9;
         CHECK(draws[step].chain == &chain_objs[0]
               && draws[step].again == (int)eye
               && VIDEO_VIEWS_PLACEMENT_TURN(draws[step].flags) == 1 - eye);
         CHECK(draws[step + 1].chain == &t_own_objs[1]
               && draws[step + 1].again == (int)eye);
         CHECK(draws[step + 2].nearest && draws[step + 2].alpha == 255
               && draws[step + 2].src_x == 0.25f
               && VIDEO_VIEWS_PLACEMENT_ALPHA(draws[step + 2].flags) == 71
               && VIDEO_VIEWS_PLACEMENT_BLEND(draws[step + 2].flags)
                  == RETRO_VIDEO_SCREEN_BLEND_ADD
               && rect_is(&draws[step + 2].cut, eye * 40, 0, 40, 36));
         CHECK(!draws[step + 3].chain && draws[step + 3].argb
               && draws[step + 3].nearest);
         CHECK(!draws[step + 4].chain && !draws[step + 4].argb);
         CHECK(draws[step + 6].alpha == 93 && draws[step + 8].alpha == 255);
      }
   map.image_argb = 0;
   map.stack.argb = 0x4;
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, &layout, chains, false, dims,
         &picks, 0xcu, false);
   CHECK(t_calls_are("RPBBKADAD") && !draws[3].argb && !bad_ctx);
   fake_map = NULL;
}

/* Without VV_IMAGE an image placement is not drawn. */
static void test_draw_placements_image_no_hook(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned full = VIDEO_SCALE_PACK(1600, 960);

   memset(&d, 0, sizeof(d));
   memset(chains, 0, sizeof(chains));
   chains[0] = &chain_objs[0];
   chains[1] = &chain_objs[1];
   chains[2] = &chain_objs[2];

   map_dsi_inset(&map);
   map.image_tex[2] = 77;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, ~0u, false);
   CHECK(t_calls_are("D") && draws[0].view == 0);
   num_draws = 0;
   plain_vv_draw_placements(&d, &fake_ctx, &l, chains, true, full,
         &t_no_picks, 0, false);
   CHECK(t_calls_are("P") && draws[0].chain == chains[0]);
   CHECK(!bad_ctx);
}

static void test_roots_with_insets(void)
{
   struct retro_video_view v[4];
   video_views_map_t map;

   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(0, 384, 256, 192, 3, RETRO_VIDEO_VIEW_EYE_NONE);
   v[3] = mkview(0, 576, 256, 192, 4, RETRO_VIDEO_VIEW_EYE_NONE);
   t_absent_map(v, 4, 5, 0x4, &map);
   CHECK(map.num_screens == 5 && map.viewless == 0x4);
   map.left_out = 0x8;
   map.over     = 0x2;
   map.base     = 0;
   CHECK(video_views_roots(&map) == 0x11);
   CHECK(video_views_with_insets(&map, 0x1)  == 0x3);
   CHECK(video_views_with_insets(&map, 0x10) == 0x10);
   /* A left-out inset is not taken along. */
   map.over = 0xa;
   CHECK(video_views_roots(&map) == 0x11);
   CHECK(video_views_with_insets(&map, 0x1) == 0x3);
}

/* @l places @n screens, the views @a, @b and @c in that order. */
static int t_order_is(const video_views_layout_t *l, unsigned n,
      unsigned a, unsigned b, unsigned c)
{
   if (     l->num_placements == n
         && l->placements[0].view == a
         && l->placements[1].view == b
         && (n < 3 || l->placements[2].view == c))
      return 1;
   printf("    got %u: %u %u %u, want %u: %u %u %u\n", l->num_placements,
         l->placements[0].view, l->placements[1].view,
         l->placements[2].view, n, a, b, c);
   return 0;
}

static void test_places(void)
{
   video_views_map_t map;
   video_views_screens_t screens;

   map_ds(&map);
   memset(&screens, 0, sizeof(screens));
   screens.count = 2;

   /* No order, no swap */
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(!map.swap && video_views_swapped(&map, 0x1) == 0x1);
   /* Swap, no declared pair: the first two */
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(VIDEO_VIEWS_NIBBLE(map.swap, 0) == 2);
   CHECK(VIDEO_VIEWS_NIBBLE(map.swap, 1) == 1);
   CHECK(video_views_swapped(&map, 0x1) == 0x2);
   CHECK(video_views_swapped(&map, 0x3) == 0x3);
   /* No screen information: the same, by number */
   video_views_places(&map, NULL, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(VIDEO_VIEWS_NIBBLE(map.place, 0) == 1);
   CHECK(VIDEO_VIEWS_NIBBLE(map.place, 1) == 2);
   CHECK(video_views_swapped(&map, 0x2) == 0x1);
   /* One screen left out: no pair */
   map.left_out = 0x2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(!map.swap);

   /* A session's map gets none */
   map.left_out  = 0;
   map.num_units = 2;
   map.place     = map.swap = 0x21;
   map.emphasis  = 0x2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         true, 0x2);
   CHECK(!map.place && !map.swap && !map.emphasis);
}

static void test_places_three(void)
{
   video_views_map_t map;
   video_views_screens_t screens;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_three(&map);
   memset(&screens, 0, sizeof(screens));
   screens.count = 3;
   params_init(&p, &map, 1600, 960);

   /* A pair one side declares */
   screens.screens[2].swap_with = 1;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(VIDEO_VIEWS_NIBBLE(map.swap, 0) == 3);
   CHECK(VIDEO_VIEWS_NIBBLE(map.swap, 1) == 0);
   CHECK(VIDEO_VIEWS_NIBBLE(map.swap, 2) == 1);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 2, 1, 0));
   /* One of it left out: the first two */
   map.left_out = 0x4;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(map.swap == 0x12);
   /* The one it names left out: the first two of the rest */
   screens.screens[2].swap_with = 0;
   screens.screens[0].swap_with = 2;
   map.left_out = 0x2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(map.swap == 0x103);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 2, 2, 0, 0));
   map.left_out = 0;

   /* No pair: the large screen and the first of the others */
   screens.screens[0].swap_with = 0;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         true, 0x4);
   CHECK(map.swap == 0x103);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 0, 2, 1));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         false, 0x6);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 1, 0, 2));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         true, 0x1);
   CHECK(map.swap == 0x12);
   /* No large screen: the first two */
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL,
         true, 0x4);
   CHECK(map.swap == 0x12);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 1, 0, 2));

   /* The core's order, which the first two go by */
   screens.screens[0].order = 3;
   screens.screens[1].order = 1;
   screens.screens[2].order = 2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(map.place == 0x213);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 1, 2, 0));
   CHECK(   VIDEO_POS_Y(l.placements[0].dst.pos)
         <  VIDEO_POS_Y(l.placements[1].dst.pos));
   CHECK(   VIDEO_POS_Y(l.placements[1].dst.pos)
         <  VIDEO_POS_Y(l.placements[2].dst.pos));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(map.swap == 0x230);
   /* Equal orders go by number, and a LAYER has no place */
   screens.screens[0].order = 2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(map.place == 0x312);
   map.layer = 0x2;
   screens.screens[1].order = 0;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(map.place == 0x201);
}

/* The Wii U's split: the TV shows what is in the first screen's place,
 * the GamePad the other screens. */
static int t_tv_split_is(const video_views_map_t *map, unsigned tv,
      unsigned gamepad)
{
   unsigned roots = video_views_roots(map);
   unsigned on_tv = video_views_swapped(map, roots & 1u);
   if (on_tv == tv && (roots & ~on_tv) == gamepad)
      return 1;
   printf("    got %x and %x, want %x and %x\n", on_tv, roots & ~on_tv,
         tv, gamepad);
   return 0;
}

static void test_tv_split(void)
{
   video_views_map_t map;
   video_views_screens_t screens;

   map_ds(&map);
   memset(&screens, 0, sizeof(screens));
   screens.count = 2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(t_tv_split_is(&map, 0x1, 0x2));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0x2, 0x1));

   map_three(&map);
   screens.count = 3;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0x2, 0x5));

   /* Emphasis alone moves none; the swap takes the large screen */
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         false, 0x4);
   CHECK(t_tv_split_is(&map, 0x1, 0x6));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         true, 0x4);
   CHECK(t_tv_split_is(&map, 0x4, 0x3));

   /* Nor does the core's order, but the swap goes by it */
   screens.screens[0].order = 2;
   screens.screens[1].order = 3;
   screens.screens[2].order = 1;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(t_tv_split_is(&map, 0x1, 0x6));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0x4, 0x3));
   screens.screens[0].order = 3;
   screens.screens[1].order = 2;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0x1, 0x6));

   /* An inset is on neither by itself: it goes with its base */
   memset(&screens, 0, sizeof(screens));
   screens.count = 3;
   map.over      = 0x2;
   map.base      = 0;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(t_tv_split_is(&map, 0x1, 0x4));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0x4, 0x1));
   CHECK(video_views_with_insets(&map, 0x1) == 0x3);
   map.over      = 0;

   /* The first screen left out: nothing on the TV, swapped or not */
   map.left_out  = 0x1;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, false, 0);
   CHECK(t_tv_split_is(&map, 0, 0x6));
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL, true, 0);
   CHECK(t_tv_split_is(&map, 0, 0x6));
}

/* Next Layout steps to the next ticked one, round again */
static void test_next_layout(void)
{
   CHECK(video_views_next_layout(0, 0x3b) == 1);
   CHECK(video_views_next_layout(1, 0x3b) == 3);
   CHECK(video_views_next_layout(1, 0x01) == 0);
   CHECK(video_views_next_layout(5, 0x3b) == 0);
   CHECK(video_views_next_layout(2, 0x3b) == 3);
   CHECK(video_views_next_layout(4, 0x3b) == 5);
   CHECK(video_views_next_layout(4, 0x07) == 0);
   CHECK(video_views_next_layout(4, 0)    == 4);
   CHECK(video_views_next_layout(4, 0x10) == 4);
}

static void test_layout_swap(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l, want;
   unsigned layout, i;

   for (layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
         layout <= VIDEO_SCREEN_LAYOUT_HORIZONTAL; layout++)
   {
      map_ds(&map);
      params_init(&p, &map, 1600, 960);
      p.screen_layout = layout;
      video_views_layout(&p, &want);
      CHECK(t_order_is(&want, 2, 0, 1, 0));
      video_views_places(&map, NULL, layout, true, 0);
      video_views_layout(&p, &l);
      CHECK(t_order_is(&l, 2, 1, 0, 0));
      for (i = 0; i < 2; i++)
         CHECK(t_dst_same(&l.placements[i], &want.placements[i]));
   }

   /* Screen 0 alone on a display */
   p.exclude_screens = 0x2;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1 && l.placements[0].view == 0);
   CHECK(rect_is(&l.placements[0].dst, 160, 0, 1280, 960));
}

/* @l's placement @i shows view @v at a rectangle. */
static int t_place_is(const video_views_layout_t *l, unsigned i,
      unsigned v, int x, int y, unsigned w, unsigned h)
{
   if (i < l->num_placements && l->placements[i].view == v)
      return rect_is(&l->placements[i].dst, x, y, w, h);
   printf("    placement %u of %u: view %u, want %u\n", i,
         l->num_placements, l->placements[i].view, v);
   return 0;
}

static void test_layout_large(void)
{
   static const struct
   {
      unsigned w, h, gap, position;
      int x, y;     /* the large screen, 1024x768 */
      int sx, sy;   /* the other, 512x384 */
   } cases[] = {
      { 1536,  960, 0, VIDEO_SMALL_POSITION_RIGHT,          0,  96, 1024, 288 },
      { 1536,  960, 0, VIDEO_SMALL_POSITION_RIGHT_TOP,      0,  96, 1024,  96 },
      { 1536,  960, 0, VIDEO_SMALL_POSITION_RIGHT_BOTTOM,   0,  96, 1024, 480 },
      { 1536,  960, 0, VIDEO_SMALL_POSITION_LEFT,         512,  96,    0, 288 },
      { 1536,  960, 0, VIDEO_SMALL_POSITION_LEFT_TOP,     512,  96,    0,  96 },
      { 1536,  960, 0, VIDEO_SMALL_POSITION_LEFT_BOTTOM,  512,  96,    0, 480 },
      { 1024, 1152, 0, VIDEO_SMALL_POSITION_ABOVE,          0, 384,  256,   0 },
      { 1024, 1152, 0, VIDEO_SMALL_POSITION_BELOW,          0,   0,  256, 768 },
      { 1568,  768, 8, VIDEO_SMALL_POSITION_RIGHT,          0,   0, 1056, 192 }
   };
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i, k;

   map_ds(&map);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      params_init(&p, &map, cases[i].w, cases[i].h);
      p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
      p.ratio          = 2.0f;
      p.gap            = cases[i].gap;
      p.small_position = cases[i].position;
      /* Swap and emphasis on screen 1 each make the other one large */
      for (k = 0; k < 4; k++)
      {
         unsigned large = (k & 1) ^ (k >> 1);
         video_views_places(&map, NULL, p.screen_layout, (k & 1) != 0,
               (k >> 1) ? 0x2 : 0);
         video_views_layout(&p, &l);
         CHECK(l.num_placements == 2);
         CHECK(t_place_is(&l, 0, large, cases[i].x, cases[i].y, 1024, 768));
         CHECK(t_place_is(&l, 1, 1 - large, cases[i].sx, cases[i].sy,
                  512, 384));
      }
   }

   /* A ratio not set is 1: Horizontal's */
   params_init(&p, &map, 1600, 960);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_places(&map, NULL, p.screen_layout, false, 0);
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0, 180, 800, 600));
   CHECK(t_place_is(&l, 1, 1, 800, 180, 800, 600));

   /* The small ones in a row, the gap between them too */
   map_three(&map);
   params_init(&p, &map, 1056, 1184);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio          = 2.0f;
   p.gap            = 8;
   p.small_position = VIDEO_SMALL_POSITION_BELOW;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(t_place_is(&l, 0, 0,  16,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 1,   0, 800,  512, 384));
   CHECK(t_place_is(&l, 2, 2, 544, 800,  512, 384));
}

/* Each screen floors its own scale. */
static void test_layout_large_integer(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds(&map);
   params_init(&p, &map, 1600, 960);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   map.integer      = 0x3;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(t_place_is(&l, 0, 0,   32,  96, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 1056, 288,  512, 384));

   /* The core's INTEGER counts with the global on */
   map.integer_core = 0x3;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,    0,  80, 1067, 800));
   CHECK(t_place_is(&l, 1, 1, 1067, 280,  533, 400));
   p.scale_integer  = true;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   32,  96, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 1056, 288,  512, 384));
   p.scale_integer  = false;
   map.integer_core = 0;

   map.integer      = 0x2;
   p.ratio          = 1.5f;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   64, 120,  960, 720));
   CHECK(t_place_is(&l, 1, 1, 1024, 288,  512, 384));

   /* The gap goes by the large screen's floored scale */
   map.integer      = 0x3;
   p.dims           = VIDEO_SCALE_PACK(1700, 960);
   p.ratio          = 2.0f;
   p.gap            = 16;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   50,  96, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 1138, 288,  512, 384));

   /* Under 1x a screen shrinks */
   params_init(&p, &map, 192, 192);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0, 48, 128, 96));
   CHECK(t_place_is(&l, 1, 1, 128, 72,  64, 48));
}

static void test_layout_large_unlike(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_3ds(&map);
   params_init(&p, &map, 1680, 720);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(t_place_is(&l, 0, 0,    0,   0, 1200, 720));
   CHECK(t_place_is(&l, 1, 2, 1200, 180,  480, 360));
   video_views_places(&map, NULL, p.screen_layout, true, 0);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(t_place_is(&l, 0, 2,   60,   0,  960, 720));
   CHECK(t_place_is(&l, 1, 0, 1020, 180,  600, 360));
}

/* Small screens unlike each other, together taller or wider than the
 * large one */
static void test_layout_large_group(void)
{
   static const unsigned ws[2] = { 256, 240 };
   static const unsigned hs[2] = { 192, 160 };
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_3ds(&map);
   params_init(&p, &map, 2060, 1020);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_HYBRID;
   p.ratio          = 1.5f;
   p.gap            = 20;
   p.small_position = VIDEO_SMALL_POSITION_LEFT_BOTTOM;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(t_place_is(&l, 0, 0,  860, 300, 1200, 720));
   CHECK(t_place_is(&l, 1, 0,    0,   0,  800, 480));
   CHECK(t_place_is(&l, 2, 2,   80, 540,  640, 480));
   p.small_position = VIDEO_SMALL_POSITION_LEFT;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,  860, 150, 1200, 720));
   p.small_position = VIDEO_SMALL_POSITION_RIGHT_TOP;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,    0,   0, 1200, 720));
   CHECK(t_place_is(&l, 1, 0, 1260,   0,  800, 480));
   CHECK(t_place_is(&l, 2, 2, 1340, 540,  640, 480));

   p.dims           = VIDEO_SCALE_PACK(1500, 1260);
   p.small_position = VIDEO_SMALL_POSITION_ABOVE;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,  150, 540, 1200, 720));
   CHECK(t_place_is(&l, 1, 0,    0,   0,  800, 480));
   CHECK(t_place_is(&l, 2, 2,  860,   0,  640, 480));

   map_sizes(&map, 2, ws, hs);
   params_init(&p, &map, 1024, 1184);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_HYBRID;
   p.ratio          = 2.0f;
   p.gap            = 8;
   p.small_position = VIDEO_SMALL_POSITION_BELOW;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 0,   0, 800,  512, 384));
   CHECK(t_place_is(&l, 2, 1, 544, 832,  480, 320));
}

/* Screens 2 to 7 insets a quarter of screen 0's height, in its bottom
 * right; with @layer the last is a layer over it. */
static void t_hybrid_full(t_arrange_t *a, bool layer)
{
   struct retro_video_view v[8];
   struct retro_video_screen scr[8];
   struct retro_video_views in;
   unsigned i;

   t_arrange_begin(a, 8);
   memset(scr, 0, sizeof(scr));
   for (i = 0; i < 8; i++)
   {
      v[i] = mkview(256 * i, 0, 256, 192, i, RETRO_VIDEO_VIEW_EYE_NONE);
      if (i < 2)
         continue;
      scr[i].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
      scr[i].size = 0.25f;
   }
   if (layer)
   {
      scr[7].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
      scr[7].size = 0.0f;
   }
   memset(&in, 0, sizeof(in));
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.views       = v;
   in.num_views   = 8;
   in.screens     = scr;
   in.num_screens = 8;
   CHECK(video_views_validate_map(&in, &a->map, &a->scr));
   a->map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(a);
}

static void test_layout_hybrid(void)
{
   static t_arrange_t a;
   static const unsigned eye_view[15] = {
      0, 2, 3, 4, 5, 6, 7, 0, 2, 3, 4, 5, 6, 7, 1 };
   video_views_map_t map;
   video_views_screens_t screens;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i, k, base;

   map_ds(&map);
   params_init(&p, &map, 1536, 768);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_HYBRID;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(t_place_is(&l, 0, 0,    0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 0, 1024,   0,  512, 384));
   CHECK(t_place_is(&l, 2, 1, 1024, 384,  512, 384));
   video_views_places(&map, NULL, p.screen_layout, true, 0);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(t_place_is(&l, 0, 1,    0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 0, 1024,   0,  512, 384));
   CHECK(t_place_is(&l, 2, 1, 1024, 384,  512, 384));
   video_views_places(&map, NULL, p.screen_layout, false, 0x2);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 1, 0, 1));

   video_views_places(&map, NULL, p.screen_layout, false, 0);
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   p.dims        = VIDEO_SCALE_PACK(3072, 768);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 6);
   for (i = 0; i < 6; i++)
      CHECK(     l.placements[i].view == i % 3 / 2
            &&   l.placements[i].area == i / 3);
   CHECK(t_place_is(&l, 4, 0, 2560,   0, 512, 384));
   CHECK(t_place_is(&l, 5, 1, 2560, 384, 512, 384));

   /* One root is shown once. */
   p.exclude_screens = 0x1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2);
   CHECK(t_place_is(&l, 0, 1, 256, 0, 1024, 768));

   /* The core's order; and screen 0, its partner 2 on another display,
    * in 2's place */
   map_three(&map);
   memset(&screens, 0, sizeof(screens));
   screens.count            = 3;
   screens.screens[0].order = 3;
   screens.screens[1].order = 1;
   screens.screens[2].order = 2;
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HYBRID;
   video_views_places(&map, &screens, p.screen_layout, false, 0x4);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 4 && l.placements[3].view == 0);
   CHECK(l.placements[0].view == 2 && l.placements[1].view == 1
         && l.placements[2].view == 2);
   memset(&screens, 0, sizeof(screens));
   screens.count                = 3;
   screens.screens[0].swap_with = 3;
   video_views_places(&map, &screens, p.screen_layout, true, 0);
   p.exclude_screens = 0x4;
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 1, 1, 0));

   /* The most a map's screens come to, on the plain path and with a
    * layer: each copy of screen 0 with all that is over it */
   for (k = 0; k < 2; k++)
   {
      t_hybrid_full(&a, k != 0);
      params_init(&p, &a.map, 3072, 768);
      p.screen_layout  = VIDEO_SCREEN_LAYOUT_HYBRID;
      p.stereo_mode    = VIDEO_STEREO_MODE_SBS_FULL;
      p.ratio          = 2.0f;
      p.small_position = VIDEO_SMALL_POSITION_RIGHT;
      video_views_layout(&p, &l);
      CHECK(l.num_placements == 30);
      for (base = i = 0; i < l.num_placements; i++)
      {
         const video_views_placement_t *pl = &l.placements[i];
         unsigned n   = i % 15;
         bool is_root = n % 7 == 0;
         CHECK(pl->area == i / 15);
         /* A layer comes before the insets */
         if (k && !is_root)
            CHECK(pl->view == (n % 7 == 1 ? 7u : eye_view[n] - 1));
         else
            CHECK(pl->view == eye_view[n]);
         if (is_root)
            base = i;
         else if (k && n % 7 == 1)
            CHECK(     (pl->flags & VIDEO_VIEWS_PLACEMENT_LAYER)
                  &&   t_dst_same(pl, &l.placements[base]));
         else
            CHECK(     (pl->flags & VIDEO_VIEWS_PLACEMENT_INSET)
                  &&   t_bottom_right(&pl->dst, &l.placements[base].dst)
                  &&   t_height_near(&pl->dst, &l.placements[base].dst, 0.25));
      }
      CHECK(t_place_is(&l,  0, 0, 0,      0, 1024, 768));
      CHECK(t_place_is(&l,  7, 0, 1024,   0,  512, 384));
      CHECK(t_place_is(&l, 14, 1, 1024, 384,  512, 384));
      CHECK(t_place_is(&l, 22, 0, 2560,   0,  512, 384));

      /* Seven over one root: it is shown once */
      a.map.over   |= 0x2;
      a.map.size[1] = 0.25f;
      video_views_layout(&p, &l);
      CHECK(l.num_placements == 16);
   }
}

/* A single screen is laid out as with the others off. */
static void test_layout_single(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l, want;
   video_views_rect_t vp;

   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(t_place_is(&l, 0, 0, 0, 0, 1024, 768));
   video_views_places(&map, NULL, p.screen_layout, true, 0);
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(t_place_is(&l, 0, 1, 0, 0, 1024, 768));
   video_views_places(&map, NULL, p.screen_layout, false, 0);
   p.exclude_screens = 0x1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 1);
   CHECK(t_place_is(&l, 0, 1, 0, 0, 1024, 768));
   p.exclude_screens = 0;

   p.dims    = VIDEO_SCALE_PACK(1600, 960);
   p.stretch = true;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 0, 0, 1600, 960));
   p.stretch       = false;
   p.single_aspect = 1.0f;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 320, 0, 960, 960));
   vp.pos          = VIDEO_POS_PACK(10, 20);
   vp.dims         = VIDEO_SCALE_PACK(300, 200);
   p.custom_vp     = &vp;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 10, 20, 300, 200));

   /* An inset and a layer go with the screen they are over. */
   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[2].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   t_dsl_screens[2].size = 0.25f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_run(&a);
   params_init(&p, &a.map, 1024, 768);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_SINGLE;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   video_views_places(&a.map, &a.scr, p.screen_layout, true, 0);
   p.rotation = 1;
   video_views_layout(&p, &l);
   p.exclude_screens = 0x1;
   video_views_layout(&p, &want);
   CHECK(want.num_placements == 1 && want.placements[0].view == 1);
   CHECK(video_views_layout_same(&l, &want));
}

/* The large screen of a display that has the places of @places */
static unsigned t_large_of(const video_views_map_t *map, unsigned layout,
      unsigned places)
{
   video_views_layout_params_t p;
   video_views_layout_t l;
   params_init(&p, map, 1600, 960);
   p.screen_layout   = layout;
   p.ratio           = 2.0f;
   p.exclude_screens = ~video_views_swapped(map, places);
   video_views_layout(&p, &l);
   return l.num_placements ? map->views[l.placements[0].view].screen
         : map->num_screens;
}

/* Hybrid and Single swap the large screen whatever the core pairs;
 * Large + Small trades the core's pair. */
static void test_layout_swap_large(void)
{
   static const struct
   {
      unsigned emphasis;
      unsigned order[3];
      unsigned a, b;          /* the core's pair */
      uint32_t swap;          /* in Hybrid and Single */
      unsigned before, after; /* the large screen there */
   } cases[] = {
      { 0x0, { 0, 0, 0 }, 1, 2, 0x012, 0, 1 },
      { 0x0, { 0, 0, 0 }, 0, 2, 0x103, 0, 2 },
      { 0x2, { 0, 0, 0 }, 0, 2, 0x012, 1, 0 },
      { 0x2, { 0, 0, 0 }, 1, 2, 0x230, 1, 2 },
      { 0x4, { 0, 0, 0 }, 0, 1, 0x103, 2, 0 },
      { 0x6, { 0, 0, 0 }, 0, 2, 0x012, 1, 0 },
      { 0x0, { 3, 1, 2 }, 0, 2, 0x230, 1, 2 }
   };
   video_views_map_t map, was;
   video_views_screens_t screens;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned layout, i, s, a, b, emphasis, places;

   map_three(&map);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      a = cases[i].a;
      b = cases[i].b;
      memset(&screens, 0, sizeof(screens));
      screens.count                = 3;
      screens.screens[a].swap_with = b + 1;
      for (s = 0; s < 3; s++)
         screens.screens[s].order = cases[i].order[s];
      for (layout = VIDEO_SCREEN_LAYOUT_HYBRID;
            layout <= VIDEO_SCREEN_LAYOUT_SINGLE; layout++)
      {
         video_views_places(&map, &screens, layout, false, cases[i].emphasis);
         CHECK(t_large_of(&map, layout, 0x7) == cases[i].before);
         video_views_places(&map, &screens, layout, true, cases[i].emphasis);
         CHECK(map.swap == cases[i].swap);
         CHECK(t_large_of(&map, layout, 0x7) == cases[i].after);
      }
      video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
            true, cases[i].emphasis);
      CHECK(map.swap == (((b + 1) << (a * 4)) | ((a + 1) << (b * 4))));
   }

   /* The two small ones trade places */
   memset(&screens, 0, sizeof(screens));
   screens.count                = 3;
   screens.screens[1].swap_with = 3;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_LARGE_SMALL,
         true, 0);
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio         = 2.0f;
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 0, 2, 1));

   /* Every pair, emphasis and split over two displays: one display's
    * large screen changes */
   map_row(&map, 4, 256, 192);
   for (layout = VIDEO_SCREEN_LAYOUT_HYBRID;
         layout <= VIDEO_SCREEN_LAYOUT_SINGLE; layout++)
      for (a = 0; a < 4; a++)
         for (b = a + 1; b < 4; b++)
         {
            unsigned bad = 0;
            memset(&screens, 0, sizeof(screens));
            screens.count                = 4;
            screens.screens[a].swap_with = b + 1;
            for (emphasis = 0; emphasis < 16; emphasis++)
            {
               was = map;
               video_views_places(&was, &screens, layout, false, emphasis);
               video_views_places(&map, &screens, layout, true, emphasis);
               for (places = 0; places < 16; places++)
                  if (     t_large_of(&map, layout, places)
                        == t_large_of(&was, layout, places)
                        && t_large_of(&map, layout, places ^ 0xf)
                        == t_large_of(&was, layout, places ^ 0xf))
                     bad++;
            }
            if (bad)
               printf("    layout %u, pair %u %u: %u do not move\n",
                     layout, a, b, bad);
            CHECK(!bad);
         }
}

static void test_layout_gap(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;

   map_ds(&map);
   params_init(&p, &map, 1024, 1568);
   p.gap = 8;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 0, 800, 1024, 768));

   p.dims = VIDEO_SCALE_PACK(2080, 768);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(t_place_is(&l, 0, 0,    0, 0, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 1056, 0, 1024, 768));

   /* In Auto's grid, a short last row centred */
   map_row(&map, 3, 240, 160);
   map.integer = 0x7;
   params_init(&p, &map, 1920, 1080);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   p.scale_integer = true;
   p.gap           = 8;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   CHECK(t_place_is(&l, 0, 0, 228,  48, 720, 480));
   CHECK(t_place_is(&l, 1, 1, 972,  48, 720, 480));
   CHECK(t_place_is(&l, 2, 2, 600, 552, 720, 480));
}

/* Small Screen Size, in a column and a row alone */
static void test_layout_small_size(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned i;

   map_ds(&map);
   params_init(&p, &map, 1024, 1152);
   p.small_size = 50;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 256, 768,  512, 384));
   p.dims          = VIDEO_SCALE_PACK(1536, 768);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,    0,   0, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 1024, 192,  512, 384));
   p.screen_layout = VIDEO_SCREEN_LAYOUT_AUTO;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,    0,  96,  768, 576));
   CHECK(t_place_is(&l, 1, 1,  768,  96,  768, 576));

   /* Both On: 4x shared, and 3x of the small one's 3.2x */
   params_init(&p, &map, 1100, 1500);
   p.small_size = 80;
   map.integer  = 0x3;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,  38,  78, 1024, 768));
   CHECK(t_place_is(&l, 1, 1, 166, 846,  768, 576));
   /* The small one alone */
   p.dims      = VIDEO_SCALE_PACK(1100, 1501);
   map.integer = 0x2;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0,  50, 1100, 825));
   CHECK(t_place_is(&l, 1, 1, 166, 875,  768, 576));
   /* The first alone, which is not reduced, shares the scale */
   map.integer = 0x1;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0,   8, 1100, 825));
   CHECK(t_place_is(&l, 1, 1, 110, 833,  880, 660));
   /* 2x, which the division comes out a rounding error short of */
   map_3ds(&map);
   params_init(&p, &map, 1920, 1080);
   p.small_size = 95;
   p.gap        = 45;
   map.integer  = 0x2;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 539,   0,  842, 505));
   CHECK(t_place_is(&l, 1, 2, 640, 600,  640, 480));

   /* Under 1x, neither a reduced small screen's column nor Large + Small
    * crops a stack. */
   t_arrange_begin(&a, 4);
   t_dsl(&in);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[0].integer = a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   params_init(&p, &a.map, 256, 144);
   p.small_size = 50;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   for (i = 0; i < l.num_placements; i++)
      CHECK(!(l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_CUT));
   CHECK(t_place_is(&l, 0, 0, 64,  0, 128, 96));
   CHECK(t_place_is(&l, 2, 1, 96, 96,  64, 48));
   p.dims           = VIDEO_SCALE_PACK(192, 96);
   p.screen_layout  = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 3);
   for (i = 0; i < l.num_placements; i++)
      CHECK(!(l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_CUT));
   CHECK(t_place_is(&l, 0, 0,   0,  0, 128, 96));
   CHECK(t_place_is(&l, 2, 1, 128, 24,  64, 48));
}

/* @n 256x192 screens, all with Integer Scale On; with @layer the next
 * one is a LAYER over the first, @reach of its height tall. */
static void t_gap_map(t_arrange_t *a, unsigned n, bool layer, float reach)
{
   struct retro_video_view v[8];
   struct retro_video_screen scr[8];
   struct retro_video_views in;
   unsigned i;

   memset(scr, 0, sizeof(scr));
   for (i = 0; i <= n; i++)
      v[i] = mkview(256 * i, 0, 256, 192, i, RETRO_VIDEO_VIEW_EYE_NONE);
   scr[n].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[n].width  = 1.0f;
   scr[n].height = reach;
   memset(&in, 0, sizeof(in));
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.views       = v;
   in.num_views   = n + (layer ? 1 : 0);
   in.screens     = scr;
   in.num_screens = in.num_views;
   t_arrange_begin(a, in.num_screens);
   CHECK(video_views_validate_map(&in, &a->map, &a->scr));
   a->map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   for (i = 0; i < n; i++)
      a->global[i].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(a);
}

/* A gap that alone keeps the screens under 1x takes the room left there.
 * Without that room for the screens themselves, a stack is cropped as
 * with no gap, and a map without one shrinks, its gap too. */
static void test_layout_gap_integer(void)
{
   static const struct
   {
      unsigned layout, n;
      unsigned w, h, room;   /* the widest gap at 1x */
      int x[4], y[4];
      unsigned under_w, under_h;   /* a pixel short of 1x */
      int ux, uy;                  /* there, with a gap of 32: the last */
      unsigned uw, uh;
   } cases[] = {
      { VIDEO_SCREEN_LAYOUT_VERTICAL,   2, 640, 400, 16,
         { 192, 192, 0, 0 }, { 0, 208, 0, 0 },   640, 383, 202, 206, 236, 177 },
      { VIDEO_SCREEN_LAYOUT_HORIZONTAL, 2, 528, 300, 16,
         { 0, 272, 0, 0 }, { 54, 54, 0, 0 },     511, 300, 271,  60, 240, 180 },
      { VIDEO_SCREEN_LAYOUT_AUTO,       4, 520, 400,  8,
         { 0, 264, 0, 264 }, { 4, 4, 204, 204 }, 511, 400, 271, 215, 240, 180 }
   };
   static t_arrange_t a;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l, want;
   unsigned i, k, g, s;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      /* With and without a stack, and the global Integer Scale */
      for (k = 0; k < 4; k++)
      {
         unsigned gaps[3];
         unsigned layers = k & 1;
         unsigned n      = cases[i].n;
         gaps[0]         = cases[i].room;
         gaps[1]         = cases[i].room + 1;
         gaps[2]         = VIDEO_SCREEN_GAP_MAX;
         t_gap_map(&a, n, layers != 0, 1.0f);
         params_init(&p, &a.map, cases[i].w, cases[i].h);
         p.screen_layout = cases[i].layout;
         p.scale_integer = (k >> 1) != 0;
         for (g = 0; g < 3; g++)
         {
            p.gap = gaps[g];
            video_views_layout(&p, &l);
            CHECK(l.num_placements == n + layers);
            for (s = 0; s < n; s++)
               CHECK(t_place_is(&l, s ? s + layers : 0, s, cases[i].x[s],
                        cases[i].y[s], 256, 192));
            for (s = 0; s < l.num_placements; s++)
               CHECK(!(l.placements[s].flags & VIDEO_VIEWS_PLACEMENT_CUT));
         }

         /* No room at all */
         p.dims = VIDEO_SCALE_PACK(cases[i].under_w + 1,
               cases[i].under_h + 1);
         p.gap  = 0;
         video_views_layout(&p, &want);
         CHECK(want.placements[0].dst.dims == VIDEO_SCALE_PACK(256, 192));
         p.gap  = 32;
         video_views_layout(&p, &l);
         CHECK(video_views_layout_same(&l, &want));

         p.dims = VIDEO_SCALE_PACK(cases[i].under_w, cases[i].under_h);
         p.gap  = 0;
         video_views_layout(&p, &want);
         p.gap  = 32;
         video_views_layout(&p, &l);
         CHECK(l.num_placements == n + layers);
         if (layers)
            CHECK(     (l.placements[n].flags & VIDEO_VIEWS_PLACEMENT_CUT)
                  &&   video_views_layout_same(&l, &want));
         else
            CHECK(t_place_is(&l, n - 1, n - 1, cases[i].ux, cases[i].uy,
                     cases[i].uw, cases[i].uh));
      }

   /* A layer that reaches a screen's height below the first */
   t_gap_map(&a, 2, true, 2.0f);
   params_init(&p, &a.map, 640, 600);
   p.gap = 24;
   video_views_layout(&p, &want);
   CHECK(t_place_is(&want, 0, 0, 192,   0, 256, 192));
   CHECK(t_place_is(&want, 1, 2, 192,   0, 256, 384));
   CHECK(t_place_is(&want, 2, 1, 192, 408, 256, 192));
   p.gap = 32;
   video_views_layout(&p, &l);
   CHECK(video_views_layout_same(&l, &want));

   /* Auto takes the column that keeps 1x, though the gap costs the row
    * less. */
   for (k = 0; k < 4; k++)
   {
      t_gap_map(&a, 2, (k & 1) != 0, 1.0f);
      params_init(&p, &a.map, 506, 390);
      p.scale_integer = (k >> 1) != 0;
      p.gap           = 64;
      CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_VERTICAL));
      CHECK(t_place_is(&l, 0, 0, 125, 0, 256, 192));
      CHECK(t_place_is(&l, 1 + (k & 1), 1, 125, 198, 256, 192));
   }

   map_row(&map, 2, 192, 256);
   map.integer = 0x3;
   params_init(&p, &map, 390, 506);
   p.gap       = 64;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(t_place_is(&l, 0, 0,   0, 125, 192, 256));
   CHECK(t_place_is(&l, 1, 1, 198, 125, 192, 256));

   /* Every arrangement keeps 1x with its own gap: the row, as in a tie */
   map_row(&map, 2, 256, 192);
   map.integer = 0x3;
   params_init(&p, &map, 520, 440);
   p.gap       = 64;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(t_place_is(&l, 1, 1, 264, 124, 256, 192));
   map_row(&map, 4, 256, 192);
   map.integer = 0xf;
   params_init(&p, &map, 1030, 420);
   p.gap       = VIDEO_SCREEN_GAP_MAX;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_HORIZONTAL));
   CHECK(t_place_is(&l, 3, 3, 774, 114, 256, 192));

   /* The grid that keeps 1x, not the column the gap costs less */
   map_row(&map, 4, 256, 400);
   map.integer = 0xf;
   params_init(&p, &map, 512, 1598);
   p.gap       = 64;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_AUTO));
   CHECK(t_place_is(&l, 0, 0,   0, 399, 256, 400));
   CHECK(t_place_is(&l, 3, 3, 256, 799, 256, 400));

   /* A reduced small screen too; and one screen Off, they shrink. */
   map_ds(&map);
   map.integer = 0x3;
   params_init(&p, &map, 640, 296);
   p.small_size = 50;
   p.gap        = 32;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 192,   0, 256, 192));
   CHECK(t_place_is(&l, 1, 1, 256, 200, 128,  96));
   map.integer  = 0x1;
   p.small_size = 0;
   p.dims       = VIDEO_SCALE_PACK(640, 400);
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0, 197,   0, 246, 185));
   CHECK(t_place_is(&l, 1, 1, 197, 215, 246, 185));

   /* So does a grid, under the global setting too; one that fits at 1x
    * with its whole gap is still the biggest. */
   map_row(&map, 4, 256, 192);
   map.integer = 0x7;
   params_init(&p, &map, 520, 400);
   p.scale_integer = true;
   p.gap           = 32;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_AUTO));
   CHECK(t_place_is(&l, 0, 0,   0,   1, 245, 184));
   CHECK(t_place_is(&l, 3, 3, 275, 215, 245, 184));
   p.dims = VIDEO_SCALE_PACK(1040, 500);
   p.gap  = 64;
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_AUTO));
   CHECK(t_place_is(&l, 0, 0, 232,  26, 256, 192));
   CHECK(t_place_is(&l, 3, 3, 552, 282, 256, 192));
   map_row(&map, 3, 256, 192);
   map.integer = 0x3;
   p.dims      = VIDEO_SCALE_PACK(780, 500);
   CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_AUTO));
   CHECK(t_place_is(&l, 0, 0, 102,  26, 256, 192));
   CHECK(t_place_is(&l, 2, 2, 262, 282, 256, 192));

   /* A float 4:3 aspect makes 256x192 a hair wider than 256. */
   for (k = 0; k < 2; k++)
   {
      t_gap_map(&a, 2, k != 0, 1.0f);
      for (s = 0; s < 2; s++)
         a.map.views[s].aspect_ratio = 4.0f / 3.0f;
      params_init(&p, &a.map, 256, 392);
      p.gap = 64;
      video_views_layout(&p, &l);
      CHECK(t_place_is(&l, 0,     0, 0,   0, 256, 192));
      CHECK(t_place_is(&l, 1 + k, 1, 0, 200, 256, 192));
      CHECK(!(l.placements[k].flags & VIDEO_VIEWS_PLACEMENT_CUT));
      /* No gap to give way: a stack goes to its cells. */
      p.gap = 0;
      video_views_layout(&p, &l);
      CHECK(t_place_is(&l, 0, 0, 0, k ? 2 : 4, 256, 192));
      p.gap           = 64;
      p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.dims          = VIDEO_SCALE_PACK(512, 200);
      video_views_layout(&p, &l);
      CHECK(t_place_is(&l, 0,     0,   0, 4, 256, 192));
      CHECK(t_place_is(&l, 1 + k, 1, 256, 4, 256, 192));
      CHECK(!(l.placements[k].flags & VIDEO_VIEWS_PLACEMENT_CUT));

      t_gap_map(&a, 4, k != 0, 1.0f);
      for (s = 0; s < 4; s++)
         a.map.views[s].aspect_ratio = 4.0f / 3.0f;
      params_init(&p, &a.map, 512, 392);
      p.gap = 64;
      CHECK(auto_is(&p, &l, VIDEO_SCREEN_LAYOUT_AUTO));
      CHECK(t_place_is(&l, 0,     0,   0,   4, 256, 192));
      CHECK(t_place_is(&l, 3 + k, 3, 256, 196, 256, 192));
      CHECK(!(l.placements[k].flags & VIDEO_VIEWS_PLACEMENT_CUT));
   }
   /* A layer can be the hair taller. */
   t_gap_map(&a, 2, true, 4.0f / 3.0f);
   params_init(&p, &a.map, 520, 256);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.gap           = 64;
   video_views_layout(&p, &l);
   CHECK(t_place_is(&l, 0, 0,   0,  0, 256, 192));
   CHECK(t_place_is(&l, 1, 2,   0,  0, 256, 256));
   CHECK(t_place_is(&l, 2, 1, 264, 32, 256, 192));
}

/* A gap wider than the window shrinks with the screens. */
static void test_layout_gap_tiny(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned layout, position, i, k;

   for (k = 0; k < 2; k++)
      for (layout = 0; layout < VIDEO_SCREEN_LAYOUT_LAST; layout++)
         for (position = 0; position < VIDEO_SMALL_POSITION_LAST; position++)
         {
            if (k)
               map_three(&map);
            else
               map_ds(&map);
            params_init(&p, &map, 64, 48);
            p.screen_layout  = layout;
            p.ratio          = 2.0f;
            p.gap            = VIDEO_SCREEN_GAP_MAX;
            p.small_position = position;
            video_views_layout(&p, &l);
            CHECK(l.num_placements);
            for (i = 0; i < l.num_placements; i++)
            {
               const video_views_rect_t *r = &l.placements[i].dst;
               int x = VIDEO_POS_X(r->pos);
               int y = VIDEO_POS_Y(r->pos);
               CHECK(     x >= 0 && y >= 0
                     && VIDEO_SCALE_W(r->dims) && VIDEO_SCALE_H(r->dims)
                     && x + VIDEO_SCALE_W(r->dims) <= 64
                     && y + VIDEO_SCALE_H(r->dims) <= 48);
            }
         }
}

/* A screen whose partner is on another display takes its place there. */
static void test_select_screens_swap(void)
{
   video_views_map_t map, sub;
   video_views_screens_t screens;
   video_views_layout_params_t p;
   video_views_layout_t l;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   map_three(&map);
   memset(&screens, 0, sizeof(screens));
   screens.count                = 3;
   screens.screens[0].swap_with = 3;
   video_views_places(&map, &screens, VIDEO_SCREEN_LAYOUT_VERTICAL,
         true, 0x4);
   params_init(&p, &sub, 1600, 960);

   CHECK(video_views_select_screens(&map, 0x3, &sub, index));
   CHECK(sub.place == 0x23 && !sub.swap && sub.emphasis == 0x1);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 2, 1, 0, 0));

   CHECK(video_views_select_screens(&map, 0x6, &sub, index));
   CHECK(sub.place == 0x12 && !sub.swap && !sub.emphasis);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 2, 1, 0, 0));

   /* The pair, renumbered */
   CHECK(video_views_select_screens(&map, 0x5, &sub, index));
   CHECK(sub.place == 0x31 && sub.swap == 0x12 && sub.emphasis == 0x2);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 2, 1, 0, 0));

   CHECK(video_views_select_screens(&map, 0x7, &sub, index));
   CHECK(   sub.place == map.place && sub.swap == map.swap
         && sub.emphasis == 0x4);
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 3, 2, 1, 0));

   /* Places not given count by number */
   map.place = 0;
   CHECK(video_views_select_screens(&map, 0x3, &sub, index));
   video_views_layout(&p, &l);
   CHECK(t_order_is(&l, 2, 1, 0, 0));
}

/* Whether @map's screens @roots, selected, lay out as they do with the
 * others excluded. @large gets the screen in the first slot. */
static bool t_select_same(const video_views_map_t *map, unsigned layout,
      unsigned roots, unsigned *large)
{
   unsigned i;
   video_views_map_t sub;
   video_views_layout_params_t p;
   video_views_layout_t l, want;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   params_init(&p, map, 1600, 960);
   p.screen_layout   = layout;
   p.ratio           = 2.0f;
   p.gap             = 8;
   p.small_position  = VIDEO_SMALL_POSITION_RIGHT;
   p.exclude_screens = ~roots;
   video_views_layout(&p, &want);
   if (!video_views_select_screens(map, roots, &sub, index))
      return false;
   p.map             = &sub;
   p.exclude_screens = 0;
   video_views_layout(&p, &l);
   *large = map->views[want.placements[0].view].screen;
   if (!want.num_placements || l.num_placements != want.num_placements)
      return false;
   for (i = 0; i < l.num_placements; i++)
      if (     index[l.placements[i].view] != want.placements[i].view
            || !t_dst_same(&l.placements[i], &want.placements[i]))
         return false;
   return true;
}

/* A selection keeps the large screen, and the rest of the layout,
 * excluding the others gives. */
static void test_select_screens_emphasis(void)
{
   /* By number, and the core's */
   static const unsigned order[2][4] = { { 0, 0, 0, 0 }, { 3, 5, 2, 4 } };
   video_views_map_t map;
   video_views_screens_t screens;
   unsigned layout, n, a, b, o, s, emphasis, roots, large;

   for (layout = VIDEO_SCREEN_LAYOUT_LARGE_SMALL;
         layout <= VIDEO_SCREEN_LAYOUT_SINGLE; layout++)
   {
      /* Screen 1 does not come before 2, in 0's place. */
      map_three(&map);
      memset(&screens, 0, sizeof(screens));
      screens.count                = 3;
      screens.screens[0].swap_with = 3;
      video_views_places(&map, &screens, layout, true, 0x3);
      CHECK(t_select_same(&map, layout, 0x6, &large) && large == 2);

      /* Every pair (a == b: none), emphasis and subset */
      for (n = 3; n <= 4; n++)
         for (a = 0; a < n; a++)
            for (b = a; b < n; b++)
               for (o = 0; o < 2; o++)
               {
                  unsigned bad = 0;
                  map_row(&map, n, 256, 192);
                  memset(&screens, 0, sizeof(screens));
                  screens.count = n;
                  for (s = 0; s < n; s++)
                     screens.screens[s].order = order[o][s];
                  if (a != b)
                     screens.screens[a].swap_with = b + 1;
                  for (emphasis = 0; emphasis < (1u << n); emphasis++)
                  {
                     video_views_places(&map, &screens, layout, a != b,
                           emphasis);
                     for (roots = 1; roots < (1u << n); roots++)
                        if (!t_select_same(&map, layout, roots, &large))
                           bad++;
                  }
                  if (bad)
                     printf("    layout %u, %u screens, pair %u %u, order %u:"
                           " %u differ\n", layout, n, a, b, o, bad);
                  CHECK(!bad);
               }
   }
}

/* Screen 0 an inset of screen 1: the top LCD's or TV's share is empty,
 * and the other display takes both. */
static void test_select_screens_screen0_inset(void)
{
   video_views_map_t map, sub, empty;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];

   map_ds(&map);
   map.over       = 0x1;
   map.base       = 1;
   map.anchor     = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   map.size[0]    = 0.25f;
   map.opacity[0] = 128;
   CHECK(video_views_roots(&map) == 0x2);
   memset(&empty, 0, sizeof(empty));
   memset(&sub, 0xa5, sizeof(sub));
   CHECK(!video_views_select_screens(&map, 0x2 & 1u, &sub, index));
   CHECK(!memcmp(&sub, &empty, sizeof(sub)));
   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   CHECK(sub.num_screens == 2 && sub.num_views == 2 && sub.over == 0x1);
   CHECK(VIDEO_VIEWS_NIBBLE(sub.base, 0) == 1);
   CHECK(index[0] == 0 && index[1] == 1);
   CHECK(   VIDEO_VIEWS_NIBBLE(sub.anchor, 0)
         == RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT);
   CHECK(sub.size[0] == 0.25f && sub.opacity[0] == 128);
}

/* A point on a drawn inset is the inset's, solid or not. */
static void test_map_point_inset(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos, want;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds_inset(&map);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(video_views_map_point(&l, &map, frame, 1000, 840, true, &want));
   CHECK(VIDEO_POS_Y(want) < 0);
   map.left_out = 0;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(rect_is(&l.placements[1].dst, 1120, 720, 320, 240));
   /* The inset's centre is Bottom's: packed pixel (128, 288). */
   CHECK(video_views_map_point(&l, &map, frame, 1280, 840, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == 16511);
   /* Beside it, Top's. */
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1000, 840, true, &pos));
   CHECK(pos == want);

   map.opacity[1] = 26;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(VIDEO_VIEWS_PLACEMENT_ALPHA(l.placements[1].flags) == 26);
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1280, 840, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == 16511);
}

/* A point on a NO_INPUT inset reaches its base. */
static void test_map_point_inset_no_input(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos, want;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds_inset(&map);
   map.left_out = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(video_views_map_point(&l, &map, frame, 1280, 840, true, &want));
   CHECK(VIDEO_POS_Y(want) < 0);
   map.left_out = 0;
   map.no_input = 0x2;
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(l.num_placements == 2);
   pos = 0;
   CHECK(video_views_map_point(&l, &map, frame, 1280, 840, true, &pos));
   CHECK(pos == want);
}

/* 61 px right of both rectangles' last column: the clamp's tie goes to
 * the inset, Bottom's packed pixel (255, 336). */
static void test_map_point_inset_tie(void)
{
   video_views_map_t map;
   video_views_layout_t l;
   uint32_t pos;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds_inset(&map);
   t_side_layout(&map, VIDEO_STEREO_MODE_2D, &l);
   CHECK(rect_is(&l.placements[0].dst, 160, 0, 1280, 960));
   CHECK(rect_is(&l.placements[1].dst, 1120, 720, 320, 240));
   CHECK(video_views_map_point(&l, &map, frame, 1500, 900, false, &pos));
   CHECK(VIDEO_POS_X(pos) == 0x7fff && VIDEO_POS_Y(pos) == 24724);
}

static void test_map_point_inset_rotated(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   uint32_t pos;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   map_ds_inset(&map);
   params_init(&p, &map, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.rotation      = 1;
   video_views_layout(&p, &l);
   CHECK(rect_is(&l.placements[1].dst, 980, 720, 180, 240));
   /* The inset's centre is Bottom's: packed pixel (128, 288). */
   CHECK(video_views_map_point(&l, &map, frame, 1070, 840, true, &pos));
   CHECK(VIDEO_POS_X(pos) == 128 && VIDEO_POS_Y(pos) == 16511);
}

static void test_touch_point_inset(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t t;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   int16_t x, y, top_x, top_y;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   memset(&t, 0, sizeof(t));
   map_ds_inset(&map);
   map.left_out = 0x2;
   CHECK(video_views_select_screens(&map, video_views_roots(&map),
            &sub, index));
   params_init(&p, &sub, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   video_views_layout(&p, &l);
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   /* (1280, 840) of 1600x960, the inset's centre */
   CHECK(video_views_touch_point(&t, 19660, 24575, &top_x, &top_y));
   CHECK(top_x != -0x8000 && top_y < 0);

   map.left_out = 0;
   CHECK(video_views_select_screens(&map, video_views_roots(&map),
            &sub, index));
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2
         && rect_is(&l.placements[1].dst, 1120, 720, 320, 240));
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   /* Bottom's packed pixel (127, 287) */
   CHECK(video_views_touch_point(&t, 19660, 24575, &x, &y));
   CHECK(x == -256 && y == 16212);

   map.no_input = 0x2;
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   x = y = 0;
   CHECK(video_views_touch_point(&t, 19660, 24575, &x, &y));
   CHECK(x == top_x && y == top_y);
}

/* The same on a quarter turn: a point on a NO_INPUT inset is its
 * base's. */
static void test_touch_point_inset_rotated(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t t;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   int16_t x, y, top_x, top_y;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   memset(&t, 0, sizeof(t));
   map_ds_inset(&map);
   map.left_out = 0x2;
   CHECK(video_views_select_screens(&map, video_views_roots(&map),
            &sub, index));
   params_init(&p, &sub, 1600, 960);
   p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
   p.rotation      = 1;
   video_views_layout(&p, &l);
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   /* (1070, 840) of 1600x960, the inset's centre */
   CHECK(video_views_touch_point(&t, 11059, 24575, &top_x, &top_y));
   CHECK(top_x != -0x8000 && top_y < 0);

   map.left_out = 0;
   CHECK(video_views_select_screens(&map, video_views_roots(&map),
            &sub, index));
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2
         && rect_is(&l.placements[1].dst, 980, 720, 180, 240));
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   /* Bottom's packed pixel (128, 287) */
   CHECK(video_views_touch_point(&t, 11059, 24575, &x, &y));
   CHECK(x == 0 && y == 16212);

   map.no_input = 0x2;
   video_views_touch_publish(&t, &map, &l, index, p.dims, frame);
   x = y = 0;
   CHECK(video_views_touch_point(&t, 11059, 24575, &x, &y));
   CHECK(x == top_x && y == top_y);
}

static const t_own_fns_t t_own_fns[2] = {
   { "fake", fake_vv_own_placed, fake_vv_own_take, fake_vv_own_settle,
     fake_vv_own_release, fake_vv_own_load_built, fake_vv_own_load_failed,
     fake_vv_imaged, fake_vv_image_build, fake_vv_pick_chains,
     fake_vv_own_templates, fake_vv_own_template_built, fake_vv_own_finalize,
     fake_vv_own_settle_templates, fake_vv_own_clear, false, true },
   { "atdraw", atdraw_vv_own_placed, atdraw_vv_own_take,
     atdraw_vv_own_settle, atdraw_vv_own_release, atdraw_vv_own_load_built,
     atdraw_vv_own_load_failed, atdraw_vv_imaged, atdraw_vv_image_build,
     atdraw_vv_pick_chains, atdraw_vv_own_templates,
     atdraw_vv_own_template_built, atdraw_vv_own_finalize,
     atdraw_vv_own_settle_templates, atdraw_vv_own_clear, true, false }
};

/* Views 0 and 1 on screens 0 and 1, both files: slot 0 at generation 3
 * and slot 1 at 2 */
static void t_own_setup(video_views_map_t *map, video_views_chains_t *set,
      video_views_own_t *own, video_screen_shaders_report_t *report,
      fake_drv_t *d)
{
   memset(map, 0, sizeof(*map));
   memset(set, 0, sizeof(*set));
   memset(own, 0, sizeof(*own));
   memset(report, 0, sizeof(*report));
   memset(d, 0, sizeof(*d));
   map->num_views       = 2;
   map->num_screens     = 3;
   map->views[1].screen = 1;
   map->own_report      = report;
   set->count           = 2;
   t_own(map, 0, 0, 3);
   t_own(map, 1, 1, 2);
}

static void t_pend(video_views_own_t *own, fake_chain_t *c, unsigned slot,
      int gen, bool nearest, bool image, bool xr)
{
   video_views_own_pending_t *p = &own->pending[own->pending_count++];
   p->chain   = c;
   p->slot    = slot;
   p->gen     = gen;
   p->nearest = nearest;
   p->image   = image;
   p->xr      = xr;
}

static int t_atomic(retro_atomic_int_t *a)
{
   return retro_atomic_load_acquire_int(a);
}

/* A placed view on a file takes the chain built for its slot,
 * generation and filter, not the headset's, its old one retired first;
 * a view not placed takes none. A failed generation is read first. An
 * image screen likewise, a failed one's chain retired or, refused, its
 * screen drawn stock. */
static void t_own_take(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   map.nearest = 1u << 1;
   t_pend(&own, &o[0], 0, 3, false, false, true);
   t_pend(&own, &o[1], 0, 3, false, false, false);
   t_pend(&own, &o[2], 1, 2, true, false, false);
   CHECK(f->take(&d, &own, &set, &map, 0x1, 0) == 0);
   CHECK(own.report == &report);
   CHECK(set.own[0] == &o[1] && set.own_gen[0] == 3 && set.own_slot[0] == 0);
   CHECK(!set.own[1] && !(set.own_nearest & 0x1));
   CHECK(own.pending_count == 2 && d.own_retired == 0);
   CHECK(f->take(&d, &own, &set, &map, 0x3, 0) == 0);
   CHECK(set.own[1] == &o[2] && set.own_slot[1] == 1
         && (set.own_nearest & 0x2));
   CHECK(own.pending_count == 1 && own.pending[0].chain == &o[0]);

   /* generation 4 replaces 3 once 3 can be retired */
   map.own_gen[0] = 4;
   t_pend(&own, &o[3], 0, 4, false, false, false);
   d.own_refuses  = 1;
   f->take(&d, &own, &set, &map, 0x3, 0);
   CHECK(set.own[0] == &o[1] && own.pending_count == 2);
   d.own_refuses  = 0;
   f->take(&d, &own, &set, &map, 0x3, 0);
   CHECK(set.own[0] == &o[3] && set.own_gen[0] == 4);
   CHECK(d.own_retired == 1 && d.own_last == &o[1] && d.own_last_gen == 3);
   CHECK(own.pending_count == 1 && !set.own_failed);

   /* failed: drawn no more, not replaced */
   retro_atomic_store_release_int(&report.failed[1], 2);
   t_pend(&own, &o[4], 1, 2, true, false, false);
   f->take(&d, &own, &set, &map, 0x3, 0);
   CHECK(set.own_failed == 0x2 && set.own[1] == &o[2]);
   CHECK(own.pending_count == 2);
   set.own[1] = NULL;
   f->take(&d, &own, &set, &map, 0x3, 0);
   CHECK(set.own_failed == 0x2 && !set.own[1] && own.pending_count == 2);
   set.own[1] = &o[2];

   /* image screen 2 on slot 2 */
   t_own(&map, 2, 2, 5);
   map.image = 1u << 2;
   t_pend(&own, &o[5], 2, 5, false, true, false);
   CHECK(f->take(&d, &own, &set, &map, 0x3, 0) == 0 && !set.image[2]);
   CHECK(f->take(&d, &own, &set, &map, 0x3, 1u << 2) == 0);
   CHECK(set.image[2] == &o[5] && set.image_gen[2] == 5
         && set.image_slot[2] == 2 && own.pending_count == 2);
   retro_atomic_store_release_int(&report.failed[2], 5);
   d.own_refuses = 1;
   CHECK(f->take(&d, &own, &set, &map, 0x3, 1u << 2) == 1u << 2);
   CHECK(set.image[2] == &o[5]);
   d.own_refuses = 0;
   CHECK(f->take(&d, &own, &set, &map, 0x3, 1u << 2) == 0);
   CHECK(!set.image[2] && d.own_last == &o[5] && d.own_last_gen == 5);

   /* a map without a report changes nothing */
   map.own_report = NULL;
   CHECK(f->take(&d, &own, &set, &map, 0x3, 1u << 2) == 0);
   CHECK(set.own_failed == 0x2);
}

static void t_own_settle_run(const t_own_fns_t *f, fake_drv_t *d,
      video_views_own_t *own, video_views_chains_t *set,
      const video_views_map_t *map, unsigned wanted, unsigned placed,
      unsigned images_wanted, unsigned images_placed,
      video_views_own_tally_t *tally)
{
   CHECK(f->settle(d, own, set, map, wanted, placed, images_wanted,
            images_placed, tally));
   f->release(d, own, map, tally);
}

/* A placed view on a file without its chain wants one, the oldest
 * want's filter the one a load builds; one built and pending is claimed
 * instead and nothing claimed is freed. A chain is held at its
 * generation; it is retired once placed nowhere, off its file, or not
 * the one to draw and not drawn; an old one drawn draws on. The report
 * says what is wanted and what is released. */
static void t_own_settle(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   video_views_own_tally_t tally;
   fake_drv_t d;
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   /* both screens on slot 0, screen 1 Sharp */
   t_own(&map, 1, 0, 3);
   map.own_gen[1] = 0;
   map.nearest    = 1u << 1;

   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x1, 0, 0, &tally);
   CHECK(tally.count[0] == 1 && own.want_since[0] && !own.want_since[1]);
   CHECK((own.want_known & 0x1) && !(own.want_nearest & 0x1));
   CHECK(t_atomic(&report.wanted[0]) == 1);
   CHECK(t_atomic(&report.released[0]) == 3);
   CHECK(!t_atomic(&report.released[1]) && !t_atomic(&report.wanted[1]));
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(tally.count[0] == 2 && own.want_since[1] > own.want_since[0]);
   CHECK(!(own.want_nearest & 0x1) && !(own.want_image & 0x1));
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x2, 0, 0, &tally);
   CHECK(tally.count[0] == 1 && !own.want_since[0]);
   CHECK(own.want_nearest & 0x1);

   /* built for view 0 and claimed; one for nothing freed */
   t_pend(&own, &o[0], 0, 3, false, false, false);
   t_pend(&own, &o[1], 1, 9, false, false, false);
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(tally.claimed == 0x1 && tally.count[0] == 1);
   CHECK(d.own_freed == 1 && d.own_last == &o[1]);
   CHECK(own.pending_count == 1 && own.pending[0].chain == &o[0]);
   CHECK(tally.held[0] == 3 && t_atomic(&report.released[0]) == 2);

   /* taken: held, and wanted no more */
   f->take(&d, &own, &set, &map, 0x3, 0);
   CHECK(set.own[0] == &o[0] && !own.pending_count);
   set.drew_own = 0x1;
   t_own_settle_run(f, &d, &own, &set, &map, 0x2, 0x3, 0, 0, &tally);
   CHECK(!own.want_since[0] && tally.held[0] == 3);
   CHECK(t_atomic(&report.wanted[0]) == 1);

   /* generation 4: the old one drawn draws on, held */
   map.own_gen[0] = 4;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(set.own[0] == &o[0] && tally.held[0] == 3 && !d.own_retired);
   CHECK(tally.count[0] == 2 && t_atomic(&report.released[0]) == 2);
   /* not drawn, it goes, refused it stays */
   set.drew_own  = 0;
   d.own_refuses = 1;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(set.own[0] == &o[0] && tally.held[0] == 3);
   d.own_refuses = 0;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(!set.own[0] && d.own_retired == 1 && d.own_last_gen == 3);
   CHECK(!tally.held[0] && t_atomic(&report.released[0]) == 4);
   /* placed nowhere, or off its file, drawn or not */
   t_own_built(&set, 0, &o[2], 0, 4);
   set.drew_own = 0x1;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(set.own[0] == &o[2] && tally.held[0] == 4);
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x2, 0, 0, &tally);
   CHECK(!set.own[0] && d.own_retired == 2);
   t_own_built(&set, 0, &o[2], 0, 4);
   map.own &= ~0x1u;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(!set.own[0] && d.own_retired == 3);
   /* failed: an old one goes even drawn */
   map.own |= 0x1;
   t_own_built(&set, 0, &o[2], 0, 3);
   set.own_failed = 0x1;
   t_own_settle_run(f, &d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally);
   CHECK(!set.own[0] && d.own_retired == 4 && tally.count[0] == 1);
   set.own_failed = 0;

   /* image screen 2 on slot 2: wanted while placed, its pending claimed;
    * built, held; then not placed, retired */
   t_own(&map, 2, 2, 5);
   map.image = 1u << 2;
   t_own_settle_run(f, &d, &own, &set, &map, 0, 0, 1u << 2, 1u << 2,
         &tally);
   CHECK(tally.count[2] == 1 && own.image_want_since[2]);
   CHECK(own.want_image & (1u << 2));
   t_pend(&own, &o[3], 2, 5, false, true, false);
   t_own_settle_run(f, &d, &own, &set, &map, 0, 0, 1u << 2, 1u << 2,
         &tally);
   CHECK(tally.claimed == 0x1 && !tally.count[2] && tally.held[2] == 5);
   f->take(&d, &own, &set, &map, 0, 1u << 2);
   CHECK(set.image[2] == &o[3]);
   t_own_settle_run(f, &d, &own, &set, &map, 0, 0, 0, 1u << 2, &tally);
   CHECK(set.image[2] == &o[3] && tally.held[2] == 5
         && !own.image_want_since[2]);
   t_own_settle_run(f, &d, &own, &set, &map, 0, 0, 0, 0, &tally);
   CHECK(!set.image[2] && d.own_last == &o[3] && d.own_last_gen == 5);

   map.own_report = NULL;
   CHECK(!f->settle(&d, &own, &set, &map, 0x3, 0x3, 0, 0, &tally));
}

/* A built load waits pending with its kind, its generation held from
 * then on, wanted once less, and built; a failed one is freed and its
 * generation failed */
static void t_own_load(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report = &report;
   retro_atomic_store_release_int(&report.released[0], 5);
   retro_atomic_store_release_int(&report.wanted[0], 2);
   f->load_built(&own, &o[0], 0, 4, true, true, false);
   CHECK(own.pending_count == 1 && own.pending[0].chain == &o[0]);
   CHECK(own.pending[0].gen == 4 && own.pending[0].nearest
         && own.pending[0].image && !own.pending[0].xr);
   CHECK(t_atomic(&report.released[0]) == 3);
   CHECK(t_atomic(&report.wanted[0]) == 1);
   CHECK(t_atomic(&report.built[0]) == 4);
   retro_atomic_store_release_int(&report.released[1], 1);
   f->load_built(&own, &o[1], 1, 3, false, false, true);
   CHECK(own.pending_count == 2 && own.pending[1].slot == 1
         && own.pending[1].xr);
   CHECK(t_atomic(&report.released[1]) == 1);
   CHECK(!t_atomic(&report.wanted[1]) && t_atomic(&report.built[1]) == 3);
   f->load_failed(&d, &own, &o[2], 2, 7);
   CHECK(d.own_freed == 1 && d.own_last == &o[2]);
   CHECK(t_atomic(&report.failed[2]) == 7 && own.pending_count == 2);
   own.report = NULL;
   f->load_failed(&d, &own, &o[3], 2, 8);
   CHECK(d.own_freed == 2 && t_atomic(&report.failed[2]) == 7);
}

/* The views, or the image screens, placed in a layout, blank too */
static void t_own_placed(const t_own_fns_t *f)
{
   video_views_layout_t l;
   memset(&l, 0, sizeof(l));
   l.num_placements          = 3;
   l.placements[0].view      = 0;
   l.placements[1].view      = 1;
   l.placements[1].flags     = VIDEO_VIEWS_PLACEMENT_IMAGE;
   l.placements[2].view      = 2;
   l.placements[2].flags     = VIDEO_VIEWS_PLACEMENT_BLANK;
   CHECK(f->placed(&l, false) == 0x5);
   CHECK(f->placed(&l, true) == 0x2);
}

/* Screens 2 and 3 drawn through chains in two 32x32 areas side by side:
 * screen 2 in the right one, then twice in the left; screen 3 in the
 * right one */
static void t_imaged_setup(video_views_layout_t *l, video_views_map_t *map,
      video_views_picks_t *picks)
{
   unsigned i;
   static const unsigned at[4][4] = {
      /* screen, area, x, y */
      { 2, 1, 32,  0 },
      { 2, 0,  8,  8 },
      { 3, 1, 48, 16 },
      { 2, 0, 16, 16 }
   };
   memset(l, 0, sizeof(*l));
   memset(map, 0, sizeof(*map));
   memset(picks, 0, sizeof(*picks));
   for (i = 0; i < 4; i++)
   {
      video_views_placement_t *p = &l->placements[i];
      p->view     = at[i][0];
      p->area     = at[i][1];
      p->flags    = VIDEO_VIEWS_PLACEMENT_IMAGE;
      p->dst.pos  = VIDEO_POS_PACK(at[i][2], at[i][3]);
      p->dst.dims = VIDEO_SCALE_PACK(16, 16);
   }
   l->num_placements = 4;
   l->num_areas      = 2;
   l->areas[0].dims  = VIDEO_SCALE_PACK(32, 32);
   l->areas[1].pos   = VIDEO_POS_PACK(32, 0);
   l->areas[1].dims  = VIDEO_SCALE_PACK(32, 32);
   for (i = 2; i < 4; i++)
   {
      picks->image[i]   = &image_objs[i];
      map->image_tex[i] = 77;
   }
}

/* @f's imaged into 64x32 if it gives the image screens fake's
 * draw_placements draws through a chain, each with that chain and its
 * first drawn rect, and NULL for the others; -1 if not */
static int t_imaged_drawn(const t_own_fns_t *f,
      const video_views_layout_t *l, const video_views_map_t *map,
      bool all_areas, const video_views_picks_t *picks)
{
   int i;
   unsigned s, imaged;
   unsigned drawn = 0;
   unsigned dims  = VIDEO_SCALE_PACK(64, 32);
   fake_drv_t d;
   fake_chain_t *views[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_SCREENS_MAX];
   memset(&d, 0, sizeof(d));
   memset(views, 0, sizeof(views));
   memset(rects, 0, sizeof(rects));
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      chains[s] = &t_own_objs[7];
   fake_map  = map;
   num_draws = 0;
   fake_vv_draw_placements(&d, &fake_ctx, l, views, all_areas, dims, picks,
         0, false);
   imaged = f->imaged(l, map, all_areas, dims, picks, chains, rects);
   for (i = 0; i < num_draws; i++)
   {
      unsigned bit = 1u << draws[i].view;
      if (draws[i].kind != 'I' || !draws[i].chain || (drawn & bit))
         continue;
      drawn |= bit;
      if (     chains[draws[i].view]      != draws[i].chain
            || rects[draws[i].view].pos  != draws[i].dst.pos
            || rects[draws[i].view].dims != draws[i].dst.dims)
         return -1;
   }
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      if (!(imaged & (1u << s)) && chains[s])
         return -1;
   return imaged == drawn ? (int)imaged : -1;
}

/* An image screen's chain runs for the placements draw_placements draws
 * through it: the first one sized for, none in an area left out,
 * without a picture or chain, blank or out of its area */
static void t_own_imaged(const t_own_fns_t *f)
{
   video_views_layout_t l;
   video_views_map_t map;
   video_views_picks_t picks;
   t_imaged_setup(&l, &map, &picks);
   CHECK(t_imaged_drawn(f, &l, &map, true, &picks) == 0xc);
   CHECK(t_imaged_drawn(f, &l, &map, false, &picks) == 0x4);
   map.image_tex[3] = 0;
   CHECK(t_imaged_drawn(f, &l, &map, true, &picks) == 0x4);
   map.image_tex[3] = 77;
   picks.image[3]   = NULL;
   CHECK(t_imaged_drawn(f, &l, &map, true, &picks) == 0x4);
   picks.image[3]         = &image_objs[3];
   l.placements[2].flags |= VIDEO_VIEWS_PLACEMENT_BLANK;
   CHECK(t_imaged_drawn(f, &l, &map, true, &picks) == 0x4);
   l.placements[2].flags   = VIDEO_VIEWS_PLACEMENT_IMAGE;
   l.placements[0].dst.pos = VIDEO_POS_PACK(96, 0);
   CHECK(t_imaged_drawn(f, &l, &map, true, &picks) == 0xc);
}

/* The wanted Same as Game image screens, not a file's, get chains from
 * the main preset, one a frame, the headset's with xr; one built is
 * kept. One that failed is not tried again. A file's chain held is
 * retired first, kept while refused. */
static void t_own_image_build(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   /* screen 1 is a file's */
   CHECK(   f->image_build(&d, &own, &set, &map, 0xe, true)
         && set.image[2] == &image_objs[2] && !set.image[1]
         && !set.image[3] && d.image_made == 1 && d.image_last_xr);
   CHECK(   f->image_build(&d, &own, &set, &map, 0xe, false)
         && set.image[3] == &image_objs[3] && d.image_made == 2
         && !d.image_last_xr);
   CHECK(!f->image_build(&d, &own, &set, &map, 0xe, false)
         && d.image_made == 2);

   map.own      &= ~0x1u;
   d.image_fails = 1;
   CHECK(   f->image_build(&d, &own, &set, &map, 0x1, false)
         && !set.image[0] && own.image_failed == 0x1);
   d.image_fails = 0;
   CHECK(!f->image_build(&d, &own, &set, &map, 0x1, false)
         && d.image_made == 3);

   set.image[3]      = &o[5];
   set.image_gen[3]  = 5;
   set.image_slot[3] = 2;
   d.own_refuses     = 1;
   CHECK(   f->image_build(&d, &own, &set, &map, 0x8, false)
         && set.image[3] == &o[5] && d.image_made == 3);
   d.own_refuses     = 0;
   CHECK(   f->image_build(&d, &own, &set, &map, 0x8, false)
         && d.own_last == &o[5] && d.own_last_gen == 5
         && set.image[3] == &image_objs[3]);
   CHECK(!set.image_gen[3] && !set.image_slot[3]);

   /* Left to a load: all that lack one named, asked for once, one from a
    * file let go, and what is built or failed not named. The headset's
    * are built here still. */
   memset(&d, 0, sizeof(d));
   memset(&own, 0, sizeof(own));
   memset(&set, 0, sizeof(set));
   memset(&map, 0, sizeof(map));
   d.images_later    = 1;
   own.image_failed  = 0x8;
   set.image[1]      = &image_objs[1];
   set.image_gen[1]  = 7;
   set.image[4]      = &image_objs[4];
   CHECK(!f->image_build(&d, &own, &set, &map, 0x1e, false)
         && !d.image_made && d.images_asked == 1 && own.image_later == 0x6
         && !set.image[1] && d.own_retired == 1);
   CHECK(!f->image_build(&d, &own, &set, &map, 0x10, false)
         && !own.image_later && d.images_asked == 1);
   CHECK(f->image_build(&d, &own, &set, &map, 0x2, true)
         && d.image_made == 1 && d.images_asked == 1);
}

/* Image screen 2's file chain across a Filter change, as a frame takes,
 * picks and settles: the chain the picks draw is kept, the filter set
 * at the draw where the stock draws set it; elsewhere it is not drawn,
 * the new filter's is wanted and it goes. */
static void t_own_image_filter(const t_own_fns_t *f)
{
   unsigned frame;
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   video_views_own_tally_t tally;
   video_views_layout_t l;
   video_views_picks_t picks;
   fake_drv_t d;
   fake_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   t_own(&map, 2, 2, 5);
   map.image        = 1u << 2;
   map.image_tex[2] = 77;
   memset(&l, 0, sizeof(l));
   l.placements[0].view     = 2;
   l.placements[0].flags    = VIDEO_VIEWS_PLACEMENT_IMAGE;
   l.placements[0].dst.dims = VIDEO_SCALE_PACK(16, 16);
   l.num_placements         = 1;
   l.num_areas              = 1;
   l.areas[0].dims          = VIDEO_SCALE_PACK(32, 32);
   set.image[2]      = &o[3];
   set.image_slot[2] = 2;
   set.image_gen[2]  = 5;
   map.nearest       = 1u << 2;
   for (frame = 0; frame < 2; frame++)
   {
      unsigned placed = f->placed(&l, true);
      CHECK(placed == 1u << 2);
      f->take(&d, &own, &set, &map, 0, placed);
      CHECK(f->pick(&d, &set, &map, &l, false, true,
               VIDEO_SCALE_PACK(32, 32), chains, rects, &picks));
      t_own_settle_run(f, &d, &own, &set, &map, picks.wanted, 0,
            picks.images_wanted, placed, &tally);
      if (picks.image[2])
         CHECK(set.image[2] == picks.image[2] && !d.own_retired);
      if (!f->at_draw)
         break;
      CHECK(picks.image[2] == &o[3] && !picks.images_wanted);
      CHECK(!tally.count[2] && tally.held[2] == 5);
      map.nearest = 0;
   }
   if (!f->at_draw)
      CHECK(   !picks.image[2] && !set.image[2] && d.own_retired == 1
            && tally.count[2] == 1 && (own.want_nearest & (1u << 2)));
}

static void t_own_frame(const t_own_fns_t *f, fake_drv_t *d,
      video_views_own_t *own, video_views_chains_t *set,
      const video_views_map_t *map, unsigned wanted, unsigned placed,
      video_views_own_tally_t *tally)
{
   CHECK(f->settle(d, own, set, map, wanted, placed, 0, 0, tally));
   f->templates(d, own, map, tally);
   f->release(d, own, map, tally);
}

/* Slots 0 and 1's templates, as views 0 and 1 want and hold chains:
 * the oldest want cloned, one clone a frame for every slot, the wants
 * spent; a template kept while the map names its generation, wanted or
 * not, held, never cloned, while it names an older generation or none;
 * dropped once it names its generation without a preset, or a newer
 * one. */
static void t_own_templates(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   video_views_own_tally_t tally;
   fake_drv_t d;
   fake_chain_t *o = t_own_objs;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   map.nearest    = 1u << 1;
   own.report     = &report;
   own.tpl[0]     = &t[0];
   own.tpl_gen[0] = 3;
   own.tpl[1]     = &t[1];
   own.tpl_gen[1] = 2;

   /* one clone a frame, the wants spent */
   t_own_frame(f, &d, &own, &set, &map, 0x3, 0x3, &tally);
   CHECK(d.own_cloned == 1 && d.clone_tpl == &t[0]);
   CHECK(   own.pending_count == 1 && own.pending[0].slot == 0
         && own.pending[0].gen == 3 && !own.pending[0].nearest);
   CHECK(!t_atomic(&report.wanted[0]) && !t_atomic(&report.wanted[1]));
   CHECK(tally.held[0] == 3 && tally.held[1] == 2);
   t_own_frame(f, &d, &own, &set, &map, 0x3, 0x3, &tally);
   CHECK(d.own_cloned == 2 && d.clone_tpl == &t[1]);
   CHECK(   own.pending_count == 2 && own.pending[1].slot == 1
         && own.pending[1].nearest);
   CHECK(!t_atomic(&report.wanted[1]) && t_atomic(&report.built[1]) == 2);

   /* kept while named, a chain of its generation held or not; dropped
    * once named without a preset */
   own.pending_count = 0;
   t_own_built(&set, 0, &o[0], 0, 3);
   t_own_frame(f, &d, &own, &set, &map, 0, 0x1, &tally);
   CHECK(own.tpl[0] == &t[0] && own.tpl[1] == &t[1] && !d.own_freed);
   CHECK(tally.held[1] == 2 && d.own_cloned == 2);
   map.own_preset[1] = NULL;
   t_own_frame(f, &d, &own, &set, &map, 0, 0x1, &tally);
   CHECK(own.tpl[0] == &t[0] && !own.tpl[1] && d.own_freed == 1);
   CHECK(d.own_last == &t[1] && !tally.held[1]);

   /* held, not cloned, on an older map or one naming none */
   map.own_gen[0] = 2;
   t_own_frame(f, &d, &own, &set, &map, 0x1, 0x1, &tally);
   CHECK(own.tpl[0] == &t[0] && tally.held[0] == 3 && d.own_cloned == 2);
   CHECK(t_atomic(&report.wanted[0]) == 1);
   set.own[0]     = NULL;
   map.own_gen[0] = 0;
   t_own_frame(f, &d, &own, &set, &map, 0x1, 0x1, &tally);
   CHECK(own.tpl[0] == &t[0] && tally.held[0] == 3 && d.own_cloned == 2);

   /* a newer generation named: dropped, though wanted */
   map.own_gen[0] = 4;
   t_own_frame(f, &d, &own, &set, &map, 0x1, 0x1, &tally);
   CHECK(!own.tpl[0] && d.own_freed == 2 && d.own_last == &t[0]);
   CHECK(!tally.held[0] && t_atomic(&report.wanted[0]) == 1);
}

/* A file first named while its screen is placed nowhere, then shown,
 * hidden and shown again: the template of its one load is kept, each
 * showing is cloned from it and no second load is asked for */
static void t_own_template_shown(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   video_views_own_tally_t tally;
   fake_drv_t d;
   unsigned round;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report = &report;
   CHECK(f->finalize(&d, &own, &t[1], 1, 2, true));
   t_own_frame(f, &d, &own, &set, &map, 0, 0, &tally);
   CHECK(own.tpl[1] == &t[1] && !own.pending_count && d.own_freed == 1);
   for (round = 0; round < 2; round++)
   {
      t_own_frame(f, &d, &own, &set, &map, 0x2, 0x2, &tally);
      CHECK(d.own_cloned == 2 + round && d.clone_tpl == &t[1]);
      CHECK(own.pending_count == 1 && !t_atomic(&report.wanted[1]));
      f->take(&d, &own, &set, &map, 0x2, 0);
      CHECK(set.own[1] && !own.pending_count);
      t_own_frame(f, &d, &own, &set, &map, 0, 0, &tally);
      CHECK(!set.own[1] && own.tpl[1] == &t[1] && tally.held[1] == 2);
      CHECK(!t_atomic(&report.wanted[1]) && d.own_freed == 1);
   }
}

/* A clone that can't be made fails its generation, once: its views
 * want no more and the template goes */
static void t_own_template_clone_fail(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   video_views_own_tally_t tally;
   fake_drv_t d;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report     = &report;
   own.tpl[0]     = &t[0];
   own.tpl_gen[0] = 3;
   d.clone_fails  = 1;
   t_own_frame(f, &d, &own, &set, &map, 0x1, 0x1, &tally);
   CHECK(d.clone_tpl == &t[0] && !own.pending_count);
   CHECK(t_atomic(&report.failed[0]) == 3);
   d.clone_tpl = NULL;
   f->take(&d, &own, &set, &map, 0x1, 0);
   t_own_frame(f, &d, &own, &set, &map, 0x1, 0x1, &tally);
   CHECK(!d.clone_tpl && !own.tpl[0] && d.own_last == &t[0]);
}

/* A load's template takes its slot's last one's place, its first clone
 * pending for the oldest want's filter and kind; with no clone, or no
 * room for one, it is freed and its generation failed. */
static void t_own_template_built(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report       = &report;
   own.want_nearest = 1u << 2;
   own.want_image   = 1u << 2;
   CHECK(f->template_built(&d, &own, &t[0], 2, 5));
   CHECK(   own.tpl[2] == &t[0] && own.tpl_gen[2] == 5
         && d.own_cloned == 1 && d.clone_tpl == &t[0] && !d.own_freed);
   CHECK(   own.pending_count == 1 && own.pending[0].slot == 2
         && own.pending[0].gen == 5 && own.pending[0].nearest
         && own.pending[0].image && !own.pending[0].xr);
   CHECK(t_atomic(&report.built[2]) == 5);
   CHECK(f->template_built(&d, &own, &t[1], 2, 6));
   CHECK(own.tpl[2] == &t[1] && own.tpl_gen[2] == 6);
   CHECK(d.own_freed == 1 && d.own_last == &t[0]);
   d.clone_fails = 1;
   CHECK(!f->template_built(&d, &own, &t[0], 2, 7));
   CHECK(own.tpl[2] == &t[1] && d.own_freed == 2 && d.own_last == &t[0]);
   CHECK(t_atomic(&report.failed[2]) == 7 && own.pending_count == 2);
   d.clone_fails     = 0;
   own.pending_count = VIDEO_VIEWS_OWN_PENDING;
   CHECK(!f->template_built(&d, &own, &t[0], 2, 8));
   CHECK(d.own_cloned == 2 && d.own_freed == 3);
   CHECK(t_atomic(&report.failed[2]) == 8 && own.tpl[2] == &t[1]);
}

/* A load's last step keeps a template views can draw, as
 * template_built; one they can't, or whose first clone can't be made,
 * is freed and its generation failed, the slot's last template kept */
static void t_own_finalize(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report = &report;
   CHECK(f->finalize(&d, &own, &t[0], 2, 5, true));
   CHECK(own.tpl[2] == &t[0] && own.tpl_gen[2] == 5 && !d.own_freed);
   CHECK(own.pending_count == 1 && t_atomic(&report.built[2]) == 5);
   CHECK(!f->finalize(&d, &own, &t[1], 2, 6, false));
   CHECK(own.tpl[2] == &t[0] && own.tpl_gen[2] == 5);
   CHECK(d.own_freed == 1 && d.own_last == &t[1] && d.own_cloned == 1);
   CHECK(own.pending_count == 1 && t_atomic(&report.failed[2]) == 6);
   CHECK(t_atomic(&report.built[2]) == 5);
   d.clone_fails = 1;
   CHECK(!f->finalize(&d, &own, &t[1], 2, 7, true));
   CHECK(own.tpl[2] == &t[0] && d.own_freed == 2 && d.own_last == &t[1]);
   CHECK(own.pending_count == 1 && t_atomic(&report.failed[2]) == 7);
}

/* A frame's settle with templates: a template's clone is claimed, not
 * freed by the release; the wants left are reported, and a generation
 * the driver holds (VV_OWN_HELD) is not released. Nothing without a
 * report. */
static void t_own_settle_templates(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   fake_chain_t *t = t_tpl_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   own.report     = &report;
   own.tpl[0]     = &t[0];
   own.tpl_gen[0] = 3;
   d.held_slot    = 1;
   d.held_gen     = 2;
   map.own_report = NULL;
   f->settle_templates(&d, &own, &set, &map, 0x3, 0x3, 0, 0);
   CHECK(!d.own_cloned && !own.pending_count && !own.want_since[0]);
   map.own_report = &report;
   f->settle_templates(&d, &own, &set, &map, 0x3, 0x3, 0, 0);
   CHECK(d.own_cloned == 1 && d.clone_tpl == &t[0] && !d.own_freed);
   CHECK(own.pending_count == 1 && own.pending[0].gen == 3);
   CHECK(!t_atomic(&report.wanted[0]) && t_atomic(&report.wanted[1]) == 1);
   CHECK(t_atomic(&report.released[0]) == 2);
   CHECK(t_atomic(&report.released[1]) == (f->held ? 1 : 2));
}

/* Teardown frees every own, image and pending chain and template */
static void t_own_clear(const t_own_fns_t *f)
{
   video_views_map_t map;
   video_views_chains_t set;
   video_views_own_t own;
   video_screen_shaders_report_t report;
   fake_drv_t d;
   unsigned i;
   fake_chain_t *o = t_own_objs;
   t_own_setup(&map, &set, &own, &report, &d);
   set.own[0]   = &o[0];
   set.own[1]   = &o[1];
   set.image[2] = &o[2];
   t_pend(&own, &o[3], 0, 3, false, false, false);
   t_pend(&own, &o[4], 1, 2, false, true, false);
   own.tpl[1]   = &t_tpl_objs[0];
   f->clear(&d, &own, &set);
   CHECK(d.own_freed == 6 && !own.pending_count);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      CHECK(!set.own[i]);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      CHECK(!set.image[i] && !own.tpl[i]);
}

/* A view placed in the layout, blank too, or with its screen in a screen
 * window from the first; windows' wants of the screens each holds */
static void test_views_windows(void)
{
   video_views_map_t map;
   video_views_layout_t layout;
   unsigned screens[RETRO_VIDEO_VIEWS_MAX];
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   int before = failures;
   memset(&map, 0, sizeof(map));
   memset(&layout, 0, sizeof(layout));
   memset(screens, 0, sizeof(screens));
   memset(wanted, 0, sizeof(wanted));
   map.num_views                = 3;
   map.views[1].screen          = 1;
   map.views[2].screen          = 2;
   layout.num_placements        = 1;
   layout.placements[0].flags   = VIDEO_VIEWS_PLACEMENT_BLANK;
   CHECK(fake_vv_views_placed(&map, &layout, NULL) == 0x1);
   screens[0] = 0x4;
   CHECK(fake_vv_views_placed(&map, &layout, screens) == 0x1);
   screens[2] = 0x4;
   CHECK(fake_vv_views_placed(&map, &layout, screens) == 0x5);
   wanted[0] = 0x7;
   wanted[2] = 0x6;
   CHECK(fake_vv_windows_wanted(&map, NULL, wanted) == 0);
   CHECK(fake_vv_windows_wanted(&map, screens, wanted) == 0x4);
   screens[1] = 0x2;
   wanted[1]  = 0x2;
   CHECK(fake_vv_windows_wanted(&map, screens, wanted) == 0x6);
   /* Image screens 2 and 3; window 1 holds screen 1, window 2 screen 2 */
   memset(wanted, 0, sizeof(wanted));
   map.image                    = 0xc;
   layout.placements[0].flags  |= VIDEO_VIEWS_PLACEMENT_IMAGE;
   layout.placements[0].view    = 3;
   CHECK(fake_vv_images_placed(&map, &layout, NULL) == 0x8);
   CHECK(fake_vv_images_placed(&map, &layout, screens) == 0xc);
   wanted[0] = 0x8;
   wanted[1] = 0x6;
   wanted[2] = 0x4;
   CHECK(fake_vv_windows_images_wanted(&map, NULL, wanted) == 0);
   CHECK(fake_vv_windows_images_wanted(&map, screens, wanted) == 0x4);
   map.unshaded                 = 0x4;
   CHECK(fake_vv_windows_images_wanted(&map, screens, wanted) == 0);
   if (failures != before)
      printf("  (views placed and windows' wants)\n");
}

static void test_own_bookkeeping(void)
{
   unsigned i;
   for (i = 0; i < sizeof(t_own_fns) / sizeof(t_own_fns[0]); i++)
   {
      int before = failures;
      t_own_placed(&t_own_fns[i]);
      t_own_take(&t_own_fns[i]);
      t_own_settle(&t_own_fns[i]);
      t_own_load(&t_own_fns[i]);
      t_own_imaged(&t_own_fns[i]);
      t_own_image_build(&t_own_fns[i]);
      t_own_image_filter(&t_own_fns[i]);
      t_own_templates(&t_own_fns[i]);
      t_own_template_built(&t_own_fns[i]);
      t_own_template_shown(&t_own_fns[i]);
      t_own_template_clone_fail(&t_own_fns[i]);
      t_own_finalize(&t_own_fns[i]);
      t_own_settle_templates(&t_own_fns[i]);
      t_own_clear(&t_own_fns[i]);
      if (failures != before)
         printf("  (own bookkeeping, %s instantiation)\n", t_own_fns[i].name);
   }
}

static void t_turn_rect_ccw(const video_views_rect_t *in,
      unsigned cdims, unsigned turn, video_views_rect_t *out)
{
   int cw = (int)VIDEO_SCALE_W(cdims);
   int ch = (int)VIDEO_SCALE_H(cdims);
   int x  = VIDEO_POS_X(in->pos);
   int y  = VIDEO_POS_Y(in->pos);
   int w  = (int)VIDEO_SCALE_W(in->dims);
   int h  = (int)VIDEO_SCALE_H(in->dims);
   *out = *in;
   switch (turn & 3u)
   {
      case 1:
         out->pos  = VIDEO_POS_PACK(y, ch - x - w);
         out->dims = VIDEO_SCALE_PACK(h, w);
         break;
      case 2:
         out->pos  = VIDEO_POS_PACK(cw - x - w, ch - y - h);
         break;
      case 3:
         out->pos  = VIDEO_POS_PACK(cw - y - h, x);
         out->dims = VIDEO_SCALE_PACK(h, w);
         break;
   }
}

static void t_place_in_area(const video_views_rect_t *r,
      unsigned cdims, const video_views_rect_t *area,
      video_views_rect_t *out)
{
   int rx    = VIDEO_POS_X(r->pos);
   int ry    = VIDEO_POS_Y(r->pos);
   double sx = (double)VIDEO_SCALE_W(area->dims) / VIDEO_SCALE_W(cdims);
   double sy = (double)VIDEO_SCALE_H(area->dims) / VIDEO_SCALE_H(cdims);
   int x0    = (int)floor(rx * sx + 0.5);
   int y0    = (int)floor(ry * sy + 0.5);
   int x1    = (int)floor((rx + (int)VIDEO_SCALE_W(r->dims)) * sx + 0.5);
   int y1    = (int)floor((ry + (int)VIDEO_SCALE_H(r->dims)) * sy + 0.5);
   out->pos  = VIDEO_POS_PACK(VIDEO_POS_X(area->pos) + x0,
         VIDEO_POS_Y(area->pos) + y0);
   out->dims = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
}

/* Compute window pixel at turned location corresponding to upright pixel
 * (ux, uy) within dst of a view of size (vw, vh). */
static void t_rot_pixel_in_dst(const video_views_rect_t *dst,
      unsigned vw, unsigned vh, unsigned turn,
      unsigned ux, unsigned uy, int *wx, int *wy)
{
   unsigned tw = (turn & 1u) ? vh : vw;
   unsigned th = (turn & 1u) ? vw : vh;
   unsigned tx = ux, ty = uy;
   int dw = (int)VIDEO_SCALE_W(dst->dims);
   int dh = (int)VIDEO_SCALE_H(dst->dims);
   switch (turn & 3u)
   {
      case 1: tx = uy; ty = vw - 1 - ux; break;
      case 2: tx = vw - 1 - ux; ty = vh - 1 - uy; break;
      case 3: tx = vh - 1 - uy; ty = ux; break;
   }
   *wx = VIDEO_POS_X(dst->pos) + (int)(((unsigned long)tx * (unsigned long)dw + (unsigned long)dw / 2) / tw);
   *wy = VIDEO_POS_Y(dst->pos) + (int)(((unsigned long)ty * (unsigned long)dh + (unsigned long)dh / 2) / th);
}

static void test_layout_rot_geometry(void)
{
   video_views_map_t map;
   video_views_layout_params_t p, pref;
   video_views_layout_t l, ref;
   unsigned turn, lay, swp, gap, integer, i;
   const unsigned gaps[2] = { 0, 8 };

   CHECK(sizeof(video_views_layout_t) == 1192);
   CHECK(offsetof(video_views_layout_t, placements) == 40);

   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   p.ratio          = 2.0f;
   p.small_position = VIDEO_SMALL_POSITION_RIGHT;
   for (turn = 1; turn <= 3; turn++)
   {
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_VERTICAL;
      p.gap             = 0;
      p.scale_integer   = false;
      map.integer       = 0;
      video_views_places(&map, NULL, p.screen_layout, false, 0);
      p.layout_rotation = turn;
      video_views_layout(&p, &l);
      CHECK(l.turn == turn && !l.has_stacks && l.num_placements == 2);
      if (turn == 1)
      {
         /* Fit 256x384 in 768x1024 -> scale 1024/384 -> (43,0 682x512) & (43,512 682x512). */
         CHECK(rect_is(&l.placements[0].dst,   0, 43, 512, 682));
         CHECK(rect_is(&l.placements[1].dst, 512, 43, 512, 682));
      }
      else if (turn == 2)
      {
         CHECK(rect_is(&l.placements[0].dst, 256, 384, 512, 384));
         CHECK(rect_is(&l.placements[1].dst, 256,   0, 512, 384));
      }
      else
      {
         CHECK(rect_is(&l.placements[0].dst, 512, 43, 512, 682));
         CHECK(rect_is(&l.placements[1].dst,   0, 43, 512, 682));
      }
   }

   for (turn = 0; turn < 8; turn++)
   {
      unsigned t = turn & 3u;
      unsigned fit_dims = (t & 1u)
         ? VIDEO_SCALE_PACK(768, 1024)
         : VIDEO_SCALE_PACK(1024, 768);
      for (lay = 0; lay < VIDEO_SCREEN_LAYOUT_LAST; lay++)
         for (swp = 0; swp < 2; swp++)
            for (gap = 0; gap < 2; gap++)
               for (integer = 0; integer < 2; integer++)
               {
                  map_ds(&map);
                  map.integer = integer ? 0x3u : 0u;
                  video_views_places(&map, NULL, lay, swp ? true : false, 0);
                  params_init(&p, &map, 1024, 768);
                  p.screen_layout   = lay;
                  p.ratio           = 2.0f;
                  p.small_position  = VIDEO_SMALL_POSITION_RIGHT_TOP;
                  p.gap             = gaps[gap];
                  p.scale_integer   = integer ? true : false;
                  p.layout_rotation = turn;
                  pref                 = p;
                  pref.dims            = fit_dims;
                  pref.layout_rotation = 0;
                  video_views_layout(&pref, &ref);
                  video_views_layout(&p, &l);
                  CHECK(l.turn == t && !l.has_stacks);
                  CHECK(l.num_placements == ref.num_placements);
                  for (i = 0; i < l.num_placements && i < ref.num_placements; i++)
                  {
                     video_views_rect_t want;
                     t_turn_rect_ccw(&ref.placements[i].dst, p.dims, t, &want);
                     CHECK(l.placements[i].view == ref.placements[i].view);
                     CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == 0);
                     CHECK(l.placements[i].dst.pos == want.pos
                           && l.placements[i].dst.dims == want.dims);
                  }
               }
   }
}

static void test_layout_rot_stereo(void)
{
   static const unsigned modes[5] = {
      VIDEO_STEREO_MODE_SBS_HALF,
      VIDEO_STEREO_MODE_SBS_FULL,
      VIDEO_STEREO_MODE_TOP_BOTTOM,
      VIDEO_STEREO_MODE_ANAGLYPH,
      VIDEO_STEREO_MODE_INTERLACED
   };
   video_views_map_t map;
   video_views_layout_params_t p, pref;
   video_views_layout_t l, l0, ref;
   unsigned m, t, i;

   map_3ds(&map);
   for (m = 0; m < 5; m++)
   {
      params_init(&p, &map, 1600, 960);
      p.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.stereo_mode   = modes[m];
      video_views_layout(&p, &l0);
      for (t = 1; t <= 3; t += 2)
      {
         unsigned cdims = (modes[m] == VIDEO_STEREO_MODE_SBS_FULL)
            ? l0.areas[0].dims : VIDEO_SCALE_PACK(1600, 960);
         unsigned fit_dims = VIDEO_SCALE_PACK(VIDEO_SCALE_H(cdims),
               VIDEO_SCALE_W(cdims));
         p.layout_rotation = t;
         video_views_layout(&p, &l);
         CHECK(l.turn == t && !l.has_stacks);
         CHECK(l.num_areas == l0.num_areas);
         CHECK(l.canvas_dims == l0.canvas_dims);
         CHECK(l.ui_dims == l0.ui_dims);
         CHECK(l.offscreen == l0.offscreen);
         CHECK(l.ui_per_eye == l0.ui_per_eye);
         CHECK(l.areas[0].pos == l0.areas[0].pos
               && l.areas[0].dims == l0.areas[0].dims);
         CHECK(l.areas[1].pos == l0.areas[1].pos
               && l.areas[1].dims == l0.areas[1].dims);
         params_init(&pref, &map, VIDEO_SCALE_W(fit_dims),
               VIDEO_SCALE_H(fit_dims));
         pref.screen_layout = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
         pref.stereo_mode   = VIDEO_STEREO_MODE_2D;
         video_views_layout(&pref, &ref);
         CHECK(l.num_placements == ref.num_placements * l.num_areas);
         for (i = 0; i < l.num_placements; i++)
         {
            video_views_rect_t turned, want;
            unsigned slot = i % ref.num_placements;
            unsigned area = l.placements[i].area;
            t_turn_rect_ccw(&ref.placements[slot].dst, cdims, t, &turned);
            t_place_in_area(&turned, cdims, &l.areas[area], &want);
            CHECK(l.placements[i].dst.pos == want.pos
                  && l.placements[i].dst.dims == want.dims);
            CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == 0);
         }
      }
   }
}

static void test_layout_rot_custom_vp(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_rect_t vp;
   uint32_t pos;
   unsigned t, lay;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   vp.pos  = VIDEO_POS_PACK(120, 40);
   vp.dims = VIDEO_SCALE_PACK(640, 480);

   /* 1-screen map and DS SINGLE with custom_vp: unturned rect, turned content & touch */
   for (lay = 0; lay < 2; lay++)
   {
      map_ds(&map);
      if (lay == 0)
      {
         map.num_views   = 1;
         map.num_screens = 1;
      }
      for (t = 1; t <= 3; t++)
      {
         int wx, wy;
         params_init(&p, &map, 1024, 768);
         p.screen_layout   = (lay == 0) ? VIDEO_SCREEN_LAYOUT_VERTICAL
            : VIDEO_SCREEN_LAYOUT_SINGLE;
         p.custom_vp       = &vp;
         p.layout_rotation = t;
         video_views_layout(&p, &l);
         CHECK(l.num_placements == 1 && l.turn == t && !l.has_stacks);
         CHECK(rect_is(&l.placements[0].dst, 120, 40, 640, 480));
         CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == 0);
         t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, t, 20, 10, &wx, &wy);
         CHECK(video_views_map_point(&l, &map, frame, wx, wy, true, &pos));
         CHECK(abs(VIDEO_POS_X(pos) - (-27646)) <= 600);
         CHECK(abs(VIDEO_POS_Y(pos) - (-31060)) <= 600);
      }
   }

   /* Plain inset over a custom_vp root: root stays unturned, inset anchor rotates */
   map_ds_inset(&map);
   params_init(&p, &map, 1024, 768);
   p.custom_vp       = &vp;
   p.layout_rotation = 1;
   video_views_layout(&p, &l);
   CHECK(l.num_placements == 2 && l.turn == 1 && !l.has_stacks);
   CHECK(rect_is(&l.placements[0].dst, 120, 40, 640, 480));
   CHECK(VIDEO_POS_X(l.placements[1].dst.pos) >= 120 + 320);
   CHECK(VIDEO_POS_Y(l.placements[1].dst.pos) == 40);

   /* Stacked SINGLE root with right-half bezel layer and custom_vp at turn=1:
    * root stays unturned, bezel rotates to top half, touch undoes turn. */
   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x      = 0.5f;
   t_dsl_screens[3].y      = 0.0f;
   t_dsl_screens[3].width  = 0.5f;
   t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   t_arrange_run(&a);
   params_init(&p, &a.map, 1024, 768);
   p.screen_layout   = VIDEO_SCREEN_LAYOUT_SINGLE;
   p.custom_vp       = &vp;
   p.layout_rotation = 1;
   video_views_layout(&p, &l);
   CHECK(l.has_stacks && l.turn == 1 && l.num_placements == 2);
   CHECK(rect_is(&l.placements[0].dst, 120, 40, 640, 480));
   CHECK(rect_is(&l.placements[1].dst, 120, 40, 640, 240));
   CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == 1);
   CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags) == 1);
   {
      int wx, wy;
      t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, 1, 20, 10, &wx, &wy);
      CHECK(video_views_map_point(&l, &a.map, frame, wx, wy, true, &pos));
      CHECK(abs(VIDEO_POS_X(pos) - (-27646)) <= 600);
      CHECK(abs(VIDEO_POS_Y(pos) - (-31060)) <= 600);
   }
}

static void test_layout_rot_image(void)
{
   video_views_map_t map;
   video_views_layout_params_t p, pref;
   video_views_layout_t l, ref;
   unsigned t, i;

   map_dsi(&map);
   for (t = 1; t <= 3; t++)
   {
      unsigned fit_dims = (t & 1u)
         ? VIDEO_SCALE_PACK(768, 1024)
         : VIDEO_SCALE_PACK(1024, 768);
      params_init(&p, &map, 1024, 768);
      p.rotation        = 1;
      p.layout_rotation = t;
      pref                 = p;
      pref.dims            = fit_dims;
      pref.layout_rotation = 0;
      video_views_layout(&pref, &ref);
      video_views_layout(&p, &l);
      CHECK(l.turn == t && !l.has_stacks && l.num_placements == 3);
      for (i = 0; i < 3; i++)
      {
         video_views_rect_t want, back;
         double fw, fh;
         t_turn_rect_ccw(&ref.placements[i].dst, p.dims, t, &want);
         CHECK(rect_is(&l.placements[i].dst,
                  VIDEO_POS_X(want.pos), VIDEO_POS_Y(want.pos),
                  VIDEO_SCALE_W(want.dims), VIDEO_SCALE_H(want.dims)));
         CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == 0);
         t_turn_rect_ccw(&l.placements[i].dst, fit_dims, (4u - t) & 3u, &back);
         fw = VIDEO_SCALE_W(back.dims);
         fh = VIDEO_SCALE_H(back.dims);
         if (l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
            CHECK(fabs(fw / fh - 48.0 / 32.0) < 0.05);
         else
            CHECK(fabs(fw / fh - 192.0 / 256.0) < 0.05);
      }
   }

   /* Image inset over Top with video_rotation=1 and layout_rotation=1..3 */
   map_dsi_inset(&map);
   for (t = 1; t <= 3; t++)
   {
      unsigned fit_dims = (t & 1u)
         ? VIDEO_SCALE_PACK(768, 1024)
         : VIDEO_SCALE_PACK(1024, 768);
      params_init(&p, &map, 1024, 768);
      p.rotation        = 1;
      p.layout_rotation = t;
      pref                 = p;
      pref.dims            = fit_dims;
      pref.layout_rotation = 0;
      video_views_layout(&pref, &ref);
      video_views_layout(&p, &l);
      CHECK(l.turn == t && !l.has_stacks && l.num_placements == 2);
      for (i = 0; i < 2; i++)
      {
         video_views_rect_t want;
         t_turn_rect_ccw(&ref.placements[i].dst, p.dims, t, &want);
         CHECK(rect_is(&l.placements[i].dst,
                  VIDEO_POS_X(want.pos), VIDEO_POS_Y(want.pos),
                  VIDEO_SCALE_W(want.dims), VIDEO_SCALE_H(want.dims)));
         CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == 0);
      }
   }
}

static void test_layout_rot_stacks(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[4];
   struct retro_video_screen scr[5];
   video_views_layout_params_t p, pref;
   video_views_layout_t l, ref;
   unsigned t, i;
   uint32_t pos;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   /* UPRIGHT root 0 with bezel layer 3, non-stacked sibling root 1,
    * stacked inset 2 (with layer 4), and non-stacked inset check below. */
   memset(scr, 0, sizeof(scr));
   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(0,   0, 128,  96, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   scr[0].name  = "Top";
   scr[0].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
   scr[1].name  = "Bottom";
   scr[2].name  = "Inset";
   scr[2].show  = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
   scr[2].base  = 0;
   scr[2].size  = 0.25f;
   scr[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT;
   scr[3].name  = "Bezel";
   scr[3].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[3].base  = 0;
   scr[3].blend = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   scr[3].z     = 1;
   scr[3].x     = -0.25f;
   scr[3].y     = 0.0f;
   scr[3].width = 1.25f;
   scr[3].height = 1.0f;
   scr[3].image = &t_dsi_image;
   scr[4].name  = "InsetGel";
   scr[4].show  = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[4].base  = 2;
   scr[4].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   scr[4].z     = 1;
   scr[4].image = &t_dsl_image;
   t_dsi_image.data   = t_dsi_pixels;
   t_dsi_image.width  = 48;
   t_dsi_image.height = 32;
   t_dsi_image.pitch  = 48 * sizeof(uint32_t);
   t_dsi_image.format = RETRO_PIXEL_FORMAT_XRGB8888;
   t_dsi_image.aspect_ratio = 0.0f;
   t_dsl_image        = t_dsi_image;
   memset(&in, 0, sizeof(in));
   in.views       = v;
   in.num_views   = 3;
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens     = scr;
   in.num_screens = 5;

   t_arrange_begin(&a, 5);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY | VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_user(&a, 2, "over:1");
   t_arrange_run(&a);
   for (t = 1; t <= 3; t++)
   {
      unsigned fit_dims = (t & 1u)
         ? VIDEO_SCALE_PACK(600, 800)
         : VIDEO_SCALE_PACK(800, 600);
      params_init(&p, &a.map, 800, 600);
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.rotation        = 1;
      p.core_rotation   = 1;
      p.layout_rotation = t;
      pref                 = p;
      pref.dims            = fit_dims;
      pref.layout_rotation = 0;
      video_views_layout(&pref, &ref);
      video_views_layout(&p, &l);
      CHECK(l.has_stacks && l.turn == t && l.num_placements == ref.num_placements);
      CHECK(l.num_placements == 5);
      for (i = 0; i < l.num_placements && i < ref.num_placements; i++)
      {
         video_views_rect_t want;
         unsigned want_turn;
         t_turn_rect_ccw(&ref.placements[i].dst, p.dims, t, &want);
         /* Stacks round after turning double frects, so an exact .5 edge
          * can land 1px higher than turning the already-rounded ref rect. */
         CHECK(abs(VIDEO_POS_X(l.placements[i].dst.pos)
                     - VIDEO_POS_X(want.pos)) <= 1
               && abs(VIDEO_POS_Y(l.placements[i].dst.pos)
                     - VIDEO_POS_Y(want.pos)) <= 1
               && VIDEO_SCALE_W(l.placements[i].dst.dims)
                     == VIDEO_SCALE_W(want.dims)
               && VIDEO_SCALE_H(l.placements[i].dst.dims)
                     == VIDEO_SCALE_H(want.dims));
         want_turn = (VIDEO_VIEWS_PLACEMENT_TURN(ref.placements[i].flags) + t) & 3u;
         CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == want_turn);
      }
      /* Root 0 is UPRIGHT (core_turn=0, user_turn=0) -> turn = t.
       * Sibling root 1 is non-stacked (rotation=1) -> turn = (1 + t) & 3u.
       * Stacked inset 2 has STACK_ROOT | INSET -> turn = (1 + t) & 3u. */
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == t);
      CHECK((l.placements[2].flags & (VIDEO_VIEWS_PLACEMENT_INSET
                  | VIDEO_VIEWS_PLACEMENT_STACK_ROOT))
            == (VIDEO_VIEWS_PLACEMENT_INSET | VIDEO_VIEWS_PLACEMENT_STACK_ROOT));
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[2].flags) == ((1u + t) & 3u));
      CHECK(!(l.placements[4].flags & VIDEO_VIEWS_PLACEMENT_INSET));
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[4].flags) == ((1u + t) & 3u));
   }

   /* Non-stacked inset on the stacks path keeps PLACEMENT_TURN == 0. */
   in.num_screens = 4;
   t_arrange_begin(&a, 4);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
      | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY | VIDEO_VIEWS_CAP_UPRIGHT;
   t_arrange_user(&a, 2, "over:1");
   t_arrange_run(&a);
   for (t = 1; t <= 3; t++)
   {
      params_init(&p, &a.map, 800, 600);
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.rotation        = 1;
      p.core_rotation   = 1;
      p.layout_rotation = t;
      video_views_layout(&p, &l);
      CHECK(l.has_stacks && l.turn == t && l.num_placements == 4);
      CHECK((l.placements[2].flags & VIDEO_VIEWS_PLACEMENT_INSET) != 0);
      CHECK(!(l.placements[2].flags & (VIDEO_VIEWS_PLACEMENT_STACK_ROOT
                  | VIDEO_VIEWS_PLACEMENT_LAYER)));
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[2].flags) == 0);
   }

   /* Shared crop (PLACEMENT_CUT) at layout_rotation = 1, 2, 3. */
   t_arrange_begin(&a, 4);
   t_dsl(&in);
   t_dsl_screens[3].x      = 0.5f;
   t_dsl_screens[3].y      = 0.0f;
   t_dsl_screens[3].width  = 64.0f;
   t_dsl_screens[3].height = 1.0f;
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY;
   t_arrange_user(&a, 2, VIDEO_WINDOW_DISPLAY_OFF);
   a.global[0].integer = a.global[1].integer = VIDEO_SCREEN_INTEGER_ON;
   t_arrange_run(&a);
   for (t = 1; t <= 3; t++)
   {
      unsigned fit_dims = (t & 1u)
         ? VIDEO_SCALE_PACK(300, 400)
         : VIDEO_SCALE_PACK(400, 300);
      params_init(&p, &a.map, 400, 300);
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.layout_rotation = t;
      pref                 = p;
      pref.dims            = fit_dims;
      pref.layout_rotation = 0;
      video_views_layout(&pref, &ref);
      video_views_layout(&p, &l);
      CHECK(l.has_stacks && l.turn == t && l.num_placements == 3);
      for (i = 0; i < 3; i++)
      {
         video_views_rect_t want;
         t_turn_rect_ccw(&ref.placements[i].dst, p.dims, t, &want);
         CHECK(rect_is(&l.placements[i].dst,
                  VIDEO_POS_X(want.pos), VIDEO_POS_Y(want.pos),
                  VIDEO_SCALE_W(want.dims), VIDEO_SCALE_H(want.dims)));
         CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[i].flags) == t);
         CHECK((l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_CUT)
               == (ref.placements[i].flags & VIDEO_VIEWS_PLACEMENT_CUT));
         if (l.placements[i].flags & VIDEO_VIEWS_PLACEMENT_CUT)
         {
            /* pl->src is in turned source space, so it rotates CCW by t. */
            float sx = ref.placements[i].src.x;
            float sy = ref.placements[i].src.y;
            float sw = ref.placements[i].src.width;
            float sh = ref.placements[i].src.height;
            float wx = sx, wy = sy, ww = sw, wh = sh;
            switch (t)
            {
               case 1:
                  wx = sy; wy = 1.0f - sx - sw; ww = sh; wh = sw;
                  break;
               case 2:
                  wx = 1.0f - sx - sw; wy = 1.0f - sy - sh;
                  break;
               case 3:
                  wx = 1.0f - sy - sh; wy = sx; ww = sh; wh = sw;
                  break;
            }
            CHECK(fabs(l.placements[i].src.x - wx) < 1e-5);
            CHECK(fabs(l.placements[i].src.y - wy) < 1e-5);
            CHECK(fabs(l.placements[i].src.width - ww) < 1e-5);
            CHECK(fabs(l.placements[i].src.height - wh) < 1e-5);
         }
      }
      {
         int wx, wy;
         /* Source (128, 96) is at the visible centre of Top (150x192 cell, unclipped vertically). */
         t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, t, 128, 96, &wx, &wy);
         CHECK(video_views_map_point(&l, &a.map, frame, wx, wy, true, &pos));
         CHECK(abs(VIDEO_POS_X(pos) - 128) <= 600);
         CHECK(abs(VIDEO_POS_Y(pos) - (-16341)) <= 600);
      }
   }
}

static void test_layout_rot_cancel(void)
{
   static t_arrange_t a;
   struct retro_video_views in;
   struct retro_video_view v[3];
   struct retro_video_screen scr[4];
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t l;
   uint32_t pos, base_root = 0, base_sib = 0, base_inset = 0;
   unsigned t;
   int wx, wy;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   /* Plain path: core_rotation=1, layout_rotation=0 does NOT undo core_rotation;
    * layout_rotation=3 (net 0) undoes 3, matching layout_rotation alone. */
   map_ds(&map);
   params_init(&p, &map, 1024, 768);
   p.rotation        = 1;
   p.core_rotation   = 1;
   p.layout_rotation = 0;
   video_views_layout(&p, &l);
   CHECK(!l.has_stacks && l.turn == 0);
   CHECK(video_views_map_point(&l, &map, frame,
            VIDEO_POS_X(l.placements[0].dst.pos) + 10,
            VIDEO_POS_Y(l.placements[0].dst.pos) + 10, true, &pos));
   CHECK(VIDEO_POS_X(pos) < -25000 && VIDEO_POS_Y(pos) < -25000);

   p.layout_rotation = 3;
   video_views_layout(&p, &l);
   CHECK(!l.has_stacks && l.turn == 3);
   CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == 0);
   t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, 3, 20, 10, &wx, &wy);
   CHECK(video_views_map_point(&l, &map, frame, wx, wy, true, &pos));
   CHECK(abs(VIDEO_POS_X(pos) - (-27646)) <= 600);
   CHECK(abs(VIDEO_POS_Y(pos) - (-31060)) <= 600);

   /* Stacks path: stacked root 0 (with bezel layer 3), non-stacked sibling root 1,
    * non-stacked inset 2. core_rotation=1, rotation=1, layout_rotation=0..3. */
   memset(scr, 0, sizeof(scr));
   v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   v[2] = mkview(0,   0, 128,  96, 2, RETRO_VIDEO_VIEW_EYE_NONE);
   scr[0].name   = "Top";
   scr[1].name   = "Bottom";
   scr[2].name   = "Inset";
   scr[2].show   = RETRO_VIDEO_SCREEN_SHOW_OVER;
   scr[2].base   = 0;
   scr[2].size   = 0.25f;
   scr[2].anchor = RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT;
   scr[3].name   = "Bezel";
   scr[3].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[3].base   = 0;
   scr[3].blend  = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   scr[3].z      = 1;
   scr[3].image  = &t_dsi_image;
   t_dsi_image.data         = t_dsi_pixels;
   t_dsi_image.width        = 48;
   t_dsi_image.height       = 32;
   t_dsi_image.pitch        = 48 * sizeof(uint32_t);
   t_dsi_image.format       = RETRO_PIXEL_FORMAT_XRGB8888;
   t_dsi_image.aspect_ratio = 0.0f;
   memset(&in, 0, sizeof(in));
   in.views       = v;
   in.num_views   = 3;
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens     = scr;
   in.num_screens = 4;
   t_arrange_begin(&a, 4);
   CHECK(video_views_validate_map(&in, &a.map, &a.scr));
   a.map.stack.caps = RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA;
   t_arrange_run(&a);

   for (t = 0; t <= 3; t++)
   {
      unsigned eff = (1u + t) & 3u;
      params_init(&p, &a.map, 800, 600);
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_HORIZONTAL;
      p.rotation        = 1;
      p.core_rotation   = 1;
      p.layout_rotation = t;
      video_views_layout(&p, &l);
      CHECK(l.has_stacks && l.turn == t && l.num_placements == 4);
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[0].flags) == eff);
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[1].flags) == eff);
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[2].flags) == 0);
      CHECK(VIDEO_VIEWS_PLACEMENT_TURN(l.placements[3].flags) == eff);

      /* Stacked root 0: continuous across t=0..3 including net 0 at t=3. */
      t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, eff, 20, 10, &wx, &wy);
      CHECK(video_views_map_point(&l, &a.map, frame, wx, wy, true, &pos));
      if (t == 0)
         base_root = pos;
      else
      {
         CHECK(abs(VIDEO_POS_X(pos) - VIDEO_POS_X(base_root)) <= 600);
         CHECK(abs(VIDEO_POS_Y(pos) - VIDEO_POS_Y(base_root)) <= 600);
      }

      /* Non-stacked sibling root 1: continuous across t=0..3 including net 0 at t=3. */
      t_rot_pixel_in_dst(&l.placements[3].dst, 256, 192, eff, 20, 10, &wx, &wy);
      CHECK(video_views_map_point(&l, &a.map, frame, wx, wy, true, &pos));
      if (t == 0)
         base_sib = pos;
      else
      {
         CHECK(abs(VIDEO_POS_X(pos) - VIDEO_POS_X(base_sib)) <= 600);
         CHECK(abs(VIDEO_POS_Y(pos) - VIDEO_POS_Y(base_sib)) <= 600);
      }

      /* Non-stacked inset 2: undoes only layout_rotation (t), never core_rotation. */
      t_rot_pixel_in_dst(&l.placements[2].dst, 128, 96, t, 10, 5, &wx, &wy);
      CHECK(video_views_map_point(&l, &a.map, frame, wx, wy, true, &pos));
      if (t == 0)
         base_inset = pos;
      else
      {
         CHECK(abs(VIDEO_POS_X(pos) - VIDEO_POS_X(base_inset)) <= 1000);
         CHECK(abs(VIDEO_POS_Y(pos) - VIDEO_POS_Y(base_inset)) <= 1000);
      }
   }

   /* Clipped non-stacked sibling root with net 0 (TURN == 0, CUT set). */
   memset(&l, 0, sizeof(l));
   l.has_stacks     = true;
   l.turn           = 3;
   l.num_placements = 1;
   l.placements[0].view       = 0;
   l.placements[0].flags      = VIDEO_VIEWS_PLACEMENT_CUT;
   l.placements[0].dst.pos    = VIDEO_POS_PACK(0, 0);
   l.placements[0].dst.dims   = VIDEO_SCALE_PACK(100, 100);
   l.placements[0].src.x      = 0.5f;
   l.placements[0].src.y      = 0.0f;
   l.placements[0].src.width  = 0.5f;
   l.placements[0].src.height = 1.0f;
   CHECK(video_views_map_point(&l, &map, frame, 0, 0, true, &pos));
   CHECK(VIDEO_POS_X(pos) >= -200 && VIDEO_POS_X(pos) <= 200);
   CHECK(VIDEO_POS_Y(pos) == -0x7fff);
}

static void test_layout_rot_touch(void)
{
   video_views_map_t map, sub;
   video_views_layout_params_t p;
   video_views_layout_t l;
   video_views_touch_t touch;
   unsigned index[RETRO_VIDEO_VIEWS_MAX];
   unsigned t, i;
   unsigned frame = VIDEO_SCALE_PACK(256, 384);

   /* Hybrid: both copies of screen 0 undo layout_rotation. */
   map_ds(&map);
   for (t = 0; t <= 3; t++)
   {
      unsigned copies = 0;
      params_init(&p, &map, 1024, 768);
      p.screen_layout   = VIDEO_SCREEN_LAYOUT_HYBRID;
      p.ratio           = 2.0f;
      p.layout_rotation = t;
      video_views_layout(&p, &l);
      CHECK(l.turn == t && !l.has_stacks);
      for (i = 0; i < l.num_placements; i++)
      {
         int wx, wy;
         uint32_t pos;
         if (l.placements[i].view != 0)
            continue;
         copies++;
         t_rot_pixel_in_dst(&l.placements[i].dst, 256, 192, t, 20, 10, &wx, &wy);
         CHECK(video_views_map_point(&l, &map, frame, wx, wy, true, &pos));
         CHECK(abs(VIDEO_POS_X(pos) - (-27646)) <= 900);
         CHECK(abs(VIDEO_POS_Y(pos) - (-31060)) <= 900);
      }
      CHECK(copies == 2);
   }

   /* Wii U video_views_touch_publish / video_views_touch_point. */
   CHECK(video_views_select_screens(&map, 0x2, &sub, index));
   memset(&touch, 0, sizeof(touch));
   for (t = 0; t <= 3; t++)
   {
      int wx, wy, tx, ty;
      int16_t rx = 0, ry = 0;
      params_init(&p, &sub, 400, 240);
      p.stereo_mode     = VIDEO_STEREO_MODE_2D;
      p.layout_rotation = t;
      video_views_layout(&p, &l);
      video_views_touch_publish(&touch, &map, &l, index, p.dims, frame);
      CHECK(touch.turn == t);
      t_rot_pixel_in_dst(&l.placements[0].dst, 256, 192, t, 20, 10, &wx, &wy);
      tx = (int)((long)wx * 0xfffeL / 400L - 0x7fffL);
      ty = (int)((long)wy * 0xfffeL / 240L - 0x7fffL);
      CHECK(video_views_touch_point(&touch, tx, ty, &rx, &ry));
      CHECK(abs(rx - (-27646)) <= 900);
      CHECK(abs(ry - 1705) <= 900);
      CHECK(video_views_touch_point(&touch, -0x7fff, -0x7fff, &rx, &ry));
      if (VIDEO_POS_X(l.placements[0].dst.pos) > 0
            || VIDEO_POS_Y(l.placements[0].dst.pos) > 0)
         CHECK(rx == -0x8000 && ry == -0x8000);
   }
   video_views_touch_publish(&touch, NULL, NULL, NULL, 0, 0);
   CHECK(touch.turn == 0);
}

int main(void)
{
   test_screen_defaults();
   test_screen_normalize();
   test_validate();
   test_frame_helpers();
   test_split();
   test_snapshot_image();
   test_eye_pair();
   test_select_screens_roots();
   test_screens_full();
   test_screens_absent_flag();
   test_screens_old_struct();
   test_screens_refused();
   test_screens_image();
   test_screens_image_refused();
   test_screens_image_left_out();
   test_screens_layer();
   test_screens_layer_refused();
   test_screens_accepted();
   test_screens_names();
   test_screens_select_masks();
   test_select_screens_left_out();
   test_blend();
   test_cpu_compose();
   test_cpu_draw_blank();
   test_cpu_draw_blank_inset();
   test_cpu_clear_around();
   test_cpu_compose_over();
   test_layout_copy();
   test_cpu_scale_none();
   test_cpu_own_size();
   test_cpu_scaled_cut();
   test_cpu_eyes(VIDEO_STEREO_MODE_INTERLACED);
   test_cpu_eyes(VIDEO_STEREO_MODE_ANAGLYPH);
   test_cpu_anaglyph();
   test_cpu_translucent();
   test_views_cpu_odd_rot_scale();
   test_cut_source();
   test_touch();
   test_layout_screens();
   test_layout_auto();
   test_layout_same();
   test_layout_stereo();
   test_layout_one_screen();
   test_clip();
   test_map_point();
   test_session_cells();
   test_session_merge();
   test_session_point();
   test_layout_session();
   test_ui_point();
   test_pick_chains();
   test_pick_chains_per_view();
   test_pick_chains_preset_failed();
   test_pick_chains_stereo();
   test_pick_chains_stock_filter();
   test_pick_chains_plain();
   test_pick_chains_own_pending();
   test_pick_chains_own_failed();
   test_pick_chains_own_filter();
   test_pick_chains_images();
   test_sync_params_preset_only();
   test_draw_placements();
   test_draw_placements_direct_mask();
   test_draw_placements_blank();
   test_draw_placements_alpha();
   test_draw_placements_fill();
   test_draw_placements_no_hooks();
   test_targets();
   test_ui_helpers();
   test_screen_api();
   test_layout_viewless();
   test_layout_left_out();
   test_layout_blank();
   test_layout_rotated_nonsquare();
   test_layout_shown_sized();
   test_extent_view_rule();
   test_extent_base_size();
   test_extent_chain_cycle();
   test_extent_torn_base();
   test_extent_image();
   test_extent_image_left_out();
   test_layout_extent_underflow();
   test_inset_anchors();
   test_inset_shrink();
   test_layout_inset();
   test_layout_inset_rules();
   test_layout_inset_exclude();
   test_layout_inset_order();
   test_layout_inset_alpha();
   test_layout_inset_stereo();
   test_layout_inset_rotated();
   test_layout_inset_integer();
   test_layout_image_root();
   test_layout_image_sized();
   test_layout_image_inset();
   test_layout_image_alone();
   test_layout_image_stereo();
   test_layout_image_view_index();
   test_layout_view_over_image();
   test_select_screens_image();
   test_touch_publish_image();
   test_map_point_image_inset();
   test_map_point_image_root();
   test_draw_placements_image();
   test_stack_draw();
   test_draw_placements_image_no_hook();
   test_roots_with_insets();
   test_select_screens_screen0_inset();
   test_places();
   test_places_three();
   test_tv_split();
   test_next_layout();
   test_layout_swap();
   test_layout_large();
   test_layout_large_integer();
   test_layout_large_unlike();
   test_layout_large_group();
   test_layout_hybrid();
   test_layout_single();
   test_layout_swap_large();
   test_layout_gap();
   test_layout_small_size();
   test_layout_gap_integer();
   test_layout_gap_tiny();
   test_select_screens_swap();
   test_select_screens_emphasis();
   test_map_point_inset();
   test_map_point_inset_no_input();
   test_map_point_inset_tie();
   test_map_point_inset_rotated();
   test_touch_point_inset();
   test_touch_point_inset_rotated();
   test_map_point_no_input();
   test_map_point_blank();
   test_touch_no_input();
   test_point_no_input();
   test_names_box();
   test_prefs_resolve_order();
   test_prefs_resolve_over();
   test_prefs_over_value();
   test_prefs_resolve_fields();
   test_resolve_shader();
   test_resolve_filter();
   test_resolve_integer();
   test_arrange_masks();
   test_prefs_set();
   test_prefs_set_new_bits();
   test_prefs_key();
   test_layout_prefs();
   test_layout_pref_valid();
   test_emphasis_hold();
   test_arrange_core_over();
   test_arrange_user_values();
   test_arrange_user_over();
   test_arrange_user_over_invalid();
   test_arrange_flatten();
   test_arrange_mutual();
   test_arrange_user_wins();
   test_arrange_base_left_out();
   test_arrange_blank_inset();
   test_arrange_shown_sized();
   test_arrange_images_off();
   test_arrange_rules_out();
   test_arrange_layer();
   test_stack_bounds();
   test_stack_turns();
   test_stack_layout();
   test_stack_insets();
   test_stack_stereo();
   test_placements_limit();
   test_stack_shared_crop();
   test_stack_narrow_cells();
   test_stack_image_integer_turn();
   test_stack_cropped_over();
   test_stack_wide_stereo();
   test_stack_input();
   test_map_point_cut_nonbinary();
   test_stack_members_over_root();
   test_arrange_layer_order();
   test_resolve_layer();
   test_arrange_upright();
   test_arrange_integer();
   test_layout_integer_alone();
   test_layout_integer_shared();
   test_layout_integer_inset();
   test_layout_integer_window();
   test_layout_integer_no_screens();
   test_own_bookkeeping();
   test_views_windows();
   test_layout_rot_geometry();
   test_layout_rot_stereo();
   test_layout_rot_custom_vp();
   test_layout_rot_image();
   test_layout_rot_stacks();
   test_layout_rot_cancel();
   test_layout_rot_touch();

   if (failures)
   {
      printf("video_views: FAILED (%d)\n", failures);
      return 1;
   }
   printf("video_views: ok\n");
   return 0;
}
