/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#include <stdint.h>
#include <stdlib.h>
#include <signal.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
#include <GL/glx.h>
#include <glsym/rglgen.h>

#ifndef GLX_SAMPLE_BUFFERS
#define GLX_SAMPLE_BUFFERS 100000
#endif

#ifndef GLX_SAMPLES
#define GLX_SAMPLES 100001
#endif

#endif

#include <string/stdstring.h>
#include <compat/strcasestr.h>
#include <X11/Xatom.h>

#include "../../configuration.h"
#include "../../frontend/frontend_driver.h"
#include "../../input/input_driver.h"
#include "../../verbosity.h"
#include "../common/gl_common.h"
#include "../common/x11_common.h"

#ifdef HAVE_XINERAMA
#include "../common/xinerama_common.h"
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
static int      (*g_pglSwapInterval)(int);
static int      (*g_pglSwapIntervalSGI)(int);
static void     (*g_pglSwapIntervalEXT)(Display*, GLXDrawable, int);
#endif

typedef struct gfx_ctx_x_data
{
   bool use_hw_ctx;
   bool core_es;
   bool core_es_core;
   bool debug;
#ifdef HAVE_XF86VM
   bool should_reset_mode;
#endif
   bool is_fullscreen;
   bool is_double;
   bool core_hw_context_enable;
   bool adaptive_vsync;
   bool msaa_enable;

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   GLXWindow glx_win;
   GLXContext ctx, hw_ctx;
   GLXFBConfig fbc;
   unsigned swap_mode;
   /* ctx's attributes, for a shared context of the same kind; unused
    * where ctx was made without them. */
   int ctx_attribs[16];
   bool ctx_attribs_used;
#endif

   int interval;
   /* Whether a swap goes past a compositor: the window asked to, or
    * there is none (gfx_ctx_x_present_immediate) */
   bool uncomposed;
} gfx_ctx_x_data_t;

/* TODO/FIXME - static globals */
static unsigned g_major                       = 0;
static unsigned g_minor                       = 0;
static enum gfx_ctx_api x_api                 = GFX_CTX_NONE;
static gfx_ctx_x_data_t *current_context_data = NULL;

typedef struct Hints
{
   unsigned long flags;
   unsigned long functions;
   unsigned long decorations;
   long          inputMode;
   unsigned long status;
} Hints;


#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
static PFNGLXCREATECONTEXTATTRIBSARBPROC glx_create_context_attribs;

static int GLXExtensionSupported(Display *dpy, const char *ext)
{
   /* Every occurrence is tried: a longer extension listed first that
    * starts with @ext used to hide @ext itself */
   return    string_has_token(glXQueryExtensionsString(dpy,
                  DefaultScreen(dpy)), ' ', ext)
          || string_has_token(glXGetClientString(dpy, GLX_EXTENSIONS),
                  ' ', ext);
}

static int x_log_error_handler(Display *dpy, XErrorEvent *event)
{
   char buf[1024];
   XGetErrorText(dpy, event->error_code, buf, sizeof buf);
   RARCH_WARN("[GLX] X error message: %s, request code: %d, minor code: %d.\n",
         buf, event->request_code, event->minor_code);
   return 0;
}
#endif

static int x_nul_handler(Display *dpy, XErrorEvent *event) { return 0; }

#if defined(HAVE_VIDEO_WINDOWS) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE))
/* Interval 0 for a secondary's drawable, current, by
 * gfx_ctx_x_swap_interval()'s choice of call without its logging. EXT
 * and MESA set that drawable's own, so once is enough and the main
 * window keeps its interval; SGI has no 0. */
static void gfx_ctx_x_window_interval(gfx_ctx_x_data_t *x,
      GLXDrawable drawable)
{
   if (!x->is_double)
      return;
   if (x->swap_mode && g_pglSwapInterval)
      g_pglSwapInterval(0);
   else if (g_pglSwapIntervalEXT)
      g_pglSwapIntervalEXT(g_x11_dpy, drawable, 0);
   else if (g_pglSwapInterval)
      g_pglSwapInterval(0);
}

/* A secondary window is drawn with the main window's context, on a
 * GLX window of the same config; NULL puts the context back on the main
 * window. */
static bool gfx_ctx_x_window_bind_gl(void *data,
      video_window_native_t *window)
{
   GLXDrawable drawable;
   gfx_ctx_x_data_t *x       = (gfx_ctx_x_data_t*)data;
   x11_video_window_t *state = window
      ? (x11_video_window_t*)window->state : NULL;

   if (!x || !x->ctx || !g_x11_dpy)
      return false;
   if (!window)
      return    x->glx_win
             && glXMakeContextCurrent(g_x11_dpy, x->glx_win, x->glx_win,
                  x->ctx);
   if (     !state || state->common.owner != data || state->common.closed
         || !state->drawable)
      return false;
   drawable = (GLXDrawable)(uintptr_t)state->drawable;
   if (!glXMakeContextCurrent(g_x11_dpy, drawable, drawable, x->ctx))
   {
      /* A drawable that cannot be made current fails the window, and
       * the main window's is current again */
      gfx_ctx_x_window_bind_gl(data, NULL);
      video_window_mark_closed(&state->common);
      return false;
   }
   if (!state->interval_set)
   {
      gfx_ctx_x_window_interval(x, drawable);
      state->interval_set = true;
   }
   return true;
}

static bool gfx_ctx_x_window_present_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_x_data_t *x       = (gfx_ctx_x_data_t*)data;
   x11_video_window_t *state = window
      ? (x11_video_window_t*)window->state : NULL;
   if (     !x || !state || state->common.owner != data
         || state->common.closed
         || !state->drawable || !window->presentable)
      return false;
   if (x->is_double)
      glXSwapBuffers(g_x11_dpy, (GLXDrawable)(uintptr_t)state->drawable);
   return true;
}

