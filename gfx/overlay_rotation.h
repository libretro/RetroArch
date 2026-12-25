/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_OVERLAY_ROTATION_H
#define GFX_OVERLAY_ROTATION_H

#include <math.h>
#include <retro_inline.h>

/* Rotate a square in image space before applying the viewport scales.
 * GL uses bottom-up Y, Vulkan top-down Y and a different strip order. */
static INLINE void overlay_rotate_quad(float x, float y, float w, float h,
      float radians, float *x0, float *y0, float *x1, float *y1,
      float *x2, float *y2, float *x3, float *y3)
{
   float c = cosf(radians) * 0.5f;
   float s = sinf(radians) * 0.5f;
   x += w * 0.5f;
   y += h * 0.5f;
   *x0 = x - w * (c - s);
   *y0 = y - h * (c + s);
   *x1 = x + w * (c + s);
   *y1 = y - h * (c - s);
   *x2 = x - w * (c + s);
   *y2 = y + h * (c - s);
   *x3 = x + w * (c - s);
   *y3 = y + h * (c + s);
}

#endif
