/* Synchronous GL2 and GL3 viewport capture. */
#ifndef RARCH_GL_CAPTURE_H
#define RARCH_GL_CAPTURE_H

#include <stdlib.h>
#include <string.h>
#include <gfx/video_frame.h>
#include <glsym/glsym.h>
#include "../video_defines.h"

/* Owned by the caller until the cached frame returns. */
struct gl_capture
{
   uint8_t *buffer;
   unsigned dims;
   bool bgrx;
   bool done;
};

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

#endif