/* The window's GL drawable gone, for its own teardown or a keep */
static bool gfx_ctx_x_window_unbind(void *data,
      video_window_native_t *window)
{
   x11_video_window_t *state = window
      ? (x11_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return false;
   if (state->drawable)
   {
      GLXDrawable drawable = (GLXDrawable)(uintptr_t)state->drawable;
      if (glXGetCurrentDrawable() == drawable)
         gfx_ctx_x_window_bind_gl(data, NULL);
      glXDestroyWindow(g_x11_dpy, drawable);
   }
   return true;
}

static void gfx_ctx_x_window_destroy(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_x_window_unbind(data, window))
      x11_video_window_destroy(data, window);
}

static void gfx_ctx_x_window_keep(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_x_window_unbind(data, window))
      x11_video_window_keep(data, window);
}

static bool gfx_ctx_x_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   XVisualInfo *vi;
   GLXWindow drawable;
   bool ok;
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   if (!x || !x->ctx || !x->glx_win)
      return false;
   if (!(vi = glXGetVisualFromFBConfig(g_x11_dpy, x->fbc)))
      return false;
   ok = x11_video_window_create(data, request, window, vi->visual,
         vi->depth);
   XFree(vi);
   if (!ok)
      return false;
   if (!(drawable = glXCreateWindow(g_x11_dpy, x->fbc,
               (Window)(uintptr_t)window->surface, NULL)))
   {
      x11_video_window_destroy(data, window);
      return false;
   }
   x11_video_window_show(window, (void*)(uintptr_t)drawable, drawable);
   return true;
}

/* Kept by the last driver: adopted where it is on this config's visual */
static bool gfx_ctx_x_window_take(void *data, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   XVisualInfo *vi;
   GLXWindow drawable;
   bool ok;
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   if (!x || !x->ctx || !x->glx_win)
      return false;
   if (!(vi = glXGetVisualFromFBConfig(g_x11_dpy, x->fbc)))
      return false;
   ok = x11_video_window_take(data, screen, window, display,
         vi->visualid);
   XFree(vi);
   if (!ok)
      return false;
   if (!(drawable = glXCreateWindow(g_x11_dpy, x->fbc,
               (Window)(uintptr_t)window->surface, NULL)))
   {
      x11_video_window_destroy(data, window);
      return false;
   }
   x11_video_window_drawable(window, (void*)(uintptr_t)drawable, drawable);
   x11_video_window_taken(window);
   return true;
}

static const gfx_ctx_window_driver_t gfx_ctx_x_windows = {
   gfx_ctx_x_window_create,
   x11_video_window_update,
   x11_video_window_poll,
   gfx_ctx_x_window_bind_gl,
   gfx_ctx_x_window_present_gl,
   gfx_ctx_x_window_destroy,
   gfx_ctx_x_window_keep,
   gfx_ctx_x_window_take
};
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
/* The contexts of a video that went while the core wanted its own kept
 * (VIDEO_FLAG_CACHE_CONTEXT), for the next one, and what they were made
 * for: they are only good for a video that asks for the same. */
static struct
{
   Display *dpy;
   GLXContext ctx;
   GLXContext hw_ctx;
   enum gfx_ctx_api api;
   unsigned major;
   unsigned minor;
   int fbc_id;
   int ctx_attribs[16];
   bool ctx_attribs_used;
   bool core_es;
   bool debug;
} x_kept;

static int gfx_ctx_x_fbc_id(gfx_ctx_x_data_t *x)
{
   int id = 0;
   glXGetFBConfigAttrib(g_x11_dpy, x->fbc, GLX_FBCONFIG_ID, &id);
   return id;
}

static void gfx_ctx_x_keep_contexts(gfx_ctx_x_data_t *x)
{
   x_kept.dpy              = g_x11_dpy;
   x_kept.ctx              = x->ctx;
   x_kept.hw_ctx           = x->hw_ctx;
   x_kept.api              = x_api;
   x_kept.major            = g_major;
   x_kept.minor            = g_minor;
   x_kept.fbc_id           = gfx_ctx_x_fbc_id(x);
   x_kept.ctx_attribs_used = x->ctx_attribs_used;
   x_kept.core_es          = x->core_es;
   x_kept.debug            = x->debug;
   memcpy(x_kept.ctx_attribs, x->ctx_attribs, sizeof(x_kept.ctx_attribs));
}

/* Hands them on, or lets go of them */
static void gfx_ctx_x_take_contexts(gfx_ctx_x_data_t *x)
{
   if (!x_kept.ctx)
      return;
   if (     x_kept.dpy     == g_x11_dpy
         && x_kept.api     == x_api
         && x_kept.major   == g_major
         && x_kept.minor   == g_minor
         && x_kept.core_es == x->core_es
         && x_kept.debug   == x->debug
         && x_kept.fbc_id  == gfx_ctx_x_fbc_id(x)
         && (x_kept.hw_ctx != NULL) == x->use_hw_ctx)
   {
      x->ctx              = x_kept.ctx;
      x->hw_ctx           = x_kept.hw_ctx;
      x->ctx_attribs_used = x_kept.ctx_attribs_used;
      memcpy(x->ctx_attribs, x_kept.ctx_attribs, sizeof(x->ctx_attribs));
   }
   else if (x_kept.dpy == g_x11_dpy)
   {
      if (x_kept.hw_ctx)
         glXDestroyContext(g_x11_dpy, x_kept.hw_ctx);
      glXDestroyContext(g_x11_dpy, x_kept.ctx);
   }
   x_kept.ctx    = NULL;
   x_kept.hw_ctx = NULL;
}
#endif

