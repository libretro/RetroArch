/* GL2 and GL3 viewport capture. */
#ifndef RARCH_GL_CAPTURE_H
#define RARCH_GL_CAPTURE_H

#include <stdlib.h>
#include <string.h>
#include <gfx/video_frame.h>
#include <glsym/glsym.h>
#include "../video_defines.h"
#include "../video_driver.h"
#include "gl_hdr_readback.h"

/* Pixel buffers and fences: a screenshot need not be waited for */
#if !defined(HAVE_PSGL) \
   && (!defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)) \
   && defined(GL_PIXEL_PACK_BUFFER) \
   && defined(GL_SYNC_GPU_COMMANDS_COMPLETE)
#define GL_CAPTURE_LATER
#ifdef HAVE_OPENGLES
#include <gfx/scaler/pixconv.h>
/* GLES need not read a float surface as half floats, but does as floats */
#define GL_CAPTURE_HDR_FLOAT
#endif
#ifdef GL_CAPTURE_HDR_FLOAT
#define GL_CAPTURE_HDR_BPP 16
#else
#define GL_CAPTURE_HDR_BPP 8
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#endif
#endif

/* Owned by the caller until the cached frame returns. */
struct gl_capture
{
   uint8_t *buffer;
   unsigned dims;
   bool bgrx;
   bool done;
   /* The scRGB output into this one as RGB48, and not into @buffer. The
    * frame reads it: after its swap the back buffer is undefined. */
   uint16_t *hdr;
   hdr_readback_light_t *light;
#ifdef GL_CAPTURE_LATER
   /* Into a buffer of its own rather than @buffer, which is not waited for */
   struct gl_screenshot *later;
#endif
};

#ifdef GL_CAPTURE_LATER
/* A screenshot under way (read_viewport_begin): a buffer that the GPU
 * copies the frame into, and the fence behind that. It is mapped once the
 * fence is reached, on the context's thread, and stays so for the thread
 * that encodes it. */
struct gl_screenshot
{
   void *driver;
   /* Its context for ours, or back, where a core has one too */
   void (*bind)(void *driver, bool ours);
   uint8_t *rows;
   GLsync sync;
   GLuint pbo;
   unsigned dims;
   /* scRGB in floats: the output's, and not the SDR frame behind it */
   bool hdr;
   bool failed;
};

static void gl_screenshot_capture(struct gl_screenshot *shot,
      int x, int y, unsigned w, unsigned h)
{
   shot->dims = VIDEO_SCALE_PACK(w, h);
   glGenBuffers(1, &shot->pbo);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
   glBufferData(GL_PIXEL_PACK_BUFFER,
         (size_t)w * h * (shot->hdr ? GL_CAPTURE_HDR_BPP : 4), NULL,
         GL_STREAM_READ);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
#ifndef HAVE_OPENGLES
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
#endif
   if (shot->hdr)
#ifdef GL_CAPTURE_HDR_FLOAT
      glReadPixels(x, y, w, h, GL_RGBA, GL_FLOAT, NULL);
#else
      glReadPixels(x, y, w, h, GL_RGBA, GL_HALF_FLOAT, NULL);
#endif
   else
#ifdef HAVE_OPENGLES
      glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
#else
      glReadPixels(x, y, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
#endif
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   shot->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

static bool gl_screenshot_poll(void *handle, bool block)
{
   struct gl_screenshot *shot = (struct gl_screenshot*)handle;
   GLenum status;
   if (shot->rows || shot->failed)
      return true;
   shot->bind(shot->driver, true);
   /* A tenth of a second at a time: it is asked again */
   status = glClientWaitSync(shot->sync, GL_SYNC_FLUSH_COMMANDS_BIT,
         block ? 100000000 : 0);
   if (status != GL_TIMEOUT_EXPIRED)
   {
      if (status != GL_WAIT_FAILED)
      {
         glBindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
#ifdef HAVE_OPENGLES
         /* Written too: its reds and blues change places there */
         shot->rows = (uint8_t*)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
               (size_t)VIDEO_SCALE_AREA(shot->dims)
                  * (shot->hdr ? GL_CAPTURE_HDR_BPP : 4), shot->hdr
               ? GL_MAP_READ_BIT : GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
#else
         shot->rows = (uint8_t*)glMapBuffer(GL_PIXEL_PACK_BUFFER,
               GL_READ_ONLY);
#endif
         glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      }
      shot->failed = !shot->rows;
   }
   shot->bind(shot->driver, false);
   return shot->rows || shot->failed;
}

static const void *gl_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   struct gl_screenshot *shot = (struct gl_screenshot*)handle;
   ptrdiff_t stride           = (ptrdiff_t)VIDEO_SCALE_W(shot->dims) * 4;
   if (!shot->rows)
      return NULL;
#ifdef HAVE_OPENGLES
   conv_argb8888_abgr8888(shot->rows, shot->rows,
         (int)VIDEO_SCALE_W(shot->dims), (int)VIDEO_SCALE_H(shot->dims),
         (int)stride, (int)stride);
#endif
   /* GL's first row is the lowest */
   *pitch = -stride;
   return shot->rows + (VIDEO_SCALE_H(shot->dims) - 1) * stride;
}

static bool gl_screenshot_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   struct gl_screenshot *shot = (struct gl_screenshot*)handle;
   hdr_readback_light_t light = {0};
   unsigned w                 = VIDEO_SCALE_W(shot->dims);
   unsigned h                 = VIDEO_SCALE_H(shot->dims);
   if (!shot->rows)
      return false;
#ifdef GL_CAPTURE_HDR_FLOAT
   {
      unsigned y;
      for (y = 0; y < h; y++)
         hdr_readback_row_float(rgb + (size_t)(h - 1 - y) * w * 3,
               (const float*)shot->rows + (size_t)y * w * 4, w, &light);
   }
#else
   hdr_readback_half_rect(rgb, shot->rows, (size_t)w * 8, w, h, true, &light);
#endif
   hdr_readback_meta_scrgb(meta, &light, w, h);
   return true;
}

