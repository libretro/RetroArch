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

#include <unistd.h>

#ifdef HAVE_WAYLAND_BACKPORT
#include "../../gfx/common/wayland_common_backport.h"
#endif

#include <wayland-client.h>
#include <wayland-cursor.h>

#include <string/stdstring.h>
#include "../gpu_names.h"

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../common/wayland_common.h"
#include "../common/wayland_resize.h"
#include "../gfx/video_driver.h"
#include "../../frontend/frontend_driver.h"
#include "../../input/common/wayland_common.h"
#include "../../input/input_driver.h"
#include "../../input/input_keymaps.h"
#include "../../verbosity.h"

#ifdef HAVE_EGL
#include <wayland-egl.h>
#include "../common/egl_common.h"
#endif

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif

#ifndef EGL_PLATFORM_WAYLAND_KHR
#define EGL_PLATFORM_WAYLAND_KHR 0x31D8
#endif

#ifdef WEBOS
extern void gfx_ctx_wl_get_video_size_webos(void*, unsigned*);
extern void gfx_ctx_wl_update_title_webos(void*);
extern bool gfx_ctx_wl_init_webos(driver_configure_handler_t, gfx_ctx_wayland_data_t**);
extern bool gfx_ctx_wl_set_video_mode_common_size_webos(gfx_ctx_wayland_data_t*, unsigned, unsigned, bool);
extern bool gfx_ctx_wl_set_video_mode_common_fullscreen_webos(gfx_ctx_wayland_data_t*, bool);
extern bool gfx_ctx_wl_suppress_screensaver_webos(void*, bool);
extern void gfx_ctx_wl_check_window_webos(gfx_ctx_wayland_data_t*, void (*)(void*, unsigned*), bool*, bool*, unsigned*);

#define gfx_ctx_wl_get_video_size_common gfx_ctx_wl_get_video_size_webos
#define gfx_ctx_wl_update_title_common gfx_ctx_wl_update_title_webos
#define gfx_ctx_wl_init_common gfx_ctx_wl_init_webos
#define gfx_ctx_wl_set_video_mode_common_size gfx_ctx_wl_set_video_mode_common_size_webos
#define gfx_ctx_wl_set_video_mode_common_fullscreen gfx_ctx_wl_set_video_mode_common_fullscreen_webos
#define gfx_ctx_wl_suppress_screensaver gfx_ctx_wl_suppress_screensaver_webos
#define gfx_ctx_wl_check_window_common gfx_ctx_wl_check_window_webos
#endif

static enum gfx_ctx_api wl_api   = GFX_CTX_NONE;

#ifdef HAVE_EGL
/* Invoked from the common shell-surface configure handlers after the
 * shared configure processing; resizes (or lazily creates) the
 * wl_egl_window to the new buffer dimensions. */
static void gfx_ctx_wl_egl_configure(gfx_ctx_wayland_data_t *wl)
{
   if (wl->win)
      wl_egl_window_resize(wl->win,
            VIDEO_SCALE_W(wl->buffer_dims),
            VIDEO_SCALE_H(wl->buffer_dims),
            0, 0);
   else
      wl->win = wl_egl_window_create(wl->surface,
            VIDEO_SCALE_W(wl->buffer_dims),
            VIDEO_SCALE_H(wl->buffer_dims));
}
#endif

static void gfx_ctx_wl_destroy_resources(gfx_ctx_wayland_data_t *wl)
{
   if (!wl)
      return;

   /* The GPU list goes with the context, on every path out of it */
   if (wl->gl_gpu_list)
   {
      video_driver_set_gpu_api_devices(wl_api, NULL);
      free(wl->gl_gpu_list);
      wl->gl_gpu_list = NULL;
   }

#ifdef HAVE_EGL
   egl_destroy(&wl->egl);

   if (wl->win)
      wl_egl_window_destroy(wl->win);
   wl->win          = NULL;
#endif
}

static void gfx_ctx_wl_check_window(void *data, bool *quit,
      bool *resize, unsigned *dims)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   gfx_ctx_wl_check_window_common(wl, gfx_ctx_wl_get_video_size_common,
         quit, resize, dims);
}

