/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef RARCH_GL_HDR_READBACK_H
#define RARCH_GL_HDR_READBACK_H

#include "hdr_readback.h"

#ifndef HAVE_OPENGLES
/* GL1 may have only the platform GL 1.1 declarations. Resolve the
 * optional desktop query through the active context. */
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE
#define GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE 0x8211
#define GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE 0x8212
#define GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE 0x8213
#define GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE 0x8214
#endif

/* Apple's headers have no name for the calling convention */
#ifndef APIENTRY
#define APIENTRY
#endif

typedef void (APIENTRY *gl_hdr_query_t)(GLenum, GLenum, GLenum, GLint *);

static void gl_read_hdr_half(int x, int y, unsigned w, unsigned h,
      uint16_t *pixels)
{
   glReadPixels(x, y, w, h, GL_RGBA, GL_HALF_FLOAT, pixels);
}

static bool gl_hdr_backbuffer_half(const gfx_ctx_driver_t *ctx)
{
   GLint type = 0, r = 0, g = 0, b = 0;
   gl_hdr_query_t query;
   if (!ctx || !ctx->get_proc_address)
      return false;
   query = (gl_hdr_query_t)ctx->get_proc_address(
         "glGetFramebufferAttachmentParameteriv");
   if (!query)
      return false;
   query(GL_READ_FRAMEBUFFER, GL_BACK_LEFT,
         GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
   if (type != GL_FLOAT)
      return false;
   query(GL_READ_FRAMEBUFFER, GL_BACK_LEFT,
         GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &r);
   query(GL_READ_FRAMEBUFFER, GL_BACK_LEFT,
         GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &g);
   query(GL_READ_FRAMEBUFFER, GL_BACK_LEFT,
         GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &b);
   return r == 16 && g == 16 && b == 16;
}
#endif

static void gl_read_hdr_pixels(int x, int y, unsigned w, unsigned h,
      float *pixels)
{
   glReadPixels(x, y, w, h, GL_RGBA, GL_FLOAT, pixels);
}

/* The caller binds the default read framebuffer and sets tight packing.
 * A compatibility driver can be running on a modern desktop context. */
static void gl_hdr_readback(const gfx_ctx_driver_t *ctx, int major,
      uint16_t *buffer, int x, int y, unsigned w, unsigned h,
      hdr_readback_light_t *light)
{
   unsigned rows = 0;
#ifndef HAVE_OPENGLES
   if (major >= 3 && (size_t)w * h >= HDR_READBACK_HALF_MIN_PIXELS
         && gl_hdr_backbuffer_half(ctx))
      rows = hdr_readback_half_batches(buffer, x, y, w, h, light,
            gl_read_hdr_half);
#else
   (void)ctx;
   (void)major;
#endif
   hdr_readback_float_rect(buffer + (size_t)rows * w * 3, x,
         y + (int)rows, w, h - rows, light, gl_read_hdr_pixels);
}

#endif
