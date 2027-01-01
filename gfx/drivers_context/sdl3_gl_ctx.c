/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

/* SDL3 OpenGL context driver. While the SDL3 video driver itself is
 * software rendered via SDL_Renderer, this context driver allows
 * the gl/gl1/glcore video drivers to render within the SDL3 window. */

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <string/stdstring.h>

#include "../../gfx/video_defines.h"
#include "../../gfx/video_driver.h"
#include "../../verbosity.h"

#include <SDL3/SDL.h>

#include "../common/sdl3_common.h"

typedef struct gfx_ctx_sdl3_data
{
   SDL_Window *win; /* Must be first because it's shared across
                     * sdl3_ctx_* callbacks. */
   SDL_GLContext ctx;
   SDL_GLContext shared_ctx;
   int interval;
   bool core_hw_context_enable;
   bool core;          /* what the context was asked for with */
   bool debug;
   bool adaptive_vsync;
   bool use_hw_ctx;    /* a shared context is wanted */
   bool shared_failed; /* and it could not be made */
   /* A secondary's interval was set since the main one was */
   bool window_interval;
} gfx_ctx_sdl3_data_t;

/* bind_api runs before init (see video_context_driver_init), so there
 * is no driver instance to store these in yet. */
static enum gfx_ctx_api sdl3_gl_api = GFX_CTX_OPENGL_API;
static unsigned sdl3_gl_major = 0;
static unsigned sdl3_gl_minor = 0;

/* The contexts of a video that went while the core wanted its own kept
 * (VIDEO_FLAG_CACHE_CONTEXT), for the next one, and what they were made
 * for: they are only good for a video that asks for the same. SDL's
 * video and its GL library are held up for them. */
static struct
{
   SDL_GLContext ctx;
   SDL_GLContext shared_ctx;
   enum gfx_ctx_api api;
   unsigned major;
   unsigned minor;
   bool core;
   bool debug;
} sdl3_gl_kept;

void sdl3_gl_release_kept(void);

/* The make_current hook receives no pointer, so track it at
 * the file scope (same as x_ctx). */
static gfx_ctx_sdl3_data_t *sdl3_gl_current = NULL;

/* Core-profile context: explicitly requested, or GL 3.1+. */
static bool sdl3_gl_core_profile(gfx_ctx_sdl3_data_t *sdl)
{
   if (sdl && sdl->core_hw_context_enable)
      return true;
   return sdl3_gl_major > 3 || (sdl3_gl_major == 3 && sdl3_gl_minor >= 1);
}