static bool gfx_ctx_wl_set_resize(void *data, unsigned dims)
{
   gfx_ctx_wayland_data_t *wl    = (gfx_ctx_wayland_data_t*)data;
   wl->last_buffer_scale         = wl->buffer_scale;
   wl->last_fractional_scale_num = wl->fractional_scale_num;
   wl_surface_resized(wl->surface, wl->fractional_scale != NULL,
         wl->buffer_scale, &wl->ignore_configuration);
#ifdef HAVE_EGL
   wl_egl_window_resize(wl->win, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 0, 0);
#endif

   return true;
}

#ifdef HAVE_EGL
#define WL_EGL_ATTRIBS_BASE \
   EGL_SURFACE_TYPE,    EGL_WINDOW_BIT, \
   EGL_RED_SIZE,        1, \
   EGL_GREEN_SIZE,      1, \
   EGL_BLUE_SIZE,       1, \
   EGL_ALPHA_SIZE,      0, \
   EGL_DEPTH_SIZE,      0

static bool gfx_ctx_wl_egl_init_context(gfx_ctx_wayland_data_t *wl)
{
   static const EGLint egl_attribs_gl[] = {
      WL_EGL_ATTRIBS_BASE,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
      EGL_NONE,
   };

#ifdef HAVE_OPENGLES
#if defined(HAVE_OPENGLES2) || defined(HAVE_OPENGLES3)
   static const EGLint egl_attribs_gles[] = {
      WL_EGL_ATTRIBS_BASE,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
      EGL_NONE,
   };
#endif

#ifdef HAVE_OPENGLES3
#ifdef EGL_KHR_create_context
   static const EGLint egl_attribs_gles3[] = {
      WL_EGL_ATTRIBS_BASE,
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
      EGL_NONE,
   };
#endif
#endif

#endif

   static const EGLint egl_attribs_vg[] = {
      WL_EGL_ATTRIBS_BASE,
      EGL_RENDERABLE_TYPE, EGL_OPENVG_BIT,
      EGL_NONE,
   };

   EGLint n;
   EGLint major = 0, minor    = 0;
   const EGLint *attrib_ptr   = NULL;

   /* Kept with the window (gfx_ctx_wl_free_common), and where that is
    * not, the contexts on it are let go of first (gfx_ctx_wl_destroy) */
   wl->egl.keeps_display      = true;

   switch (wl_api)
   {
      case GFX_CTX_OPENGL_API:
#ifdef HAVE_OPENGL
         attrib_ptr = egl_attribs_gl;
#endif
         break;
      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_OPENGLES
#ifdef HAVE_OPENGLES3
#ifdef EGL_KHR_create_context
         if (g_egl_major >= 3)
            attrib_ptr = egl_attribs_gles3;
         else
#endif
#endif
#if defined(HAVE_OPENGLES2) || defined(HAVE_OPENGLES3)
            attrib_ptr = egl_attribs_gles;
#endif
#endif
         break;
      case GFX_CTX_OPENVG_API:
#ifdef HAVE_VG
         attrib_ptr = egl_attribs_vg;
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

   /* The GPU: the GL GPU index picks one of EGL's devices, 0 leaving
    * it to the implementation as before; a device that cannot drive
    * this display gives way to the default. */
   {
      bool ok              = false;
      void *device         = NULL;
      settings_t *settings = config_get_ptr();
      if (wl->gl_gpu_list)
         free(wl->gl_gpu_list);
      wl->gl_gpu_list = egl_gpu_list_new();
      /* The device the index was chosen as, wherever the list now
       * puts it */
      if (wl->gl_gpu_list && settings)
         settings->ints.gl_gpu_index = video_driver_gpu_index_resolve(
               wl_api, settings->ints.gl_gpu_index, wl->gl_gpu_list);
      if (wl->gl_gpu_list && settings && settings->ints.gl_gpu_index > 0)
      {
         if ((device = egl_gpu_device_at(settings->ints.gl_gpu_index)))
            RARCH_LOG("[Wayland] Using GPU #%d: \"%s\".\n",
                  settings->ints.gl_gpu_index,
                  gfx_gpu_name_at(wl->gl_gpu_list, settings->ints.gl_gpu_index));
         else
            RARCH_WARN("[Wayland] GPU #%d not found; using the default.\n",
                  settings->ints.gl_gpu_index);
      }
      egl_set_display_device(device);
      ok = egl_init_context(&wl->egl,
            EGL_PLATFORM_WAYLAND_KHR,
            (EGLNativeDisplayType)wl->input.dpy,
            &major, &minor, &n, attrib_ptr,
            egl_default_accept_config_cb);
      if (!ok && device)
      {
         RARCH_WARN("[Wayland] The chosen GPU cannot drive this display; using the default.\n");
         egl_set_display_device(NULL);
         ok = egl_init_context(&wl->egl,
               EGL_PLATFORM_WAYLAND_KHR,
               (EGLNativeDisplayType)wl->input.dpy,
               &major, &minor, &n, attrib_ptr,
               egl_default_accept_config_cb);
      }
      egl_set_display_device(NULL);
      if (!ok)
      {
         egl_report_error();
         return false;
      }
      if (wl->gl_gpu_list)
         video_driver_set_gpu_api_devices(wl_api, wl->gl_gpu_list);
   }
   if (n == 0 || !wl->egl.config)
      return false;

   /* HDR: an FP16 framebuffer the compositor is told is scRGB, as
    * OpenGL HDR is on Windows, and only where all of it is there. */
   if (     wl_api == GFX_CTX_OPENGL_API
         && (wl_color_scrgb_supported(&wl->color)
             || wl_color_parametric_supported(&wl->color)))
   {
      unsigned hdr_mode = video_driver_hdr_main()->mode;
      if (hdr_mode > 0)
      {
         if (egl_choose_scrgb_config(&wl->egl, true))
         {
            wl->color.flags |= WL_COLOR_FP16;
            RARCH_LOG("[Wayland] Using FP16 scRGB framebuffer for HDR.\n");
            if (hdr_mode == 1)
               RARCH_LOG("[Wayland] OpenGL HDR output is scRGB-only; HDR10 setting maps to scRGB.\n");
         }
         else
            RARCH_LOG("[Wayland] HDR requested but EGL has no FP16 window config; using SDR.\n");
      }
   }
   return true;
}
#endif

static void *gfx_ctx_wl_init(void *data)
{
   int i;
   gfx_ctx_wayland_data_t *wl = NULL;
   if (!gfx_ctx_wl_init_common(
#ifdef HAVE_EGL
         gfx_ctx_wl_egl_configure,
#else
         NULL,
#endif
         &wl))
      goto error;
   wl->max_swapchain_images = config_get_ptr()->uints.video_max_swapchain_images;
   wl->skip_late_frames     = config_get_ptr()->bools.video_skip_late_frames;
#ifdef HAVE_EGL
   if (!gfx_ctx_wl_egl_init_context(wl))
      goto error;

   /* The HDR settings are offered where they can work: the compositor
    * takes scRGB and EGL has an FP16 config for it. GL HDR is scRGB
    * only, so HDR10 support stays clear. */
   video_driver_modify_disp_flags(0,
           VIDEO_FLAG_HDR_SUPPORT
         | VIDEO_FLAG_HDR10_SUPPORT
         | VIDEO_FLAG_SCRGB_SUPPORT);
   if (     wl_api == GFX_CTX_OPENGL_API
         && (wl_color_scrgb_supported(&wl->color)
             || wl_color_parametric_supported(&wl->color))
         && egl_choose_scrgb_config(&wl->egl, false))
   {
      video_driver_modify_disp_flags(
            VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT,
            VIDEO_FLAG_HDR10_SUPPORT);
      RARCH_LOG("[Wayland] Compositor takes scRGB; HDR settings available.\n");
   }

   if (wl->color.flags & WL_COLOR_FP16)
   {
      /* An FP16 config has alpha, which the compositor would honour */
      struct wl_region *opaque = wl_compositor_create_region(wl->compositor);
      if (opaque)
      {
         wl_region_add(opaque, 0, 0, 0x7FFFFFFF, 0x7FFFFFFF);
         wl_surface_set_opaque_region(wl->surface, opaque);
         wl_region_destroy(opaque);
      }
      {
         settings_t *settings = config_get_ptr();
         bool tagged          = false;
         bool send_luminances = settings && settings->bools.video_hdr_send_luminance;
         bool named_scrgb     = wl_color_scrgb_supported(&wl->color);
         if ((send_luminances || !named_scrgb)
               && wl_color_parametric_supported(&wl->color))
         {
            /* With frame metadata disabled, describe the fixed scRGB
             * scale with reference white at 80 nits. */
            tagged = wl_color_attach_luminances(&wl->color, wl->surface,
                  send_luminances ? video_driver_hdr_main()->paper_white_nits : 80.0f,
                  send_luminances ? video_driver_get_hdr_max_nits() : 0.0f);
         }
         if (!tagged && named_scrgb)
            tagged = wl_color_attach_scrgb(&wl->color, wl->surface);
         if (!tagged)
            RARCH_WARN("[Wayland] Could not tag the surface for HDR output.\n");
      }
   }
#endif
   if (wl->tearing_control_manager)
   {
      settings_t *settings = config_get_ptr();
      bool video_vsync     = settings->bools.video_vsync;
      wl->tearing_control  = wp_tearing_control_manager_v1_get_tearing_control(
         wl->tearing_control_manager, wl->surface);
      wp_tearing_control_v1_set_presentation_hint(wl->tearing_control,
                                                  video_vsync
                                                  ? WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC
                                                  : WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
   }
   return wl;
error:
   gfx_ctx_wl_destroy_resources(wl);
   gfx_ctx_wl_free_common(wl, false);
   return NULL;
}

#ifdef HAVE_EGL
static EGLint *egl_fill_attribs(gfx_ctx_wayland_data_t *wl, EGLint *attr)
{
   switch (wl_api)
   {
#ifdef EGL_KHR_create_context
      case GFX_CTX_OPENGL_API:
      {
         bool debug       = false;
#ifdef HAVE_OPENGL
         unsigned version = wl->egl.major * 1000 + wl->egl.minor;
         bool core        = version >= 3001;
#ifndef GL_DEBUG
         struct retro_hw_render_callback *hwr =
            video_driver_get_hw_context();
#endif

#ifdef GL_DEBUG
         debug            = true;
#else
         debug            = hwr->debug_context;
#endif

         if (core)
         {
            *attr++ = EGL_CONTEXT_MAJOR_VERSION_KHR;
            *attr++ = wl->egl.major;
            *attr++ = EGL_CONTEXT_MINOR_VERSION_KHR;
            *attr++ = wl->egl.minor;
            /* Technically, we don't have core/compat until 3.2
             * Version 3.1 is either compat or not depending
             * on GL_ARB_compatibility. */
            if (version >= 3002)
            {
               *attr++ = EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR;
               *attr++ = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR;
            }
         }

         if (debug)
         {
            *attr++ = EGL_CONTEXT_FLAGS_KHR;
            *attr++ = EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR;
         }
#endif

         break;
      }
#endif

      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_OPENGLES
         *attr++    = EGL_CONTEXT_CLIENT_VERSION;
         /* Same as EGL_CONTEXT_MAJOR_VERSION */
         *attr++    = wl->egl.major ? (EGLint)wl->egl.major : 2;
#ifdef EGL_KHR_create_context
         if (wl->egl.minor > 0)
         {
            *attr++ = EGL_CONTEXT_MINOR_VERSION_KHR;
            *attr++ = wl->egl.minor;
         }
#endif
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }

   *attr = EGL_NONE;
   return attr;
}
#endif

#if defined(HAVE_EGL) && defined(HAVE_VIDEO_WINDOWS) && !defined(WEBOS)
/* A secondary window is drawn with the main window's context, on a
 * surface of the same config; NULL puts the context back on the main
 * window. */
static bool gfx_ctx_wl_window_bind_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl_video_window_t *state   = window
      ? (wl_video_window_t*)window->state : NULL;

   if (!wl)
      return false;
   if (!window)
      return egl_window_surface_bind(&wl->egl, EGL_NO_SURFACE, false);
   if (     !state || state->common.owner != wl || state->common.closed
         || !state->drawable)
      return false;
   /* Before the frame is drawn, so it is drawn at the new size */
   if (state->win_dims != window->dims)
   {
      wl_egl_window_resize((struct wl_egl_window*)state->win,
            VIDEO_SCALE_W(window->dims), VIDEO_SCALE_H(window->dims), 0, 0);
      state->win_dims = window->dims;
   }
   if (!egl_window_surface_bind(&wl->egl, (EGLSurface)state->drawable,
            !state->interval_set))
   {
      /* A surface that cannot be drawn to fails the window, and the
       * main window's is current again */
      gfx_ctx_wl_window_bind_gl(data, NULL);
      video_window_mark_closed(&state->common);
      return false;
   }
   state->interval_set = true;
   return true;
}

static bool gfx_ctx_wl_window_present_gl(void *data,
      video_window_native_t *window)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl_video_window_t *state   = window
      ? (wl_video_window_t*)window->state : NULL;
   /* Nothing goes on the surface before the compositor configured it */
   if (     !wl || !state || state->common.owner != wl
         || state->common.closed || !state->drawable || !window->presentable)
      return false;
   if (egl_window_surface_swap(&wl->egl, (EGLSurface)state->drawable))
      return true;
   video_window_mark_closed(&state->common);
   return false;
}

