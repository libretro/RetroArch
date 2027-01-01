/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (dsp_flush.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_DSP_FLUSH_H
#define __LIBRETRO_SDK_DSP_FLUSH_H

#include <retro_inline.h>

/* What a float filter feeds back on itself decays in silence without
 * reaching zero, and the denormals it ends in cost most CPUs dozens of
 * times as much as ordinary numbers, for as long as the silence lasts.
 * State below this magnitude is zero instead: well under audibility and
 * well above the denormals. */
#define DSP_FLUSH_MIN 1.0e-15f

/* NaN passes through. */
static INLINE float dsp_flush(float v)
{
   return (v < DSP_FLUSH_MIN && v > -DSP_FLUSH_MIN) ? 0.0f : v;
}

/* The last two outputs of a biquad, once a call: only when both are
 * that small, so a loud one's zero crossings are left alone. */
static INLINE void dsp_flush_pair(float *a, float *b)
{
   if (dsp_flush(*a) == 0.0f && dsp_flush(*b) == 0.0f)
      *a = *b = 0.0f;
}

#endif
