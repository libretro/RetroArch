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

#include <math.h>
#include <string.h>

/* retro_environment.h spells MSVC's SSE2 target as __SSE2__ */
#include <retro_environment.h>
#include <libretro.h>
#include <audio/conversion/simd.h>
#include <compat/intrinsics.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#include <audio/audio_mix.h>
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
#include <immintrin.h>
static bool upmix_pack_avx2;
#endif
#elif defined(AUDIO_HAVE_NEON)
#include <arm_neon.h>
#elif defined(__ALTIVEC__)
#include <altivec.h>
#endif

#include "audio_upmix.h"
#include "audio_sample_convert.h"

#define UPMIX_LFE_HZ      120.0

bool audio_upmix_simd_enabled;

void audio_upmix_init_simd(uint64_t features)
{
#if defined(__SSE2__)
   audio_upmix_simd_enabled = (features & RETRO_SIMD_SSE2) != 0;
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
   upmix_pack_avx2 = (features & RETRO_SIMD_AVX2) != 0;
#endif
#elif defined(AUDIO_HAVE_NEON)
   audio_upmix_simd_enabled = (features & RETRO_SIMD_NEON) != 0;
#elif defined(__ALTIVEC__)
   audio_upmix_simd_enabled = (features & RETRO_SIMD_VMX) != 0;
#else
   (void)features;
   audio_upmix_simd_enabled = false;
#endif
}

unsigned audio_layout_channels(uint32_t layout)
{
   unsigned n = 0;
   while (layout)
   {
      layout &= layout - 1;
      n++;
   }
   return n;
}

bool audio_layout_supported(uint32_t layout)
{
   return layout == AUDIO_LAYOUT_STEREO
       || layout == AUDIO_LAYOUT_QUAD
       || layout == AUDIO_LAYOUT_5POINT1
       || layout == AUDIO_LAYOUT_5POINT1_SURROUND
       || layout == AUDIO_LAYOUT_7POINT1;
}

#define AUDIO_KNOWN_POSITIONS 0x7FFu

bool audio_layout_known(uint32_t layout)
{
   return layout != 0 && (layout & ~AUDIO_KNOWN_POSITIONS) == 0;
}

bool audio_layout_order(const uint32_t *pos, unsigned n,
      uint32_t *layout, uint8_t *order, bool *identity)
{
   uint32_t mask = 0;
   unsigned k;
   if (!n || n > AUDIO_LAYOUT_ORDER_MAX)
      return false;
   for (k = 0; k < n; k++)
   {
      if (     (pos[k] & (pos[k] - 1u))
            || !audio_layout_known(pos[k])
            || (mask & pos[k]))
         return false;
      mask |= pos[k];
   }
   *identity = true;
   for (k = 0; k < n; k++)
   {
      order[k] = (uint8_t)audio_layout_channels(mask & (pos[k] - 1u));
      if (order[k] != k)
         *identity = false;
   }
   *layout = mask;
   return true;
}

void audio_layout_permute(void *out, const void *in, size_t frames,
      unsigned channels, const uint8_t *order, unsigned sample_bytes)
{
   size_t f;
   unsigned c;
   if (sample_bytes == 4)
   {
      uint32_t       *o = (uint32_t*)out;
      const uint32_t *i = (const uint32_t*)in;
      uint32_t t[AUDIO_LAYOUT_ORDER_MAX] = {0};
      for (f = 0; f < frames; f++, o += channels, i += channels)
      {
         for (c = 0; c < channels; c++)
            t[c] = i[order[c]];
         for (c = 0; c < channels; c++)
            o[c] = t[c];
      }
   }
   else
   {
      uint16_t       *o = (uint16_t*)out;
      const uint16_t *i = (const uint16_t*)in;
      uint16_t t[AUDIO_LAYOUT_ORDER_MAX] = {0};
      for (f = 0; f < frames; f++, o += channels, i += channels)
      {
         for (c = 0; c < channels; c++)
            t[c] = i[order[c]];
         for (c = 0; c < channels; c++)
            o[c] = t[c];
      }
   }
}

/* The fold's gains per position into left and right, in the
 * position's bit order. */
#define DOWNMIX_MINUS_3DB 0.70710678f

static const float downmix_gain_table[11][2] = {
      { 1.0f, 0.0f },              /* FL */
      { 0.0f, 1.0f },              /* FR */
      { DOWNMIX_MINUS_3DB, DOWNMIX_MINUS_3DB },/* FC */
      { 0.0f, 0.0f },              /* LFE: dropped */
      { DOWNMIX_MINUS_3DB, 0.0f },       /* BL */
      { 0.0f, DOWNMIX_MINUS_3DB },       /* BR */
      { DOWNMIX_MINUS_3DB, 0.0f },       /* FLC */
      { 0.0f, DOWNMIX_MINUS_3DB },       /* FRC */
      { 0.5f, 0.5f },              /* BC */
      { DOWNMIX_MINUS_3DB, 0.0f },       /* SL */
      { 0.0f, DOWNMIX_MINUS_3DB }        /* SR */
};

static void downmix_gains(uint32_t layout, float *gl, float *gr, unsigned *nslots)
{
   unsigned n = 0;
   layout &= AUDIO_KNOWN_POSITIONS;
   while (layout)
   {
      unsigned bit = compat_ctz(layout);
      gl[n] = downmix_gain_table[bit][0];
      gr[n] = downmix_gain_table[bit][1];
      n++;
      layout &= layout - 1;
   }
   /* mono: the one channel to both sides at unity */
   if (n == 1)
      gl[0] = gr[0] = 1.0f;
   *nslots = n;
}

/* The scalar forms, which the vector arms follow lane for lane: each
 * output adds the channels' products in channel order, so a pair of
 * frames in a vector gives the scalar result bit for bit wherever the
 * compiler does not fuse the multiply and add. */
static AUDIO_SIMD_BASE void downmix_f32_scalar(float *out, int16_t *pcm, const float *in, size_t frames,
      unsigned n, const float *gl, const float *gr, bool reverse, unsigned stride)
{
   unsigned c;
   size_t f;
   for (f = 0; f < frames; f++)
   {
      size_t o = (reverse ? frames - 1 - f : f) * stride;
      float l = 0.0f, r = 0.0f;
      for (c = 0; c < n; c++)
      {
         l += in[c] * gl[c];
         r += in[c] * gr[c];
      }
      if (pcm)
      {
         pcm[o] = (int16_t)audio_float_to_s16_sat(l);
         pcm[o + 1] = (int16_t)audio_float_to_s16_sat(r);
      }
      else
      {
         out[o] = l;
         out[o + 1] = r;
      }
      in    += n;
   }
}

/* The int16 forms write int16 to @out, or with @outf set float to it:
 * each folded sample as convert_s16_to_float() makes it, the exact
 * widen and one multiply by @factor (gain / 32768). */
static AUDIO_SIMD_BASE void downmix_s16_scalar(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, unsigned n, const int32_t *ql,
      const int32_t *qr, bool reverse, unsigned stride)
{
   unsigned c;
   size_t f;
   for (f = 0; f < frames; f++)
   {
      size_t o = (reverse ? frames - 1 - f : f) * stride;
      int64_t l = 0, r = 0;
      for (c = 0; c < n; c++)
      {
         l += (int64_t)in[c] * ql[c];
         r += (int64_t)in[c] * qr[c];
      }
      l = (l + 16384) >> 15;
      r = (r + 16384) >> 15;
      l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
      r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
      if (outf)
      {
         outf[o]     = (float)l * factor;
         outf[o + 1] = (float)r * factor;
      }
      else
      {
         out[o]      = (int16_t)l;
         out[o + 1]  = (int16_t)r;
      }
      in += n;
   }
}

#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON) || defined(__ALTIVEC__)
/* A SIMD group contains two stereo pairs. Keep the two stores adjacent
 * for packed output or place each directly in the wide ring. */
static INLINE void downmix_store_two(void *dst, const void *pairs,
      unsigned stride, size_t sample)
{
   memcpy(dst, pairs, 2 * sample);
   memcpy((uint8_t*)dst + stride * sample, (const uint8_t*)pairs + 2 * sample,
         2 * sample);
}

#endif

/* Two frames a vector: lanes l0 r0 l1 r1, each channel's sample
 * broadcast against its gains. */
#if defined(__SSE2__)
/* Match the bulk converter's NaN handling and half-away rounding. */
static INLINE __m128i upmix_narrow_four(__m128 input)
{
   __m128 v = _mm_mul_ps(input, _mm_set1_ps(32768.0f));
   __m128 bias;
   __m128i samples;
   /* Floating-point self-comparisons may disappear under fast-math. */
   __m128i magnitude = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(INT32_MAX));
   __m128i nan_mask = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x7f800000));
   bias = _mm_or_ps(_mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(INT32_MIN))),
         _mm_set1_ps(0.5f));
   /* Compute the rounding bias in parallel with the NaN check, then
    * clear NaNs before the floating-point min/max operations. */
   v = _mm_andnot_ps(_mm_castsi128_ps(nan_mask), _mm_add_ps(v, bias));
   v = _mm_min_ps(v, _mm_set1_ps(32767.0f));
   samples = _mm_cvttps_epi32(_mm_max_ps(v, _mm_set1_ps(-32768.0f)));
   return samples;
}

#if !defined(__FAST_MATH__) && !defined(_M_FP_FAST)
static INLINE __m128 downmix_four_channels_sse2(__m128 acc,
      const float *a, const float *b, const __m128 *g)
{
   __m128 x = _mm_loadu_ps(a);
   __m128 y = _mm_loadu_ps(b);
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x00), g[0]));
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x55), g[1]));
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xaa), g[2]));
   return _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xff), g[3]));
}
#endif

static INLINE void downmix_store_f32_sse2(float *out, int16_t *pcm,
      size_t o, unsigned stride, __m128 acc)
{
   if (pcm)
   {
      __m128i samples = upmix_narrow_four(acc);
      __m128i pairs = _mm_packs_epi32(samples, samples);
      downmix_store_two(pcm + o, &pairs, stride, sizeof(int16_t));
   }
   else
      downmix_store_two(out + o, &acc, stride, sizeof(float));
}

#if !defined(__FAST_MATH__) && !defined(_M_FP_FAST)
static INLINE __m128 downmix_six_pair_sse2(const float *in, const __m128 *g, bool reverse)
{
   /* Two frames fill three vectors. The middle vector holds the
    * last pair of frame A and the first pair of frame B. */
   __m128 a = _mm_loadu_ps(in);
   __m128 b = _mm_loadu_ps(in + 4);
   __m128 c = _mm_loadu_ps(in + 8);
   __m128 acc = _mm_setzero_ps();
   if (reverse)
   {
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(b, a, 0x0a), g[0]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(b, a, 0x5f), g[1]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(c, a, 0xa0), g[2]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(c, a, 0xf5), g[3]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(c, b, 0x0a), g[4]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(c, b, 0x5f), g[5]));
   }
   else
   {
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(a, b, 0xa0), g[0]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(a, b, 0xf5), g[1]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(a, c, 0x0a), g[2]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(a, c, 0x5f), g[3]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(b, c, 0xa0), g[4]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(b, c, 0xf5), g[5]));
   }
   return acc;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_six_pcm_sse2(int16_t *pcm, const float *in,
      size_t frames, const __m128 *g, bool reverse)
{
   size_t f = 0;
   /* Pack two pairs per store. Rewind reverses both the pair order
    * and the frames within each pair. */
   for (; f + 4 <= frames; f += 4, in += 24)
   {
      size_t o = (reverse ? frames - f - 4 : f) * 2;
      __m128i a = upmix_narrow_four(downmix_six_pair_sse2(in, g, reverse));
      __m128i b = upmix_narrow_four(downmix_six_pair_sse2(in + 12, g, reverse));
      _mm_storeu_si128((__m128i*)(pcm + o),
            reverse ? _mm_packs_epi32(b, a) : _mm_packs_epi32(a, b));
   }
   if (frames - f >= 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * 2;
      __m128 acc = downmix_six_pair_sse2(in, g, reverse);
      downmix_store_f32_sse2(NULL, pcm, o, 2, acc);
      f += 2;
   }
   return f;
}

/* Keep the six-channel loop separate to limit register pressure in
 * the other channel counts. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_six_f32_sse2(float *out, int16_t *pcm, const float *in,
      size_t frames, const __m128 *__restrict g, bool reverse, unsigned stride)
{
   size_t f;
   for (f = 0; f + 2 <= frames; f += 2, in += 12)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128 acc = downmix_six_pair_sse2(in, g, reverse);
      downmix_store_f32_sse2(out, pcm, o, stride, acc);
   }
   return f;
}

static INLINE __m128 downmix_seven_pair_sse2(const float *a, const float *b,
      const __m128 *g)
{
   __m128 acc = downmix_four_channels_sse2(_mm_setzero_ps(), a, b, g);
   /* Overlap channel four to keep both loads within their frames. */
   __m128 x = _mm_loadu_ps(a + 3);
   __m128 y = _mm_loadu_ps(b + 3);
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x55), g[4]));
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xaa), g[5]));
   acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xff), g[6]));
   return acc;
}

static INLINE __m128 downmix_small_pair_sse2(const float *a, const float *b,
      const __m128 *g, unsigned n, bool reverse)
{
   __m128 acc = _mm_setzero_ps();
   __m128 xy;
   if (n == 2)
   {
      /* Both frames fit in one load. Select the frame order while
       * broadcasting each speaker to its two output lanes. */
      xy = _mm_loadu_ps(reverse ? b : a);
      if (reverse)
      {
         acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(xy, xy, 0x0a), g[0]));
         return _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(xy, xy, 0x5f), g[1]));
      }
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(xy, xy, 0xa0), g[0]));
      return _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(xy, xy, 0xf5), g[1]));
   }
   if (n == 3)
   {
      /* Overlap the loads within the six samples. The later frame
       * starts in lane one of its vector, including during rewind. */
      __m128 x = _mm_loadu_ps(a - (reverse ? 1 : 0));
      __m128 y = _mm_loadu_ps(b - (reverse ? 0 : 1));
      if (reverse)
      {
         acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x05), g[0]));
         acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x5a), g[1]));
         return _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xaf), g[2]));
      }
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0x50), g[0]));
      acc = _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xa5), g[1]));
      return _mm_add_ps(acc, _mm_mul_ps(_mm_shuffle_ps(x, y, 0xfa), g[2]));
   }
   acc = downmix_four_channels_sse2(acc, a, b, g);
   if (n == 4)
      return acc;
   /* Load through the fifth sample and broadcast it in one shuffle. */
   xy = _mm_shuffle_ps(_mm_loadu_ps(a + 1), _mm_loadu_ps(b + 1), 0xff);
   return _mm_add_ps(acc, _mm_mul_ps(xy, g[4]));
}