/* The window's EGL surface and native window gone, for its own
 * teardown or a keep */
static bool gfx_ctx_wl_window_unbind(void *data,
      video_window_native_t *window)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl_video_window_t *state   = window
      ? (wl_video_window_t*)window->state : NULL;
   if (!wl || !state || state->common.owner != wl)
      return false;
   if (state->drawable)
      egl_window_surface_free(&wl->egl, (EGLSurface)state->drawable);
   if (state->win)
      wl_egl_window_destroy((struct wl_egl_window*)state->win);
   state->drawable     = NULL;
   state->win          = NULL;
   state->interval_set = false;
   return true;
}

static void gfx_ctx_wl_window_destroy(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_wl_window_unbind(data, window))
      wl_video_window_destroy(data, window);
}

static void gfx_ctx_wl_window_keep(void *data,
      video_window_native_t *window)
{
   if (gfx_ctx_wl_window_unbind(data, window))
      wl_video_window_keep(data, window);
}

/* EGL's surface and native window on the window, at its size */
static bool gfx_ctx_wl_window_surface(gfx_ctx_wayland_data_t *wl,
      video_window_native_t *window)
{
   EGLSurface surface;
   wl_video_window_t *state = (wl_video_window_t*)window->state;
   state->win      = wl_egl_window_create(state->surface,
         VIDEO_SCALE_W(window->dims), VIDEO_SCALE_H(window->dims));
   state->win_dims = window->dims;
   if (     !state->win
         || (surface = egl_window_surface_new(&wl->egl, state->win))
            == EGL_NO_SURFACE)
   {
      gfx_ctx_wl_window_destroy(wl, window);
      return false;
   }
   state->drawable = surface;
   return true;
}

