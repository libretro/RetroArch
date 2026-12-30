/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_X11
#include <X11/Xlib.h>
#endif

#include <string/stdstring.h>

#include "../../configuration.h"
#include "../../gfx/video_defines.h"
#include "../../gfx/video_driver.h"
#include "../../verbosity.h"

#include "SDL.h"

#include "../common/sdl2_common.h"

#ifdef WEBOS
#include <SDL_webOS.h>
#endif

typedef struct gfx_ctx_sdl2_data
{
   SDL_Window    *win;
   SDL_GLContext  ctx;
   SDL_GLContext  shared_ctx;

   int  width;
   int  height;
   int  new_width;
   int  new_height;
   int  interval;
   /* See sdl2_window_change_fullscreen() */
   unsigned windowed_dims;

   bool full;
   bool resized;
   bool subsystem_inited;
   bool debug;
   bool use_hw_ctx;    /* a shared context is wanted */
   bool shared_failed; /* and it could not be made */
   /* A secondary's interval was set since the main one was */
   bool window_interval;
} gfx_ctx_sdl2_data_t;

/* bind_api runs before init (see video_context_driver_init), when SDL
 * video may be down and would drop the attributes. */
static enum gfx_ctx_api sdl2_gl_api = GFX_CTX_OPENGL_API;
static unsigned sdl2_gl_major       = 0;
static unsigned sdl2_gl_minor       = 0;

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
   bool debug;
} sdl2_gl_kept;

void sdl2_gl_release_kept(void);

