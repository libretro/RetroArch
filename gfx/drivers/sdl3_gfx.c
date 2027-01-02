/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2019 - Daniel De Matteis
 *  Copyright (C)      2026 - Rob Loach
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
#include <math.h>
#include <memalign.h>

#include <retro_inline.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <gfx/scaler/pixconv.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef _WIN32
#include "../common/win32_common.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include <formats/image.h>

#include <SDL3/SDL.h>
#include "../common/sdl3_common.h"

#ifdef WEBOS
#include "../common/sdl3_common_webos.h"
#endif

#include "../font_driver.h"
#include "../gfx_display.h"
#include "../video_thread_wrapper.h"

#include "../../config.def.h"
#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../verbosity.h"

static void sdl3_gfx_free(void *data);

#ifdef HAVE_OVERLAY
static void sdl3_overlay_free(sdl3_video_t *vid);
static void sdl3_overlays_render(sdl3_video_t *vid);
#endif

/* Sharp scaling picks pixel art's filter, which is nearest at whole
 * scales and keeps pixels even at the others. */
static void sdl3_set_frame_scale_mode(SDL_Texture *tex, bool smooth)
{
   if (smooth)
      SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
#if SDL_VERSION_ATLEAST(3, 4, 0)
   else if (SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_PIXELART))
      return;
#endif
   else
      SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
}

static bool sdl3_renderer_has_format(SDL_Renderer *renderer,
      SDL_PixelFormat format)
{
   const SDL_PixelFormat *f = (const SDL_PixelFormat*)SDL_GetPointerProperty(
         SDL_GetRendererProperties(renderer),
         SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, NULL);
   for (; f && *f != SDL_PIXELFORMAT_UNKNOWN; f++)
      if (*f == format)
         return true;
   return false;
}

static INLINE void sdl3_tex_zero(sdl3_tex_t *t)
{
   if (t->tex)
      SDL_DestroyTexture(t->tex);

   t->tex = NULL;
   t->w = 0;
   t->h = 0;
}

static bool sdl3_init_renderer(sdl3_video_t *vid)
{
   int vsync;

   /* Let SDL pick the graphics backend.
    *
    * It's possible to force a backend by running:
    *     SDL_RENDER_DRIVER=gpu ./retroarch
    */
   if (!(vid->renderer = SDL_CreateRenderer(vid->window, NULL)))
   {
      RARCH_ERR("[SDL3] Failed to initialize renderer: %s.\n", SDL_GetError());
      return false;
   }

   RARCH_LOG("[SDL3] Renderer: %s.\n", SDL_GetRendererName(vid->renderer));

   /* SDL keeps a 16-bit texture the renderer lacks as a copy it
    * converts at every unlock; converting into a 32-bit one is a pass
    * less. */
   vid->flags &= ~(SDL3_FLAG_NATIVE_RGB565 | SDL3_FLAG_NATIVE_RGBA4444);
   if (sdl3_renderer_has_format(vid->renderer, SDL_PIXELFORMAT_RGB565))
      vid->flags |= SDL3_FLAG_NATIVE_RGB565;
   if (sdl3_renderer_has_format(vid->renderer, SDL_PIXELFORMAT_RGBA4444))
      vid->flags |= SDL3_FLAG_NATIVE_RGBA4444;

   /* Try setting vsync in order to determine whether or not it's supported. */
   vid->adaptive_vsync_cap = SDL_SetRenderVSync(vid->renderer,
         SDL_RENDERER_VSYNC_ADAPTIVE);

   /* The largest interval the renderer takes, found the same way, so
    * auto swap interval never picks one presented at 1. */
   for (vid->swap_interval_cap = MAXIMUM_SWAP_INTERVAL;
         vid->swap_interval_cap > 1;
         vid->swap_interval_cap--)
      if (SDL_SetRenderVSync(vid->renderer, (int)vid->swap_interval_cap))
         break;

   /* Get the desired vsync setting from the config. */
   vsync = vid->video.vsync ?
         ((vid->video.swap_interval > 0) ? vid->video.swap_interval : 1) :
         SDL_RENDERER_VSYNC_DISABLED;
   if (     vsync == 1
         && vid->video.adaptive_vsync
         && vid->adaptive_vsync_cap)
      vsync = SDL_RENDERER_VSYNC_ADAPTIVE;

   if (!SDL_SetRenderVSync(vid->renderer, vsync) && vsync != SDL_RENDERER_VSYNC_DISABLED)
      SDL_SetRenderVSync(vid->renderer, (vsync > (int)vid->swap_interval_cap)
            ? (int)vid->swap_interval_cap : 1);

   SDL_SetRenderDrawColor(vid->renderer, 0, 0, 0, 255);

   return true;
}

static void sdl3_refresh_renderer(sdl3_video_t *vid)
{
   SDL_Rect r;

   /* We avoid clearing the screen here, since that's owned by
    * sdl3_gfx_frame(). Instead, we just update the viewport. */
   r.x = VIDEO_POS_X(vid->vp.pos);
   r.y = VIDEO_POS_Y(vid->vp.pos);
   r.w = (int)VIDEO_SCALE_W(vid->vp.dims);
   r.h = (int)VIDEO_SCALE_H(vid->vp.dims);

   SDL_SetRenderViewport(vid->renderer, &r);
}

static void sdl3_refresh_viewport(sdl3_video_t *vid)
{
   int win_w, win_h;

   /* Render coordinates are in output pixels (no logical presentation
    * is set), which on HiDPI displays differ from the point-based
    * SDL_GetWindowSize - size the viewport in pixels to match. */
   SDL_GetWindowSizeInPixels(vid->window, &win_w, &win_h);

   vid->vp.full_dims   = VIDEO_SCALE_PACK(win_w, win_h);
   /* The whole window while views draw */
   video_driver_update_viewport(&vid->vp, vid->views.active,
         vid->video.force_aspect, true);

   /* Tell the rest of the engine about our actual window dimensions
    * (mirrors sdl2_gfx / vga / gx2). */
   video_driver_set_output_dims(VIDEO_SCALE_PACK(win_w, win_h));

   vid->flags &= ~SDL3_FLAG_SHOULD_RESIZE;

   sdl3_refresh_renderer(vid);
}

static void sdl3_refresh_input_size(sdl3_video_t *vid, bool menu, bool rgb32,
      unsigned width, unsigned height)
{
   sdl3_tex_t *target = menu ? &vid->menu : &vid->frame;

   /* Pitch is deliberately not part of the recreate check: the texture
    * doesn't depend on source pitch (uploads pass it per call), so a
    * core varying pitch at the same dimensions won't churn textures.
    * A size that failed is retried only once it changes. */
   if (     (!target->tex && !target->failed)
         || target->w != width
         || target->h != height
         || target->rgb32 != rgb32)
   {
      SDL_PixelFormat format;

      sdl3_tex_zero(target);

      if (menu)
         format = rgb32 ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGBA4444;
      else /* assumes the frontend converts 0RGB1555 to RGB565 */
         format = rgb32 ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGB565;

      target->widen = SDL_PIXELFORMAT_UNKNOWN;
      if (     (format == SDL_PIXELFORMAT_RGB565
               && !(vid->flags & SDL3_FLAG_NATIVE_RGB565))
            || (format == SDL_PIXELFORMAT_RGBA4444
               && !(vid->flags & SDL3_FLAG_NATIVE_RGBA4444)))
      {
         target->widen = format;
         format        = SDL_PIXELFORMAT_ARGB8888;
      }

      target->tex    = SDL_CreateTexture(vid->renderer, format,
            SDL_TEXTUREACCESS_STREAMING, width, height);
      target->w      = width;
      target->h      = height;
      target->rgb32  = rgb32;
      target->failed = !target->tex;

      if (!target->tex)
      {
         RARCH_ERR("[SDL3] Failed to create %s texture: %s.\n",
               menu ? "menu" : "main", SDL_GetError());
         return;
      }

      if (menu)
         SDL_SetTextureScaleMode(target->tex, SDL_SCALEMODE_NEAREST);
      else
         sdl3_set_frame_scale_mode(target->tex, vid->video.smooth);

      /* Blend when displaying the menu, but disable it otherwise
       * because the alpha byte may be 0 like when rendering
       * XRGB8888 content. */
      SDL_SetTextureBlendMode(target->tex, menu ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
   }
}

/* Upload pixels into a streaming texture through SDL_LockTexture -
 * the documented fast path. SDL_UpdateTexture on a STREAMING texture
 * routes through an extra internal staging copy per call. */
static bool sdl3_stream_upload(sdl3_tex_t *target, const void *src,
      size_t src_pitch)
{
   void *dst = NULL;
   int dst_pitch = 0;
   size_t len;
   unsigned y;
   const uint8_t *in;
   uint8_t *out;

   if (!target->tex || !src)
      return false;

   if (!SDL_LockTexture(target->tex, NULL, &dst, &dst_pitch))
      return false;

   /* Copy only the bytes a row actually uses; either pitch may be
    * padded past width * bpp. */
   len = (size_t)target->w * (target->rgb32 ? 4 : 2);
   if (len > src_pitch)
      len = src_pitch;
   if (len > (size_t)dst_pitch)
      len = (size_t)dst_pitch;

   in  = (const uint8_t*)src;
   out = (uint8_t*)dst;
   if (target->widen == SDL_PIXELFORMAT_RGB565)
      conv_rgb565_argb8888(out, in, (int)target->w, (int)target->h,
            dst_pitch, (int)src_pitch);
   else if (target->widen == SDL_PIXELFORMAT_RGBA4444)
      conv_rgba4444_argb8888(out, in, (int)target->w, (int)target->h,
            dst_pitch, (int)src_pitch);
   else if (len == src_pitch && len == (size_t)dst_pitch)
      memcpy(out, in, len * target->h);
   else
      for (y = 0; y < target->h; y++)
      {
         memcpy(out, in, len);
         in  += src_pitch;
         out += dst_pitch;
      }

   SDL_UnlockTexture(target->tex);
   return true;
}

static void sdl3_menu_lend_close(sdl3_video_t *vid)
{
   if (!vid->menu_lend.pixels)
      return;
   SDL_UnlockTexture(vid->menu.tex);
   memset(&vid->menu_lend, 0, sizeof(vid->menu_lend));
}

/* Final writes go straight into a matching native texture. Converted
 * formats keep the cached source the widening path reads. */
static void *sdl3_get_menu_framebuffer(void *data, bool rgb32,
      unsigned dims, size_t *pitch)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   unsigned bpp = rgb32 ? 4 : 2;
   void *pixels;
   int row_pitch;
   if (!vid || !pitch || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return NULL;
   if (vid->menu_lend.pixels && (vid->menu_lend.dims != dims
            || vid->menu_lend.rgb32 != rgb32))
      sdl3_menu_lend_close(vid);
   if (!vid->menu.tex || vid->menu.w != VIDEO_SCALE_W(dims)
         || vid->menu.h != VIDEO_SCALE_H(dims) || vid->menu.rgb32 != rgb32
         || vid->menu.widen != SDL_PIXELFORMAT_UNKNOWN)
      return NULL;
   if (!vid->menu_lend.pixels)
   {
      if (!SDL_LockTexture(vid->menu.tex, NULL, &pixels, &row_pitch))
         return NULL;
      if (row_pitch <= 0 || (size_t)row_pitch < (size_t)VIDEO_SCALE_W(dims) * bpp
            || (unsigned)row_pitch % bpp)
      {
         SDL_UnlockTexture(vid->menu.tex);
         return NULL;
      }
      vid->menu_lend.pixels = pixels;
      vid->menu_lend.pitch = (size_t)row_pitch;
      vid->menu_lend.dims = dims;
      vid->menu_lend.rgb32 = rgb32;
   }
   *pitch = vid->menu_lend.pitch;
   return vid->menu_lend.pixels;
}

static void sdl3_views_init(sdl3_video_t *vid);
static bool sdl3_views_whole(const sdl3_video_t *vid, unsigned stereo,
      bool ui);

static void *sdl3_gfx_init(const video_info_t *video)
{
   int i;
   unsigned stereo;
   sdl3_video_t *vid = NULL;

   sdl3_set_app_metadata();

#ifdef WEBOS
   SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_BACK, "true");
   SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_EXIT, "true");
   SDL_SetHint(SDL_HINT_WEBOS_CURSOR_SLEEP_TIME, "5000");
#endif

   /* Initialize the video system. */
   if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
      return NULL;

   vid = (sdl3_video_t*)calloc(1, sizeof(*vid));
   if (!vid)
   {
      /* SDL_InitSubSystem above succeeded; undo it so the video
       * subsystem refcount doesn't leak when the frontend falls back
       * to another driver. */
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      return NULL;
   }

   RARCH_LOG("[SDL3] Available renderers (change with $SDL_RENDER_DRIVER):\n");
   for (i = 0; i < SDL_GetNumRenderDrivers(); ++i)
      RARCH_LOG("[SDL3] \t%s\n", SDL_GetRenderDriver(i));

   if (!video->fullscreen)
      RARCH_LOG("[SDL3] Creating window @ %ux%u.\n", VIDEO_SCALE_W(video->dims), VIDEO_SCALE_H(video->dims));

   /* No backend flag: SDL_CreateRenderer picks the render driver. */
   if (!sdl3_window_set_video_mode(&vid->window,
            video->dims,
            video->fullscreen, 0))
   {
      RARCH_ERR("[SDL3] Failed to init SDL window: %s.\n", SDL_GetError());
      goto error;
   }

   vid->video  = *video;
   vid->flags |= SDL3_FLAG_SHOULD_RESIZE;

   if (!sdl3_init_renderer(vid))
      goto error;

   sdl3_refresh_viewport(vid);

   sdl3_input_driver(config_get_ptr()->arrays.input_joypad_driver);

   /* Read before the first frame */
   stereo = config_get_ptr()->uints.video_stereo_mode;
   if (stereo != VIDEO_STEREO_MODE_2D)
      sdl3_views_init(vid);
   retro_atomic_store_release_int(&vid->views.fallback,
         sdl3_views_whole(vid, stereo, false) ? 1 : 0);
   retro_atomic_store_release_int(&vid->views.allowed, 1);
   video_driver_views_publish_caps(VIDEO_VIEWS_CAP_ROTATION);

   return vid;

