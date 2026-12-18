/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_mix.h).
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

#ifndef __LIBRETRO_SDK_AUDIO_MIX_H__
#define __LIBRETRO_SDK_AUDIO_MIX_H__

#include <retro_common_api.h>

#include <stdint.h>
#include <stddef.h>

RETRO_BEGIN_DECLS

/* SSE2 wherever the whole build has it (all x86-64, MSVC included,
 * and 32-bit x86 built with it), NEON on ARMv8 and ARM builds with
 * it, the C loop elsewhere. AUDIO_MIX_NO_SIMD leaves them out. */
#if !defined(AUDIO_MIX_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64) \
   || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define AUDIO_MIX_HAVE_SSE2 1
#define audio_mix_volume           audio_mix_volume_SSE2

/* Return the vector prefix consumed. A NULL base applies gain alone,
 * including in place when dst == pcm. */
size_t audio_mix_gain_s16_SSE2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16);

void audio_mix_add_s16_SSE2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples);

void audio_mix_volume_SSE2(float *out,
      const float *in, float vol, size_t samples);
#elif !defined(AUDIO_MIX_NO_SIMD) && (defined(__ARM_NEON) \
   || defined(__ARM_NEON__) || defined(_M_ARM64))
#define AUDIO_MIX_HAVE_NEON 1
#define audio_mix_volume           audio_mix_volume_NEON

void audio_mix_volume_NEON(float *out,
      const float *in, float vol, size_t samples);
#else
#define audio_mix_volume           audio_mix_volume_C
#endif

#if defined(AUDIO_MIX_HAVE_SSE2) && (defined(__clang__) || \
      (defined(__GNUC__) && __GNUC__ >= 5) || \
      (defined(_MSC_VER) && _MSC_VER >= 1911 && !defined(_M_ARM64EC)))
#define AUDIO_MIX_HAVE_AVX_TARGET 1
void audio_mix_volume_AVX(float *dst, const float *src, float vol, size_t samples);
void audio_mix_s16_to_float_AVX(float *dst, const int16_t *src,
      float scale, size_t samples);

/* SCE Clang exposes only the intrinsics enabled for the console CPU. */
#if !defined(__SCE__) || defined(__AVX2__)
#define AUDIO_MIX_HAVE_AVX2_TARGET 1
void audio_mix_s16_to_float_AVX2(float *dst, const int16_t *src,
      float scale, size_t samples);

/* Return the samples consumed. A NULL base applies gain alone, including
 * in place when dst == pcm. AVX2 leaves a partial vector to the caller. */
size_t audio_mix_gain_s16_AVX2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16);

#if (defined(__clang__) && __clang_major__ >= 5 && \
      ((!defined(__SCE__) && !defined(_MSC_VER)) || \
       (defined(__AVX512BW__) && defined(__AVX512VL__)))) || \
      (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 7) || \
      (defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1911)
#define AUDIO_MIX_HAVE_AVX512_GAIN 1
void audio_mix_volume_AVX512(float *dst, const float *src, float vol,
      size_t samples);
void audio_mix_add_s16_AVX512(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples);
void audio_mix_s16_to_float_AVX512(float *dst, const int16_t *src,
      float scale, size_t samples);
void audio_mix_clip_AVX512(float *buffer, size_t samples);
size_t audio_mix_gain_s16_AVX512(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16);
#endif

void audio_mix_add_s16_AVX2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples);

#endif /* AUDIO_MIX_HAVE_AVX2_TARGET */
#endif

void audio_mix_volume_C(float *dst, const float *src, float vol, size_t samples);

void audio_mix_clip_C(float *buffer, size_t samples);
#ifdef AUDIO_MIX_HAVE_SSE2
void audio_mix_clip_SSE2(float *buffer, size_t samples);
#endif
#ifdef AUDIO_MIX_HAVE_AVX_TARGET
void audio_mix_clip_AVX(float *buffer, size_t samples);
#endif

RETRO_END_DECLS

#endif
