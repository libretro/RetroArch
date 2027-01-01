/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (comb_bank.h).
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

#ifndef __LIBRETRO_SDK_COMB_BANK_H
#define __LIBRETRO_SDK_COMB_BANK_H

#include <string.h>

#include <retro_inline.h>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define COMB_BANK_SSE2
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON)) && !defined(DONT_WANT_ARM_OPTIMIZATIONS)
#include <arm_neon.h>
#define COMB_BANK_NEON
#endif

#define COMB_BANK_COMBS 4

/* What goes round below this is zero, or it would end among the
 * denormals once the sound has stopped. */
#define COMB_BANK_FLUSH_MIN 1.0e-15f

/* NaN passes through. */
static INLINE float comb_bank_flush(float v)
{
   return (v < COMB_BANK_FLUSH_MIN && v > -COMB_BANK_FLUSH_MIN) ? 0.0f : v;
}

/* Runs n frames of feed through four damped feedback combs for each of
 * two channels, leaving the sum of a channel's in late. line has where
 * each comb reads and writes next, with n frames to go before it wraps;
 * store is each one's lowpass state, and gain what it feeds back, the
 * second channel's after the first's.
 *
 * A comb's lowpass waits on its own last frame, so this goes across the
 * combs, with SIMD four frames of each turned into four combs of a frame
 * and back. The channels go side by side, one's wait filled with the
 * other's work. The last one to three frames go through the same code from
 * a copy: with fused multiply-adds a scalar loop would round them another
 * way, and the output hang on how it was cut into calls. */
static INLINE void comb_bank_run(float *line[2][COMB_BANK_COMBS],
      float store[2][COMB_BANK_COMBS],
      const float *gain, float damping, const float *feed, float **late,
      unsigned n)
{
   unsigned ch, k;
   unsigned i     = 0;
   float undamped = 1.0f - damping;
#if defined(COMB_BANK_SSE2) || defined(COMB_BANK_NEON)
   float rest[2][COMB_BANK_COMBS][4];
   float rest_feed[4], rest_late[2][4];
#endif

#if defined(COMB_BANK_SSE2) || defined(COMB_BANK_NEON)
   if (n & 3)
   {
      unsigned f, m = n & 3, from = n - m;
      memset(rest, 0, sizeof(rest));
      memset(rest_feed, 0, sizeof(rest_feed));
      for (f = 0; f < m; f++)
      {
         rest_feed[f] = feed[from + f];
         for (ch = 0; ch < 2; ch++)
            for (k = 0; k < COMB_BANK_COMBS; k++)
               rest[ch][k][f] = line[ch][k][from + f];
      }
   }
#endif

#if defined(COMB_BANK_SSE2)
   {
      const __m128 vd   = _mm_set1_ps(damping);
      const __m128 vu   = _mm_set1_ps(undamped);
      const __m128 vabs = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
      const __m128 vmin = _mm_set1_ps(COMB_BANK_FLUSH_MIN);
      __m128 g[2], s[2];
      for (ch = 0; ch < 2; ch++)
      {
         g[ch] = _mm_loadu_ps(gain + ch * COMB_BANK_COMBS);
         s[ch] = _mm_loadu_ps(store[ch]);
      }
      for (; i < n; i += 4)
      {
         const unsigned m = n - i;
         const __m128 in  = _mm_loadu_ps(m < 4 ? rest_feed : feed + i);
         for (ch = 0; ch < 2; ch++)
         {
            float *at0 = m < 4 ? rest[ch][0] : line[ch][0] + i;
            float *at1 = m < 4 ? rest[ch][1] : line[ch][1] + i;
            float *at2 = m < 4 ? rest[ch][2] : line[ch][2] + i;
            float *at3 = m < 4 ? rest[ch][3] : line[ch][3] + i;
            __m128 a   = _mm_loadu_ps(at0);
            __m128 b   = _mm_loadu_ps(at1);
            __m128 c   = _mm_loadu_ps(at2);
            __m128 d   = _mm_loadu_ps(at3);
            __m128 t   = s[ch];

            _mm_storeu_ps(m < 4 ? rest_late[ch] : late[ch] + i, _mm_add_ps(_mm_add_ps(
                        _mm_add_ps(a, b), c), d));

            _MM_TRANSPOSE4_PS(a, b, c, d);
            a = t = _mm_add_ps(_mm_mul_ps(a, vu), _mm_mul_ps(t, vd));
            b = t = _mm_add_ps(_mm_mul_ps(b, vu), _mm_mul_ps(t, vd));
            c = t = _mm_add_ps(_mm_mul_ps(c, vu), _mm_mul_ps(t, vd));
            d = t = _mm_add_ps(_mm_mul_ps(d, vu), _mm_mul_ps(t, vd));
            if (m < 4)
               t = m == 1 ? a : (m == 2 ? b : c);
            /* Not less than, so that NaN stays. */
            s[ch] = _mm_and_ps(t, _mm_cmpnlt_ps(_mm_and_ps(t, vabs), vmin));

            a = _mm_mul_ps(a, g[ch]);
            b = _mm_mul_ps(b, g[ch]);
            c = _mm_mul_ps(c, g[ch]);
            d = _mm_mul_ps(d, g[ch]);
            _MM_TRANSPOSE4_PS(a, b, c, d);
#define COMB_BANK_PUT(p, v) \
            v = _mm_add_ps(in, v); \
            _mm_storeu_ps(p, _mm_and_ps(v, \
                     _mm_cmpnlt_ps(_mm_and_ps(v, vabs), vmin)))
            COMB_BANK_PUT(at0, a);
            COMB_BANK_PUT(at1, b);
            COMB_BANK_PUT(at2, c);
            COMB_BANK_PUT(at3, d);
#undef COMB_BANK_PUT
         }
      }
      for (ch = 0; ch < 2; ch++)
         _mm_storeu_ps(store[ch], s[ch]);
   }
#elif defined(COMB_BANK_NEON)
   {
      const float32x4_t vmin = vdupq_n_f32(COMB_BANK_FLUSH_MIN);
      float32x4_t g[2], s[2];
      for (ch = 0; ch < 2; ch++)
      {
         g[ch] = vld1q_f32(gain + ch * COMB_BANK_COMBS);
         s[ch] = vld1q_f32(store[ch]);
      }
#define COMB_BANK_FLUSHED(v) vreinterpretq_f32_u32(vbicq_u32( \
               vreinterpretq_u32_f32(v), vcltq_f32(vabsq_f32(v), vmin)))