static void gfx_ctx_x_destroy_resources(gfx_ctx_x_data_t *x)
{
#if defined(HAVE_VIDEO_WINDOWS) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE))
   if (g_x11_dpy)
      x11_video_windows_free(x, gfx_ctx_x_window_destroy);
#endif
   x11_input_ctx_destroy();

   if (g_x11_dpy)
   {
      switch (x_api)
      {
         case GFX_CTX_OPENGL_API:
         case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
            if (x->ctx)
            {
               uint32_t video_st_flags;
               video_driver_state_t *video_st = video_state_get_ptr();

               glXSwapBuffers(g_x11_dpy, x->glx_win);
               gl_finish();
               glXMakeContextCurrent(g_x11_dpy, None, None, NULL);

               video_st_flags = (uint32_t)retro_atomic_load_relaxed_int(&video_st->flags);
               if (video_st_flags & VIDEO_FLAG_CACHE_CONTEXT)
                  gfx_ctx_x_keep_contexts(x);
               else
               {
                  if (x->hw_ctx)
                     glXDestroyContext(g_x11_dpy, x->hw_ctx);
                  glXDestroyContext(g_x11_dpy, x->ctx);
               }
               x->ctx    = NULL;
               x->hw_ctx = NULL;
            }

            if (g_x11_win)
            {
               if (x->glx_win)
                  glXDestroyWindow(g_x11_dpy, x->glx_win);
               x->glx_win = 0;
            }
#endif
            break;
         case GFX_CTX_NONE:
         default:
            break;
      }
   }

   if (g_x11_win && g_x11_dpy)
   {
#ifdef HAVE_XINERAMA
      /* Save last used monitor for later. */
      xinerama_save_last_used_monitor(DefaultRootWindow(g_x11_dpy));
#endif
      x11_window_destroy(false);
   }

   x11_colormap_destroy();

#ifdef HAVE_XF86VM
   if (g_x11_dpy)
   {
      if (x->should_reset_mode)
      {
         x11_exit_fullscreen(g_x11_dpy);
         x->should_reset_mode = false;
      }
   }
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   g_pglSwapInterval    = NULL;
   g_pglSwapIntervalSGI = NULL;
   g_pglSwapIntervalEXT = NULL;
#endif
   g_major              = 0;
   g_minor              = 0;
   x->core_es           = false;

   if (current_context_data == x)
      current_context_data = NULL;
}

static void gfx_ctx_x_destroy(void *data)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   if (!x)
      return;

   gfx_ctx_x_destroy_resources(x);

   free(data);
}

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
/* GLX_OML_sync_control: UST is the time of the last vertical retrace,
 * in microseconds on CLOCK_MONOTONIC under Mesa, which is the clock
 * cpu_features_get_time_usec() reads here. Resolved on first use. */
typedef Bool (*glx_get_sync_values_oml_t)(Display*, GLXDrawable,
      int64_t*, int64_t*, int64_t*);
static glx_get_sync_values_oml_t g_pglGetSyncValuesOML;
static bool g_pglGetSyncValuesOML_resolved;

static retro_time_t gfx_ctx_x_last_present_time(void *data)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   int64_t ust = 0, msc = 0, sbc = 0;

   if (!x || !g_x11_dpy || !x->glx_win)
      return 0;
   if (!g_pglGetSyncValuesOML_resolved)
   {
      g_pglGetSyncValuesOML_resolved = true;
      if (GLXExtensionSupported(g_x11_dpy, "GLX_OML_sync_control"))
         g_pglGetSyncValuesOML = (glx_get_sync_values_oml_t)
            glXGetProcAddress((const GLubyte*)"glXGetSyncValuesOML");
   }
   if (!g_pglGetSyncValuesOML)
      return 0;
   if (!g_pglGetSyncValuesOML(g_x11_dpy, x->glx_win, &ust, &msc, &sbc))
      return 0;
   return (retro_time_t)ust;
}
#endif

/* A swap with no interval tears where no compositor shows it. */
static bool gfx_ctx_x_present_immediate(void *data)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   return x && x->interval == 0 && x->uncomposed;
}

static void gfx_ctx_x_swap_interval(void *data, int interval)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   x->interval = interval;

   if (x->swap_mode)
   {
      if (g_pglSwapInterval)
      {
         if (g_pglSwapInterval(x->interval) != 0)
            RARCH_WARN("[GLX] glXSwapInterval(%i) failed.\n", x->interval);
      }
      else if (g_pglSwapIntervalEXT)
         g_pglSwapIntervalEXT(g_x11_dpy, x->glx_win, x->interval);
      else if (g_pglSwapIntervalSGI)
      {
         if (g_pglSwapIntervalSGI(x->interval) != 0)
            RARCH_WARN("[GLX] glXSwapIntervalSGI(%i) failed.\n", x->interval);
      }
   }
   else
   {
      if (g_pglSwapIntervalEXT)
         g_pglSwapIntervalEXT(g_x11_dpy, x->glx_win, x->interval);
      else if (g_pglSwapInterval)
      {
         if (g_pglSwapInterval(x->interval) != 0)
            RARCH_WARN("[GLX] glXSwapInterval(%i) failed.\n", x->interval);
      }
      else if (g_pglSwapIntervalSGI)
      {
         if (g_pglSwapIntervalSGI(x->interval) != 0)
            RARCH_WARN("[GLX] glXSwapIntervalSGI(%i) failed.\n", x->interval);
      }
   }
#endif
}

static void gfx_ctx_x_swap_buffers(void *data)
{
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   if (x->is_double)
      glXSwapBuffers(g_x11_dpy, x->glx_win);
#endif
}