static INLINE size_t downmix_small_pcm_sse2(int16_t *pcm, const float *in,
      size_t frames, const __m128 *g, bool reverse, unsigned n)
{
   size_t first = reverse ? n : 0;
   size_t second = reverse ? 0 : n;
   size_t f = 0;
   /* Pack two pairs per store. Rewind reverses both the pair order
    * and the frames within each pair. */
   for (; f + 4 <= frames; f += 4, in += 4 * n)
   {
      size_t o = (reverse ? frames - f - 4 : f) * 2;
      __m128i a = upmix_narrow_four(downmix_small_pair_sse2(
            in + first, in + second, g, n, reverse));
      __m128i b = upmix_narrow_four(downmix_small_pair_sse2(
            in + first + 2 * n, in + second + 2 * n, g, n, reverse));
      _mm_storeu_si128((__m128i*)(pcm + o),
            reverse ? _mm_packs_epi32(b, a) : _mm_packs_epi32(a, b));
   }
   if (frames - f >= 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * 2;
      __m128 acc = downmix_small_pair_sse2(in + first, in + second, g, n, reverse);
      __m128i samples = upmix_narrow_four(acc);
      _mm_storel_epi64((__m128i*)(pcm + o), _mm_packs_epi32(samples, samples));
      f += 2;
   }
   return f;
}

/* Specialize the frame width at each call site. */
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE size_t downmix_small_sse2(float *out, int16_t *pcm,
      const float *in, size_t frames, const __m128 *g, bool reverse,
      unsigned stride, unsigned n)
{
   size_t first = reverse ? n : 0;
   size_t second = reverse ? 0 : n;
   size_t f = 0;
   if (pcm && stride == 2)
      return downmix_small_pcm_sse2(pcm, in, frames, g, reverse, n);
   if (!pcm)
   {
      size_t o = reverse && frames >= 2 ? (frames - 2) * stride : 0;
      size_t step = 2 * (size_t)stride;
      if (reverse)
         step = 0 - step;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
      for (; f + 2 <= frames; f += 2, in += 2 * n, o += step)
      {
         __m128 acc = downmix_small_pair_sse2(in + first, in + second, g, n, reverse);
         downmix_store_two(out + o, &acc, stride, sizeof(float));
      }
      return f;
   }
   for (; f + 2 <= frames; f += 2, in += 2 * n)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128 acc = downmix_small_pair_sse2(in + first, in + second, g, n, reverse);
      downmix_store_f32_sse2(out, pcm, o, stride, acc);
   }
   return f;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_seven_pcm_sse2(int16_t *pcm, const float *in,
      size_t frames, const __m128 *g, bool reverse)
{
   size_t first = reverse ? 7 : 0;
   size_t second = reverse ? 0 : 7;
   size_t f = 0;
   /* Pack two pairs per store. Rewind reverses both the pair order
    * and the frames within each pair. */
   for (; f + 4 <= frames; f += 4, in += 28)
   {
      size_t o = (reverse ? frames - f - 4 : f) * 2;
      __m128i a = upmix_narrow_four(downmix_seven_pair_sse2(
            in + first, in + second, g));
      __m128i b = upmix_narrow_four(downmix_seven_pair_sse2(
            in + first + 14, in + second + 14, g));
      _mm_storeu_si128((__m128i*)(pcm + o),
            reverse ? _mm_packs_epi32(b, a) : _mm_packs_epi32(a, b));
   }
   if (frames - f >= 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * 2;
      __m128 acc = downmix_seven_pair_sse2(in + first, in + second, g);
      __m128i samples = upmix_narrow_four(acc);
      _mm_storel_epi64((__m128i*)(pcm + o), _mm_packs_epi32(samples, samples));
      f += 2;
   }
   return f;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_seven_f32_sse2(float *out, const float *in,
      size_t frames, const __m128 *__restrict g, bool reverse, unsigned stride)
{
   size_t first = reverse ? 7 : 0;
   size_t second = reverse ? 0 : 7;
   size_t f;
   size_t o = reverse && frames >= 2 ? (frames - 2) * stride : 0;
   size_t step = 2 * (size_t)stride;
   if (reverse)
      step = 0 - step;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
   for (f = 0; f + 2 <= frames; f += 2, in += 14, o += step)
   {
      __m128 acc = downmix_seven_pair_sse2(in + first, in + second, g);
      downmix_store_two(out + o, &acc, stride, sizeof(float));
   }
   return f;
}

/* Narrow two frame pairs together for one packed store. */
static INLINE __m128i downmix_eight_pcm_pair(const float *a, const float *b,
      const __m128 *g)
{
   __m128 acc = downmix_four_channels_sse2(_mm_setzero_ps(), a, b, g);
   return upmix_narrow_four(downmix_four_channels_sse2(acc, a + 4, b + 4, g + 4));
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_eight_pcm_sse2(int16_t *pcm, const float *in,
      size_t frames, const __m128 *g, bool reverse)
{
   size_t first  = reverse ? 24 : 0;
   size_t second = reverse ? 16 : 8;
   size_t third  = reverse ? 8 : 16;
   size_t fourth = reverse ? 0 : 24;
   size_t f;
   for (f = 0; f + 4 <= frames; f += 4, in += 32)
   {
      size_t o = (reverse ? frames - f - 4 : f) * 2;
      __m128i lo = downmix_eight_pcm_pair(in + first, in + second, g);
      __m128i hi = downmix_eight_pcm_pair(in + third, in + fourth, g);
      _mm_storeu_si128((__m128i*)(pcm + o), _mm_packs_epi32(lo, hi));
   }
   return f;
}

/* Rewind always writes packed pairs. Read the second frame first
 * and step back through the output without a per-pair format check. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_reverse_eight_f32_sse2(float *out, const float *in,
      size_t frames, const __m128 *__restrict g)
{
   size_t f;
   /* Reduce sensitivity to loop alignment on GCC. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
   for (f = 0; f + 2 <= frames; f += 2, in += 16)
   {
      __m128 acc = downmix_four_channels_sse2(_mm_setzero_ps(), in + 8, in, g);
      acc = downmix_four_channels_sse2(acc, in + 12, in + 4, g + 4);
      _mm_storeu_ps(out + 2 * (frames - f - 2), acc);
   }
   return f;
}

/* Forward float output needs neither reversal nor PCM conversion. Keep
 * this loop separate so the local gain table can stay in registers.
 * Only the gains are disjoint by construction. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static size_t downmix_forward_f32_sse2(float *out, const float *in,
      size_t frames, const __m128 *__restrict g, unsigned stride, unsigned n)
{
   size_t f;
   if (n == 6)
   {
      /* Two iterations reduce sensitivity to loop alignment on GCC. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
      for (f = 0; f + 2 <= frames; f += 2, in += 12, out += 2 * stride)
      {
         __m128 acc = downmix_six_pair_sse2(in, g, false);
         downmix_store_two(out, &acc, stride, sizeof(float));
      }
      return f;
   }
   for (f = 0; f + 2 <= frames; f += 2, in += 16, out += 2 * stride)
   {
      __m128 acc = downmix_four_channels_sse2(_mm_setzero_ps(), in, in + 8, g);
      acc = downmix_four_channels_sse2(acc, in + 4, in + 12, g + 4);
      downmix_store_two(out, &acc, stride, sizeof(float));
   }
   return f;
}
#endif

static size_t downmix_f32_simd(float *out, int16_t *pcm, const float *in, size_t frames,
      unsigned n, const float *gl, const float *gr, bool reverse, unsigned stride)
{
   size_t first = reverse ? n : 0;
   size_t second = reverse ? 0 : n;
   __m128 g[11];
   unsigned c;
   size_t f = 0;
   /* Mono feeds both fronts at unity. Convert four samples once before
    * duplicating them, retaining the zero accumulator for signed zero. */
   if (n == 1)
   {
      for (f = 0; f + 4 <= frames; f += 4)
      {
         size_t o = (reverse ? frames - f - 4 : f) * stride;
         __m128 v = _mm_add_ps(_mm_setzero_ps(), _mm_loadu_ps(in + f));
         if (reverse)
            v = _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 1, 2, 3));
         if (pcm)
         {
            __m128i samples = upmix_narrow_four(v);
            __m128i packed = _mm_packs_epi32(samples, samples);
            __m128i pairs = _mm_unpacklo_epi16(packed, packed);
            if (stride == 2)
               _mm_storeu_si128((__m128i*)(pcm + o), pairs);
            else
            {
               __m128i last = _mm_srli_si128(pairs, 8);
               downmix_store_two(pcm + o, &pairs, stride, sizeof(int16_t));
               downmix_store_two(pcm + o + 2 * stride, &last, stride, sizeof(int16_t));
            }
         }
         else
         {
            __m128 lo = _mm_unpacklo_ps(v, v);
            __m128 hi = _mm_unpackhi_ps(v, v);
            if (stride == 2)
            {
               _mm_storeu_ps(out + o, lo);
               _mm_storeu_ps(out + o + 4, hi);
            }
            else
            {
               downmix_store_two(out + o, &lo, stride, sizeof(float));
               downmix_store_two(out + o + 2 * stride, &hi, stride, sizeof(float));
            }
         }
      }
      /* Keep the same two-frame and scalar tails as the general fold. */
      if (frames - f < 2)
         return f;
      first += f;
      second += f;
   }
   for (c = 0; c < n; c++)
      g[c] = _mm_setr_ps(gl[c], gr[c], gl[c], gr[c]);
#if !defined(__FAST_MATH__) && !defined(_M_FP_FAST)
   /* Load whole frames in groups of four samples. Keep zero-weight products
    * for nonfinite samples. Under fast-math the unrolled additions
    * can be reassociated, so retain the original SIMD loop there. */
   if (n == 2)
      return downmix_small_sse2(out, pcm, in, frames, g, reverse, stride, 2);
   if (n == 3 && !pcm && !reverse)
   {
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 4
#endif
      for (; f + 2 <= frames; f += 2, in += 6)
      {
         __m128 acc = downmix_small_pair_sse2(in, in + 3, g, 3, false);
         downmix_store_two(out + f * stride, &acc, stride, sizeof(float));
      }
      return f;
   }
   if (n == 3)
      return downmix_small_sse2(out, pcm, in, frames, g, reverse, stride, 3);
   if ((n == 6 || n == 8) && !pcm && !reverse)
      return downmix_forward_f32_sse2(out, in, frames, g, stride, n);
   if (n == 8 && !pcm && reverse && stride == 2)
      return downmix_reverse_eight_f32_sse2(out, in, frames, g);
   if (n == 4)
      return downmix_small_sse2(out, pcm, in, frames, g, reverse, stride, 4);
   if (n == 5)
      return downmix_small_sse2(out, pcm, in, frames, g, reverse, stride, 5);
   if (n == 8 && pcm && stride == 2 && frames >= 4)
   {
      f = downmix_eight_pcm_sse2(pcm, in, frames, g, reverse);
      in += 8 * f;
   }
   if (n == 8)
   {
      for (; f + 2 <= frames; f += 2, in += 2 * n)
      {
         size_t o = (reverse ? frames - f - 2 : f) * stride;
         __m128 acc = downmix_four_channels_sse2(_mm_setzero_ps(),
               in + first, in + second, g);
         acc = downmix_four_channels_sse2(acc,
               in + first + 4, in + second + 4, g + 4);
         downmix_store_f32_sse2(out, pcm, o, stride, acc);
      }
      return f;
   }
   if (n == 6)
   {
      if (pcm && stride == 2)
         return downmix_six_pcm_sse2(pcm, in, frames, g, reverse);
      return downmix_six_f32_sse2(out, pcm, in, frames, g, reverse, stride);
   }
   if (n == 7)
   {
      if (pcm && stride == 2)
         return downmix_seven_pcm_sse2(pcm, in, frames, g, reverse);
      if (!pcm)
         return downmix_seven_f32_sse2(out, in, frames, g, reverse, stride);
      for (; f + 2 <= frames; f += 2, in += 14)
      {
         size_t o = (reverse ? frames - f - 2 : f) * stride;
         __m128 acc = downmix_seven_pair_sse2(in + first, in + second, g);
         downmix_store_f32_sse2(NULL, pcm, o, stride, acc);
      }
      return f;
   }
#endif
   for (; f + 2 <= frames; f += 2)
   {
      const float *a = in + first;
      const float *b = in + second;
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128 acc     = _mm_setzero_ps();
      for (c = 0; c < n; c++)
      {
         __m128 ab = _mm_unpacklo_ps(_mm_load_ss(a + c), _mm_load_ss(b + c));
         acc = _mm_add_ps(acc, _mm_mul_ps(_mm_unpacklo_ps(ab, ab), g[c]));
      }
      downmix_store_f32_sse2(out, pcm, o, stride, acc);
      first += 2 * n;
      second += 2 * n;
   }
   return f;
}

/* Quad has one unity front and one attenuated rear per side. The
 * integral front can be added after Q15 rounding, so neither the
 * multiply nor the rounding bias needs a 64-bit accumulator. */
static size_t downmix_quad_s16_sse2(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, int32_t rear_gain, bool reverse,
      unsigned stride)
{
   /* PMADDWD computes rear * gain + 16384 * 1 in each lane. */
   const __m128i gain = _mm_set1_epi32(rear_gain | (1 << 16));
   const __m128i half = _mm_set1_epi16(16384);
   const __m128 scale = _mm_set1_ps(factor);
   size_t f;
   for (f = 0; f + 4 <= frames; f += 4, in += 16)
   {
      size_t o = (reverse ? frames - f - 4 : f) * stride;
      __m128 a = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)in));
      __m128 b = _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(in + 8)));
      __m128i front = _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
      __m128i rear = _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
      __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi16(rear, half), gain);
      __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi16(rear, half), gain);
      __m128i pairs;
      lo = _mm_srai_epi32(lo, 15);
      hi = _mm_srai_epi32(hi, 15);
      pairs = _mm_adds_epi16(front, _mm_packs_epi32(lo, hi));
      if (reverse)
         pairs = _mm_shuffle_epi32(pairs, _MM_SHUFFLE(0, 1, 2, 3));
      if (outf)
      {
         __m128 x = _mm_mul_ps(scale, _mm_cvtepi32_ps(
               _mm_srai_epi32(_mm_unpacklo_epi16(pairs, pairs), 16)));
         __m128 y = _mm_mul_ps(scale, _mm_cvtepi32_ps(
               _mm_srai_epi32(_mm_unpackhi_epi16(pairs, pairs), 16)));
         downmix_store_two(outf + o, &x, stride, sizeof(float));
         downmix_store_two(outf + o + 2 * stride, &y, stride, sizeof(float));
      }
      else if (stride == 2)
         _mm_storeu_si128((__m128i*)(out + o), pairs);
      else
      {
         __m128i last = _mm_srli_si128(pairs, 8);
         downmix_store_two(out + o, &pairs, stride, sizeof(int16_t));
         downmix_store_two(out + o + 2 * stride, &last, stride, sizeof(int16_t));
      }
   }
   return f;
}

