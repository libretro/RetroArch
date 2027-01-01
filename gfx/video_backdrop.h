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

#ifndef __VIDEO_BACKDROP_H
#define __VIDEO_BACKDROP_H

#include <math.h>
#include <boolean.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "video_defines.h"

#define VIDEO_BACKDROP_QUADS_MAX 65

/* One piece of the backdrop: its place in the window, from the top
 * left, and the columns of the image it shows, all in pixels */
struct video_backdrop_quad
{
   int x, y, width, height;
   int src_x, src_width;
};

/* The pieces an image of @image pixels takes in a @window of pixels,
 * into @q[VIDEO_BACKDROP_QUADS_MAX]; returns how many. Inline so that
 * a driver built on its own needs nothing else to link. */
static INLINE unsigned video_backdrop_quads(unsigned window, unsigned image,
      unsigned scale, float zoom, struct video_backdrop_quad *q)
{
   float w      = (float)VIDEO_SCALE_W(window);
   float h      = (float)VIDEO_SCALE_H(window);
   float iw     = (float)VIDEO_SCALE_W(image);
   float ih     = (float)VIDEO_SCALE_H(image);
   float s      = 0.0f;
   float rw     = w;
   float rh     = h;
   float x      = 0.0f;
   unsigned n   = 1;
   unsigned i;

   if (w < 1.0f || h < 1.0f || iw < 1.0f || ih < 1.0f)
      return 0;

   switch (scale)
   {
      case VIDEO_BACKDROP_SCALE_STRETCH:
         break;
      case VIDEO_BACKDROP_SCALE_FIT:
         s = MIN(w / iw, h / ih);
         break;
      case VIDEO_BACKDROP_SCALE_FILL:
         s = MAX(w / iw, h / ih);
         break;
      case VIDEO_BACKDROP_SCALE_MANUAL:
         s = zoom * h / ih;
         break;
      default:
         s = h / ih;
         break;
   }
   if (s > 0.0f)
   {
      rw = MAX(MIN(iw * s, 16383.0f), 1.0f);
      rh = MAX(MIN(ih * s, 16383.0f), 1.0f);
      x  = (w - rw) * 0.5f;
   }

   if (scale == VIDEO_BACKDROP_SCALE_AUTO)
   {
      /* Narrowed so whole copies span the window */
      n = (unsigned)MIN(w / rw, (float)VIDEO_BACKDROP_QUADS_MAX);
      if ((float)n * rw < w - 0.5f)
         n++;
      n  = MIN(n, VIDEO_BACKDROP_QUADS_MAX);
      rw = w / (float)n;
      x  = 0.0f;
   }
   else if (scale == VIDEO_BACKDROP_SCALE_REPEAT && x > 0.0f)
   {
      /* As many copies on each side of the middle one */
      unsigned side = (unsigned)MIN(x / rw,
            (float)(VIDEO_BACKDROP_QUADS_MAX / 2 - 1)) + 1;
      x            -= (float)side * rw;
      n             = side * 2 + 1;
   }

   for (i = 0; i < n; i++)
   {
      int left       = (int)floor(x + (float)i       * rw + 0.5f);
      int right      = (int)floor(x + (float)(i + 1) * rw + 0.5f);
      q[i].x         = left;
      q[i].width     = MAX(right - left, 1);
      q[i].y         = (int)floor((h - rh) * 0.5f + 0.5f);
      q[i].height    = (int)(rh + 0.5f);
      q[i].src_x     = 0;
      q[i].src_width = (int)iw;
   }

   if (scale == VIDEO_BACKDROP_SCALE_SPLIT && x >= 1.0f && iw >= 2.0f)
   {
      /* The halves at the window's edges, the column at the cut
       * stretched between them */
      int half       = (int)(rw * 0.5f);
      int cut        = (int)iw / 2;
      q[1]           = q[2] = q[0];
      q[0].x         = 0;
      q[0].width     = half;
      q[0].src_width = cut;
      q[1].x         = half;
      q[1].width     = (int)w - half * 2;
      q[1].src_x     = cut;
      q[1].src_width = 1;
      q[2].x         = (int)w - half;
      q[2].width     = half;
      q[2].src_x     = cut;
      q[2].src_width = (int)iw - cut;
      n              = 3;
   }
   return n;
}

/* @q as x, y, w, h in [0, 1] of the window, then its texture
 * coordinates the same way. A single column is read at its centre, so
 * it does not blend with the ones beside it. */
static INLINE void video_backdrop_quad_rect(
      const struct video_backdrop_quad *q,
      unsigned window, unsigned image, float *rect)
{
   float w  = (float)VIDEO_SCALE_W(window);
   float h  = (float)VIDEO_SCALE_H(window);
   float iw = (float)VIDEO_SCALE_W(image);
   bool one = q->src_width == 1;
   rect[0]  = (float)q->x      / w;
   rect[1]  = (float)q->y      / h;
   rect[2]  = (float)q->width  / w;
   rect[3]  = (float)q->height / h;
   rect[4]  = ((float)q->src_x + (one ? 0.5f : 0.0f)) / iw;
   rect[5]  = 0.0f;
   rect[6]  = one ? 0.0f : (float)q->src_width / iw;
   rect[7]  = 1.0f;
}

#endif
