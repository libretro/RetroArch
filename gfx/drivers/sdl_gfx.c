/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2011-2017 - Higor Euripedes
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

#include <stdlib.h>
#include <string.h>

#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <retro_atomic.h>
#include "../../verbosity.h"

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#ifdef HAVE_X11
#include "../common/x11_common.h"
#endif

#include "SDL.h"
#include "SDL_syswm.h"

#include <encodings/utf.h>

#include "../font_driver.h"
#include "../video_views.h"
#include "../video_views_cpu.h"
#include "../video_frame_held.h"

#include "../../configuration.h"
#include "../../retroarch.h"

#ifdef HAVE_THREADS
#include "../common/cpu_menu_memory.h"
#endif

typedef struct sdl_menu_frame
{
   struct scaler_ctx scaler;
   SDL_Surface *frame;
   bool active;
} sdl_menu_frame_t;

/* The window surface's two buffers and the canvas */
#define SDL_VIEWS_CLEAN 3

typedef struct sdl_video
{
   struct scaler_ctx scaler;
   sdl_menu_frame_t menu;
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_t menu_mem;
#endif
   struct
   {
      /* Targets the views were last drawn into with nothing drawn past
       * their placements since: black there, so a frame laid out alike
       * draws over them without clearing them first. The window
       * surface's buffers and the canvas, by their pixels. */
      struct
      {
         const void *pixels;
         video_views_layout_t layout;
      } clean[SDL_VIEWS_CLEAN];
      unsigned clean_next;
      video_views_cpu_t cpu;
      video_views_chains_t chains;
      video_views_target_t canvas_target;
      video_views_target_t ui_target;
      /* Both eyes side by side, for anaglyph and interlaced */
      SDL_Surface *canvas;
      /* The menu at one eye's size, for side by side and top-bottom */
      SDL_Surface *ui;
      /* What a translucent inset is blitted from, grown as they ask */
      SDL_Surface *inset;
      /* VV_ALPHA's alpha below 255, which views are drawn at; 0 solid */
      unsigned alpha;
      unsigned frame_dims;
      /* For get_flags: a map is drawn whole: the last frame's, or with
       * none what one would get */
      retro_atomic_int_t fallback;
      bool direct_seen;
   } views;
   SDL_Surface *screen;
   /* The frame the window surface has, with nothing over it */
   video_frame_held_t frame_held;

   void *font;
   const font_renderer_driver_t *font_driver;
   uint8_t font_r;
   uint8_t font_g;
   uint8_t font_b;
   bool quitting;
} sdl_video_t;

#ifdef HAVE_THREADS
static void *sdl_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   return gfx_cpu_menu_memory_alloc(vid ? &vid->menu_mem : NULL, size, id);
}

static void sdl_menu_mem_free(void *data, uintptr_t id)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   if (vid)
      gfx_cpu_menu_memory_free(&vid->menu_mem, id);
}
#endif

static void sdl_gfx_free(void *data)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   if (!vid)
      return;

   if (vid->menu.frame)
      SDL_FreeSurface(vid->menu.frame);
   video_views_cpu_free(&vid->views.cpu);
   if (vid->views.canvas)
      SDL_FreeSurface(vid->views.canvas);
   if (vid->views.ui)
      SDL_FreeSurface(vid->views.ui);
   if (vid->views.inset)
      SDL_FreeSurface(vid->views.inset);

   if (vid->font)
      vid->font_driver->free(vid->font);

   scaler_ctx_gen_reset(&vid->scaler);
   scaler_ctx_gen_reset(&vid->menu.scaler);

#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_destroy(&vid->menu_mem);
#endif
   free(vid);
}

static void sdl_init_font(sdl_video_t *vid,
      bool video_font_enable,
      const char *path_font,
      float video_font_size,
      float msg_color_r,
      float msg_color_g,
      float msg_color_b
      )
{
   int r, g, b;

   if (!video_font_enable)
      return;

   if (!font_renderer_create_with_preload(
            &vid->font_driver, &vid->font,
            *path_font ? path_font : NULL,
            video_font_size, FONT_ATLAS_FORMAT_A8, false))
   {
      RARCH_LOG("[SDL] Could not initialize fonts.\n");
      return;
   }
   /* The atlas may grow when a message needs more glyphs than it holds;
    * the glyphs are blitted from it in memory, so there is no texture
    * to make again */
   {
      struct font_atlas *grow = vid->font_driver->get_atlas(vid->font);
      grow->max_dims = VIDEO_SCALE_PACK(2048, 2048);
   }

   r = msg_color_r * 255;
   g = msg_color_g * 255;
   b = msg_color_b * 255;

   r = (r < 0) ? 0 : (r > 255 ? 255 : r);
   g = (g < 0) ? 0 : (g > 255 ? 255 : g);
   b = (b < 0) ? 0 : (b > 255 ? 255 : b);

   vid->font_r = r;
   vid->font_g = g;
   vid->font_b = b;
}

