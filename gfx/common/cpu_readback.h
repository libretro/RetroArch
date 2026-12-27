/*  RetroArch - A frontend for libretro.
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

#ifndef __CPU_READBACK_H
#define __CPU_READBACK_H

#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

#include "../video_driver.h"

/* @vp's part of @src, a top-down image of XRGB8888 words @src_dims large:
 * the words as they lie, top row first, or without @bgrx as BGR24, bottom
 * row first. Black where the viewport is past the image. */
static INLINE void cpu_readback(uint8_t *dst, const struct video_viewport *vp,
      const uint32_t *src, unsigned src_dims, bool bgrx)
{
   int y;
   int vx     = VIDEO_POS_X(vp->pos);
   int vy     = VIDEO_POS_Y(vp->pos);
   int vw     = (int)VIDEO_SCALE_W(vp->dims);
   int vh     = (int)VIDEO_SCALE_H(vp->dims);
   int sw     = (int)VIDEO_SCALE_W(src_dims);
   int sh     = (int)VIDEO_SCALE_H(src_dims);
   size_t bpp = bgrx ? 4 : 3;
   int left   = (vx < 0) ? -vx : 0;
   int right  = (vx + vw > sw) ? sw - vx : vw;

   if (left || right < vw || vy < 0 || vy + vh > sh)
      memset(dst, 0, (size_t)vw * vh * bpp);
   if (right <= left)
      return;
   for (y = 0; y < vh; y++)
   {
      const uint32_t *in;
      uint8_t *out;
      if (vy + y < 0 || vy + y >= sh)
         continue;
      in  = src + (size_t)(vy + y) * sw + vx + left;
      out = dst + ((size_t)(bgrx ? y : vh - 1 - y) * vw + left) * bpp;
      if (bgrx)
         memcpy(out, in, (size_t)(right - left) * 4);
      else
      {
         const uint32_t *end = in + (right - left);
         for (; in < end; in++, out += 3)
         {
            uint32_t px = *in;
            out[0]      = (uint8_t)px;
            out[1]      = (uint8_t)(px >> 8);
            out[2]      = (uint8_t)(px >> 16);
         }
      }
   }
}

#endif
