/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_mix.c).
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

#include <retro_environment.h>
#include <string.h>

#include <audio/audio_mix.h>

#if defined(AUDIO_MIX_HAVE_SSE2)
#include <emmintrin.h>
#elif defined(AUDIO_MIX_HAVE_NEON)
#include <arm_neon.h>
#endif

void audio_mix_volume_C(float *s, const float *in, float vol, size_t len)
{
   size_t i;
   for (i = 0; i < len; i++)
      s[i] += in[i] * vol;
}

/* The vector versions do the C loop's multiply and add per sample, so
 * they give the same sums (but for denormals, which 32-bit ARM's NEON
 * takes as zero). */
#if defined(AUDIO_MIX_HAVE_SSE2)
void audio_mix_volume_SSE2(float *s, const float *in, float vol, size_t len)
{
   size_t i       = 0;
   __m128 volume  = _mm_set1_ps(vol);

   for (; i + 8 <= len; i += 8)
   {
      __m128 a = _mm_add_ps(_mm_loadu_ps(s + i),
            _mm_mul_ps(_mm_loadu_ps(in + i),     volume));
      __m128 b = _mm_add_ps(_mm_loadu_ps(s + i + 4),
            _mm_mul_ps(_mm_loadu_ps(in + i + 4), volume));
      _mm_storeu_ps(s + i,     a);
      _mm_storeu_ps(s + i + 4, b);
   }
   if (i + 4 <= len)
   {
      _mm_storeu_ps(s + i, _mm_add_ps(_mm_loadu_ps(s + i),
            _mm_mul_ps(_mm_loadu_ps(in + i), volume)));
      i += 4;
   }
   for (; i < len; i++)
      s[i] += in[i] * vol;
}
#elif defined(AUDIO_MIX_HAVE_NEON)
void audio_mix_volume_NEON(float *s, const float *in, float vol, size_t len)
{
   size_t i            = 0;
   float32x4_t volume  = vdupq_n_f32(vol);

   for (; i + 8 <= len; i += 8)
   {
      float32x4_t a = vaddq_f32(vld1q_f32(s + i),
            vmulq_f32(vld1q_f32(in + i),     volume));
      float32x4_t b = vaddq_f32(vld1q_f32(s + i + 4),
            vmulq_f32(vld1q_f32(in + i + 4), volume));
      vst1q_f32(s + i,     a);
      vst1q_f32(s + i + 4, b);
   }
   if (i + 4 <= len)
   {
      vst1q_f32(s + i, vaddq_f32(vld1q_f32(s + i),
            vmulq_f32(vld1q_f32(in + i), volume)));
      i += 4;
   }
   for (; i < len; i++)
      s[i] += in[i] * vol;
}
#endif

#ifdef AUDIO_MIX_HAVE_AVX_TARGET
#include <immintrin.h>

/* MSVC exposes explicit AVX intrinsics in a baseline x86 build. Keep
 * those instructions inside the functions selected by the CPU check. */
#if defined(_MSC_VER) && !defined(__clang__)
#define AUDIO_MIX_TARGET(isa) __declspec(noinline)
#else
#define AUDIO_MIX_TARGET(isa) __attribute__((target(isa)))
#endif

AUDIO_MIX_TARGET("avx")
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void audio_mix_volume_AVX(float *dst, const float *src, float vol, size_t samples)
{
   size_t i = 0;
   __m256 gain = _mm256_set1_ps(vol);
   for (; samples - i >= 8; i += 8)
   {
      __m256 scaled = _mm256_mul_ps(_mm256_loadu_ps(src + i), gain);
      _mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i), scaled));
   }
   for (; i < samples; i++)
      dst[i] += src[i] * vol;
}

AUDIO_MIX_TARGET("avx")
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void audio_mix_s16_to_float_AVX(float *dst, const int16_t *src,
      float scale, size_t samples)
{
   size_t i = 0;
   __m256 gain = _mm256_set1_ps(scale);
   for (; samples - i >= 8; i += 8)
   {
      __m128i pcm = _mm_loadu_si128((const __m128i*)(src + i));
      __m128i sign = _mm_srai_epi16(pcm, 15);
      __m256i wide = _mm256_insertf128_si256(
            _mm256_castsi128_si256(_mm_unpacklo_epi16(pcm, sign)),
            _mm_unpackhi_epi16(pcm, sign), 1);
      __m256 value = _mm256_cvtepi32_ps(wide);
      _mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i),
               _mm256_mul_ps(value, gain)));
   }
   for (; i < samples; i++)
      dst[i] += src[i] * scale;
}
#endif