/* Lets go of what holds them up */
static void sdl2_ctx_forget_kept(void)
{
   sdl2_gl_kept.ctx        = NULL;
   sdl2_gl_kept.shared_ctx = NULL;
   SDL_GL_UnloadLibrary();
   SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void sdl2_gl_release_kept(void)
{
   if (!sdl2_gl_kept.ctx)
      return;
   if (sdl2_gl_kept.shared_ctx)
      SDL_GL_DeleteContext(sdl2_gl_kept.shared_ctx);
   SDL_GL_DeleteContext(sdl2_gl_kept.ctx);
   sdl2_ctx_forget_kept();
}

static bool sdl2_ctx_keep_contexts(gfx_ctx_sdl2_data_t *sdl)
{
   if (     !sdl->ctx || !sdl->win || sdl2_gl_kept.ctx
         || !((uint32_t)retro_atomic_load_relaxed_int(
               &video_state_get_ptr()->flags) & VIDEO_FLAG_CACHE_CONTEXT)
         || SDL_InitSubSystem(SDL_INIT_VIDEO) < 0)
      return false;
   if (SDL_GL_LoadLibrary(NULL) < 0)
   {
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      return false;
   }
   SDL_GL_MakeCurrent(sdl->win, NULL);
   sdl2_gl_kept.ctx        = sdl->ctx;
   sdl2_gl_kept.shared_ctx = sdl->shared_ctx;
   sdl2_gl_kept.api        = sdl2_gl_api;
   sdl2_gl_kept.major      = sdl2_gl_major;
   sdl2_gl_kept.minor      = sdl2_gl_minor;
   sdl2_gl_kept.debug      = sdl->debug;
   return true;
}

/* Hands them on to the new window, or lets go of them */
static bool sdl2_ctx_take_contexts(gfx_ctx_sdl2_data_t *sdl)
{
   if (!sdl2_gl_kept.ctx)
      return false;
   if (     sdl2_gl_kept.api   == sdl2_gl_api
         && sdl2_gl_kept.major == sdl2_gl_major
         && sdl2_gl_kept.minor == sdl2_gl_minor
         && sdl2_gl_kept.debug == sdl->debug
         && (sdl2_gl_kept.shared_ctx != NULL) == sdl->use_hw_ctx
         && SDL_GL_MakeCurrent(sdl->win, sdl2_gl_kept.ctx) == 0)
   {
      sdl->ctx        = sdl2_gl_kept.ctx;
      sdl->shared_ctx = sdl2_gl_kept.shared_ctx;
      sdl2_ctx_forget_kept();
      return true;
   }
   sdl2_gl_release_kept();
   return false;
}

/* Makes the core's shared context; the main one is current after. */
static bool sdl2_ctx_create_shared(gfx_ctx_sdl2_data_t *sdl)
{
   if (SDL_GL_MakeCurrent(sdl->win, sdl->ctx) == 0)
   {
      SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
      sdl->shared_ctx = SDL_GL_CreateContext(sdl->win);
      SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
      SDL_GL_MakeCurrent(sdl->win, sdl->ctx);
   }
   if (sdl->shared_ctx)
      return true;
   RARCH_ERR("[SDL GL] Failed to create shared GL context, the core shares the main one: %s.\n",
         SDL_GetError());
   sdl->shared_failed = true;
   return false;
}

static void sdl2_ctx_destroy_resources(gfx_ctx_sdl2_data_t *sdl)
{
   if (!sdl)
      return;

   if (!sdl2_ctx_keep_contexts(sdl))
   {
      if (sdl->ctx)
         SDL_GL_DeleteContext(sdl->ctx);

      if (sdl->shared_ctx)
         SDL_GL_DeleteContext(sdl->shared_ctx);
   }

   if (sdl->win)
      SDL_DestroyWindow(sdl->win);

   sdl->ctx = NULL;
   sdl->shared_ctx = NULL;
   sdl->win = NULL;
}

#ifdef HAVE_VIDEO_WINDOWS
static void sdl2_ctx_window_destroy(void *data,
      video_window_native_t *window);

/* Whether the screens' windows can be drawn, read on any thread. SDL's
 * GLX lets an X window's back buffer go once the context is made current
 * on another window, so the main window's frame would be gone by its
 * swap. EGL keeps each window's surface. */
static retro_atomic_int_t sdl2_ctx_windows_drawable;

static bool sdl2_ctx_keeps_buffers(void)
{
   if (!string_is_equal(SDL_GetCurrentVideoDriver(), "x11"))
      return true;
#ifdef SDL_HINT_VIDEO_X11_FORCE_EGL
   /* With it SDL makes an EGL window or none */
   return SDL_GetHintBoolean(SDL_HINT_VIDEO_X11_FORCE_EGL, SDL_FALSE);
#else
   return false;
#endif
}
#endif

static void sdl2_ctx_destroy(void *data)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;

   if (!sdl)
      return;

#ifdef HAVE_VIDEO_WINDOWS
   sdl2_video_windows_free(sdl, sdl2_ctx_window_destroy);
#endif
   sdl2_ctx_destroy_resources(sdl);
#ifndef WEBOS
   if (sdl->subsystem_inited)
#endif
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
   free(sdl);
}

static void *sdl2_ctx_init(void *video_driver)
{
   gfx_ctx_sdl2_data_t *sdl     = (gfx_ctx_sdl2_data_t*)
      calloc(1, sizeof(gfx_ctx_sdl2_data_t));
   uint32_t sdl_subsystem_flags = SDL_WasInit(0);

   if (!sdl)
      return NULL;

#ifdef HAVE_X11
   XInitThreads();
#endif

#ifdef WEBOS
   SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_BACK, "true");
   SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_EXIT, "true");
   SDL_SetHint(SDL_HINT_WEBOS_CURSOR_SLEEP_TIME, "5000");
#endif

   /* Initialise graphics subsystem, if required */
   if (sdl_subsystem_flags == 0)
   {
      if (SDL_Init(SDL_INIT_VIDEO) < 0)
         goto error;
   }
   else
   {
      /* A reference of its own with video up too: that may be a kept
       * window's hold, which take() quits */
      if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0)
         goto error;
      sdl->subsystem_inited = true;
   }
#ifdef HAVE_VIDEO_WINDOWS
   sdl2_video_windows_probe();
#endif

   RARCH_LOG("[SDL GL] SDL %i.%i.%i gfx context driver initialized.\n",
         SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL);

   return sdl;

error:
   RARCH_WARN("[SDL GL] Failed to initialize SDL gfx context driver: %s.\n",
         SDL_GetError());

   sdl2_ctx_destroy(sdl);

   return NULL;
}

