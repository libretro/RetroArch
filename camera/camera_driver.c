/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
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

#include <libretro.h>
#include <string/stdstring.h>
#include <compat/strl.h>
#include <features/features_cpu.h>

#include "../configuration.h"
#include "../driver.h"
#include "../list_special.h"
#include "../runloop.h"
#include "../verbosity.h"

#include "camera_driver.h"
#ifdef HAVE_DSHOW_CAMERA
#include "drivers/mf_camera.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_RQR)
#include "../menu/menu_qr.h"
#endif

#if defined(HAVE_FFMPEG) && defined(HAVE_AVFORMAT) && defined(HAVE_AVCODEC) && \
   defined(HAVE_AVDEVICE) && defined(HAVE_AVUTIL) && defined(HAVE_SWSCALE)
/* FFMPEG consists of several libraries, and the camera driver needs most of them.
 * The camera driver uses APIs introduced in avformat 58 (ffmpeg 4.0). */
#include <libavformat/version.h>
#if LIBAVFORMAT_VERSION_MAJOR >= 58
#define HAVE_FFMPEG_CAMERA
#endif
#endif

static void *nullcamera_init(const char *device, uint64_t caps,
      unsigned dims) { return (void*)-1; }
static void nullcamera_free(void *data) { }
static void nullcamera_stop(void *data) { }
static bool nullcamera_start(void *data) { return true; }
static bool nullcamera_poll(void *a,
      retro_camera_frame_raw_framebuffer_t b,
      retro_camera_frame_opengl_texture_t c,
      retro_camera_frame_planar_t d) { return true; }

static camera_driver_t camera_null = {
   nullcamera_init,
   nullcamera_free,
   nullcamera_start,
   nullcamera_stop,
   nullcamera_poll,
   "null",
};

const camera_driver_t *camera_drivers[] = {
#ifdef HAVE_V4L2
   &camera_v4l2,
#endif
#if defined(HAVE_PIPEWIRE) && defined(HAVE_PIPEWIRE_STABLE)
   &camera_pipewire,
#endif
#ifdef __EMSCRIPTEN__
   &camera_rwebcam,
#endif
#ifdef ANDROID
   &camera_android,
#endif
#ifdef HAVE_AVF
   &camera_avfoundation,
#endif
#ifdef HAVE_FFMPEG_CAMERA
   &camera_ffmpeg,
#endif
#ifdef HAVE_DSHOW_CAMERA
   &camera_dshow,
#ifdef HAVE_MF_CAMERA
   &camera_mf,
#endif
#if defined(HAVE_THREADS) && !defined(DISABLE_PS3EYE)
   &camera_ps3eye,
#endif
#endif
   &camera_null,
   NULL,
};

static camera_driver_state_t camera_driver_st;

camera_driver_state_t *camera_state_get_ptr(void)
{
   return &camera_driver_st;
}

/**
 * config_get_camera_driver_options:
 *
 * Get an enumerated list of all camera driver names,
 * separated by '|'.
 *
 * Returns: string listing of all camera driver names,
 * separated by '|'.
 **/
const char *config_get_camera_driver_options(void)
{
   return char_list_new_special(STRING_LIST_CAMERA_DRIVERS, NULL);
}