static bool gfx_ctx_x_set_resize(void *data, unsigned dims)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   if (!x)
      return false;

   /*
    * X11 loses focus on monitor/resolution swap and exits fullscreen.
    * Set window on top again to maintain both fullscreen and resolution.
    */
   if (x->is_fullscreen)
   {
      XMapRaised(g_x11_dpy, g_x11_win);
      RARCH_LOG("[GLX] Resized fullscreen resolution to %ux%u.\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   }

   return true;
}

static void *gfx_ctx_x_init(void *data)
{
   int nelements           = 0;
   int major               = 0;
   int minor               = 0;
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   static const int visual_attribs[] = {
      GLX_X_RENDERABLE     , True,
      GLX_DRAWABLE_TYPE    , GLX_WINDOW_BIT,
      GLX_RENDER_TYPE      , GLX_RGBA_BIT,
      GLX_DOUBLEBUFFER     , True,
      GLX_RED_SIZE         , 8,
      GLX_GREEN_SIZE       , 8,
      GLX_BLUE_SIZE        , 8,
      GLX_ALPHA_SIZE       , 8,
      GLX_DEPTH_SIZE       , 0,
      GLX_STENCIL_SIZE     , 0,
      GLX_SAMPLE_BUFFERS   , 0,
      GLX_SAMPLES          , 0,
      None
   };
   GLXFBConfig *fbcs       = NULL;
#endif
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)
      calloc(1, sizeof(gfx_ctx_x_data_t));
#ifndef GL_DEBUG
   struct retro_hw_render_callback *hwr =
      video_driver_get_hw_context();
#endif

   if (!x)
      return NULL;

   current_context_data = x;

   XInitThreads();

   if (!x11_connect())
      goto error;

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGLES) || defined(HAVE_OPENGL_CORE)
         glXQueryVersion(g_x11_dpy, &major, &minor);

         /* GLX 1.3+ minimum required. */
         if ((major * 1000 + minor) < 1003)
            goto error;

         glx_create_context_attribs = (PFNGLXCREATECONTEXTATTRIBSARBPROC)
            glXGetProcAddress((const GLubyte*)"glXCreateContextAttribsARB");

#ifdef GL_DEBUG
         x->debug          = true;
#else
         x->debug          = hwr->debug_context;
#endif

         /* Have to use ContextAttribs */
#ifdef HAVE_OPENGLES2
         x->core_es        = true;
         x->core_es_core   = true;
#else
         x->core_es        = (g_major * 1000 + g_minor) >= 3001;
         x->core_es_core   = (g_major * 1000 + g_minor) >= 3002;
#endif

         if ((x->core_es || x->debug) && !glx_create_context_attribs)
            goto error;

         fbcs = glXChooseFBConfig(g_x11_dpy, DefaultScreen(g_x11_dpy),
               visual_attribs, &nelements);

         if (!fbcs)
            goto error;

         if (!nelements)
         {
            XFree(fbcs);
            goto error;
         }

         x->fbc = fbcs[0];
         XFree(fbcs);
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         if (GLXExtensionSupported(g_x11_dpy, "GLX_EXT_swap_control_tear"))
         {
            RARCH_LOG("[GLX] GLX_EXT_swap_control_tear supported.\n");
            x->adaptive_vsync = true;
         }

         if (     GLXExtensionSupported(g_x11_dpy, "GLX_OML_sync_control")
               && GLXExtensionSupported(g_x11_dpy, "GLX_MESA_swap_control")
            )
            x->swap_mode         = 1;
#endif
         break;
      default:
         break;
   }

   return x;

error:
   if (x)
   {
      gfx_ctx_x_destroy_resources(x);
      free(x);
   }
   g_x11_screen = 0;

   return NULL;
}

static bool gfx_ctx_x_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   XEvent event;
#ifdef HAVE_XF86VM
   bool true_full            = false;
#endif
   int val                   = 0;
   int x_off                 = 0;
   int y_off                 = 0;
   XVisualInfo *vi           = NULL;
   XSetWindowAttributes swa  = {0};
   int (*old_handler)(Display*, XErrorEvent*) = NULL;
   gfx_ctx_x_data_t *x       = (gfx_ctx_x_data_t*)data;
   Atom net_wm_icon          = XInternAtom(g_x11_dpy, "_NET_WM_ICON", False);
   Atom cardinal             = XInternAtom(g_x11_dpy, "CARDINAL", False);
   settings_t *settings      = config_get_ptr();
   unsigned opacity          = settings->uints.video_window_opacity
      * ((unsigned)-1 / 100.0);
   bool disable_composition  = settings->bools.video_disable_composition;
   bool show_decorations     = settings->bools.video_window_show_decorations;
   bool windowed_full        = settings->bools.video_windowed_fullscreen;
   unsigned video_monitor_index = settings->uints.video_monitor_index;

   frontend_driver_install_signal_handler();

   if (!x)
      return false;

   /* A toggle of the window there is, by its window manager */
   if (g_x11_win && x11_fullscreen_in_place())
   {
      x->is_fullscreen = fullscreen;
      x->uncomposed    = x11_fullscreen_change(dims, fullscreen,
            disable_composition, video_monitor_index);
      return true;
   }

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         vi = glXGetVisualFromFBConfig(g_x11_dpy, x->fbc);
         if (!vi)
            goto error;
#endif
         break;

      case GFX_CTX_NONE:
      default:
      {
         XVisualInfo vi_template;
         /* For default case, just try to obtain a visual from template. */
         int nvisuals = 0;

         memset(&vi_template, 0, sizeof(vi_template));
         vi_template.screen = DefaultScreen(g_x11_dpy);
         vi = XGetVisualInfo(g_x11_dpy, VisualScreenMask, &vi_template, &nvisuals);
         if (!vi || nvisuals < 1)
            goto error;
      }
      break;
   }

   swa.colormap = g_x11_cmap = XCreateColormap(g_x11_dpy,
         RootWindow(g_x11_dpy, vi->screen), vi->visual, AllocNone);
   swa.event_mask = StructureNotifyMask | KeyPressMask | KeyReleaseMask |
      LeaveWindowMask | EnterWindowMask |
      ButtonReleaseMask | ButtonPressMask | FocusChangeMask;
   swa.override_redirect = False;

   x->is_fullscreen = fullscreen;

#ifdef HAVE_XF86VM
   if (fullscreen && !windowed_full)
   {
      if (x11_enter_fullscreen(g_x11_dpy, width, height))
      {
         char *wm_name        = x11_get_wm_name(g_x11_dpy);
         x->should_reset_mode = true;
         true_full            = true;

         if (wm_name)
         {
            RARCH_LOG("[GLX] Window manager is %s.\n", wm_name);
            if (compat_strcasestr(wm_name, "xfwm"))
            {
               RARCH_LOG("[GLX] Using override-redirect workaround.\n");
               swa.override_redirect = True;
            }
            free(wm_name);
         }

         if (!x11_has_net_wm_fullscreen(g_x11_dpy))
            swa.override_redirect = True;
      }
      else
         RARCH_ERR("[GLX] Entering true fullscreen failed. Will attempt windowed mode.\n");
   }