static enum gfx_ctx_api sdl2_ctx_get_api(void *data) { return sdl2_gl_api; }

static bool sdl2_ctx_bind_api(void *data,
      enum gfx_ctx_api api, unsigned major,
      unsigned minor)
{
   if (api != GFX_CTX_OPENGL_API && api != GFX_CTX_OPENGL_ES_API)
      return false;

   sdl2_gl_api   = api;
   sdl2_gl_major = major;
   sdl2_gl_minor = minor;

   return true;
}

static void sdl2_ctx_swap_interval(void *data, int interval)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
   if (sdl)
      sdl->interval = interval;
   SDL_GL_SetSwapInterval(interval);
}

static bool sdl2_ctx_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned fsflag              = 0;
   gfx_ctx_sdl2_data_t *sdl     = (gfx_ctx_sdl2_data_t*)data;
   settings_t *settings         = config_get_ptr();
   bool windowed_fullscreen     = settings->bools.video_windowed_fullscreen;
   unsigned video_monitor_index = settings->uints.video_monitor_index;
#ifdef HAVE_VIDEO_WINDOWS
   bool had_window              = sdl->win != NULL;
#endif

   /* A toggle of the window there is */
   if (sdl->win && sdl->ctx && (!fullscreen || windowed_fullscreen)
         && sdl2_fullscreen_in_place())
   {
      if (!sdl2_window_change_fullscreen(sdl->win, dims,
               &sdl->windowed_dims, fullscreen))
         goto error;
      sdl->full                 = fullscreen;
      SDL_GetWindowSize(sdl->win, &sdl->width, &sdl->height);
#ifdef HAVE_VIDEO_WINDOWS
      sdl2_video_monitors_moved();
      sdl2_video_monitors_publish(sdl->win, false);
#endif
      return true;
   }

   sdl->new_width               = width;
   sdl->new_height              = height;

   if (fullscreen)
   {
      if (windowed_fullscreen)
         fsflag                 = SDL_WINDOW_FULLSCREEN_DESKTOP;
      else
         fsflag                 = SDL_WINDOW_FULLSCREEN;
   }

   if (sdl->win)
   {
      SDL_SetWindowSize(sdl->win, width, height);

      if (fullscreen)
         SDL_SetWindowFullscreen(sdl->win, fsflag);
   }
   else
   {
      unsigned display          = video_monitor_index;
#ifndef GL_DEBUG
      struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
#endif

      /* GL attributes must be set before the window is created. A new
       * main window starts from SDL's defaults, as SDL keeps the last
       * context's while video stays up. */
#if SDL_VERSION_ATLEAST(2, 0, 2)
      SDL_GL_ResetAttributes();
#endif
#ifdef GL_DEBUG
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#else
      sdl->debug                = hwr && hwr->debug_context;
      if (sdl->debug)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,
               SDL_GL_CONTEXT_DEBUG_FLAG);
#endif
      /* As the native contexts: a core profile from GL 3.2, none below,
       * where SDL makes a legacy context unless the debug flag is set.
       * 0.0 asks for no version and keeps SDL's defaults. */
      if (sdl2_gl_api == GFX_CTX_OPENGL_ES_API)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
               SDL_GL_CONTEXT_PROFILE_ES);
      else if (sdl2_gl_major * 1000 + sdl2_gl_minor >= 3002)
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
               SDL_GL_CONTEXT_PROFILE_CORE);
      if (sdl2_gl_major > 0)
      {
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, sdl2_gl_major);
         SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, sdl2_gl_minor);
      }

      sdl->win                  = SDL_CreateWindow("RetroArch",
            SDL_WINDOWPOS_UNDEFINED_DISPLAY(display),
            SDL_WINDOWPOS_UNDEFINED_DISPLAY(display),
            width, height,
            SDL_WINDOW_OPENGL | fsflag);
      if (sdl->win)
         sdl2_window_set_icon(sdl->win);
   }

   if (!sdl->win)
      goto error;