static bool gfx_ctx_wl_window_take(void *data, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   return      wl && wl->egl.surf != EGL_NO_SURFACE
            && wl_video_window_take(data, screen, window, display)
            && gfx_ctx_wl_window_surface(wl, window);
}

static bool gfx_ctx_wl_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   return      wl && wl->egl.surf != EGL_NO_SURFACE
            && wl_video_window_create(data, request, window)
            && gfx_ctx_wl_window_surface(wl, window);
}

static const gfx_ctx_window_driver_t gfx_ctx_wl_windows = {
   gfx_ctx_wl_window_create,
   wl_video_window_update,
   wl_video_window_poll,
   gfx_ctx_wl_window_bind_gl,
   gfx_ctx_wl_window_present_gl,
   gfx_ctx_wl_window_destroy,
   gfx_ctx_wl_window_keep,
   gfx_ctx_wl_window_take
};
#endif

static void gfx_ctx_wl_destroy(void *data)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   if (!wl)
      return;

#if defined(HAVE_EGL) && defined(HAVE_VIDEO_WINDOWS) && !defined(WEBOS)
   /* Secondaries go before the context, kept or not */
   wl_video_windows_free(wl, gfx_ctx_wl_window_destroy);
#endif
   if (wl->late.skipped)
      RARCH_LOG("[Wayland] Late frames skipped: %u.\n", wl->late.skipped);
   wl->late.skipped = 0;
   /* This context's HDR settings go with it */
   video_driver_modify_disp_flags(0,
           VIDEO_FLAG_HDR_SUPPORT
         | VIDEO_FLAG_HDR10_SUPPORT
         | VIDEO_FLAG_SCRGB_SUPPORT);
   gfx_ctx_wl_destroy_resources(wl);
   gfx_ctx_wl_free_common(wl, true);
}