/* Lets go of what holds them up */
static void sdl3_ctx_forget_kept(void)
{
   sdl3_gl_kept.ctx        = NULL;
   sdl3_gl_kept.shared_ctx = NULL;
   SDL_GL_UnloadLibrary();
   SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void sdl3_gl_release_kept(void)
{
   if (!sdl3_gl_kept.ctx)
      return;
   if (sdl3_gl_kept.shared_ctx)
      SDL_GL_DestroyContext(sdl3_gl_kept.shared_ctx);
   SDL_GL_DestroyContext(sdl3_gl_kept.ctx);
   sdl3_ctx_forget_kept();
}

static bool sdl3_ctx_keep_contexts(gfx_ctx_sdl3_data_t *sdl)
{
   if (     !sdl->ctx || !sdl->win || sdl3_gl_kept.ctx
         || !((uint32_t)retro_atomic_load_relaxed_int(
               &video_state_get_ptr()->flags) & VIDEO_FLAG_CACHE_CONTEXT)
         || !SDL_InitSubSystem(SDL_INIT_VIDEO))
      return false;
   if (!SDL_GL_LoadLibrary(NULL))
   {
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      return false;
   }
   SDL_GL_MakeCurrent(sdl->win, NULL);
   sdl3_gl_kept.ctx        = sdl->ctx;
   sdl3_gl_kept.shared_ctx = sdl->shared_ctx;
   sdl3_gl_kept.api        = sdl3_gl_api;
   sdl3_gl_kept.major      = sdl3_gl_major;
   sdl3_gl_kept.minor      = sdl3_gl_minor;
   sdl3_gl_kept.core       = sdl->core;
   sdl3_gl_kept.debug      = sdl->debug;
   return true;
}

/* Hands them on to the new window, or lets go of them */
static bool sdl3_ctx_take_contexts(gfx_ctx_sdl3_data_t *sdl)
{
   if (!sdl3_gl_kept.ctx)
      return false;
   if (     sdl3_gl_kept.api   == sdl3_gl_api
         && sdl3_gl_kept.major == sdl3_gl_major
         && sdl3_gl_kept.minor == sdl3_gl_minor
         && sdl3_gl_kept.core  == sdl->core
         && sdl3_gl_kept.debug == sdl->debug
         && (sdl3_gl_kept.shared_ctx != NULL) == sdl->use_hw_ctx)
   {
      if (SDL_GL_MakeCurrent(sdl->win, sdl3_gl_kept.ctx))
      {
         sdl->ctx        = sdl3_gl_kept.ctx;
         sdl->shared_ctx = sdl3_gl_kept.shared_ctx;
         sdl3_ctx_forget_kept();
         return true;
      }
      RARCH_WARN("[SDL3 GL] Failed to bind cached GL context, creating anew: %s.\n",
            SDL_GetError());
   }
   sdl3_gl_release_kept();
   return false;
}

#ifdef HAVE_VIDEO_WINDOWS
static void sdl3_ctx_window_destroy(void *data,
      video_window_native_t *window);

/* Whether the screens' windows can be drawn, read on any thread. SDL's
 * GLX lets an X window's back buffer go once the context is made current
 * on another window, so the main window's frame would be gone by its
 * swap. EGL keeps each window's surface. */
static retro_atomic_int_t sdl3_gl_windows_drawable;
#endif

static void sdl3_ctx_destroy(void *data)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;

   if (!sdl)
      return;

#ifdef HAVE_VIDEO_WINDOWS
   sdl3_video_windows_free(sdl, sdl3_ctx_window_destroy);
#endif

   if (!sdl3_ctx_keep_contexts(sdl))
   {
      if (sdl->ctx)
         SDL_GL_DestroyContext(sdl->ctx);

      if (sdl->shared_ctx)
         SDL_GL_DestroyContext(sdl->shared_ctx);
   }

   if (sdl->win)
   {
      SDL_StopTextInput(sdl->win);
      SDL_DestroyWindow(sdl->win);
   }

   /* SDL3 refcounts subsystems; this balances the SDL_InitSubSystem
    * in sdl3_ctx_init. */
   SDL_QuitSubSystem(SDL_INIT_VIDEO);

   if (sdl3_gl_current == sdl)
      sdl3_gl_current = NULL;

   free(sdl);
}

static void *sdl3_ctx_init(void *video_driver)
{
   gfx_ctx_sdl3_data_t *sdl;

   if (!sdl3_ctx_enabled("gl_sdl3"))
      return NULL;

   sdl = (gfx_ctx_sdl3_data_t*)
      calloc(1, sizeof(gfx_ctx_sdl3_data_t));

   if (!sdl)
      return NULL;

   sdl3_set_app_metadata();

   if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
   {
      RARCH_WARN("[SDL3 GL] Failed to initialize SDL video subsystem: %s.\n", SDL_GetError());
      free(sdl);
      return NULL;
   }
#ifdef HAVE_VIDEO_WINDOWS
   sdl3_video_windows_probe();
#endif

   RARCH_LOG("[SDL3 GL] SDL %d.%d.%d gfx context driver initialized.\n",
         SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION);

   sdl3_gl_current = sdl;

   return sdl;
}

static enum gfx_ctx_api sdl3_ctx_get_api(void *data) { return sdl3_gl_api; }

static bool sdl3_ctx_bind_api(void *data,
      enum gfx_ctx_api api, unsigned major,
      unsigned minor)
{
   if (api != GFX_CTX_OPENGL_API && api != GFX_CTX_OPENGL_ES_API)
      return false;

   sdl3_gl_api = api;
   sdl3_gl_major = major;
   sdl3_gl_minor = minor;

   return true;
}

