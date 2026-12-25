/*  RetroArch - A frontend for libretro.
 *  Copyright (c) 2011-2017 - Daniel De Matteis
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

#ifdef _MSC_VER
#pragma comment(lib, "libEGL")
#endif

#include <stdlib.h>
#include <string/stdstring.h>
#include <stdio.h>
#include <string.h>

#include "../gpu_names.h"
#include <compat/strl.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_OPENGL
#include "gl_common.h"
#endif

#include "egl_common.h"
#include "../video_driver.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif

/* TODO/FIXME - globals */
bool g_egl_inited    = false;

unsigned g_egl_major = 0;
unsigned g_egl_minor = 0;

#ifdef HAVE_DYLIB
#include <dynamic/dylib.h>

static dylib_t g_egl_gl_dll = NULL;
static EGLint g_egl_gl_dll_version = 0;
#endif

#if defined(HAVE_DYLIB) && defined(HAVE_DYNAMIC_EGL)
typedef EGLBoolean(* PFN_EGL_QUERY_SURFACE)(
      EGLDisplay dpy,
      EGLSurface surface,
      EGLint attribute,
      EGLint *value);
typedef void *(* PFN_EGL_GET_PROC_ADDRESS)(const char *procname);
typedef EGLSurface(*PFN_EGL_CREATE_WINDOW_SURFACE) (EGLDisplay dpy,
					    EGLConfig config,
					    EGLNativeWindowType win,
					    const EGLint * attrib_list);
typedef EGLContext(*PFN_EGL_CREATE_CONTEXT)(EGLDisplay dpy, EGLConfig config,
				      EGLContext share_context,
				      const EGLint * attrib_list);
typedef EGLBoolean(*PFN_EGL_GET_CONFIGS) (EGLDisplay dpy, EGLConfig * configs,
				   EGLint config_size, EGLint * num_config);
typedef EGLint(*PFN_EGL_GET_ERROR) (void);
typedef EGLDisplay(*PFN_EGL_GET_DISPLAY) (EGLNativeDisplayType display_id);
typedef EGLBoolean(*PFN_EGL_CHOOSE_CONFIG) (EGLDisplay dpy,
				     const EGLint * attrib_list,
				     EGLConfig * configs,
				     EGLint config_size, EGLint * num_config);
typedef EGLBoolean(*PFN_EGL_TERMINATE)(EGLDisplay dpy);
typedef EGLBoolean(*PFN_EGL_INITIALIZE)(EGLDisplay dpy, EGLint * major,
				   EGLint * minor);
typedef EGLBoolean(*PFN_EGL_BIND_API) (EGLenum api);
typedef EGLBoolean(*PFN_EGL_MAKE_CURRENT) (EGLDisplay dpy, EGLSurface draw,
				    EGLSurface read, EGLContext ctx);
typedef EGLBoolean(*PFN_EGL_DESTROY_SURFACE) (EGLDisplay dpy, EGLSurface surface);
typedef EGLBoolean(*PFN_EGL_DESTROY_CONTEXT) (EGLDisplay dpy, EGLContext ctx);
typedef EGLContext(*PFN_EGL_GET_CURRENT_CONTEXT) (void);
typedef const char *(*PFN_EGL_QUERY_STRING) (EGLDisplay dpy, EGLint name);
typedef EGLBoolean(*PFN_EGL_GET_CONFIG_ATTRIB) (EGLDisplay dpy,
					EGLConfig config,
					EGLint attribute, EGLint * value);
typedef EGLBoolean(*PFN_EGL_SWAP_BUFFERS) (EGLDisplay dpy, EGLSurface surface);
typedef EGLBoolean(*PFN_EGL_SWAP_INTERVAL) (EGLDisplay dpy, EGLint interval);
typedef EGLSurface(*PFN_EGL_GET_CURRENT_SURFACE) (EGLint readdraw);
typedef EGLSurface(*PFN_EGL_CREATE_PBUFFER_SURFACE) (EGLDisplay dpy,
					     EGLConfig config,
					     const EGLint * attrib_list);

static PFN_EGL_QUERY_SURFACE             _egl_query_surface;
static PFN_EGL_GET_PROC_ADDRESS          _egl_get_proc_address;
static PFN_EGL_CREATE_WINDOW_SURFACE     _egl_create_window_surface;
static PFN_EGL_CREATE_CONTEXT            _egl_create_context;
static PFN_EGL_GET_CONFIGS               _egl_get_configs;
static PFN_EGL_GET_ERROR                 _egl_get_error;
static PFN_EGL_GET_DISPLAY               _egl_get_display;
static PFN_EGL_CHOOSE_CONFIG             _egl_choose_config;
static PFN_EGL_TERMINATE                 _egl_terminate;
static PFN_EGL_INITIALIZE                _egl_initialize;
static PFN_EGL_BIND_API                  _egl_bind_api;
static PFN_EGL_MAKE_CURRENT              _egl_make_current;
static PFN_EGL_DESTROY_SURFACE           _egl_destroy_surface;
static PFN_EGL_DESTROY_CONTEXT           _egl_destroy_context;
static PFN_EGL_GET_CURRENT_CONTEXT       _egl_get_current_context;
static PFN_EGL_QUERY_STRING              _egl_query_string;
static PFN_EGL_GET_CONFIG_ATTRIB         _egl_get_config_attrib;
static PFN_EGL_SWAP_BUFFERS              _egl_swap_buffers;
static PFN_EGL_SWAP_INTERVAL             _egl_swap_interval;
static PFN_EGL_GET_CURRENT_SURFACE       _egl_get_current_surface;
static PFN_EGL_CREATE_PBUFFER_SURFACE    _egl_create_pbuffer_surface;

