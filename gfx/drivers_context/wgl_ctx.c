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

#include <math.h>

/* Win32/WGL context. */

/* Necessary for mingw32 multimon defines: */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0500 /* _WIN32_WINNT_WIN2K */
#endif

#include <tchar.h>
#include <wchar.h>

#include <string.h>
#include <math.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <dynamic/dylib.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../configuration.h"
#include "../../dynamic.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"

#include "../common/win32_common.h"

#ifdef HAVE_EGL
#include "../common/egl_common.h"
#ifdef HAVE_ANGLE
#include "../common/angle_common.h"
#endif
#endif

#ifdef __WINRT__
#include <GL/gl.h>

#if !defined(_GDI32_)
#define WINGDIAPI_UWP __declspec(dllimport)
#else
#define WINGDIAPI_UWP __declspec(dllexport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Undeclared APIs exported by libgallium on UWP
 */

WINGDIAPI_UWP HGLRC WINAPI wglCreateContext(HDC);
WINGDIAPI_UWP BOOL  WINAPI wglDeleteContext(HGLRC);
WINGDIAPI_UWP BOOL  WINAPI wglMakeCurrent(HDC, HGLRC);
WINGDIAPI_UWP BOOL APIENTRY wglSwapBuffers(HDC hdc);
WINGDIAPI_UWP PROC APIENTRY wglGetProcAddress(LPCSTR lpszProc);
WINGDIAPI_UWP BOOL APIENTRY wglShareLists(
   HGLRC unnamedParam1,
   HGLRC unnamedParam2
);

#ifdef __cplusplus
}
#endif

#else

/* mingw-w64's wingdi.h declares every other wgl entry point this file
 * uses - wglCreateContext, wglMakeCurrent, wglShareLists,
 * wglGetProcAddress - but omits wglSwapBuffers. The Windows SDK does
 * declare it, so this is a duplicate of an identical declaration
 * there rather than a conflicting one. */
#ifdef __cplusplus
extern "C" {
#endif

WINGDIAPI BOOL WINAPI wglSwapBuffers(HDC);

#ifdef __cplusplus
}
#endif

#endif

#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
#include "../common/gl_common.h"
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
#ifndef WGL_CONTEXT_MAJOR_VERSION_ARB
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#endif

#ifndef WGL_CONTEXT_MINOR_VERSION_ARB
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#endif

#ifndef WGL_CONTEXT_PROFILE_MASK_ARB
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#endif

#ifndef WGL_CONTEXT_CORE_PROFILE_BIT_ARB
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001
#endif

#ifndef WGL_CONTEXT_FLAGS_ARB
#define WGL_CONTEXT_FLAGS_ARB 0x2094
#endif

#ifndef WGL_CONTEXT_DEBUG_BIT_ARB
#define WGL_CONTEXT_DEBUG_BIT_ARB 0x0001
#endif
#endif

static BOOL (APIENTRY *p_swap_interval)(int);

enum wgl_flags
{
   WGL_FLAG_USE_HW_CTX         = (1 << 0),
   WGL_FLAG_CORE_HW_CTX_ENABLE = (1 << 1),
   WGL_FLAG_ADAPTIVE_VSYNC     = (1 << 2)
};

/* TODO/FIXME - static globals */
static HGLRC win32_hrc;
static HGLRC win32_hw_hrc;
static HDC   win32_hdc;
static uint8_t wgl_flags;
#ifdef HAVE_EGL
static egl_ctx_data_t win32_egl;
#endif
/* The attributes the window's context was made with, for contexts in its
 * share group (gfx_ctx_wgl_shared_context_new); none for a legacy one */
static int              wgl_ctx_attribs[16];
static bool             wgl_ctx_attribs_used = false;
static unsigned         win32_major       = 0;
static unsigned         win32_minor       = 0;
static int              win32_interval    = 0;
enum gfx_ctx_api win32_api                = GFX_CTX_NONE;
#ifdef HAVE_DYLIB
static dylib_t          dll_handle        = NULL; /* Handle to OpenGL32.dll/libGLESv2.dll */
#endif

#ifndef __WINRT__
#include "../common/win_wgl_dxgi.h"
#endif

typedef struct gfx_ctx_cgl_data
{
   void *dxgi;
   unsigned dxgi_dims;
   bool dxgi_requested;
   bool dxgi_failed;
   bool dxgi_fp16;
   /* wglGetSwapIntervalEXT, for secondary windows */
   int (APIENTRY *window_get_interval)(void);
   /* Whether the driver keeps a swap interval per window: 0 not known
    * yet, 1 per window, 2 one for the context */
   unsigned char window_interval_mode;
   /* A secondary window's swap interval was set since the main
    * window's was last put back */
   bool window_interval;
} gfx_ctx_wgl_data_t;

/* FORWARD DECLARATIONS */
void win32_get_video_size(void *data, unsigned *dims);