error:
   sdl3_gfx_free(vid);
   return NULL;
}

static void sdl3_cycle_video_mode(sdl3_video_t *vid, int dir);

static void sdl3_check_window(sdl3_video_t *vid)
{
   bool quit   = false;
   bool resize = false;
   int step    = retro_atomic_load_acquire_int(&vid->mode_step);

   if (step)
   {
      retro_atomic_fetch_add_int(&vid->mode_step, -step);
      sdl3_cycle_video_mode(vid, step);
   }

   sdl3_pump_window_events(&quit, &resize);

   if (quit)
      vid->flags |= SDL3_FLAG_QUITTING;
   if (resize)
      vid->flags |= SDL3_FLAG_SHOULD_RESIZE;
}

/* Menu, statistics and widget passes compute their coordinates
 * against the full window, not the aspect-corrected game viewport
 * set by sdl3_refresh_renderer - swap viewports around those calls
 * (restore with SDL_SetRenderViewport(renderer, &saved)). */
static void sdl3_viewport_push_full(sdl3_video_t *vid, SDL_Rect *saved)
{
   SDL_Rect full;

   SDL_GetRenderViewport(vid->renderer, saved);

   full.x = 0;
   full.y = 0;
   full.w = (int)VIDEO_SCALE_W(vid->vp.full_dims);
   full.h = (int)VIDEO_SCALE_H(vid->vp.full_dims);
   SDL_SetRenderViewport(vid->renderer, &full);
}

/* Draw the retained core frame (vid->frame.tex) into the backbuffer.
 * Skipped while no core frame has arrived yet in menu-only sessions -
 * don't feed SDL a NULL texture every frame. */
static void sdl3_blit_frame(sdl3_video_t *vid)
{
   int deg;

   if (!vid->frame.tex)
      return;

   /* For 90/270 degree rotation the frame must not be clipped by the
    * aspect-corrected game viewport (see sdl2_gfx.c / issue #17893):
    * render into the full window with an explicit dst rect whose
    * width/height are the viewport's swapped, centred on the game
    * area. Even rotations keep the (viewport, NULL dst) path.
    * vid->rotation is normalized to 0/90/180/270 at set time. */
   deg = (int)vid->rotation;
   if (deg == 90 || deg == 270)
   {
      SDL_FRect dst;
      SDL_Rect  game_vp;
      dst.w = (float)VIDEO_SCALE_H(vid->vp.dims);
      dst.h = (float)VIDEO_SCALE_W(vid->vp.dims);
      dst.x = (float)(VIDEO_POS_X(vid->vp.pos) + ((int)VIDEO_SCALE_W(vid->vp.dims)  - (int)VIDEO_SCALE_H(vid->vp.dims)) / 2);
      dst.y = (float)(VIDEO_POS_Y(vid->vp.pos) + ((int)VIDEO_SCALE_H(vid->vp.dims) - (int)VIDEO_SCALE_W(vid->vp.dims))  / 2);
      SDL_SetRenderViewport(vid->renderer, NULL);
      SDL_RenderTextureRotated(vid->renderer, vid->frame.tex, NULL, &dst,
            vid->rotation, NULL, SDL_FLIP_NONE);
      game_vp.x = VIDEO_POS_X(vid->vp.pos);
      game_vp.y = VIDEO_POS_Y(vid->vp.pos);
      game_vp.w = (int)VIDEO_SCALE_W(vid->vp.dims);
      game_vp.h = (int)VIDEO_SCALE_H(vid->vp.dims);
      SDL_SetRenderViewport(vid->renderer, &game_vp);
   }
   else
      SDL_RenderTextureRotated(vid->renderer, vid->frame.tex, NULL, NULL,
            vid->rotation, NULL, SDL_FLIP_NONE);
}

/* Read the game viewport back as bottom-up BGR24 into buffer, which
 * the screenshot task sized as vp.width * vp.height * 3. Rows are
 * flipped because read_viewport callers expect bottom-up data.
 * Must run before SDL_RenderPresent - afterwards the backbuffer
 * contents are undefined on several backends. */
/* bgrx: write 32-bit B,G,R,X top row first (read_viewport_bgrx);
 * otherwise BGR24 bottom row first, as read_viewport() callers expect. */
static bool sdl3_capture_viewport(sdl3_video_t *vid, uint8_t *buffer,
      bool bgrx)
{
   SDL_Surface *surf;
   int w, h;
   bool ok = true;
   size_t bpp           = bgrx ? 4 : 3;
   SDL_PixelFormat fmt  = bgrx ? SDL_PIXELFORMAT_BGRA32
                               : SDL_PIXELFORMAT_BGR24;

   /* NULL rect = the current render viewport, which is the
    * aspect-corrected game viewport at this point in the frame. */
   surf = SDL_RenderReadPixels(vid->renderer, NULL);
   if (!surf)
   {
      RARCH_WARN("[SDL3] Failed to read viewport: %s.\n", SDL_GetError());
      return false;
   }

   /* Clamp against the viewport dimensions the caller sized its
    * buffer from, so a mismatch can never overrun it. */
   w = (surf->w < (int)VIDEO_SCALE_W(vid->vp.dims))  ? surf->w : (int)VIDEO_SCALE_W(vid->vp.dims);
   h = (surf->h < (int)VIDEO_SCALE_H(vid->vp.dims)) ? surf->h : (int)VIDEO_SCALE_H(vid->vp.dims);

   if (w < (int)VIDEO_SCALE_W(vid->vp.dims) || h < (int)VIDEO_SCALE_H(vid->vp.dims))
      memset(buffer, 0, VIDEO_SCALE_AREA(vid->vp.dims) * bpp);

   /* BGR24 is wanted bottom-up; the surface is ours to flip. Only the
    * rows that fit are read, so they are flipped to the buffer's end. */
   if (     !(bgrx || SDL_FlipSurface(surf, SDL_FLIP_VERTICAL))
         || !SDL_ConvertPixels(w, h, surf->format,
            (const uint8_t*)surf->pixels
            + (bgrx ? 0 : (size_t)(surf->h - h) * surf->pitch),
            surf->pitch, fmt, buffer,
            (int)(VIDEO_SCALE_W(vid->vp.dims) * bpp)))
   {
      RARCH_WARN("[SDL3] Failed to convert viewport data: %s.\n",
            SDL_GetError());
      ok = false;
   }

   SDL_DestroySurface(surf);
   return ok;
}

/* What a frame's placement draws read */
struct sdl3_views_draw
{
   const video_views_map_t *map;
};

static void sdl3_views_draw_direct(sdl3_video_t *vid,
      const struct sdl3_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static void sdl3_views_fill(sdl3_video_t *vid,
      const video_views_rect_t *cut, unsigned alpha);
static bool sdl3_views_target_make(sdl3_video_t *vid, SDL_Texture **t,
      unsigned dims);
static bool sdl3_views_target_retire(sdl3_video_t *vid, SDL_Texture **t);
static bool sdl3_display_geometry_reserve(sdl3_video_t *vid,
      size_t verts, size_t indices);

/* The views compositor, with these calls bound in. SDL3 takes no
 * preset: every view is drawn straight from its texture, its chain the
 * driver itself. */
#define VV_FN(name)                     sdl3_vv_##name
#define VV_DRV                          sdl3_video_t
#define VV_CHAIN                        void
#define VV_CREATE_STOCK(drv, n)         ((void*)(drv))
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct sdl3_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     sdl3_views_draw_direct(p, d, v, r, c)
#define VV_PASS(p, d, f, r, c, a)       ((void)0)
#define VV_ALPHA(p, d, a)               ((p)->views.alpha = ((a) < 255) ? (a) : 0)
#define VV_FILL(p, d, c, a)             sdl3_views_fill(p, c, a)
#define VV_TARGET                       SDL_Texture *
#define VV_TARGET_MAKE(drv, t, dims)    sdl3_views_target_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        sdl3_views_target_retire(drv, t)
#include "../video_views_draw.h"

/* The premultiplied blend, found on first use or in a stereo mode:
 * most sessions never draw views */
static void sdl3_views_init(sdl3_video_t *vid)
{
   SDL_Texture *probe;
   vid->views.tried         = true;
   vid->views.premultiplied = SDL_ComposeCustomBlendMode(
         SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
         SDL_BLENDOPERATION_ADD,
         SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
         SDL_BLENDOPERATION_ADD);
   if ((probe = SDL_CreateTexture(vid->renderer, SDL_PIXELFORMAT_ARGB8888,
               SDL_TEXTUREACCESS_TARGET, 1, 1)))
   {
      vid->views.layer = SDL_SetTextureBlendMode(probe,
            vid->views.premultiplied);
      SDL_DestroyTexture(probe);
   }
   if (!vid->views.layer)
      RARCH_LOG("[SDL3] Views drawn without the UI layer: the renderer "
            "blends no premultiplied colour.\n");
}

/* Without a map, whether one would be drawn whole: in anaglyph, after
 * a view could not be written, and with @ui in each eye once the layer
 * is known missing */
static bool sdl3_views_whole(const sdl3_video_t *vid, unsigned stereo,
      bool ui)
{
   return vid->views.write_failed
      || stereo == VIDEO_STEREO_MODE_ANAGLYPH
      || (vid->views.tried && !vid->views.layer && ui);
}

static bool sdl3_views_target_retire(sdl3_video_t *vid, SDL_Texture **t)
{
   if (*t)
      SDL_DestroyTexture(*t);
   *t = NULL;
   return true;
}

/* A render target of ARGB8 sized @dims */
static bool sdl3_views_target_make(sdl3_video_t *vid, SDL_Texture **t,
      unsigned dims)
{
   if ((*t = SDL_CreateTexture(vid->renderer, SDL_PIXELFORMAT_ARGB8888,
               SDL_TEXTUREACCESS_TARGET, (int)VIDEO_SCALE_W(dims),
               (int)VIDEO_SCALE_H(dims))))
      return true;
   RARCH_WARN("[SDL3] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   return false;
}

static void sdl3_views_release_textures(sdl3_video_t *vid)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (vid->views.tex[i])
         SDL_DestroyTexture(vid->views.tex[i]);
      vid->views.tex[i]      = NULL;
      vid->views.tex_dims[i] = 0;
   }
}

static void sdl3_views_release(sdl3_video_t *vid)
{
   sdl3_views_release_textures(vid);
   sdl3_vv_target_drop(vid, &vid->views.canvas_target, &vid->views.canvas);
   sdl3_vv_target_drop(vid, &vid->views.ui_target, &vid->views.ui);
}

/* An SDL rectangle from a top-left one */
static void sdl3_views_rect(const video_views_rect_t *r, SDL_Rect *out)
{
   out->x = VIDEO_POS_X(r->pos);
   out->y = VIDEO_POS_Y(r->pos);
   out->w = (int)VIDEO_SCALE_W(r->dims);
   out->h = (int)VIDEO_SCALE_H(r->dims);
}

static void sdl3_views_frect(const video_views_rect_t *r, SDL_FRect *out)
{
   out->x = (float)VIDEO_POS_X(r->pos);
   out->y = (float)VIDEO_POS_Y(r->pos);
   out->w = (float)VIDEO_SCALE_W(r->dims);
   out->h = (float)VIDEO_SCALE_H(r->dims);
}

/* Quad @n of a geometry batch: x0,y0..x1,y1 over u0,v0..u1,v1, white */
static void sdl3_quad(SDL_Vertex *verts, int *indices, size_t n,
      float x0, float y0, float x1, float y1,
      float u0, float v0, float u1, float v1)
{
   static const SDL_FColor white = { 1.0f, 1.0f, 1.0f, 1.0f };
   static const int order[6]     = { 0, 1, 2, 2, 1, 3 };
   size_t b                      = n * 4;
   unsigned k;

   verts[b + 0].position.x  = x0;
   verts[b + 0].position.y  = y0;
   verts[b + 0].tex_coord.x = u0;
   verts[b + 0].tex_coord.y = v0;
   verts[b + 1].position.x  = x1;
   verts[b + 1].position.y  = y0;
   verts[b + 1].tex_coord.x = u1;
   verts[b + 1].tex_coord.y = v0;
   verts[b + 2].position.x  = x0;
   verts[b + 2].position.y  = y1;
   verts[b + 2].tex_coord.x = u0;
   verts[b + 2].tex_coord.y = v1;
   verts[b + 3].position.x  = x1;
   verts[b + 3].position.y  = y1;
   verts[b + 3].tex_coord.x = u1;
   verts[b + 3].tex_coord.y = v1;
   for (k = 0; k < 4; k++)
      verts[b + k].color = white;
   for (k = 0; k < 6; k++)
      indices[n * 6 + k] = (int)(b + (size_t)order[k]);
}

/* View @view over @dst, cut to @cut, from its texture, turned as the
 * frame is: about @dst's centre, the turned view filling it */