#else
#define _egl_query_surface(a, b, c, d) eglQuerySurface(a, b, c, d)
#define _egl_get_proc_address(a) eglGetProcAddress(a)
#define _egl_create_window_surface(a, b, c, d) eglCreateWindowSurface(a, b, c, d)
#define _egl_create_context(a, b, c, d) eglCreateContext(a, b, c, d)
#define _egl_get_configs(a, b, c, d) eglGetConfigs(a, b, c, d)
#define _egl_get_display(a) eglGetDisplay(a)
#define _egl_choose_config(a, b, c, d, e) eglChooseConfig(a, b, c, d, e)
#define _egl_make_current(a, b, c, d) eglMakeCurrent(a, b, c, d)
#define _egl_initialize(a, b, c) eglInitialize(a, b, c)
#define _egl_destroy_surface(a, b) eglDestroySurface(a, b)
#define _egl_destroy_context(a, b) eglDestroyContext(a, b)
#define _egl_get_current_context() eglGetCurrentContext()
#define _egl_get_error() eglGetError()
#define _egl_terminate(dpy) eglTerminate(dpy)
#define _egl_bind_api(a) eglBindAPI(a)
#define _egl_query_string(a, b) eglQueryString(a, b)
#define _egl_get_config_attrib(a, b, c, d) eglGetConfigAttrib(a, b, c, d)
#define _egl_swap_buffers(a, b) eglSwapBuffers(a, b)
#define _egl_swap_interval(a, b) eglSwapInterval(a, b)
#define _egl_get_current_surface(a) eglGetCurrentSurface(a)
#define _egl_create_pbuffer_surface(a, b, c) eglCreatePbufferSurface(a, b, c)
#endif

bool egl_init_dll(void)
{
#if defined(HAVE_DYLIB) && defined(HAVE_DYNAMIC_EGL)
   static dylib_t egl_dll;
   if (!egl_dll)
   {
      if ((egl_dll = dylib_load("libEGL.dll")))
      {
         /* Setup function callbacks once */
         _egl_query_surface         = (PFN_EGL_QUERY_SURFACE)dylib_proc(
               egl_dll, "eglQuerySurface");
         _egl_get_proc_address      = (PFN_EGL_GET_PROC_ADDRESS)dylib_proc(
               egl_dll, "eglGetProcAddress");
         _egl_create_window_surface = (PFN_EGL_CREATE_WINDOW_SURFACE)dylib_proc(
               egl_dll, "eglCreateWindowSurface");
         _egl_create_context        = (PFN_EGL_CREATE_CONTEXT)dylib_proc(
               egl_dll, "eglCreateContext");
         _egl_get_configs           = (PFN_EGL_GET_CONFIGS)dylib_proc(
               egl_dll, "eglGetConfigs");
         _egl_get_error             = (PFN_EGL_GET_ERROR)dylib_proc(
               egl_dll, "eglGetError");
         _egl_get_display           = (PFN_EGL_GET_DISPLAY)dylib_proc(
               egl_dll, "eglGetDisplay");
         _egl_choose_config         = (PFN_EGL_CHOOSE_CONFIG)dylib_proc(
               egl_dll, "eglChooseConfig");
         _egl_terminate             = (PFN_EGL_TERMINATE)dylib_proc(
               egl_dll, "eglTerminate");
         _egl_initialize            = (PFN_EGL_INITIALIZE)dylib_proc(
               egl_dll, "eglInitialize");
         _egl_bind_api              = (PFN_EGL_BIND_API)dylib_proc(
               egl_dll, "eglBindAPI");
         _egl_make_current          = (PFN_EGL_MAKE_CURRENT)dylib_proc(
               egl_dll, "eglMakeCurrent");
         _egl_destroy_surface       = (PFN_EGL_DESTROY_SURFACE)dylib_proc(
               egl_dll, "eglDestroySurface");
         _egl_destroy_context       = (PFN_EGL_DESTROY_CONTEXT)dylib_proc(
               egl_dll, "eglDestroyContext");
         _egl_get_current_context   = (PFN_EGL_GET_CURRENT_CONTEXT)dylib_proc(
               egl_dll, "eglGetCurrentContext");
         _egl_query_string          = (PFN_EGL_QUERY_STRING)dylib_proc(
               egl_dll, "eglQueryString");
         _egl_get_config_attrib     = (PFN_EGL_GET_CONFIG_ATTRIB)dylib_proc(
               egl_dll, "eglGetConfigAttrib");
         _egl_swap_buffers          = (PFN_EGL_SWAP_BUFFERS)dylib_proc(
               egl_dll, "eglSwapBuffers");
         _egl_swap_interval         = (PFN_EGL_SWAP_INTERVAL)dylib_proc(
               egl_dll, "eglSwapInterval");
         _egl_get_current_surface   = (PFN_EGL_GET_CURRENT_SURFACE)dylib_proc(
               egl_dll, "eglGetCurrentSurface");
         _egl_create_pbuffer_surface = (PFN_EGL_CREATE_PBUFFER_SURFACE)dylib_proc(
               egl_dll, "eglCreatePbufferSurface");
      }
   }

   if (egl_dll)
      return true;
#endif
   return false;
}

void egl_report_error(void)
{
   EGLint      err = _egl_get_error();
   const char *str = NULL;
   switch (err)
   {
      case EGL_SUCCESS:
         str = "EGL_SUCCESS";
         break;

      case EGL_BAD_ACCESS:
         str = "EGL_BAD_ACCESS";
         break;

      case EGL_BAD_ALLOC:
         str = "EGL_BAD_ALLOC";
         break;

      case EGL_BAD_ATTRIBUTE:
         str = "EGL_BAD_ATTRIBUTE";
         break;

      case EGL_BAD_CONFIG:
         str = "EGL_BAD_CONFIG";
         break;

      case EGL_BAD_CONTEXT:
         str = "EGL_BAD_CONTEXT";
         break;

      case EGL_BAD_CURRENT_SURFACE:
         str = "EGL_BAD_CURRENT_SURFACE";
         break;

      case EGL_BAD_DISPLAY:
         str = "EGL_BAD_DISPLAY";
         break;

      case EGL_BAD_MATCH:
         str = "EGL_BAD_MATCH";
         break;

      case EGL_BAD_NATIVE_PIXMAP:
         str = "EGL_BAD_NATIVE_PIXMAP";
         break;

      case EGL_BAD_NATIVE_WINDOW:
         str = "EGL_BAD_NATIVE_WINDOW";
         break;

      case EGL_BAD_PARAMETER:
         str = "EGL_BAD_PARAMETER";
         break;

      case EGL_BAD_SURFACE:
         str = "EGL_BAD_SURFACE";
         break;

      default:
         str = "Unknown";
         break;
   }

   RARCH_ERR("[EGL] #0x%x, %s.\n", (unsigned)err, str);
}