static gfx_ctx_proc_t gfx_ctx_wgl_get_proc_address(const char *symbol)
{
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
   if (win32_api == GFX_CTX_OPENGL_API)
   {
      gfx_ctx_proc_t func = (gfx_ctx_proc_t)wglGetProcAddress(symbol);
      if (func)
         return func;
   }
#endif
#ifdef HAVE_DYLIB
   return (gfx_ctx_proc_t)GetProcAddress((HINSTANCE)dll_handle, symbol);
#else
   return NULL;
#endif
}

#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
static bool wgl_has_extension(const char *ext, const char *exts)
{
   size_t _len;
   if (!exts || !ext || *ext == '\0' || strchr(ext, ' '))
      return false;
   _len = strlen(ext);
   {
      const char *start;
      for (start = exts; (start = strstr(start, ext)); start += _len)
      {
         if (   (start       == exts || start[-1]   == ' ')
             && (start[_len] == ' '  || start[_len] == '\0'))
            return true;
      }
   }
   return false;
}

void create_gl_context(HWND hwnd, bool *quit)
{
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
   bool core_context                    = (win32_major * 1000 + win32_minor) >= 3001;
#ifdef GL_DEBUG
   bool debug                           = true;
#else
   bool debug                           = hwr->debug_context;
#endif
   bool cached                          = false;

#ifdef __WINRT__
   win32_hdc                            = (HDC)(hwnd);
#else
   win32_hdc                            = GetDC(hwnd);
#endif

   win32_setup_pixel_format(win32_hdc, true);

   if (win32_hrc)
   {
      cached = true;
      video_driver_cache_context_ack_set();
      RARCH_LOG("[WGL] Using cached GL context.\n");
   }
   else
   {
      win32_hrc         = wglCreateContext(win32_hdc);
      /* We'll create shared context later if not. */
      if (win32_hrc && !core_context && !debug)
      {
         win32_hw_hrc   = wglCreateContext(win32_hdc);
         if (win32_hw_hrc)
         {
            if (!wglShareLists(win32_hrc, win32_hw_hrc))
            {
               RARCH_LOG("[WGL] Failed to share contexts.\n");
               *quit    = true;
            }
         }
         else
            *quit       = true;
      }
   }

   if (win32_hrc)
   {
      if (wglMakeCurrent(win32_hdc, win32_hrc))
         g_win32_flags |= WIN32_CMN_FLAG_INITED;
      else
         *quit          = true;
   }
   else
   {
      *quit             = true;
      return;
   }

   /* A kept context holds the core's objects: it is not made again */
   if ((core_context || debug) && !cached)
   {
      unsigned i;
      int attribs[16];
      int *aptr = attribs;
      typedef HGLRC (APIENTRY *wglCreateContextAttribsProc)
         (HDC, HGLRC, const int*);
      static wglCreateContextAttribsProc pcreate_context;

      for (i = 0; i < 16; i++)
         attribs[i] = 0;

      if (core_context)
      {
         *aptr++ = WGL_CONTEXT_MAJOR_VERSION_ARB;
         *aptr++ = win32_major;
         *aptr++ = WGL_CONTEXT_MINOR_VERSION_ARB;
         *aptr++ = win32_minor;

         /* Technically, we don't have core/compat until 3.2.
          * Version 3.1 is either compat or not depending
          * on GL_ARB_compatibility.
          */
         if ((win32_major * 1000 + win32_minor) >= 3002)
         {
            *aptr++ = WGL_CONTEXT_PROFILE_MASK_ARB;
            *aptr++ = WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
         }
      }

      if (debug)
      {
         *aptr++ = WGL_CONTEXT_FLAGS_ARB;
         *aptr++ = WGL_CONTEXT_DEBUG_BIT_ARB;
      }

      *aptr = 0;

      if (!pcreate_context)
         pcreate_context = (wglCreateContextAttribsProc)
            gfx_ctx_wgl_get_proc_address("wglCreateContextAttribsARB");

      /* In order to support the core info "required_hw_api"
       * field correctly, we should try to init the highest available
       * version GL context possible. This means trying successively
       * lower versions until it works, because GL has
       * no facility for determining the highest possible
       * supported version.
       */
      if (pcreate_context)
      {
         int i;
         int gl_versions[][2] = {{4, 6}, {4, 5}, {4, 4}, {4, 3}, {4, 2}, {4, 1}, {4, 0}, {3, 3}, {3, 2}, {3, 1}, {3, 0}};
         int gl_version_rows  = ARRAY_SIZE(gl_versions);
         HGLRC context        = NULL;
         int version_rows     = gl_version_rows;
         int (*versions)[2]   = gl_versions;

         /* Only try higher versions when core_context is true */
         if (!core_context)
            version_rows = 1;

         /* Try versions from highest down to requested version */
         for (i = 0; i < version_rows; i++)
         {
            if (core_context)
            {
               attribs[1] = versions[i][0];
               attribs[3] = versions[i][1];
            }

            context = pcreate_context(win32_hdc, NULL, attribs);

            if (context)
            {
               wglMakeCurrent(NULL, NULL);
               wglDeleteContext(win32_hrc);
               win32_hrc = context;

               if (!wglMakeCurrent(win32_hdc, win32_hrc))
               {
                  *quit = true;
                  break;
               }

               if (wgl_flags & WGL_FLAG_USE_HW_CTX)
               {
                  win32_hw_hrc = pcreate_context(win32_hdc, context, attribs);

                  if (!win32_hw_hrc)
                  {
                     RARCH_ERR("[WGL] Failed to create shared context.\n");
                     *quit = true;
                     break;
                  }
               }

               for (i = 0; i < 16; i++)
                  wgl_ctx_attribs[i] = attribs[i];
               wgl_ctx_attribs_used = true;

               /* Found a suitable version that is high enough, we can stop now */
               break;
            }
            else if (
                     (versions[i][0] == (int)win32_major)
                  && (versions[i][1] == (int)win32_minor))
            {
               /* The requested version was tried and
                * is not supported, go ahead and fail
                * since everything else will be lower than that. */
               break;
            }
         }

         if (!context)
         {
            RARCH_ERR("[WGL] Failed to create core context. Falling back to legacy context.\n");
            *quit = true;
         }
      }
      else
         RARCH_ERR("[WGL] wglCreateContextAttribsARB not supported.\n");
   }

   {
      const char *(WINAPI * wglGetExtensionsStringARB) (HDC) = 0;
      const char *exts                                       = NULL;
      wglGetExtensionsStringARB                              =
	      (const char *(WINAPI *) (HDC))
	      gfx_ctx_wgl_get_proc_address("wglGetExtensionsStringARB");

      if (wglGetExtensionsStringARB)
      {
         exts = wglGetExtensionsStringARB(win32_hdc);
         RARCH_LOG("[WGL] Extensions: %s\n", exts);
         if (wgl_has_extension("WGL_EXT_swap_control_tear", exts))
         {
            RARCH_LOG("[WGL] Adaptive VSync supported.\n");
            wgl_flags |= WGL_FLAG_ADAPTIVE_VSYNC;
         }
      }
   }

   /* HDR settings availability for the GL drivers: probe whether the
    * display is in HDR mode and shape the display flags accordingly,
    * so the menu offers the HDR options exactly when they can work.
    * The trio is cleared first (it may be stale from a previous video
    * driver); the probe's underlying DXGI check re-sets it when the
    * display supports HDR. OpenGL HDR on Windows is scRGB-only (there
    * is no WGL HDR10 / metadata API), so the HDR10 support bit is
    * masked back out. On builds without a D3D driver the probe reports
    * false and the settings simply stay hidden, as before. */
   {
      video_driver_modify_disp_flags(0,
              VIDEO_FLAG_HDR_SUPPORT
            | VIDEO_FLAG_HDR10_SUPPORT
            | VIDEO_FLAG_SCRGB_SUPPORT);

      /* The probe lives in win32_common's desktop-only region; UWP
       * configurations that define HAVE_OPENGL compile this function
       * (through ANGLE) but must not reference it -- doing so was an
       * unresolved external at UWP release link. Under WinRT the trio
       * simply stays cleared here and the d3d drivers manage it. */
#if !defined(__WINRT__)
      if (win32_display_hdr_active(win32_get_window()))
      {
         video_driver_modify_disp_flags(
               VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT,
               VIDEO_FLAG_HDR10_SUPPORT);
         RARCH_LOG("[WGL] Display is in HDR mode; HDR settings available (scRGB).\n");
      }
      /* After the flags above: an Off ask's reason reads them */
      {
         unsigned made_mode = win32_backbuffer_is_scrgb() ? 2 : 0;
         unsigned asked     = video_driver_hdr_main()->mode;
         video_driver_set_hdr_main_outcome(video_hdr_outcome_table(
               made_mode, asked, 2, 2, video_hdr_outcome_why(asked
                  ? made_mode == 2
                  : (video_driver_get_disp_flags()
                     & VIDEO_FLAG_HDR_SUPPORT) != 0,
                  video_driver_hdr_display())));
      }
#endif
   }
}
#endif

