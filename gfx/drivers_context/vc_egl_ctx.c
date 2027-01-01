/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2012-2015 - Michael Lelli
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
#include <string/stdstring.h>
#include <signal.h>
#include <unistd.h>

#include <sched.h>

#include <VG/openvg.h>
#include <bcm_host.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <retro_inline.h>

#include "../../configuration.h"
#include "../../retroarch.h"

#include "../../frontend/frontend_driver.h"

#ifdef HAVE_EGL
#include "../common/egl_common.h"
#endif

#ifdef HAVE_EGL
#include <EGL/eglext_brcm.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../verbosity.h"

typedef struct
{
   bool smooth;
   bool vsync_callback_set;
   bool resize;
   unsigned res;
   unsigned fb_dims;             /* VIDEO_SCALE_PACK */
#ifdef HAVE_EGL
   egl_ctx_data_t egl;
#endif
   EGL_DISPMANX_WINDOW_T native_window;
   DISPMANX_DISPLAY_HANDLE_T dispman_display;
   /* For vsync wait after eglSwapBuffers when max_swapchain < 3. The
    * wait window opens before the swap, so a callback arriving while
    * the swap is still running is counted rather than missed. */
   retro_eventcount_t vsync_ec;
   EGLImageKHR eglBuffer[MAX_EGLIMAGE_TEXTURES];
   EGLContext eglimage_ctx;
   EGLSurface pbuff_surf;
   VGImage vgimage[MAX_EGLIMAGE_TEXTURES];
   PFNEGLCREATEIMAGEKHRPROC peglCreateImageKHR;
   PFNEGLDESTROYIMAGEKHRPROC peglDestroyImageKHR;
} vc_ctx_data_t;

/* TODO/FIXME - static globals */
static enum gfx_ctx_api vc_api = GFX_CTX_NONE;

static INLINE bool gfx_ctx_vc_egl_query_extension(vc_ctx_data_t *vc, const char *ext)
{
   bool ret = string_has_token(
         (const char*)eglQueryString(vc->egl.dpy, EGL_EXTENSIONS), ' ', ext);
   RARCH_LOG("[VC/EGL] Querying EGL extension: %s => %s.\n",
         ext, ret ? "exists" : "doesn't exist");

   return ret;
}

static void gfx_ctx_vc_check_window(void *data, bool *quit,
      bool *resize, unsigned *dims)
{
   *resize = false;
   *quit   = (bool)frontend_driver_get_signal_handler_state();
}

static void gfx_ctx_vc_get_video_size(void *data,
      unsigned *dims)
{
   vc_ctx_data_t    *vc  = (vc_ctx_data_t*)data;
   settings_t *settings  = config_get_ptr();
   unsigned fullscreen_x = settings->uints.video_fullscreen_x;
   unsigned fullscreen_y = settings->uints.video_fullscreen_y;

   /* Use dispmanx upscaling if
    * fullscreen_x and fullscreen_y are set. */

   if (fullscreen_x != 0 && fullscreen_y != 0)
   {
      /* Keep input and output aspect ratio equal.
       * There are other aspect ratio settings
       * which can be used to stretch video output. */

      /*  Calculate source and destination aspect ratios. */

      float src_aspect = (float)fullscreen_x / (float)fullscreen_y;
      float dst_aspect = (float)VIDEO_SCALE_W(vc->fb_dims)
         / (float)VIDEO_SCALE_H(vc->fb_dims);

      /* If source and destination aspect ratios
       * are not equal correct source width. */
      if (src_aspect != dst_aspect)
         *dims = VIDEO_SCALE_PACK((unsigned)(fullscreen_y * dst_aspect),
               fullscreen_y);
      else
         *dims = VIDEO_SCALE_PACK(fullscreen_x, fullscreen_y);
   }
   else
   {
      *dims = vc->fb_dims;
   }
}

static void dispmanx_vsync_callback(DISPMANX_UPDATE_HANDLE_T u, void *data)
{
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;

   if (!vc)
      return;

   retro_eventcount_notify(&vc->vsync_ec);
}

static bool gfx_ctx_vc_bind_api(void *data,
      enum gfx_ctx_api api, unsigned major, unsigned minor)
{
   vc_api = api;