#ifdef AUDIO_MIX_HAVE_SSE2
static void audio_mix_add_s16_tail(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples)
{
   size_t i;
   for (i = 0; i < samples; i++)
   {
      int32_t sum = (int32_t)base[i] + pcm[i];
      dst[i] = sum > INT16_MAX ? INT16_MAX :
            (sum < INT16_MIN ? INT16_MIN : (int16_t)sum);
   }
}

void audio_mix_add_s16_SSE2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples)
{
   size_t i = 0;
   for (; samples - i >= 8; i += 8)
   {
      __m128i a = _mm_loadu_si128((const __m128i *)(base + i));
      __m128i b = _mm_loadu_si128((const __m128i *)(pcm + i));
      _mm_storeu_si128((__m128i *)(dst + i), _mm_adds_epi16(a, b));
   }
   if (i < samples)
      audio_mix_add_s16_tail(dst + i, base + i, pcm + i, samples - i);
}

size_t audio_mix_gain_s16_SSE2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16)
{
   size_t i = 0;
   __m128i whole = _mm_set1_epi32(0x10000 | ((uint32_t)gain_q16 >> 16));
   __m128i frac  = _mm_set1_epi16((int16_t)gain_q16);
   __m128i sign  = _mm_set1_epi16(gain_q16 < 0 ? -1 : 0);
   for (; samples - i >= 8; i += 8)
   {
      __m128i x = _mm_loadu_si128((const __m128i*)(pcm + i));
      __m128i game = base ? _mm_loadu_si128((const __m128i*)(base + i))
                          : _mm_setzero_si128();
      /* Correct unsigned high products for negative PCM. Subtract one
       * from a negative product's remainder before testing the half bit,
       * saturating at zero so exact integers stay exact. */
      __m128i hi = _mm_sub_epi16(_mm_mulhi_epu16(x, frac),
            _mm_and_si128(_mm_srai_epi16(x, 15), frac));
      __m128i lo = _mm_mullo_epi16(x, frac);
      __m128i neg = _mm_srli_epi16(_mm_xor_si128(x, sign), 15);
      __m128i part = _mm_add_epi16(hi,
            _mm_srli_epi16(_mm_subs_epu16(lo, neg), 15));
      __m128i ext = _mm_srai_epi16(part, 15);
      /* Pair each sample with its base and multiply by (whole, 1).
       * Saturate only after the fractional contribution is added. */
      __m128i a = _mm_madd_epi16(_mm_unpacklo_epi16(x, game), whole);
      __m128i b = _mm_madd_epi16(_mm_unpackhi_epi16(x, game), whole);
      a = _mm_add_epi32(a, _mm_unpacklo_epi16(part, ext));
      b = _mm_add_epi32(b, _mm_unpackhi_epi16(part, ext));
      _mm_storeu_si128((__m128i*)(dst + i), _mm_packs_epi32(a, b));
   }
   return i;
}

#ifdef AUDIO_MIX_HAVE_AVX2_TARGET
AUDIO_MIX_TARGET("avx2")
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void audio_mix_s16_to_float_AVX2(float *dst, const int16_t *src,
      float scale, size_t samples)
{
   size_t i = 0;
   __m256 gain = _mm256_set1_ps(scale);
   for (; samples - i >= 8; i += 8)
   {
      __m128i packed = _mm_loadu_si128((const __m128i *)(src + i));
      __m256 value   = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(packed));
      _mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i),
               _mm256_mul_ps(value, gain)));
   }
   for (; i < samples; i++)
      dst[i] += src[i] * scale;
}