gfx_ctx_proc_t egl_get_proc_address(const char *symbol)
{
   gfx_ctx_proc_t proc = _egl_get_proc_address(symbol);
   if (proc)
      return proc;

#ifdef HAVE_DYLIB
   /* EGL versions older than 1.5 cannot get OpenGL functions that are required
    * to be implemented (i.e. functions that are not extensions), so we may also
    * need to check the OpenGL library directly for the symbol if EGL failed to
    * find it. */
   if (g_egl_gl_dll_version)
   {
      /* The library of contexts that were kept was left open for the core */
      if (g_egl_gl_dll)
         dylib_close(g_egl_gl_dll);
      if (g_egl_gl_dll_version == EGL_OPENGL_ES3_BIT_KHR)
         g_egl_gl_dll = dylib_load("libGLESv3.so");
      else if (g_egl_gl_dll_version == EGL_OPENGL_ES2_BIT)
         g_egl_gl_dll = dylib_load("libGLESv2.so");
      else if (g_egl_gl_dll_version == EGL_OPENGL_BIT)
         g_egl_gl_dll = dylib_load("libGL.so");
      g_egl_gl_dll_version = 0;
   }
   if (g_egl_gl_dll)
   {
      proc = (gfx_ctx_proc_t)dylib_proc(g_egl_gl_dll, symbol);
      if (proc)
         return proc;
   }
#endif

   return NULL;
}

void egl_terminate(EGLDisplay dpy)
{
   _egl_terminate(dpy);
}

bool egl_get_config_attrib(EGLDisplay dpy, EGLConfig config, EGLint attribute,
      EGLint *value)
{
   return _egl_get_config_attrib(dpy, config, attribute, value);
}

bool egl_initialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
   return _egl_initialize(dpy, major, minor);
}

bool egl_bind_api(EGLenum egl_api)
{
   return _egl_bind_api(egl_api);
}

void egl_destroy_gl_dll(void)
{
#ifdef HAVE_DYLIB
   if (g_egl_gl_dll)
   {
      dylib_close(g_egl_gl_dll);
      g_egl_gl_dll = NULL;
   }
   g_egl_gl_dll_version = 0;
#endif
}

/* The contexts of a video that went while the core wanted its own kept
 * (VIDEO_FLAG_CACHE_CONTEXT), for the next one, and what they were made
 * for. Their display is not terminated, which would destroy them. */
static struct
{
   EGLDisplay dpy;
   EGLContext ctx;
   EGLContext hw_ctx;
   EGLint config_id;
   EGLint ctx_attribs[32];
} egl_kept;

static EGLint egl_config_id(egl_ctx_data_t *egl)
{
   EGLint id = 0;
   _egl_get_config_attrib(egl->dpy, egl->config, EGL_CONFIG_ID, &id);
   return id;
}

static bool egl_keep_contexts(egl_ctx_data_t *egl)
{
   if (     !egl->keeps_display
         || !egl->ctx_attribs_ok
         || egl->ctx == EGL_NO_CONTEXT
         || !((uint32_t)retro_atomic_load_relaxed_int(
               &video_state_get_ptr()->flags) & VIDEO_FLAG_CACHE_CONTEXT))
      return false;
   egl_kept.dpy       = egl->dpy;
   egl_kept.ctx       = egl->ctx;
   egl_kept.hw_ctx    = egl->hw_ctx;
   egl_kept.config_id = egl_config_id(egl);
   memcpy(egl_kept.ctx_attribs, egl->ctx_attribs,
         sizeof(egl_kept.ctx_attribs));
   return true;
}

static bool egl_same_attribs(const EGLint *a, const EGLint *b)
{
   for (; *a == *b; a += 2, b += 2)
   {
      if (*a == EGL_NONE)
         return true;
      if (a[1] != b[1])
         return false;
   }
   return false;
}

static void egl_forget_kept(void)
{
   egl_kept.ctx    = EGL_NO_CONTEXT;
   egl_kept.hw_ctx = EGL_NO_CONTEXT;
   egl_kept.dpy    = EGL_NO_DISPLAY;
}

static void egl_free_kept(void)
{
   if (egl_kept.hw_ctx != EGL_NO_CONTEXT)
      _egl_destroy_context(egl_kept.dpy, egl_kept.hw_ctx);
   _egl_destroy_context(egl_kept.dpy, egl_kept.ctx);
}

void egl_release_kept(void)
{
   if (egl_kept.ctx == EGL_NO_CONTEXT)
      return;
   egl_free_kept();
   egl_terminate(egl_kept.dpy);
   egl_forget_kept();
}

/* Hands them on, or lets go of them */
static bool egl_take_contexts(egl_ctx_data_t *egl)
{
   bool same;
   if (egl_kept.ctx == EGL_NO_CONTEXT)
      return false;
   same =   egl_kept.dpy == egl->dpy
         && egl->ctx_attribs_ok
         && egl_kept.config_id == egl_config_id(egl)
         && egl_same_attribs(egl_kept.ctx_attribs, egl->ctx_attribs)
         && (egl_kept.hw_ctx != EGL_NO_CONTEXT) == egl->use_hw_ctx;
   if (same)
   {
      egl->ctx      = egl_kept.ctx;
      egl->hw_ctx   = egl_kept.hw_ctx;
      egl->ctx_kept = true;
   }
   else
   {
      egl_free_kept();
      if (egl_kept.dpy != egl->dpy)
         egl_terminate(egl_kept.dpy);
   }
   egl_forget_kept();
   return same;
}