static void sdl3_views_draw_direct(sdl3_video_t *vid,
      const struct sdl3_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   SDL_FRect r;
   SDL_Rect c;
   bool clip;
   int deg = ((int)vid->rotation) % 360;
   unsigned base_rot, eff_rot;
   double angle;
   if (!vid->views.tex[view])
      return;
   if (deg < 0)
      deg += 360;
   base_rot = (4u - ((unsigned)deg / 90u)) & 3u;
   eff_rot  = (base_rot + vid->views.layout.turn) & 3u;
   angle    = (double)((270u * eff_rot) % 360u);
   sdl3_views_frect(dst, &r);
   sdl3_views_rect(cut, &c);
   /* Setting the clip flushes what is batched, so it is set only for a
    * placement that reaches past its cut. @r is still the drawn extent:
    * a turned view fills it. */
   clip = !(  (float)c.x <= r.x
           && (float)c.y <= r.y
           && (float)(c.x + c.w) >= r.x + r.w
           && (float)(c.y + c.h) >= r.y + r.h);
   if (eff_rot & 1u)
   {
      float w = r.w;
      r.x    += (r.w - r.h) / 2.0f;
      r.y    += (r.h - w) / 2.0f;
      r.w     = r.h;
      r.h     = w;
   }
   SDL_SetTextureBlendMode(vid->views.tex[view], vid->views.alpha
         ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
   SDL_SetTextureAlphaModFloat(vid->views.tex[view], vid->views.alpha
         ? (float)vid->views.alpha / 255.0f : 1.0f);
   if (clip)
      SDL_SetRenderClipRect(vid->renderer, &c);
   SDL_RenderTextureRotated(vid->renderer, vid->views.tex[view], NULL, &r,
         angle, NULL, SDL_FLIP_NONE);
   if (clip)
      SDL_SetRenderClipRect(vid->renderer, NULL);
}

/* @cut black at @alpha, for a blank inset */
static void sdl3_views_fill(sdl3_video_t *vid,
      const video_views_rect_t *cut, unsigned alpha)
{
   SDL_FRect c;
   sdl3_views_frect(cut, &c);
   SDL_SetRenderDrawBlendMode(vid->renderer, (alpha < 255)
         ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
   SDL_SetRenderDrawColor(vid->renderer, 0, 0, 0, (Uint8)alpha);
   SDL_RenderFillRect(vid->renderer, &c);
   SDL_SetRenderDrawBlendMode(vid->renderer, SDL_BLENDMODE_NONE);
   SDL_SetRenderDrawColor(vid->renderer, 0, 0, 0, 255);
}

/* Whether the UI is drawn this frame into the layer per eye: @menu the
 * menu is up */
static bool sdl3_views_ui_wanted(sdl3_video_t *vid,
      video_frame_info_t *video_info, const char *msg, bool per_eye)
{
   bool menu = vid->menu.active && vid->menu.tex;
#ifdef HAVE_MENU
   menu = menu || (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE);
#endif
   return VIDEO_VIEWS_UI_WANTED(per_eye, menu, msg,
         video_info->statistics_show,
         video_info->widgets_visible);
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes, in *blend
 * whether into the canvas, and in *fallback whether a map, sent or
 * not, is drawn whole. Drawn whole for anaglyph, whose colours no
 * blend makes, and when the UI would need a layer the renderer can't
 * blend. */
static bool sdl3_views_setup(sdl3_video_t *vid,
      video_frame_info_t *video_info, const char *msg, bool *blend,
      bool *fallback, void **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   bool views, whole;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen  = video_info->views.num_views && layout->offscreen;
   unsigned stereo = video_info->views_settings.stereo_mode;

   if (     (video_info->views.num_views || stereo != VIDEO_STEREO_MODE_2D)
         && !vid->views.tried)
      sdl3_views_init(vid);
   *blend = offscreen
      && layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED
      && sdl3_vv_target_ensure(vid, &vid->views.canvas_target,
            &vid->views.canvas, layout->canvas_dims);
   /* A frame without the blend modes frees the canvas. */
   if (!offscreen)
      sdl3_vv_target_drop(vid, &vid->views.canvas_target,
            &vid->views.canvas);
   views = video_info->views.num_views
      && !vid->views.write_failed
      && (!offscreen || *blend)
      && (vid->views.layer || !sdl3_views_ui_wanted(vid, video_info, msg,
            video_views_ui_per_eye(&video_info->views, layout, true)))
      && video_views_fit_frame(&video_info->views, vid->views.frame_dims)
      && sdl3_vv_pick_chains(vid, &vid->views.chains, &video_info->views,
            layout, true, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend = views && *blend;
   /* Without a map, what one would get */
   whole = sdl3_views_whole(vid, stereo, sdl3_views_ui_wanted(vid,
            video_info, msg,
               stereo == VIDEO_STEREO_MODE_SBS_HALF
            || stereo == VIDEO_STEREO_MODE_SBS_FULL
            || stereo == VIDEO_STEREO_MODE_TOP_BOTTOM));
   *fallback = video_info->views.num_views ? !views : whole;
   if (views && !vid->views.direct_seen)
   {
      vid->views.direct_seen = true;
      RARCH_LOG("[SDL3] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Each drawn view of the frame at @frame, @pitch bytes a row, written
 * straight into its own texture: no copy. An RGB565 view is widened on
 * the way in, its bits repeated as every other driver's are. False when
 * a drawn view can't be written. */
static bool sdl3_views_write(sdl3_video_t *vid, const video_views_map_t *map,
      void *const *chains, const void *frame, unsigned pitch)
{
   unsigned i;
   bool rgb32  = vid->video.rgb32;
   size_t bpp  = rgb32 ? 4 : 2;
   for (i = 0; i < map->num_views; i++)
   {
      void *pixels;
      int out_pitch;
      const struct retro_video_view *v = &map->views[i];
      unsigned dims   = VIDEO_SCALE_PACK(v->width, v->height);
      const uint8_t *src = (const uint8_t*)frame
         + (size_t)v->y * pitch + (size_t)v->x * bpp;
      if (!chains[i])
         continue;
      if (!vid->views.tex[i] || vid->views.tex_dims[i] != dims)
      {
         if (vid->views.tex[i])
            SDL_DestroyTexture(vid->views.tex[i]);
         vid->views.tex_dims[i] = 0;
         if (!(vid->views.tex[i] = SDL_CreateTexture(vid->renderer,
                     SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING,
                     (int)v->width, (int)v->height)))
         {
            RARCH_WARN("[SDL3] Views can't write a %ux%u view. "
                  "Drawing the frame whole.\n", v->width, v->height);
            return false;
         }
         SDL_SetTextureScaleMode(vid->views.tex[i], vid->video.smooth
               ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
         SDL_SetTextureBlendMode(vid->views.tex[i], SDL_BLENDMODE_NONE);
         vid->views.tex_dims[i] = dims;
      }
      if (!SDL_LockTexture(vid->views.tex[i], NULL, &pixels, &out_pitch))
         return false;
      if (rgb32)
      {
         unsigned y;
         for (y = 0; y < v->height; y++)
            memcpy((uint8_t*)pixels + (size_t)y * out_pitch,
                  src + (size_t)y * pitch, (size_t)v->width * 4);
      }
      else
         conv_rgb565_argb8888(pixels, src, (int)v->width, (int)v->height,
               out_pitch, (int)pitch);
      SDL_UnlockTexture(vid->views.tex[i]);
   }
   return true;
}

/* Draws the last frame's views into the window, or with a canvas into
 * that, whose halves then go to the window's even and odd rows */
static void sdl3_views_render(sdl3_video_t *vid)
{
   struct sdl3_views_draw d;
   const video_views_layout_t *layout = &vid->views.layout;
   bool blend    = vid->views.blend;
   unsigned dims = blend ? layout->canvas_dims : vid->views.dims;

   d.map = &vid->views.map;
   if (blend)
   {
      SDL_SetRenderTarget(vid->renderer, vid->views.canvas);
      SDL_RenderClear(vid->renderer);
   }
   else
      SDL_SetRenderViewport(vid->renderer, NULL);
   sdl3_vv_draw_placements(vid, &d, layout, vid->views.drawn,
         blend || !layout->offscreen, dims, &vid->views.picks,
         vid->views.picks.stocked);
   if (blend)
   {
      SDL_FRect src;
      int y, h    = (int)VIDEO_SCALE_H(vid->views.dims);
      float w     = (float)VIDEO_SCALE_W(vid->views.dims);
      float cw    = (float)VIDEO_SCALE_W(layout->canvas_dims);
      float ch    = (float)VIDEO_SCALE_H(layout->canvas_dims);
      size_t rows = (size_t)(h / 2);
      SDL_SetRenderTarget(vid->renderer, NULL);
      SDL_SetRenderViewport(vid->renderer, NULL);
      SDL_SetTextureBlendMode(vid->views.canvas, SDL_BLENDMODE_NONE);
      SDL_SetTextureScaleMode(vid->views.canvas, SDL_SCALEMODE_NEAREST);
      /* Even rows from the left half, odd from the right, from the top */
      src.x = 0.0f;
      src.y = 0.0f;
      src.w = w;
      src.h = (float)h;
      SDL_RenderTexture(vid->renderer, vid->views.canvas, &src, &src);
      /* The odd rows as one draw */
      if (     rows
            && cw > 0.0f && ch > 0.0f
            && sdl3_display_geometry_reserve(vid, rows * 4, rows * 6))
      {
         SDL_Vertex *verts = (SDL_Vertex*)vid->display_verts;
         int *indices      = vid->display_indices;
         size_t n          = 0;
         /* The right half, every row of it */
         float u0          = w / cw;
         float u1          = (w + w) / cw;
         for (y = 1; y < h; y += 2, n++)
            sdl3_quad(verts, indices, n,
                  0.0f, (float)y, w, (float)(y + 1),
                  u0, (float)y / ch, u1, (float)(y + 1) / ch);
         SDL_RenderGeometry(vid->renderer, vid->views.canvas, verts,
               (int)(n * 4), indices, (int)(n * 6));
      }
      else
      {
         /* No room for the batch: a draw per row */
         SDL_FRect dst;
         src.x = w;
         src.h = 1.0f;
         dst.x = 0.0f;
         dst.w = w;
         dst.h = 1.0f;
         for (y = 1; y < h; y += 2)
         {
            src.y = dst.y = (float)y;
            SDL_RenderTexture(vid->renderer, vid->views.canvas, &src, &dst);
         }
      }
   }
}

/* Moves UI drawing into the UI layer, laid out at one eye's size */
static void sdl3_views_ui_begin(sdl3_video_t *vid,
      video_frame_info_t *video_info)
{
   unsigned ui_dims = video_info->views_layout.ui_dims;
   SDL_SetRenderTarget(vid->renderer, vid->views.ui);
   SDL_SetRenderDrawColor(vid->renderer, 0, 0, 0, 0);
   SDL_RenderClear(vid->renderer);
   SDL_SetRenderDrawColor(vid->renderer, 0, 0, 0, 255);
   /* Menus and widgets size from video_info->dims, fonts and the
    * passes below from vp.full_dims, a menu texture from the game
    * viewport, fitted to the layer. */
   video_views_ui_enter(&vid->views.saved, &video_info->dims,
         &vid->vp.full_dims, ui_dims);
   vid->views.vp = vid->vp;
   video_driver_update_viewport(&vid->vp, false, vid->video.force_aspect,
         true);
}

/* Back onto the window, and the UI layer into each eye's area. It was
 * drawn over transparent black, so its colour is premultiplied. */
static void sdl3_views_ui_end(sdl3_video_t *vid,
      video_frame_info_t *video_info)
{
   unsigned a;
   const video_views_layout_t *layout = &video_info->views_layout;
   vid->vp = vid->views.vp;
   video_views_ui_leave(&vid->views.saved, &video_info->dims,
         &vid->vp.full_dims);
   SDL_SetRenderTarget(vid->renderer, NULL);
   SDL_SetRenderViewport(vid->renderer, NULL);
   SDL_SetTextureBlendMode(vid->views.ui, vid->views.premultiplied);
   /* Only full side by side places it unscaled. */
   SDL_SetTextureScaleMode(vid->views.ui,
         (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
         ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
   for (a = 0; a < layout->num_areas; a++)
   {
      SDL_FRect r;
      sdl3_views_frect(&layout->areas[a], &r);
      SDL_RenderTexture(vid->renderer, vid->views.ui, NULL, &r);
   }
   sdl3_refresh_renderer(vid);
}

/* A menu texture's place while views draw: the game viewport is the
 * whole window, so fitted to it as that viewport would be */
static void sdl3_views_menu_rect(sdl3_video_t *vid, SDL_FRect *out)
{
   struct video_viewport vp;
   vp.pos       = 0;
   vp.dims      = 0;
   vp.full_dims = vid->vp.full_dims;
   video_driver_update_viewport(&vp, false, vid->video.force_aspect, true);
   out->x       = (float)VIDEO_POS_X(vp.pos);
   out->y       = (float)VIDEO_POS_Y(vp.pos);
   out->w       = (float)VIDEO_SCALE_W(vp.dims);
   out->h       = (float)VIDEO_SCALE_H(vp.dims);
}

static void sdl3_set_view_count(void *data, unsigned count)
{
   unsigned i;
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   vid->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = vid->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      vid->views.chains.stock[i] = NULL;
}

/* Menu, statistics, widgets and OSD text all compute their
 * coordinates against VIDEO_SCALE_W(video_info->dims)/height - the full window
 * dimensions - and every viewport change flushes SDL's render batch.
 * Run all of these passes under a single full-window viewport switch,
 * restoring the game viewport at the end (readback and the next
 * frame's blit rely on it). */
static void sdl3_render_ui(sdl3_video_t *vid, const char *msg,
      video_frame_info_t *video_info, bool overlays)
{
   SDL_Rect saved_vp;
   const char *stat_text          = video_info->stat_text;
   struct font_params *osd_params = (struct font_params*)
         &video_info->osd_stat_params;
   bool menu_is_alive             = false;
   bool widgets_active            = false;
   bool overlay_visible           = false;
   bool menu_visible;
   bool show_stats;
#ifdef HAVE_MENU
   bool post_menu = false;
#endif

#ifdef HAVE_MENU
   menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) != 0;
   /* With no menu alive menu_driver_frame draws nothing - keep the
    * call outside the viewport switch. */
   if (!menu_is_alive)
      menu_driver_frame(false, video_info);
#endif
#ifdef HAVE_GFX_WIDGETS
   widgets_active = video_info->widgets_active;
#endif

   /* An active menu supplies its own visibility decision below. */
   show_stats = video_info->statistics_show
         && stat_text && stat_text[0] != '\0' && !menu_is_alive;

   menu_visible = vid->menu.active && vid->menu.tex;

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   overlay_visible = overlays && vid->overlays_enabled && vid->overlays_size;
#endif

   if (   !menu_is_alive && !widgets_active && !show_stats
       && !menu_visible && !overlay_visible && !(msg && *msg))
      return;

   sdl3_viewport_push_full(vid, &saved_vp);

#ifdef HAVE_OVERLAY
   if (overlay_visible && video_info->overlay_behind_menu)
      sdl3_overlays_render(vid);
#endif

#ifdef HAVE_MENU
   if (menu_is_alive)
      post_menu = menu_driver_frame_before_texture(true, video_info);
#endif

   /* RGUI renders into vid->menu.tex; composite it over the game
    * area explicitly, since the full-window viewport is active. */
   if (menu_visible)
   {
      SDL_FRect menu_dst;
      menu_dst.x = (float)VIDEO_POS_X(vid->vp.pos);
      menu_dst.y = (float)VIDEO_POS_Y(vid->vp.pos);
      menu_dst.w = (float)VIDEO_SCALE_W(vid->vp.dims);
      menu_dst.h = (float)VIDEO_SCALE_H(vid->vp.dims);
      if (vid->views.active)
         sdl3_views_menu_rect(vid, &menu_dst);
      SDL_SetTextureScaleMode(vid->menu.tex, video_info->menu_linear_filter
            ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
      SDL_RenderTexture(vid->renderer, vid->menu.tex, NULL, &menu_dst);
   }

   /* "Display Statistics" overlay, between the menu composite and
    * widgets to match gdi/d3d8/d3d9 order. */
#ifdef HAVE_MENU
   if (post_menu)
      menu_driver_frame_after_texture(video_info);
#endif
   if (show_stats)
      font_driver_render_msg(vid, stat_text,
            video_info->stat_text_len, osd_params, NULL);

#ifdef HAVE_OVERLAY
   if (overlay_visible && !video_info->overlay_behind_menu)
      sdl3_overlays_render(vid);
#endif

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
      gfx_widgets_frame(video_info);
#endif

   /* Legacy yellow-text OSD messages (when widgets don't handle
    * them). Routed through the raster-font OSD instance - there is
    * no paletted bitmap font path on SDL3. */
   if (msg)
      font_driver_render_msg(vid, msg, strlen(msg), NULL, NULL);

   SDL_SetRenderViewport(vid->renderer, &saved_vp);
}

/* Whether @frame lies in the texture lent to the core */
static bool sdl3_sw_lend_holds(const sdl3_video_t *vid, const void *frame)
{
   uintptr_t base = (uintptr_t)vid->sw_lend.pixels;
   uintptr_t p    = (uintptr_t)frame;
   return base && p >= base && p - base
      < VIDEO_SCALE_H(vid->sw_lend.dims) * vid->sw_lend.pitch;
}

/* Unlocked, its memory gone: a cached frame in it goes first */
static void sdl3_sw_lend_close(sdl3_video_t *vid, bool retire)
{
   if (!vid->sw_lend.pixels)
      return;
   if (retire)
      video_driver_cached_frame_retire();
   SDL_UnlockTexture(vid->frame.tex);
   vid->sw_lend.pixels = NULL;
}

/* A frame pushed with the texture lent. True when it is the loan, now
 * in the texture. A window of the loan comes out into scratch first;
 * one that cannot be is dropped, *frame NULL. A core pushing windows
 * is lent no more. */
static bool sdl3_sw_lend_take(sdl3_video_t *vid, const void **frame,
      unsigned dims, unsigned *pitch)
{
   bool held;
   if (!vid->sw_lend.pixels)
      return false;
   held = sdl3_sw_lend_holds(vid, *frame);
   if (     *frame == vid->sw_lend.pixels && dims == vid->sw_lend.dims
         && *pitch == vid->sw_lend.pitch)
   {
      sdl3_sw_lend_close(vid, true);
      return true;
   }
   if (held)
   {
      unsigned y;
      unsigned bpp      = vid->video.rgb32 ? 4 : 2;
      size_t tight      = (size_t)VIDEO_SCALE_W(dims) * bpp;
      size_t rows       = VIDEO_SCALE_H(dims);
      size_t room       = VIDEO_SCALE_H(vid->sw_lend.dims) * vid->sw_lend.pitch
         - (size_t)((uintptr_t)*frame - (uintptr_t)vid->sw_lend.pixels);
      const uint8_t *in = (const uint8_t*)*frame;
      if (     !tight || !rows || room < tight
            || rows * tight > vid->sw_lend.scratch_size
            || (rows - 1) * (size_t)*pitch > room - tight)
         *frame = NULL;
      else
      {
         for (y = 0; y < rows; y++, in += *pitch)
            memcpy(vid->sw_lend.scratch + y * tight, in, tight);
         *frame = vid->sw_lend.scratch;
         *pitch = (unsigned)tight;
      }
      /* The texture goes to the window's size for this and would have
       * to be remade, blank, for every loan: not lent at this size again */
      vid->sw_lend.declined_dims = vid->sw_lend.dims;
   }
   sdl3_sw_lend_close(vid, held);
   return false;
}

/* Lends the frame texture itself where SDL hands out memory at the
 * frame's tight pitch and the format needs no widening. Write only:
 * what SDL hands out may be a mapping that reads back slowly or not at
 * all. A loan left open across a dupe is lent again. */
static bool sdl3_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   unsigned dims, bpp;
   size_t tight, size;
   void *pixels;
   int pitch;

   if (     !vid || !fb || !vid->renderer || !fb->width || !fb->height
         || (fb->access_flags & RETRO_MEMORY_ACCESS_READ))
      return false;
   dims  = VIDEO_SCALE_PACK(fb->width, fb->height);
   bpp   = vid->video.rgb32 ? 4 : 2;
   tight = (size_t)fb->width * bpp;
   if (vid->sw_lend.pixels && vid->sw_lend.dims != dims)
      sdl3_sw_lend_close(vid, false);
   if (!vid->sw_lend.pixels)
   {
      if (vid->sw_lend.declined_dims == dims)
         return false;
      size = tight * fb->height;
      if (size > vid->sw_lend.scratch_size)
      {
         uint8_t *tmp = (uint8_t*)realloc(vid->sw_lend.scratch, size);
         if (!tmp)
            return false;
         vid->sw_lend.scratch      = tmp;
         vid->sw_lend.scratch_size = size;
      }
      vid->frame_held.held_src = NULL;
      sdl3_refresh_input_size(vid, false, vid->video.rgb32,
            fb->width, fb->height);
      if (     !vid->frame.tex
            || vid->frame.widen != SDL_PIXELFORMAT_UNKNOWN
            || !SDL_LockTexture(vid->frame.tex, NULL, &pixels, &pitch))
         return false;
      if ((size_t)pitch != tight)
      {
         SDL_UnlockTexture(vid->frame.tex);
         vid->sw_lend.declined_dims = dims;
         return false;
      }
      vid->sw_lend.pixels = pixels;
      vid->sw_lend.pitch  = tight;
      vid->sw_lend.dims   = dims;
   }
   fb->data         = vid->sw_lend.pixels;
   fb->pitch        = vid->sw_lend.pitch;
   fb->format       = vid->video.rgb32
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   fb->memory_flags = 0;
   return true;
}

static bool sdl3_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   sdl3_video_t *vid = (sdl3_video_t*)data;
   void *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
   bool views_blend  = false;
   bool views_whole  = false;
   bool views_per_eye, views_ui, views;

   /* No programmable pipeline: XMB's animated backgrounds can't draw,
    * so it falls back to its gradient rather than a wasted quad. */
   video_info->menu_shader_pipeline = 0;

   if (frame)
   {
      if (dims != vid->views.frame_dims)
         vid->views.write_failed = false;
      vid->views.frame_dims = dims;
   }
   views = sdl3_views_setup(vid, video_info, msg, &views_blend,
         &views_whole, view_chains, view_rects, &view_picks);
   if (     views && frame
         && !sdl3_views_write(vid, &video_info->views, view_chains,
            frame, pitch))
   {
      vid->views.write_failed = true;
      views                   = false;
      views_whole             = true;
   }
   /* vid->vp is the whole window while views draw. */
   if (views != vid->views.active)
   {
      vid->views.active = views;
      vid->flags       |= SDL3_FLAG_SHOULD_RESIZE;
      /* Kept through a fallback, whose next frame may be a dupe that
       * draws them again; not once the core stops sending views */
      if (!views && !video_info->views.num_views)
         sdl3_views_release_textures(vid);
   }
   if (!video_views_chains_behind(&vid->views.chains, &video_info->views))
      retro_atomic_store_release_int(&vid->views.fallback,
            views_whole ? 1 : 0);

   if (vid->flags & SDL3_FLAG_SHOULD_RESIZE)
      sdl3_refresh_viewport(vid);

   /* Clear every frame, even menu-only ones: after SDL_RenderPresent
    * the back buffer is undefined on several backends. */
   SDL_RenderClear(vid->renderer);

   if (views)
   {
      /* Kept for the viewport readback to draw again */
      unsigned i;
      vid->views.map    = video_info->views;
      video_views_layout_copy(&vid->views.layout, &video_info->views_layout);
      vid->views.dims   = video_info->dims;
      vid->views.blend  = views_blend;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         vid->views.drawn[i] = view_chains[i];
      vid->views.picks  = view_picks;
      vid->frame_held.held_src = NULL;
      sdl3_views_render(vid);
      sdl3_refresh_renderer(vid);
      if (frame)
         sdl3_sw_lend_close(vid, sdl3_sw_lend_holds(vid, frame));
   }
   else
   {
      bool in_place = frame && sdl3_sw_lend_take(vid, &frame, dims, &pitch);
      if (in_place)
         vid->frame_held.held_src = NULL;
      else if (frame && (!vid->frame.tex
               || !video_frame_held_is(&vid->frame_held, frame, dims, pitch,
                  video_info)))
      {
         sdl3_refresh_input_size(vid, false, vid->video.rgb32, width, height);
         video_frame_held_set(&vid->frame_held,
               sdl3_stream_upload(&vid->frame, frame, pitch)
               ? frame : NULL, dims, pitch, video_info);
      }

      sdl3_blit_frame(vid);
   }

   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, true);
   if (!views_per_eye)
      sdl3_vv_target_drop(vid, &vid->views.ui_target, &vid->views.ui);
   views_ui = vid->views.layer
      && sdl3_views_ui_wanted(vid, video_info, msg, views_per_eye)
      && sdl3_vv_target_ensure(vid, &vid->views.ui_target,
            &vid->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
      sdl3_views_ui_begin(vid, video_info);

   sdl3_render_ui(vid, msg, video_info, !views_per_eye);

   if (views_ui)
      sdl3_views_ui_end(vid, video_info);

   SDL_RenderPresent(vid->renderer);

   sdl3_window_update_title(vid->window);

   return true;
}

static void sdl3_gfx_set_nonblock_state(void *data, bool toggle,
      bool adaptive_vsync_enabled, unsigned swap_interval)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   int vsync;

   vid->video.vsync  = !toggle;

   /* When toggle is true, it means non-blocking (vsync off). Otherwise
    * use the configured swap interval where:
    * 1: every refresh
    * 2: every other */
   if (toggle)
      vsync = SDL_RENDERER_VSYNC_DISABLED;
   else if (adaptive_vsync_enabled && swap_interval <= 1)
      vsync = SDL_RENDERER_VSYNC_ADAPTIVE;
   else
      vsync = (swap_interval > 0) ? (int)swap_interval : 1;

   if (vid->renderer)
   {
      /* Adaptive vsync and higher intervals aren't supported by every
       * backend; fall back to the largest interval taken, or 1 if SDL
       * rejects the requested value. */
      if (!SDL_SetRenderVSync(vid->renderer, vsync) && vsync != SDL_RENDERER_VSYNC_DISABLED)
         SDL_SetRenderVSync(vid->renderer,
               (vsync > (int)vid->swap_interval_cap)
               ? (int)vid->swap_interval_cap : 1);
   }
}

/* What sdl3_init_renderer found the renderer takes. */
static unsigned sdl3_get_swap_interval_cap(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   return vid ? vid->swap_interval_cap : 1;
}

static bool sdl3_gfx_alive(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   sdl3_check_window(vid);
   return !(vid->flags & SDL3_FLAG_QUITTING);
}

static bool sdl3_gfx_has_windowed(void *data)
{
   /* kmsdrm backend has no windowing. Everything is an exclusive
    * fullscreen surface. */
   return !string_is_equal(SDL_GetCurrentVideoDriver(), "kmsdrm");
}

#ifdef HAVE_THREADS
/* The streaming upload consumes its cached source before returning. */
static void *sdl3_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   unsigned i;
   if (!id)
      return NULL;
   *id = 0;
   if (!vid || !size)
      return NULL;
   for (i = 0; i < SDL3_MENU_MEM_MAX; i++)
      if (!vid->menu_mem[i])
      {
         if (!(vid->menu_mem[i] = memalign_alloc(64, size)))
            return NULL;
         *id = (uintptr_t)i + 1;
         return vid->menu_mem[i];
      }
   return NULL;
}

static bool sdl3_menu_mem_ready(void *data, uintptr_t id)
{
   (void)data;
   (void)id;
   return true;
}

static void sdl3_menu_mem_free(void *data, uintptr_t id)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || !id || id > SDL3_MENU_MEM_MAX)
      return;
   memalign_free(vid->menu_mem[id - 1]);
   vid->menu_mem[id - 1] = NULL;
}
#endif

static void sdl3_gfx_free(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
#ifdef HAVE_THREADS
   unsigned i;
#endif
   if (!vid)
      return;

   /* Make sure the on-screen display font is cleared out. */

   sdl3_sw_lend_close(vid, true);
   free(vid->sw_lend.scratch);
   sdl3_menu_lend_close(vid);
#ifdef HAVE_THREADS
   for (i = 0; i < SDL3_MENU_MEM_MAX; i++)
      sdl3_menu_mem_free(vid, (uintptr_t)i + 1);
#endif
   sdl3_tex_zero(&vid->frame);
   sdl3_tex_zero(&vid->menu);
   if (vid->renderer)
      sdl3_views_release(vid);

#ifdef HAVE_OVERLAY
   sdl3_overlay_free(vid);
#endif

   free(vid->display_verts);
   free(vid->display_indices);

   if (vid->window)
      SDL_StopTextInput(vid->window);

   if (vid->renderer)
      SDL_DestroyRenderer(vid->renderer);

   if (vid->window)
      SDL_DestroyWindow(vid->window);

   SDL_QuitSubSystem(SDL_INIT_VIDEO);

   free(vid);
}

static void sdl3_gfx_set_rotation(void *data, unsigned rotation)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (vid)
      vid->rotation = (double)((270 * rotation) % 360);
}

static void sdl3_gfx_viewport_info(void *data, struct video_viewport *vp)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   *vp = vid->vp;
}

/* The backbuffer contents after SDL_RenderPresent are undefined on
 * several backends, so the presented frame can't be read directly.
 * The last core frame is still retained in vid->frame.tex, though:
 * redraw it into the backbuffer and capture that. Nothing here is
 * presented - the next real frame starts with a full clear - so
 * this scratch rendering is never visible. Menu/widget/OSD passes
 * are not replayed; the capture is the raw game viewport, or the
 * views. */
static bool sdl3_gfx_redraw_and_capture(sdl3_video_t *vid, uint8_t *buffer,
      bool bgrx)
{
   SDL_RenderClear(vid->renderer);
   if (vid->views.active)
   {
      sdl3_views_render(vid);
      sdl3_refresh_renderer(vid);
   }
   else
      sdl3_blit_frame(vid);

   return sdl3_capture_viewport(vid, buffer, bgrx);
}

static bool sdl3_gfx_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   return sdl3_gfx_redraw_and_capture((sdl3_video_t*)data, buffer, false);
}

static bool sdl3_gfx_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   *bottom_up = false;
   return sdl3_gfx_redraw_and_capture((sdl3_video_t*)data, buffer, true);
}