static INLINE void downmix_store_pcm_sse2(int16_t *out, float *outf,
      size_t o, unsigned stride, bool reverse, __m128 scale, __m128i mix)
{
   __m128i pairs;
   pairs = _mm_packs_epi32(mix, mix);
   if (reverse)
      pairs = _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1));
   if (outf)
   {
      __m128 v = _mm_mul_ps(scale, _mm_cvtepi32_ps(
            _mm_srai_epi32(_mm_unpacklo_epi16(pairs, pairs), 16)));
      downmix_store_two(outf + o, &v, stride, sizeof(float));
   }
   else
      downmix_store_two(out + o, &pairs, stride, sizeof(int16_t));
}

/* Two overlapping loads cover FL FR C fl fr c. Duplicate each center
 * and round its Q15 contribution before adding the unity fronts. */
static size_t downmix_30_s16_sse2(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, int32_t gain, bool reverse,
      unsigned stride)
{
   const __m128i weight = _mm_set1_epi32(gain | (1 << 16));
   const __m128i half = _mm_set1_epi16(16384);
   const __m128 scale = _mm_set1_ps(factor);
   size_t f;
   for (f = 0; f + 2 <= frames; f += 2, in += 6)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128i a = _mm_loadl_epi64((const __m128i*)in);
      __m128i b = _mm_loadl_epi64((const __m128i*)(in + 2));
      __m128i front = _mm_unpacklo_epi32(a, _mm_srli_epi64(b, 16));
      __m128i center = _mm_shufflelo_epi16(b, _MM_SHUFFLE(3, 3, 0, 0));
      __m128i mix = _mm_madd_epi16(_mm_unpacklo_epi16(center, half), weight);
      front = _mm_srai_epi32(_mm_unpacklo_epi16(front, front), 16);
      mix = _mm_add_epi32(front, _mm_srai_epi32(mix, 15));
      downmix_store_pcm_sse2(out, outf, o, stride, reverse, scale, mix);
   }
   return f;
}

/* Back and side 5.0 use the same gains as 5.1 without the LFE slot.
 * The overlapping loads end at the last sample of the second frame. */
static size_t downmix_50_s16_sse2(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, int32_t gain, bool reverse,
      unsigned stride)
{
   const __m128i weights = _mm_set1_epi16((int16_t)gain);
   const __m128i half = _mm_set1_epi32(16384);
   const __m128 scale = _mm_set1_ps(factor);
   size_t f;
   for (f = 0; f + 2 <= frames; f += 2, in += 10)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128i a = _mm_loadu_si128((const __m128i*)in);
      __m128i b = _mm_loadu_si128((const __m128i*)(in + 2));
      __m128i front = _mm_unpacklo_epi32(a, _mm_srli_si128(a, 10));
      /* b holds C SL SR fl | fr c sl sr. */
      __m128i mix = _mm_shufflelo_epi16(b, _MM_SHUFFLE(2, 0, 1, 0));
      mix = _mm_shufflehi_epi16(mix, _MM_SHUFFLE(3, 1, 2, 1));
      mix = _mm_add_epi32(_mm_madd_epi16(mix, weights), half);
      front = _mm_srai_epi32(_mm_unpacklo_epi16(front, front), 16);
      mix = _mm_add_epi32(front, _mm_srai_epi32(mix, 15));
      downmix_store_pcm_sse2(out, outf, o, stride, reverse, scale, mix);
   }
   return f;
}

/* Both 5.1 layouts store FL, FR, center, LFE and a surround pair.
 * Center and surround have the same Q15 gain. Their two products plus
 * rounding fit in 32 bits. Add the unity front before saturating. */
static size_t downmix_51_s16_sse2(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, int32_t gain, bool reverse,
      unsigned stride)
{
   const __m128i weights = _mm_set1_epi16((int16_t)gain);
   const __m128i half = _mm_set1_epi32(16384);
   const __m128 scale = _mm_set1_ps(factor);
   size_t f;
   for (f = 0; f + 2 <= frames; f += 2, in += 12)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128i a = _mm_loadu_si128((const __m128i*)in);
      __m128i b = _mm_loadl_epi64((const __m128i*)(in + 8));
      __m128i front;
      __m128i mix = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a),
               _mm_castsi128_ps(b), _MM_SHUFFLE(1, 0, 2, 1)));
      /* Interleave each center twice with its left and right surround. */
      mix = _mm_shufflelo_epi16(mix, _MM_SHUFFLE(3, 0, 2, 0));
      mix = _mm_shufflehi_epi16(mix, _MM_SHUFFLE(3, 0, 2, 0));
      mix = _mm_add_epi32(_mm_madd_epi16(mix, weights), half);
      front = _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 0, 3, 0));
      front = _mm_srai_epi32(_mm_unpacklo_epi16(front, front), 16);
      mix = _mm_add_epi32(front, _mm_srai_epi32(mix, 15));
      downmix_store_pcm_sse2(out, outf, o, stride, reverse, scale, mix);
   }
   return f;
}

/* Three weighted channels per side can overflow Q15 accumulation.
 * The -3 dB coefficient is even (23170), so Q14 is exact and the
 * magnitude including rounding is at most 3 * 32768 * 11585 + 8192. */
static INLINE size_t downmix_seven_s16_sse2(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, int32_t gain, bool reverse,
      unsigned stride, bool lfe)
{
   const __m128i weights = _mm_set1_epi16((int16_t)(gain >> 1));
   const __m128i side_gain = _mm_set1_epi32((gain >> 1) | (1 << 16));
   const __m128i half = _mm_set1_epi16(8192);
   const __m128 scale = _mm_set1_ps(factor);
   size_t f;
   for (f = 0; f + 2 <= frames; f += 2, in += lfe ? 16 : 14)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128i a = _mm_loadu_si128((const __m128i*)in);
      __m128i b = _mm_loadu_si128((const __m128i*)(in + (lfe ? 8 : 6)));
      __m128i front, sides, mix;
      /* For 7.0 the loads overlap by two samples. Align the surrounds
       * in both high halves, leaving center in slot 3 instead of 2. */
      front = _mm_unpacklo_epi32(a, lfe ? b : _mm_srli_si128(b, 2));
      if (!lfe)
         a = _mm_slli_si128(a, 2);
      sides = _mm_unpackhi_epi32(a, b);
      mix = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a),
               _mm_castsi128_ps(b), _MM_SHUFFLE(2, 1, 2, 1)));
      /* Pair center with each back channel, skipping LFE. */
      if (lfe)
      {
         mix = _mm_shufflelo_epi16(mix, _MM_SHUFFLE(3, 0, 2, 0));
         mix = _mm_shufflehi_epi16(mix, _MM_SHUFFLE(3, 0, 2, 0));
      }
      else
      {
         mix = _mm_shufflelo_epi16(mix, _MM_SHUFFLE(3, 1, 2, 1));
         mix = _mm_shufflehi_epi16(mix, _MM_SHUFFLE(3, 1, 2, 1));
      }
      mix = _mm_madd_epi16(mix, weights);
      sides = _mm_madd_epi16(_mm_unpackhi_epi16(sides, half), side_gain);
      front = _mm_srai_epi32(_mm_unpacklo_epi16(front, front), 16);
      mix = _mm_add_epi32(front, _mm_srai_epi32(_mm_add_epi32(mix, sides), 14));
      downmix_store_pcm_sse2(out, outf, o, stride, reverse, scale, mix);
   }
   return f;
}

/* Negated Q15 gains represent unity exactly as -32768. Each side
 * has at most one unity gain, so two products fit in a signed dword.
 * Subtract each pair in 64 bits before rounding and saturating. */
static size_t downmix_s16_simd(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, unsigned n, const int32_t *ql,
      const int32_t *qr, bool reverse, unsigned stride)
{
   size_t first = reverse ? n : 0;
   size_t second = reverse ? 0 : n;
   __m128i g[6];
   const __m128i half = _mm_set_epi32(0, 16384, 0, 16384);
   const __m128 factor4 = _mm_set1_ps(factor);
   unsigned c;
   size_t f;
   for (c = 0; c < n; c += 2)
   {
      int16_t la = (int16_t)-ql[c], ra = (int16_t)-qr[c];
      int16_t lb = c + 1 < n ? (int16_t)-ql[c + 1] : 0;
      int16_t rb = c + 1 < n ? (int16_t)-qr[c + 1] : 0;
      g[c / 2] = _mm_setr_epi16(la, lb, ra, rb, la, lb, ra, rb);
   }
   for (f = 0; f + 2 <= frames; f += 2)
   {
      const int16_t *a = in + first;
      const int16_t *b = in + second;
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      __m128i lo       = half;
      __m128i hi       = half;
      __m128i sat;
      for (c = 0; c < n; c += 2)
      {
         int32_t x, y;
         __m128i v, p, sign;
         if (c + 1 < n)
         {
            memcpy(&x, a + c, sizeof(x));
            memcpy(&y, b + c, sizeof(y));
         }
         else
         {
            x = a[c];
            y = b[c];
         }
         v = _mm_set_epi32(y, y, x, x);
         p = _mm_madd_epi16(v, g[c / 2]);
         sign = _mm_srai_epi32(p, 31);
         lo = _mm_sub_epi64(lo, _mm_unpacklo_epi32(p, sign));
         hi = _mm_sub_epi64(hi, _mm_unpackhi_epi32(p, sign));
      }
      /* The sums are under 2^34, so the shifted value is in the low
       * dword of each lane whichever way the shift fills; the saturating
       * pack is the clamp. */
      lo  = _mm_shuffle_epi32(_mm_srli_epi64(lo, 15), _MM_SHUFFLE(3, 1, 2, 0));
      hi  = _mm_shuffle_epi32(_mm_srli_epi64(hi, 15), _MM_SHUFFLE(3, 1, 2, 0));
      sat = _mm_packs_epi32(_mm_unpacklo_epi64(lo, hi), lo);
      if (outf)
      {
         __m128 pairs = _mm_mul_ps(_mm_cvtepi32_ps(
                     _mm_srai_epi32(_mm_unpacklo_epi16(sat, sat), 16)), factor4);
         downmix_store_two(outf + o, &pairs, stride, sizeof(float));
      }
      else
         downmix_store_two(out + o, &sat, stride, sizeof(int16_t));
      first += 2 * n;
      second += 2 * n;
   }
   return f;
}
#elif defined(AUDIO_HAVE_NEON)
/* FCVTZS/VCVT truncate towards zero, saturate overflow and map NaN to
 * zero. Add the signed half before truncating, as in the scalar fold. */
static AUDIO_NEON_TARGET INLINE int16x4_t downmix_narrow_neon(float32x4_t input)
{
   float32x4_t scaled = vmulq_n_f32(input, 32768.0f);
   float32x4_t bias = vbslq_f32(vcltq_f32(scaled, vdupq_n_f32(0.0f)),
         vdupq_n_f32(-0.5f), vdupq_n_f32(0.5f));
   return vqmovn_s32(vcvtq_s32_f32(vaddq_f32(scaled, bias)));
}

static AUDIO_NEON_TARGET size_t downmix_f32_simd(float *out, int16_t *pcm, const float *in, size_t frames,
      unsigned n, const float *gl, const float *gr, bool reverse, unsigned stride)
{
   float32x4_t g[11];
   unsigned c;
   size_t f;
   for (c = 0; c < n; c++)
   {
      float32x2_t lr = vset_lane_f32(gr[c], vdup_n_f32(gl[c]), 1);
      g[c]           = vcombine_f32(lr, lr);
   }
   for (f = 0; f + 2 <= frames; f += 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      const float *src = in + f * n;
      const float *a = reverse ? src + n : src;
      const float *b = reverse ? src : src + n;
      float32x4_t acc  = vdupq_n_f32(0.0f);
      for (c = 0; c < n; c++)
         acc = vaddq_f32(acc, vmulq_f32(
                  vcombine_f32(vdup_n_f32(a[c]), vdup_n_f32(b[c])), g[c]));
      if (pcm)
      {
         int16_t pairs[4];
         vst1_s16(pairs, downmix_narrow_neon(acc));
         downmix_store_two(pcm + o, pairs, stride, sizeof(int16_t));
      }
      else
      {
         vst1_f32(out + o, vget_low_f32(acc));
         vst1_f32(out + o + stride, vget_high_f32(acc));
      }
   }
   return f;
}

/* vmlal_s32 widens each product to 64 bits, as the scalar form does;
 * the rounding shift and the saturating narrows are its clamp. */
static AUDIO_NEON_TARGET size_t downmix_s16_simd(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, unsigned n, const int32_t *ql,
      const int32_t *qr, bool reverse, unsigned stride)
{
   int32x2_t g[11];
   const int64x2_t zero = vdupq_n_s64(0);
   unsigned c;
   size_t f;
   for (c = 0; c < n; c++)
      g[c] = vset_lane_s32(qr[c], vdup_n_s32(ql[c]), 1);
   for (f = 0; f + 2 <= frames; f += 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      const int16_t *src = in + f * n;
      const int16_t *a = reverse ? src + n : src;
      const int16_t *b = reverse ? src : src + n;
      int64x2_t acc0   = zero;
      int64x2_t acc1   = zero;
      int32x4_t both;
      for (c = 0; c < n; c++)
      {
         acc0 = vmlal_s32(acc0, vdup_n_s32(a[c]), g[c]);
         acc1 = vmlal_s32(acc1, vdup_n_s32(b[c]), g[c]);
      }
      /* Even eleven full-scale products fit in 32 bits after rounding. */
      both = vcombine_s32(vrshrn_n_s64(acc0, 15), vrshrn_n_s64(acc1, 15));
      if (outf)
         /* the int16 the narrow below makes, widened back exactly */
      {
         float32x4_t pairs = vmulq_n_f32(vcvtq_f32_s32(
                     vmovl_s16(vqmovn_s32(both))), factor);
         vst1_f32(outf + o, vget_low_f32(pairs));
         vst1_f32(outf + o + stride, vget_high_f32(pairs));
      }
      else
      {
         int16_t pairs[4];
         vst1_s16(pairs, vqmovn_s32(both));
         downmix_store_two(out + o, pairs, stride, sizeof(int16_t));
      }
   }
   return f;
}
#elif defined(__ALTIVEC__)
/* Bias by half a PCM unit before vec_cts scales by 2^15 and truncates.
 * Use integer bits for the NaN check even under fast-math. */
static INLINE vector signed short downmix_narrow_altivec(vector float input)
{
   const vector unsigned int magnitude = vec_splats((unsigned int)0x7fffffff);
   const vector unsigned int infinity  = vec_splats((unsigned int)0x7f800000);
   vector unsigned int bits = (vector unsigned int)input;
   vector unsigned int bias = vec_sel(bits,
         (vector unsigned int)vec_splats(1.0f / 65536.0f), magnitude);
   vector signed int pcm;
   bits = vec_andc(bits, (vector unsigned int)vec_cmpgt(
            vec_and(bits, magnitude), infinity));
   pcm = vec_cts(vec_add((vector float)bits, (vector float)bias), 15);
   return vec_packs(pcm, pcm);
}