static void gfx_ctx_wl_set_swap_interval(void *data, int swap_interval)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

#ifdef HAVE_EGL
   /* EGL cannot bound its wait: it does none, and the swap waits on the
    * compositor's frame callback itself */
   bool late         = wl->skip_late_frames
         && (swap_interval == 1 || swap_interval == -1);
   if (video_driver_late_wait_set(&wl->late, late))
      RARCH_LOG("[Wayland] Skipping late frames with vsync.\n");
   egl_set_swap_interval(&wl->egl, late ? 0 : swap_interval);
#endif
   wl->swap_interval = swap_interval;

   if (wl->tearing_control)
   {
      wp_tearing_control_v1_set_presentation_hint(wl->tearing_control,
                                                  swap_interval == 0
                                                  ? WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC
                                                  : WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC);
   }
}

static bool gfx_ctx_wl_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   gfx_ctx_wayland_data_t *wl   = (gfx_ctx_wayland_data_t*)data;
#ifdef HAVE_EGL
   EGLint egl_attribs[16];
   EGLint *attr;
#endif

#if defined(HAVE_EGL) && !defined(WEBOS)
   /* A toggle of the window there is: it keeps its size until the
    * compositor configures the new state */
   if (wl->win && wl->egl.surf != EGL_NO_SURFACE)
   {
      if (!fullscreen && width && height)
         wl->floating_dims = VIDEO_SCALE_PACK(width, height);
      wl->ignore_configuration = false;
      return gfx_ctx_wl_request_fullscreen(wl, fullscreen);
   }
