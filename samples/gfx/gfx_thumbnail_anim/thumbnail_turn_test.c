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

/* A turned thumbnail's draw: on a display that takes strips the quad
 * fills the fitted rectangle of the turned picture, and each corner
 * samples the texture where the turn puts it; on one that does not,
 * and unturned, the draw is the plain quad. */

#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>

#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_thumbnail.h"
#include "../../../gfx/gfx_media_controls.h"

extern void *gt_disp;
extern void (*gt_draw_hook)(void *dispctx, void *draw, void *data,
      unsigned video_dims);

#define TURN_VW 400
#define TURN_VH 200

static math_matrix_4x4 turn_mvp;
static unsigned turn_lookups, turn_borrows;
static void *turn_get_mvp(void *data)
{
   (void)data;
   turn_lookups++;
   return &turn_mvp;
}

static float turn_colors[2][16];
static int   turn_draws;
static bool  turn_has_vertex;
static float turn_vertex[8];
static float turn_uv[8];
static unsigned turn_pos;
static unsigned turn_dims;

static void turn_hook(void *dispctx, void *draw, void *data,
      unsigned video_dims)
{
   const gfx_display_ctx_draw_t *d = (const gfx_display_ctx_draw_t*)draw;
   (void)dispctx; (void)data; (void)video_dims;
   if (turn_draws < 2)
      memcpy(turn_colors[turn_draws], d->coords->color, sizeof(turn_colors[0]));
   turn_draws++;
   if (d->matrix_data == &turn_mvp)
      turn_borrows++;
   turn_pos        = d->pos;
   turn_dims       = d->dims;
   turn_has_vertex = d->coords->vertex && d->coords->tex_coord
      && d->coords->vertices == 4;
   if (turn_has_vertex)
   {
      memcpy(turn_vertex, d->coords->vertex,    sizeof(turn_vertex));
      memcpy(turn_uv,     d->coords->tex_coord, sizeof(turn_uv));
   }
}

/* The texture coordinate an upright corner samples: (u, v) turned back
 * a quarter counter-clockwise @turns times */
static void turn_back(unsigned turns, float *u, float *v)
{
   while (turns--)
   {
      float t = *u;
      *u      = *v;
      *v      = 1.0f - t;
   }
}