#if defined(HAVE_OPENGLES) && defined(HAVE_EGL)
void create_gles_context(HWND hwnd, bool *quit)
{
   EGLint n, major, minor;
   EGLint format;
   EGLint attribs[]            = {
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
      EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
      EGL_BLUE_SIZE, 8,
      EGL_GREEN_SIZE, 8,
      EGL_RED_SIZE, 8,
      EGL_ALPHA_SIZE, 8,
      EGL_DEPTH_SIZE, 16,
      EGL_NONE
   };
   EGLint context_attributes[] = {
      EGL_CONTEXT_CLIENT_VERSION, 2,
      EGL_NONE
   };

#ifdef HAVE_ANGLE
   if (!angle_init_context(&win32_egl, EGL_DEFAULT_DISPLAY,
      &major, &minor, &n, attribs, NULL))
#else
   if (!egl_init_context(&win32_egl, EGL_NONE, EGL_DEFAULT_DISPLAY,
      &major, &minor, &n, attribs, NULL))
#endif
   {
      egl_report_error();
      goto error;
   }

   if (!egl_get_native_visual_id(&win32_egl, &format))
      goto error;

   if (!egl_create_context(&win32_egl, context_attributes))
   {
      egl_report_error();
      goto error;
   }

   if (!egl_create_surface(&win32_egl, hwnd))
      goto error;

   g_win32_flags   |= WIN32_CMN_FLAG_INITED;
   return;

error:
   *quit = true;
   return;
}
#endif