bool egl_destroy(egl_ctx_data_t *egl)
{
   bool keep = false;
   if (egl->dpy)
   {
#if defined HAVE_OPENGL
#if !defined(RARCH_MOBILE)
      if (egl->ctx != EGL_NO_CONTEXT)
      {
         gl_flush();
         gl_finish();
      }
#endif
#endif

      _egl_make_current(egl->dpy,
            EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (!(keep = egl_keep_contexts(egl)))
      {
         if (egl->ctx != EGL_NO_CONTEXT)
            _egl_destroy_context(egl->dpy, egl->ctx);

         if (egl->hw_ctx != EGL_NO_CONTEXT)
            _egl_destroy_context(egl->dpy, egl->hw_ctx);
      }

      if (egl->hw_surf != EGL_NO_SURFACE)
         _egl_destroy_surface(egl->dpy, egl->hw_surf);

      if (egl->surf != EGL_NO_SURFACE)
         _egl_destroy_surface(egl->dpy, egl->surf);
      if (!keep)
      {
         /* It takes any that were kept on it along */
         if (egl_kept.dpy == egl->dpy)
            egl_forget_kept();
         egl_terminate(egl->dpy);
      }
   }

   /* The core has functions of it */
   if (!keep)
      egl_destroy_gl_dll();

   /* Be as careful as possible in deinit.
    * If we screw up, any TTY will not restore.
    */

   egl->ctx      = EGL_NO_CONTEXT;
   egl->hw_ctx   = EGL_NO_CONTEXT;
   egl->hw_surf  = EGL_NO_SURFACE;
   egl->surf     = EGL_NO_SURFACE;
   egl->dpy      = EGL_NO_DISPLAY;
   egl->config   = 0;
   egl->ctx_kept = false;
   g_egl_inited  = false;

   frontend_driver_destroy_signal_handler_state();
   return keep;
}

static bool egl_display_has_extension(EGLDisplay dpy, const char *ext)
{
   return string_has_token(_egl_query_string(dpy, EGL_EXTENSIONS),
         ' ', ext);
}

#ifndef __EMSCRIPTEN__
/* A 1x1 pbuffer the core's context can be made current with: on the
 * context's own config where that config has pbuffers, else on one
 * with the same buffers, which is what eglMakeCurrent asks of a
 * surface and a context. */
static EGLSurface egl_create_hw_pbuffer(egl_ctx_data_t *egl)
{
   static const EGLint keys[] = {
      EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE, EGL_ALPHA_SIZE,
      EGL_DEPTH_SIZE, EGL_STENCIL_SIZE, EGL_RENDERABLE_TYPE
   };
   static const EGLint pbuffer_attribs[] = {
      EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE
   };
   EGLConfig configs[64];
   EGLint want[7];
   EGLint attribs[17];
   EGLint surface_type = 0;
   EGLint count        = 0;
   EGLint i;
   unsigned k;

   if (     _egl_get_config_attrib(egl->dpy, egl->config,
               EGL_SURFACE_TYPE, &surface_type)
         && (surface_type & EGL_PBUFFER_BIT))
      return _egl_create_pbuffer_surface(egl->dpy, egl->config,
            pbuffer_attribs);

   for (k = 0; k < 7; k++)
   {
      want[k] = 0;
      _egl_get_config_attrib(egl->dpy, egl->config, keys[k], &want[k]);
      attribs[k * 2]     = keys[k];
      attribs[k * 2 + 1] = want[k];
   }
   attribs[14] = EGL_SURFACE_TYPE;
   attribs[15] = EGL_PBUFFER_BIT;
   attribs[16] = EGL_NONE;

   if (!_egl_choose_config(egl->dpy, attribs, configs, 64, &count))
      return EGL_NO_SURFACE;

   /* The sizes asked for are minimums; the buffers have to match. */
   for (i = 0; i < count; i++)
   {
      for (k = 0; k < 6; k++)
      {
         EGLint have = 0;
         if (     !_egl_get_config_attrib(egl->dpy, configs[i], keys[k], &have)
               || have != want[k])
            break;
      }
      if (k == 6)
         return _egl_create_pbuffer_surface(egl->dpy, configs[i],
               pbuffer_attribs);
   }
   return EGL_NO_SURFACE;
}
#endif

/* The core's context, current on a thread that does not hold the
 * window surface. No surface at all where the display allows it - a
 * hardware core renders into the framebuffer objects the driver hands
 * it - and a pbuffer of its own where it does not. */
static bool egl_bind_hw_offscreen(egl_ctx_data_t *egl, EGLContext ctx)
{
   if (     egl_display_has_extension(egl->dpy, "EGL_KHR_surfaceless_context")
         && _egl_make_current(egl->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
      return true;
#ifndef __EMSCRIPTEN__
   if (egl->hw_surf == EGL_NO_SURFACE)
      egl->hw_surf = egl_create_hw_pbuffer(egl);
   if (     egl->hw_surf != EGL_NO_SURFACE
         && _egl_make_current(egl->dpy, egl->hw_surf, egl->hw_surf, ctx))
      return true;
#endif
   return false;
}

void egl_bind_hw_render(egl_ctx_data_t *egl, bool enable)
{
   /* Whether a shared context is made is decided before the context
    * exists; a bind after that is a bind, not a change of mind. */
   if (egl->ctx == EGL_NO_CONTEXT)
      egl->use_hw_ctx  = enable;

   if (egl->dpy  == EGL_NO_DISPLAY)
      return;
   if (egl->surf == EGL_NO_SURFACE)
      return;

   /* The threaded wrapper's hardware ring takes the core's context on
    * the main thread while the driver's own holds the window surface
    * on the video thread. GLX and WGL bind one drawable on two threads;
    * EGL does not - eglMakeCurrent fails with EGL_BAD_ACCESS, the core
    * is left with no context, and its first glGetString returns NULL.
    * So a thread that does not hold the window surface gets the core's
    * context without it. */
   /* The core's context is the shared one where there is one; where the
    * platform has none (GFX_CTX_FLAGS_NO_SHARED_CONTEXT) the ring hands
    * the driver's own context to the core's thread, off the surface, and
    * takes it back for the present with the surface. */
   if (     enable
         && _egl_get_current_surface(EGL_DRAW) != egl->surf)
   {
      if (!egl_bind_hw_offscreen(egl, egl->hw_ctx != EGL_NO_CONTEXT
               ? egl->hw_ctx : egl->ctx))
      {
         RARCH_ERR("[EGL] The core's context could not be made current off the window surface.\n");
         egl_report_error();
      }
      return;
   }

   _egl_make_current(egl->dpy, egl->surf,
         egl->surf,
         (enable && egl->hw_ctx != EGL_NO_CONTEXT) ? egl->hw_ctx : egl->ctx);
}

/* True when a shared context was asked for and could not be made: the
 * driver then reports GFX_CTX_FLAGS_NO_SHARED_CONTEXT and the ring
 * hands the one context between the threads. */
bool egl_no_shared_context(const egl_ctx_data_t *egl)
{
   return egl && egl->use_hw_ctx && egl->ctx != EGL_NO_CONTEXT
      && egl->hw_ctx == EGL_NO_CONTEXT;
}

void egl_release_current(egl_ctx_data_t *egl)
{
   if (!egl || egl->dpy == EGL_NO_DISPLAY)
      return;
   _egl_make_current(egl->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

bool egl_shared_context_new(egl_ctx_data_t *egl, EGLenum api,
      gfx_ctx_shared_context_t *out)
{
   EGLContext ctx;
   EGLSurface surf = EGL_NO_SURFACE;

   memset(out, 0, sizeof(*out));
   if (     egl->dpy == EGL_NO_DISPLAY
         || egl->ctx == EGL_NO_CONTEXT
         || !egl->ctx_attribs_ok)
      return false;
   /* A context is of the thread's bound client API. */
   if (!_egl_bind_api(api))
      return false;
   if ((ctx = _egl_create_context(egl->dpy, egl->config, egl->ctx,
               egl->ctx_attribs)) == EGL_NO_CONTEXT)
   {
      RARCH_ERR("[EGL] A shared context could not be made.\n");
      egl_report_error();
      return false;
   }
   if (!egl_display_has_extension(egl->dpy, "EGL_KHR_surfaceless_context"))
   {
#ifndef __EMSCRIPTEN__
      surf = egl_create_hw_pbuffer(egl);
#endif
      if (surf == EGL_NO_SURFACE)
      {
         RARCH_ERR("[EGL] A shared context has no surface of its own.\n");
         _egl_destroy_context(egl->dpy, ctx);
         return false;
      }
   }
   out->kind             = GFX_CTX_SHARED_EGL;
   out->display          = egl->dpy;
   out->config           = egl->config;
   out->context          = ctx;
   out->surface          = surf;
   out->api              = api;
   out->get_proc_address = egl_get_proc_address;
   return true;
}

bool egl_shared_context_bind(gfx_ctx_shared_context_t *ctx, bool bind)
{
   EGLSurface surf;
   if (ctx->kind != GFX_CTX_SHARED_EGL)
      return false;
   if (!bind)
      return _egl_make_current(ctx->display, EGL_NO_SURFACE,
            EGL_NO_SURFACE, EGL_NO_CONTEXT);
   /* A new thread starts on EGL_OPENGL_ES_API. */
   if (!_egl_bind_api((EGLenum)ctx->api))
      return false;
   surf = ctx->surface ? (EGLSurface)ctx->surface : EGL_NO_SURFACE;
   return _egl_make_current(ctx->display, surf, surf,
         (EGLContext)ctx->context);
}

void egl_shared_context_free(gfx_ctx_shared_context_t *ctx)
{
   if (ctx->kind != GFX_CTX_SHARED_EGL)
      return;
   if (ctx->surface)
      _egl_destroy_surface(ctx->display, (EGLSurface)ctx->surface);
   if (ctx->context)
      _egl_destroy_context(ctx->display, (EGLContext)ctx->context);
   memset(ctx, 0, sizeof(*ctx));
}

void egl_swap_buffers(void *data)
{
   egl_ctx_data_t *egl = (egl_ctx_data_t*)data;
   if (     (egl)
         && (egl->dpy  != EGL_NO_DISPLAY)
         && (egl->surf != EGL_NO_SURFACE)
         )
      _egl_swap_buffers(egl->dpy, egl->surf);
}

void egl_set_swap_interval(egl_ctx_data_t *egl, int interval)
{
   /* Can be called before initialization.
    * Some contexts require that swap interval
    * is known at startup time.
    */
   egl->interval = interval;

   if (egl->dpy == EGL_NO_DISPLAY)
      return;
   if (!_egl_get_current_context())
      return;

   if (!_egl_swap_interval(egl->dpy, interval))
   {
      RARCH_ERR("[EGL] eglSwapInterval(%i) failed.\n", interval);
      egl_report_error();
   }
}

void egl_get_video_size(egl_ctx_data_t *egl, unsigned *dims)
{
   *dims = VIDEO_SCALE_PACK(0, 0);

   if (egl->dpy != EGL_NO_DISPLAY && egl->surf != EGL_NO_SURFACE)
   {
      EGLint gl_width, gl_height;

      _egl_query_surface(egl->dpy, egl->surf, EGL_WIDTH, &gl_width);
      _egl_query_surface(egl->dpy, egl->surf, EGL_HEIGHT, &gl_height);
      *dims = VIDEO_SCALE_PACK(gl_width, gl_height);
   }
}

#if defined(EGL_VERSION_1_5)
static bool check_egl_version(int min_major_version, int min_minor_version)
{
   const char *str = _egl_query_string(EGL_NO_DISPLAY, EGL_VERSION);

   if (str)
   {
      char *endptr;
      int major = (int)strtol(str, &endptr, 10);
      if (endptr != str && *endptr == '.')
      {
         const char *minor_str = endptr + 1;
         int minor = (int)strtol(minor_str, &endptr, 10);
         if (endptr != minor_str)
         {
            if (major >= min_major_version)
            {
               if (major > min_major_version)
                  return true;
               else if (minor >= min_minor_version)
                  return true;
            }
         }
      }
   }

   return false;
}
#endif

#if defined(EGL_EXT_platform_base)
static bool check_egl_client_extension(const char *name, size_t name_len)
{
   const char *str = _egl_query_string(EGL_NO_DISPLAY, EGL_EXTENSIONS);

   /* The EGL implementation doesn't support client extensions at all. */
   if (str)
   {
      while (*str != '\0')
      {
         /* Use strspn and strcspn to find the start position and length of each
          * token in the extension string. Using strtok could also work, but
          * that would require allocating a copy of the string. */
         size_t _len = strcspn(str, " ");
         if (_len == name_len && strncmp(str, name, name_len) == 0)
            return true;
         str       += _len;
         str       += strspn(str, " ");
      }
   }

   return false;
}
#endif

#ifndef EGL_DEVICE_EXT
#define EGL_DEVICE_EXT               0x322C
#endif
#ifndef EGL_DRM_DEVICE_FILE_EXT
#define EGL_DRM_DEVICE_FILE_EXT      0x3233
#endif
#ifndef EGL_RENDERER_EXT
#define EGL_RENDERER_EXT             0x335F
#endif

/* The EGL device the next display is made on (EGL_EXT_explicit_device),
 * or NULL for the implementation's own choice. */
static void *egl_display_device = NULL;

void egl_set_display_device(void *device)
{
   egl_display_device = device;
}

static EGLDisplay get_egl_display(EGLenum platform, void *native)
{
   if (platform != EGL_NONE)
   {
      /* If the client library supports at least EGL 1.5, then we can call
       * eglGetPlatformDisplay. Otherwise, see if eglGetPlatformDisplayEXT
       * is available. */
#if defined(EGL_VERSION_1_5)
      if (check_egl_version(1, 5))
      {
         typedef EGLDisplay (EGLAPIENTRY * pfn_eglGetPlatformDisplay)
            (EGLenum platform, void *native_display, const EGLAttrib *attrib_list);
         pfn_eglGetPlatformDisplay ptr_eglGetPlatformDisplay;

         RARCH_LOG("[EGL] Found EGL client version >= 1.5, trying eglGetPlatformDisplay.\n");
         ptr_eglGetPlatformDisplay = (pfn_eglGetPlatformDisplay)
            _egl_get_proc_address("eglGetPlatformDisplay");

         if (ptr_eglGetPlatformDisplay)
         {
            EGLDisplay dpy;
            if (     egl_display_device
                  && check_egl_client_extension("EGL_EXT_explicit_device",
                     (sizeof("EGL_EXT_explicit_device")-1)))
            {
               EGLAttrib attribs[3];
               attribs[0] = EGL_DEVICE_EXT;
               attribs[1] = (EGLAttrib)egl_display_device;
               attribs[2] = EGL_NONE;
               if ((dpy = ptr_eglGetPlatformDisplay(platform, native,
                           attribs)) != EGL_NO_DISPLAY)
                  return dpy;
               RARCH_WARN("[EGL] The chosen GPU cannot make this display; using the default.\n");
            }
            dpy = ptr_eglGetPlatformDisplay(platform, native, NULL);
            if (dpy != EGL_NO_DISPLAY)
               return dpy;
         }
      }
#endif /* defined(EGL_VERSION_1_5) */

#if defined(EGL_EXT_platform_base)
      if (check_egl_client_extension("EGL_EXT_platform_base", (sizeof("EGL_EXT_platform_base")-1)))
      {
         PFNEGLGETPLATFORMDISPLAYEXTPROC ptr_eglGetPlatformDisplayEXT;

         RARCH_LOG("[EGL] Found EGL_EXT_platform_base, trying eglGetPlatformDisplayEXT.\n");
         ptr_eglGetPlatformDisplayEXT = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
            _egl_get_proc_address("eglGetPlatformDisplayEXT");

         if (ptr_eglGetPlatformDisplayEXT)
         {
            EGLDisplay dpy = ptr_eglGetPlatformDisplayEXT(platform, native, NULL);
            if (dpy != EGL_NO_DISPLAY)
               return dpy;
         }
      }
#endif /* defined(EGL_EXT_platform_base) */
   }

   /* Either the caller didn't provide a platform type, or the EGL
    * implementation doesn't support eglGetPlatformDisplay. In this case, try
    * eglGetDisplay and hope for the best. */
   RARCH_LOG("[EGL] Falling back to eglGetDisplay.\n");
   return _egl_get_display((EGLNativeDisplayType) native);
}

bool egl_get_native_visual_id(egl_ctx_data_t *egl, EGLint *value)
{
   if (!egl_get_config_attrib(egl->dpy, egl->config,
         EGL_NATIVE_VISUAL_ID, value))
   {
      RARCH_ERR("[EGL] egl_get_native_visual_id failed.\n");
      return false;
   }

   return true;
}

bool egl_default_accept_config_cb(void *display_data, EGLDisplay dpy, EGLConfig config)
{
   /* Makes sure we have 8 bit color. */
   EGLint r, g, b;
   if (!egl_get_config_attrib(dpy, config, EGL_RED_SIZE, &r))
      return false;
   if (!egl_get_config_attrib(dpy, config, EGL_GREEN_SIZE, &g))
      return false;
   if (!egl_get_config_attrib(dpy, config, EGL_BLUE_SIZE, &b))
      return false;

   if (r != 8 || g != 8 || b != 8)
      return false;

   return true;
}

bool egl_init_context_common(
      egl_ctx_data_t *egl, EGLint *count,
      const EGLint *attrib_ptr,
      egl_accept_config_cb_t cb,
      void *display_data)
{
   EGLint i;
   EGLint matched     = 0;
   EGLConfig *configs = NULL;
   if (!egl)
      return false;

   if (!_egl_get_configs(egl->dpy, NULL, 0, count) || *count < 1)
   {
      RARCH_ERR("[EGL] No configs to choose from.\n");
      return false;
   }

   configs = (EGLConfig*)malloc(*count * sizeof(*configs));
   if (!configs)
      return false;

   if (!_egl_choose_config(egl->dpy, attrib_ptr,
            configs, *count, &matched) || !matched)
   {
      RARCH_ERR("[EGL] No EGL configs with appropriate attributes.\n");
      free(configs);
      return false;
   }

   for (i = 0; i < *count; i++)
   {
      if (!cb || cb(display_data, egl->dpy, configs[i]))
      {
         egl->config = configs[i];
         break;
      }
   }

   free(configs);

   if (i == *count)
   {
      RARCH_ERR("[EGL] No EGL config found which satisfies requirements.\n");
      return false;
   }

   egl->major = g_egl_major;
   egl->minor = g_egl_minor;

   return true;
}


bool egl_init_context(egl_ctx_data_t *egl,
      EGLenum platform,
      void *display_data,
      EGLint *major, EGLint *minor,
      EGLint *count, const EGLint *attrib_ptr,
      egl_accept_config_cb_t cb)
{
#ifdef HAVE_DYLIB
   bool gles3_attrib_found = false;
   bool gles2_attrib_found = false;
   bool gl_attrib_found = false;
#endif

   EGLDisplay dpy = get_egl_display(platform, display_data);

   if (dpy == EGL_NO_DISPLAY)
   {
      RARCH_ERR("[EGL] Couldn't get EGL display.\n");
      return false;
   }

   egl->dpy = dpy;

   if (!egl_initialize(egl->dpy, major, minor))
      return false;

   RARCH_LOG("[EGL] EGL version: %d.%d.\n", *major, *minor);

   if (!egl_init_context_common(egl, count, attrib_ptr, cb,
         display_data))
      return false;

#ifdef HAVE_DYLIB
   for (; *attrib_ptr != EGL_NONE; ++attrib_ptr)
   {
      if (*attrib_ptr == EGL_OPENGL_ES3_BIT_KHR)
         gles3_attrib_found = true;
      else if (*attrib_ptr == EGL_OPENGL_ES2_BIT)
         gles2_attrib_found = true;
      else if (*attrib_ptr == EGL_OPENGL_BIT)
         gl_attrib_found = true;
   }

   if (gles3_attrib_found)
      g_egl_gl_dll_version = EGL_OPENGL_ES3_BIT_KHR;
   else if (gles2_attrib_found)
      g_egl_gl_dll_version = EGL_OPENGL_ES2_BIT;
   else if (gl_attrib_found)
      g_egl_gl_dll_version = EGL_OPENGL_BIT;
#endif

   return true;
}

/* Kept for egl_shared_context_new, whole or not at all. */
static void egl_keep_context_attribs(egl_ctx_data_t *egl,
      const EGLint *attribs)
{
   size_t i = 0;
   egl->ctx_attribs_ok = false;
   for (; attribs && attribs[i] != EGL_NONE; i += 2)
   {
      if (i + 2 >= ARRAY_SIZE(egl->ctx_attribs))
         return;
      egl->ctx_attribs[i]     = attribs[i];
      egl->ctx_attribs[i + 1] = attribs[i + 1];
   }
   egl->ctx_attribs[i] = EGL_NONE;
   egl->ctx_attribs_ok = true;
}

static bool egl_new_contexts(egl_ctx_data_t *egl, const EGLint *egl_attribs)
{
   EGLContext ctx = _egl_create_context(egl->dpy, egl->config, EGL_NO_CONTEXT,
         egl_attribs);

   if (ctx == EGL_NO_CONTEXT)
      return false;

   egl->ctx     = ctx;
   egl->hw_ctx  = NULL;
   egl->hw_surf = EGL_NO_SURFACE;

   if (egl->use_hw_ctx)
   {
      egl->hw_ctx = _egl_create_context(egl->dpy, egl->config, egl->ctx,
            egl_attribs);
      /* Without one the driver still comes up: it reports that it
       * cannot share, and a hardware core is handed this context. */
      if (egl->hw_ctx == EGL_NO_CONTEXT)
         RARCH_WARN("[EGL] No shared context: the core will be handed the driver's.\n");
      else
         RARCH_LOG("[EGL] Created shared context: %p.\n", (void*)egl->hw_ctx);
   }

   return true;
}

bool egl_create_context(egl_ctx_data_t *egl, const EGLint *egl_attribs)
{
   egl_keep_context_attribs(egl, egl_attribs);
   if (egl_take_contexts(egl))
      return true;
   return egl_new_contexts(egl, egl_attribs);
}

#ifndef EGL_PRESENT_OPAQUE_EXT
#define EGL_PRESENT_OPAQUE_EXT 0x31DF
#endif

/* Set by a context whose config has alpha it does not mean as
 * transparency: the next window surface is presented opaque. */
static bool egl_surface_opaque = false;

void egl_set_surface_opaque(bool opaque)
{
   egl_surface_opaque = opaque;
}

/* A window surface's attributes, five of them, for the main window and
 * secondary ones alike. */
static void egl_window_attribs(egl_ctx_data_t *egl, EGLint *window_attribs)
{
   window_attribs[0] = EGL_RENDER_BUFFER;
   window_attribs[1] = EGL_BACK_BUFFER;
   window_attribs[2] = EGL_NONE;
   window_attribs[3] = EGL_NONE;
   window_attribs[4] = EGL_NONE;
   if (     egl_surface_opaque
         && egl_display_has_extension(egl->dpy, "EGL_EXT_present_opaque"))
   {
      window_attribs[2] = EGL_PRESENT_OPAQUE_EXT;
      window_attribs[3] = EGL_TRUE;
   }
}

bool egl_create_surface(egl_ctx_data_t *egl, void *native_window)
{
   bool ok;
   EGLint window_attribs[5];

   if (!egl_destroy_surface(egl))
      return false;

   egl_window_attribs(egl, window_attribs);

   egl->surf = _egl_create_window_surface(egl->dpy, egl->config, (NativeWindowType)native_window, window_attribs);

   if (egl->surf == EGL_NO_SURFACE)
      return false;

   /* Connect the context to the surface. */
   ok = _egl_make_current(egl->dpy, egl->surf, egl->surf, egl->ctx);
   if (egl->ctx_kept)
   {
      egl->ctx_kept = false;
      if (ok)
      {
         video_driver_cache_context_ack_set();
         RARCH_LOG("[EGL] Using cached GL context.\n");
      }
      else
      {
         /* The GPU lost it in between; the core is told, unacknowledged */
         if (egl->hw_ctx != EGL_NO_CONTEXT)
            _egl_destroy_context(egl->dpy, egl->hw_ctx);
         _egl_destroy_context(egl->dpy, egl->ctx);
         egl->ctx = EGL_NO_CONTEXT;
         ok = egl_new_contexts(egl, egl->ctx_attribs)
            && _egl_make_current(egl->dpy, egl->surf, egl->surf, egl->ctx);
      }
   }
   if (!ok)
   {
      _egl_destroy_surface(egl->dpy, egl->surf);
      egl->surf = EGL_NO_SURFACE;
      return false;
   }

   RARCH_LOG("[EGL] Current context: %p.\n", (void*)_egl_get_current_context());

   return true;
}

bool egl_destroy_surface(egl_ctx_data_t *egl)
{
   if (egl->surf == EGL_NO_SURFACE)
      return true;

   if (!_egl_make_current(egl->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
      return false;

   if (!_egl_destroy_surface(egl->dpy, egl->surf))
      return false;

   egl->surf = EGL_NO_SURFACE;
   return true;
}

#ifdef HAVE_VIDEO_WINDOWS
EGLSurface egl_window_surface_new(egl_ctx_data_t *egl, void *native_window)
{
   EGLint window_attribs[5];
   if (egl->dpy == EGL_NO_DISPLAY || egl->ctx == EGL_NO_CONTEXT)
      return EGL_NO_SURFACE;
   egl_window_attribs(egl, window_attribs);
   return _egl_create_window_surface(egl->dpy, egl->config,
         (NativeWindowType)native_window, window_attribs);
}

bool egl_window_surface_bind(egl_ctx_data_t *egl, EGLSurface surf,
      bool interval)
{
   EGLSurface target = surf != EGL_NO_SURFACE ? surf : egl->surf;
   if (     egl->dpy == EGL_NO_DISPLAY
         || egl->ctx == EGL_NO_CONTEXT
         || target   == EGL_NO_SURFACE
         || !_egl_make_current(egl->dpy, target, target, egl->ctx))
      return false;
   /* The interval is the current draw surface's own */
   if (interval && surf != EGL_NO_SURFACE)
      _egl_swap_interval(egl->dpy, 0);
   return true;
}

bool egl_window_surface_swap(egl_ctx_data_t *egl, EGLSurface surf)
{
   return _egl_swap_buffers(egl->dpy, surf) == EGL_TRUE;
}

void egl_window_surface_free(egl_ctx_data_t *egl, EGLSurface surf)
{
   if (_egl_get_current_surface(EGL_DRAW) == surf)
      egl_window_surface_bind(egl, EGL_NO_SURFACE, false);
   _egl_destroy_surface(egl->dpy, surf);
}
#endif

#ifndef EGL_COLOR_COMPONENT_TYPE_EXT
#define EGL_COLOR_COMPONENT_TYPE_EXT       0x3339
#endif
#ifndef EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT
#define EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT 0x333B
#endif

bool egl_choose_scrgb_config(egl_ctx_data_t *egl, bool apply)
{
   static const EGLint attribs[] = {
      EGL_SURFACE_TYPE,             EGL_WINDOW_BIT,
      EGL_RENDERABLE_TYPE,          EGL_OPENGL_BIT,
      EGL_COLOR_COMPONENT_TYPE_EXT, EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT,
      EGL_RED_SIZE,                 16,
      EGL_GREEN_SIZE,               16,
      EGL_BLUE_SIZE,                16,
      EGL_ALPHA_SIZE,               16,
      EGL_NONE
   };
   EGLConfig config;
   EGLint n         = 0;
   const char *exts = NULL;

   if (!egl || !egl->dpy)
      return false;
   exts = _egl_query_string(egl->dpy, EGL_EXTENSIONS);
   /* An RGBA16F surface carries alpha a compositor blends by; without a
    * way to present it opaque, what the frame leaves undrawn shows
    * whatever is behind the window. */
   if (     !exts
         || !string_has_token(exts, ' ', "EGL_EXT_pixel_format_float")
         || !string_has_token(exts, ' ', "EGL_EXT_present_opaque"))
      return false;
   if (     !_egl_choose_config(egl->dpy, attribs, &config, 1, &n)
         || n < 1)
      return false;
   if (apply)
      egl->config = config;
   return true;
}

/* EGL devices, as the GL GPU index lists them: index 0 is the
 * implementation's own choice, the rest the hardware devices
 * EGL_EXT_device_enumeration reports - under glvnd, every vendor's. */
#define EGL_GPU_MAX 16
static void    *egl_gpu_devices[EGL_GPU_MAX];
static char     egl_gpu_files[EGL_GPU_MAX][64];
static unsigned egl_gpu_count;

struct gfx_gpu_names *egl_gpu_list_new(void)
{
#if defined(EGL_VERSION_1_5)
   typedef EGLBoolean (EGLAPIENTRY *pfn_query_devices)(EGLint max,
         void **devices, EGLint *num);
   typedef const char *(EGLAPIENTRY *pfn_query_device_string)(
         void *device, EGLint name);
   void *found[EGL_GPU_MAX];

   EGLint i, n                  = 0;
   struct gfx_gpu_names *list     = NULL;
   pfn_query_devices query      = NULL;
   pfn_query_device_string qstr = NULL;

   egl_gpu_count = 0;

   if (     !check_egl_client_extension("EGL_EXT_device_enumeration",
               (sizeof("EGL_EXT_device_enumeration")-1))
         || !check_egl_client_extension("EGL_EXT_explicit_device",
               (sizeof("EGL_EXT_explicit_device")-1)))
      return NULL;
   query = (pfn_query_devices)_egl_get_proc_address("eglQueryDevicesEXT");
   qstr  = (pfn_query_device_string)_egl_get_proc_address(
         "eglQueryDeviceStringEXT");
   if (     !query || !qstr
         || !query(EGL_GPU_MAX, found, &n) || n <= 0
         || !(list = gfx_gpu_names_new()))
      return NULL;

   egl_gpu_devices[0]  = NULL;
   egl_gpu_files[0][0] = '\0';
   egl_gpu_count       = 1;
   gfx_gpu_names_append(&list, "System default");

   for (i = 0; i < n && egl_gpu_count < EGL_GPU_MAX; i++)
   {
      char label[256];
      const char *exts = qstr(found[i], EGL_EXTENSIONS);
      const char *file = NULL;

      /* A software rasteriser is not a GPU to choose */
      if (string_has_token(exts, ' ', "EGL_MESA_device_software"))
         continue;

      label[0] = '\0';
      if (string_has_token(exts, ' ', "EGL_EXT_device_query_name"))
      {
         const char *vendor   = qstr(found[i], EGL_VENDOR);
         const char *renderer = qstr(found[i], EGL_RENDERER_EXT);
         /* NVIDIA's renderer string already starts with the vendor */
         if (     vendor && renderer
               && !strncmp(renderer, vendor, strlen(vendor)))
            vendor = NULL;
         snprintf(label, sizeof(label), "%s%s%s",
               vendor   ? vendor   : "",
               vendor && renderer ? " " : "",
               renderer ? renderer : "");
      }
      if (string_has_token(exts, ' ', "EGL_EXT_device_drm"))
         file = qstr(found[i], EGL_DRM_DEVICE_FILE_EXT);
      if (file)
      {
         size_t _len = strlen(label);
         snprintf(label + _len, sizeof(label) - _len, "%s(%s)",
               _len ? " " : "", file);
      }
      if (!label[0])
         snprintf(label, sizeof(label), "EGL device %d", (int)i);

      if (file)
         strlcpy(egl_gpu_files[egl_gpu_count], file,
               sizeof(egl_gpu_files[egl_gpu_count]));
      else
         egl_gpu_files[egl_gpu_count][0] = '\0';
      egl_gpu_devices[egl_gpu_count++] = found[i];
      gfx_gpu_names_append(&list, label);
   }
   return list;
#else
   return NULL;
#endif
}

void *egl_gpu_device_at(int index)
{
   if (index <= 0 || (unsigned)index >= egl_gpu_count)
      return NULL;
   return egl_gpu_devices[index];
}

const char *egl_gpu_device_file(int index)
{
   if (     index <= 0 || (unsigned)index >= egl_gpu_count
         || !egl_gpu_files[index][0])
      return NULL;
   return egl_gpu_files[index];
}
