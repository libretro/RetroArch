/*  RetroArch - A frontend for libretro.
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

#ifndef _D3D_COMMON_H
#define _D3D_COMMON_H

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#if !defined(__WINRT__) && !defined(_XBOX)

#ifndef HAVE_WINDOW
#define HAVE_WINDOW
#endif

#ifndef HAVE_MONITOR
#define HAVE_MONITOR
#endif

#endif

#include <boolean.h>
#include <stddef.h>
#include <string.h>
#include <gfx/scaler/pixconv.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "../font_driver.h"
#include "../../retroarch.h"
#include "d3d_driver_pacing.h"

RETRO_BEGIN_DECLS

/* D3D8/9 lock pitch belongs to the source. Keep the requested output
 * pitch when the viewport extends past the locked surface. */
static INLINE bool d3d_read_locked_pixels(uint8_t *dst, const void *pixels,
      int pitch, unsigned width, unsigned height, unsigned x, unsigned y,
      unsigned w, unsigned h, bool wide, bool bgrx)
{
   const uint8_t *src = (const uint8_t*)pixels;
   int stride = (int)w * (bgrx ? 4 : 3);

   if (!src || !dst || !w || !h)
      return false;
   if (x >= width || y >= height || w > width - x || h > height - y)
   {
      memset(dst, 0, (size_t)stride * h);
      if (x >= width || y >= height)
         return true;
   }
   if (!bgrx)
   {
      dst += (size_t)(h - 1) * stride;
      stride = -stride;
   }
   if (w > width - x)
      w = width - x;
   if (h > height - y)
      h = height - y;
   src += (ptrdiff_t)y * pitch + (ptrdiff_t)x * (wide ? 4 : 2);
   if (wide)
   {
      if (bgrx && pitch == stride && (int)w * 4 == stride)
         memcpy(dst, src, (size_t)stride * h);
      else if (bgrx)
         conv_copy_32(dst, src, w, h, stride, pitch);
      else
         conv_argb8888_bgr24(dst, src, w, h, stride, pitch);
   }
   else if (bgrx)
      conv_rgb565_argb8888(dst, src, w, h, stride, pitch);
   else
      conv_rgb565_bgr24(dst, src, w, h, stride, pitch);
   return true;
}

typedef struct Vertex
{
   float x, y, z;
   uint32_t color;
   float u, v;
} Vertex;

typedef struct
{
   void *tex;
   void *vert_buf;
   /* The quad last written to vert_buf (valid while vert_sent_ok):
    * the draw locks the buffer only when the quad has changed. */
   Vertex vert_sent[4];
   /* The texture's pixel size, packed. */
   unsigned tex_dims;
   float tex_coords[4];
   float vert_coords[4];
   float alpha_mod;
   bool fullscreen;
   bool enabled;
   bool vert_sent_ok;
} overlay_t;

int32_t d3d_translate_filter(unsigned type);

RETRO_END_DECLS

#endif