bool driver_camera_start(void)
{
   camera_driver_state_t *camera_st = &camera_driver_st;
   if (     camera_st
         && camera_st->data
         && camera_st->driver
         && camera_st->driver->start)
   {
      settings_t *settings = config_get_ptr();
      bool camera_allow    = settings->bools.camera_allow;
      if (camera_allow)
      {
         bool ok = camera_st->driver->start(camera_st->data);
         camera_st->running      = ok;
         camera_st->start_failed = !ok;
         /* The bit means "poll this every frame": up only when the
          * driver can be polled and the core gave it somewhere to
          * deliver. Everything the iterate used to re-test lives
          * here, once, at the edge. */
         runloop_frame_work_set(RUNLOOP_WORK_CAMERA,
                  ok
               && camera_st->driver->poll
               && camera_st->cb.caps);
         return ok;
      }

      runloop_msg_queue_push(
            "Camera is explicitly disabled.\n",
            STRLEN_CONST("Camera is explicitly disabled.\n"),
            1, 180, false,
            NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   return true;
}

enum retro_capture_status camera_driver_get_status(void)
{
   camera_driver_state_t *st = &camera_driver_st;
   settings_t *settings      = config_get_ptr();
   if (!settings->bools.camera_allow)
      return RETRO_CAPTURE_STATUS_DENIED;
   if (     st->driver == &camera_null
         || string_is_equal(settings->arrays.camera_driver, "null")
         || st->init_failed)
      return RETRO_CAPTURE_STATUS_NO_DEVICE;
   if (st->start_failed)
      return RETRO_CAPTURE_STATUS_FAILED;
   if (st->running && st->data)
      return RETRO_CAPTURE_STATUS_ACTIVE;
   return RETRO_CAPTURE_STATUS_STOPPED;
}

bool camera_driver_get_frame_info(struct retro_camera_frame_info *info)
{
   camera_driver_state_t *st = &camera_driver_st;
   if (!st->in_core_frame || !info)
      return false;
   *info = st->frame_info;
   return true;
}

/* A frame about to go to the core: what camera_driver_get_frame_info
 * says of it. The drivers hand frames over as they take them from the
 * device, so the time they arrive here stands for the capture time. */
static void camera_frame_begin(camera_driver_state_t *st)
{
   st->frame_info.timestamp_usec = cpu_features_get_time_usec();
   st->frame_info.sequence       = ++st->frame_sequence;
   st->in_core_frame             = true;
}

/* The camera's frames, to the core when this poll is the core's and to
 * an open preview. */
static void RETRO_CALLCONV camera_dispatch_raw(const uint32_t *buf,
      unsigned width, unsigned height, size_t pitch)
{
   camera_driver_state_t *st = &camera_driver_st;
   if (st->forward_core && st->cb.frame_raw_framebuffer)
   {
      camera_frame_begin(st);
      st->cb.frame_raw_framebuffer(buf, width, height, pitch);
      st->in_core_frame = false;
   }
#if defined(HAVE_MENU) && defined(HAVE_RQR)
   if (st->preview_on && st->preview.raw)
      menu_qr_preview(buf, width, height, pitch, false);
#endif
   if (st->preview_on && st->preview.raw)
      st->preview.raw(st->preview.user, buf, width, height, pitch);
}

static void RETRO_CALLCONV camera_dispatch_gl(unsigned texture_id,
      unsigned texture_target, const float *affine)
{
   camera_driver_state_t *st = &camera_driver_st;
   camera_frame_begin(st);
   st->cb.frame_opengl_texture(texture_id, texture_target, affine);
   st->in_core_frame = false;
}

static void RETRO_CALLCONV camera_dispatch_planar(
      const struct retro_camera_planar_frame *f)
{
   camera_driver_state_t *st = &camera_driver_st;
   if (st->forward_core && st->cb.frame_planar)
   {
      camera_frame_begin(st);
      st->cb.frame_planar(f);
      st->in_core_frame = false;
   }
   /* As it came: the sink turns it upright where it is drawn */
#if defined(HAVE_MENU) && defined(HAVE_RQR)
   if (st->preview_on && st->preview.planar && f)
      menu_qr_preview(f->planes[0], f->width, f->height, f->strides[0], true);
#endif
   if (st->preview_on && st->preview.planar)
      st->preview.planar(st->preview.user, f);
}

static void camera_driver_poll_with(camera_driver_state_t *st,
      const camera_driver_t *drv, void *data, bool forward)
{
   st->forward_core = forward;
   drv->poll(data,
           ((forward && st->cb.frame_raw_framebuffer) || st->preview.raw)
         ? camera_dispatch_raw : NULL,
           (forward && st->cb.frame_opengl_texture)
         ? (st->v2 ? camera_dispatch_gl : st->cb.frame_opengl_texture)
         : NULL,
           ((forward && st->cb.frame_planar) || st->preview.planar)
         ? camera_dispatch_planar : NULL);
   st->forward_core = false;
}

void camera_driver_poll(void)
{
   camera_driver_state_t *st = &camera_driver_st;
   /* A v1 core's frames go straight to it; a v2 core's through the
    * dispatchers, which say what each one is */
   if (!st->preview_on && !st->v2)
   {
      st->driver->poll(st->data,
            st->cb.frame_raw_framebuffer,
            st->cb.frame_opengl_texture,
            st->cb.frame_planar);
      return;
   }
   st->core_polled = true;
   camera_driver_poll_with(st, st->driver, st->data, true);
}

void camera_driver_preview_open(const camera_preview_sink_t *sink)
{
   camera_driver_state_t *st = &camera_driver_st;
   st->preview        = *sink;
   st->preview_on     = true;
   st->preview_failed = false;
   st->core_polled    = false;
}

void camera_driver_preview_release(void)
{
   camera_driver_state_t *st = &camera_driver_st;
   if (st->preview_data && st->preview_driver)
   {
      if (st->preview_driver->stop)
         st->preview_driver->stop(st->preview_data);
      if (st->preview_driver->free)
         st->preview_driver->free(st->preview_data);
   }
   st->preview_data   = NULL;
   st->preview_driver = NULL;
}

void camera_driver_preview_close(void)
{
   camera_driver_state_t *st = &camera_driver_st;
   camera_driver_preview_release();
   st->preview.planar = NULL;
   st->preview.raw    = NULL;
   st->preview.user   = NULL;
   st->preview_on     = false;
   st->preview_failed = false;
}

enum camera_preview_state camera_driver_preview_poll(void)
{
   camera_driver_state_t *st = &camera_driver_st;
   settings_t *settings      = config_get_ptr();
   const char *device        = settings->arrays.camera_device;

   if (!st->preview_on)
      return CAMERA_PREVIEW_OFF;
   if (!settings->bools.camera_allow)
   {
      camera_driver_preview_release();
      return CAMERA_PREVIEW_DISALLOWED;
   }

   /* The core's camera is the core's: watched, never started or
    * stopped for it, and polled here only while the runloop is not. */
   if (st->active || st->data)
   {
      camera_driver_preview_release();
      if (!st->data || !st->driver || !st->driver->poll
            || !(runloop_state_get_ptr()->frame_work & RUNLOOP_WORK_CAMERA))
         return CAMERA_PREVIEW_CORE_IDLE;
      if (st->core_polled)
         st->core_polled = false;
      else
         camera_driver_poll_with(st, st->driver, st->data, false);
      return CAMERA_PREVIEW_SHARED;
   }

   /* A changed driver or device choice reopens. */
   if (st->preview_data
         && (  !string_is_equal(st->preview_device, device)
            || !string_is_equal(st->preview_driver->ident,
               settings->arrays.camera_driver)))
   {
      camera_driver_preview_release();
      st->preview_failed = false;
   }

   if (!st->preview_data)
   {
      const camera_driver_t *drv;
      if (st->preview_failed)
         return CAMERA_PREVIEW_FAILED;
      if (!camera_driver_find_driver("camera driver", false)
            || !(drv = st->driver) || !drv->init || !drv->poll)
      {
         st->preview_failed = true;
         return CAMERA_PREVIEW_FAILED;
      }
      strlcpy(st->preview_device, device, sizeof(st->preview_device));
      st->preview_data = drv->init(*device ? device : NULL,
              (UINT64_C(1) << RETRO_CAMERA_BUFFER_PLANAR)
            | (UINT64_C(1) << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER), 0);
      if (!st->preview_data)
      {
         st->preview_failed = true;
         return CAMERA_PREVIEW_FAILED;
      }
      if (drv->start && !drv->start(st->preview_data))
      {
         /* Never started: freed without a stop */
         if (drv->free)
            drv->free(st->preview_data);
         st->preview_data   = NULL;
         st->preview_failed = true;
         return CAMERA_PREVIEW_FAILED;
      }
      st->preview_driver = drv;
   }

   camera_driver_poll_with(st, st->preview_driver, st->preview_data, false);
   return CAMERA_PREVIEW_OWN;
}

void driver_camera_stop(void)
{
   camera_driver_state_t *camera_st = &camera_driver_st;
   if (     camera_st->driver
         && camera_st->driver->stop
         && camera_st->data)
      camera_st->driver->stop(camera_st->data);
   camera_st->running      = false;
   camera_st->start_failed = false;
   runloop_frame_work_set(RUNLOOP_WORK_CAMERA, false);
}

bool camera_driver_find_driver(const char *prefix,
      bool verbosity_enabled)
{
   settings_t *settings         = config_get_ptr();
   camera_driver_state_t
      *camera_st                = &camera_driver_st;
   int i                        = (int)driver_find_index(
         "camera_driver",
         settings->arrays.camera_driver);

   if (i >= 0)
      camera_st->driver = (const camera_driver_t*)camera_drivers[i];
   else
   {
      if (verbosity_enabled)
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\"\n", prefix,
               settings->arrays.camera_driver);
         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; camera_drivers[d]; d++)
         {
            if (camera_drivers[d])
            {
               RARCH_LOG_OUTPUT("\t%s\n", camera_drivers[d]->ident);
            }
         }

         RARCH_WARN("Going to default to first %s...\n", prefix);
      }

      if (!(camera_st->driver = (const camera_driver_t*)camera_drivers[0]))
         return false;
   }
   return true;
}
