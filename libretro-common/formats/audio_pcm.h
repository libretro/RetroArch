/* Copyright  (C) 2010-2024 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_pcm.h).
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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
/* SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_COMMON_AUDIO_PCM_H
#define LIBRETRO_COMMON_AUDIO_PCM_H

#include <stdint.h>
#include <retro_inline.h>

/* Unit-scale float (full scale +-1.0) to s16, the conversion raac
 * applies at its own edge, for the arms whose float arrives at unit
 * scale already (float WAV, AC-3).  A float source can carry anything, including
 * non-finite values, and casting one of those to int is undefined, so
 * pin and saturate before the cast. */
static INLINE int16_t audio_transfer_unit_to_s16(float unit)
{
   float v = unit * 32768.0f;
   if (!(v > -1e9f && v < 1e9f))
      v = 0.0f;
   v += (v >= 0.0f) ? 0.5f : -0.5f;
   if (v >  32767.0f)
      v =  32767.0f;
   if (v < -32768.0f)
      v = -32768.0f;
   return (int16_t)(int)v;
}

#endif