#endif

   if (video_monitor_index)
      g_x11_screen = video_monitor_index - 1;

#ifdef HAVE_XINERAMA
   if (fullscreen || g_x11_screen != 0)
   {
      unsigned new_width  = width;
      unsigned new_height = height;

      if (xinerama_get_coord(g_x11_dpy, g_x11_screen,
               &x_off, &y_off, &new_width, &new_height))
         RARCH_LOG("[GLX] Using Xinerama on screen #%u.\n", g_x11_screen);
      else
         RARCH_LOG("[GLX] Xinerama is not active on screen.\n");

      if (fullscreen)
      {
         width  = new_width;
         height = new_height;
      }
   }
#endif

   RARCH_DBG("[GLX] X = %d, Y = %d, W = %u, H = %u.\n",
         x_off, y_off, width, height);

   g_x11_win = XCreateWindow(g_x11_dpy, RootWindow(g_x11_dpy, vi->screen),
         x_off, y_off, width, height, 0,
         vi->depth, InputOutput, vi->visual,
         CWBorderPixel | CWColormap | CWEventMask | CWOverrideRedirect,
         &swa);
   XSetWindowBackground(g_x11_dpy, g_x11_win, 0);

   XChangeProperty(g_x11_dpy, g_x11_win, net_wm_icon, cardinal, 32, PropModeReplace, (const unsigned char*)x11_retroarch_icon, (int)x11_retroarch_icon_len);

   if (fullscreen && disable_composition)
   {
      uint32_t                value = 1;
      Atom net_wm_bypass_compositor = XInternAtom(g_x11_dpy, "_NET_WM_BYPASS_COMPOSITOR", False);

      RARCH_LOG("[GLX] Requesting compositor bypass.\n");
      XChangeProperty(g_x11_dpy, g_x11_win, net_wm_bypass_compositor, cardinal, 32, PropModeReplace, (const unsigned char*)&value, 1);
   }

   x->uncomposed = x11_window_uncomposed(fullscreen && disable_composition);

   if (opacity < (unsigned)-1)
   {
      Atom net_wm_opacity = XInternAtom(g_x11_dpy, "_NET_WM_WINDOW_OPACITY", False);
      XChangeProperty(g_x11_dpy, g_x11_win, net_wm_opacity, cardinal, 32, PropModeReplace, (const unsigned char*)&opacity, 1);
   }

   if (!show_decorations)
   {
      /* We could have just set _NET_WM_WINDOW_TYPE_DOCK instead,
       * but that removes the window from any taskbar/panel,
       * so we are forced to use the old motif hints method. */
      Hints hints;
      Atom property     = XInternAtom(g_x11_dpy, "_MOTIF_WM_HINTS", False);

      hints.flags       = 2;
      hints.decorations = 0;

      XChangeProperty(g_x11_dpy, g_x11_win, property, property, 32, PropModeReplace, (const unsigned char*)&hints, 5);
   }

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         x->glx_win = glXCreateWindow(g_x11_dpy, x->fbc, g_x11_win, 0);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }

   x11_set_window_attr(g_x11_dpy, g_x11_win);
   x11_update_title(NULL);

   if (fullscreen)
   {
      /* Give the window a fullscreen hint before it is shown.
       * This helps GNOME + X11 enter fullscreen properly */
      x11_set_net_wm_fullscreen_hint(g_x11_dpy, g_x11_win);
   }

   if (fullscreen)
      x11_show_mouse(data, false);

#ifdef HAVE_XF86VM
   if (true_full)
   {
      RARCH_LOG("[GLX] Using true fullscreen.\n");
      XMapRaised(g_x11_dpy, g_x11_win);
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
   }
   else
