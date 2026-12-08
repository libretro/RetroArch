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

/* The backdrop's placement, for the drivers that draw it. Inline so
 * that a driver built on its own needs nothing else to link. */

#ifndef __VIDEO_BACKDROP_H
#define __VIDEO_BACKDROP_H

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "video_driver.h"

/* One quad of the backdrop: where, then which part of the image, as
 * pixels of the target and texture coordinates */
static INLINE float *video_driver_backdrop_quad(float *q, float w, float h,
      float x, float y, float qw, float qh,
      float u, float v, float uw, float vh)
{
   q[0] = x  / w;
   q[1] = y  / h;
   q[2] = qw / w;
   q[3] = qh / h;
   q[4] = u;
   q[5] = v;
   q[6] = uw;
   q[7] = vh;
   return q + 8;
}

/* A split gap from @x, @gw wide: copies of the band @u, @uw of an image
 * drawn @rw wide, or the column at @u stretched when there is no band */
static INLINE float *video_driver_backdrop_gap(float *q, float w, float h,
      float x, float y, float gw, float rh, float rw, float u, float uw,
      unsigned max)
{
   float bw = uw * rw;
   unsigned n, i;

   if (gw <= 0.0f)
      return q;
   if (bw <= 0.0f)
      return video_driver_backdrop_quad(q, w, h, x, y, gw, rh,
            u, 0.0f, 0.0f, 1.0f);
   n = (unsigned)(gw / bw) + 1;
   if (n > max)
   {
      /* Too narrow a band to repeat in the quads there are: widen it */
      n  = max;
      bw = gw / (float)n;
   }
   for (i = 0; i < n && gw > 0.0f; i++)
   {
      float part = MIN(bw, gw);
      q          = video_driver_backdrop_quad(q, w, h, x, y, part, rh,
            u, 0.0f, uw * part / bw, 1.0f);
      x         += part;
      gw        -= part;
   }
   return q;
}

/* Where the backdrop goes in a @width x @height target whose game
 * screen is @vp_x, @vp_y, @vp_w, @vp_h, all from the top left. Returns
 * how many quads @coords (VIDEO_BACKDROP_QUADS_MAX * 8 floats) gets,
 * each as x, y, w, h in [0, 1] of the target, then the part of the
 * image on it the same way; past [0, 1] is where the image repeats. */
static INLINE unsigned video_driver_backdrop_coords(
      const video_frame_info_t *video_info,
      unsigned width, unsigned height, int vp_x, int vp_y,
      unsigned vp_w, unsigned vp_h, float *coords)
{
   float w  = width  ? (float)width  : 1.0f;
   float h  = height ? (float)height : 1.0f;
   float iw = (float)VIDEO_SCALE_W(video_info->backdrop_dims);
   float ih = (float)VIDEO_SCALE_H(video_info->backdrop_dims);
   float rw = w;
   float rh = h;
   float cx = w * 0.5f;
   float cy = h * 0.5f;
   float x, y;

   if (iw > 0.0f && ih > 0.0f)
   {
      float s = 0.0f;
      switch (video_info->backdrop_scale)
      {
         case VIDEO_BACKDROP_SCALE_FIT:
         case VIDEO_BACKDROP_SCALE_AUTO:
            s = MIN(w / iw, h / ih);
            break;
         case VIDEO_BACKDROP_SCALE_FILL:
            s = MAX(w / iw, h / ih);
            break;
         case VIDEO_BACKDROP_SCALE_MANUAL:
            s = video_info->backdrop_zoom * h / ih;
            break;
         case VIDEO_BACKDROP_SCALE_SPLIT:
            s = h / ih;
            break;
         default:
            break;
      }
      if (s > 0.0f)
      {
         rw = iw * s;
         rh = ih * s;
      }
   }

   if (     video_info->backdrop_align == VIDEO_BACKDROP_ALIGN_SCREEN
         && vp_w && vp_h)
   {
      cx = (float)vp_x + (float)vp_w * 0.5f;
      cy = (float)vp_y + (float)vp_h * 0.5f;
   }
   cx += video_info->backdrop_offset_x * w;
   cy += video_info->backdrop_offset_y * h;
   x   = cx - rw * 0.5f;
   y   = cy - rh * 0.5f;

   /* Autoscale: narrowed so whole copies span the window, the first at
    * its left edge; narrower rather than wider, so never cropped */
   if (     video_info->backdrop_scale == VIDEO_BACKDROP_SCALE_AUTO
         && video_info->backdrop_wrap  != VIDEO_BACKDROP_WRAP_NONE
         && rw > 0.0f)
   {
      float n = (float)(int)(w / rw);
      if (n * rw < w - 0.5f)
         n += 1.0f;
      rw = w / MAX(n, 1.0f);
      x  = video_info->backdrop_offset_x * w;
   }

   /* Split: the halves at the window's edges, the gaps between them
    * filled from beside the cut */
   if (     video_info->backdrop_scale == VIDEO_BACKDROP_SCALE_SPLIT
         && rw < w)
   {
      float *q   = coords;
      float c    = MIN(MAX(video_info->backdrop_split_center, 0.0f), 1.0f);
      float r    = MAX(video_info->backdrop_split_repeat, 0.0f);
      float a    = 0.5f - c * 0.5f;
      float b    = 0.5f + c * 0.5f;
      float gw   = (w - rw) * 0.5f;
      float left = cx - w * 0.5f;
      unsigned max = (VIDEO_BACKDROP_QUADS_MAX - 3) / 2;
      float ra   = MIN(r, a);
      float rb   = MIN(r, 1.0f - b);

      q = video_driver_backdrop_quad(q, w, h, left, y, a * rw, rh,
            0.0f, 0.0f, a, 1.0f);
      q = video_driver_backdrop_gap(q, w, h, left + a * rw, y, gw, rh, rw,
            a - ra, ra, max);
      if (c > 0.0f)
         q = video_driver_backdrop_quad(q, w, h, left + a * rw + gw, y,
               c * rw, rh, a, 0.0f, c, 1.0f);
      q = video_driver_backdrop_gap(q, w, h, left + b * rw + gw, y, gw, rh,
            rw, b, rb, max);
      q = video_driver_backdrop_quad(q, w, h, left + b * rw + gw * 2.0f, y,
            (1.0f - b) * rw, rh, b, 0.0f, 1.0f - b, 1.0f);
      return (unsigned)((q - coords) / 8);
   }

   if (     video_info->backdrop_wrap == VIDEO_BACKDROP_WRAP_NONE
         || video_info->backdrop_scale == VIDEO_BACKDROP_SCALE_SPLIT)
      video_driver_backdrop_quad(coords, w, h, x, y, rw, rh,
            0.0f, 0.0f, 1.0f, 1.0f);
   else
      video_driver_backdrop_quad(coords, w, h, 0.0f, 0.0f, w, h,
            -x / rw, -y / rh, w / rw, h / rh);
   return 1;
}

#endif