static void gfx_ctx_wgl_swap_interval(void *data, int interval)
{
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
         win32_interval = interval;
         if (!win32_hrc || !p_swap_interval)
            return;

         if (!p_swap_interval(win32_interval))
            RARCH_WARN("[WGL] wglSwapInterval(%i) failed.\n", win32_interval);
#endif
         break;

      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_EGL
         if (win32_interval != interval)
         {
            win32_interval = interval;
            egl_set_swap_interval(&win32_egl, win32_interval);
         }
#endif
         break;

      case GFX_CTX_NONE:
      default:
         win32_interval = interval;
         break;
   }
}

static void gfx_ctx_wgl_swap_buffers(void *data)
{
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#ifndef __WINRT__
         {
            gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t *)data;
            RECT rect;
            if (wgl && wgl->dxgi_requested && !wgl->dxgi_failed
                  && GetClientRect(win32_get_window(), &rect)
                  && rect.right > 0 && rect.bottom > 0
                  && !IsIconic(win32_get_window()))
            {
               unsigned dims = VIDEO_SCALE_PACK(rect.right, rect.bottom);
               bool fp16 = win32_backbuffer_is_scrgb();
               if (wgl->dxgi && (wgl->dxgi_dims != dims || wgl->dxgi_fp16 != fp16))
               {
                  if (ra_wgl_dxgi_resize((ra_wgl_dxgi_t *)wgl->dxgi,
                           rect.right, rect.bottom, fp16 ? 10 : 28,
                           fp16 ? 0x881A : 0x8058))
                  {
                     wgl->dxgi_dims = dims;
                     wgl->dxgi_fp16 = fp16;
                  }
                  else
                  {
                     ra_wgl_dxgi_destroy((ra_wgl_dxgi_t *)wgl->dxgi);
                     wgl->dxgi = NULL;
                  }
               }
               if (!wgl->dxgi)
               {
                  wgl->dxgi = ra_wgl_dxgi_create(win32_get_window(),
                        rect.right, rect.bottom, fp16 ? 10 : 28,
                        fp16 ? 0x881A : 0x8058);
                  wgl->dxgi_dims = dims;
                  wgl->dxgi_fp16 = fp16;
                  if (wgl->dxgi)
                     RARCH_LOG("[WGL] DXGI presentation active.\n");
               }
               if (wgl->dxgi && ra_wgl_dxgi_present((ra_wgl_dxgi_t *)wgl->dxgi,
                        win32_interval > 0 ? (unsigned)win32_interval : 0) != 0)
                  return;
               ra_wgl_dxgi_destroy((ra_wgl_dxgi_t *)wgl->dxgi);
               wgl->dxgi = NULL;
               wgl->dxgi_failed = true;
               RARCH_WARN("[WGL] DXGI presentation unavailable; using native presentation.\n");
            }
         }
#endif
         /* gdi32's SwapBuffers only locates and forwards to this, and
          * re-resolves it on every call. See the commit message. */
         wglSwapBuffers(win32_hdc);
         break;
      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_EGL)
         egl_swap_buffers(&win32_egl);
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
#define WGL_VIDEO_WINDOWS
/* A secondary window is drawn with the main window's context, on a DC
 * of the main window's pixel format; NULL puts the context back on the
 * main window. The extension sets the interval of the current window,
 * but not every driver keeps one per window (Mesa's keeps one per
 * context): so a secondary's is set to 0 where it reads otherwise, and
 * the main window's is put back after that. */
static bool gfx_ctx_wgl_window_bind_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_wgl_data_t *wgl     = (gfx_ctx_wgl_data_t*)data;
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;

   if (!wgl || !win32_hrc || !win32_hdc)
      return false;
   if (!window)
   {
      if (!wglMakeCurrent(win32_hdc, win32_hrc))
         return false;
      if (wgl->window_interval && p_swap_interval)
         p_swap_interval(win32_interval);
      wgl->window_interval = false;
      return true;
   }
   if (     !state || state->common.owner != data || state->common.closed
         || !state->hdc)
      return false;
   if (!wglMakeCurrent(state->hdc, win32_hrc))
   {
      /* a failed make-current leaves no context current */
      gfx_ctx_wgl_window_bind_gl(data, NULL);
      video_window_mark_closed(&state->common);
      return false;
   }
   if (!p_swap_interval)
      return true;
   /* Kept per window: set once, and the main window's is left alone */
   if (wgl->window_interval_mode == 1 && state->interval_zero)
      return true;
   /* One for the context: set each time, without asking */
   if (     wgl->window_interval_mode == 2
         || !wgl->window_get_interval
         || wgl->window_get_interval() != 0)
   {
      /* Set before, and the main window's put back since */
      if (state->interval_zero && wgl->window_get_interval)
         wgl->window_interval_mode = 2;
      p_swap_interval(0);
      wgl->window_interval = true;
   }
   else if (state->interval_zero && !wgl->window_interval_mode)
      /* Still 0 after the main window's was put back */
      wgl->window_interval_mode = 1;
   state->interval_zero = true;
   return true;
}