static void sdl_render_msg(
      sdl_video_t *vid,
      SDL_Surface *buffer,
      const char *msg,
      unsigned width,
      unsigned height,
      const SDL_PixelFormat *fmt,
      float msg_pos_x,
      float msg_pos_y
      )
{
   int x, y, msg_base_x, msg_base_y;
   unsigned rshift, gshift, bshift;
   const struct font_atlas *atlas = NULL;

   if (!vid->font)
      return;

   atlas      = vid->font_driver->get_atlas(vid->font);

   msg_base_x = msg_pos_x * width;
   msg_base_y = (1.0f - msg_pos_y) * height;

   rshift     = fmt->Rshift;
   gshift     = fmt->Gshift;
   bshift     = fmt->Bshift;

   {
      const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                             = vid->font_driver->get_glyph;
      void *font_data                        = vid->font;
      const struct font_glyph *glyph_q       = get_glyph(font_data, '?');
      struct font_line_metrics *line_metrics = NULL;
      size_t msg_len                         = strlen(msg);
      int line_h                             = 0;
      int line_x                             = msg_base_x;
      int line_y                             = msg_base_y;

      vid->font_driver->get_line_metrics(font_data, &line_metrics);
      if (line_metrics)
         line_h = (int)line_metrics->height;

      /* UTF-8, each line one line height below the last */
#define FONT_LAYOUT_ALIGNED 0
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do \
      { \
         (void)(line_width); \
         (void)(count); \
         (void)(bytes); \
         line_x = msg_base_x; \
         line_y = msg_base_y + (line) * line_h; \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         int glyph_width, glyph_height; \
         int base_x, base_y, max_width, max_height; \
         uint32_t             *out      = NULL; \
         const uint8_t             *src = NULL; \
         glyph_width  = VIDEO_SCALE_W(glyph->dims); \
         glyph_height = VIDEO_SCALE_H(glyph->dims); \
         base_x       = (line_x + (pen_x)) + glyph->draw_offset_x; \
         base_y       = (line_y + (pen_y)) + glyph->draw_offset_y; \
         src          = atlas->buffer + VIDEO_SCALE_W(glyph->atlas_pos) \
            + VIDEO_SCALE_H(glyph->atlas_pos) * atlas->width; \
         if (base_x < 0) \
         { \
            src         -= base_x; \
            glyph_width += base_x; \
            base_x       = 0; \
         } \
         if (base_y < 0) \
         { \
            src          -= base_y * (int)atlas->width; \
            glyph_height += base_y; \
            base_y        = 0; \
         } \
         max_width  = width - base_x; \
         max_height = height - base_y; \
         if (max_width <= 0 || max_height <= 0) \
            break; \
         if (glyph_width > max_width) \
            glyph_width = max_width; \
         if (glyph_height > max_height) \
            glyph_height = max_height; \
         out = (uint32_t*)buffer->pixels + base_y \
            * (buffer->pitch >> 2) + base_x; \
         for (y = 0; y < glyph_height; y++, src += atlas->width, out += buffer->pitch >> 2) \
         { \
            for (x = 0; x < glyph_width; x++) \
            { \
               unsigned blend   = src[x]; \
               unsigned out_pix, r, g, b, out_r, out_g, out_b; \
               if (!blend) \
                  continue; \
               out_pix = out[x]; \
               r       = (out_pix >> rshift) & 0xff; \
               g       = (out_pix >> gshift) & 0xff; \
               b       = (out_pix >> bshift) & 0xff; \
               out_r   = (r * (256 - blend) + vid->font_r * blend) >> 8; \
               out_g   = (g * (256 - blend) + vid->font_g * blend) >> 8; \
               out_b   = (b * (256 - blend) + vid->font_b * blend) >> 8; \
               out[x]  = (out_r << rshift) | \
                                  (out_g << gshift) | \
                                  (out_b << bshift); \
            } \
         } \
      } while (0)
#include "../font_layout.h"
   }
}