#endif
   if (fullscreen)
   {
      /* We attempted true fullscreen, but failed.
       * Attempt using windowed fullscreen. */

      XMapRaised(g_x11_dpy, g_x11_win);
      RARCH_LOG("[GLX] Using windowed fullscreen.\n");

      /* We have to move the window to the screen we want
       * to go fullscreen on first.
       * x_off and y_off usually get ignored in XCreateWindow().
       */
      x11_move_window(g_x11_dpy, g_x11_win, x_off, y_off, width, height);
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
   }
   else
   {
      XMapWindow(g_x11_dpy, g_x11_win);
      /* If we want to map the window on a different screen,
       * we'll have to do it by force.
       * Otherwise, we should try to let the window manager sort it out.
       * x_off and y_off usually get ignored in XCreateWindow(). */
      if (g_x11_screen)
         x11_move_window(g_x11_dpy, g_x11_win, x_off, y_off, width, height);
   }

   x11_event_queue_check(&event);

   if (fullscreen)
   {
      /* Ask for fullscreen again after the window is visible. Some
       * GNOME + X11 setups ignore the first request if it happens too
       * early, which causes RetroArch to only maximise the window */
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
      XFlush(g_x11_dpy);
   }

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         gfx_ctx_x_take_contexts(x);
         if (!x->ctx)
         {
            if (x->core_es || x->debug)
            {
               int attribs[16] = {0};
               int *aptr = attribs;

               if (x->core_es)
               {
                  *aptr++ = GLX_CONTEXT_MAJOR_VERSION_ARB;
                  *aptr++ = g_major;
                  *aptr++ = GLX_CONTEXT_MINOR_VERSION_ARB;
                  *aptr++ = g_minor;

                  if (x->core_es_core)
                  {
                     /* Technically, we don't have core/compat until 3.2.
                      * Version 3.1 is either compat or not depending on
                      * GL_ARB_compatibility.
                      */
                     *aptr++ = GLX_CONTEXT_PROFILE_MASK_ARB;
#ifdef HAVE_OPENGLES2
                     *aptr++ = GLX_CONTEXT_ES_PROFILE_BIT_EXT;
#else
                     *aptr++ = GLX_CONTEXT_CORE_PROFILE_BIT_ARB;
#endif
                  }
               }

               if (x->debug)
               {
                  *aptr++ = GLX_CONTEXT_FLAGS_ARB;
                  *aptr++ = GLX_CONTEXT_DEBUG_BIT_ARB;
               }

               *aptr = None;

               old_handler = XSetErrorHandler(x_log_error_handler);

               /* A core is given the highest version GL context there is: successively lower versions are tried
                * until one works, because GL has no facility for determining the highest possible supported version.
                */
               {
                  int i;
                  int (*versions)[2];
                  int gl_versions[][2]   = {{4, 6}, {4, 5}, {4, 4}, {4, 3}, {4, 2}, {4, 1}, {4, 0}, {3, 3}, {3, 2}, {3, 1}, {3, 0}};
#ifdef HAVE_OPENGLES3
                  int gles_versions[][2] = {{3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 1}, {1, 0}};
#else
                  int gles_versions[][2] = {{2, 0}, {1, 1}, {1, 0}};
#endif
                  int gl_version_rows    = ARRAY_SIZE(gl_versions);
                  int gles_version_rows  = ARRAY_SIZE(gles_versions);
                  int version_rows       = 0;

                  if (x_api == GFX_CTX_OPENGL_API)
                  {
                     versions     = gl_versions;
                     version_rows = gl_version_rows;
                  }
                  else
                  {
                     versions     = gles_versions;
                     version_rows = gles_version_rows;
                  }

                  /* Mesa/X currently crashes when an unsupported version is
                   * requested. Since Mesa always seems to return a context
                   * of the highest compatible version, we start with the
                   * requested version first.
                   * The following code can hopefully be removed in the future:
                   */
                  RARCH_LOG("[GLX] Creating context for requested version %u.%u.\n", g_major, g_minor);
                  memcpy(x->ctx_attribs, attribs, sizeof(x->ctx_attribs));
                  x->ctx_attribs_used = true;
                  x->ctx = glx_create_context_attribs(g_x11_dpy,
                        x->fbc, NULL, True, attribs);

                  if (x->ctx)
                  {
                     const char *version;

                     if (x->use_hw_ctx)
                     {
                        RARCH_LOG("[GLX] Creating shared HW context.\n");
                        x->hw_ctx = glx_create_context_attribs(g_x11_dpy,
                              x->fbc, x->ctx, True, attribs);

                        if (!x->hw_ctx)
                           RARCH_ERR("[GLX] Failed to create new shared context.\n");
                     }

                     glXMakeContextCurrent(g_x11_dpy,
                           x->glx_win, x->glx_win, x->ctx);

                     version = (const char*)glGetString(GL_VERSION);
                     if (!version || strstr(version, " Mesa ") || !x->core_es)
                     {
                        /* we are done, break switch case */
                        XSetErrorHandler(old_handler);
                        break;
                     }

                     glXMakeContextCurrent(g_x11_dpy, None, None, NULL);
                     glXDestroyContext(g_x11_dpy, x->ctx);

                     RARCH_LOG("[GLX] Not running Mesa, trying higher versions...\n");
                  }
                  else
                  {
                     RARCH_ERR("[GLX] Failed to create new context.\n");
                     goto error;
                  }
                  /* end of Mesa workaround / code to be removed */

                  /* only try higher versions when x->core_es is true */
                  if (!x->core_es)
                     version_rows = 1;

                  /* try versions from highest down to requested version */
                  for (i = 0; i < version_rows; i++)
                  {
                     if (x->core_es)
                     {
                        attribs[1] = versions[i][0];
                        attribs[3] = versions[i][1];
                        RARCH_LOG("[GLX] Creating context for version %d.%d.\n", versions[i][0], versions[i][1]);
                     }
                     else
                        RARCH_LOG("[GLX] Creating context for version %u.%u.\n", g_major, g_minor);

                     memcpy(x->ctx_attribs, attribs, sizeof(x->ctx_attribs));
                     x->ctx = glx_create_context_attribs(g_x11_dpy,
                           x->fbc, NULL, True, attribs);

                     if (x->ctx)
                     {
                        if (x->use_hw_ctx)
                        {
                           RARCH_LOG("[GLX] Creating shared HW context.\n");
                           x->hw_ctx = glx_create_context_attribs(g_x11_dpy,
                                 x->fbc, x->ctx, True, attribs);

                           if (!x->hw_ctx)
                              RARCH_ERR("[GLX] Failed to create new shared context.\n");
                        }

                        break;
                     }
                     else if (versions[i][0] == (int)g_major && versions[i][1] == (int)g_minor)
                     {
                        /* The requested version was tried and is not supported, go ahead and fail since everything else will be lower than that. */
                        break;
                     }
                  }
               }

               XSetErrorHandler(old_handler);
            }
            else
            {
               x->ctx_attribs_used = false;
               x->ctx = glXCreateNewContext(g_x11_dpy, x->fbc,
                     GLX_RGBA_TYPE, 0, True);

               if (x->use_hw_ctx)
               {
                  RARCH_LOG("[GLX] Creating shared HW context.\n");
                  x->hw_ctx = glXCreateNewContext(g_x11_dpy, x->fbc,
                        GLX_RGBA_TYPE, x->ctx, True);

                  if (!x->hw_ctx)
                     RARCH_ERR("[GLX] Failed to create new shared context.\n");
               }
            }

            if (!x->ctx)
            {
               RARCH_ERR("[GLX] Failed to create new context.\n");
               goto error;
            }
         }
         else
         {
            video_driver_cache_context_ack_set();
            RARCH_LOG("[GLX] Using cached GL context.\n");
         }

         glXMakeContextCurrent(g_x11_dpy,
               x->glx_win, x->glx_win, x->ctx);
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

   XSync(g_x11_dpy, False);

   x11_install_quit_atom();

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         glXGetConfig(g_x11_dpy, vi, GLX_DOUBLEBUFFER, &val);
         x->is_double = val;

         if (x->is_double)
         {
            const char *swap_func = NULL;

            g_pglSwapIntervalEXT = (void (*)(Display*, GLXDrawable, int))
               glXGetProcAddress((const GLubyte*)"glXSwapIntervalEXT");
            g_pglSwapIntervalSGI = (int (*)(int))
               glXGetProcAddress((const GLubyte*)"glXSwapIntervalSGI");
            g_pglSwapInterval    = (int (*)(int))
               glXGetProcAddress((const GLubyte*)"glXSwapIntervalMESA");

            if (g_pglSwapIntervalEXT)
               swap_func = "glXSwapIntervalEXT";
            else if (g_pglSwapInterval)
               swap_func = "glXSwapIntervalMESA";
            else if (g_pglSwapIntervalSGI)
               swap_func = "glXSwapIntervalSGI";

            if (!g_pglSwapInterval && !g_pglSwapIntervalEXT && !g_pglSwapIntervalSGI)
               RARCH_WARN("[GLX] Cannot find swap interval call.\n");
            else
               RARCH_LOG("[GLX] Found swap function: %s.\n", swap_func);
         }
         else
            RARCH_WARN("[GLX] Context is not double buffered.\n");
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }

   gfx_ctx_x_swap_interval(data, x->interval);

   /* This can blow up on some drivers.
    * It's not fatal, so override errors for this call. */
   old_handler = XSetErrorHandler(x_nul_handler);
   XSetInputFocus(g_x11_dpy, g_x11_win, RevertToNone, CurrentTime);
   XSync(g_x11_dpy, False);
   XSetErrorHandler(old_handler);

   XFree(vi);
   vi = NULL;