/* Plain SwapBuffers: the DXGI presenter is the main window's alone */
static bool gfx_ctx_wgl_window_present_gl(void *data,
      video_window_native_t *window)
{
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;
   if (     !data || !state || state->common.owner != data
         || state->common.closed || !state->hdc || !window->presentable)
      return false;
   if (!wglSwapBuffers(state->hdc))
   {
      video_window_mark_closed(&state->common);
      return false;
   }
   return true;
}

/* The window's device context let go of, for its own teardown or a
 * keep */
static bool gfx_ctx_wgl_window_unbind(void *data,
      video_window_native_t *window)
{
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;
   if (!data || !state || state->common.owner != data)
      return false;
   if (state->hdc)
   {
      if (wglGetCurrentDC() == state->hdc)
         gfx_ctx_wgl_window_bind_gl(data, NULL);
      if (!state->destroyed)
         ReleaseDC(state->hwnd, state->hdc);
      state->hdc = NULL;
   }
   return true;
}

static void gfx_ctx_wgl_window_destroy(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_wgl_window_unbind(data, window))
      win32_video_window_destroy(data, window);
}

static void gfx_ctx_wgl_window_keep(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_wgl_window_unbind(data, window))
      win32_video_window_keep(data, window);
}

/* Taken only with the pixel format this context's main window has: a
 * window's is set once */
static bool gfx_ctx_wgl_window_take(void *data, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   win32_video_window_t *state;
   int format;
   if (     !data || win32_api != GFX_CTX_OPENGL_API || !win32_hrc
         || !win32_hdc || !(format = GetPixelFormat(win32_hdc))
         || !win32_video_window_take(data, screen, window, display,
            format))
      return false;
   state = (win32_video_window_t*)window->state;
   if (!(state->hdc = GetDC(state->hwnd)))
   {
      gfx_ctx_wgl_window_destroy(data, window);
      return false;
   }
   return true;
}

static bool gfx_ctx_wgl_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   PIXELFORMATDESCRIPTOR pfd;
   win32_video_window_t *state;
   int format;
   gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t*)data;

   if (     !data || win32_api != GFX_CTX_OPENGL_API || !win32_hrc
         || !win32_hdc || !(format = GetPixelFormat(win32_hdc)))
      return false;
   if (!win32_video_window_create(data, request, window))
      return false;
   if (p_swap_interval && !wgl->window_get_interval)
      wgl->window_get_interval = (int (APIENTRY *)(void))
         gfx_ctx_wgl_get_proc_address("wglGetSwapIntervalEXT");
   state = (win32_video_window_t*)window->state;
   memset(&pfd, 0, sizeof(pfd));
   /* a window's pixel format can be set once; the descriptor is only
    * informational, as for the main window's float format */
   if ((state->hdc = GetDC(state->hwnd)))
      DescribePixelFormat(win32_hdc, format, sizeof(pfd), &pfd);
   if (!state->hdc || !SetPixelFormat(state->hdc, format, &pfd))
   {
      gfx_ctx_wgl_window_destroy(data, window);
      return false;
   }
   win32_video_window_show(window);
   return true;
}

static const gfx_ctx_window_driver_t gfx_ctx_wgl_windows = {
   gfx_ctx_wgl_window_create,
   win32_video_window_update,
   win32_video_window_poll,
   gfx_ctx_wgl_window_bind_gl,
   gfx_ctx_wgl_window_present_gl,
   gfx_ctx_wgl_window_destroy,
   gfx_ctx_wgl_window_keep,
   gfx_ctx_wgl_window_take
};
#endif

static bool gfx_ctx_wgl_set_resize(void *data, unsigned dims) { return false; }

static void gfx_ctx_wgl_destroy(void *data)
{
   HWND            window  = win32_get_window();
   gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t*)data;

#ifdef WGL_VIDEO_WINDOWS
   /* never kept with the main window */
   if (wgl)
      win32_video_windows_free(wgl, gfx_ctx_wgl_window_destroy);
#endif

   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
         video_driver_modify_disp_flags(0,
                 VIDEO_FLAG_HDR_SUPPORT
               | VIDEO_FLAG_HDR10_SUPPORT
               | VIDEO_FLAG_SCRGB_SUPPORT);
         if (win32_hrc)
         {
            uint32_t video_st_flags;
            video_driver_state_t *video_st = video_state_get_ptr();
#ifndef __WINRT__
            if (wgl && wgl->dxgi)
            {
               wglMakeCurrent(win32_hdc, win32_hrc);
               ra_wgl_dxgi_destroy((ra_wgl_dxgi_t *)wgl->dxgi);
               wgl->dxgi = NULL;
            }
#endif
            gl_finish();
            wglMakeCurrent(NULL, NULL);

            video_st_flags = (uint32_t)retro_atomic_load_relaxed_int(&video_st->flags);
            if (!(video_st_flags & VIDEO_FLAG_CACHE_CONTEXT))
            {
               if (win32_hw_hrc)
                  wglDeleteContext(win32_hw_hrc);
               wglDeleteContext(win32_hrc);
               win32_hrc    = NULL;
               win32_hw_hrc = NULL;
            }
         }