static void sdl_gfx_set_handles(void)
{
   /* SysWMinfo headers are broken on OSX. */
#if defined(_WIN32) || defined(HAVE_X11)
   SDL_SysWMinfo info;
   SDL_VERSION(&info.version);

   if (SDL_GetWMInfo(&info) != 1)
      return;

#if defined(_WIN32)
   video_driver_display_type_set(RARCH_DISPLAY_WIN32);
   video_driver_display_set(0);
   video_driver_window_set((uintptr_t)info.window);
#elif defined(HAVE_X11)
   video_driver_display_type_set(RARCH_DISPLAY_X11);
   video_driver_display_set((uintptr_t)info.info.x11.display);
   video_driver_window_set((uintptr_t)info.info.x11.window);
#endif
#endif
}

static void *sdl_gfx_init(const video_info_t *video)
{
   unsigned full_x, full_y;
   const SDL_VideoInfo *video_info = NULL;
   sdl_video_t                *vid = NULL;
   settings_t            *settings = config_get_ptr();
   uint32_t sdl_subsystem_flags    = SDL_WasInit(0);
   const char *path_font           = settings->paths.path_font;
   float video_font_size           = settings->floats.video_font_size;
   bool video_font_enable          = settings->bools.video_font_enable;
   float msg_color_r               = settings->floats.video_msg_color_r;
   float msg_color_g               = settings->floats.video_msg_color_g;
   float msg_color_b               = settings->floats.video_msg_color_b;

#ifdef HAVE_X11
   XInitThreads();
#endif

   /* Initialise graphics subsystem, if required */
   if (sdl_subsystem_flags == 0)
   {
      if (SDL_Init(SDL_INIT_VIDEO) < 0)
         return NULL;
   }
   else if ((sdl_subsystem_flags & SDL_INIT_VIDEO) == 0)
   {
      if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0)
         return NULL;
   }

   if (!(vid = (sdl_video_t*)calloc(1, sizeof(*vid))))
      return NULL;

   video_info = SDL_GetVideoInfo();
   full_x     = video_info->current_w;
   full_y     = video_info->current_h;
   RARCH_LOG("[SDL] Detecting desktop resolution %ux%u.\n", full_x, full_y);

   if (!video->fullscreen)
      RARCH_LOG("[SDL] Creating window @ %ux%u.\n", VIDEO_SCALE_W(video->dims), VIDEO_SCALE_H(video->dims));

   vid->screen = SDL_SetVideoMode(VIDEO_SCALE_W(video->dims), VIDEO_SCALE_H(video->dims), 32,
         SDL_HWSURFACE | SDL_HWACCEL | SDL_DOUBLEBUF | (video->fullscreen ? SDL_FULLSCREEN : 0));

   /* We assume that SDL chooses ARGB8888.
    * Assuming this simplifies the driver *a ton*.
    */

   if (!vid->screen)
   {
      RARCH_ERR("[SDL] Failed to init SDL surface: %s.\n", SDL_GetError());
      goto error;
   }

   /* The size screenshots are cut to */
   video_driver_set_output_dims(VIDEO_SCALE_PACK(vid->screen->w,
         vid->screen->h));

   if (video->fullscreen)
      SDL_ShowCursor(SDL_DISABLE);

   sdl_gfx_set_handles();

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with an SDL 1.2 window */
   input_driver_video_window(INPUT_WINDOW_SDL1, NULL);

   sdl_init_font(vid,
         video_font_enable,
         path_font, video_font_size,
         msg_color_r,
         msg_color_g,
         msg_color_b);

   vid->scaler.scaler_type      = video->smooth ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT;
   vid->scaler.in_fmt           = video->rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565;
   vid->scaler.out_fmt          = SCALER_FMT_ARGB8888;

   vid->menu.scaler             = vid->scaler;
   vid->menu.scaler.scaler_type = SCALER_TYPE_BILINEAR;

   vid->menu.frame              = SDL_ConvertSurface(
         vid->screen, vid->screen->format, vid->screen->flags | SDL_SRCALPHA);

   if (!vid->menu.frame)
   {
      RARCH_ERR("[SDL] Failed to init menu surface: %s.\n", SDL_GetError());
      goto error;
   }

   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);
   return vid;

error:
   sdl_gfx_free(vid);
   return NULL;
}

/*
 * VIEWS
 *
 * Each view is scaled straight from the frame into its placement in the
 * window surface, or for anaglyph and interlaced into a canvas holding
 * both eyes, whose halves the CPU then blends into the window surface.
 */

struct sdl_views_draw
{
   const video_views_map_t *map;
   const uint8_t *frame;
   SDL_Surface *target;
   unsigned pitch;
   enum scaler_pix_fmt fmt;
};

