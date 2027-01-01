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

#ifndef __EGL_COMMON_H
#define __EGL_COMMON_H

#ifdef HAVE_GBM
/* presence or absence of this include makes egl.h change NativeWindowType between gbm_device* and _XDisplay* */
#include <gbm.h>
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "../../retroarch.h"

#ifndef EGL_CONTEXT_FLAGS_KHR
#define EGL_CONTEXT_FLAGS_KHR 0x30FC
#endif

#ifndef EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR
#define EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR 0x00000001
#endif

RETRO_BEGIN_DECLS

/* Put this structure as the first member of egl-based contexts
 * like this:
 *    typedef struct
 *    {
 *       egl_ctx_data_t egl;
 *       int member0;
 *       char member1;
 *     ....
 *    } my_ctx_data_t;
 *
 * You can call egl functions passing the data pointer you receive
 * or using &ctx_data->egl. It's up to you.
 */
typedef struct
{
   EGLContext ctx;
   EGLContext hw_ctx;
   EGLSurface surf;
   /* The core's context is current with this, on a thread that does
    * not hold the window surface, where the display has no surfaceless
    * contexts; see egl_bind_hw_render(). */
   EGLSurface hw_surf;
   EGLDisplay dpy;
   EGLConfig config;
   int interval;

   unsigned major;
   unsigned minor;

   /* egl_create_context's attributes, for a shared context of the same
    * kind; ctx_attribs_ok is false when they did not fit. */
   EGLint ctx_attribs[32];
   bool ctx_attribs_ok;

   /* Set by a context driver, before the display is opened, whose native
    * display is still there after it is freed: the contexts of a core that
    * wants its own kept can then outlive the video (egl_destroy). */
   bool keeps_display;

   /* egl "private" */
   bool use_hw_ctx;
   /* ctx is the last video's, and not known to be good yet */
   bool ctx_kept;
   /* The display has EGL_KHR_surfaceless_context */
   bool surfaceless;
} egl_ctx_data_t;

extern bool g_egl_inited;

/* bind_api is called before init so we need these, please
 * try no to use them outside of bind_api() and init() */
extern unsigned g_egl_major;
extern unsigned g_egl_minor;

void egl_destroy_gl_dll(void);

/* Returns whether its contexts were kept for the next video, and with them
 * the display they are on */
bool egl_destroy(egl_ctx_data_t *egl);

/* Lets go of contexts kept for the next video (keeps_display), before the
 * native display they are on is closed after all */
void egl_release_kept(void);

gfx_ctx_proc_t egl_get_proc_address(const char *symbol);

void egl_terminate(EGLDisplay dpy);

void egl_bind_hw_render(egl_ctx_data_t *egl, bool enable);
/* Make no context current on the calling thread; see
 * gfx_ctx_driver_t::release_current. */
void egl_release_current(egl_ctx_data_t *egl);

bool egl_no_shared_context(const egl_ctx_data_t *egl);

/* gfx_ctx_driver_t's shared context: in egl->ctx's share group, made
 * with egl_create_context's attributes for client API 'api', and
 * surfaceless where the display allows it, else with a pbuffer of its
 * own - never the window's surface or the core's. */
bool egl_shared_context_new(egl_ctx_data_t *egl, EGLenum api,
      gfx_ctx_shared_context_t *out);
bool egl_shared_context_bind(gfx_ctx_shared_context_t *ctx, bool bind);
void egl_shared_context_free(gfx_ctx_shared_context_t *ctx);

void egl_swap_buffers(void *data);

void egl_set_swap_interval(egl_ctx_data_t *egl, int interval);

void egl_get_video_size(egl_ctx_data_t *egl, unsigned *dims);

typedef bool (*egl_accept_config_cb_t)(void *display_data, EGLDisplay dpy, EGLConfig config);
bool egl_default_accept_config_cb(void *display_data, EGLDisplay dpy, EGLConfig config);

bool egl_initialize(EGLDisplay dpy, EGLint *major, EGLint *minor);

bool egl_init_dll(void);

bool egl_init_context_common(
      egl_ctx_data_t *egl, EGLint *count,
      const EGLint *attrib_ptr,
      egl_accept_config_cb_t cb,
      void *display_data);

bool egl_init_context(egl_ctx_data_t *egl,
      EGLenum platform,
      void *display_data,
      EGLint *major,
      EGLint *minor,
      EGLint *n,
      const EGLint *attrib_ptr,
      egl_accept_config_cb_t cb);

bool egl_bind_api(EGLenum egl_api);

bool egl_create_context(egl_ctx_data_t *egl, const EGLint *egl_attribs);

bool egl_create_surface(egl_ctx_data_t *egl, void *native_window);

bool egl_destroy_surface(egl_ctx_data_t *egl);

#ifdef HAVE_VIDEO_WINDOWS
/* A secondary window's surface on egl's config, with the main window's
 * attributes. Bind makes egl->ctx current on it, giving it swap interval
 * 0 when 'interval' is set (once is enough, the interval is the
 * surface's), or on egl->surf for EGL_NO_SURFACE. Free puts the context
 * back on egl->surf first where the surface is current. None of them
 * log. */
EGLSurface egl_window_surface_new(egl_ctx_data_t *egl, void *native_window);
bool egl_window_surface_bind(egl_ctx_data_t *egl, EGLSurface surf,
      bool interval);
bool egl_window_surface_swap(egl_ctx_data_t *egl, EGLSurface surf);
void egl_window_surface_free(egl_ctx_data_t *egl, EGLSurface surf);
#endif

bool egl_get_native_visual_id(egl_ctx_data_t *egl, EGLint *value);

bool egl_get_config_attrib(EGLDisplay dpy, EGLConfig config,
      EGLint attribute, EGLint *value);

void egl_report_error(void);

bool egl_has_config(egl_ctx_data_t *egl);

/* Whether the display has an RGBA16F window config for desktop GL
 * (EGL_EXT_pixel_format_float), as scRGB output needs; with 'apply' it
 * becomes the context's config. */
bool egl_choose_scrgb_config(egl_ctx_data_t *egl, bool apply);

struct gfx_gpu_names;

/* The GPUs a GL GPU index can choose, as menu labels: entry 0 is the
 * implementation's own choice, the rest EGL's hardware devices.
 * NULL where EGL cannot enumerate devices or make a display on one. */
struct gfx_gpu_names *egl_gpu_list_new(void);

/* The device behind entry 'index' of the last list, NULL for entry 0. */
void *egl_gpu_device_at(int index);

/* The DRM card node of entry 'index' (EGL_EXT_device_drm), NULL for
 * entry 0 or a device that does not report one. */
const char *egl_gpu_device_file(int index);

/* The device the next display is made on, NULL for the default; a
 * display the device cannot make falls back to the default. */
void egl_set_display_device(void *device);

/* The next window surface is presented opaque (EGL_EXT_present_opaque)
 * where the display supports it: for a config with alpha the frame
 * does not mean as transparency. */
void egl_set_surface_opaque(bool opaque);

RETRO_END_DECLS

#endif