#endif

   if (!gfx_ctx_wl_set_video_mode_common_size(wl, width, height, fullscreen))
      goto error;

#ifdef HAVE_EGL
   attr                      = egl_fill_attribs(wl, egl_attribs);

   /* Set buffer scale before creating wl_egl_window.
    * Fixes incorrect size/offset on HiDPI/fullscreen. */
   if (!wl->fractional_scale &&
       wl_compositor_get_version(wl->compositor) >=
       WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
      wl_surface_set_buffer_scale(wl->surface, wl->buffer_scale);

   /* A configure handled before this may have made one already */
   if (wl->win)
      wl_egl_window_destroy(wl->win);
   wl->win = wl_egl_window_create(wl->surface,
      VIDEO_SCALE_W(wl->buffer_dims),
      VIDEO_SCALE_H(wl->buffer_dims));

   if (!egl_create_context(&wl->egl, (attr != egl_attribs)
            ? egl_attribs : NULL))
   {
      egl_report_error();
      goto error;
   }

   /* The FP16 scRGB config has alpha the frame does not fill */
   egl_set_surface_opaque(!!(wl->color.flags & WL_COLOR_FP16));
   if (!egl_create_surface(&wl->egl, (void*)wl->win))
      goto error;
   egl_set_swap_interval(&wl->egl, wl->egl.interval);
#endif

   /* Fullscreen is compositor-sized on Wayland.
    * Do not ignore configure events in fullscreen. */
   if (fullscreen)
      wl->ignore_configuration = false;

   if (!gfx_ctx_wl_set_video_mode_common_fullscreen(wl, fullscreen))
      goto error;

   video_driver_set_hdr_output_mode((wl->color.flags & WL_COLOR_FP16) ? 2 : 0);
   {
      /* scRGB only; nothing here says whether the output is in HDR */
      unsigned made  = (wl->color.flags & WL_COLOR_FP16) ? 2 : 0;
      unsigned asked = video_driver_hdr_main_mode();
      video_driver_set_hdr_main_outcome(video_hdr_outcome_table(made,
            asked, 2, 2, video_hdr_outcome_why(asked
               ? made == 2
               : (video_driver_get_disp_flags()
                  & VIDEO_FLAG_HDR_SUPPORT) != 0,
               VIDEO_HDR_DISPLAY_UNKNOWN)));
   }
   return true;

error:
   gfx_ctx_wl_destroy(data);
   return false;
}

static void gfx_ctx_wl_input_driver(void *data,
      const char *joypad_name)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   /* On Wayland the seat's state lives with the surface, here. The
    * frontend starts the input driver; it is handed that state. */
   wl->input.gfx = wl;
   input_driver_video_window(INPUT_WINDOW_WAYLAND, &wl->input);
}

static enum gfx_ctx_api gfx_ctx_wl_get_api(void *data)
{
   return wl_api;
}

static bool gfx_ctx_wl_bind_api(void *data,
      enum gfx_ctx_api api, unsigned major, unsigned minor)
{
#ifdef HAVE_EGL
   g_egl_major = major;
   g_egl_minor = minor;
#endif
   wl_api      = api;