static void sdl3_ctx_swap_interval(void *data, int interval)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (sdl)
      sdl->interval = interval;
   /* Adaptive vsync and multi-frame intervals aren't supported
    * everywhere. Fallback to 1-frame interval rather than reverting
    * to the previous setting. */
   if (!SDL_GL_SetSwapInterval(interval) && interval != 0)
      SDL_GL_SetSwapInterval(1);
}

/* Makes the core's shared context; the main one is current after. */
static bool sdl3_ctx_create_shared(gfx_ctx_sdl3_data_t *sdl)
{
   SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
   SDL_GL_MakeCurrent(sdl->win, sdl->ctx);
   sdl->shared_ctx = SDL_GL_CreateContext(sdl->win);
   /* Reset the attribute so later SDL_GL_CreateContext calls
    * (video reinit) don't silently inherit sharing. */
   SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
   SDL_GL_MakeCurrent(sdl->win, sdl->ctx);
   if (!sdl->shared_ctx)
   {
      RARCH_ERR("[SDL3 GL] Failed to create shared GL context, the core shares the main one: %s.\n",
            SDL_GetError());
      sdl->shared_failed = true;
      return false;
   }
   return true;
}

static bool sdl3_ctx_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   bool had_window;

   if (!sdl)
      return false;
   had_window = sdl->win != NULL;

   /* GL attributes must be set before the window is created. A new
    * main window starts from SDL's defaults, as SDL keeps the last
    * context's while video stays up. */
   if (!sdl->win)
   {
      SDL_GL_ResetAttributes();
      sdl->core = sdl3_gl_core_profile(sdl);
#ifdef GL_DEBUG
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#else
      struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
      sdl->debug = hwr && hwr->debug_context;
      if (sdl->debug)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#endif

      if (sdl3_gl_api == GFX_CTX_OPENGL_ES_API)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
      else if (sdl->core)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
      else
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);

      if (sdl3_gl_major > 0)
      {
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, sdl3_gl_major);
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, sdl3_gl_minor);
      }
   }

   if (!sdl3_window_set_video_mode(&sdl->win, dims, fullscreen,
            SDL_WINDOW_OPENGL))
      goto error;
#ifdef HAVE_VIDEO_WINDOWS
   /* Before the first frame lays the screens out */
   sdl3_video_monitors_publish(sdl->win, !had_window);
#endif

   /* Restyled in place (GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE): the
    * window and its context are the ones already current, the vsync
    * probe and interval stand, and nothing was taken from the cache,
    * so a toggle costs no rebind, no swap-interval calls and no
    * cached-context ack. */
   if (had_window && sdl->ctx)
      return true;

   if (!sdl->ctx && sdl3_ctx_take_contexts(sdl))
   {
      video_driver_cache_context_ack_set();
      RARCH_LOG("[SDL3 GL] Using cached GL context.\n");
   }

   if (!sdl->ctx && !(sdl->ctx = SDL_GL_CreateContext(sdl->win)))
      goto error;
#ifdef HAVE_VIDEO_WINDOWS
   retro_atomic_store_release_int(&sdl3_gl_windows_drawable,
            !string_is_equal(SDL_GetCurrentVideoDriver(), "x11")
         || SDL_EGL_GetCurrentDisplay() != NULL);
#endif

   /* Check whether or not adaptive vsync is supported. Probed on the
    * cached path too: this instance is freshly alloc'd on reinit, so
    * the flag would otherwise be lost with the old instance. */
   sdl->adaptive_vsync = SDL_GL_SetSwapInterval(-1);
   sdl3_ctx_swap_interval(sdl, sdl->interval);

   /* Made now, so a context that cannot share says so by the time
    * the video driver asks (GFX_CTX_FLAGS_NO_SHARED_CONTEXT). */
   if (sdl->use_hw_ctx && !sdl->shared_ctx && !sdl->shared_failed)
      sdl3_ctx_create_shared(sdl);

   return true;

error:
   RARCH_WARN("[SDL3 GL] Failed to set video mode: %s.\n", SDL_GetError());
   return false;
}

static void sdl3_ctx_swap_buffers(void *data)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (sdl && sdl->win)
      SDL_GL_SwapWindow(sdl->win);
}

