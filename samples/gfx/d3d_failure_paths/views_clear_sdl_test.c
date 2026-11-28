/* The SDL 1.2 driver's views, its shipping render against stand-ins for
 * the surfaces and the placement drawing: a target is cleared before the
 * views are drawn unless the last frame drawn into it was laid out the
 * same way with nothing drawn past it since - each of the window
 * surface's buffers and the canvas kept apart, by their pixels - so a
 * new layout, the menu, a message or a frame drawn whole leave nothing
 * behind. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_defines.h>
#include "gfx/video_views.h"

typedef struct { int w, h; unsigned short pitch; void *pixels; } SDL_Surface;

typedef struct
{
   video_views_map_t views;
   video_views_layout_t views_layout;
} video_frame_info_t;

#include "views_clear_types.inc"

typedef struct
{
   struct scaler_ctx scaler;
   struct
   {
      struct
      {
         const void *pixels;
         video_views_layout_t layout;
      } clean[SDL_VIEWS_CLEAN];
      unsigned clean_next;
      SDL_Surface *canvas;
   } views;
   SDL_Surface *screen;
} sdl_video_t;

static video_views_picks_t picks;

/* Each placement filled with its view's number plus one */
static void sdl_vv_draw_placements(sdl_video_t *vid,
      const struct sdl_views_draw *d, const video_views_layout_t *layout,
      void *const *chains, bool a, unsigned dims,
      const video_views_picks_t *picks, unsigned b)
{
   unsigned i, x, y;
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_rect_t *r = &layout->placements[i].dst;
      for (y = 0; y < (unsigned)VIDEO_SCALE_H(r->dims); y++)
         for (x = 0; x < (unsigned)VIDEO_SCALE_W(r->dims); x++)
            ((uint32_t*)((uint8_t*)d->target->pixels
               + (size_t)(VIDEO_POS_Y(r->pos) + y)
               * d->target->pitch))[VIDEO_POS_X(r->pos) + x] = i + 1;
   }
}
/* The anaglyph and interlaced blend into the window: not under test */
#define video_views_blend_xrgb8888(c, cs, o, os, d, m) ((void)0)

#include "views_clear.inc"

static unsigned failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %u: %s\n", \
   (unsigned)__LINE__, #x); failures++; } } while (0)

#define W 16
#define H 8
static uint32_t buf_a[W * H], buf_b[W * H], canvas_px[W * H];

static uint32_t at(const uint32_t *p, int x, int y) { return p[y * W + x]; }

static void one(video_frame_info_t *info, unsigned x, unsigned w)
{
   memset(&info->views_layout, 0, sizeof(info->views_layout));
   info->views_layout.num_placements          = 1;
   info->views_layout.placements[0].dst.pos   = VIDEO_POS_PACK(x, 0);
   info->views_layout.placements[0].dst.dims  = VIDEO_SCALE_PACK(w, H);
   info->views_layout.canvas_dims             = VIDEO_SCALE_PACK(W, H);
}

int main(void)
{
   SDL_Surface screen, canvas;
   sdl_video_t vid;
   video_frame_info_t info;

   memset(&vid, 0, sizeof(vid));
   memset(&info, 0, sizeof(info));
   screen.w = canvas.w = W;
   screen.h = canvas.h = H;
   screen.pitch = canvas.pitch = W * 4;
   screen.pixels = buf_a;
   canvas.pixels = canvas_px;
   vid.screen       = &screen;
   vid.views.canvas = &canvas;

   /* First frame: cleared, then drawn */
   memset(buf_a, 0x55, sizeof(buf_a));
   one(&info, 4, 8);
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_a, 0, 0) == 0 && at(buf_a, 15, 7) == 0 && at(buf_a, 4, 0) == 1);

   /* Laid out alike: not cleared - a mark past it stays, proving no
    * clear ran */
   buf_a[0] = 0x77;
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_a, 0, 0) == 0x77);
   buf_a[0] = 0;

   /* The other buffer of a double-buffered window: its own state */
   screen.pixels = buf_b;
   memset(buf_b, 0x55, sizeof(buf_b));
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_b, 0, 0) == 0 && at(buf_b, 4, 0) == 1);
   screen.pixels = buf_a;

   /* A new layout: cleared */
   one(&info, 0, 4);
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_a, 6, 0) == 0 && at(buf_a, 0, 0) == 1);

   /* Something drawn past the views (the menu, a message, a frame
    * drawn whole): the next frame clears */
   buf_a[15] = 0x99;
   sdl_views_clean_drop(&vid, buf_a);
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_a, 15, 0) == 0);

   /* The canvas, for anaglyph: tracked as a target of its own */
   info.views_layout.offscreen = true;
   memset(canvas_px, 0x55, sizeof(canvas_px));
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(canvas_px, 15, 7) == 0 && at(canvas_px, 0, 0) == 1);
   canvas_px[20] = 0x33;
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(canvas_px, 4, 1) == 0x33);
   info.views_layout.offscreen = false;
   buf_a[15] = 0x44;
   sdl_views_render(&vid, &info, NULL, &picks, NULL, 0);
   CHECK(at(buf_a, 15, 0) == 0x44);

   if (failures)
      return 1;
   puts("views_clear_sdl: OK");
   return 0;
}