static void gl_screenshot_release(void *handle)
{
   struct gl_screenshot *shot = (struct gl_screenshot*)handle;
   shot->bind(shot->driver, true);
   if (shot->sync)
      glDeleteSync(shot->sync);
   if (shot->pbo)
   {
      if (shot->rows)
      {
         glBindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
         glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
         glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      }
      glDeleteBuffers(1, &shot->pbo);
   }
   shot->bind(shot->driver, false);
   free(shot);
}

/* Has the cached frame drawn, @capture the driver's pointer to what it is
 * to be read into. The frame reads the viewport, or not. @hdr: with an
 * scRGB output, and GL 3 or GLES 3 and up. */
static bool gl_screenshot_begin(void *driver, unsigned dims, bool hdr,
      struct gl_capture **capture, void (*bind)(void *driver, bool ours),
      video_readback_t *rb)
{
   struct gl_capture frame;
   struct gl_screenshot *shot;
   if (*capture || !(shot = (struct gl_screenshot*)calloc(1, sizeof(*shot))))
      return false;
   shot->driver = driver;
   shot->bind   = bind;
   shot->hdr    = hdr;
   frame.buffer = NULL;
   frame.dims   = dims;
   frame.bgrx   = true;
   frame.done   = false;
   frame.hdr    = NULL;
   frame.light  = NULL;
   frame.later  = shot;
   bind(driver, true);
   *capture     = &frame;
   video_driver_cached_frame();
   *capture     = NULL;
   bind(driver, false);
   if (!frame.done || !shot->sync)
   {
      gl_screenshot_release(shot);
      return false;
   }
   rb->handle       = shot;
   rb->poll         = gl_screenshot_poll;
   rb->wait         = gl_screenshot_wait;
   rb->wait_hdr     = NULL;
   if (hdr)
   {
      rb->wait      = NULL;
      rb->wait_hdr  = gl_screenshot_wait_hdr;
   }
   rb->release      = gl_screenshot_release;
   rb->dims         = shot->dims;
   rb->holds_driver = true;
   return true;
}
#endif

static INLINE void gl_capture_pixels(struct gl_capture *shot,
      unsigned pos, unsigned dims, unsigned surface)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned w      = width < VIDEO_SCALE_W(surface) ? width : VIDEO_SCALE_W(surface);
   unsigned h      = height < VIDEO_SCALE_H(surface) ? height : VIDEO_SCALE_H(surface);
   int x           = VIDEO_POS_X(pos);
   int y           = VIDEO_POS_Y(pos);

   if (shot->done || dims != shot->dims || !w || !h)
      return;
   if (x < 0)
      x = 0;
   if (y < 0)
      y = 0;

#ifdef GL_CAPTURE_LATER
   if (shot->later)
   {
      gl_screenshot_capture(shot->later, x, y, w, h);
      shot->done = true;
      return;
   }
#endif

#if !defined(HAVE_OPENGLES) && !defined(HAVE_PSGL) && defined(GL_BGR)
   /* Screenshots use packed BGR rows. Recordings retain the viewport
    * stride and black padding even when the surface is smaller. */
   if (shot->bgrx && (w < width || h < height))
      memset(shot->buffer, 0, (size_t)width * height * 4);
   glPixelStorei(GL_PACK_ALIGNMENT, shot->bgrx ? 4 : 1);
   glPixelStorei(GL_PACK_ROW_LENGTH, shot->bgrx ? width : 0);
   glReadPixels(x, y, w, h, shot->bgrx ? GL_BGRA : GL_BGR,
         GL_UNSIGNED_BYTE, shot->buffer);
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
#else
   /* GLES only guarantees RGBA with unsigned bytes. */
   {
      uint8_t *rgba = (uint8_t*)malloc((size_t)w * h * 4);
      if (!rgba)
         return;
      glPixelStorei(GL_PACK_ALIGNMENT, 4);
      glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
      if (shot->bgrx)
         video_frame_copy_to_bgrx(shot->buffer, width, height,
               rgba, w * 4, w, h, true);
      else
         video_frame_convert_rgba_to_bgr(rgba, shot->buffer, w * 4, w * 3, w, h);
      free(rgba);
   }
#endif
   shot->done = true;
}

/* The caller has bound the default framebuffer for reading */
static INLINE void gl_capture_hdr(struct gl_capture *shot,
      const gfx_ctx_driver_t *ctx, int major,
      unsigned pos, unsigned dims, unsigned surface)
{
   unsigned w = VIDEO_SCALE_W(dims) < VIDEO_SCALE_W(surface)
      ? VIDEO_SCALE_W(dims) : VIDEO_SCALE_W(surface);
   unsigned h = VIDEO_SCALE_H(dims) < VIDEO_SCALE_H(surface)
      ? VIDEO_SCALE_H(dims) : VIDEO_SCALE_H(surface);
   int x      = VIDEO_POS_X(pos);
   int y      = VIDEO_POS_Y(pos);

   if (shot->done || dims != shot->dims || !w || !h)
      return;
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
#ifndef HAVE_OPENGLES
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   glReadBuffer(GL_BACK);
#endif
   gl_hdr_readback(ctx, major, shot->hdr, x > 0 ? x : 0, y > 0 ? y : 0,
         w, h, shot->light);
   shot->dims = VIDEO_SCALE_PACK(w, h);
   shot->done = true;
}

#endif
