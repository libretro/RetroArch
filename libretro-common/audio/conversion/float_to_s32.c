/* Copyright  (C) 2010-2021 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (float_to_s32.c).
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
/* retro_environment.h spells MSVC's SSE/SSE2 targets as __SSE__/__SSE2__,
 * which the SIMD paths below test. */
#include <retro_environment.h>

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#include <boolean.h>
#include <features/features_cpu.h>
#include <audio/conversion/float_to_s32.h>
#include <audio/conversion/simd.h>

/* The scale is 2^31, and a float has 24 bits of mantissa, so a sample
 * inside [-1, 1) scales to a whole number: truncation is exact and no
 * rounding bias is needed. What has to be handled is the edge: 1.0
 * scales to 2^31, which int32 cannot hold and which the SSE2 convert
 * turns into INT32_MIN, so the value is clamped to the largest float
 * below 2^31 first. NaN is squashed to 0, as the s16 conversion does. */
#define FLOAT_TO_S32_SCALE  2147483648.0f
#define FLOAT_TO_S32_MAX    2147483520.0f   /* largest float below 2^31 */

static int32_t float_to_s32_mask(unsigned valid_bits)
{
   return (valid_bits >= 32) ? (int32_t)~0 : (int32_t)~((1 << (32 - valid_bits)) - 1);
}

static AUDIO_SIMD_BASE void convert_float_to_s32_c(int32_t *s, const float *in,
      size_t len, int32_t mask)
{
   size_t i;
   for (i = 0; i < len; i++)
   {
      float    scaled = in[i] * FLOAT_TO_S32_SCALE;
      uint32_t bits;
      memcpy(&bits, in + i, sizeof(bits));
      if ((bits & 0x7FFFFFFFu) > 0x7F800000u)
         s[i] = 0;
      else if (scaled >= FLOAT_TO_S32_SCALE)
         s[i] = 0x7FFFFFFF & mask;
      else if (scaled <= -FLOAT_TO_S32_SCALE)
         s[i] = (int32_t)(-0x7FFFFFFF - 1);
      else
         s[i] = (int32_t)scaled & mask;
   }
}

#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
#include <arm_neon.h>
static bool float_to_s32_neon_enabled = false;

static AUDIO_NEON_TARGET void float_to_s32_neon(int32_t *s, const float *in,
      size_t len, int32_t mask)
{
   /* vcvtq_s32_f32 saturates and gives NaN -> 0 by itself. */
   float32x4_t vscale = vdupq_n_f32(FLOAT_TO_S32_SCALE);
   int32x4_t   vmask  = vdupq_n_s32(mask);
   while (len >= 8)
   {
      float32x4_t a = vmulq_f32(vld1q_f32(in),     vscale);
      float32x4_t b = vmulq_f32(vld1q_f32(in + 4), vscale);
      vst1q_s32(s,     vandq_s32(vcvtq_s32_f32(a), vmask));
      vst1q_s32(s + 4, vandq_s32(vcvtq_s32_f32(b), vmask));
      in  += 8;
      s   += 8;
      len -= 8;
   }
}

AUDIO_SIMD_BASE void convert_float_to_s32(int32_t *s, const float *in, size_t len,
      unsigned valid_bits)
{
   int32_t mask = float_to_s32_mask(valid_bits);
   if (float_to_s32_neon_enabled && len >= 8)
   {
      size_t count = len & ~(size_t)7;
      float_to_s32_neon(s, in, count, mask);
      s += count;
      in += count;
      len -= count;
   }
   convert_float_to_s32_c(s, in, len, mask);
}

void convert_float_to_s32_init_simd(void)
{
   float_to_s32_neon_enabled = (cpu_features_get() & RETRO_SIMD_NEON) != 0;
}
#else
#if defined(__SSE2__) && (defined(__x86_64__) || defined(__i386__) \
      || defined(_M_X64) || defined(_M_IX86))
#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER >= 1911
#define FLOAT_TO_S32_HAVE_WIDE 1
#define FLOAT_TO_S32_HAVE_AVX512 1
#define FLOAT_TO_S32_TARGET_AVX2
#define FLOAT_TO_S32_TARGET_AVX512
#endif
#elif defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* Clang's immintrin.h for PlayStation and clang-cl only declares the
 * intrinsics of ISAs enabled for the whole build, so per-function
 * targets cannot reach them; build a tier only when the baseline has
 * it (PS5's Zen 2 keeps AVX2, PS4's Jaguar has neither). */