AUDIO_MIX_TARGET("avx2")
size_t audio_mix_gain_s16_AVX2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16)
{
   size_t i = 0;
   __m256i whole = _mm256_set1_epi32(0x10000 | ((uint32_t)gain_q16 >> 16));
   __m256i frac  = _mm256_set1_epi16((int16_t)gain_q16);
   __m256i sign  = _mm256_set1_epi16(gain_q16 < 0 ? -1 : 0);
   for (; samples - i >= 16; i += 16)
   {
      __m256i x = _mm256_loadu_si256((const __m256i*)(pcm + i));
      __m256i game = base ? _mm256_loadu_si256((const __m256i*)(base + i))
                          : _mm256_setzero_si256();
      /* Correct unsigned high products for negative PCM. Subtract one
       * from a negative product's remainder before testing the half bit,
       * saturating at zero so exact integers stay exact. */
      __m256i hi = _mm256_sub_epi16(_mm256_mulhi_epu16(x, frac),
            _mm256_and_si256(_mm256_srai_epi16(x, 15), frac));
      __m256i lo = _mm256_mullo_epi16(x, frac);
      __m256i neg = _mm256_srli_epi16(_mm256_xor_si256(x, sign), 15);
      __m256i part = _mm256_add_epi16(hi,
            _mm256_srli_epi16(_mm256_subs_epu16(lo, neg), 15));
      __m256i ext = _mm256_srai_epi16(part, 15);
      /* Pair each sample with its base and multiply by (whole, 1).
       * Saturate only after the fractional contribution is added. */
      __m256i a = _mm256_madd_epi16(_mm256_unpacklo_epi16(x, game), whole);
      __m256i b = _mm256_madd_epi16(_mm256_unpackhi_epi16(x, game), whole);
      a = _mm256_add_epi32(a, _mm256_unpacklo_epi16(part, ext));
      b = _mm256_add_epi32(b, _mm256_unpackhi_epi16(part, ext));
      _mm256_storeu_si256((__m256i*)(dst + i), _mm256_packs_epi32(a, b));
   }
   if (samples - i >= 8)
      i += audio_mix_gain_s16_SSE2(dst + i, base ? base + i : NULL,
            pcm + i, samples - i, gain_q16);
   return i;
}

#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
#if !defined(_MSC_VER) || defined(__clang__)
AUDIO_MIX_TARGET("avx512f,avx512bw,avx512vl")
#endif
static __m512i audio_mix_gain_vector(__m512i x, __m512i game, __m512i whole,
      __m512i frac, __m512i sign)
{
   /* Correct unsigned high products for negative PCM. Subtract one
    * from a negative product's remainder before testing the half bit,
    * saturating at zero so exact integers stay exact. */
   __m512i hi = _mm512_sub_epi16(_mm512_mulhi_epu16(x, frac),
         _mm512_and_si512(_mm512_srai_epi16(x, 15), frac));
   __m512i lo = _mm512_mullo_epi16(x, frac);
   __m512i neg = _mm512_srli_epi16(_mm512_xor_si512(x, sign), 15);
   __m512i part = _mm512_add_epi16(hi,
         _mm512_srli_epi16(_mm512_subs_epu16(lo, neg), 15));
   __m512i ext = _mm512_srai_epi16(part, 15);
   /* Pair each sample with its base and multiply by (whole, 1).
    * Saturate only after the fractional contribution is added. */
   __m512i a = _mm512_madd_epi16(_mm512_unpacklo_epi16(x, game), whole);
   __m512i b = _mm512_madd_epi16(_mm512_unpackhi_epi16(x, game), whole);
   a = _mm512_add_epi32(a, _mm512_unpacklo_epi16(part, ext));
   b = _mm512_add_epi32(b, _mm512_unpackhi_epi16(part, ext));
   return _mm512_packs_epi32(a, b);
}

AUDIO_MIX_TARGET("avx512f,avx512bw,avx512vl")
size_t audio_mix_gain_s16_AVX512(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples, int32_t gain_q16)
{
   size_t i = 0;
   __m512i whole = _mm512_set1_epi32(0x10000 | ((uint32_t)gain_q16 >> 16));
   __m512i frac  = _mm512_set1_epi16((int16_t)gain_q16);
   __m512i sign  = _mm512_set1_epi16(gain_q16 < 0 ? -1 : 0);
   for (; samples - i >= 32; i += 32)
   {
      __m512i x = _mm512_loadu_si512(pcm + i);
      __m512i game = base ? _mm512_loadu_si512(base + i) : _mm512_setzero_si512();
      _mm512_storeu_si512(dst + i, audio_mix_gain_vector(x, game, whole, frac, sign));
   }
   /* A complete AVX2 vector needs neither masked loads nor a masked
    * store. This also covers a whole eight-frame stereo block. */
   if (samples - i == 16)
      return i + audio_mix_gain_s16_AVX2(dst + i, base ? base + i : NULL,
            pcm + i, 16, gain_q16);
   if (samples - i == 16)
   {
      /* The packed operations stay within each 128-bit lane, so only
       * the low half is needed for exactly sixteen remaining samples. */
      __m512i x = _mm512_castsi256_si512(
            _mm256_loadu_si256((const __m256i*)(pcm + i)));
      __m512i game = base ? _mm512_castsi256_si512(
            _mm256_loadu_si256((const __m256i*)(base + i))) : _mm512_setzero_si512();
      __m512i sum = audio_mix_gain_vector(x, game, whole, frac, sign);
      _mm256_storeu_si256((__m256i*)(dst + i), _mm512_castsi512_si256(sum));
   }
   else if (i < samples)
   {
      __mmask32 mask = (1u << (samples - i)) - 1u;
      __m512i x = _mm512_maskz_loadu_epi16(mask, pcm + i);
      __m512i game = base ? _mm512_maskz_loadu_epi16(mask, base + i)
                          : _mm512_setzero_si512();
      _mm512_mask_storeu_epi16(dst + i, mask,
            audio_mix_gain_vector(x, game, whole, frac, sign));
   }
   return samples;
}