#define COMB_BANK_TURN(v) \
            x    = vtrnq_f32(v[0], v[1]); \
            y    = vtrnq_f32(v[2], v[3]); \
            v[0] = vcombine_f32(vget_low_f32(x.val[0]),  vget_low_f32(y.val[0])); \
            v[1] = vcombine_f32(vget_low_f32(x.val[1]),  vget_low_f32(y.val[1])); \
            v[2] = vcombine_f32(vget_high_f32(x.val[0]), vget_high_f32(y.val[0])); \
            v[3] = vcombine_f32(vget_high_f32(x.val[1]), vget_high_f32(y.val[1]))
      for (; i < n; i += 4)
      {
         const unsigned m     = n - i;
         const float32x4_t in = vld1q_f32(m < 4 ? rest_feed : feed + i);
         for (ch = 0; ch < 2; ch++)
         {
            float *at[4];
            float32x4x2_t x, y;
            float32x4_t v[4];
            float32x4_t t = s[ch];
            for (k = 0; k < 4; k++)
            {
               at[k] = m < 4 ? rest[ch][k] : line[ch][k] + i;
               v[k]  = vld1q_f32(at[k]);
            }
            vst1q_f32(m < 4 ? rest_late[ch] : late[ch] + i, vaddq_f32(vaddq_f32(
                        vaddq_f32(v[0], v[1]), v[2]), v[3]));
            COMB_BANK_TURN(v);
            for (k = 0; k < 4; k++)
               v[k] = t = vaddq_f32(vmulq_n_f32(v[k], undamped),
                     vmulq_n_f32(t, damping));
            if (m < 4)
               t = v[m - 1];
            s[ch] = COMB_BANK_FLUSHED(t);
            for (k = 0; k < 4; k++)
               v[k] = vmulq_f32(v[k], g[ch]);
            COMB_BANK_TURN(v);
            for (k = 0; k < 4; k++)
            {
               v[k] = vaddq_f32(in, v[k]);
               vst1q_f32(at[k], COMB_BANK_FLUSHED(v[k]));
            }
         }
      }
#undef COMB_BANK_TURN
#undef COMB_BANK_FLUSHED
      for (ch = 0; ch < 2; ch++)
         vst1q_f32(store[ch], s[ch]);
   }
#endif

#if defined(COMB_BANK_SSE2) || defined(COMB_BANK_NEON)
   if (n & 3)
   {
      unsigned f, m = n & 3, from = n - m;
      for (f = 0; f < m; f++)
         for (ch = 0; ch < 2; ch++)
         {
            late[ch][from + f] = rest_late[ch][f];
            for (k = 0; k < COMB_BANK_COMBS; k++)
               line[ch][k][from + f] = rest[ch][k][f];
         }
   }
#else
   for (; i < n; i++)
      for (ch = 0; ch < 2; ch++)
      {
         float sum = 0.0f;
         for (k = 0; k < COMB_BANK_COMBS; k++)
         {
            float held     = line[ch][k][i];
            float low      = comb_bank_flush(held * undamped
                  + store[ch][k] * damping);
            store[ch][k]   = low;
            line[ch][k][i] = comb_bank_flush(feed[i] + low * gain[ch * COMB_BANK_COMBS + k]);
            sum           += held;
         }
         late[ch][i] = sum;
      }
#endif
}

#endif