#ifdef __AVX2__
#define FLOAT_TO_S32_HAVE_WIDE 1
#define FLOAT_TO_S32_TARGET_AVX2
#ifdef __AVX512F__
#define FLOAT_TO_S32_HAVE_AVX512 1
#define FLOAT_TO_S32_TARGET_AVX512
#endif
#endif
#elif (defined(__clang__) && __clang_major__ >= 4) \
   || (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 5)
#define FLOAT_TO_S32_HAVE_WIDE 1
#define FLOAT_TO_S32_HAVE_AVX512 1
#define FLOAT_TO_S32_TARGET_AVX2   __attribute__((target("avx2")))
#define FLOAT_TO_S32_TARGET_AVX512 __attribute__((target("avx512f")))
#endif
#endif

#ifdef FLOAT_TO_S32_HAVE_WIDE
#include <immintrin.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define FLOAT_TO_S32_ZEROUPPER() _mm256_zeroupper()
#else
#define FLOAT_TO_S32_ZEROUPPER()
#endif

FLOAT_TO_S32_TARGET_AVX2
static size_t float_to_s32_avx2(int32_t *out, const float *in, size_t len,
      int32_t mask)
{
   size_t i;
   __m256 scale = _mm256_set1_ps(FLOAT_TO_S32_SCALE);
   for (i = 0; len - i >= 8; i += 8)
   {
      __m256i bits = _mm256_loadu_si256((const __m256i*)(in + i));
      __m256i magnitude = _mm256_and_si256(bits, _mm256_set1_epi32(INT32_MAX));
      __m256i nan = _mm256_cmpgt_epi32(magnitude, _mm256_set1_epi32(0x7f800000));
      __m256 x = _mm256_mul_ps(_mm256_castsi256_ps(
               _mm256_andnot_si256(nan, bits)), scale);
      __m256 top = _mm256_cmp_ps(x, scale, _CMP_GE_OQ);
      __m256i result;
      x = _mm256_max_ps(_mm256_min_ps(x, _mm256_set1_ps(FLOAT_TO_S32_MAX)),
            _mm256_set1_ps(-FLOAT_TO_S32_SCALE));
      result = _mm256_blendv_epi8(_mm256_cvttps_epi32(x),
            _mm256_set1_epi32(INT32_MAX), _mm256_castps_si256(top));
      _mm256_storeu_si256((__m256i*)(out + i),
            _mm256_and_si256(result, _mm256_set1_epi32(mask)));
   }
   FLOAT_TO_S32_ZEROUPPER();
   return i;
}

#ifdef FLOAT_TO_S32_HAVE_AVX512
FLOAT_TO_S32_TARGET_AVX512
static __m512i float_to_s32_vector(__m512i bits, int32_t mask)
{
   __m512 scale = _mm512_set1_ps(FLOAT_TO_S32_SCALE);
   __m512i magnitude = _mm512_and_si512(bits, _mm512_set1_epi32(INT32_MAX));
   __mmask16 ordered = _mm512_cmple_epi32_mask(magnitude,
         _mm512_set1_epi32(0x7f800000));
   __m512 x = _mm512_maskz_mul_ps(ordered, _mm512_castsi512_ps(bits), scale);
   __mmask16 top = _mm512_cmp_ps_mask(x, scale, _CMP_GE_OQ);
   __m512i result;
   x = _mm512_max_ps(_mm512_min_ps(x, _mm512_set1_ps(FLOAT_TO_S32_MAX)),
         _mm512_set1_ps(-FLOAT_TO_S32_SCALE));
   result = _mm512_mask_mov_epi32(_mm512_cvttps_epi32(x), top,
         _mm512_set1_epi32(INT32_MAX));
   return _mm512_and_si512(result, _mm512_set1_epi32(mask));
}

FLOAT_TO_S32_TARGET_AVX512
static void float_to_s32_avx512(int32_t *out, const float *in, size_t len,
      int32_t mask)
{
   size_t i;
   for (i = 0; len - i >= 16; i += 16)
   {
      __m512i bits = _mm512_loadu_si512(in + i);
      _mm512_storeu_si512(out + i, float_to_s32_vector(bits, mask));
   }
   if (i < len)
   {
      __mmask16 lanes = (__mmask16)((1u << (len - i)) - 1u);
      __m512i bits = _mm512_maskz_loadu_epi32(lanes, in + i);
      _mm512_mask_storeu_epi32(out + i, lanes, float_to_s32_vector(bits, mask));
   }
   FLOAT_TO_S32_ZEROUPPER();
}
#endif
#endif