/* Applies a new window size / fullscreen in place, without tearing
 * down the entire driver. */
static void sdl3_poke_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;

   if (!vid || !vid->window)
      return;

   if (!sdl3_window_set_video_mode(&vid->window, dims, fullscreen, 0))
   {
      RARCH_WARN("[SDL3] Failed to set video mode: %s.\n", SDL_GetError());
      return;
   }

   /* On the next frame, recompute the viewport pixel size. */
   vid->flags            |= SDL3_FLAG_SHOULD_RESIZE;
   vid->video.dims        = dims;
   vid->video.fullscreen  = fullscreen;
}

static void sdl3_poke_set_filtering(void *data, unsigned index, bool smooth, bool ctx_scaling)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   vid->video.smooth = smooth;
   /* SDL3 can retag the sampler in place - no need to drop and
    * recreate the streaming texture. */
   if (vid->frame.tex)
      sdl3_set_frame_scale_mode(vid->frame.tex, smooth);
   {
      unsigned i;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (vid->views.tex[i])
            sdl3_set_frame_scale_mode(vid->views.tex[i], smooth);
   }
}

/* Retrieves the exclusive full screen display mode of the window, or
 * NULL when the window is windowed or in borderless full screen. */
static const SDL_DisplayMode *sdl3_current_video_mode(sdl3_video_t *vid)
{
   if (!vid || !vid->window)
      return NULL;
   /* SDL_WINDOW_FULLSCREEN covers borderless full screen as well, where
    * the mode is left at the desktop's and must not be switched. */
   if (!(SDL_GetWindowFlags(vid->window) & SDL_WINDOW_FULLSCREEN))
      return NULL;
   return SDL_GetWindowFullscreenMode(vid->window);
}