static size_t downmix_f32_simd(float *out, int16_t *pcm, const float *in, size_t frames,
      unsigned n, const float *gl, const float *gr, bool reverse, unsigned stride)
{
   union { vector float v; float f[4]; } g[11], v, acc;
   unsigned c;
   size_t f;
   for (c = 0; c < n; c++)
   {
      g[c].f[0] = g[c].f[2] = gl[c];
      g[c].f[1] = g[c].f[3] = gr[c];
   }
   for (f = 0; f + 2 <= frames; f += 2)
   {
      size_t o = (reverse ? frames - f - 2 : f) * stride;
      const float *src = in + f * n;
      const float *a = reverse ? src + n : src;
      const float *b = reverse ? src : src + n;
      acc.v          = (vector float)vec_splat_u32(0);
      for (c = 0; c < n; c++)
      {
         v.f[0] = v.f[1] = a[c];
         v.f[2] = v.f[3] = b[c];
         acc.v  = vec_add(acc.v, vec_madd(v.v, g[c].v,
                  (vector float)vec_splat_u32(0)));
      }
      if (pcm)
      {
         vector signed short pairs = downmix_narrow_altivec(acc.v);
         downmix_store_two(pcm + o, &pairs, stride, sizeof(int16_t));
      }
      else
         downmix_store_two(out + o, acc.f, stride, sizeof(float));
   }
   return f;
}

/* No 64-bit lanes to widen the products into: the scalar form. */
static size_t downmix_s16_simd(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, unsigned n, const int32_t *ql,
      const int32_t *qr, bool reverse, unsigned stride)
{
   (void)stride; (void)reverse; (void)out; (void)outf; (void)factor; (void)in; (void)frames; (void)n;
   (void)ql; (void)qr;
   return 0;
}
#else
static size_t downmix_f32_simd(float *out, int16_t *pcm, const float *in, size_t frames,
      unsigned n, const float *gl, const float *gr, bool reverse, unsigned stride)
{
   (void)stride; (void)reverse; (void)out; (void)pcm; (void)in; (void)frames; (void)n; (void)gl; (void)gr;
   return 0;
}

static size_t downmix_s16_simd(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, unsigned n, const int32_t *ql,
      const int32_t *qr, bool reverse, unsigned stride)
{
   (void)stride; (void)reverse; (void)out; (void)outf; (void)factor; (void)in; (void)frames; (void)n;
   (void)ql; (void)qr;
   return 0;
}
#endif

static AUDIO_SIMD_BASE void downmix_f32_to(float *out, int16_t *pcm, const float *in, size_t frames, uint32_t layout, unsigned channels, bool reverse, unsigned stride)
{
   float gl[11], gr[11];
   unsigned n;
   size_t done, tail;
   downmix_gains(layout, gl, gr, &n);
   if (n != channels)
      return;
   if (n == 1 && !audio_upmix_simd_enabled)
   {
      size_t f;
      /* Keep the scalar accumulator's signed-zero and NaN behaviour
       * even when fast-math would remove an explicit addition of zero. */
#ifdef __FAST_MATH__
      volatile float zero = 0.0f;
#else
      const float zero = 0.0f;
#endif
      for (f = 0; f < frames; f++)
      {
         size_t o = (reverse ? frames - 1 - f : f) * stride;
         float v = zero + in[f];
         if (pcm)
            pcm[o] = pcm[o + 1] = (int16_t)audio_float_to_s16_sat(v);
         else
            out[o] = out[o + 1] = v;
      }
      return;
   }
   done = audio_upmix_simd_enabled
         ? downmix_f32_simd(out, pcm, in, frames, n, gl, gr, reverse, stride) : 0;
   tail = reverse ? 0 : done * stride;
   downmix_f32_scalar(out ? out + tail : NULL, pcm ? pcm + tail : NULL,
         in + done * n, frames - done, n, gl, gr, reverse, stride);
}

void audio_downmix_f32(float *out, const float *in, size_t frames, uint32_t layout, unsigned channels)
{
   downmix_f32_to(out, NULL, in, frames, layout, channels, false, 2);
}

void audio_downmix_f32_to_s16(int16_t *out, const float *in, size_t frames,
      uint32_t layout, unsigned channels)
{
   downmix_f32_to(NULL, out, in, frames, layout, channels, false, 2);
}

static AUDIO_SIMD_BASE void downmix_s16_to(int16_t *out, float *outf, float factor,
      const int16_t *in, size_t frames, uint32_t layout, unsigned channels, bool reverse, unsigned stride)
{
   float gl[11], gr[11];
   int32_t ql[11], qr[11];
   unsigned n, c;
   size_t done, tail;
   /* 2.1 drops LFE and passes both fronts through at unity. */
   if (channels == 3 && layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      size_t f;
      for (f = 0; f < frames; f++)
      {
         size_t o = (reverse ? frames - 1 - f : f) * stride;
         if (outf)
         {
            outf[o]     = (float)in[3 * f] * factor;
            outf[o + 1] = (float)in[3 * f + 1] * factor;
         }
         else
         {
            uint32_t pair;
            memcpy(&pair, in + 3 * f, sizeof(pair));
            memcpy(out + o, &pair, sizeof(pair));
         }
      }
      return;
   }
   downmix_gains(layout, gl, gr, &n);
   if (n != channels)
      return;
   /* A single speaker feeds both fronts at unity. Its Q15 fold is
    * exact, so only float output needs a scale, once per frame. */
   if (n == 1)
   {
      size_t f;
      for (f = 0; f < frames; f++)
      {
         size_t o = (reverse ? frames - 1 - f : f) * stride;
         if (outf)
            outf[o] = outf[o + 1] = (float)in[f] * factor;
         else
         {
            uint32_t pair = (uint32_t)(uint16_t)in[f] * 0x10001u;
            memcpy(out + o, &pair, sizeof(pair));
         }
      }
      return;
   }
   for (c = 0; c < n; c++)
   {
      ql[c] = (int32_t)(gl[c] * 32768.0f + 0.5f);
      qr[c] = (int32_t)(gr[c] * 32768.0f + 0.5f);
   }
#if defined(__SSE2__)
   if (audio_upmix_simd_enabled && layout == AUDIO_LAYOUT_QUAD && frames >= 4)
      done = downmix_quad_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride);
   else if (audio_upmix_simd_enabled &&
         layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER))
      done = downmix_30_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride);
   else if (audio_upmix_simd_enabled && (layout == AUDIO_LAYOUT_5POINT1 ||
            layout == AUDIO_LAYOUT_5POINT1_SURROUND))
      done = downmix_51_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride);
   else if (audio_upmix_simd_enabled &&
         (layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) ||
          layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
      done = downmix_50_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride);
   else if (audio_upmix_simd_enabled && layout == AUDIO_LAYOUT_7POINT1 && !(ql[2] & 1))
      done = downmix_seven_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride, true);
   else if (audio_upmix_simd_enabled &&
         layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) && !(ql[2] & 1))
      done = downmix_seven_s16_sse2(out, outf, factor, in, frames, ql[2], reverse, stride, false);
   else
#endif
      done = audio_upmix_simd_enabled
         ? downmix_s16_simd(out, outf, factor, in, frames, n, ql, qr, reverse, stride) : 0;
   tail = reverse ? 0 : done * stride;
   downmix_s16_scalar(out ? out + tail : NULL,
         outf ? outf + tail : NULL, factor, in + done * n,
         frames - done, n, ql, qr, reverse, stride);
}

void audio_downmix_s16(int16_t *out, const int16_t *in, size_t frames, uint32_t layout, unsigned channels)
{
   downmix_s16_to(out, NULL, 0.0f, in, frames, layout, channels, false, 2);
}

void audio_downmix_s16_to_float(float *out, const int16_t *in, size_t frames,
      uint32_t layout, unsigned channels, float gain)
{
   downmix_s16_to(NULL, out, gain / 0x8000, in, frames, layout, channels, false, 2);
}

/* The SIMD fold still groups the same input frames; stores reverse
 * stereo pairs, including the scalar tail at the start of the span. */
void audio_downmix_rewind(void *out, bool output_float, const void *in,
      bool input_float, size_t frames, uint32_t layout, unsigned channels)
{
   float *f = output_float ? (float*)out : NULL;
   int16_t *i = output_float ? NULL : (int16_t*)out;
   if (input_float)
      downmix_f32_to(f, i, (const float*)in, frames, layout, channels, true, 2);
   else
      downmix_s16_to(i, f, 1.0f / 32768.0f, (const int16_t*)in,
            frames, layout, channels, true, 2);
}

void audio_downmix_wide(void *out, bool output_float, const void *in,
      bool input_float, size_t frames, uint32_t layout, unsigned channels,
      unsigned stride)
{
   float *f = output_float ? (float*)out : NULL;
   int16_t *i = output_float ? NULL : (int16_t*)out;
   memset(out, 0, frames * stride * (output_float ? sizeof(float) : sizeof(int16_t)));
   if (input_float)
      downmix_f32_to(f, i, (const float*)in, frames, layout, channels, false, stride);
   else
      downmix_s16_to(i, f, 1.0f / 32768.0f, (const int16_t*)in,
            frames, layout, channels, false, stride);
}

/* Insert silent speakers after the common prefix and pad the tail. */
static INLINE void audio_layout_expand(int16_t *out, unsigned oc,
      const int16_t *in, const float *fin, unsigned ic, unsigned prefix,
      size_t frames, unsigned trailing)
{
   const unsigned gap = oc - ic - trailing;
   size_t f;
   for (f = 0; f < frames; f++, out += oc)
   {
      if (fin)
      {
         unsigned k;
         for (k = 0; k < prefix; k++)
            out[k] = (int16_t)audio_float_to_s16_sat(fin[f * ic + k]);
         for (; k < ic; k++)
            out[k + gap] = (int16_t)audio_float_to_s16_sat(fin[f * ic + k]);
      }
      else
      {
         memcpy(out, in + f * ic, prefix * sizeof(*out));
         if (prefix < ic)
            memcpy(out + prefix + gap, in + f * ic + prefix,
                  (ic - prefix) * sizeof(*out));
      }
      memset(out + prefix, 0, gap * sizeof(*out));
      if (trailing)
         memset(out + oc - trailing, 0, trailing * sizeof(*out));
   }
}

/* Quad stores FL, FR, then the back pair.
 * Both 5.1 layouts store FL, FR, FC, LFE, then a surround pair.
 * The 7.1 layout adds another surround pair at the end. The 5.0 and
 * 7.0 layouts omit the LFE slot.
 * Recorder folds quantize each input before weighting and truncate
 * each contribution separately. */