#if defined(__SSE2__)
/* -1 = scalar, 0 = SSE2, 1 = AVX2, 2 = AVX-512F. */
static int float_to_s32_tier = -1;

static __m128 float_to_s32_load_sse2(const float *in)
{
   /* A floating-point ordered comparison may disappear under fast-math. */
   __m128i bits = _mm_loadu_si128((const __m128i*)in);
   __m128i magnitude = _mm_and_si128(bits, _mm_set1_epi32(INT32_MAX));
   __m128i nan = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x7f800000));
   return _mm_castsi128_ps(_mm_andnot_si128(nan, bits));
}
#endif

void convert_float_to_s32(int32_t *s, const float *in, size_t len,
      unsigned valid_bits)
{
   int32_t mask = float_to_s32_mask(valid_bits);
#if defined(__SSE2__)
#ifdef FLOAT_TO_S32_HAVE_WIDE
#ifdef FLOAT_TO_S32_HAVE_AVX512
   if (float_to_s32_tier == 2)
   {
      float_to_s32_avx512(s, in, len, mask);
      return;
   }
#endif
   if (float_to_s32_tier == 1)
   {
      size_t done = float_to_s32_avx2(s, in, len, mask);
      convert_float_to_s32_c(s + done, in + done, len - done, mask);
      return;
   }
#endif

   if (float_to_s32_tier == 0)
   {
      __m128  factor = _mm_set1_ps(FLOAT_TO_S32_SCALE);
      __m128  vmax   = _mm_set1_ps(FLOAT_TO_S32_MAX);
      __m128  vmin   = _mm_set1_ps(-FLOAT_TO_S32_SCALE);
      __m128i vmask  = _mm_set1_epi32(mask);
      __m128i vtop   = _mm_set1_epi32(0x7FFFFFFF);

      /* _mm_cvttps_epi32 returns INT32_MIN for NaN and for anything
       * outside int32; the load helper zeroes NaN and the clamp
       * keeps the rest inside, so neither reaches it. A sample at or past
       * full scale is then set to INT32_MAX by hand, since the clamp can
       * only reach the largest float below it. */
      for (; len >= 8; len -= 8, in += 8, s += 8)
      {
         __m128  a  = _mm_mul_ps(float_to_s32_load_sse2(in), factor);
         __m128  b  = _mm_mul_ps(float_to_s32_load_sse2(in + 4), factor);
         __m128i ta, tb, ra, rb;
         ta         = _mm_castps_si128(_mm_cmpge_ps(a, factor));
         tb         = _mm_castps_si128(_mm_cmpge_ps(b, factor));
         a          = _mm_max_ps(_mm_min_ps(a, vmax), vmin);
         b          = _mm_max_ps(_mm_min_ps(b, vmax), vmin);
         ra         = _mm_or_si128(_mm_andnot_si128(ta, _mm_cvttps_epi32(a)),
                                   _mm_and_si128(ta, vtop));
         rb         = _mm_or_si128(_mm_andnot_si128(tb, _mm_cvttps_epi32(b)),
                                   _mm_and_si128(tb, vtop));
         _mm_storeu_si128((__m128i*)s,       _mm_and_si128(ra, vmask));
         _mm_storeu_si128((__m128i*)(s + 4), _mm_and_si128(rb, vmask));
      }
   }
#endif
   convert_float_to_s32_c(s, in, len, mask);
}

void convert_float_to_s32_init_simd(void)
{
#ifdef __SSE2__
   uint64_t cpu = cpu_features_get();
   float_to_s32_tier = (cpu & RETRO_SIMD_SSE2) ? 0 : -1;
#endif
#ifdef FLOAT_TO_S32_HAVE_WIDE
   if (cpu & RETRO_SIMD_AVX2)
      float_to_s32_tier = 1;
#ifdef FLOAT_TO_S32_HAVE_AVX512
   if (cpu & RETRO_SIMD_AVX512)
      float_to_s32_tier = 2;
#endif
#endif
}
#endif