static void sdl_views_draw_direct(sdl_video_t *vid,
      const struct sdl_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static void sdl_views_fill(sdl_video_t *vid, const struct sdl_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha);
static bool sdl_views_target_make(sdl_video_t *vid, SDL_Surface **t,
      unsigned dims);
static bool sdl_views_target_retire(sdl_video_t *vid, SDL_Surface **t);

/* The views compositor, with these calls bound in. SDL takes no preset:
 * every view is drawn straight from the frame, its chain the driver
 * itself. */
#define VV_FN(name)                     sdl_vv_##name
#define VV_DRV                          sdl_video_t
#define VV_CHAIN                        void
#define VV_CREATE_STOCK(drv, n)         ((void*)(drv))
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct sdl_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     sdl_views_draw_direct(p, d, v, r, c)
#define VV_PASS(p, d, f, r, c, a)       ((void)0)
#define VV_ALPHA(p, d, a)               ((p)->views.alpha = ((a) < 255) ? (a) : 0)
#define VV_FILL(p, d, c, a)             sdl_views_fill(p, d, c, a)
#define VV_TARGET                       SDL_Surface*
#define VV_TARGET_MAKE(drv, t, dims)    sdl_views_target_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        sdl_views_target_retire(drv, t)
#include "../video_views_draw.h"

/* The target at @pixels no longer black past the views' placements */
static void sdl_views_clean_drop(sdl_video_t *vid, const void *pixels)
{
   unsigned i;
   for (i = 0; i < SDL_VIEWS_CLEAN; i++)
      if (vid->views.clean[i].pixels == pixels)
         vid->views.clean[i].pixels = NULL;
}

static bool sdl_views_target_retire(sdl_video_t *vid, SDL_Surface **t)
{
   if (*t)
   {
      sdl_views_clean_drop(vid, (*t)->pixels);
      SDL_FreeSurface(*t);
   }
   *t = NULL;
   return true;
}

/* An XRGB8888 surface in system memory, as the window surface is */
static bool sdl_views_target_make(sdl_video_t *vid, SDL_Surface **t,
      unsigned dims)
{
   const SDL_PixelFormat *fmt = vid->screen->format;
   *t = SDL_CreateRGBSurface(SDL_SWSURFACE,
         (int)VIDEO_SCALE_W(dims), (int)VIDEO_SCALE_H(dims), 32,
         fmt->Rmask, fmt->Gmask, fmt->Bmask, 0);
   if (*t)
      sdl_views_clean_drop(vid, (*t)->pixels);
   return *t != NULL;
}

/* The inset surface, at least @dims, or NULL */
static SDL_Surface *sdl_views_inset(sdl_video_t *vid, unsigned dims)
{
   unsigned w     = VIDEO_SCALE_W(dims);
   unsigned h     = VIDEO_SCALE_H(dims);
   SDL_Surface *s = vid->views.inset;
   if (s && (unsigned)s->w >= w && (unsigned)s->h >= h)
      return s;
   if (s && (unsigned)s->w > w)
      w = (unsigned)s->w;
   if (s && (unsigned)s->h > h)
      h = (unsigned)s->h;
   sdl_views_target_retire(vid, &vid->views.inset);
   sdl_views_target_make(vid, &vid->views.inset, VIDEO_SCALE_PACK(w, h));
   return vid->views.inset;
}

/* The part of the inset surface, holding @dst, that @cut shows,
 * blended into the target at @alpha. SDL blits and fills take the
 * window surface unlocked. */
static void sdl_views_inset_blit(sdl_video_t *vid,
      const struct sdl_views_draw *d, const video_views_rect_t *dst,
      const video_views_rect_t *cut, unsigned alpha)
{
   SDL_Rect src, to;
   bool locked = d->target == vid->screen && SDL_MUSTLOCK(vid->screen);
   src.x = (Sint16)(VIDEO_POS_X(cut->pos) - VIDEO_POS_X(dst->pos));
   src.y = (Sint16)(VIDEO_POS_Y(cut->pos) - VIDEO_POS_Y(dst->pos));
   src.w = (Uint16)VIDEO_SCALE_W(cut->dims);
   src.h = (Uint16)VIDEO_SCALE_H(cut->dims);
   to.x  = (Sint16)VIDEO_POS_X(cut->pos);
   to.y  = (Sint16)VIDEO_POS_Y(cut->pos);
   to.w  = src.w;
   to.h  = src.h;
   SDL_SetAlpha(vid->views.inset, SDL_SRCALPHA, (Uint8)alpha);
   if (locked)
      SDL_UnlockSurface(vid->screen);
   SDL_BlitSurface(vid->views.inset, &src, d->target, &to);
   if (locked)
      SDL_LockSurface(vid->screen);
}

static void sdl_views_draw_direct(sdl_video_t *vid,
      const struct sdl_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   SDL_Surface *inset = vid->views.alpha
      ? sdl_views_inset(vid, dst->dims) : NULL;
   if (inset)
   {
      /* Scaled whole aside, the part shown blended in */
      video_views_rect_t whole;
      whole.pos  = VIDEO_POS_PACK(0, 0);
      whole.dims = dst->dims;
      video_views_cpu_draw_view(&vid->views.cpu, d->fmt,
            vid->scaler.scaler_type, &d->map->views[view], d->frame,
            d->pitch, (uint8_t*)inset->pixels, inset->pitch, &whole,
            &whole);
      sdl_views_inset_blit(vid, d, dst, cut, vid->views.alpha);
      return;
   }
   video_views_cpu_draw_view(&vid->views.cpu, d->fmt,
         vid->scaler.scaler_type, &d->map->views[view], d->frame, d->pitch,
         (uint8_t*)d->target->pixels, d->target->pitch, dst, cut);
}

/* @cut black at @alpha, for a blank inset */
static void sdl_views_fill(sdl_video_t *vid, const struct sdl_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha)
{
   SDL_Rect r;
   bool locked        = d->target == vid->screen && SDL_MUSTLOCK(vid->screen);
   SDL_Surface *inset = (alpha < 255)
      ? sdl_views_inset(vid, cut->dims) : NULL;
   r.x = 0;
   r.y = 0;
   r.w = (Uint16)VIDEO_SCALE_W(cut->dims);
   r.h = (Uint16)VIDEO_SCALE_H(cut->dims);
   if (inset)
   {
      SDL_FillRect(inset, &r, 0);
      sdl_views_inset_blit(vid, d, cut, cut, alpha);
      return;
   }
   r.x = (Sint16)VIDEO_POS_X(cut->pos);
   r.y = (Sint16)VIDEO_POS_Y(cut->pos);
   if (locked)
      SDL_UnlockSurface(vid->screen);
   SDL_FillRect(d->target, &r, 0);
   if (locked)
      SDL_LockSurface(vid->screen);
}

/* Whether this frame draws its views, with each drawn view's chain in
 * @chains and @picks. Anaglyph and interlaced need the canvas. */
static bool sdl_views_setup(sdl_video_t *vid,
      const video_frame_info_t *video_info, void **chains,
      video_views_picks_t *picks)
{
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool views;
   /* Every view's chain is the driver: there is nothing to make. */
   vid->views.chains.count = video_info->views.num_views;
   views          = video_info->views.num_views
      && video_views_fit_frame(&video_info->views, vid->views.frame_dims)
      && (!offscreen || sdl_vv_target_ensure(vid,
            &vid->views.canvas_target, &vid->views.canvas,
            layout->canvas_dims))
      && sdl_vv_pick_chains(vid, &vid->views.chains, &video_info->views,
            layout, true, true,
            offscreen ? layout->canvas_dims : video_info->dims,
            chains, rects, picks);
   /* A frame without the blend modes frees the canvas. */
   if (!offscreen)
      sdl_vv_target_drop(vid, &vid->views.canvas_target,
            &vid->views.canvas);
   if (!views)
      sdl_views_target_retire(vid, &vid->views.inset);
   retro_atomic_store_release_int(&vid->views.fallback,
         (video_info->views.num_views && !views) ? 1 : 0);
   if (views && !vid->views.direct_seen)
   {
      vid->views.direct_seen = true;
      RARCH_LOG("[SDL] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Draws the frame's views into the window surface, locked, or through
 * the canvas */
static void sdl_views_render(sdl_video_t *vid,
      const video_frame_info_t *video_info, void *const *chains,
      const video_views_picks_t *picks, const void *frame, unsigned pitch)
{
   unsigned i;
   struct sdl_views_draw d;
   unsigned slot                      = SDL_VIEWS_CLEAN;
   const video_views_layout_t *layout = &video_info->views_layout;
   SDL_Surface *target = layout->offscreen
      ? vid->views.canvas : vid->screen;

   d.map    = &video_info->views;
   d.frame  = (const uint8_t*)frame;
   d.pitch  = pitch;
   d.fmt    = vid->scaler.in_fmt;
   d.target = target;
   vid->views.cpu.rot = (video_driver_get_rotation_snapshot()
         + layout->turn) & 3u;
   for (i = 0; i < SDL_VIEWS_CLEAN; i++)
      if (vid->views.clean[i].pixels == target->pixels)
         slot = i;
   /* The placements cover what they did: past them it is black still */
   if (     slot == SDL_VIEWS_CLEAN
         || !video_views_layout_same(&vid->views.clean[slot].layout,
            layout))
      for (i = 0; i < (unsigned)target->h; i++)
         memset((uint8_t*)target->pixels + (size_t)i * target->pitch, 0,
               (size_t)target->w * sizeof(uint32_t));
   sdl_vv_draw_placements(vid, &d, layout, chains, true,
         VIDEO_SCALE_PACK(target->w, target->h), picks, picks->stocked);
   if (slot == SDL_VIEWS_CLEAN)
   {
      slot                  = vid->views.clean_next;
      vid->views.clean_next = (slot + 1) % SDL_VIEWS_CLEAN;
   }
   vid->views.clean[slot].pixels = target->pixels;
   video_views_layout_copy(&vid->views.clean[slot].layout, layout);
   if (layout->offscreen)
      video_views_blend_xrgb8888((const uint32_t*)target->pixels,
            target->pitch >> 2, (uint32_t*)vid->screen->pixels,
            vid->screen->pitch >> 2,
            VIDEO_SCALE_PACK(vid->screen->w, vid->screen->h),
            layout->stereo_mode);
}

#ifdef HAVE_MENU
/* The menu, laid out at one eye's UI size, into each eye's area, with
 * its alpha */
static void sdl_views_menu(sdl_video_t *vid, const video_views_layout_t *layout)
{
   unsigned a;
   struct scaler_ctx *ctx;
   SDL_Surface *menu = vid->menu.frame;
   unsigned dims     = layout->areas[0].dims;
   if (!sdl_vv_target_ensure(vid, &vid->views.ui_target, &vid->views.ui,
            dims))
      return;
   if (!(ctx = video_views_cpu_scaler(&vid->views.cpu, SCALER_FMT_ARGB8888,
            vid->scaler.scaler_type, menu->w, menu->h, menu->pitch,
            vid->views.ui->w, vid->views.ui->h, vid->views.ui->pitch)))
      return;
   if (SDL_MUSTLOCK(vid->views.ui))
      SDL_LockSurface(vid->views.ui);
   scaler_ctx_scale_direct(ctx, vid->views.ui->pixels, menu->pixels);
   if (SDL_MUSTLOCK(vid->views.ui))
      SDL_UnlockSurface(vid->views.ui);
   SDL_SetAlpha(vid->views.ui, SDL_SRCALPHA, menu->format->alpha);
   for (a = 0; a < layout->num_areas; a++)
   {
      SDL_Rect r;
      r.x = (Sint16)VIDEO_POS_X(layout->areas[a].pos);
      r.y = (Sint16)VIDEO_POS_Y(layout->areas[a].pos);
      r.w = (Uint16)VIDEO_SCALE_W(layout->areas[a].dims);
      r.h = (Uint16)VIDEO_SCALE_H(layout->areas[a].dims);
      SDL_BlitSurface(vid->views.ui, NULL, vid->screen, &r);
   }
}
#endif

/* @msg in each eye's area, through a surface over that part of the
 * window surface */
static void sdl_views_msg(sdl_video_t *vid, const video_views_layout_t *layout,
      const char *msg, const video_frame_info_t *video_info)
{
   unsigned a;
   const SDL_PixelFormat *fmt = vid->screen->format;
   for (a = 0; a < layout->num_areas; a++)
   {
      SDL_Surface *eye;
      const video_views_rect_t *r = &layout->areas[a];
      if (     VIDEO_POS_X(r->pos) < 0 || VIDEO_POS_Y(r->pos) < 0
            || VIDEO_POS_X(r->pos) + VIDEO_SCALE_W(r->dims)
               > (unsigned)vid->screen->w
            || VIDEO_POS_Y(r->pos) + VIDEO_SCALE_H(r->dims)
               > (unsigned)vid->screen->h)
         continue;
      eye = SDL_CreateRGBSurfaceFrom((uint8_t*)vid->screen->pixels
            + (size_t)VIDEO_POS_Y(r->pos) * vid->screen->pitch
            + (size_t)VIDEO_POS_X(r->pos) * sizeof(uint32_t),
            (int)VIDEO_SCALE_W(r->dims), (int)VIDEO_SCALE_H(r->dims), 32,
            vid->screen->pitch, fmt->Rmask, fmt->Gmask, fmt->Bmask, 0);
      if (!eye)
         continue;
      sdl_render_msg(vid, eye, msg, eye->w, eye->h, eye->format,
            video_info->font_msg_pos_x, video_info->font_msg_pos_y);
      SDL_FreeSurface(eye);
   }
}

static void sdl_gfx_check_window(sdl_video_t *vid)
{
   SDL_Event event;

   SDL_PumpEvents();
   while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_QUITMASK))
   {
      if (event.type != SDL_QUIT)
         continue;

      vid->quitting = true;
      break;
   }
}

static bool sdl_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   const char *title;
   void *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   bool views         = false;
   bool per_eye       = false;
   sdl_video_t   *vid = (sdl_video_t*)data;
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif

   if (!frame)
      return true;
   if (msg && !*msg)
      msg = NULL;

   vid->views.frame_dims = dims;
   views                 = sdl_views_setup(vid, video_info, chains, &picks);
   /* The UI is drawn into each eye's area */
   per_eye               = views && video_views_ui_per_eye(
         &video_info->views, &video_info->views_layout, true);
   if (!per_eye)
      sdl_vv_target_drop(vid, &vid->views.ui_target, &vid->views.ui);

   title = video_driver_lend_window_title(NULL, false);

   if (SDL_MUSTLOCK(vid->screen))
      SDL_LockSurface(vid->screen);

   if (views)
      sdl_views_render(vid, video_info, chains, &picks, frame, pitch);
   /* The frame drawn again is there already, unless SDL_Flip() swaps
    * the surface for another */
   else if (  (vid->screen->flags & SDL_DOUBLEBUF)
         || !video_frame_held_is(&vid->frame_held, frame, dims, pitch,
            video_info))
   {
      sdl_views_clean_drop(vid, vid->screen->pixels);
      video_frame_scale(
            &vid->scaler,
            vid->screen->pixels,
            frame,
            vid->scaler.in_fmt,
            vid->screen->w,
            vid->screen->h,
            vid->screen->pitch,
            width,
            height,
            pitch);
   }

#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);

   if (vid->menu.active)
   {
      sdl_views_clean_drop(vid, vid->screen->pixels);
      if (per_eye)
         sdl_views_menu(vid, &video_info->views_layout);
      else
         SDL_BlitSurface(vid->menu.frame, NULL, vid->screen, NULL);
   }
#endif

   if (msg)
      sdl_views_clean_drop(vid, vid->screen->pixels);
   if (msg && per_eye)
      sdl_views_msg(vid, &video_info->views_layout, msg, video_info);
   else if (msg)
      sdl_render_msg(vid, vid->screen,
            msg, vid->screen->w, vid->screen->h, vid->screen->format,
            video_info->font_msg_pos_x,
            video_info->font_msg_pos_y);

   if (SDL_MUSTLOCK(vid->screen))
      SDL_UnlockSurface(vid->screen);

   video_frame_held_set(&vid->frame_held,
         (views || vid->menu.active || msg) ? NULL : frame,
         dims, pitch, video_info);

   if (title)
      SDL_WM_SetCaption(title, NULL);

   SDL_Flip(vid->screen);

   return true;
}

static void sdl_gfx_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }

static bool sdl_gfx_alive(void *data)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   sdl_gfx_check_window(vid);
   return !vid->quitting;
}

static bool sdl_gfx_focus(void *data)
{
   return (SDL_GetAppState() & (SDL_APPINPUTFOCUS | SDL_APPACTIVE)) == (SDL_APPINPUTFOCUS | SDL_APPACTIVE);
}

#ifndef HAVE_X11
static bool sdl_gfx_suspend_screensaver(void *data, bool enable) { return false; }
#endif
/* TODO/FIXME - implement */
static bool sdl_gfx_has_windowed(void *data) { return true; }

static void sdl_gfx_viewport_info(void *data, struct video_viewport *vp)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   vp->pos    = VIDEO_POS_PACK(0, 0);
   vp->dims   = vp->full_dims   = VIDEO_SCALE_PACK(vid->screen->w,
         vid->screen->h);
}

static void sdl_set_filtering(void *data, unsigned index, bool smooth, bool ctx_scaling)
{
   sdl_video_t *vid = (sdl_video_t*)data;
   vid->scaler.scaler_type = smooth ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT;
}

static void sdl_apply_state_changes(void *data)
{
   (void)data;
}

static void sdl_set_texture_frame(void *data, const void *frame, bool rgb32,
      unsigned dims, float alpha)
{
   enum scaler_pix_fmt format = rgb32
      ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGBA4444;
   sdl_video_t           *vid = (sdl_video_t*)data;

   video_frame_scale(
         &vid->menu.scaler,
         vid->menu.frame->pixels,
         frame,
         format,
         vid->menu.frame->w,
         vid->menu.frame->h,
         vid->menu.frame->pitch,
         VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims),
         VIDEO_SCALE_W(dims) * (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t))
         );

   SDL_SetAlpha(vid->menu.frame, SDL_SRCALPHA, 255.0 * alpha);
}