AUDIO_MIX_TARGET("avx512f,avx512bw")
void audio_mix_add_s16_AVX512(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples)
{
   size_t i = 0;
   for (; samples - i >= 32; i += 32)
   {
      __m512i a = _mm512_loadu_si512(base + i);
      __m512i b = _mm512_loadu_si512(pcm + i);
      _mm512_storeu_si512(dst + i, _mm512_adds_epi16(a, b));
   }
   if (i < samples)
   {
      __mmask32 lanes = (__mmask32)((1u << (samples - i)) - 1u);
      __m512i a = _mm512_maskz_loadu_epi16(lanes, base + i);
      __m512i b = _mm512_maskz_loadu_epi16(lanes, pcm + i);
      _mm512_mask_storeu_epi16(dst + i, lanes, _mm512_adds_epi16(a, b));
   }
}
#endif

AUDIO_MIX_TARGET("avx2")
void audio_mix_add_s16_AVX2(int16_t *dst, const int16_t *base,
      const int16_t *pcm, size_t samples)
{
   size_t i = 0;
   for (; samples - i >= 16; i += 16)
   {
      __m256i a = _mm256_loadu_si256((const __m256i *)(base + i));
      __m256i b = _mm256_loadu_si256((const __m256i *)(pcm + i));
      _mm256_storeu_si256((__m256i *)(dst + i), _mm256_adds_epi16(a, b));
   }
   if (i < samples)
      audio_mix_add_s16_tail(dst + i, base + i, pcm + i, samples - i);
}
#endif
#endif

/* MSVC /fp:fast can fold these comparisons into a clamp that replaces
 * a NaN. Preserve unordered comparisons in the scalar path and tails. */
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_FP_FAST)
#pragma float_control(precise, on, push)
#endif
void audio_mix_clip_C(float *buffer, size_t samples)
{
   size_t i;
   for (i = 0; i < samples; i++)
   {
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0
      /* Finite-math builds may fold floating comparisons into min/max
       * instructions that replace NaNs. Compare binary32 magnitudes. */
      uint32_t bits, magnitude;
      memcpy(&bits, buffer + i, sizeof(bits));
      magnitude = bits & 0x7fffffffu;
      if (magnitude > 0x3f800000u && magnitude <= 0x7f800000u)
      {
         bits = (bits & 0x80000000u) | 0x3f800000u;
         memcpy(buffer + i, &bits, sizeof(bits));
      }
#else
      if (buffer[i] < -1.0f)
         buffer[i] = -1.0f;
      else if (buffer[i] > 1.0f)
         buffer[i] = 1.0f;
#endif
   }
}

#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_FP_FAST)
#pragma float_control(pop)
#endif

/* Select the signed limit only for out-of-range samples. Copying the
 * original bits in the other lanes preserves NaNs and subnormals even
 * with denormals-are-zero enabled on the audio thread. */