int gt_thumbnail_turn_test(void)
{
   static gfx_display_ctx_driver_t ctx;
   static gfx_display_t disp;
   gfx_thumbnail_t th;
   unsigned turns;
   int bad = 0;

   memset(&ctx, 0, sizeof(ctx));
   memset(&disp, 0, sizeof(disp));
   ctx.handles_transform    = true;
   ctx.handles_vertex_strip = true;
   disp.dispctx             = &ctx;
   gt_disp                  = &disp;
   gt_draw_hook             = turn_hook;

   /* Only the tall axis overflows. Horizontal pan must leave it centred. */
   {
      gfx_media_view_t view = {0};
      view.image_zoom = 1;
      view.pan_x = view.pan_y = 1.0f;
      gfx_thumbnail_init_blank(&th);
      th.texture = 1;
      th.dims = VIDEO_SCALE_PACK(30, 60);
      th.alpha = 1.0f;
      retro_atomic_int_init(&th.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      turn_draws = 0;
      gfx_thumbnail_draw_media(&view, false, NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH),
            &th, 100, 0, VIDEO_SCALE_PACK(120, 120), 1.0f, NULL);
      if (turn_draws != 1 || turn_pos != VIDEO_POS_PACK(115, 20)
            || turn_dims != VIDEO_SCALE_PACK(90, 180))
         bad = 1;
      th.alpha = 0.0f;
      view.pan_y = -1.0f;
      gfx_thumbnail_draw_media(&view, true, NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH),
            &th, 100, 0, VIDEO_SCALE_PACK(120, 120), 0.0f, NULL);
      if (turn_draws != 2 || turn_pos != VIDEO_POS_PACK(115, 80))
         bad = 1;
      if (bad)
         printf("[FAIL] viewer pan or opaque draw\n");
   }

   for (turns = 0; turns < 4; turns++)
   {
      unsigned i;
      gfx_thumbnail_init_blank(&th);
      th.texture = 1;
      /* The turned picture is twice as tall as wide; the box is square */
      th.dims    = VIDEO_SCALE_PACK(30, 60);
      th.alpha   = 1.0f;
      th.flags   = (uint8_t)(turns << GFX_THUMB_FLAG_TURNS_SHIFT);
      retro_atomic_int_init(&th.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      turn_draws = 0;
      gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
            100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
      if (turn_draws != 1)
      {
         printf("[FAIL] turn %u: %d draws\n", turns, turn_draws);
         bad = 1;
         continue;
      }
      if (!turns)
      {
         if (turn_has_vertex || turn_dims != VIDEO_SCALE_PACK(50, 100))
         {
            printf("[FAIL] turn 0: not the plain quad of the fitted size\n");
            bad = 1;
         }
         continue;
      }
      if (     !turn_has_vertex || turn_pos != VIDEO_POS_PACK(0, 0)
            || turn_dims != VIDEO_SCALE_PACK(TURN_VW, TURN_VH))
      {
         printf("[FAIL] turn %u: not a strip over the screen\n", turns);
         bad = 1;
         continue;
      }
      /* The fitted 50x100 centred in the box at x 100..200, y 0..100
       * from the top: x 125..175, y 100..200 from the bottom */
      if (     turn_vertex[0] != 125.0f / TURN_VW
            || turn_vertex[2] != 175.0f / TURN_VW
            || turn_vertex[1] != 100.0f / TURN_VH
            || turn_vertex[5] != 200.0f / TURN_VH
            || turn_vertex[4] != turn_vertex[0]
            || turn_vertex[6] != turn_vertex[2]
            || turn_vertex[3] != turn_vertex[1]
            || turn_vertex[7] != turn_vertex[5])
      {
         printf("[FAIL] turn %u: the quad is not the fitted rectangle\n",
               turns);
         bad = 1;
      }
      /* Bottom left, bottom right, top left, top right, v down */
      for (i = 0; i < 4; i++)
      {
         float u = (i & 1) ? 1.0f : 0.0f;
         float v = (i & 2) ? 0.0f : 1.0f;
         turn_back(turns, &u, &v);
         if (turn_uv[i * 2] != u || turn_uv[i * 2 + 1] != v)
         {
            printf("[FAIL] turn %u: corner %u samples (%g, %g), "
                  "not (%g, %g)\n", turns, i,
                  turn_uv[i * 2], turn_uv[i * 2 + 1], u, v);
            bad = 1;
         }
      }
   }

   /* Ordinary cover art keeps its pixel aspect. A media preview with
    * an explicit display aspect carries it through the draw snapshot. */
   for (turns = 0; turns < 2; turns++)
   {
      float w, h;
      unsigned expected = turns ? VIDEO_SCALE_PACK(100, 50)
            : VIDEO_SCALE_PACK(50, 100);
      gfx_thumbnail_init_blank(&th);
      th.texture = 1;
      th.dims = VIDEO_SCALE_PACK(30, 60);
      th.alpha = 1.0f;
      retro_atomic_store_release_int(&th.display_aspect, turns ? 2 * 65536 : 0);
      retro_atomic_store_release_int(&th.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      turn_draws = 0;
      gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
            100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
      gfx_thumbnail_get_draw_dimensions(&th, VIDEO_SCALE_PACK(100, 100),
            0.5f, &w, &h);
      if (w != VIDEO_SCALE_W(expected) * 0.5f ||
          h != VIDEO_SCALE_H(expected) * 0.5f)
      {
         printf("[FAIL] aspect %u: scaled layout differs from draw\n", turns);
         bad = 1;
      }
      if (turn_draws != 1 || turn_dims != expected)
      {
         printf("[FAIL] aspect %u: drawn %ux%u, expected %ux%u\n", turns,
               VIDEO_SCALE_W(turn_dims), VIDEO_SCALE_H(turn_dims),
               VIDEO_SCALE_W(expected), VIDEO_SCALE_H(expected));
         bad = 1;
      }
   }

   /* A display that reads four fixed vertices draws it unturned */
   ctx.handles_vertex_strip = false;
   gfx_thumbnail_init_blank(&th);
   th.texture = 1;
   th.dims    = VIDEO_SCALE_PACK(30, 60);
   th.alpha   = 1.0f;
   th.flags   = (uint8_t)(1 << GFX_THUMB_FLAG_TURNS_SHIFT);
   retro_atomic_int_init(&th.status, GFX_THUMBNAIL_STATUS_AVAILABLE);
   turn_draws = 0;
   gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
         100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
         GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
   if (turn_draws != 1 || turn_has_vertex)
   {
      printf("[FAIL] turn: a display without strips was handed one\n");
      bad = 1;
   }

   {
      gfx_thumbnail_shadow_t shadow;
      memset(&shadow, 0, sizeof(shadow));
      shadow.type = GFX_THUMBNAIL_SHADOW_DROP;
      shadow.alpha = 0.5f;
      ctx.handles_transform = false;
      ctx.get_default_mvp = turn_get_mvp;
      turn_lookups = turn_borrows = 0;
      turn_draws = 0;
      gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
            100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, &shadow);
      if (turn_draws != 2 || turn_lookups != 1 || turn_borrows != 2)
      {
         printf("[FAIL] thumbnail and shadow must borrow the same MVP\n");
         bad = 1;
      }
      ctx.handles_vertex_strip = true;
      turn_draws = 0;
      gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
            100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
            GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
      if (turn_draws != 1 || turn_lookups != 1 || turn_borrows != 2)
      {
         printf("[FAIL] turned strip requested a matrix\n");
         bad = 1;
      }
   }

   /* Snapshot both tints during their draws. A fade must not inherit
    * black from the shadow or affect the next opaque thumbnail. */
   for (turns = 0; turns < 2; turns++)
   {
      unsigned i;
      gfx_thumbnail_shadow_t shadow;
      float alpha = turns ? 1.0f : 0.5f;
      memset(&shadow, 0, sizeof(shadow));
      shadow.type = GFX_THUMBNAIL_SHADOW_OUTLINE;
      shadow.outline.width = 1;
      shadow.alpha = 0.5f;
      turn_draws = 0;
      gfx_thumbnail_draw(NULL, VIDEO_SCALE_PACK(TURN_VW, TURN_VH), &th,
            100.0f, 0.0f, VIDEO_SCALE_PACK(100, 100),
            GFX_THUMBNAIL_ALIGN_CENTRE, alpha, 1.0f, &shadow);
      for (i = 0; i < 16; i++)
         if (turn_draws != 2 ||
             turn_colors[0][i] != (i % 4 == 3 ? alpha * 0.5f : 0.0f) ||
             turn_colors[1][i] != (i % 4 == 3 ? alpha : 1.0f))
         {
            printf("[FAIL] thumbnail or shadow tint at channel %u\n", i);
            bad = 1;
            break;
         }
   }

   gt_draw_hook = NULL;
   gt_disp      = NULL;
   if (!bad)
      printf("[ok]   turn: a turned thumbnail draws its texture turned "
             "into the fitted rectangle, as one strip\n");
   return bad;
}