#if defined(_WIN32)
   sdl2_set_handles(sdl->win, RARCH_DISPLAY_WIN32);
#elif defined(HAVE_X11)
   sdl2_set_handles(sdl->win, RARCH_DISPLAY_X11);
#elif defined(HAVE_COCOA)
   sdl2_set_handles(sdl->win, RARCH_DISPLAY_OSX);
#endif

   if (sdl->ctx || sdl2_ctx_take_contexts(sdl))
   {
      video_driver_cache_context_ack_set();
      RARCH_LOG("[SDL GL] Using cached GL context.\n");
   }
   else
   {
      if (!(sdl->ctx = SDL_GL_CreateContext(sdl->win)))
         goto error;
   }

   /* Made now, so a context that cannot share says so by the time the
    * video driver asks (GFX_CTX_FLAGS_NO_SHARED_CONTEXT). */
   if (sdl->use_hw_ctx && !sdl->shared_ctx && !sdl->shared_failed)
      sdl2_ctx_create_shared(sdl);

   sdl->full                    = fullscreen;
   sdl->windowed_dims           = fullscreen ? 0 : dims;
   sdl2_fullscreen_window_made(sdl->win);
   sdl->width                   = width;
   sdl->height                  = height;

#ifdef HAVE_VIDEO_WINDOWS
   retro_atomic_store_release_int(&sdl2_ctx_windows_drawable,
         sdl2_ctx_keeps_buffers());
   /* Before the first frame lays the screens out */
   sdl2_video_monitors_publish(sdl->win, !had_window);
#endif

   return true;

error:
   RARCH_WARN("[SDL GL] Failed to set video mode: %s.\n", SDL_GetError());
   return false;
}

static void sdl2_ctx_get_video_size(void *data,
      unsigned *dims)
{
   settings_t    *settings  = config_get_ptr();
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;

   if (!sdl)
      return;

   *dims = VIDEO_SCALE_PACK(sdl->width, sdl->height);

   if (!sdl->win)
   {
      SDL_DisplayMode mode = {0};
      int i                = settings->uints.video_monitor_index;
      if (SDL_GetCurrentDisplayMode(i, &mode) < 0)
         RARCH_WARN("[SDL GL] Failed to get display #%i mode: %s.\n", i,
                    SDL_GetError());

      *dims = VIDEO_SCALE_PACK(mode.w, mode.h);
   }
}

static void sdl2_ctx_update_title(void *data)
{
   const char *title = video_driver_lend_window_title(NULL, false);
   if (title)
      SDL_SetWindowTitle((SDL_Window*)
            video_driver_display_userdata_get(), title);
}

static void sdl2_ctx_check_window(void *data, bool *quit,
      bool *resize,unsigned *dims)
{
   SDL_Event event;
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;

   SDL_PumpEvents();
#ifdef HAVE_VIDEO_WINDOWS
   sdl2_video_windows_judge();
#endif

   while (SDL_PeepEvents(&event, 1,
            SDL_GETEVENT, SDL_QUIT, SDL_WINDOWEVENT) > 0)
   {
      switch (event.type)
      {
         case SDL_QUIT:
         case SDL_APP_TERMINATING:
            *quit = true;
            break;
#if defined(HAVE_VIDEO_WINDOWS) && SDL_VERSION_ATLEAST(2, 0, 14)
         case SDL_DISPLAYEVENT:
            sdl2_video_monitors_changed(
                  event.display.event == SDL_DISPLAYEVENT_DISCONNECTED);
            break;
#endif
         case SDL_WINDOWEVENT:
#ifdef HAVE_VIDEO_WINDOWS
            if (sdl2_video_window_event(&event, quit))
               break;
#endif
            /* RESIZED comes only for what SDL was not asked itself */
            if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            {
               sdl->resized    = true;
               sdl->new_width  = event.window.data1;
               sdl->new_height = event.window.data2;
            }
            /* It may be on another display now */
            else if (event.window.event == SDL_WINDOWEVENT_MOVED)
            {
               video_driver_window_output_changed();
#ifdef HAVE_VIDEO_WINDOWS
               sdl2_video_monitors_moved();
#endif
            }
#if defined(HAVE_VIDEO_WINDOWS) && SDL_VERSION_ATLEAST(2, 0, 18)
            else if (event.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)
               sdl2_video_monitors_moved();
#endif
            break;
         default:
            break;
      }
   }
#ifdef HAVE_VIDEO_WINDOWS
   sdl2_video_monitors_publish(sdl->win, false);
#endif

   if (sdl->resized)
   {
      *dims         = VIDEO_SCALE_PACK(sdl->new_width, sdl->new_height);
      *resize        = true;
      sdl->resized   = false;
      sdl->width     = sdl->new_width;
      sdl->height    = sdl->new_height;
   }
}