static void sdl3_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   const SDL_DisplayMode *mode;

   if (!vid || !vid->window)
      return;

   if (!(mode = sdl3_current_video_mode(vid)))
   {
      int w = 0, h = 0;
      SDL_GetWindowSizeInPixels(vid->window, &w, &h);
      *dims = VIDEO_SCALE_PACK((unsigned)w, (unsigned)h);
      return;
   }

   /* A mode is sized in points */
   *dims = VIDEO_SCALE_PACK(
         (unsigned)(mode->w * (mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f) + 0.5f),
         (unsigned)(mode->h * (mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f) + 0.5f));
   SDL_snprintf(desc, desc_len, "%.2f Hz", mode->refresh_rate);
}

/* Switch the display's fullscreen mode to the next one in the list. */
static void sdl3_cycle_video_mode(sdl3_video_t *vid, int dir)
{
   int i;
   int count = 0;
   int index = 0;
   const SDL_DisplayMode *current = NULL;
   const SDL_DisplayMode *target = NULL;
   SDL_DisplayMode **modes = NULL;
   SDL_DisplayID display;

   if (!(current = sdl3_current_video_mode(vid)))
      return;
   if (!(display = SDL_GetDisplayForWindow(vid->window)))
      return;

   modes = SDL_GetFullscreenDisplayModes(display, &count);
   if (!modes || count < 1)
   {
      SDL_free(modes);
      return;
   }

   for (i = 0; i < count; i++)
   {
      if (modes[i]->w == current->w
          && modes[i]->h == current->h
          && modes[i]->refresh_rate == current->refresh_rate)
      {
         index = i;
         break;
      }
   }

   target = modes[((index + dir) % count + count) % count];

   /* Switch the mode, and clear the mode list afterwards. */
   if (SDL_SetWindowFullscreenMode(vid->window, target))
      vid->flags |= SDL3_FLAG_SHOULD_RESIZE;
   else
      RARCH_WARN("[SDL3] Failed to set video mode %dx%d @ %.2f Hz: %s.\n",
            target->w, target->h, target->refresh_rate, SDL_GetError());

   SDL_free(modes);
}

/* Called on the main thread under threaded video: the window is the
 * video thread's, so the step is taken there. */
static void sdl3_get_video_output_prev(void *data)
{
   retro_atomic_fetch_add_int(&((sdl3_video_t*)data)->mode_step, -1);
}

static void sdl3_get_video_output_next(void *data)
{
   retro_atomic_fetch_add_int(&((sdl3_video_t*)data)->mode_step, 1);
}

static void sdl3_poke_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   vid->video.force_aspect = true;
   vid->flags |= SDL3_FLAG_SHOULD_RESIZE;
}

static void sdl3_poke_apply_state_changes(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   vid->flags |= SDL3_FLAG_SHOULD_RESIZE;
}

static void sdl3_poke_set_texture_frame(void *data,
      const void *frame, bool rgb32,
      unsigned dims, float alpha)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || !frame)
      return;
   if (vid->menu_lend.pixels)
   {
      bool borrowed = frame == vid->menu_lend.pixels;
      sdl3_menu_lend_close(vid);
      /* Never read an unlocked mapping, including an invalid publication. */
      if (borrowed)
         return;
   }
   sdl3_refresh_input_size(vid, true, rgb32, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   sdl3_stream_upload(&vid->menu, frame, VIDEO_SCALE_W(dims) * (rgb32 ? 4 : 2));
}

static void sdl3_poke_texture_enable(void *data, bool enable, bool full_screen)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   vid->menu.active = enable;
}

static void sdl3_grab_mouse_toggle(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   SDL_SetWindowMouseGrab(vid->window, !SDL_GetWindowMouseGrab(vid->window));
}

static uint32_t sdl3_get_flags(void *data)
{
   uint32_t flags    = 0;
   sdl3_video_t *vid = (sdl3_video_t*)data;

   /* Advertising this makes the Adaptive VSync setting visible in the
    * menu, which is what routes adaptive_vsync_enabled into
    * sdl3_gfx_set_nonblock_state. */
   if (vid && vid->adaptive_vsync_cap)
      BIT32_SET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC);
   /* The viewport readback redraws the core's frame alone, so a GPU
    * recording never holds the menu or messages. */
   BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   /* set_video_mode restyles the window it has */
   BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
   BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
   BIT32_SET(flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);
   if (vid && retro_atomic_load_acquire_int(&vid->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (vid && retro_atomic_load_acquire_int(&vid->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#ifdef HAVE_OVERLAY
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
#endif

   return flags;
}

#ifdef HAVE_GFX_WIDGETS
static bool sdl3_gfx_widgets_enabled(void *data) { return true; }
#endif

/* Texture upload hook for menu icons, the gfx_display white texture
 * (which widgets tint for backgrounds/panels), and any other
 * gfx_display-driven texture loads.
 *
 * Pixel format: this driver never calls video_driver_set_rgba(), so
 * the image task gives us pixels in BGRA byte order packed into
 * uint32, which maps to SDL_PIXELFORMAT_ARGB8888. */
static uintptr_t sdl3_load_texture_internal(sdl3_video_t *vid,
      struct texture_image *ti, enum texture_filter_type filter_type)
{
   SDL_Texture *tex = NULL;

   if (!vid || !vid->renderer || !ti || !ti->pixels || !ti->width || !ti->height)
      return 0;

   tex = SDL_CreateTexture(vid->renderer,
         SDL_PIXELFORMAT_ARGB8888,
         SDL_TEXTUREACCESS_STATIC,
         ti->width, ti->height);
   if (!tex)
      return 0;

   SDL_UpdateTexture(tex, NULL, ti->pixels, ti->width * sizeof(uint32_t));
   SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);

   /* filter_type maps loosely; SDL_Renderer doesn't expose mipmaps,
    * and the only meaningful distinction is nearest vs linear. */
   if (filter_type == TEXTURE_FILTER_NEAREST
    || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST)
      SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
   else
      SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);

   return (uintptr_t)tex;
}

#ifdef HAVE_THREADS
/* Command payload for marshalling texture (un)load onto the video
 * thread - see sdl3_load_texture for why. Only needed in threaded
 * builds; the non-threaded path calls the internal helpers directly. */
typedef struct
{
   sdl3_video_t             *vid;
   void                     *data;
   enum texture_filter_type  filter_type;
} sdl3_texture_cmd_t;

static uintptr_t sdl3_load_texture_wrap(void *data)
{
   sdl3_texture_cmd_t *cmd = (sdl3_texture_cmd_t*)data;
   return sdl3_load_texture_internal(cmd->vid,
         (struct texture_image*)cmd->data, cmd->filter_type);
}

static uintptr_t sdl3_unload_texture_wrap(void *data)
{
   sdl3_texture_cmd_t *cmd = (sdl3_texture_cmd_t*)data;
   SDL_Texture        *tex = (SDL_Texture*)cmd->data;
   if (tex)
      SDL_DestroyTexture(tex);
   return 0;
}
#endif

/* With threaded video the SDL renderer - and, on the OpenGL backend,
 * its GL context - lives on the video thread. SDL_CreateTexture /
 * SDL_UpdateTexture / SDL_DestroyTexture must run on that same thread
 * or (on OpenGL) the texture is created outside the active context and
 * samples as solid black. The menu/widgets call load_texture from the
 * task thread, so marshal the work onto the video thread when threaded
 * (mirrors gl3_load_texture). */
static uintptr_t sdl3_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   sdl3_video_t *vid = (sdl3_video_t*)video_data;

#ifdef HAVE_THREADS
   if (threaded)
   {
      sdl3_texture_cmd_t cmd;
      cmd.vid         = vid;
      cmd.data        = data;
      cmd.filter_type = filter_type;
      return video_thread_texture_handle(&cmd, sdl3_load_texture_wrap);
   }
#endif

   return sdl3_load_texture_internal(vid,
         (struct texture_image*)data, filter_type);
}

static void sdl3_unload_texture(void *data, bool threaded, uintptr_t id)
{
   SDL_Texture *tex = (SDL_Texture*)id;
   if (!tex)
      return;

#ifdef HAVE_THREADS
   if (threaded)
   {
      sdl3_texture_cmd_t cmd;
      cmd.vid         = (sdl3_video_t*)data;
      cmd.data        = (void*)tex;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      video_thread_texture_handle(&cmd, sdl3_unload_texture_wrap);
      return;
   }
#endif

   SDL_DestroyTexture(tex);
}

/* Same-size contents into a texture sdl3_load_texture made: the
 * texture stays, SDL_UpdateTexture rewrites it. */
static bool sdl3_update_texture_internal(SDL_Texture *tex,
      const struct texture_image *ti)
{
   float w = 0.0f, h = 0.0f;
   return     SDL_GetTextureSize(tex, &w, &h)
           && (unsigned)w == ti->width && (unsigned)h == ti->height
           && SDL_UpdateTexture(tex, NULL, ti->pixels,
                 (int)(ti->width * sizeof(uint32_t)));
}

#ifdef HAVE_THREADS
typedef struct
{
   SDL_Texture *tex;
   const struct texture_image *ti;
} sdl3_update_cmd_t;

static uintptr_t sdl3_update_texture_wrap(void *data)
{
   sdl3_update_cmd_t *cmd = (sdl3_update_cmd_t*)data;
   return sdl3_update_texture_internal(cmd->tex, cmd->ti) ? 1 : 0;
}
#endif

/* On the thread the loads run on, for the reason sdl3_load_texture
 * gives */