static void sdl_set_texture_enable(void *data, bool state, bool full_screen)
{
   sdl_video_t *vid = (sdl_video_t*)data;

   (void)full_screen;

   vid->menu.active = state;
}

static void sdl_show_mouse(void *data, bool state)
{
   (void)data;

   SDL_ShowCursor(state);
}

static void sdl_grab_mouse_toggle(void *data)
{
   const SDL_GrabMode mode = SDL_WM_GrabInput(SDL_GRAB_QUERY);

   (void)data;

   SDL_WM_GrabInput(mode == SDL_GRAB_ON ? SDL_GRAB_OFF : SDL_GRAB_ON);
}

static uint32_t sdl_get_flags(void *data)
{
   uint32_t             flags   = 0;
   sdl_video_t           *vid   = (sdl_video_t*)data;

   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   if (vid)
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
      if (retro_atomic_load_acquire_int(&vid->views.fallback))
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
   }

   return flags;
}

/* The window surface the last frame was composed in, bottom row first
 * as BGR24 */
static bool sdl_gfx_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   int x, y;
   sdl_video_t *vid = (sdl_video_t*)data;
   if (!vid || !vid->screen)
      return false;
   if (SDL_MUSTLOCK(vid->screen))
      SDL_LockSurface(vid->screen);
   for (y = vid->screen->h - 1; y >= 0; y--)
   {
      const uint32_t *row = (const uint32_t*)((const uint8_t*)
            vid->screen->pixels + (size_t)y * vid->screen->pitch);
      for (x = 0; x < vid->screen->w; x++)
      {
         *buffer++ = (uint8_t)(row[x]);
         *buffer++ = (uint8_t)(row[x] >> 8);
         *buffer++ = (uint8_t)(row[x] >> 16);
      }
   }
   if (SDL_MUSTLOCK(vid->screen))
      SDL_UnlockSurface(vid->screen);
   return true;
}