static bool sdl2_ctx_has_focus(void *data)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
#ifdef WEBOS
   /* We do not receive mouse focus when non-magic remote is used. */
   unsigned flags           = (SDL_WINDOW_INPUT_FOCUS);
#else
   unsigned flags           = (SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS);
#endif
   unsigned have            = SDL_GetWindowFlags(sdl->win);
#ifdef HAVE_VIDEO_WINDOWS
   /* The keyboard on one of RetroArch's windows and the pointer over
    * another still counts */
   have                    |= sdl2_video_windows_flags();
#endif
   return (have & flags) == flags;
}

static void sdl2_ctx_swap_buffers(void *data)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
   if (sdl)
      SDL_GL_SwapWindow(sdl->win);
}

static void sdl2_ctx_input_driver(void *data,
      const char *name)
{
}

static gfx_ctx_proc_t sdl2_ctx_get_proc_address(const char *name)
{
   void *addr = SDL_GL_GetProcAddress(name);
   return *((gfx_ctx_proc_t*)(&addr));
}

static void sdl2_ctx_show_mouse(void *data, bool state) { SDL_ShowCursor(state); }

static uint32_t sdl2_ctx_get_flags(void *data)
{
   uint32_t flags           = 0;
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;

   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#ifndef WEBOS
   if (sdl2_fullscreen_in_place())
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
#endif
   if (sdl && sdl->shared_failed)
      BIT32_SET(flags, GFX_CTX_FLAGS_NO_SHARED_CONTEXT);

   return flags;
}

static bool sdl2_ctx_suppress_screensaver(void *data, bool enable) { return false; }
static void sdl2_ctx_set_flags(void *data, uint32_t flags) { }

static void sdl2_ctx_bind_hw_render(void *data, bool enable)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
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
            || (!sdl->shared_failed && sdl2_ctx_create_shared(sdl))))
   {
      /* EGL has the window's surface current on one thread at a time,
       * and with threaded video that is the video thread: the core
       * renders to framebuffers and does without. */
      if (SDL_GL_MakeCurrent(sdl->win, sdl->shared_ctx) < 0)
         SDL_GL_MakeCurrent(NULL, sdl->shared_ctx);
   }
   else
      SDL_GL_MakeCurrent(sdl->win, sdl->ctx);
}

/* The threaded wrapper's hardware ring gives up the core's context on
 * the main thread here at teardown. */
static void sdl2_ctx_release_current(void *data)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
   if (sdl && sdl->win)
      SDL_GL_MakeCurrent(sdl->win, NULL);
}

/* A minimised or hidden window has nothing behind it to present to:
 * SDL_GL_SwapWindow() returns at once instead of blocking to vblank,
 * so with vsync as the only pacing the loop would spin. SDL keeps the
 * state, so there is none of ours to keep. */
static bool sdl2_ctx_presentable(void *data)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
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
static bool sdl2_ctx_window_bind_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_sdl2_data_t *sdl   = (gfx_ctx_sdl2_data_t*)data;
   sdl2_video_window_t *state = window
      ? (sdl2_video_window_t*)window->state : NULL;

   if (!sdl || !sdl->win || !sdl->ctx)
      return false;
   if (!window)
   {
      if (SDL_GL_MakeCurrent(sdl->win, sdl->ctx) < 0)
         return false;
      if (sdl->window_interval)
         SDL_GL_SetSwapInterval(sdl->interval);
      sdl->window_interval = false;
      return true;
   }
   if (!state || state->common.owner != data || state->common.closed)
      return false;
   if (SDL_GL_MakeCurrent(state->win, sdl->ctx) < 0)
   {
      sdl2_ctx_window_bind_gl(data, NULL);
      video_window_mark_closed(&state->common);
      return false;
   }
   SDL_GL_SetSwapInterval(0);
   sdl->window_interval = true;
   return true;
}