#ifdef HAVE_XF86VM
   if (!x11_input_ctx_new(true_full))
      goto error;
#else
   if (!x11_input_ctx_new(false))
      goto error;
#endif
   x11_fullscreen_window_made(VIDEO_SCALE_PACK(width, height), fullscreen,
#ifdef HAVE_XF86VM
         true_full
#else
         false
#endif
         );

   return true;

error:
   if (vi)
      XFree(vi);

   gfx_ctx_x_destroy_resources(x);

   if (x)
      free(x);
   g_x11_screen = 0;

   return false;
}

static void gfx_ctx_x_input_driver(void *data,
      const char *joypad_name)
{
   /* no input driver of this context's own: the frontend starts the
    * one that goes with an X11 window */
   input_driver_video_window(INPUT_WINDOW_X11, NULL);
}

static gfx_ctx_proc_t gfx_ctx_x_get_proc_address(const char *symbol)
{
   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         return glXGetProcAddress((const GLubyte*)symbol);
#else
         break;
#endif
      case GFX_CTX_NONE:
      default:
         break;
   }

   return NULL;
}

static enum gfx_ctx_api gfx_ctx_x_get_api(void *data)
{
   return x_api;
}

static bool gfx_ctx_x_bind_api(void *data, enum gfx_ctx_api api,
      unsigned major, unsigned minor)
{
   g_major = major;
   g_minor = minor;
   x_api   = api;

   switch (api)
   {
      case GFX_CTX_OPENGL_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         return true;
#else
         break;
#endif
      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_OPENGLES2
         {
            Display     *dpy = XOpenDisplay(NULL);
            const char *exts = glXQueryExtensionsString(dpy, DefaultScreen(dpy));
            bool ret         = string_has_token(exts, ' ',
                  "GLX_EXT_create_context_es2_profile");
            XCloseDisplay(dpy);
            if (ret && g_major < 3)
            {
               g_major = 2; /* ES 2.0. */
               g_minor = 0;
            }
            return ret;
         }
#else
         break;
#endif
      case GFX_CTX_NONE:
      default:
         break;
   }

   return false;
}

static void gfx_ctx_x_release_current(void *data)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   if (!x)
      return;
   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         if (g_x11_dpy)
            glXMakeContextCurrent(g_x11_dpy, None, None, NULL);
#endif
         break;
      default:
         break;
   }
}

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
static bool x_shared_error;

static int x_shared_error_handler(Display *dpy, XErrorEvent *event)
{
   x_shared_error = true;
   return x_log_error_handler(dpy, event);
}

/* The shared context's drawable is a pbuffer of its own on the window's
 * config: with the window's drawable bound on a second thread, Mesa's
 * DRI3 loader crashes once the window swaps. */
static bool gfx_ctx_x_shared_context_new(void *data,
      gfx_ctx_shared_context_t *out)
{
   static const int pbuffer_attribs[] = {
      GLX_PBUFFER_WIDTH, 1, GLX_PBUFFER_HEIGHT, 1, None
   };
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;
   int (*old_handler)(Display*, XErrorEvent*);
   GLXContext ctx     = NULL;
   GLXPbuffer pbuffer = None;
   int drawable_type  = 0;
   int visual         = 0;

   memset(out, 0, sizeof(*out));
   if (!x || !g_x11_dpy || !x->ctx || x_api != GFX_CTX_OPENGL_API)
      return false;
   if (     glXGetFBConfigAttrib(g_x11_dpy, x->fbc, GLX_DRAWABLE_TYPE,
               &drawable_type) != Success
         || !(drawable_type & GLX_PBUFFER_BIT)
         || glXGetFBConfigAttrib(g_x11_dpy, x->fbc, GLX_VISUAL_ID,
               &visual) != Success)
   {
      RARCH_ERR("[GLX] The window's config has no pbuffers for a shared context.\n");
      return false;
   }

   x_shared_error = false;
   old_handler    = XSetErrorHandler(x_shared_error_handler);
   if (x->ctx_attribs_used)
      ctx = glx_create_context_attribs(g_x11_dpy, x->fbc, x->ctx, True,
            x->ctx_attribs);
   else
      ctx = glXCreateNewContext(g_x11_dpy, x->fbc, GLX_RGBA_TYPE, x->ctx,
            True);
   if (ctx)
      pbuffer = glXCreatePbuffer(g_x11_dpy, x->fbc, pbuffer_attribs);
   XSync(g_x11_dpy, False);
   if (!ctx || !pbuffer || x_shared_error)
   {
      RARCH_ERR("[GLX] A shared context could not be made.\n");
      if (pbuffer)
         glXDestroyPbuffer(g_x11_dpy, pbuffer);
      if (ctx)
         glXDestroyContext(g_x11_dpy, ctx);
      XSync(g_x11_dpy, False);
      XSetErrorHandler(old_handler);
      return false;
   }
   XSetErrorHandler(old_handler);

   out->kind             = GFX_CTX_SHARED_GLX;
   out->display          = g_x11_dpy;
   out->config           = x->fbc;
   out->context          = ctx;
   out->drawable         = (unsigned long)pbuffer;
   out->visual_id        = (unsigned)visual;
   out->get_proc_address = gfx_ctx_x_get_proc_address;
   return true;
}