static const video_poke_interface_t sdl_poke_interface = {
   sdl_get_flags,
   NULL, /* load_texture */
   NULL, /* unload_texture */
   NULL, /* set_video_mode */
   NULL, /* get_refresh_rate */
   sdl_set_filtering,
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   sdl_apply_state_changes,
   sdl_set_texture_frame,
   sdl_set_texture_enable,
   NULL, /* set_osd_msg */
   sdl_show_mouse,
   sdl_grab_mouse_toggle,
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   NULL, /* supports_texture_format */
   NULL, /* load_texture_compressed */
   NULL, /* present_last */
   NULL, /* get_last_present_time */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   NULL, /* update_texture */
   NULL, /* get_swap_interval_cap */
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
   NULL, /* set_view_count */
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   gfx_cpu_menu_memory_ready,
   sdl_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   NULL, /* record_read */
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   sdl_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0 /* menu_mem_pitch_align */
};

static void sdl_get_poke_interface(void *data, const video_poke_interface_t **iface)
{
   (void)data;

   *iface = &sdl_poke_interface;
}

static bool sdl_gfx_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   (void)data;
   (void)type;
   (void)path;

   return false;
}

video_driver_t video_sdl = {
   sdl_gfx_init,
   sdl_gfx_frame,
   sdl_gfx_set_nonblock_state,
   sdl_gfx_alive,
   sdl_gfx_focus,
#ifdef HAVE_X11
   x11_suspend_screensaver,
#else
   sdl_gfx_suspend_screensaver,
#endif
   sdl_gfx_has_windowed,
   sdl_gfx_set_shader,
   sdl_gfx_free,
   "sdl",
   NULL, /* set_viewport */
   NULL, /* set_rotation */
   sdl_gfx_viewport_info,
   sdl_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   NULL, /* get_overlay_interface */
#endif
   sdl_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */
#endif
};