/* SDL 2 swaps only the current window and says nothing either way */
static bool sdl2_ctx_window_present_gl(void *data,
      video_window_native_t *window)
{
   sdl2_video_window_t *state = window
      ? (sdl2_video_window_t*)window->state : NULL;
   if (     !data || !state || state->common.owner != data
         || state->common.closed || !window->presentable)
      return false;
   if (SDL_GL_GetCurrentWindow() != state->win)
   {
      video_window_mark_closed(&state->common);
      return false;
   }
   SDL_GL_SwapWindow(state->win);
   return true;
}

static void sdl2_ctx_window_destroy(void *data,
      video_window_native_t *window)
{
   sdl2_video_window_t *state = window
      ? (sdl2_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return;
   if (SDL_GL_GetCurrentWindow() == state->win)
      sdl2_ctx_window_bind_gl(data, NULL);
   sdl2_video_window_destroy(data, window);
}

static void sdl2_ctx_window_keep(void *data,
      video_window_native_t *window)
{
   sdl2_video_window_t *state = window
      ? (sdl2_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return;
   if (SDL_GL_GetCurrentWindow() == state->win)
      sdl2_ctx_window_bind_gl(data, NULL);
   sdl2_video_window_keep(data, window);
}

static bool sdl2_ctx_windows_usable(void)
{
   return sdl2_video_windows_supported()
      && retro_atomic_load_acquire_int(&sdl2_ctx_windows_drawable);
}

static bool sdl2_ctx_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   gfx_ctx_sdl2_data_t *sdl = (gfx_ctx_sdl2_data_t*)data;
   if (!sdl || !sdl->ctx)
      return false;
   return sdl2_video_window_create(data, sdl->win, request, window);
}

static const gfx_ctx_window_driver_t sdl2_ctx_windows = {
   sdl2_ctx_window_create,
   sdl2_video_window_update,
   sdl2_video_window_poll,
   sdl2_ctx_window_bind_gl,
   sdl2_ctx_window_present_gl,
   sdl2_ctx_window_destroy,
   sdl2_ctx_window_keep,
   sdl2_video_window_take,
   sdl2_ctx_windows_usable
};
#endif

const gfx_ctx_driver_t gfx_ctx_sdl2_gl =
{
   sdl2_ctx_init,
   sdl2_ctx_destroy,
   sdl2_ctx_get_api,
   sdl2_ctx_bind_api,
   sdl2_ctx_swap_interval,
   sdl2_ctx_set_video_mode,
   sdl2_ctx_get_video_size,
   NULL, /* get_refresh_rate */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_metrics */
   NULL, /* translate_aspect */
   sdl2_ctx_update_title,
   sdl2_ctx_check_window,
   NULL, /* set_resize */
   sdl2_ctx_has_focus,
   sdl2_ctx_suppress_screensaver,
   true, /* has_windowed */
   sdl2_ctx_swap_buffers,
   sdl2_ctx_input_driver,
   sdl2_ctx_get_proc_address,
   NULL,
   NULL,
   sdl2_ctx_show_mouse,
   "gl_sdl",
   sdl2_ctx_get_flags,
   sdl2_ctx_set_flags,
   sdl2_ctx_bind_hw_render,
   NULL,
   NULL,
   NULL, /* create_surface */
   NULL, /* destroy_surface */
   sdl2_ctx_presentable,
   NULL, /* last_present_time */
   sdl2_ctx_release_current,
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
#ifdef HAVE_VIDEO_WINDOWS
   &sdl2_ctx_windows
#else
   NULL  /* windows */
#endif
};