static enum video_texture_update sdl3_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   SDL_Texture *tex = (SDL_Texture*)id;
   (void)video_data;
   /* The textures hold 8 bits a channel and nothing wider */
   if (!tex || !ti || !ti->pixels || ti->pix10 || ti->fp16)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#ifdef HAVE_THREADS
   if (threaded)
   {
      sdl3_update_cmd_t cmd;
      cmd.tex = tex;
      cmd.ti  = ti;
      return video_thread_texture_handle(&cmd, sdl3_update_texture_wrap)
         ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#endif
   return sdl3_update_texture_internal(tex, ti)
      ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
}

static void sdl3_poke_set_osd_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   /* font_driver_render_msg already dispatches to the given font (or
    * to the global OSD font when NULL) and applies text reshaping -
    * no per-driver dispatch needed. Unlike the SDL2 driver there is
    * no legacy paletted bitmap font path here; all text goes through
    * the raster font. */
   font_driver_render_msg(data, msg, msg_len, params, font);
}

/*
 * gfx_display BACKEND
 *
 * Hardware-accelerated menu/widget rendering, built on
 * SDL_RenderGeometry so the menu and widget quads run on the GPU
 * through SDL_Renderer's underlying backend (the SDL_gpu "gpu"
 * renderer, or whichever fallback was selected).
 */

static void gfx_display_sdl3_blend_begin(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   SDL_SetRenderDrawBlendMode(vid->renderer, SDL_BLENDMODE_BLEND);
}

static void gfx_display_sdl3_blend_end(void *data)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   SDL_SetRenderDrawBlendMode(vid->renderer, SDL_BLENDMODE_NONE);
}

static void gfx_display_sdl3_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   SDL_Rect rect;
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;

   /* gfx_display passes scissor rects with a top-left origin. The
    * vulkan driver uses y directly and only GL flips (its scissor
    * origin is bottom-left). SDL_SetRenderClipRect is top-left too,
    * so we can pass the values directly to the rectangle. */
   rect.x = x;
   rect.y = y;
   rect.w = (int)width;
   rect.h = (int)height;

   if (rect.x < 0) { rect.w += rect.x; rect.x = 0; }
   if (rect.y < 0) { rect.h += rect.y; rect.y = 0; }
   /* An empty clip draws nothing; the last one must not stay */
   if (rect.w < 0)
      rect.w = 0;
   if (rect.h < 0)
      rect.h = 0;

   SDL_SetRenderClipRect(vid->renderer, &rect);
}

static void gfx_display_sdl3_scissor_end(void *data, unsigned video_dims)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   SDL_SetRenderClipRect(vid->renderer, NULL);
}

/* All gfx_display draws are triangle strips (see gl1's draw, which
 * does GL_TRIANGLE_STRIP unconditionally). SDL_RenderGeometry only
 * does triangle lists, so we expand the strip into indices on the
 * fly. Most draws are the 4-vertex quad case; we special-case it.
 *
 * Two distinct call paths converge here:
 *
 * 1. gfx_display_draw_quad - used by widgets and most menu chrome.
 *    Sets coords->vertex = NULL and encodes the quad rectangle in
 *    the origin in draw->pos and the size in draw->dims (pixel coords,
 *    y bottom-up). We synthesize the four corners in pixel space.
 *
 * 2. The general path - menu drivers that build their own vertex
 *    arrays in 0..1 normalized coords (origin bottom-left). We
 *    scale these to video_width / video_height and flip Y to match
 *    SDL's top-left origin. */
/* SDL3's SDL_Vertex carries SDL_FColor (normalized floats), matching
 * gfx_display's own color format - assign directly. */
static INLINE void sdl3_vertex_color(SDL_Vertex *v, const float *col, unsigned i)
{
   if (col)
   {
      v->color.r = col[i * 4 + 0];
      v->color.g = col[i * 4 + 1];
      v->color.b = col[i * 4 + 2];
      v->color.a = col[i * 4 + 3];
   }
   else
      v->color.r = v->color.g = v->color.b = v->color.a = 1.0f;
}

static bool sdl3_display_geometry_reserve(sdl3_video_t *vid,
      size_t verts, size_t indices)
{
   if (verts > vid->display_verts_cap)
   {
      SDL_Vertex *p = (SDL_Vertex*)realloc(vid->display_verts,
            sizeof(SDL_Vertex) * verts);
      if (!p)
         return false;
      vid->display_verts     = p;
      vid->display_verts_cap = verts;
   }
   if (indices > vid->display_indices_cap)
   {
      int *p = (int*)realloc(vid->display_indices, sizeof(int) * indices);
      if (!p)
         return false;
      vid->display_indices     = p;
      vid->display_indices_cap = indices;
   }
   return true;
}

static void gfx_display_sdl3_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   static const int quad_idx[6] = { 0, 1, 2, 2, 1, 3 };
   sdl3_video_t *vid = (sdl3_video_t*)data;
   SDL_Vertex *verts;
   int *indices;
   SDL_Texture *tex = NULL;
   const float *vtx, *tc, *col;
   unsigned n, i, num_idx;

   if (!vid || !draw || !draw->coords)
      return;

   n = draw->coords->vertices;
   if (n < 3)
      return;

   vtx = draw->coords->vertex;
   tc  = draw->coords->tex_coord;
   col = draw->coords->color;

   /* The texture handle is a uintptr_t cast of an SDL_Texture*
    * registered via sdl3_load_texture (poke->load_texture). A quad
    * with no texture hands SDL_RenderGeometry NULL: the per-vertex
    * colour alone, a solid fill. */
   tex = (SDL_Texture*)(uintptr_t)draw->texture;

   if (!sdl3_display_geometry_reserve(vid, n, (n - 2) * 3))
      return;
   verts   = vid->display_verts;
   indices = vid->display_indices;

   /* Path 1: gfx_display_draw_quad - vtx is NULL, geometry comes
    * from draw->pos and draw->dims with y bottom-up.  n is always 4.
    *
    * - draw->pos / draw->dims: pixel coords, y bottom-up
    *   (gfx_display_draw_quad pre-flips y before packing).
    *   To put the rect at the right spot in SDL's top-down pixel
    *   space, re-flip:
    *      dst_y = video_height - VIDEO_SCALE_H(draw->dims)
    *              - VIDEO_POS_Y(draw->pos)
    *
    * - coords->tex_coord (when non-NULL): 0..1 normalised, TOP-DOWN
    *   (opposite to the bottom-up vertex convention; documented in
    *   gfx_display.c). Used directly without flip. When NULL we
    *   synthesise (0,0)..(1,1). */
   if (!vtx && n == 4)
   {
      float x0, x1, y0, y1;

      /* The rect needed a range test here once: gfx_widgets_draw_icon's
       * coordinate math underflows in the first few frames after an icon
       * loads, and the float the descriptor carried took that value as
       * far as SDL_RenderGeometry, where it became NaN vertex positions
       * and an SDL error that pollutes the renderer state for every draw
       * after it. The descriptor's origin is a signed 16-bit pair now
       * and its size an unsigned 16-bit one, so neither can hold a value
       * this has to defend against. */
      x0 = (float)VIDEO_POS_X(draw->pos);
      x1 = (float)VIDEO_POS_X(draw->pos) + (float)VIDEO_SCALE_W(draw->dims);
      /* Re-flip Y from bottom-up to SDL top-down. */
      y0 = (float)VIDEO_POS_FLIP_Y(video_height, draw->pos, draw->dims);
      y1 = y0 + (float)VIDEO_SCALE_H(draw->dims);

      /* Apply draw->scale_factor (centred scaling around the quad's
       * midpoint). XMB sets this on icon draws (node->zoom) to grow
       * the active tab icon; without honouring it every icon renders
       * at base size. */
      if (draw->scale_factor > 0.0f && draw->scale_factor != 1.0f)
      {
         float cx = (x0 + x1) * 0.5f;
         float cy = (y0 + y1) * 0.5f;
         float hw = (x1 - x0) * 0.5f * draw->scale_factor;
         float hh = (y1 - y0) * 0.5f * draw->scale_factor;
         x0 = cx - hw; x1 = cx + hw;
         y0 = cy - hh; y1 = cy + hh;
      }

      {
         float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
         if (tc)
         {
            /* tex_coord is 4 (u,v) pairs. For axis-aligned quads
             * (everything that hits this path) the bbox IS the
             * slice, so we don't need to track per-vertex order. */
            float min_u = tc[0], max_u = tc[0];
            float min_v = tc[1], max_v = tc[1];
            unsigned k;
            for (k = 1; k < 4; k++)
            {
               float u = tc[k * 2 + 0];
               float v = tc[k * 2 + 1];
               if (u < min_u) min_u = u;
               if (u > max_u) max_u = u;
               if (v < min_v) min_v = v;
               if (v > max_v) max_v = v;
            }
            u0 = min_u; v0 = min_v; u1 = max_u; v1 = max_v;
         }

         /* Vertex order matches gl1_menu_vertexes (the canonical
          * triangle-strip layout used by every gfx_display caller).
          * After the Y flip to SDL's top-down screen space, vertices
          * 0/1 are the bottom edge and 2/3 the top edge - this
          * matters for per-vertex colour gradients (e.g. the
          * load-content animation's top shadow). */
         verts[0].position.x = x0; verts[0].position.y = y1;
         verts[0].tex_coord.x = u0; verts[0].tex_coord.y = v1;
         verts[1].position.x = x1; verts[1].position.y = y1;
         verts[1].tex_coord.x = u1; verts[1].tex_coord.y = v1;
         verts[2].position.x = x0; verts[2].position.y = y0;
         verts[2].tex_coord.x = u0; verts[2].tex_coord.y = v0;
         verts[3].position.x = x1; verts[3].position.y = y0;
         verts[3].tex_coord.x = u1; verts[3].tex_coord.y = v0;

         /* Colors are set before the rotation pass below so every
          * vertex field is initialized before any is re-read. */
         for (i = 0; i < 4; i++)
            sdl3_vertex_color(&verts[i], col, i);

         /* Apply 2D rotation around the rect's centre (spinning
          * hourglass on pending-task widgets). Sine is negated
          * because SDL is top-down: a positive radians value should
          * rotate clockwise on screen. */
         if (draw->rotation != 0.0f)
         {
            float cx  = (x0 + x1) * 0.5f;
            float cy  = (y0 + y1) * 0.5f;
            float c   = cosf(draw->rotation);
            float s   = sinf(draw->rotation);
            unsigned k;
            for (k = 0; k < 4; k++)
            {
               float dx = verts[k].position.x - cx;
               float dy = verts[k].position.y - cy;
               verts[k].position.x = cx + dx * c + dy * s;
               verts[k].position.y = cy - dx * s + dy * c;
            }
         }
      }

      SDL_RenderGeometry(vid->renderer, tex, verts, 4, quad_idx, 6);
      return;
   }

   /* Path 2: caller-supplied vertex array in 0..1 normalised coords
    * (origin bottom-up). Convert to SDL pixel coords (top-down) by
    * scaling and flipping Y. Texcoords are top-down already - no
    * flip. */
   if (!vtx)
      return;

   for (i = 0; i < n; i++)
   {
      float vx = vtx[i * 2 + 0];
      float vy = vtx[i * 2 + 1];

      verts[i].position.x = vx * (float)video_width;
      verts[i].position.y = (1.0f - vy) * (float)video_height;

      if (tc)
      {
         verts[i].tex_coord.x = tc[i * 2 + 0];
         verts[i].tex_coord.y = tc[i * 2 + 1];
      }
      else
      {
         verts[i].tex_coord.x = 0.0f;
         verts[i].tex_coord.y = 0.0f;
      }

      sdl3_vertex_color(&verts[i], col, i);
   }

   /* Quad fast path - the common case for menu items. */
   if (n == 4)
   {
      SDL_RenderGeometry(vid->renderer, tex, verts, 4, quad_idx, 6);
      return;
   }

   /* General triangle-strip expansion: n verts -> (n-2) triangles. */
   num_idx = (n - 2) * 3;
   for (i = 0; i < n - 2; i++)
   {
      if ((i & 1) == 0)
      {
         indices[i * 3 + 0] = (int)i;
         indices[i * 3 + 1] = (int)i + 1;
         indices[i * 3 + 2] = (int)i + 2;
      }
      else
      {
         /* Flip winding on odd triangles to keep the strip
          * consistent (matches GL_TRIANGLE_STRIP semantics). */
         indices[i * 3 + 0] = (int)i + 1;
         indices[i * 3 + 1] = (int)i;
         indices[i * 3 + 2] = (int)i + 2;
      }
   }

   SDL_RenderGeometry(vid->renderer, tex, verts, n, indices, num_idx);
}


/*
 * FONT DRIVER
 *
 * Submits glyph quads through SDL_RenderGeometry so menu/widget/OSD
 * text shares the same vertex pipeline as the gfx_display backend.
 */

/* A line is built a chunk of glyphs at a time */
#define SDL3_FONT_MAX_GLYPHS 64

typedef struct
{
   sdl3_video_t                  *vid;
   SDL_Texture                   *tex;
   const font_renderer_driver_t  *font_driver;
   void                          *font_data;
   struct font_atlas             *atlas;
   uint32_t                      *staging; /* A8 -> RGBA expansion buffer */
   unsigned                       tex_dims;

   /* The chunk a line is built into before it is handed over. Here
    * rather than on the stack of the function that fills it: a glyph
    * is four vertices and six indices, and SDL3_FONT_MAX_GLYPHS of
    * them is past what this tree allows a frame. One font renders at
    * a time on the thread that draws. */
   SDL_Vertex                     verts[SDL3_FONT_MAX_GLYPHS * 4];
   int                            idx[SDL3_FONT_MAX_GLYPHS * 6];
} sdl3_raster_t;