#endif
         break;

      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_EGL
         egl_destroy(&win32_egl);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }

   if (window && win32_hdc)
   {
#ifndef __WINRT__
      ReleaseDC(window, win32_hdc);
#endif
      win32_hdc = NULL;
   }

#ifndef __WINRT__
   /* Left up for the next OpenGL driver, where it can be: it is taken
    * back if the pixel format it has is still the one wanted
    * (win32_window_keep()). Desktop OpenGL only; an EGL window goes
    * as it did. */
   if (     window
         && !(   win32_api == GFX_CTX_OPENGL_API
              && win32_window_keep()))
   {
      win32_monitor_from_window();
      win32_destroy_window();
   }

#endif
   if (g_win32_flags & WIN32_CMN_FLAG_RESTORE_DESKTOP)
   {
#ifndef __WINRT__
      win32_monitor_get_info();
#endif
      g_win32_flags &= ~WIN32_CMN_FLAG_RESTORE_DESKTOP;
   }

#ifdef HAVE_DYLIB
   dylib_close(dll_handle);
#endif

   if (wgl)
      free(wgl);

   win32_major                  = 0;
   win32_minor                  = 0;
   p_swap_interval              = NULL;
   wgl_flags                   &= ~(WGL_FLAG_CORE_HW_CTX_ENABLE
                                |   WGL_FLAG_ADAPTIVE_VSYNC
                                  );
   g_win32_flags               &= ~WIN32_CMN_FLAG_INITED;
}


static void *gfx_ctx_wgl_init(void *video_driver)
{
#ifndef __WINRT__
   WNDCLASSEX wndclass     = {0};
#endif
   gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t*)calloc(1, sizeof(*wgl));
   uint8_t win32_flags     = win32_get_flags();
   settings_t *settings    = config_get_ptr();

   if (!wgl)
      return NULL;

   wgl->dxgi_requested = settings->bools.video_dxgi_present;

   if (win32_flags & WIN32_CMN_FLAG_INITED)
      gfx_ctx_wgl_destroy(NULL);

#ifdef HAVE_DYLIB
#ifdef HAVE_OPENGL
   dll_handle = dylib_load("OpenGL32.dll");
#else
   dll_handle = dylib_load("libGLESv2.dll");
#endif
#endif

#ifndef __WINRT__
   win32_window_reset();
   win32_monitor_init();


   /* one window procedure for every video and input driver; the
    * family says what creating the window sets up */
   wndclass.lpfnWndProc = win32_window_proc;
   win32_window_proc_setup(WIN32_WINDOW_WGL);
   win32_window_tag_presentation(wgl->dxgi_requested);

   if (!win32_window_init(&wndclass, true, NULL))
   {
      free(wgl);
      return NULL;
   }
#else
   bool quit = false;
   create_gl_context(uwp_get_corewindow(), &quit);
   if (quit)
   {
      RARCH_ERR("[WGL UWP] create_gl_context failed.\n");
      free(wgl);
      return NULL;
   }
#endif
   return wgl;
}

static bool gfx_ctx_wgl_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
#ifndef __WINRT__
   /* Keep the context on live transitions; let the caller recover failures. */
   if (win32_get_window())
      return win32_window_set_fullscreen_exclusive(dims, fullscreen);
#endif

   if (!win32_set_video_mode(NULL, dims, fullscreen))
   {
      RARCH_ERR("[WGL] win32_set_video_mode failed.\n");
      gfx_ctx_wgl_destroy(data);
      return false;
   }


   if (win32_api == GFX_CTX_OPENGL_API)
      p_swap_interval = (BOOL (APIENTRY *)(int))gfx_ctx_wgl_get_proc_address("wglSwapIntervalEXT");

   gfx_ctx_wgl_swap_interval(data, win32_interval);
   return true;
}

static void gfx_ctx_wgl_input_driver(void *data,
      const char *joypad_name)
{
   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);
}

static enum gfx_ctx_api gfx_ctx_wgl_get_api(void *data) { return win32_api; }

static bool gfx_ctx_wgl_bind_api(void *data,
      enum gfx_ctx_api api, unsigned major, unsigned minor)
{
   win32_major = major;
   win32_minor = minor;
   win32_api   = api;

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
   if (api == GFX_CTX_OPENGL_API)
      return true;
#endif
#if defined(HAVE_OPENGLES)
   if (api == GFX_CTX_OPENGL_ES_API)
      return true;
#endif

   return false;
}

static void gfx_ctx_wgl_release_current(void *data)
{
   (void)data;
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
         wglMakeCurrent(NULL, NULL);
#endif
         break;
      default:
         break;
   }
}