#ifdef AUDIO_MIX_HAVE_SSE2
void audio_mix_clip_SSE2(float *buffer, size_t samples)
{
   size_t i = 0;
   const __m128 sign = _mm_set1_ps(-0.0f);
   const __m128 one  = _mm_set1_ps(1.0f);
   for (; samples - i >= 4; i += 4)
   {
      __m128 value = _mm_loadu_ps(buffer + i);
      __m128 magnitude = _mm_andnot_ps(sign, value);
      __m128 limit = _mm_or_ps(one, _mm_and_ps(sign, value));
      __m128 clip = _mm_cmpgt_ps(magnitude, one);
      _mm_storeu_ps(buffer + i, _mm_or_ps(_mm_and_ps(clip, limit),
               _mm_andnot_ps(clip, value)));
   }
   if (i < samples)
      audio_mix_clip_C(buffer + i, samples - i);
}
#endif
#ifdef AUDIO_MIX_HAVE_AVX_TARGET
AUDIO_MIX_TARGET("avx")
void audio_mix_clip_AVX(float *buffer, size_t samples)
{
   size_t i = 0;
   const __m256 sign = _mm256_set1_ps(-0.0f);
   const __m256 one  = _mm256_set1_ps(1.0f);
   for (; samples - i >= 8; i += 8)
   {
      __m256 value = _mm256_loadu_ps(buffer + i);
      __m256 magnitude = _mm256_andnot_ps(sign, value);
      __m256 limit = _mm256_or_ps(one, _mm256_and_ps(sign, value));
      __m256 clip = _mm256_cmp_ps(magnitude, one, _CMP_GT_OQ);
      _mm256_storeu_ps(buffer + i, _mm256_blendv_ps(value, limit, clip));
   }
   if (i < samples)
      audio_mix_clip_C(buffer + i, samples - i);
}
#endif

#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
#if !defined(_MSC_VER) || defined(__clang__)
AUDIO_MIX_TARGET("avx512f")
#endif
static __m512i audio_mix_clip_vector(__m512i value)
{
   __m512i sign = _mm512_set1_epi32(INT32_MIN);
   __m512i one = _mm512_set1_epi32(0x3f800000);
   __m512i magnitude = _mm512_andnot_si512(sign, value);
   __m512i limit = _mm512_or_si512(one, _mm512_and_si512(sign, value));
   __mmask16 clip = _mm512_cmp_ps_mask(_mm512_castsi512_ps(magnitude),
         _mm512_castsi512_ps(one), _CMP_GT_OQ);
   return _mm512_mask_mov_epi32(value, clip, limit);
}

AUDIO_MIX_TARGET("avx512f")
void audio_mix_clip_AVX512(float *buffer, size_t samples)
{
   size_t i = 0;
   for (; samples - i >= 16; i += 16)
   {
      __m512i value = _mm512_loadu_si512(buffer + i);
      _mm512_storeu_si512(buffer + i, audio_mix_clip_vector(value));
   }
   if (i < samples)
   {
      __mmask16 lanes = (__mmask16)((1u << (samples - i)) - 1);
      __m512i value = _mm512_maskz_loadu_epi32(lanes, buffer + i);
      _mm512_mask_storeu_epi32(buffer + i, lanes, audio_mix_clip_vector(value));
   }
}
#endif

#ifdef AUDIO_MIX_HAVE_AVX512_GAIN
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__AVX2__)
#pragma float_control(precise, on, push)
#endif
AUDIO_MIX_TARGET("avx512f")
void audio_mix_volume_AVX512(float *dst, const float *src, float vol,
      size_t samples)
{
   size_t i = 0;
   __m512 gain = _mm512_set1_ps(vol);
   for (; samples - i >= 16; i += 16)
   {
      __m512 scaled = _mm512_mul_ps(_mm512_loadu_ps(src + i), gain);
#if defined(__GNUC__) && !defined(__FMA__)
      /* Keep the product rounded separately, as in the AVX kernel. */
      __asm__("" : "+v"(scaled));
#endif
      _mm512_storeu_ps(dst + i, _mm512_add_ps(_mm512_loadu_ps(dst + i), scaled));
   }
   if (i < samples)
      audio_mix_volume_AVX(dst + i, src + i, vol, samples - i);
}

AUDIO_MIX_TARGET("avx512f")
void audio_mix_s16_to_float_AVX512(float *dst, const int16_t *src, float scale,
      size_t samples)
{
   size_t i = 0;
   __m512 gain = _mm512_set1_ps(scale);
   for (; samples - i >= 16; i += 16)
   {
      __m256i pcm = _mm256_loadu_si256((const __m256i*)(src + i));
      __m512 value = _mm512_cvtepi32_ps(_mm512_cvtepi16_epi32(pcm));
      __m512 scaled = _mm512_mul_ps(value, gain);
#if defined(__GNUC__) && !defined(__FMA__)
      /* Keep the product rounded separately, as in the AVX2 kernel. */
      __asm__("" : "+v"(scaled));
#endif
      _mm512_storeu_ps(dst + i, _mm512_add_ps(_mm512_loadu_ps(dst + i), scaled));
   }
   if (i < samples)
      audio_mix_s16_to_float_AVX2(dst + i, src + i, scale, samples - i);
}
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__AVX2__)
#pragma float_control(pop)
#endif
#endif