static void sdl3_raster_font_prepare_texture(sdl3_raster_t *font)
{
   if (!font->atlas)
      return;
   if (  !font->tex
       || font->tex_dims != VIDEO_SCALE_PACK(font->atlas->width,
          font->atlas->height))
   {
      if (font->tex)
         SDL_DestroyTexture(font->tex);

      font->tex_dims = VIDEO_SCALE_PACK(font->atlas->width,
            font->atlas->height);

      font->tex = SDL_CreateTexture(font->vid->renderer,
            SDL_PIXELFORMAT_RGBA32,
            SDL_TEXTUREACCESS_STATIC,
            (int)VIDEO_SCALE_W(font->tex_dims),
            (int)VIDEO_SCALE_H(font->tex_dims));
      if (!font->tex)
         return;

      SDL_SetTextureBlendMode(font->tex, SDL_BLENDMODE_BLEND);

      free(font->staging);
      font->staging = (uint32_t*)malloc(
            VIDEO_SCALE_AREA(font->tex_dims) * sizeof(uint32_t));
      if (!font->staging)
      {
         SDL_DestroyTexture(font->tex);
         font->tex = NULL;
         return;
      }
      /* A new texture needs the whole atlas, including glyphs
       * cached while measuring the first line. */
      font->atlas->dirty       = true;
      font->atlas->dirty_rects = 0;
      font->atlas->dirty_xy0   = 0;
      font->atlas->dirty_xy1   = font->tex_dims;
   }
}

static void sdl3_raster_font_upload_atlas(sdl3_raster_t *font)
{
   unsigned x, y, x0, y0, x1, y1, tex_w, tex_h, r, rects, xy0, xy1;
   SDL_Rect rect;

   if (!font || !font->atlas)
      return;

   sdl3_raster_font_prepare_texture(font);
   if (!font->tex)
      return;

   /* A texture just made takes all of the atlas; otherwise only the
    * rectangles drawn into since the last upload change */
   tex_w = VIDEO_SCALE_W(font->tex_dims);
   tex_h = VIDEO_SCALE_H(font->tex_dims);
   rects = font->atlas->dirty ? font_atlas_dirty_rects(font->atlas) : 1;
   for (r = 0; r < rects; r++)
   {
      font_atlas_dirty_rect(font->atlas, r, &xy0, &xy1);
      x0    = VIDEO_SCALE_W(xy0);
      y0    = VIDEO_SCALE_H(xy0);
      x1    = VIDEO_SCALE_W(xy1);
      y1    = VIDEO_SCALE_H(xy1);
      if (     !font->atlas->dirty
            || x1 <= x0 || y1 <= y0 || x1 > tex_w || y1 > tex_h)
      {
         x0 = 0;
         y0 = 0;
         x1 = tex_w;
         y1 = tex_h;
      }

      /* Atlas buffer is 8-bit alpha. Expand to white-RGB plus the alpha
       * value so vertex color modulation produces correctly-tinted
       * glyphs. SDL_PIXELFORMAT_RGBA32 is the endian-neutral alias for
       * byte order R,G,B,A, so fill the staging buffer byte-wise. */
      for (y = y0; y < y1; y++)
      {
         const uint8_t *src = font->atlas->buffer + (size_t)y * tex_w + x0;
         uint8_t       *dst = (uint8_t*)(font->staging
               + (size_t)y * tex_w + x0);
         for (x = x0; x < x1; x++)
         {
            *dst++ = 0xFF;
            *dst++ = 0xFF;
            *dst++ = 0xFF;
            *dst++ = *src++;
         }
      }

      rect.x = (int)x0;
      rect.y = (int)y0;
      rect.w = (int)(x1 - x0);
      rect.h = (int)(y1 - y0);
      SDL_UpdateTexture(font->tex, &rect,
            font->staging + (size_t)y0 * tex_w + x0,
            (int)(tex_w * sizeof(uint32_t)));
   }

   font->atlas->dirty = false;
}

static void *sdl3_raster_font_init(void *data, const char *font_path,
      float font_size, bool is_threaded)
{
   sdl3_raster_t *font;
   sdl3_video_t  *vid = (sdl3_video_t*)data;

   if (!vid || !vid->renderer)
   {
      RARCH_WARN("[SDL3] sdl3_raster_font_init: no video data or renderer "
            "(vid=%p, renderer=%p) - widget/menu fonts will be unavailable.\n",
            (void*)vid, vid ? (void*)vid->renderer : NULL);
      return NULL;
   }

   font = (sdl3_raster_t*)calloc(1, sizeof(*font));
   if (!font)
      return NULL;

   font->vid = vid;

   if (!font_renderer_create_with_preload(
            &font->font_driver, &font->font_data,
            font_path, font_size, FONT_ATLAS_FORMAT_A8, false))
   {
      RARCH_WARN("[SDL3] sdl3_raster_font_init: font_renderer_create_with_preload "
            "failed for path \"%s\" size %.1f.\n",
            font_path ? font_path : "(default)", font_size);
      free(font);
      return NULL;
   }

   font->atlas = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest texture the renderer takes;
    * the upload remakes the texture when the atlas's size changes */
   {
      Sint64 max_tex = SDL_GetNumberProperty(
            SDL_GetRendererProperties(font->vid->renderer),
            SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 0);
      if (max_tex > 0)
         font->atlas->max_dims = VIDEO_SCALE_PACK(
               (unsigned)max_tex, (unsigned)max_tex);
   }
   return font;
}

static void sdl3_raster_font_free(void *data, bool is_threaded)
{
   sdl3_raster_t *font = (sdl3_raster_t*)data;
   if (!font)
      return;
   if (font->tex)
      SDL_DestroyTexture(font->tex);
   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);
   free(font->staging);
   free(font);
}

static int sdl3_raster_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   sdl3_raster_t *font = (sdl3_raster_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Lays the text out through gfx/font_layout.h, a line at a time, each
 * line into SDL_RenderGeometry batches of up to SDL3_FONT_MAX_GLYPHS.
 * params->x/y come in normalized 0..1 coordinates with the origin
 * bottom-left, as for GL, and are turned into pixels from the top
 * left; each later line drops by one line height. */
static void sdl3_raster_font_render_message(
      sdl3_raster_t *font, const char *msg, size_t msg_len, float scale,
      const SDL_FColor col, float pos_x, float pos_y,
      enum text_alignment align, unsigned width, unsigned height,
      float x_scale)
{
   float scale_x                          = scale * x_scale;
   struct font_line_metrics *line_metrics = NULL;
   float line_height_norm                 = 0.0f;
   SDL_Vertex *verts                      = font->verts;
   int        *idx                        = font->idx;
   int         n_glyphs                   = 0;
   bool        line_ok                    = false;
   float       x                          = 0.0f;
   float       y                          = 0.0f;
   float       inv_w                      = 0.0f;
   float       inv_h                      = 0.0f;
   const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                          = font->font_driver->get_glyph;
   void       *font_data                  = font->font_data;
   const struct font_glyph *glyph_q       = NULL;

   if (font->font_driver->get_line_metrics)
   {
      font->font_driver->get_line_metrics(font->font_data, &line_metrics);
      if (line_metrics && height > 0)
         line_height_norm = (float)line_metrics->height * scale
                          / (float)height;
   }

   /* Looked up before the layout: a right or centred line is measured
    * before its first glyph is drawn, and the stand-in counts there */
   glyph_q = get_glyph(font_data, '?');

/* Collect the first line's glyphs before allocating and uploading
 * the texture. Subsequent left-aligned lines keep their single pass. */
#define FONT_LAYOUT_ALIGNED (!font->tex || align == TEXT_ALIGN_RIGHT \
      || align == TEXT_ALIGN_CENTER)
/* A glyph cached mid-line lands in the atlas after the line's upload:
 * what is batched goes out first, on the texture it was laid out for. */
#define FONT_LAYOUT_DIRTY(glyph) \
   do \
   { \
      (void)(glyph); \
      if (line_ok && font->atlas->dirty) \
      { \
         if (n_glyphs > 0) \
            SDL_RenderGeometry(font->vid->renderer, font->tex, \
                  verts, n_glyphs * 4, idx, n_glyphs * 6); \
         n_glyphs = 0; \
         sdl3_raster_font_upload_atlas(font); \
         if (!font->tex) \
            return; \
         inv_w    = 1.0f / (float)VIDEO_SCALE_W(font->tex_dims); \
         inv_h    = 1.0f / (float)VIDEO_SCALE_H(font->tex_dims); \
      } \
   } while (0)
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
   do \
   { \
      (void)(count); \
      if (!(bytes)) \
         break; \
      if (!font->tex || font->atlas->dirty) \
         sdl3_raster_font_upload_atlas(font); \
      if (!font->tex) \
         return; \
      line_ok = true; \
      x = pos_x * (float)width; \
      y = (1.0f - (pos_y - (float)(line) * line_height_norm)) \
         * (float)height; \
      if (align == TEXT_ALIGN_RIGHT) \
         x -= (int)((float)(line_width) * scale_x); \
      else if (align == TEXT_ALIGN_CENTER) \
         x -= (int)((float)(line_width) * scale_x) * 0.5f; \
      inv_w = 1.0f / (float)VIDEO_SCALE_W(font->tex_dims); \
      inv_h = 1.0f / (float)VIDEO_SCALE_H(font->tex_dims); \
      n_glyphs = 0; \
   } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   do \
   { \
      float gx, gy, gw, gh, u0, v0, u1, v1; \
      int   base; \
      /* This driver keeps its own pen, in floating point */ \
      (void)(pen_x); \
      (void)(pen_y); \
      if (!line_ok) \
         break; \
      gx = x + (glyph)->draw_offset_x * scale_x; \
      gy = y + (glyph)->draw_offset_y * scale; \
      gw = VIDEO_SCALE_W((glyph)->dims) * scale_x; \
      gh = VIDEO_SCALE_H((glyph)->dims) * scale; \
      u0 = (float)VIDEO_SCALE_W((glyph)->atlas_pos) * inv_w; \
      v0 = (float)VIDEO_SCALE_H((glyph)->atlas_pos) * inv_h; \
      u1 = u0 + (float)VIDEO_SCALE_W((glyph)->dims) * inv_w; \
      v1 = v0 + (float)VIDEO_SCALE_H((glyph)->dims) * inv_h; \
      base = n_glyphs * 4; \
      verts[base + 0].position.x  = gx; \
      verts[base + 0].position.y  = gy; \
      verts[base + 0].tex_coord.x = u0; \
      verts[base + 0].tex_coord.y = v0; \
      verts[base + 0].color       = col; \
      verts[base + 1].position.x  = gx + gw; \
      verts[base + 1].position.y  = gy; \
      verts[base + 1].tex_coord.x = u1; \
      verts[base + 1].tex_coord.y = v0; \
      verts[base + 1].color       = col; \
      verts[base + 2].position.x  = gx; \
      verts[base + 2].position.y  = gy + gh; \
      verts[base + 2].tex_coord.x = u0; \
      verts[base + 2].tex_coord.y = v1; \
      verts[base + 2].color       = col; \
      verts[base + 3].position.x  = gx + gw; \
      verts[base + 3].position.y  = gy + gh; \
      verts[base + 3].tex_coord.x = u1; \
      verts[base + 3].tex_coord.y = v1; \
      verts[base + 3].color       = col; \
      idx[n_glyphs * 6 + 0] = base + 0; \
      idx[n_glyphs * 6 + 1] = base + 1; \
      idx[n_glyphs * 6 + 2] = base + 2; \
      idx[n_glyphs * 6 + 3] = base + 2; \
      idx[n_glyphs * 6 + 4] = base + 1; \
      idx[n_glyphs * 6 + 5] = base + 3; \
      x += (glyph)->advance_x * scale_x; \
      if (++n_glyphs >= SDL3_FONT_MAX_GLYPHS) \
      { \
         SDL_RenderGeometry(font->vid->renderer, font->tex, \
               verts, n_glyphs * 4, idx, n_glyphs * 6); \
         n_glyphs = 0; \
      } \
   } while (0)
#define FONT_LAYOUT_LINE_END() \
   do \
   { \
      if (line_ok && n_glyphs > 0) \
         SDL_RenderGeometry(font->vid->renderer, font->tex, \
               verts, n_glyphs * 4, idx, n_glyphs * 6); \
      line_ok = false; \
      n_glyphs = 0; \
   } while (0)
#include "../font_layout.h"
#undef SDL3_FONT_MAX_GLYPHS
}

static void sdl3_raster_font_render_msg(
      void *userdata,
      void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   sdl3_raster_t *font = (sdl3_raster_t*)data;
   sdl3_video_t *vid = (sdl3_video_t*)userdata;
   SDL_FColor col, col_drop;
   float x, y, scale;
   int drop_x, drop_y;
   float drop_mod, drop_alpha;
   enum text_alignment align = TEXT_ALIGN_LEFT;
   unsigned width, height;

   if (!font || !msg || !*msg || !vid)
      return;

   /* Asked for before anything is laid out: it may have grown, which
    * marks it dirty, and each line's upload remakes the texture at its
    * size before its texture coordinates are taken */
   if (font->font_driver && font->font_data)
      font->atlas = font->font_driver->get_atlas(font->font_data);

   width  = VIDEO_SCALE_W(vid->vp.full_dims)  ? VIDEO_SCALE_W(vid->vp.full_dims)  : VIDEO_SCALE_W(vid->video.dims);
   height = VIDEO_SCALE_H(vid->vp.full_dims) ? VIDEO_SCALE_H(vid->vp.full_dims) : VIDEO_SCALE_H(vid->video.dims);
   if (!width || !height)
   {
      /* viewport not set up yet (very early frames) - skip rather
       * than divide by zero downstream. */
      return;
   }

   font_driver_resolve_params(params, &rp);
   x          = rp.x;
   y          = rp.y;
   scale      = rp.scale;
   align      = rp.text_align;
   drop_x     = rp.drop_x;
   drop_y     = rp.drop_y;
   drop_mod   = rp.drop_mod;
   drop_alpha = rp.drop_alpha;
   /* SDL_Vertex takes normalized float colors. */
   col.r      = rp.color[0];
   col.g      = rp.color[1];
   col.b      = rp.color[2];
   col.a      = rp.color[3];
   if (col.a <= 0.0f)
      col.a   = 1.0f;


   if (drop_x || drop_y)
   {
      col_drop.r = col.r * drop_mod;
      col_drop.g = col.g * drop_mod;
      col_drop.b = col.b * drop_mod;
      col_drop.a = col.a * drop_alpha;

      sdl3_raster_font_render_message(font, msg, msg_len, scale, col_drop,
            x + scale * drop_x * rp.x_scale / (float)width,
            y + scale * drop_y / (float)height,
            align, width, height, rp.x_scale);
   }

   sdl3_raster_font_render_message(font, msg, msg_len, scale, col,
         x, y, align, width, height, rp.x_scale);
}