#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
/* A context in the share group of the one current on this thread - the
 * core's, or the window's - with the window's attributes, for a thread
 * of its own. It is made current on the window's device context: it
 * draws into framebuffers of its own, never into the window. */
static bool gfx_ctx_wgl_shared_context_new(void *data,
      gfx_ctx_shared_context_t *out)
{
   typedef HGLRC (APIENTRY *wglCreateContextAttribsProc)
      (HDC, HGLRC, const int*);
   HGLRC share = wglGetCurrentContext();
   HGLRC ctx   = NULL;

   memset(out, 0, sizeof(*out));
   if (win32_api != GFX_CTX_OPENGL_API || !win32_hdc || !win32_hrc)
      return false;
   if (!share)
      share = win32_hw_hrc ? win32_hw_hrc : win32_hrc;

   if (wgl_ctx_attribs_used)
   {
      wglCreateContextAttribsProc create = (wglCreateContextAttribsProc)
         gfx_ctx_wgl_get_proc_address("wglCreateContextAttribsARB");
      if (create)
         ctx = create(win32_hdc, share, wgl_ctx_attribs);
   }
   else if ((ctx = wglCreateContext(win32_hdc)) && !wglShareLists(share, ctx))
   {
      wglDeleteContext(ctx);
      ctx = NULL;
   }
   if (!ctx)
   {
      RARCH_ERR("[WGL] A shared context could not be made: 0x%08lx.\n",
            (unsigned long)GetLastError());
      return false;
   }

   out->kind             = GFX_CTX_SHARED_WGL;
   out->context          = ctx;
   out->get_proc_address = gfx_ctx_wgl_get_proc_address;
   return true;
}

static bool gfx_ctx_wgl_shared_context_bind(gfx_ctx_shared_context_t *ctx,
      bool bind)
{
   if (ctx->kind != GFX_CTX_SHARED_WGL)
      return false;
   if (!bind)
      return wglMakeCurrent(NULL, NULL) ? true : false;
   /* The window's, read now: a window made again has another one, of the
    * same pixel format */
   return wglMakeCurrent(win32_hdc, (HGLRC)ctx->context) ? true : false;
}

static void gfx_ctx_wgl_shared_context_free(gfx_ctx_shared_context_t *ctx)
{
   if (ctx->kind != GFX_CTX_SHARED_WGL)
      return;
   wglDeleteContext((HGLRC)ctx->context);
   memset(ctx, 0, sizeof(*ctx));
}
#endif

static void gfx_ctx_wgl_bind_hw_render(void *data, bool enable)
{
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
         wgl_flags |= WGL_FLAG_USE_HW_CTX;

         if (win32_hdc)
         {
            /* A failed make-current leaves the calling thread with no
             * context, and every GL call after it - the core's
             * function lookups first - fails with nothing to say why.
             * The usual cause is the context being current on another
             * thread, which the threaded wrapper's ring must never let
             * happen; if it does, this is the line that says so. */
            if (!wglMakeCurrent(win32_hdc, enable ? win32_hw_hrc : win32_hrc))
               RARCH_ERR("[WGL] wglMakeCurrent(%s context) failed: 0x%08lx.\n",
                     enable ? "core" : "driver", (unsigned long)GetLastError());
         }
#endif
         break;

      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_EGL
         egl_bind_hw_render(&win32_egl, enable);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }
}

static uint32_t gfx_ctx_wgl_get_flags(void *data)
{
   uint32_t flags = 0;

   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
         if (wgl_flags & WGL_FLAG_ADAPTIVE_VSYNC)
            BIT32_SET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC);

#ifndef __WINRT__
         if (win32_backbuffer_is_scrgb())
            BIT32_SET(flags, GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER);
         /* a borderless fullscreen toggle restyles the window; see
          * gfx_ctx_wgl_set_video_mode() */
         if (win32_fullscreen_in_place())
         {
            BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
            BIT32_SET(flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);
            BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
         }
#endif

         if (wgl_flags & WGL_FLAG_CORE_HW_CTX_ENABLE)
            BIT32_SET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);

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
            if (!(wgl_flags & WGL_FLAG_CORE_HW_CTX_ENABLE))
               BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_CG);
#endif
#ifdef HAVE_GLSL
            BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
         }

         break;

      case GFX_CTX_OPENGL_ES_API:
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
         BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
#ifdef HAVE_GLSL
            BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }

   return flags;
}

static void gfx_ctx_wgl_set_flags(void *data, uint32_t flags)
{
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         if (BIT32_GET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC))
            wgl_flags |= WGL_FLAG_ADAPTIVE_VSYNC;
         if (BIT32_GET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT))
            wgl_flags |= WGL_FLAG_CORE_HW_CTX_ENABLE;
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

}


static bool gfx_ctx_wgl_create_surface(void *data)
{
#ifdef HAVE_EGL
   return egl_create_surface(&win32_egl, win32_get_window());
#else
   return false;
#endif
}