static bool gfx_ctx_x_shared_context_bind(gfx_ctx_shared_context_t *ctx,
      bool bind)
{
   if (ctx->kind != GFX_CTX_SHARED_GLX)
      return false;
   if (!bind)
      return glXMakeContextCurrent((Display*)ctx->display, None, None,
            NULL);
   return glXMakeContextCurrent((Display*)ctx->display,
         (GLXDrawable)ctx->drawable, (GLXDrawable)ctx->drawable,
         (GLXContext)ctx->context);
}

static void gfx_ctx_x_shared_context_free(gfx_ctx_shared_context_t *ctx)
{
   if (ctx->kind != GFX_CTX_SHARED_GLX)
      return;
   glXDestroyPbuffer((Display*)ctx->display, (GLXPbuffer)ctx->drawable);
   glXDestroyContext((Display*)ctx->display, (GLXContext)ctx->context);
   memset(ctx, 0, sizeof(*ctx));
}
#endif

static void gfx_ctx_x_bind_hw_render(void *data, bool enable)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   if (!x)
      return;

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         x->use_hw_ctx = enable;
         if (!g_x11_dpy || !x->glx_win)
            return;
         glXMakeContextCurrent(g_x11_dpy, x->glx_win,
               x->glx_win, enable ? x->hw_ctx : x->ctx);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }
}

static uint32_t gfx_ctx_x_get_flags(void *data)
{
   uint32_t      flags = 0;
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   if (x11_fullscreen_in_place())
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
         if (x->adaptive_vsync)
            BIT32_SET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC);

         if (x->core_hw_context_enable || x->core_es)
            BIT32_SET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);

         if (x->msaa_enable)
            BIT32_SET(flags, GFX_CTX_FLAGS_MULTISAMPLING);

         if (string_is_equal(video_driver_get_ident(), "gl1")) { }
         else if (string_is_equal(video_driver_get_ident(), "glcore"))
         {
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
            BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
#ifdef HAVE_GLSL
            /* GLSL and Slang presets can share the same context. */
            BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
         }
         else
         {
#ifdef HAVE_CG
            if (!(x->core_hw_context_enable || x->core_es))
               BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_CG);
#endif
#ifdef HAVE_GLSL
            BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
         }
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

   return flags;
}

static void gfx_ctx_x_set_flags(void *data, uint32_t flags)
{
   gfx_ctx_x_data_t *x = (gfx_ctx_x_data_t*)data;

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
         if (BIT32_GET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC))
               x->adaptive_vsync = true;
         if (BIT32_GET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT))
            x->core_hw_context_enable = true;
         if (BIT32_GET(flags, GFX_CTX_FLAGS_MULTISAMPLING))
            x->msaa_enable = true;
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }
}

static void gfx_ctx_x_make_current(bool release)
{
   if (!current_context_data)
      return;

   switch (x_api)
   {
      case GFX_CTX_OPENGL_API:
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         if (release)
            glXMakeContextCurrent(g_x11_dpy, None, None, NULL);
         else
            glXMakeContextCurrent(g_x11_dpy,
                  current_context_data->glx_win,
                  current_context_data->glx_win, current_context_data->ctx);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }
}

const gfx_ctx_driver_t gfx_ctx_x = {
   gfx_ctx_x_init,
   gfx_ctx_x_destroy,
   gfx_ctx_x_get_api,
   gfx_ctx_x_bind_api,
   gfx_ctx_x_swap_interval,
   gfx_ctx_x_set_video_mode,
   x11_get_video_size,
#ifdef HAVE_XF86VM
   x11_get_refresh_rate,
#else
   NULL,
#endif
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_metrics - handled by display server */
   NULL,
   x11_update_title,
   x11_check_window,
   gfx_ctx_x_set_resize,
   x11_has_focus,
   x11_suspend_screensaver,
   true, /* has_windowed */
   gfx_ctx_x_swap_buffers,
   gfx_ctx_x_input_driver,
   gfx_ctx_x_get_proc_address,
   NULL,
   NULL,
   x11_show_mouse,
   "x",
   gfx_ctx_x_get_flags,
   gfx_ctx_x_set_flags,

   gfx_ctx_x_bind_hw_render,
   NULL,
   gfx_ctx_x_make_current,
   NULL, /* create_surface */
   NULL, /* destroy_surface */
   x11_presentable,
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   gfx_ctx_x_last_present_time,
#else
   NULL,
#endif
   gfx_ctx_x_release_current,
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   gfx_ctx_x_shared_context_new,
   gfx_ctx_x_shared_context_bind,
   gfx_ctx_x_shared_context_free,
#else
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
#endif
#if defined(HAVE_VIDEO_WINDOWS) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE))
   &gfx_ctx_x_windows,
#else
   NULL, /* windows */
#endif
   gfx_ctx_x_present_immediate
};