   switch (api)
   {
      case GFX_CTX_OPENGL_API:
#ifdef HAVE_OPENGL
#ifndef EGL_KHR_create_context
         if ((major * 1000 + minor) >= 3001)
            break;
#endif
#ifdef HAVE_EGL
         if (egl_bind_api(EGL_OPENGL_API))
            return true;
#endif
#endif
         break;
      case GFX_CTX_OPENGL_ES_API:
#ifdef HAVE_OPENGLES
#ifndef EGL_KHR_create_context
         if (major >= 3)
            break;
#endif
#ifdef HAVE_EGL
         if (egl_bind_api(EGL_OPENGL_ES_API))
            return true;
#endif
#endif
         break;
      case GFX_CTX_OPENVG_API:
#ifdef HAVE_VG
#ifdef HAVE_EGL
         if (egl_bind_api(EGL_OPENVG_API))
            return true;
#endif
#endif
         break;
      case GFX_CTX_NONE:
      default:
         break;
   }

   return false;
}

#ifdef HAVE_EGL
/* Vsync, but a late compositor costs a frame shown rather than a core
 * frame. The callback says the last frame was taken; while it is still
 * out, nothing more goes to the compositor. */
static void gfx_ctx_wl_swap_late(gfx_ctx_wayland_data_t *wl)
{
   if (wl_frame_wait_keep(&wl->frame, wl->input.dpy, 0))
   {
      wl_frame_request(&wl->frame, wl->input.dpy, wl->surface);
      if (wl->present.clock)
      {
         wl_present_dispatch(&wl->present, wl->input.dpy);
         wl_present_request(&wl->present, wl->surface);
      }
      egl_swap_buffers(&wl->egl);
   }
   else
      video_driver_late_wait_skip(&wl->late);

   video_driver_late_wait_end(&wl->late,
         !wl_frame_wait_keep(&wl->frame, wl->input.dpy,
            video_driver_late_wait_begin(&wl->late)));
}
#endif

static void gfx_ctx_wl_swap_buffers(void *data)
{
#ifdef HAVE_EGL
   gfx_ctx_wayland_data_t *wl     = (gfx_ctx_wayland_data_t*)data;
   unsigned max_swapchain_images  = wl->max_swapchain_images;
   /* Only throttle to the compositor frame callback when actually
    * vsync-pacing. A swap interval of 0 (fast-forward, or vsync
    * disabled) means we explicitly do not want to wait for the
    * display cadence; blocking on the frame callback here would gate
    * unthrottled frames on vsync-rate callbacks and stall the core. */
   /* Skip the frame-callback wait while the compositor reports the
    * surface suspended (occluded, minimized, screen locked): hidden
    * surfaces receive no frame callbacks, so waiting would burn the
    * 50ms deadline every frame.  Compositors older than xdg_wm_base
    * v6 never send the state; wl->suspended then stays false and
    * behavior is unchanged. */
   bool frame_throttle            = (max_swapchain_images <= 2)
      && (wl->egl.interval != 0)
      && !wl->suspended;

   if (wl->late.period_us && !wl->suspended)
   {
      gfx_ctx_wl_swap_late(wl);
      return;
   }
   /* Fast-forward, or hidden: one left out may never come */
   wl_frame_cancel(&wl->frame);

   if (frame_throttle)
      wl_frame_request(&wl->frame, wl->input.dpy, wl->surface);

   if (wl->present.clock)
      wl_present_dispatch(&wl->present, wl->input.dpy);

   /* Skip presentation-time pacing and feedback while the surface is
    * suspended: the compositor is not scanning out the surface, so
    * there are no vblank events to track and requesting feedback for
    * a frame that will not be displayed is wasteful. */
   if (!wl->suspended)
   {
      /* The EGL frame-callback throttle above already paces to the
       * compositor's cadence.  Running presentation-time pacing on top
       * of it double-throttles the frame, so only pace here when that
       * throttle is not engaged (e.g. >2 max swapchain images). */
      if (!frame_throttle)
         wl_present_wait(&wl->present, wl->swap_interval);

      if (wl->present.clock)
         wl_present_request(&wl->present, wl->surface);
   }

   egl_swap_buffers(&wl->egl);

   if (frame_throttle)
      wl_frame_wait(&wl->frame, wl->input.dpy, 50000);
#endif
}

static void gfx_ctx_wl_bind_hw_render(void *data, bool enable)
{
#ifdef HAVE_EGL
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   egl_bind_hw_render(&wl->egl, enable);
#endif
}

static void gfx_ctx_wl_release_current(void *data)
{
#ifdef HAVE_EGL
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (wl)
      egl_release_current(&wl->egl);
#endif
}