static const struct font_glyph *sdl3_raster_font_get_glyph(
      void *data, uint32_t code)
{
   sdl3_raster_t *font = (sdl3_raster_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph(font->font_data, code);
   return NULL;
}

static bool sdl3_raster_font_get_line_metrics(void *data,
      struct font_line_metrics **metrics)
{
   sdl3_raster_t *font = (sdl3_raster_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

font_renderer_t sdl3_raster_font = {
   sdl3_raster_font_init,
   sdl3_raster_font_free,
   sdl3_raster_font_render_msg,
   "sdl3",
   sdl3_raster_font_get_glyph,
   NULL, /* bind_block  - no batched render-block support yet  */
   NULL, /* flush_block - widgets/menu work without it         */
   sdl3_raster_font_get_message_width,
   sdl3_raster_font_get_line_metrics
};

#ifdef HAVE_OVERLAY
/*
 * INPUT OVERLAY
 *
 * Implements video_overlay_interface_t. The overlay subsystem hands
 * us BGRA32 images via load(), places them in 0..1 normalized space
 * via vertex_geom() / tex_geom(), and they are drawn over the game.
 */
static void sdl3_overlay_free(sdl3_video_t *vid)
{
   unsigned i;
   if (!vid || !vid->overlays)
      return;
   /* Textures from load_textures() stay the overlay pack's; only
    * load()'s own uploads are this driver's to destroy. */
   if (!(vid->flags & SDL3_FLAG_OVERLAY_BORROWED))
   {
      for (i = 0; i < vid->overlays_size; i++)
      {
         if (vid->overlays[i].tex)
            SDL_DestroyTexture(vid->overlays[i].tex);
      }
   }
   free(vid->overlays);
   vid->overlays      = NULL;
   vid->overlays_size = 0;
   vid->flags        &= ~SDL3_FLAG_OVERLAY_BORROWED;
}

static void sdl3_overlay_defaults(struct sdl3_overlay *o, SDL_Texture *tex)
{
   o->tex           = tex;
   o->alpha_mod     = 1.0f;
   o->tex_coords.w  = 1.0f;
   o->tex_coords.h  = 1.0f;
   o->vert_coords.w = 1.0f;
   o->vert_coords.h = 1.0f;
}

static bool sdl3_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   unsigned i;
   sdl3_video_t                *vid  = (sdl3_video_t*)data;
   const struct texture_image  *imgs = (const struct texture_image*)image_data;

   if (!vid)
      return false;

   /* Drop any prior overlay first. */
   sdl3_overlay_free(vid);

   if (num_images == 0 || !imgs)
      return true;

   if (!(vid->overlays = (struct sdl3_overlay*)calloc(num_images,
         sizeof(*vid->overlays))))
      return false;
   vid->overlays_size = num_images;

   for (i = 0; i < num_images; i++)
   {
      SDL_Texture *tex;
      unsigned w = imgs[i].width;
      unsigned h = imgs[i].height;

      if (w == 0 || h == 0 || !imgs[i].pixels)
         continue;

      /* Source pixels are BGRA in byte order, which is
       * SDL_PIXELFORMAT_ARGB8888. This matches what is used
       * in sdl3_load_texture_internal. */
      if (!(tex = SDL_CreateTexture(vid->renderer,
            SDL_PIXELFORMAT_ARGB8888,
            SDL_TEXTUREACCESS_STATIC,
            (int)w, (int)h)))
      {
         RARCH_WARN("[SDL3] Failed to create overlay texture: %s.\n",
               SDL_GetError());
         continue;
      }

      SDL_UpdateTexture(tex, NULL, imgs[i].pixels,
            (int)(w * sizeof(uint32_t)));
      SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
      /* Scale the overlay to the window, linear. This matches
       * sdl3_load_texture_internal's TEXTURE_FILTER_LINEAR. */
      SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);

      sdl3_overlay_defaults(&vid->overlays[i], tex);
   }

   return true;
}

static bool sdl3_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   unsigned i;
   sdl3_video_t *vid = (sdl3_video_t*)data;

   if (!vid)
      return false;

   sdl3_overlay_free(vid);

   if (num_textures == 0 || !textures)
      return true;

   if (!(vid->overlays = (struct sdl3_overlay*)calloc(num_textures,
         sizeof(*vid->overlays))))
      return false;
   vid->overlays_size = num_textures;
   vid->flags        |= SDL3_FLAG_OVERLAY_BORROWED;

   for (i = 0; i < num_textures; i++)
      sdl3_overlay_defaults(&vid->overlays[i],
            (SDL_Texture*)textures[i]);

   return true;
}

static void sdl3_overlay_tex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || index >= vid->overlays_size)
      return;
   vid->overlays[index].tex_coords.x = x;
   vid->overlays[index].tex_coords.y = y;
   vid->overlays[index].tex_coords.w = w;
   vid->overlays[index].tex_coords.h = h;
}

static void sdl3_overlay_vertex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || index >= vid->overlays_size)
      return;
   vid->overlays[index].vert_coords.x = x;
   vid->overlays[index].vert_coords.y = y;
   vid->overlays[index].vert_coords.w = w;
   vid->overlays[index].vert_coords.h = h;
}

static void sdl3_overlay_enable(void *data, bool state)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid)
      return;
   vid->overlays_enabled = state;
}

static void sdl3_overlay_full_screen(void *data, bool enable)
{
   unsigned i;
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || !vid->overlays)
      return;
   for (i = 0; i < vid->overlays_size; i++)
      vid->overlays[i].fullscreen = enable;
}

static void sdl3_overlay_set_alpha(void *data, unsigned index, float mod)
{
   sdl3_video_t *vid = (sdl3_video_t*)data;
   if (!vid || index >= vid->overlays_size)
      return;
   vid->overlays[index].alpha_mod = mod;
}

/* Render every loaded overlay image. Runs inside sdl3_render_ui's
 * full-window viewport switch. */
static void sdl3_overlays_render(sdl3_video_t *vid)
{
   unsigned i;

   for (i = 0; i < vid->overlays_size; i++)
   {
      SDL_FRect src, dst;
      struct sdl3_overlay *o = &vid->overlays[i];
      float base_x, base_y, base_w, base_h;

      if (!o->tex || o->alpha_mod <= 0.0f)
         continue;

      /* fullscreen overlays span the whole window including the
       * letterbox/pillarbox bars; non-fullscreen ones span only the
       * aspect-corrected game viewport. */
      if (o->fullscreen)
      {
         base_x = 0.0f;
         base_y = 0.0f;
         base_w = (float)VIDEO_SCALE_W(vid->vp.full_dims);
         base_h = (float)VIDEO_SCALE_H(vid->vp.full_dims);
      }
      else
      {
         base_x = (float)VIDEO_POS_X(vid->vp.pos);
         base_y = (float)VIDEO_POS_Y(vid->vp.pos);
         base_w = (float)VIDEO_SCALE_W(vid->vp.dims);
         base_h = (float)VIDEO_SCALE_H(vid->vp.dims);
      }

      dst.x = base_x + o->vert_coords.x * base_w;
      dst.y = base_y + o->vert_coords.y * base_h;
      dst.w =          o->vert_coords.w * base_w;
      dst.h =          o->vert_coords.h * base_h;

      if (dst.w <= 0.0f || dst.h <= 0.0f)
         continue;

      src.x = o->tex_coords.x * (float)o->tex->w;
      src.y = o->tex_coords.y * (float)o->tex->h;
      src.w = o->tex_coords.w * (float)o->tex->w;
      src.h = o->tex_coords.h * (float)o->tex->h;

      if (src.w <= 0.0f || src.h <= 0.0f)
         continue;

      SDL_SetTextureAlphaModFloat(o->tex, o->alpha_mod);
      SDL_RenderTexture(vid->renderer, o->tex, &src, &dst);
   }
}

static const video_overlay_interface_t sdl3_overlay_iface = {
   sdl3_overlay_enable,
   sdl3_overlay_load,
   sdl3_overlay_load_textures,
   sdl3_overlay_tex_geom,
   sdl3_overlay_vertex_geom,
   sdl3_overlay_full_screen,
   sdl3_overlay_set_alpha
};

static void sdl3_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   *iface = &sdl3_overlay_iface;
}
#endif /* HAVE_OVERLAY */

/* On the wrapper's thread, of the frame its texture still holds */
static bool sdl3_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   *bottom_up = !bgrx;
   return sdl3_gfx_redraw_and_capture((sdl3_video_t*)data, buffer, bgrx);
}

static video_poke_interface_t sdl3_video_poke_interface = {
   sdl3_get_flags,
   sdl3_load_texture,
   sdl3_unload_texture,
   sdl3_poke_set_video_mode,
   sdl3_ctx_get_refresh_rate,
   sdl3_poke_set_filtering,
   sdl3_get_video_output_size,
   sdl3_get_video_output_prev,
   sdl3_get_video_output_next,
   NULL,                            /* get_current_framebuffer */
   NULL,                            /* get_proc_address */
   sdl3_poke_set_aspect_ratio,
   sdl3_poke_apply_state_changes,
   sdl3_poke_set_texture_frame,
   sdl3_poke_texture_enable,
   sdl3_poke_set_osd_msg,
   sdl3_show_mouse,
   sdl3_grab_mouse_toggle,
   NULL,                            /* get_current_shader */
   sdl3_get_current_software_framebuffer,
   NULL,                            /* get_hw_render_interface */
   NULL,                            /* set_hdr_menu_nits */
   NULL,                            /* set_hdr_paper_white_nits */
   NULL,                            /* set_hdr_expand_gamut */
   NULL,                            /* set_hdr_scanlines */
   NULL,                            /* set_hdr_subpixel_layout */
   NULL,                            /* supports_texture_format */
   NULL,                            /* load_texture_compressed */
   NULL,                            /* present_last */
   NULL,                            /* get_last_present_time */
   NULL,                            /* hw_ring_install */
   NULL,                            /* hw_ring_fence_new */
   NULL,                            /* hw_ring_fence_free */
   NULL,                            /* hw_ring_fence_signal */
   NULL,                            /* hw_ring_fence_wait */
   NULL,                            /* hw_ring_capture */
   NULL,                            /* hw_ring_present_slot */
   NULL,                            /* hw_ring_context_new */
   NULL,                            /* hw_ring_context_free */
   NULL,                            /* hw_ring_framebuffer */
   sdl3_update_texture,
   sdl3_get_swap_interval_cap,
   NULL,                            /* texture_lend */
   NULL,                            /* texture_lend_ready */
   NULL,                            /* get_last_present_wait */
   sdl3_set_view_count,
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   sdl3_menu_mem_ready,
   sdl3_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   sdl3_record_read,
   NULL, /* import_movie_frame */
   sdl3_get_menu_framebuffer,
#ifdef HAVE_THREADS
   sdl3_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0, /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   NULL, /* driver_pacing_set */
   NULL, /* driver_pacing_wait */
   NULL, /* driver_pacing_mark */
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   NULL, /* present_immediate */
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
   NULL, /* read_viewport_begin */
   NULL, /* load_menu_masks */
   NULL, /* record_acquire */
   NULL, /* grow_view_count */
   false, /* shader_off_posts */
   true  /* views_grow_posts */
};

static void sdl3_gfx_poke_interface(void *data, const video_poke_interface_t **iface)
{
   *iface = &sdl3_video_poke_interface;
}

video_driver_t video_sdl3 = {
   sdl3_gfx_init,
   sdl3_gfx_frame,
   sdl3_gfx_set_nonblock_state,
   sdl3_gfx_alive,
   sdl3_ctx_has_focus,
   sdl3_suppress_screensaver,
   sdl3_gfx_has_windowed,
   NULL, /* set_shader - all call sites treat this as optional */
   sdl3_gfx_free,
   "sdl3",
   NULL,                        /* set_viewport */
   sdl3_gfx_set_rotation,
   sdl3_gfx_viewport_info,
   sdl3_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   sdl3_get_overlay_interface,
#endif
   sdl3_gfx_poke_interface,
   NULL,                        /* wrap_type_to_enum */
   NULL,                        /* shader_load_begin */
   NULL,                        /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   sdl3_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &sdl3_raster_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   sdl3_gfx_read_viewport_bgrx
};

gfx_display_ctx_driver_t gfx_display_ctx_sdl3 = {
   gfx_display_sdl3_draw,
   /* Pipeline draws (XMB ribbon, snow, bokeh) need a programmable
    * pipeline, which SDL_Renderer doesn't expose - the menu renders
    * without the animated background. */
   NULL, /* draw_pipeline */
   gfx_display_sdl3_blend_begin,
   gfx_display_sdl3_blend_end,
   NULL, /* get_default_mvp - SDL_Renderer has no MVP concept */
   NULL, /* get_default_vertices */
   NULL, /* get_default_tex_coords */
   &sdl3_raster_font,
   GFX_VIDEO_DRIVER_SDL3,
   "sdl3",
   false,
   true,
   gfx_display_sdl3_scissor_begin,
   gfx_display_sdl3_scissor_end,
   NULL /* music_upload_row */,
};