static INLINE void audio_layout_record_surround_fronts(int16_t *out,
      const int16_t *in, const float *fin, size_t frames, unsigned channels,
      unsigned out_channels)
{
   const unsigned surround = channels - (channels >= 7 ? 4 : 2);
   const bool copy_lfe = out_channels == 3 && surround == 4;
   const unsigned silent_channels = copy_lfe ? 0 : out_channels - 2;
   size_t f;
   for (f = 0; f < frames; f++, out += out_channels)
   {
      int32_t l, r, center, sl, sr;
      if (fin)
      {
         l = audio_float_to_s16_sat(fin[0]);
         r = audio_float_to_s16_sat(fin[1]);
         center = channels == 4 ? 0 : audio_float_to_s16_sat(fin[2]);
         sl = audio_float_to_s16_sat(fin[surround]);
         sr = audio_float_to_s16_sat(fin[surround + 1]);
         if (channels >= 7)
         {
            l += (int32_t)(audio_float_to_s16_sat(fin[surround + 2]) * DOWNMIX_MINUS_3DB);
            r += (int32_t)(audio_float_to_s16_sat(fin[surround + 3]) * DOWNMIX_MINUS_3DB);
         }
         if (copy_lfe)
            out[2] = (int16_t)audio_float_to_s16_sat(fin[3]);
         fin += channels;
      }
      else
      {
         l = in[0];
         r = in[1];
         center = channels == 4 ? 0 : in[2];
         sl = in[surround];
         sr = in[surround + 1];
         if (channels >= 7)
         {
            l += (int32_t)(in[surround + 2] * DOWNMIX_MINUS_3DB);
            r += (int32_t)(in[surround + 3] * DOWNMIX_MINUS_3DB);
         }
         if (copy_lfe)
            out[2] = in[3];
         in += channels;
      }
      center = (int32_t)(center * DOWNMIX_MINUS_3DB);
      l += center + (int32_t)(sl * DOWNMIX_MINUS_3DB);
      r += center + (int32_t)(sr * DOWNMIX_MINUS_3DB);
      out[0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
      out[1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
      if (silent_channels)
         memset(out + 2, 0, silent_channels * sizeof(*out));
   }
}

/* Keep the selected surround pair and fold the missing pair into FL/FR. */
static INLINE void audio_layout_record_surround_pair(int16_t *out, unsigned back,
      unsigned out_pair, unsigned keep,
      const int16_t *in, const float *fin, size_t frames)
{
   const unsigned fold = keep == back ? back + 2 : back;
   size_t f;
   for (f = 0; f < frames; f++, out += out_pair + 2)
   {
      unsigned side;
      for (side = 0; side < 2; side++)
      {
         size_t i = f * (back + 4) + side;
         int32_t front, surround;
         if (fin)
         {
            front = audio_float_to_s16_sat(fin[i]);
            surround = audio_float_to_s16_sat(fin[i + fold]);
            if (2 + side < out_pair)
               out[2 + side] = 2 + side < back ? (int16_t)audio_float_to_s16_sat(fin[i + 2]) : 0;
            out[out_pair + side] = (int16_t)audio_float_to_s16_sat(fin[i + keep]);
         }
         else
         {
            front = in[i];
            surround = in[i + fold];
            if (2 + side < out_pair)
               out[2 + side] = 2 + side < back ? in[i + 2] : 0;
            out[out_pair + side] = in[i + keep];
         }
         front += (int32_t)(surround * DOWNMIX_MINUS_3DB);
         out[side] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
      }
   }
}

/* Fold an unmatched surround pair into the fronts. Keep FC and any LFE. */
static INLINE void audio_layout_record_unmatched_pair(int16_t *out, const int16_t *in,
      const float *fin, size_t frames, unsigned channels)
{
   const unsigned surround = channels - 2;
   size_t f;
   for (f = 0; f < frames; f++, out += channels)
   {
      unsigned k;
      for (k = 0; k < 2; k++)
      {
         size_t i = f * channels + k;
         int32_t front = fin ? audio_float_to_s16_sat(fin[i]) : in[i];
         int32_t rear = fin ? audio_float_to_s16_sat(fin[i + surround]) : in[i + surround];
         front += (int32_t)(rear * DOWNMIX_MINUS_3DB);
         out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
         if (k + 2 < surround)
            out[k + 2] = fin ? (int16_t)audio_float_to_s16_sat(fin[i + 2]) : in[i + 2];
         out[k + surround] = 0;
      }
   }
}

static void audio_layout_remap_to_s16(int16_t *out, uint32_t out_layout,
      const int16_t *in, const float *fin, uint32_t in_layout, size_t frames)
{
   const unsigned oc = audio_layout_channels(out_layout);
   const unsigned ic = audio_layout_channels(in_layout);
   struct { unsigned src, dst; } direct[11];
   unsigned fold[11], direct_count = 0, fold_count = 0;
   float gl[11], gr[11];    /* the fold of a source slot without a destination */
   int  ol = -1, orr = -1;
   unsigned dst = 0, n = 0, k;
   uint32_t positions = (in_layout | out_layout) & AUDIO_KNOWN_POSITIONS;
   uint32_t mapped = in_layout & out_layout & AUDIO_KNOWN_POSITIONS;
   uint32_t known_input = in_layout & AUDIO_KNOWN_POSITIONS;
   size_t f;
   if (in && in_layout == out_layout)
   {
      memcpy(out, in, frames * ic * sizeof(int16_t));
      return;
   }
   if ((in_layout == AUDIO_LAYOUT_5POINT1 || in_layout == AUDIO_LAYOUT_5POINT1_SURROUND ||
            in_layout == AUDIO_LAYOUT_7POINT1) &&
         out_layout == (in_layout & ~AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      /* FL, FR and FC precede the LFE; the surround pairs follow it. */
      for (f = 0; f < frames; f++, out += oc)
      {
         size_t base = f * ic;
         if (fin)
         {
            for (k = 0; k < 3; k++)
               out[k] = (int16_t)audio_float_to_s16_sat(fin[base + k]);
            for (; k < oc; k++)
               out[k] = (int16_t)audio_float_to_s16_sat(fin[base + k + 1]);
         }
         else
         {
            memcpy(out, in + base, 3 * sizeof(*out));
            memcpy(out + 3, in + base + 4, 2 * sizeof(*out));
            if (in_layout == AUDIO_LAYOUT_7POINT1)
               memcpy(out + 5, in + base + 6, 2 * sizeof(*out));
         }
      }
      return;
   }
   if ((out_layout == AUDIO_LAYOUT_5POINT1 || out_layout == AUDIO_LAYOUT_5POINT1_SURROUND ||
            out_layout == AUDIO_LAYOUT_7POINT1) &&
         in_layout == (out_layout & ~AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      if (out_layout == AUDIO_LAYOUT_7POINT1)
         audio_layout_expand(out, 8, in, fin, 7, 3, frames, 0);
      else
         audio_layout_expand(out, 6, in, fin, 5, 3, frames, 0);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO && ic == 1 && !mapped &&
         (in_layout & AUDIO_KNOWN_POSITIONS))
   {
      /* downmix_gains folds any lone unmatched speaker into both fronts at unity. */
      for (f = 0; f < frames; f++, out += 2)
         out[0] = out[1] = fin ? (int16_t)audio_float_to_s16_sat(fin[f]) : in[f];
      return;
   }
   /* FL and FR are the first two slots in every layout containing both.
    * A stereo recording expanded to that layout has nothing to fold. */
   if (in_layout == AUDIO_LAYOUT_STEREO && mapped == AUDIO_LAYOUT_STEREO && oc > 2)
   {
      audio_layout_expand(out, oc, in, fin, 2, 2, frames, 0);
      return;
   }
   if (in_layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY) &&
         mapped == in_layout && oc > 3)
   {
      /* Only FC can precede LFE after the stereo pair. */
      if (out_layout & AUDIO_SPEAKER_FRONT_CENTER)
         audio_layout_expand(out, oc, in, fin, 3, 2, frames, oc - 4);
      else
         audio_layout_expand(out, oc, in, fin, 3, 3, frames, 0);
      return;
   }
   if (in_layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY) &&
         mapped == AUDIO_LAYOUT_STEREO && oc > 2)
   {
      /* LFE has no stereo contribution. Only the front pair survives. */
      for (f = 0; f < frames; f++, out += oc)
      {
         if (fin)
         {
            out[0] = (int16_t)audio_float_to_s16_sat(fin[3 * f]);
            out[1] = (int16_t)audio_float_to_s16_sat(fin[3 * f + 1]);
         }
         else
            memcpy(out, in + 3 * f, 2 * sizeof(*out));
         memset(out + 2, 0, (oc - 2) * sizeof(*out));
      }
      return;
   }
   /* FL, FR, FC and optional LFE are a contiguous prefix in speaker order. */
   if ((in_layout & ~AUDIO_SPEAKER_LOW_FREQUENCY) == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER)
         && mapped == in_layout && oc > ic)
   {
      if (in_layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         audio_layout_expand(out, oc, in, fin, 4, 4, frames, 0);
      else
         audio_layout_expand(out, oc, in, fin, 3, 3, frames, 0);
      return;
   }
   if (in_layout == AUDIO_LAYOUT_QUAD &&
         (out_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) ||
          out_layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      /* Insert FC between the quad pairs. In 7.0 the side pair is silent too. */
      if (out_layout & AUDIO_SPEAKER_SIDE_LEFT)
         audio_layout_expand(out, 7, in, fin, 4, 2, frames, 2);
      else
         audio_layout_expand(out, 5, in, fin, 4, 2, frames, 0);
      return;
   }
   if (in_layout == AUDIO_LAYOUT_QUAD &&
         (out_layout == AUDIO_LAYOUT_5POINT1 || out_layout == AUDIO_LAYOUT_7POINT1))
   {
      /* Insert silent FC and LFE between the front and back pairs. */
      if (out_layout == AUDIO_LAYOUT_7POINT1)
         audio_layout_expand(out, 8, in, fin, 4, 2, frames, 2);
      else
         audio_layout_expand(out, 6, in, fin, 4, 2, frames, 0);
      return;
   }
   if (out_layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      if (in_layout == AUDIO_LAYOUT_5POINT1 || in_layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      {
         const unsigned keep = in_layout == AUDIO_LAYOUT_5POINT1 ? 3 : 5;
         const unsigned silent = in_layout == AUDIO_LAYOUT_5POINT1 ? 5 : 3;
         for (f = 0; f < frames; f++, out += 7)
         {
            size_t base = f * 6;
            if (fin)
            {
               for (k = 0; k < 3; k++)
                  out[k] = (int16_t)audio_float_to_s16_sat(fin[base + k]);
               for (k = 0; k < 2; k++)
                  out[keep + k] = (int16_t)audio_float_to_s16_sat(fin[base + 4 + k]);
            }
            else
            {
               memcpy(out, in + base, 3 * sizeof(*out));
               memcpy(out + keep, in + base + 4, 2 * sizeof(*out));
            }
            out[silent] = out[silent + 1] = 0;
         }
         return;
      }
      if (in_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_expand(out, 7, in, fin, 5, 5, frames, 0);
         return;
      }
      if (in_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_expand(out, 7, in, fin, 5, 3, frames, 0);
         return;
      }
   }
   if (out_layout == AUDIO_LAYOUT_7POINT1)
   {
      if (in_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_expand(out, 8, in, fin, 5, 3, frames, 2);
         return;
      }
      if (in_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_expand(out, 8, in, fin, 5, 3, frames, 0);
         return;
      }
   }
   /* Back-channel 5.1 occupies speaker bits 0 through 5. */
   if (in_layout == AUDIO_LAYOUT_5POINT1 && mapped == AUDIO_LAYOUT_5POINT1 && oc > 6)
   {
      audio_layout_expand(out, oc, in, fin, 6, 6, frames, 0);
      return;
   }
   if (in_layout == AUDIO_LAYOUT_5POINT1_SURROUND && out_layout == AUDIO_LAYOUT_7POINT1)
   {
      audio_layout_expand(out, 8, in, fin, 6, 4, frames, 0);
      return;
   }
   if ((out_layout & ~AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_STEREO &&
         (in_layout & ~AUDIO_SPEAKER_LOW_FREQUENCY) == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER))
   {
      for (f = 0; f < frames; f++, out += oc)
      {
         size_t i = f * ic;
         int32_t center = fin ? audio_float_to_s16_sat(fin[i + 2]) : in[i + 2];
         center = (int32_t)(center * DOWNMIX_MINUS_3DB);
         for (k = 0; k < 2; k++)
         {
            int32_t front = center + (fin ? audio_float_to_s16_sat(fin[i + k]) : in[i + k]);
            out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
         }
         if (oc == 3)
            out[2] = ic == 3 ? 0 : (fin ? (int16_t)audio_float_to_s16_sat(fin[i + 3]) : in[i + 3]);
      }
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO && in_layout == AUDIO_LAYOUT_QUAD)
   {
      audio_layout_record_surround_fronts(out, in, fin, frames, 4, 2);
      return;
   }
   if (out_layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      if (in_layout == AUDIO_LAYOUT_QUAD)
      {
         audio_layout_record_surround_fronts(out, in, fin, frames, 4, 3);
         return;
      }
      if (in_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) ||
          in_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_record_surround_fronts(out, in, fin, frames, 5, 3);
         return;
      }
      if (in_layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      {
         audio_layout_record_surround_fronts(out, in, fin, frames, 7, 3);
         return;
      }
      if (in_layout == AUDIO_LAYOUT_5POINT1 || in_layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      {
         if (fin)
         {
            for (f = 0; f < frames; f++, fin += 6, out += 3)
            {
               int32_t center = (int32_t)(audio_float_to_s16_sat(fin[2]) * DOWNMIX_MINUS_3DB);
               for (k = 0; k < 2; k++)
               {
                  int32_t front = audio_float_to_s16_sat(fin[k]) + center;
                  front += (int32_t)(audio_float_to_s16_sat(fin[4 + k]) * DOWNMIX_MINUS_3DB);
                  out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
               }
               out[2] = (int16_t)audio_float_to_s16_sat(fin[3]);
            }
         }
         else
         {
            for (f = 0; f < frames; f++, in += 6, out += 3)
            {
               int32_t center = (int32_t)(in[2] * DOWNMIX_MINUS_3DB);
               for (k = 0; k < 2; k++)
               {
                  int32_t front = in[k] + center + (int32_t)(in[4 + k] * DOWNMIX_MINUS_3DB);
                  out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
               }
               out[2] = in[3];
            }
         }
         return;
      }
      if (in_layout == AUDIO_LAYOUT_7POINT1)
      {
         audio_layout_record_surround_fronts(out, in, fin, frames, 8, 3);
         return;
      }
   }
   if (in_layout == AUDIO_LAYOUT_QUAD &&
         (out_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_5POINT1_SURROUND)
   {
      /* No back speakers in the destination. Fold BL/BR into FL/FR. */
      if (out_layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         audio_layout_record_surround_fronts(out, in, fin, frames, 4, 6);
      else
         audio_layout_record_surround_fronts(out, in, fin, frames, 4, 5);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO &&
         (in_layout == AUDIO_LAYOUT_5POINT1 || in_layout == AUDIO_LAYOUT_5POINT1_SURROUND))
   {
      audio_layout_record_surround_fronts(out, in, fin, frames, 6, 2);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO && in_layout == AUDIO_LAYOUT_7POINT1)
   {
      audio_layout_record_surround_fronts(out, in, fin, frames, 8, 2);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO &&
         (in_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) ||
          in_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      audio_layout_record_surround_fronts(out, in, fin, frames, 5, 2);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_STEREO &&
         in_layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
   {
      audio_layout_record_surround_fronts(out, in, fin, frames, 7, 2);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_QUAD &&
         (in_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_5POINT1_SURROUND)
   {
      /* Quad has back speakers. Fold the unmatched sides into the fronts. */
      if (in_layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         audio_layout_record_surround_fronts(out, in, fin, frames, 6, 4);
      else
         audio_layout_record_surround_fronts(out, in, fin, frames, 5, 4);
      return;
   }
   if (out_layout == AUDIO_LAYOUT_QUAD &&
         (in_layout == AUDIO_LAYOUT_7POINT1 || in_layout == AUDIO_LAYOUT_5POINT1))
   {
      /* Both sources have a matching back pair. Fold center into both
       * fronts and, for 7.1, add the corresponding side contribution. */
      for (f = 0; f < frames; f++, out += 4)
      {
         size_t base = f * ic;
         int32_t center = fin ? audio_float_to_s16_sat(fin[base + 2]) : in[base + 2];
         center = (int32_t)(center * DOWNMIX_MINUS_3DB);
         for (k = 0; k < 2; k++)
         {
            size_t i = base + k;
            int32_t front = center + (fin ? audio_float_to_s16_sat(fin[i]) : in[i]);
            if (in_layout == AUDIO_LAYOUT_7POINT1)
            {
               int32_t side = fin ? audio_float_to_s16_sat(fin[i + 6]) : in[i + 6];
               front += (int32_t)(side * DOWNMIX_MINUS_3DB);
            }
            out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
            out[k + 2] = fin ? (int16_t)audio_float_to_s16_sat(fin[i + 4]) : in[i + 4];
         }
      }
      return;
   }
   if ((in_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_7POINT1 &&
         (out_layout == AUDIO_LAYOUT_5POINT1 || out_layout == AUDIO_LAYOUT_5POINT1_SURROUND))
   {
      if (in_layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         audio_layout_record_surround_pair(out, 4, 4, out_layout == AUDIO_LAYOUT_5POINT1 ? 4 : 6,
               in, fin, frames);
      else
         audio_layout_record_surround_pair(out, 3, 4, out_layout == AUDIO_LAYOUT_5POINT1 ? 3 : 5,
               in, fin, frames);
      return;
   }
   if ((in_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_7POINT1 &&
         (out_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) ||
          out_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      if (in_layout & AUDIO_SPEAKER_LOW_FREQUENCY)
         audio_layout_record_surround_pair(out, 4, 3, (out_layout & AUDIO_SPEAKER_BACK_LEFT) ? 4 : 6,
               in, fin, frames);
      else
         audio_layout_record_surround_pair(out, 3, 3, (out_layout & AUDIO_SPEAKER_BACK_LEFT) ? 3 : 5,
               in, fin, frames);
      return;
   }
   if ((in_layout == AUDIO_LAYOUT_5POINT1 && out_layout == AUDIO_LAYOUT_5POINT1_SURROUND)
         || (in_layout == AUDIO_LAYOUT_5POINT1_SURROUND && out_layout == AUDIO_LAYOUT_5POINT1))
   {
      audio_layout_record_unmatched_pair(out, in, fin, frames, 6);
      return;
   }
   if ((in_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY) &&
         out_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY)) ||
       (in_layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY) &&
         out_layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      audio_layout_record_unmatched_pair(out, in, fin, frames, 5);
      return;
   }
   /* Changing both surround position and LFE leaves just FL, FR and FC
    * populated. The source pair is always the last two input slots. */
   if ((in_layout ^ out_layout) == (AUDIO_SPEAKER_LOW_FREQUENCY |
         AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT |
         AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT) &&
         ((in_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_5POINT1 ||
          (in_layout | AUDIO_SPEAKER_LOW_FREQUENCY) == AUDIO_LAYOUT_5POINT1_SURROUND))
   {
      for (f = 0; f < frames; f++, out += oc)
      {
         size_t base = f * ic;
         for (k = 0; k < 2; k++)
         {
            size_t i = base + k, rear = i + ic - 2;
            int32_t front = fin ? audio_float_to_s16_sat(fin[i]) : in[i];
            int32_t sample = fin ? audio_float_to_s16_sat(fin[rear]) : in[rear];
            front += (int32_t)(sample * DOWNMIX_MINUS_3DB);
            out[k] = (int16_t)(front > 32767 ? 32767 : front < -32768 ? -32768 : front);
         }
         out[2] = fin ? (int16_t)audio_float_to_s16_sat(fin[base + 2]) : in[base + 2];
         out[3] = out[4] = 0;
         if (oc == 6)
            out[5] = 0;
      }
      return;
   }
   /* Only the front left and right slots receive folded channels.
    * A lone destination elsewhere takes its matching source or silence. */
   if (oc == 1 && !(out_layout & AUDIO_LAYOUT_STEREO))
   {
      if (mapped)
      {
         unsigned slot = audio_layout_channels(in_layout & (mapped - 1));
         for (f = 0; f < frames; f++)
            out[f] = fin ? (int16_t)audio_float_to_s16_sat(fin[f * ic + slot])
                         : in[f * ic + slot];
      }
      else if (frames)
         memset(out, 0, frames * sizeof(*out));
      return;
   }
   if ((in_layout & ~out_layout) && (out_layout & AUDIO_LAYOUT_STEREO))
   {
      if (out_layout & AUDIO_SPEAKER_FRONT_LEFT)  ol  = 0;
      if (out_layout & AUDIO_SPEAKER_FRONT_RIGHT) orr = (out_layout & AUDIO_SPEAKER_FRONT_LEFT) ? 1 : 0;
   }
   while (positions)
   {
      uint32_t p = positions & -positions;
      positions &= positions - 1;
      if (in_layout & p)
      {
         if (out_layout & p)
         {
            direct[direct_count].src = n;
            direct[direct_count++].dst = dst;
         }
         else if (ol >= 0 || orr >= 0)
         {
            unsigned bit = compat_ctz(p);
            gl[n] = known_input == p ? 1.0f : downmix_gain_table[bit][0];
            gr[n] = known_input == p ? 1.0f : downmix_gain_table[bit][1];
            if ((ol >= 0 && gl[n] != 0.0f) || (orr >= 0 && gr[n] != 0.0f))
               fold[fold_count++] = n;
         }
         n++;
      }
      if (out_layout & p)
         dst++;
   }
   if (!direct_count && !fold_count)
   {
      if (frames && oc)
         memset(out, 0, frames * oc * sizeof(*out));
      return;
   }
   if (!fold_count && oc == 2 && direct_count == 1)
   {
      const unsigned src = direct[0].src, dst = direct[0].dst;
      for (f = 0; f < frames; f++, out += 2)
      {
         size_t i = f * ic + src;
         out[dst] = fin ? (int16_t)audio_float_to_s16_sat(fin[i]) : in[i];
         out[1 - dst] = 0;
      }
      return;
   }
   if (!fold_count && oc == 2 && direct_count == 2)
   {
      /* Both outputs are assigned in speaker order by the map above. */
      const unsigned first = direct[0].src, second = direct[1].src;
      if (fin)
         for (f = 0; f < frames; f++, out += 2)
         {
            out[0] = (int16_t)audio_float_to_s16_sat(fin[f * ic + first]);
            out[1] = (int16_t)audio_float_to_s16_sat(fin[f * ic + second]);
         }
      else if (second == first + 1)
         for (f = 0; f < frames; f++, out += 2)
            memcpy(out, in + f * ic + first, 2 * sizeof(*out));
      else
         for (f = 0; f < frames; f++, out += 2)
         {
            out[0] = in[f * ic + first];
            out[1] = in[f * ic + second];
         }
      return;
   }
   for (f = 0; f < frames; f++)
   {
      int32_t l = 0, r = 0;
      /* If every destination has a source, the loop assigns every
       * slot before the folded contributions are added. */
      if (mapped != out_layout)
         memset(out, 0, oc * sizeof(int16_t));
      for (k = 0; k < direct_count; k++)
      {
         size_t i = f * ic + direct[k].src;
         out[direct[k].dst] = fin ? (int16_t)audio_float_to_s16_sat(fin[i]) : in[i];
      }
      for (k = 0; k < fold_count; k++)
      {
         unsigned slot = fold[k];
         size_t i = f * ic + slot;
         int16_t sample = fin ? (int16_t)audio_float_to_s16_sat(fin[i]) : in[i];
         l += (int32_t)(sample * gl[slot]);
         r += (int32_t)(sample * gr[slot]);
      }
      if (ol >= 0 && l)
      {
         int32_t v = out[ol] + l;
         out[ol] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
      }
      if (orr >= 0 && r)
      {
         int32_t v = out[orr] + r;
         out[orr] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
      }
      out += oc;
   }
}

void audio_layout_remap_s16(int16_t *out, uint32_t out_layout,
      const int16_t *in, uint32_t in_layout, size_t frames)
{
   audio_layout_remap_to_s16(out, out_layout, in, NULL, in_layout, frames);
}

void audio_layout_remap_f32_to_s16(int16_t *out, uint32_t out_layout,
      const float *in, uint32_t in_layout, size_t frames)
{
   audio_layout_remap_to_s16(out, out_layout, NULL, in, in_layout, frames);
}

/* The slot of a position in a frame of the layout: the count of set
 * bits below it, or -1 when the layout lacks it. */
static int upmix_slot(uint32_t layout, uint32_t position)
{
   if (!(layout & position))
      return -1;
   return (int)audio_layout_channels(layout & (position - 1u));
}

bool audio_upmix_init(audio_upmix_t *up, uint32_t layout, unsigned rate)
{
   double x;
   memset(up, 0, sizeof(*up));
   up->layout   = AUDIO_LAYOUT_STEREO;
   up->channels = 2;
   up->fl = 0; up->fr = 1;
   up->fc = up->lfe = up->bl = up->br = up->sl = up->sr = -1;
   if (!audio_layout_supported(layout))
      return false;
   if (layout == AUDIO_LAYOUT_STEREO)
      return true;
   if (!rate)
      rate = 48000;
   /* One-pole low-pass: y += a * (x - y), a from the corner. */
   x             = exp(-2.0 * 3.14159265358979 * UPMIX_LFE_HZ / (double)rate);
   up->lfe_coeff = (float)(1.0 - x);
   up->lfe_coeff_q30 = (int32_t)((1.0 - x) * 1073741824.0 + 0.5);
   up->lfe_state_q30 = 0;
   up->layout    = layout;
   up->channels  = audio_layout_channels(layout);
   up->fl  = upmix_slot(layout, AUDIO_SPEAKER_FRONT_LEFT);
   up->fr  = upmix_slot(layout, AUDIO_SPEAKER_FRONT_RIGHT);
   up->fc  = upmix_slot(layout, AUDIO_SPEAKER_FRONT_CENTER);
   up->lfe = upmix_slot(layout, AUDIO_SPEAKER_LOW_FREQUENCY);
   up->bl  = upmix_slot(layout, AUDIO_SPEAKER_BACK_LEFT);
   up->br  = upmix_slot(layout, AUDIO_SPEAKER_BACK_RIGHT);
   up->sl  = upmix_slot(layout, AUDIO_SPEAKER_SIDE_LEFT);
   up->sr  = upmix_slot(layout, AUDIO_SPEAKER_SIDE_RIGHT);
   return true;
}

#ifdef __SSE2__
/* A borrowed frame can put a front pair between the two rear pairs. */
static INLINE __m128 upmix_load_pairs(const float *p, unsigned distance)
{
   if (distance == 2)
      return _mm_loadu_ps(p);
   return _mm_loadh_pi(_mm_loadl_pi(_mm_setzero_ps(), (const __m64*)p),
         (const __m64*)(p + distance));
}

#endif

static INLINE int32_t upmix_center_q15(const int16_t *in)
{
   const int32_t gain = (int32_t)(UPMIX_CENTRE_GAIN * 32768.0f + 0.5f);
   return (in[0] + in[1]) * gain;
}

static INLINE int64_t upmix_advance_bass(int32_t center, int64_t state, int64_t coeff)
{
   return state + ((coeff * (((int64_t)center * 32768 - state) >> 15)) >> 15);
}

void audio_upmix_track_bass_s16(audio_upmix_t *up, const int16_t *in, unsigned stride, size_t frames)
{
   int64_t state = up->lfe_state_q30;
   size_t i;
   for (i = 0; i < frames; i++)
      state = upmix_advance_bass(upmix_center_q15(in + stride * i), state, up->lfe_coeff_q30);
   up->lfe_state_q30 = state;
}

static INLINE void audio_upmix_integer_output(audio_upmix_t *up, int16_t *out,
      const int16_t *in, const int16_t *extras, const float *float51, unsigned stride, unsigned last_pair,
      unsigned front_stride, size_t frames)
{
   size_t i;
   int64_t lfe = up->lfe_state_q30;   /* the state: an int16 in Q30 */
   const int64_t a = up->lfe_coeff_q30;
   const int32_t rear   = (int32_t)(UPMIX_REAR_GAIN * 32768.0f + 0.5f);
   const unsigned ch = up->channels;

   if (up->layout == AUDIO_LAYOUT_STEREO)
   {
      if (front_stride == 2)
         memcpy(out, in, frames * 2 * sizeof(int16_t));
      else
         for (i = 0; i < frames; i++)
            memcpy(out + 2 * i, in + front_stride * i, 2 * sizeof(int16_t));
      return;
   }
   for (i = 0; i < frames; i++)
   {
      int32_t l = in[front_stride * i], r = in[front_stride * i + 1];
      /* the centre: (l + r) * gain, rounded; in Q15 for the filter */
      int32_t m_q15 = upmix_center_q15(in + front_stride * i);                 /* |l+r| < 2^16, centre 2^14: fits */
      int32_t m     = (m_q15 + 16384) >> 15;
      out[up->fl] = (int16_t)l;
      out[up->fr] = (int16_t)r;
      if (!extras && !float51 && up->fc >= 0) out[up->fc] = (int16_t)m;
      if (up->lfe >= 0)
      {
         /* lfe += a * (m - lfe): the state in Q30, the coefficient in
          * Q30, the difference taken to Q15 for the product to fit in
          * 64 bits. A Q15 coefficient was five LSB off on a 60 Hz
          * tone: at a hundredth, its own rounding was a tenth of a
          * percent of the cutoff. */
         lfe = upmix_advance_bass(m_q15, lfe, a);
         if (!extras && !float51)
            out[up->lfe] = (int16_t)((lfe + (1 << 29)) >> 30);
      }
#ifdef __SSE2__
      if (float51)
      {
         __m128i samples = upmix_narrow_four(upmix_load_pairs(float51 + i * stride, last_pair));
         _mm_storel_epi64((__m128i*)(out + 2), _mm_packs_epi32(samples, samples));
         out += 6;
         continue;
      }
#endif
      if (extras)
      {
         const void *tail = extras + i * stride + last_pair;
         if (ch == 6)
            memcpy(out + 2, extras + i * stride, 2 * sizeof(*out));
         else
            memcpy(out + 2, extras + i * stride, 4 * sizeof(*out));
         memcpy(out + ch - 2, tail, 2 * sizeof(*out));
         out += ch;
         continue;
      }
      if (up->bl  >= 0) out[up->bl]  = (int16_t)((l * rear + 16384) >> 15);
      if (up->br  >= 0) out[up->br]  = (int16_t)((r * rear + 16384) >> 15);
      if (up->sl  >= 0) out[up->sl]  = (int16_t)((l * rear + 16384) >> 15);
      if (up->sr  >= 0) out[up->sr]  = (int16_t)((r * rear + 16384) >> 15);
      out += ch;
   }
   up->lfe_state_q30 = lfe;
}

void audio_upmix_process_s16(audio_upmix_t *up, int16_t *out, const int16_t *in, size_t frames)
{
   audio_upmix_integer_output(up, out, in, NULL, NULL, 0, 0, 2, frames);
}

void audio_upmix_discrete_s16(audio_upmix_t *up, int16_t *out,
      const int16_t *in, const int16_t *extras, unsigned stride, unsigned last_pair, size_t frames)
{
   audio_upmix_integer_output(up, out, in, extras, NULL, stride, last_pair, 2, frames);
}

#if defined(__SSE2__) || defined(AUDIO_HAVE_NEON)
static INLINE bool upmix_canonical_layout(unsigned channels, uint32_t layout)
{
   return (channels == 4 && layout == AUDIO_LAYOUT_QUAD) ||
         (channels == 6 && (layout == AUDIO_LAYOUT_5POINT1 ||
                            layout == AUDIO_LAYOUT_5POINT1_SURROUND)) ||
         (channels == 8 && layout == AUDIO_LAYOUT_7POINT1);
}
#endif

#if defined(AUDIO_HAVE_NEON)
static AUDIO_NEON_TARGET bool audio_upmix_widen_canonical_neon(float *out, const int16_t *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   const float32x2_t zero = vdup_n_f32(0.0f);
   size_t f;
   if (!upmix_canonical_layout(channels, layout))
      return false;
   for (f = 0; f < frames; f++, in += channels, out += AUDIO_PIPE_CANON_CHANNELS)
   {
      float32x4_t front = vcvtq_n_f32_s32(vmovl_s16(vld1_s16(in)), 15);
      float32x2_t back = zero, side = zero;
      if (channels == 4)
      {
         back = vget_high_f32(front);
         front = vcombine_f32(vget_low_f32(front), zero);
      }
      else
      {
         /* Load the last four samples within the frame. In 5.1 the
          * final pair is in the high lanes, following centre and LFE. */
         int16x4_t tail = vld1_s16(in + channels - 4);
         int32x4_t rear = vmovl_s16(tail);
         if (channels == 8)
         {
            float32x4_t pairs = vcvtq_n_f32_s32(rear, 15);
            back = vget_low_f32(pairs);
            side = vget_high_f32(pairs);
         }
         else if (layout == AUDIO_LAYOUT_5POINT1)
            back = vcvt_n_f32_s32(vget_high_s32(rear), 15);
         else
            side = vcvt_n_f32_s32(vget_high_s32(rear), 15);
      }
      vst1q_f32(out, front);
      vst1q_f32(out + 4, vcombine_f32(back, zero));
      /* Slot seven is silent in every supported surround layout. */
      vst1q_f32(out + 7, vcombine_f32(zero, side));
   }
   return true;
}

static AUDIO_NEON_TARGET INLINE int16x4_t upmix_front_neon(int16x4_t pairs)
{
   return vreinterpret_s16_s32(vset_lane_s32(0, vreinterpret_s32_s16(pairs), 1));
}

/* Load exactly two samples at a stereo or 5.1 frame boundary. */
static AUDIO_NEON_TARGET INLINE int16x4_t upmix_narrow_pair_neon(const float *in)
{
   return downmix_narrow_neon(vcombine_f32(vld1_f32(in), vdup_n_f32(0.0f)));
}

static AUDIO_NEON_TARGET bool audio_upmix_narrow_canonical_neon(int16_t *out, const float *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   const int16x4_t zero = vdup_n_s16(0);
   size_t f;
   if (channels == 2 && layout == AUDIO_LAYOUT_STEREO)
   {
      for (f = 0; f + 1 < frames; f += 2, in += 4, out += 2 * AUDIO_PIPE_CANON_CHANNELS)
      {
         int16x4_t pairs = downmix_narrow_neon(vld1q_f32(in));
         vst1_s16(out, upmix_front_neon(pairs));
         vst1_s16(out + AUDIO_PIPE_CANON_CHANNELS, vext_s16(pairs, zero, 2));
         memset(out + 4, 0, (AUDIO_PIPE_CANON_CHANNELS - 4) * sizeof(*out));
         memset(out + AUDIO_PIPE_CANON_CHANNELS + 4, 0,
               (AUDIO_PIPE_CANON_CHANNELS - 4) * sizeof(*out));
      }
      if (f < frames)
      {
         vst1_s16(out, upmix_narrow_pair_neon(in));
         memset(out + 4, 0, (AUDIO_PIPE_CANON_CHANNELS - 4) * sizeof(*out));
      }
      return true;
   }
   if (!upmix_canonical_layout(channels, layout))
      return false;
   for (f = 0; f < frames; f++, in += channels, out += AUDIO_PIPE_CANON_CHANNELS)
   {
      int16x4_t front = downmix_narrow_neon(vld1q_f32(in));
      int16x4_t back = zero, side = zero;
      if (channels == 4)
      {
         back = vext_s16(front, zero, 2);
         front = upmix_front_neon(front);
      }
      else if (channels == 8)
      {
         int16x4_t rear = downmix_narrow_neon(vld1q_f32(in + 4));
         back = upmix_front_neon(rear);
         side = vext_s16(rear, zero, 2);
      }
      else if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
         side = upmix_narrow_pair_neon(in + 4);
      else
         back = upmix_narrow_pair_neon(in + 4);
      vst1q_s16(out, vcombine_s16(front, back));
      /* Slot seven is unused in all four layouts. */
      vst1_s16(out + 7, vext_s16(zero, side, 2));
   }
   return true;
}

bool audio_upmix_narrow_canonical(int16_t *out, const float *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   return audio_upmix_simd_enabled &&
         audio_upmix_narrow_canonical_neon(out, in, frames, channels, layout);
}

bool audio_upmix_widen_canonical(float *out, const int16_t *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   return audio_upmix_simd_enabled &&
         audio_upmix_widen_canonical_neon(out, in, frames, channels, layout);
}
#endif

#ifdef __SSE2__
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE void upmix_widen_frames_sse2(float *out, const int16_t *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   const __m128 zero = _mm_setzero_ps();
   const __m128 scale = _mm_set1_ps(1.0f / 2147483648.0f);
   size_t f;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 4
#endif
   for (f = 0; f < frames; f++, in += channels, out += AUDIO_PIPE_CANON_CHANNELS)
   {
      /* Shift signed PCM into the high half of each lane before scaling. */
      __m128i pcm = channels == 8 ? _mm_loadu_si128((const __m128i*)in)
         : _mm_loadl_epi64((const __m128i*)in);
      __m128 first = _mm_mul_ps(scale, _mm_cvtepi32_ps(
               _mm_unpacklo_epi16(_mm_setzero_si128(), pcm)));
      __m128 back, side = zero;
      if (channels == 4)
      {
         back = _mm_movehl_ps(zero, first);
         first = _mm_movelh_ps(first, zero);
      }
      else
      {
         /* Without LFE the fourth input sample belongs to the surrounds.
          * Clear that lane and start the second load one sample earlier. */
         if (channels & 1)
            first = _mm_and_ps(first, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
         if (channels == 8)
            pcm = _mm_unpackhi_epi16(_mm_setzero_si128(), pcm);
         else if (channels == 7)
            pcm = _mm_unpacklo_epi16(_mm_setzero_si128(),
                  _mm_loadl_epi64((const __m128i*)(in + 3)));
         else
         {
            int32_t pair;
            memcpy(&pair, in + channels - 2, sizeof(pair));
            pcm = _mm_unpacklo_epi16(_mm_setzero_si128(), _mm_cvtsi32_si128(pair));
         }
         back = _mm_mul_ps(scale, _mm_cvtepi32_ps(pcm));
         if (channels >= 7)
         {
            side = _mm_movehl_ps(back, zero);
            back = _mm_movelh_ps(back, zero);
         }
         else if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
         {
            side = _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(back), 8));
            back = zero;
         }
      }
      _mm_storeu_ps(out, first);
      _mm_storeu_ps(out + 4, back);
      /* Slot seven is silent in every supported layout. Overlap it
       * to clear slot eight and write the side pair in one store. */
      _mm_storeu_ps(out + 7, side);
   }
}

bool audio_upmix_widen_canonical(float *out, const int16_t *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   if (!audio_upmix_simd_enabled)
      return false;
   if (channels == 3 && (layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER)
            || layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      const __m128 scale = _mm_set1_ps(1.0f / 2147483648.0f);
      unsigned shift = (layout & AUDIO_SPEAKER_LOW_FREQUENCY) ? 16 : 0;
      size_t f;
      /* Read exactly three samples, leaving the other center/LFE slot zero. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#pragma GCC unroll 2
#endif
      for (f = 0; f < frames; f++, in += 3, out += AUDIO_PIPE_CANON_CHANNELS)
      {
         int32_t stereo;
         __m128i pcm;
         memcpy(&stereo, in, sizeof(stereo));
         pcm = _mm_unpacklo_epi32(_mm_cvtsi32_si128(stereo),
               _mm_cvtsi32_si128((uint32_t)(uint16_t)in[2] << shift));
         pcm = _mm_unpacklo_epi16(_mm_setzero_si128(), pcm);
         _mm_storeu_ps(out, _mm_mul_ps(scale, _mm_cvtepi32_ps(pcm)));
         _mm_storeu_ps(out + 4, _mm_setzero_ps());
         _mm_storeu_ps(out + 7, _mm_setzero_ps());
      }
      return true;
   }
   /* Specialize the loads and speaker placement before entering the loop. */
   if (channels == 5 && layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_widen_frames_sse2(out, in, frames, 5, AUDIO_LAYOUT_5POINT1);
   else if (channels == 5 && layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_widen_frames_sse2(out, in, frames, 5, AUDIO_LAYOUT_5POINT1_SURROUND);
   else if (channels == 7 && layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_widen_frames_sse2(out, in, frames, 7, AUDIO_LAYOUT_7POINT1);
   else if (!upmix_canonical_layout(channels, layout))
      return false;
   else if (channels == 4)
      upmix_widen_frames_sse2(out, in, frames, 4, AUDIO_LAYOUT_QUAD);
   else if (channels == 8)
      upmix_widen_frames_sse2(out, in, frames, 8, AUDIO_LAYOUT_7POINT1);
   else if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      upmix_widen_frames_sse2(out, in, frames, 6, AUDIO_LAYOUT_5POINT1_SURROUND);
   else
      upmix_widen_frames_sse2(out, in, frames, 6, AUDIO_LAYOUT_5POINT1);
   return true;
}

/* The two stores overlap only at silent slot seven. */
static INLINE void upmix_store_surround_sse2(int16_t *out, __m128i frame,
      unsigned layout)
{
   const __m128i zero = _mm_setzero_si128();
   __m128i sides = zero;
   if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
   {
      sides = _mm_slli_si128(_mm_srli_si128(frame, 8), 4);
      frame = _mm_unpacklo_epi64(frame, zero);
   }
   else
   {
      if (layout == AUDIO_LAYOUT_7POINT1)
         sides = _mm_slli_si128(_mm_srli_si128(frame, 12), 4);
      frame = _mm_and_si128(frame, _mm_set_epi32(0, -1, -1, -1));
   }
   _mm_storeu_si128((__m128i*)out, frame);
   _mm_storel_epi64((__m128i*)(out + 7), sides);
}

#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE void upmix_narrow_six_sse2(int16_t *out, const float *in,
      size_t frames, unsigned layout)
{
   size_t f;
   /* The middle vector spans two frames. Keep its low pair for
    * the first frame and its high pair for the second. */
   for (f = 0; f + 2 <= frames; f += 2, in += 12, out += 2 * AUDIO_PIPE_CANON_CHANNELS)
   {
      __m128i a = upmix_narrow_four(_mm_loadu_ps(in));
      __m128i b = upmix_narrow_four(_mm_loadu_ps(in + 4));
      __m128i c = upmix_narrow_four(_mm_loadu_ps(in + 8));
      upmix_store_surround_sse2(out, _mm_packs_epi32(a, b), layout);
      upmix_store_surround_sse2(out + AUDIO_PIPE_CANON_CHANNELS,
            _mm_srli_si128(_mm_packs_epi32(b, c), 4), layout);
   }
   if (f < frames)
   {
      __m128 tail = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)(in + 4)));
      __m128i a = upmix_narrow_four(_mm_loadu_ps(in));
      upmix_store_surround_sse2(out, _mm_packs_epi32(a, upmix_narrow_four(tail)), layout);
   }
}

/* For 5.0 and 7.0 the first four floats include the first surround
 * sample. Mask that lane to silence LFE and load the surrounds from
 * slot three, staying within the last packed frame. */
static INLINE void upmix_narrow_no_lfe_sse2(int16_t *out, const float *in,
      size_t frames, unsigned channels, unsigned layout)
{
   size_t f;
   for (f = 0; f < frames; f++, in += channels, out += AUDIO_PIPE_CANON_CHANNELS)
   {
      __m128i front = upmix_narrow_four(_mm_loadu_ps(in));
      __m128 rear = channels == 7 ? _mm_loadu_ps(in + 3)
         : _mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)(in + 3)));
      front = _mm_and_si128(front, _mm_set_epi32(0, -1, -1, -1));
      upmix_store_surround_sse2(out,
            _mm_packs_epi32(front, upmix_narrow_four(rear)), layout);
   }
}

/* Each canonical frame holds eight low slots, an unused back-centre
 * slot, then the side pair. The input is packed in speaker order. */
bool audio_upmix_narrow_canonical(int16_t *out, const float *in,
      size_t frames, unsigned channels, uint32_t layout)
{
   const __m128i zero = _mm_setzero_si128();
   size_t f;
   if (!audio_upmix_simd_enabled)
      return false;
   if (channels == 2 && layout == AUDIO_LAYOUT_STEREO)
   {
      for (f = 0; f + 1 < frames; f += 2, in += 4, out += 2 * AUDIO_PIPE_CANON_CHANNELS)
      {
         __m128i pairs = _mm_packs_epi32(upmix_narrow_four(_mm_loadu_ps(in)), zero);
         /* Place the second pair in slots 11 and 12. Lane three
          * supplies zeros for the surrounding silent slots. */
         __m128i second = _mm_shuffle_epi32(pairs, _MM_SHUFFLE(3, 1, 3, 3));
         int32_t first = _mm_cvtsi128_si32(pairs);
         memcpy(out, &first, sizeof(first));
         _mm_storeu_si128((__m128i*)(out + 2), zero);
         _mm_storeu_si128((__m128i*)(out + 7), second);
         _mm_storeu_si128((__m128i*)(out + 14), zero);
      }
      if (f < frames)
      {
         __m128 tail = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)in));
         __m128i pair = _mm_packs_epi32(upmix_narrow_four(tail), zero);
         _mm_storeu_si128((__m128i*)out, pair);
         _mm_storel_epi64((__m128i*)(out + 7), zero);
      }
      return true;
   }
   if (channels == 3 && (layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER)
            || layout == (AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY)))
   {
      __m128i shift = _mm_cvtsi32_si128((layout & AUDIO_SPEAKER_LOW_FREQUENCY) ? 32 : 0);
      for (f = 0; f < frames; f++, in += 3, out += AUDIO_PIPE_CANON_CHANNELS)
      {
         __m128i stereo = _mm_loadl_epi64((const __m128i*)in);
         __m128i extra = _mm_castps_si128(_mm_load_ss(in + 2));
         __m128i pcm = _mm_unpacklo_epi64(stereo, _mm_sll_epi64(extra, shift));
         __m128i samples = upmix_narrow_four(_mm_castsi128_ps(pcm));
         _mm_storeu_si128((__m128i*)out, _mm_packs_epi32(samples, zero));
         _mm_storel_epi64((__m128i*)(out + 7), zero);
      }
      return true;
   }
   if (channels == 5 && layout == (AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_narrow_no_lfe_sse2(out, in, frames, 5, AUDIO_LAYOUT_5POINT1);
   else if (channels == 5 && layout == (AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_narrow_no_lfe_sse2(out, in, frames, 5, AUDIO_LAYOUT_5POINT1_SURROUND);
   else if (channels == 7 && layout == (AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY))
      upmix_narrow_no_lfe_sse2(out, in, frames, 7, AUDIO_LAYOUT_7POINT1);
   else if (!upmix_canonical_layout(channels, layout))
      return false;
   else if (channels == 4)
   {
      for (f = 0; f + 2 <= frames; f += 2, in += 8, out += 2 * AUDIO_PIPE_CANON_CHANNELS)
      {
         __m128i first = upmix_narrow_four(_mm_loadu_ps(in));
         __m128i last = upmix_narrow_four(_mm_loadu_ps(in + 4));
         __m128i pairs = _mm_packs_epi32(first, last);
         _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(pairs, zero));
         _mm_storel_epi64((__m128i*)(out + 7), zero);
         _mm_storeu_si128((__m128i*)(out + AUDIO_PIPE_CANON_CHANNELS),
               _mm_unpackhi_epi32(pairs, zero));
         _mm_storel_epi64((__m128i*)(out + AUDIO_PIPE_CANON_CHANNELS + 7), zero);
      }
      if (f < frames)
      {
         __m128i first = upmix_narrow_four(_mm_loadu_ps(in));
         __m128i low = _mm_unpacklo_epi32(_mm_packs_epi32(first, zero), zero);
         _mm_storeu_si128((__m128i*)out, low);
         _mm_storel_epi64((__m128i*)(out + 7), zero);
      }
   }
   else if (channels == 8)
      for (f = 0; f < frames; f++, in += 8, out += AUDIO_PIPE_CANON_CHANNELS)
      {
         __m128i first = upmix_narrow_four(_mm_loadu_ps(in));
         __m128i last = upmix_narrow_four(_mm_loadu_ps(in + 4));
         upmix_store_surround_sse2(out, _mm_packs_epi32(first, last), AUDIO_LAYOUT_7POINT1);
      }
   else if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      upmix_narrow_six_sse2(out, in, frames, AUDIO_LAYOUT_5POINT1_SURROUND);
   else
      upmix_narrow_six_sse2(out, in, frames, AUDIO_LAYOUT_5POINT1);
   return true;
}

#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
#if defined(_MSC_VER) && !defined(__clang__)
#define UPMIX_TARGET_AVX2
#else
#define UPMIX_TARGET_AVX2 __attribute__((target("avx2")))
#endif

UPMIX_TARGET_AVX2
static INLINE __m256i upmix_narrow_eight(__m256 input)
{
   __m256 v = _mm256_mul_ps(input, _mm256_set1_ps(32768.0f));
   __m256 bias = _mm256_or_ps(_mm256_and_ps(v,
         _mm256_castsi256_ps(_mm256_set1_epi32(INT32_MIN))), _mm256_set1_ps(0.5f));
   __m256i magnitude = _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(INT32_MAX));
   __m256i nan_mask = _mm256_cmpgt_epi32(magnitude, _mm256_set1_epi32(0x7f800000));
   v = _mm256_andnot_ps(_mm256_castsi256_ps(nan_mask), _mm256_add_ps(v, bias));
   v = _mm256_min_ps(v, _mm256_set1_ps(32767.0f));
   return _mm256_cvttps_epi32(_mm256_max_ps(v, _mm256_set1_ps(-32768.0f)));
}

UPMIX_TARGET_AVX2
static size_t upmix_pack_quad_avx2(int16_t *out, const float *front,
      const float *rear, size_t frames)
{
   size_t i;
   /* Packing is lane-local. Interleave the two pairs in each half. */
   for (i = 0; i + 3 < frames; i += 4)
   {
      __m256i f = upmix_narrow_eight(_mm256_loadu_ps(front + 2*i));
      __m256i r = upmix_narrow_eight(_mm256_loadu_ps(rear + 2*i));
      __m256i v = _mm256_shuffle_epi32(_mm256_packs_epi32(f, r), _MM_SHUFFLE(3, 1, 2, 0));
      _mm256_storeu_si256((__m256i*)(out + 4*i), v);
   }
   _mm256_zeroupper();
   return i;
}
#endif

static INLINE float upmix_discrete_bass(float state, float coeff, const float *front)
{
   float m = (front[0] + front[1]) * UPMIX_CENTRE_GAIN;
   return audio_upmix_bass_step(state, coeff, m);
}

/* Float stereo and a complete set of discrete speakers to device PCM. */
void audio_upmix_pack_discrete(audio_upmix_t *up, int16_t *out,
      const float *front, const float *extras, const int16_t *pcm,
      unsigned stride, unsigned last, size_t frames)
{
   unsigned ch = up->channels;
   float lfe = up->lfe_state;
   size_t i = 0;
   float coeff = up->lfe_coeff;

   /* The supplied LFE replaces the generated sample, but subsequent
    * stereo upmixes still need the same filter history. */
   if (pcm)
   {
      /* These speakers are already in device format. */
      for (; i + 1 < frames; i += 2)
      {
         __m128i f = upmix_narrow_four(_mm_loadu_ps(front + 2*i));
         __m128i pairs = _mm_packs_epi32(f, f);
         unsigned k;
         for (k = 0; k < 2; k++, out += ch)
         {
            const int16_t *p = pcm + (i+k) * stride;
            int32_t pair = _mm_cvtsi128_si32(pairs);
            memcpy(out, &pair, sizeof(pair));
            pairs = _mm_srli_si128(pairs, 4);
            if (ch != 4)
            {
               lfe = upmix_discrete_bass(lfe, coeff, front + 2 * (i + k));
               if (ch == 6)
                  memcpy(out + 2, p, 2 * sizeof(*p));
               else
                  memcpy(out + 2, p, 4 * sizeof(*p));
            }
            memcpy(out + ch - 2, p + last, 2 * sizeof(*p));
         }
      }
   }
   else if (ch == 4)
   {
#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
      if (upmix_pack_avx2 && stride == 2 && frames >= 8)
      {
         i = upmix_pack_quad_avx2(out, front, extras, frames);
         out += 4 * i;
      }
#endif
      for (; i + 3 < frames; i += 4, out += 16)
      {
         const float *p = extras + i * stride;
         __m128i fronts = _mm_packs_epi32(upmix_narrow_four(_mm_loadu_ps(front + 2*i)),
               upmix_narrow_four(_mm_loadu_ps(front + 2*i + 4)));
         __m128i rears = _mm_packs_epi32(upmix_narrow_four(upmix_load_pairs(p, stride)),
               upmix_narrow_four(upmix_load_pairs(p + 2 * stride, stride)));
         _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(fronts, rears));
         _mm_storeu_si128((__m128i*)(out + 8), _mm_unpackhi_epi32(fronts, rears));
      }
   }
   else if (ch == 8)
   {
      for (; i + 1 < frames; i += 2, out += 16)
      {
         const float *p = extras + i * stride;
         __m128 f = _mm_loadu_ps(front + 2*i);
         __m128 a = upmix_load_pairs(p, stride);
         __m128i first = upmix_narrow_four(_mm_movelh_ps(f, a));
         __m128i second = upmix_narrow_four(_mm_movehl_ps(a, f));
         __m128i r0 = upmix_narrow_four(upmix_load_pairs(p + 2, last - 2));
         __m128i r1 = upmix_narrow_four(upmix_load_pairs(p + stride + 2, last - 2));
         lfe = upmix_discrete_bass(lfe, coeff, front + 2*i);
         lfe = upmix_discrete_bass(lfe, coeff, front + 2*i + 2);
         _mm_storeu_si128((__m128i*)out, _mm_packs_epi32(first, r0));
         _mm_storeu_si128((__m128i*)(out + 8), _mm_packs_epi32(second, r1));
      }
   }
   else
   {
      for (; i + 1 < frames; i += 2, out += 12)
      {
         const float *p = extras + i * stride;
         __m128 f = _mm_loadu_ps(front + 2*i);
         __m128 r = upmix_load_pairs(p, last);
         __m128i a = upmix_narrow_four(_mm_movelh_ps(f, r));
         __m128i b = upmix_narrow_four(_mm_movehl_ps(f, r));
         __m128i tail = upmix_narrow_four(upmix_load_pairs(p + stride, last));
         lfe = upmix_discrete_bass(lfe, coeff, front + 2*i);
         lfe = upmix_discrete_bass(lfe, coeff, front + 2*i + 2);
         _mm_storeu_si128((__m128i*)out, _mm_packs_epi32(a, b));
         _mm_storel_epi64((__m128i*)(out + 8), _mm_packs_epi32(tail, tail));
      }
   }
   for (; i < frames; i++, out += ch)
   {
      unsigned k;
      if (ch != 4)
         lfe = upmix_discrete_bass(lfe, coeff, front + 2*i);
      out[0] = (int16_t)audio_float_to_s16_sat(front[2*i]);
      out[1] = (int16_t)audio_float_to_s16_sat(front[2*i+1]);
      for (k = 0; k < ch - 2; k++)
      {
         size_t pos = i * stride + (k < ch - 4 ? k : last + k - (ch - 4));
         out[k + 2] = pcm ? pcm[pos] : (int16_t)audio_float_to_s16_sat(extras[pos]);
      }
   }
   up->lfe_state = audio_upmix_settle(lfe);
}

static void audio_upmix_narrow_quad(int16_t *out, const int16_t *in,
      const float *extras, unsigned stride, size_t frames)
{
   size_t i;
   /* Each 32-bit lane holds a left/right pair. Alternate front and
    * rear pairs to form four complete quad frames. */
   for (i = 0; i + 3 < frames; i += 4, in += 8, out += 16)
   {
      const float *p = extras + i * stride;
      __m128i fronts = _mm_loadu_si128((const __m128i*)in);
      __m128i rears = _mm_packs_epi32(upmix_narrow_four(upmix_load_pairs(p, stride)),
            upmix_narrow_four(upmix_load_pairs(p + 2 * stride, stride)));
      _mm_storeu_si128((__m128i*)out, _mm_unpacklo_epi32(fronts, rears));
      _mm_storeu_si128((__m128i*)(out + 8), _mm_unpackhi_epi32(fronts, rears));
   }
   for (; i < frames; i++, in += 2, out += 4)
   {
      const float *p = extras + i * stride;
      memcpy(out, in, 2 * sizeof(*out));
      out[2] = (int16_t)audio_float_to_s16_sat(p[0]);
      out[3] = (int16_t)audio_float_to_s16_sat(p[1]);
   }
}

static void audio_upmix_narrow_71(audio_upmix_t *up, int16_t *out,
      const int16_t *in, const float *extras, unsigned stride, unsigned last_pair, size_t frames)
{
   int64_t state = up->lfe_state_q30;
   const int64_t coeff = up->lfe_coeff_q30;
   const unsigned side = last_pair;
   /* Three vectors span two frames. The middle vector straddles the
    * boundary, so each packed frame uses a different half of it. */
   size_t i;
   for (i = 0; i + 1 < frames; i += 2, in += 4, out += 16)
   {
      const float *p = extras + i * stride;
      __m128 mid = upmix_load_pairs(p + side, stride - side);
      __m128i first = upmix_narrow_four(_mm_loadu_ps(p));
      __m128i middle = upmix_narrow_four(mid);
      __m128i last = upmix_narrow_four(upmix_load_pairs(p + stride + 2, side - 2));
      __m128i fronts = _mm_loadl_epi64((const __m128i*)in);
      __m128i a = _mm_slli_si128(_mm_packs_epi32(first, middle), 4);
      __m128i b = _mm_packs_epi32(middle, last);
      b = _mm_slli_si128(_mm_srli_si128(b, 4), 4);
      a = _mm_or_si128(a, _mm_cvtsi32_si128(_mm_cvtsi128_si32(fronts)));
      b = _mm_or_si128(b, _mm_srli_si128(fronts, 4));
      _mm_storeu_si128((__m128i*)out, a);
      _mm_storeu_si128((__m128i*)(out + 8), b);
      state = upmix_advance_bass(upmix_center_q15(in), state, coeff);
      state = upmix_advance_bass(upmix_center_q15(in + 2), state, coeff);
   }
   if (i < frames)
   {
      const float *p = extras + i * stride;
      __m128i first = upmix_narrow_four(_mm_loadu_ps(p));
      __m128 tail = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i*)(p + side)));
      __m128i packed = _mm_packs_epi32(first, upmix_narrow_four(tail));
      memcpy(out, in, 2 * sizeof(*out));
      memcpy(out + 2, &packed, 6 * sizeof(*out));
      state = upmix_advance_bass(upmix_center_q15(in), state, coeff);
   }
   up->lfe_state_q30 = state;
}

void audio_upmix_narrow_surround(audio_upmix_t *up, int16_t *out,
      const int16_t *in, const float *extras, unsigned stride, unsigned last_pair, size_t frames)
{
   if (up->channels == 4)
      audio_upmix_narrow_quad(out, in, extras, stride, frames);
   else if (up->channels == 8)
      audio_upmix_narrow_71(up, out, in, extras, stride, last_pair, frames);
   else
      audio_upmix_integer_output(up, out, in, NULL, extras, stride, last_pair, 2, frames);
}
#endif

static INLINE void audio_upmix_float_output(audio_upmix_t *up, float *out,
      const float *in, const int16_t *pcm, const float *extras,
      const int16_t *extra_pcm, unsigned stride, unsigned last_pair,
      unsigned front_stride, size_t frames)
{
   size_t i;
   float  lfe   = up->lfe_state;
   const float a = up->lfe_coeff;
   const unsigned ch = up->channels;

   if (up->layout == AUDIO_LAYOUT_STEREO)
   {
      if (in)
         memcpy(out, in, frames * 2 * sizeof(float));
      else
         for (i = 0; i < frames; i++)
         {
            out[2 * i] = pcm[front_stride * i] * (1.0f / 32768.0f);
            out[2 * i + 1] = pcm[front_stride * i + 1] * (1.0f / 32768.0f);
         }
      return;
   }
   for (i = 0; i < frames; i++)
   {
      float l = pcm ? pcm[front_stride * i] * (1.0f / 32768.0f) : in[2 * i];
      float r = pcm ? pcm[front_stride * i + 1] * (1.0f / 32768.0f) : in[2 * i + 1];
      float m = (l + r) * UPMIX_CENTRE_GAIN;
      out[up->fl] = l;
      out[up->fr] = r;
      if (!extras && !extra_pcm && up->fc >= 0) out[up->fc] = m;
      if (up->lfe >= 0)
      {
         lfe = audio_upmix_bass_step(lfe, a, m);
         if (!extras && !extra_pcm)
            out[up->lfe] = lfe;
      }
      if (extra_pcm)
      {
         const int16_t *p = extra_pcm + i * stride;
         unsigned k;
         for (k = 0; k < ch - 4; k++)
            out[k + 2] = p[k] * (1.0f / 32768.0f);
         out[ch - 2] = p[last_pair] * (1.0f / 32768.0f);
         out[ch - 1] = p[last_pair + 1] * (1.0f / 32768.0f);
         out += ch;
         continue;
      }
      if (extras)
      {
         const void *tail = extras + i * stride + last_pair;
         if (ch == 6)
            memcpy(out + 2, extras + i * stride, 2 * sizeof(*out));
         else
            memcpy(out + 2, extras + i * stride, 4 * sizeof(*out));
         memcpy(out + ch - 2, tail, 2 * sizeof(*out));
         out += ch;
         continue;
      }
      if (up->bl  >= 0) out[up->bl]  = l * UPMIX_REAR_GAIN;
      if (up->br  >= 0) out[up->br]  = r * UPMIX_REAR_GAIN;
      if (up->sl  >= 0) out[up->sl]  = l * UPMIX_REAR_GAIN;
      if (up->sr  >= 0) out[up->sr]  = r * UPMIX_REAR_GAIN;
      out += ch;
   }
   up->lfe_state = audio_upmix_settle(lfe);
}

void audio_upmix_process(audio_upmix_t *up, float *out, const float *in, size_t frames)
{
   audio_upmix_float_output(up, out, in, NULL, NULL, NULL, 0, 0, 2, frames);
}

void audio_upmix_discrete_f32(audio_upmix_t *up, float *out,
      const float *in, const int16_t *pcm, const float *extras,
      const int16_t *extra_pcm, unsigned stride, unsigned last_pair,
      unsigned front_stride, size_t frames)
{
   audio_upmix_float_output(up, out, in, pcm, extras, extra_pcm, stride,
         last_pair, front_stride, frames);
}

void audio_upmix_strided_pcm(audio_upmix_t *up, void *out, const int16_t *in,
      unsigned front_stride, size_t frames, bool floating)
{
   if (floating)
      audio_upmix_float_output(up, (float*)out, NULL, in, NULL, NULL, 0, 0, front_stride, frames);
   else
      audio_upmix_integer_output(up, (int16_t*)out, in, NULL, NULL, 0, 0, front_stride, frames);
}

void audio_upmix_process_s16_to_float(audio_upmix_t *up, float *out,
      const int16_t *in, size_t frames)
{
   audio_upmix_float_output(up, out, NULL, in, NULL, NULL, 0, 0, 2, frames);
}