#ifdef HAVE_EGL
static bool gfx_ctx_wl_shared_context_new(void *data,
      gfx_ctx_shared_context_t *out)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   memset(out, 0, sizeof(*out));
   if (!wl || wl_api != GFX_CTX_OPENGL_API)
      return false;
   return egl_shared_context_new(&wl->egl, EGL_OPENGL_API, out);
}
#endif

static uint32_t gfx_ctx_wl_get_flags(void *data)
{
   uint32_t             flags = 0;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   const char *video_ident    = video_driver_get_ident();

#if defined(HAVE_EGL) && !defined(WEBOS)
   BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
#endif
   if (wl->core_hw_context_enable)
      BIT32_SET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);
   if (wl->color.flags & WL_COLOR_FP16)
      BIT32_SET(flags, GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER);
#ifdef HAVE_EGL
   if (egl_no_shared_context(&wl->egl))
      BIT32_SET(flags, GFX_CTX_FLAGS_NO_SHARED_CONTEXT);
#endif

   if (string_is_equal(video_ident, "glcore"))
   {
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
#ifdef HAVE_GLSL
      /* GLSL and Slang presets can share the same context. */
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
   }
   else if (string_is_equal(video_ident, "gl"))
   {
#ifdef HAVE_GLSL
      BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
#endif
   }

   return flags;
}

static void gfx_ctx_wl_set_flags(void *data, uint32_t flags)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (BIT32_GET(flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT))
      wl->core_hw_context_enable = true;
}

static bool gfx_ctx_wl_create_surface(void *data)
{
#ifdef HAVE_EGL
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   egl_set_surface_opaque(!!(wl->color.flags & WL_COLOR_FP16));
   return egl_create_surface(&wl->egl, (void*)wl->win);
#else
   return false;
#endif
}

static bool gfx_ctx_wl_destroy_surface(void *data)
{
#ifdef HAVE_EGL
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   return egl_destroy_surface(&wl->egl);
#else
   return false;
#endif
}

/* The compositor tells us when the surface is not being scanned out -
 * occluded, minimised, screen locked - and the swap path above already
 * skips the frame callback and the presentation feedback in that
 * state, for the same reason. Reported here so the runloop can pace
 * the loop rather than the swap spinning through it. Compositors older
 * than xdg_wm_base v6 never send the state, wl->suspended stays false,
 * and this is always true, as before. */
static bool gfx_ctx_wl_presentable(void *data)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   return wl && !wl->suspended;
}

const gfx_ctx_driver_t gfx_ctx_wayland = {
   gfx_ctx_wl_init,
   gfx_ctx_wl_destroy,
   gfx_ctx_wl_get_api,
   gfx_ctx_wl_bind_api,
   gfx_ctx_wl_set_swap_interval,
   gfx_ctx_wl_set_video_mode,
   gfx_ctx_wl_get_video_size_common,
   NULL, /* refresh_rate - handled by display server */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* metrics - handled by display server */
   NULL,
   gfx_ctx_wl_update_title_common,
   gfx_ctx_wl_check_window,
   gfx_ctx_wl_set_resize,
   gfx_ctx_wl_has_focus,
   gfx_ctx_wl_suppress_screensaver,
   true, /* has_windowed */
   gfx_ctx_wl_swap_buffers,
   gfx_ctx_wl_input_driver,
#ifdef HAVE_EGL
   egl_get_proc_address,
#else
   NULL,
#endif
   NULL,
   NULL,
   gfx_ctx_wl_show_mouse,
   "wayland",
   gfx_ctx_wl_get_flags,
   gfx_ctx_wl_set_flags,
   gfx_ctx_wl_bind_hw_render,
   NULL,
   NULL,
   gfx_ctx_wl_create_surface,
   gfx_ctx_wl_destroy_surface,
   gfx_ctx_wl_presentable,
   NULL, /* last_present_time */
   gfx_ctx_wl_release_current,
#ifdef HAVE_EGL
   gfx_ctx_wl_shared_context_new,
   egl_shared_context_bind,
   egl_shared_context_free,
#if defined(HAVE_VIDEO_WINDOWS) && !defined(WEBOS)
   &gfx_ctx_wl_windows,
#else
   NULL, /* windows */
#endif
#else
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
   NULL, /* windows */
#endif
   gfx_ctx_wl_present_immediate_common
};