static gfx_ctx_proc_t sdl3_ctx_get_proc_address(const char *name)
{
   return (gfx_ctx_proc_t)SDL_GL_GetProcAddress(name);
}

static uint32_t sdl3_ctx_get_flags(void *data)
{
   uint32_t flags = 0;
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;

   if (sdl && sdl->adaptive_vsync)
      BIT32_SET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC);
   if (sdl && sdl->shared_failed)
      BIT32_SET(flags, GFX_CTX_FLAGS_NO_SHARED_CONTEXT);
   /* set_video_mode restyles the window it has */
   BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
   BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
   BIT32_SET(flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);

   if (sdl3_gl_core_profile(sdl))
      BIT32_SET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);

   /* Shader usage depends on the video driver:
    * - glcore uses slang, or GLSL in a build with no slang to draw
    *   through
    * - gl uses GLSL
    * - gl1 is fixed-function, without shaders */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   if (string_is_equal(video_driver_get_ident(), "glcore"))
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
#ifdef HAVE_GLSL
   if (string_is_equal(video_driver_get_ident(), "glcore"))
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
#ifdef HAVE_GLSL
   if (string_is_equal(video_driver_get_ident(), "gl"))
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif

   return flags;
}

static void sdl3_ctx_set_flags(void *data, uint32_t flags)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (!sdl)
      return;
   if (BIT32_GET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT))
      sdl->core_hw_context_enable = true;
}

static void sdl3_ctx_bind_hw_render(void *data, bool enable)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;

   if (!sdl)
      return;
   /* Told before the window is up, too */
   if (enable)
      sdl->use_hw_ctx = true;
   if (!sdl->win || !sdl->ctx)
      return;

   /* Without a shared context the core has the main one */
   if (     enable
         && (sdl->shared_ctx
            || (!sdl->shared_failed && sdl3_ctx_create_shared(sdl))))
   {
      /* EGL has the window's surface current on one thread at a time,
       * and with threaded video that is the video thread: the core
       * renders to framebuffers and does without. */
      if (!SDL_GL_MakeCurrent(sdl->win, sdl->shared_ctx))
         SDL_GL_MakeCurrent(NULL, sdl->shared_ctx);
   }
   else
      SDL_GL_MakeCurrent(sdl->win, sdl->ctx);
}

/* With threaded video, gl3/gl2 bind the GL context on the video
 * thread. Without this hook those binds don't do anything and
 * the textures created without a current context, resulting in
 * black menu icons. */
static void sdl3_ctx_make_current(bool release)
{
   if (!sdl3_gl_current || !sdl3_gl_current->win)
      return;
   SDL_GL_MakeCurrent(sdl3_gl_current->win,
         release ? NULL : sdl3_gl_current->ctx);
}

/* The threaded wrapper's hardware ring gives up the core's context on
 * the main thread here at teardown. */
static void sdl3_ctx_release_current(void *data)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (sdl && sdl->win)
      SDL_GL_MakeCurrent(sdl->win, NULL);
}

/* As in the SDL2 context: minimised or hidden means SDL_GL_SwapWindow()
 * returns at once rather than blocking to vblank. */
static bool sdl3_ctx_presentable(void *data)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (sdl && sdl->win)
      return !(SDL_GetWindowFlags(sdl->win)
            & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN));
   return true;
}

#ifdef HAVE_VIDEO_WINDOWS
/* A secondary is drawn with the main window's context; NULL puts it
 * back on the main window. The interval goes with the drawable, the
 * context or the whole process depending on SDL's backend, and SDL's
 * EGL path reads back only the value it last set: so a secondary's is
 * set to 0 at each bind, and the main window's put back after. */
static bool sdl3_ctx_window_bind_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_sdl3_data_t *sdl   = (gfx_ctx_sdl3_data_t*)data;
   sdl3_video_window_t *state = window
      ? (sdl3_video_window_t*)window->state : NULL;

   if (!sdl || !sdl->win || !sdl->ctx)
      return false;
   if (!window)
   {
      if (!SDL_GL_MakeCurrent(sdl->win, sdl->ctx))
         return false;
      if (sdl->window_interval)
         sdl3_ctx_swap_interval(sdl, sdl->interval);
      sdl->window_interval = false;
      return true;
   }
   if (!state || state->common.owner != data || state->common.closed)
      return false;
   if (!SDL_GL_MakeCurrent(state->win, sdl->ctx))
   {
      sdl3_ctx_window_bind_gl(data, NULL);
      video_window_mark_closed(&state->common);
      return false;
   }
   SDL_GL_SetSwapInterval(0);
   sdl->window_interval = true;
   return true;
}