   switch (api)
   {
#ifdef HAVE_EGL
      case GFX_CTX_OPENGL_API:
         return egl_bind_api(EGL_OPENGL_API);
      case GFX_CTX_OPENGL_ES_API:
         return egl_bind_api(EGL_OPENGL_ES_API);
      case GFX_CTX_OPENVG_API:
         return egl_bind_api(EGL_OPENVG_API);
#endif
      default:
         break;
   }

   return false;
}

static void gfx_ctx_vc_destroy(void *data)
{
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;
   unsigned i;

   if (!vc)
   {
       g_egl_inited = false;
       return;
   }

   if (vc->egl.dpy)
   {
      for (i = 0; i < MAX_EGLIMAGE_TEXTURES; i++)
      {
         if (vc->eglBuffer[i] && vc->peglDestroyImageKHR)
         {
            egl_bind_api(EGL_OPENVG_API);
            eglMakeCurrent(vc->egl.dpy,
                  vc->pbuff_surf, vc->pbuff_surf, vc->eglimage_ctx);
            vc->peglDestroyImageKHR(vc->egl.dpy, vc->eglBuffer[i]);
         }

         if (vc->vgimage[i])
         {
            egl_bind_api(EGL_OPENVG_API);
            eglMakeCurrent(vc->egl.dpy,
                  vc->pbuff_surf, vc->pbuff_surf, vc->eglimage_ctx);
            vgDestroyImage(vc->vgimage[i]);
         }
      }

      if (vc->egl.ctx)
      {
         gfx_ctx_vc_bind_api(data, vc_api, 0, 0);
         eglMakeCurrent(vc->egl.dpy,
               EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
         eglDestroyContext(vc->egl.dpy, vc->egl.ctx);
      }

      if (vc->egl.hw_ctx)
         eglDestroyContext(vc->egl.dpy, vc->egl.hw_ctx);

      if (vc->egl.hw_surf)
         eglDestroySurface(vc->egl.dpy, vc->egl.hw_surf);

      if (vc->eglimage_ctx)
      {
         egl_bind_api(EGL_OPENVG_API);
         eglMakeCurrent(vc->egl.dpy,
               EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
         eglDestroyContext(vc->egl.dpy, vc->eglimage_ctx);
      }

      if (vc->egl.surf)
      {
         gfx_ctx_vc_bind_api(data, vc_api, 0, 0);
         eglDestroySurface(vc->egl.dpy, vc->egl.surf);
      }

      if (vc->pbuff_surf)
      {
         egl_bind_api(EGL_OPENVG_API);
         eglDestroySurface(vc->egl.dpy, vc->pbuff_surf);
      }

      egl_bind_api(EGL_OPENVG_API);
      eglMakeCurrent(vc->egl.dpy,
            EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      gfx_ctx_vc_bind_api(data, vc_api, 0, 0);
      eglMakeCurrent(vc->egl.dpy,
            EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      egl_terminate(vc->egl.dpy);
   }

#ifdef HAVE_EGL
   egl_destroy_gl_dll();
#endif

   vc->egl.ctx      = NULL;
   vc->egl.hw_ctx   = NULL;
   vc->egl.hw_surf  = NULL;
   vc->eglimage_ctx = NULL;
   vc->egl.surf     = NULL;
   vc->pbuff_surf   = NULL;
   vc->egl.dpy      = NULL;
   vc->egl.config   = 0;
   g_egl_inited     = false;

   for (i = 0; i < MAX_EGLIMAGE_TEXTURES; i++)
   {
      vc->eglBuffer[i] = NULL;
      vc->vgimage[i]   = 0;
   }

   /* Stop generating vsync callbacks if we are doing so.
    * Don't destroy the context while cbs are being generated! */
   if (vc->vsync_callback_set)
   {
      vc_dispmanx_vsync_callback(vc->dispman_display, NULL, NULL);
      vc->vsync_callback_set = false;
   }

   if (vc->native_window.element)
   {
      DISPMANX_UPDATE_HANDLE_T update = vc_dispmanx_update_start(0);
      vc_dispmanx_element_remove(update, vc->native_window.element);
      vc_dispmanx_update_submit_sync(update);
   }
   if (vc->dispman_display)
      vc_dispmanx_display_close(vc->dispman_display);

   retro_eventcount_free(&vc->vsync_ec);
   free(vc);
}

static void *gfx_ctx_vc_init(void *video_driver)
{
   VC_RECT_T dst_rect;
   VC_RECT_T src_rect;
   VC_DISPMANX_ALPHA_T alpha;
   DISPMANX_ELEMENT_HANDLE_T dispman_element;
   DISPMANX_DISPLAY_HANDLE_T dispman_display;
   DISPMANX_UPDATE_HANDLE_T dispman_update;
   DISPMANX_MODEINFO_T dispman_modeinfo;
   uint32_t fb_width, fb_height;
   EGLint n, major, minor;
   settings_t *settings                      = config_get_ptr();
   unsigned max_swapchain_images             = settings->uints.video_max_swapchain_images;
#ifdef HAVE_EGL
   static const EGLint attribute_list[]      =
   {
      EGL_RED_SIZE, 8,
      EGL_GREEN_SIZE, 8,
      EGL_BLUE_SIZE, 8,
      EGL_ALPHA_SIZE, 8,
      EGL_DEPTH_SIZE, 16,
      EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
      EGL_NONE
   };

   static const EGLint context_attributes[]  =
   {
      EGL_CONTEXT_CLIENT_VERSION, 2,
      EGL_NONE
   };
#endif
   vc_ctx_data_t *vc                         = NULL;
   unsigned fullscreen_x                     = settings->uints.video_fullscreen_x;
   unsigned fullscreen_y                     = settings->uints.video_fullscreen_y;

   if (g_egl_inited)
   {
      RARCH_ERR("[VC/EGL] Attempted to re-initialize driver.\n");
      return NULL;
   }

   if (!(vc = (vc_ctx_data_t*)calloc(1, sizeof(*vc))))
       return NULL;

   bcm_host_init();

#ifdef HAVE_EGL
   if (!egl_init_context(&vc->egl, EGL_NONE, EGL_DEFAULT_DISPLAY,
            &major, &minor, &n, attribute_list, NULL))
   {
      egl_report_error();
      goto error;
   }

   if (!egl_create_context(&vc->egl, (vc_api == GFX_CTX_OPENGL_ES_API)
            ? context_attributes : NULL))
   {
      egl_report_error();
      goto error;
   }
#endif

   /* Create an EGL window surface. */
   if (graphics_get_display_size(0 /* LCD */,
            &fb_width, &fb_height) < 0)
      goto error;
   vc->fb_dims                               = VIDEO_SCALE_PACK(fb_width, fb_height);

   dst_rect.x                                = 0;
   dst_rect.y                                = 0;
   dst_rect.width                            = fb_width;
   dst_rect.height                           = fb_height;

   src_rect.x                                = 0;
   src_rect.y                                = 0;

   /* Use dispmanx upscaling if fullscreen_x
    * and fullscreen_y are set. */
   if (   (fullscreen_x != 0)
       && (fullscreen_y != 0))
   {
      /* Keep input and output aspect ratio equal.
       * There are other aspect ratio settings which can be used to stretch video output. */

      /* Calculate source and destination aspect ratios. */
      float src_aspect                       = (float)fullscreen_x / (float)fullscreen_y;
      float dst_aspect                       = (float)fb_width / (float)fb_height;
      /* If source and destination aspect ratios are not equal correct source width. */
      if (src_aspect != dst_aspect)
         src_rect.width                      = (unsigned)(fullscreen_y * dst_aspect) << 16;
      else
         src_rect.width                      = fullscreen_x << 16;
      src_rect.height                        = fullscreen_y << 16;
   }
   else
   {
      src_rect.width                         = fb_width << 16;
      src_rect.height                        = fb_height << 16;
   }

   dispman_display                           = vc_dispmanx_display_open(0 /* LCD */);
   vc->dispman_display                       = dispman_display;

   vc_dispmanx_display_get_info(dispman_display, &dispman_modeinfo);

   dispman_update                            = vc_dispmanx_update_start(0);

   alpha.flags                               = DISPMANX_FLAGS_ALPHA_FIXED_ALL_PIXELS;
   alpha.opacity                             = 255;
   alpha.mask                                = 0;

   dispman_element                           = vc_dispmanx_element_add(
         dispman_update,
         dispman_display,
         0 /*layer*/,
         &dst_rect,
         0 /*src*/,
         &src_rect,
         DISPMANX_PROTECTION_NONE,
         &alpha,
         0 /*clamp*/,
         DISPMANX_NO_ROTATE);

   vc->native_window.element                 = dispman_element;

   /* Use dispmanx upscaling if fullscreen_x and fullscreen_y are set. */

   if (   (fullscreen_x != 0)
       && (fullscreen_y != 0))
   {
      /* Keep input and output aspect ratio equal.
       * There are other aspect ratio settings which
       * can be used to stretch video output. */

      /* Calculate source and destination aspect ratios. */
      float src_aspect                       = (float)fullscreen_x / (float)fullscreen_y;
      float dst_aspect                       = (float)fb_width / (float)fb_height;

      /* If source and destination aspect ratios are not equal correct source width. */
      if (src_aspect != dst_aspect)
         vc->native_window.width             = (unsigned)(fullscreen_y * dst_aspect);
      else
         vc->native_window.width             = fullscreen_x;
      vc->native_window.height               = fullscreen_y;
   }
   else
   {
      vc->native_window.width                = fb_width;
      vc->native_window.height               = fb_height;
   }
   vc_dispmanx_update_submit_sync(dispman_update);

#ifdef HAVE_EGL
   if (!egl_create_surface(&vc->egl, &vc->native_window))
      goto error;
#endif

   /* For VSync after eglSwapBuffers when max_swapchain < 3 */
   vc->vsync_callback_set                    = false;

   if (!retro_eventcount_init(&vc->vsync_ec))
      goto error;

   if (max_swapchain_images <= 2)
   {
      /* Start sending vsync callbacks so we can wait for vsync after eglSwapBuffers */
      vc_dispmanx_vsync_callback(vc->dispman_display,
            dispmanx_vsync_callback, (void*)vc);
      vc->vsync_callback_set = true;
   }

   video_driver_display_type_set(RARCH_DISPLAY_VIDEOCORE);

   return vc;

error:
   gfx_ctx_vc_destroy(vc);
   return NULL;
}

static void gfx_ctx_vc_set_swap_interval(void *data, int swap_interval)
{
#ifdef HAVE_EGL
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;
   if (vc)
      egl_set_swap_interval(&vc->egl, swap_interval);
#endif
}

static bool gfx_ctx_vc_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
#ifdef HAVE_EGL
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;
   if (!vc || g_egl_inited)
      return false;

   frontend_driver_install_signal_handler();

   gfx_ctx_vc_set_swap_interval(&vc->egl, vc->egl.interval);

   g_egl_inited = true;
#endif

   return true;
}

static enum gfx_ctx_api gfx_ctx_vc_get_api(void *data) { return vc_api; }

static void gfx_ctx_vc_input_driver(void *data,
      const char *name)
{
}

static bool gfx_ctx_vc_has_focus(void *data) { return g_egl_inited; }
static bool gfx_ctx_vc_suppress_screensaver(void *data, bool enable) { return false; }

static float gfx_ctx_vc_translate_aspect(void *data,
      unsigned width, unsigned height)
{
   /* Check for SD televisions: they should always be 4:3. */
   if ((width == 640 || width == 720) && (height == 480 || height == 576))
      return 4.0f / 3.0f;
   return (float)width / height;
}

static bool gfx_ctx_vc_image_buffer_init(void *data,
      const video_info_t *video)
{
   EGLBoolean result;
   vc_ctx_data_t *vc         = (vc_ctx_data_t*)data;
   EGLint pbufsurface_list[] =
   {
      EGL_WIDTH, vc->res,
      EGL_HEIGHT, vc->res,
      EGL_NONE
   };

   /* Don't bother, we just use VGImages for our EGLImage anyway. */
   if (vc_api == GFX_CTX_OPENVG_API)
      return false;

   vc->peglCreateImageKHR    = (PFNEGLCREATEIMAGEKHRPROC)egl_get_proc_address("eglCreateImageKHR");
   vc->peglDestroyImageKHR   = (PFNEGLDESTROYIMAGEKHRPROC)egl_get_proc_address("eglDestroyImageKHR");

   if (     !vc->peglCreateImageKHR
         || !vc->peglDestroyImageKHR
         || !(   gfx_ctx_vc_egl_query_extension(vc, "EGL_KHR_image_base")
              || gfx_ctx_vc_egl_query_extension(vc, "EGL_KHR_image"))
      )
      return false;

   vc->res                   = video->input_scale * RARCH_SCALE_BASE;

   egl_bind_api(EGL_OPENVG_API);
   vc->pbuff_surf            = eglCreatePbufferSurface(
         vc->egl.dpy, vc->egl.config, pbufsurface_list);

   if (vc->pbuff_surf == EGL_NO_SURFACE)
   {
      RARCH_ERR("[VC/EGL] Failed to create PbufferSurface.\n");
      goto fail;
   }

   vc->eglimage_ctx          = eglCreateContext(vc->egl.dpy, vc->egl.config, NULL, NULL);
   if (vc->eglimage_ctx == EGL_NO_CONTEXT)
   {
      RARCH_ERR("[VC/EGL] Failed to create context.\n");
      goto fail;
   }

   /* Test to make sure we can switch context. */
   result                    = eglMakeCurrent(vc->egl.dpy, vc->pbuff_surf, vc->pbuff_surf, vc->eglimage_ctx);
   if (result == EGL_FALSE)
   {
      RARCH_ERR("[VC/EGL] Failed to make context current.\n");
      goto fail;
   }

   gfx_ctx_vc_bind_api(NULL, vc_api, 0, 0);
   eglMakeCurrent(vc->egl.dpy, vc->egl.surf, vc->egl.surf, vc->egl.ctx);

   vc->smooth                = video->smooth;
   return true;

fail:
   if (vc->pbuff_surf != EGL_NO_SURFACE)
   {
      eglDestroySurface(vc->egl.dpy, vc->pbuff_surf);
      vc->pbuff_surf = EGL_NO_SURFACE;
   }

   if (vc->eglimage_ctx != EGL_NO_CONTEXT)
   {
      eglDestroyContext(vc->egl.dpy, vc->eglimage_ctx);
      vc->pbuff_surf = EGL_NO_CONTEXT;
   }

   gfx_ctx_vc_bind_api(NULL, vc_api, 0, 0);
   eglMakeCurrent(vc->egl.dpy, vc->egl.surf, vc->egl.surf, vc->egl.ctx);

   return false;
}

static bool gfx_ctx_vc_image_buffer_write(void *data, const void *frame,
      unsigned width, unsigned height,
      unsigned pitch, bool rgb32, unsigned index, void **image_handle)
{
   bool ret = false;
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;

   if (!vc || index >= MAX_EGLIMAGE_TEXTURES)
      goto error;

   egl_bind_api(EGL_OPENVG_API);
   eglMakeCurrent(vc->egl.dpy, vc->pbuff_surf,
         vc->pbuff_surf, vc->eglimage_ctx);

   if (!vc->eglBuffer[index] || !vc->vgimage[index])
   {
      vc->vgimage[index]   = vgCreateImage(
            rgb32 ? VG_sXRGB_8888 : VG_sRGB_565,
            vc->res,
            vc->res,
            VG_IMAGE_QUALITY_NONANTIALIASED);
      vc->eglBuffer[index] = vc->peglCreateImageKHR(
            vc->egl.dpy,
            vc->eglimage_ctx,
            EGL_VG_PARENT_IMAGE_KHR,
            (EGLClientBuffer)vc->vgimage[index],
            NULL);
      ret = true;
   }

   vgImageSubData(
         vc->vgimage[index],
         frame, pitch,
         (rgb32 ? VG_sXRGB_8888 : VG_sRGB_565),
         0,
         0,
         width,
         height);
   *image_handle = vc->eglBuffer[index];

   gfx_ctx_vc_bind_api(NULL, vc_api, 0, 0);
   eglMakeCurrent(vc->egl.dpy, vc->egl.surf, vc->egl.surf, vc->egl.ctx);

   return ret;

error:
   *image_handle = NULL;
   return false;
}

static void gfx_ctx_vc_swap_buffers(void *data)
{
#ifdef HAVE_EGL
   vc_ctx_data_t              *vc = (vc_ctx_data_t*)data;
   settings_t *settings           = config_get_ptr();
   unsigned max_swapchain_images  = settings->uints.video_max_swapchain_images;
   int  key                       = 0;
   bool wait_vsync;

   if (!vc)
      return;

   /* Wait for vsync immediately if we don't
    * want egl_swap_buffers to triple-buffer */
   wait_vsync                     = (max_swapchain_images <= 2);

   if (wait_vsync)
   {
      /* We DON'T wait to wait without callback function ready! */
      if (!vc->vsync_callback_set)
      {
         vc_dispmanx_vsync_callback(vc->dispman_display,
               dispmanx_vsync_callback, (void*)vc);
         vc->vsync_callback_set = true;
      }
      /* Opened before the swap: a callback from here on either lands
       * in this window or makes the commit below return at once, so
       * the frame never waits out a period it already had. */
      key = retro_eventcount_prepare_wait(&vc->vsync_ec);
   }

   egl_swap_buffers(&vc->egl);

   if (wait_vsync)
      retro_eventcount_commit_wait(&vc->vsync_ec, key);
   /* Stop generating vsync callbacks from now on */
   else if (vc->vsync_callback_set)
   {
      vc_dispmanx_vsync_callback(vc->dispman_display, NULL, NULL);
      vc->vsync_callback_set = false;
   }
#endif
}

static void gfx_ctx_vc_bind_hw_render(void *data, bool enable)
{
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;

   if (!vc)
      return;

#ifdef HAVE_EGL
   egl_bind_hw_render(&vc->egl, enable);
#endif
}

static uint32_t gfx_ctx_vc_get_flags(void *data)
{
   uint32_t flags = 0;
   BIT32_SET(flags, GFX_CTX_FLAGS_CUSTOMIZABLE_SWAPCHAIN_IMAGES);
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_GLSL);
   return flags;
}

static void gfx_ctx_vc_set_flags(void *data, uint32_t flags) { }

static bool gfx_ctx_vc_create_surface(void *data)
{
#ifdef HAVE_EGL
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;
   return egl_create_surface(&vc->egl, &vc->native_window);
#else
   return false;
#endif
}

static bool gfx_ctx_vc_destroy_surface(void *data)
{
#ifdef HAVE_EGL
   vc_ctx_data_t *vc = (vc_ctx_data_t*)data;
   return egl_destroy_surface(&vc->egl);
#else
   return false;
#endif
}

const gfx_ctx_driver_t gfx_ctx_videocore = {
   gfx_ctx_vc_init,
   gfx_ctx_vc_destroy,
   gfx_ctx_vc_get_api,
   gfx_ctx_vc_bind_api,
   gfx_ctx_vc_set_swap_interval,
   gfx_ctx_vc_set_video_mode,
   gfx_ctx_vc_get_video_size,
   NULL, /* get_refresh_rate */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_metrics */
   gfx_ctx_vc_translate_aspect,
   NULL, /* update_title */
   gfx_ctx_vc_check_window,
   NULL, /* set_resize */
   gfx_ctx_vc_has_focus,
   gfx_ctx_vc_suppress_screensaver,
   false, /* has_windowed */
   gfx_ctx_vc_swap_buffers,
   gfx_ctx_vc_input_driver,
#ifdef HAVE_EGL
   egl_get_proc_address,
#else
   NULL,
#endif
   gfx_ctx_vc_image_buffer_init,
   gfx_ctx_vc_image_buffer_write,
   NULL,
   "egl_videocore",
   gfx_ctx_vc_get_flags,
   gfx_ctx_vc_set_flags,
   gfx_ctx_vc_bind_hw_render,
   NULL,
   NULL,
   gfx_ctx_vc_create_surface,
   gfx_ctx_vc_destroy_surface
};
