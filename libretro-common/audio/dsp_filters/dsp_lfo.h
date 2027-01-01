/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (dsp_lfo.h).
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

#ifndef __LIBRETRO_SDK_DSP_LFO_H
#define __LIBRETRO_SDK_DSP_LFO_H

#include <math.h>
#include <retro_inline.h>

/* A sine a step at a time, turned on from the last one instead of asked
 * of the C library for every sample. Doubles hold it to the library's to
 * a float's precision for far longer than one call lasts, and a filter
 * seeks anew at each. */
struct dsp_lfo
{
   double s, c;            /* sine and cosine of where it is */
   double step_s, step_c;  /* and of one step */
};

static INLINE void dsp_lfo_step(struct dsp_lfo *lfo, double radians)
{
   lfo->step_s = sin(radians);
   lfo->step_c = cos(radians);
}

static INLINE void dsp_lfo_seek(struct dsp_lfo *lfo, double radians)
{
   lfo->s = sin(radians);
   lfo->c = cos(radians);
}

/* The sine here, moving on by a step. */
static INLINE double dsp_lfo_next(struct dsp_lfo *lfo)
{
   double at = lfo->s;
   lfo->s    = at * lfo->step_c + lfo->c * lfo->step_s;
   lfo->c    = lfo->c * lfo->step_c - at * lfo->step_s;
   return at;
}

#endif