static bool gfx_ctx_wgl_destroy_surface(void *data)
{
#ifdef HAVE_EGL
   return egl_destroy_surface(&win32_egl);
#else
   return false;
#endif
}

/* TODO: maybe create an uwp_mesa_common.c? */
#ifdef __WINRT__
static void win32_get_video_size(void* data,
   unsigned *dims)
{
   bool quit         = false;
   bool resize       = false;
   unsigned win_dims = 0;
   win32_check_window(NULL, &quit, &resize, &win_dims);
   /* Match the output res to the display resolution. */
   *dims             = VIDEO_SCALE_PACK(uwp_get_width(), uwp_get_height());
}

bool win32_suspend_screensaver(void* data, bool enable)
{
   return true;
}

HWND win32_get_window(void)
{
   return (HWND)uwp_get_corewindow();
}

/* TODO/FIXME - static globals */
uint8_t g_win32_flags = 0;

uint8_t win32_get_flags(void) { return g_win32_flags; }
/* NTD, already done by mesa */
void win32_setup_pixel_format(HDC hdc, bool supports_gl) { }
#endif

/* A minimised window has no client area to present to: SwapBuffers()
 * returns at once rather than blocking to vblank, so with vsync as the
 * only pacing the loop would spin. IsIconic() is the direct question
 * and needs no state of our own.
 *
 * Not on WinRT: IsIconic is in neither the app nor the games API
 * partition, so a UWP build fails to link it, and there is no HWND
 * there to ask about either - win32_get_window() returns NULL. A UWP
 * app's visibility arrives as CoreWindow events instead, which this
 * context does not see; always presentable, as it was before. */
static bool gfx_ctx_wgl_presentable(void *data)
{
#ifdef __WINRT__
   (void)data;
   return true;
#else
   gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t *)data;
   return !IsIconic(win32_get_window())
      && (!wgl || !wgl->dxgi || ra_wgl_dxgi_presentable((ra_wgl_dxgi_t *)wgl->dxgi));
#endif
}

/* Only presented through DXGI can it tell: a swap of its own is the
 * compositor's to show. */
static bool gfx_ctx_wgl_present_immediate(void *data)
{
#ifdef __WINRT__
   (void)data;
   return false;
#else
   gfx_ctx_wgl_data_t *wgl = (gfx_ctx_wgl_data_t *)data;
   return wgl && wgl->dxgi && win32_interval <= 0
      && ra_wgl_dxgi_immediate((ra_wgl_dxgi_t *)wgl->dxgi,
#ifdef HAVE_D3DKMT
            win32_d3dkmt_generation()
#else
            0
#endif
            );
#endif
}

/* When the last vertical blank happened, from the compositor, on the QPC
 * clock cpu_features_get_time_usec() keeps here. DWM reports it rather
 * than estimating from a scanline, and composition is on for windowed
 * and for the borderless-fullscreen path Windows gives GL, which is
 * where this is wanted. A context that bypasses the compositor gets a
 * timestamp that stops advancing; the presenter treats a report older
 * than its own clock reading as absent and paces on the clock, so no
 * check is needed here beyond what it already does. */
static retro_time_t gfx_ctx_wgl_last_present_time(void *data)
{
   (void)data;
   return win32_dwm_last_vblank_time();
}

const gfx_ctx_driver_t gfx_ctx_wgl = {
   gfx_ctx_wgl_init,
   gfx_ctx_wgl_destroy,
   gfx_ctx_wgl_get_api,
   gfx_ctx_wgl_bind_api,
   gfx_ctx_wgl_swap_interval,
   gfx_ctx_wgl_set_video_mode,
   win32_get_video_size,
   NULL, /* refresh_rate - handled by display server */
   NULL, /* video_output_size - handled by display server */
   NULL, /* get_video_output_prev - handled by display server */
   NULL, /* get_video_output_next - handled by display server */
   NULL, /* metrics - handled by display server */
   NULL,
   video_driver_update_title,
   win32_check_window,
   gfx_ctx_wgl_set_resize,
   win32_has_focus,
   win32_suspend_screensaver,
   true, /* has_windowed */
   gfx_ctx_wgl_swap_buffers,
   gfx_ctx_wgl_input_driver,
   gfx_ctx_wgl_get_proc_address,
   NULL,
   NULL,
   win32_show_cursor,
   "wgl",
   gfx_ctx_wgl_get_flags,
   gfx_ctx_wgl_set_flags,
   gfx_ctx_wgl_bind_hw_render,
   NULL,
   NULL,
   gfx_ctx_wgl_create_surface,
   gfx_ctx_wgl_destroy_surface,
   gfx_ctx_wgl_presentable,
   gfx_ctx_wgl_last_present_time,
   gfx_ctx_wgl_release_current,
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
   gfx_ctx_wgl_shared_context_new,
   gfx_ctx_wgl_shared_context_bind,
   gfx_ctx_wgl_shared_context_free,
#else
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
#endif
#ifdef WGL_VIDEO_WINDOWS
   &gfx_ctx_wgl_windows,
#else
   NULL, /* windows */
#endif
   gfx_ctx_wgl_present_immediate
};