static bool sdl3_ctx_window_present_gl(void *data,
      video_window_native_t *window)
{
   sdl3_video_window_t *state = window
      ? (sdl3_video_window_t*)window->state : NULL;
   if (     !data || !state || state->common.owner != data
         || state->common.closed || !window->presentable)
      return false;
   if (!SDL_GL_SwapWindow(state->win))
   {
      video_window_mark_closed(&state->common);
      return false;
   }
   return true;
}

static void sdl3_ctx_window_destroy(void *data,
      video_window_native_t *window)
{
   sdl3_video_window_t *state = window
      ? (sdl3_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return;
   if (SDL_GL_GetCurrentWindow() == state->win)
      sdl3_ctx_window_bind_gl(data, NULL);
   sdl3_video_window_destroy(data, window);
}

static void sdl3_ctx_window_keep(void *data,
      video_window_native_t *window)
{
   sdl3_video_window_t *state = window
      ? (sdl3_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return;
   if (SDL_GL_GetCurrentWindow() == state->win)
      sdl3_ctx_window_bind_gl(data, NULL);
   sdl3_video_window_keep(data, window);
}

static bool sdl3_ctx_windows_usable(void)
{
   return sdl3_video_windows_supported()
      && retro_atomic_load_acquire_int(&sdl3_gl_windows_drawable);
}

static bool sdl3_ctx_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   gfx_ctx_sdl3_data_t *sdl = (gfx_ctx_sdl3_data_t*)data;
   if (!sdl || !sdl->ctx)
      return false;
   return sdl3_video_window_create(data, SDL_WINDOW_OPENGL, request, window);
}

static bool sdl3_ctx_window_take(void *data, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   return sdl3_video_window_take(data, screen, window, display,
         SDL_WINDOW_OPENGL);
}

static const gfx_ctx_window_driver_t sdl3_ctx_windows = {
   sdl3_ctx_window_create,
   sdl3_video_window_update,
   sdl3_video_window_poll,
   sdl3_ctx_window_bind_gl,
   sdl3_ctx_window_present_gl,
   sdl3_ctx_window_destroy,
   sdl3_ctx_window_keep,
   sdl3_ctx_window_take,
   sdl3_ctx_windows_usable
};
#endif

const gfx_ctx_driver_t gfx_ctx_sdl3_gl =
{
   sdl3_ctx_init,
   sdl3_ctx_destroy,
   sdl3_ctx_get_api,
   sdl3_ctx_bind_api,
   sdl3_ctx_swap_interval,
   sdl3_ctx_set_video_mode,
   sdl3_ctx_get_video_size,
   sdl3_ctx_get_refresh_rate,
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   sdl3_ctx_get_metrics,
   NULL, /* translate_aspect */
   sdl3_ctx_update_title,
   sdl3_ctx_check_window,
   NULL, /* set_resize */
   sdl3_ctx_has_focus,
   sdl3_suppress_screensaver,
   true, /* has_windowed */
   sdl3_ctx_swap_buffers,
   sdl3_ctx_input_driver,
   sdl3_ctx_get_proc_address,
   NULL, /* image_buffer_init */
   NULL, /* image_buffer_write */
   sdl3_show_mouse,
   "gl_sdl3",
   sdl3_ctx_get_flags,
   sdl3_ctx_set_flags,
   sdl3_ctx_bind_hw_render,
   NULL, /* get_context_data */
   sdl3_ctx_make_current,
   NULL, /* create_surface */
   NULL, /* destroy_surface */
   sdl3_ctx_presentable,
   NULL, /* last_present_time */
   sdl3_ctx_release_current,
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
#ifdef HAVE_VIDEO_WINDOWS
   &sdl3_ctx_windows
#else
   NULL  /* windows */
#endif
};
