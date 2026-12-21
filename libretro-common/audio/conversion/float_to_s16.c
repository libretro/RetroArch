/* Copyright  (C) 2010-2021 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (float_to_s16.c).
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

#include <retro_inline.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ALTIVEC__)
#include <altivec.h>
#endif

#include <features/features_cpu.h>
#include <audio/conversion/simd.h>
#include <audio/conversion/float_to_s16.h>

/* The scalar rule every vector body matches: x * 32768, NaN -> 0,
 * round half away from zero, saturate. */
static int16_t float_to_s16_sample(float value)
{
   float scaled = value * 0x8000;
   uint32_t bits;
   /* Test the representation since fast-math can discard a NaN comparison. */
   memcpy(&bits, &scaled, sizeof(bits));
   if ((bits & 0x7fffffffu) > 0x7f800000u)
      return 0;
   scaled += scaled >= 0.0f ? 0.5f : -0.5f;
   if (scaled > 32767.0f)
      return INT16_MAX;
   if (scaled < -32768.0f)
      return INT16_MIN;
   return (int16_t)(int32_t)scaled;
}

static AUDIO_SIMD_BASE void float_to_s16_scalar(int16_t *s, const float *in, size_t len)
{
   size_t i;
   for (i = 0; i < len; i++)
      s[i] = float_to_s16_sample(in[i]);
}

#if (defined(AUDIO_HAVE_NEON) || defined(HAVE_NEON))
static bool float_to_s16_neon_enabled = false;
#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
void convert_float_s16_asm(int16_t *s, const float *in, size_t len);
#else
#include <arm_neon.h>
#define FLOAT_TO_S16_NEON_INTRINSICS 1

static AUDIO_NEON_TARGET INLINE int16x4_t float_to_s16_neon_four(float32x4_t input)
{
   float32x4_t scaled = vmulq_n_f32(input, 32768.0f);
   uint32x4_t sign = vandq_u32(vreinterpretq_u32_f32(scaled),
         vdupq_n_u32(0x80000000u));
   float32x4_t bias = vreinterpretq_f32_u32(vorrq_u32(sign,
         vreinterpretq_u32_f32(vdupq_n_f32(0.5f))));
   return vqmovn_s32(vcvtq_s32_f32(vaddq_f32(scaled, bias)));
}

static AUDIO_NEON_TARGET INLINE int16x8_t float_to_s16_neon_eight(const float *in)
{
   return vcombine_s16(float_to_s16_neon_four(vld1q_f32(in)),
         float_to_s16_neon_four(vld1q_f32(in + 4)));
}

static AUDIO_NEON_TARGET void float_to_s16_left_neon(int16_t *dst,
      const float *in, size_t count)
{
   size_t i;
   for (i = 0; i < count; i += 4)
   {
      float32x4x2_t stereo = vld2q_f32(in + 2 * i);
      vst1_s16(dst + i, float_to_s16_neon_four(stereo.val[0]));
   }
}

static AUDIO_NEON_TARGET void float_to_s16_add_neon(int16_t *dst,
      const int16_t *game, const float *in, size_t count)
{
   size_t i;
   for (i = 0; i < count; i += 8)
   {
      int16x8_t pcm = float_to_s16_neon_eight(in + i);
      vst1q_s16(dst + i, vqaddq_s16(vld1q_s16(game + i), pcm));
   }
}

static AUDIO_NEON_TARGET void float_to_s16_neon(int16_t *s, const float *in, size_t len)
{
   while (len >= 8)
   {
      vst1q_s16(s, float_to_s16_neon_eight(in));
      in  += 8;
      s   += 8;
      len -= 8;
   }
   /* Read only complete groups within this span. A short commit may
    * resume at an odd sample, so leave a lone value to the scalar rule. */
   if (len >= 4)
   {
      vst1_s16(s, float_to_s16_neon_four(vld1q_f32(in)));
      in += 4;
      s += 4;
      len -= 4;
   }
   if (len >= 2)
   {
      float32x2_t pair = vld1_f32(in);
      int16x4_t pcm = float_to_s16_neon_four(vcombine_f32(pair, pair));
      vst1_lane_s16(s, pcm, 0);
      vst1_lane_s16(s + 1, pcm, 1);
      in += 2;
      s += 2;
      len -= 2;
   }
   if (len)
      *s = float_to_s16_sample(*in);
}
#endif

AUDIO_SIMD_BASE void convert_float_to_s16(int16_t *s, const float *in, size_t len)
{
#ifdef HAVE_ARM_NEON_ASM_OPTIMIZATIONS
   if (float_to_s16_neon_enabled && len >= 8)
   {
      size_t count = len & ~(size_t)7;
      convert_float_s16_asm(s, in, count);
      s += count;
      in += count;
      len -= count;
   }
#else
   if (float_to_s16_neon_enabled && len >= 2)
   {
      float_to_s16_neon(s, in, len);
      return;
   }
#endif
   float_to_s16_scalar(s, in, len);
}

void convert_float_to_s16_init_simd(void)
{
   uint64_t cpu = cpu_features_get();

   float_to_s16_neon_enabled = (cpu & RETRO_SIMD_NEON) != 0;
}
#else
#if defined(__SSE2__) || defined(__ALTIVEC__)
static bool float_to_s16_base_simd;
#endif

/* AVX, AVX2 and AVX-512 forms of the SSE2 loop below, built per function and
 * chosen by convert_float_to_s16_init_simd(), so older CPUs keep SSE2
 * and compilers without per-function targets leave them out. They run
 * the SSE2 arithmetic step for step, so every target still yields the
 * same s16 for the same float. */
#if defined(__SSE2__) && (defined(__x86_64__) || defined(__i386__) \
      || defined(_M_X64) || defined(_M_IX86))
#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER >= 1911
#define FLOAT_TO_S16_HAVE_WIDE 1
#define FLOAT_TO_S16_HAVE_AVX512 1
#define FLOAT_TO_S16_TARGET_AVX
#define FLOAT_TO_S16_TARGET_AVX2
#define FLOAT_TO_S16_TARGET_AVX512
#endif
#elif defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* Clang's immintrin.h for PlayStation and clang-cl only declares the
 * intrinsics of ISAs enabled for the whole build, so per-function
 * targets cannot reach them; build a tier only when the baseline has
 * it (PS5's Zen 2 keeps AVX2, PS4's Jaguar has neither). */
#ifdef __AVX2__
#define FLOAT_TO_S16_HAVE_WIDE 1
#define FLOAT_TO_S16_TARGET_AVX
#define FLOAT_TO_S16_TARGET_AVX2
#ifdef __AVX512F__
#define FLOAT_TO_S16_HAVE_AVX512 1
#define FLOAT_TO_S16_TARGET_AVX512
#endif
#endif
#elif (defined(__clang__) && __clang_major__ >= 4) \
   || (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 5)
#define FLOAT_TO_S16_HAVE_WIDE 1
#define FLOAT_TO_S16_HAVE_AVX512 1
#define FLOAT_TO_S16_TARGET_AVX    __attribute__((target("avx")))
#define FLOAT_TO_S16_TARGET_AVX2   __attribute__((target("avx2")))
#define FLOAT_TO_S16_TARGET_AVX512 __attribute__((target("avx512f")))
#endif
#endif

#ifdef FLOAT_TO_S16_HAVE_WIDE
#include <immintrin.h>
#include <boolean.h>

/* 0 = SSE2, 1 = AVX, 2 = AVX2, 3 = AVX-512F; set once by init, before audio runs. */
static int float_to_s16_tier = 0;

#ifdef FLOAT_TO_S16_TEST_HOOKS
/* -1 leaves the tier alone; otherwise caps it for a test. */
int float_to_s16_tier_cap = -1;
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define FLOAT_TO_S16_ZEROUPPER() _mm256_zeroupper()
#else
#define FLOAT_TO_S16_ZEROUPPER()
#endif

/* AVX can round eight samples at once. Pack and optionally add
 * in 128-bit lanes. Keep SSE2's integer NaN test on fast-math builds
 * where the compiler may discard the ordered comparison. */
#if !defined(_M_FP_FAST) && (!defined(__FINITE_MATH_ONLY__) || !__FINITE_MATH_ONLY__)
#define FLOAT_TO_S16_HAVE_AVX 1
FLOAT_TO_S16_TARGET_AVX
static INLINE __m128i float_to_s16_avx_eight(const float *in)
{
   const __m256 sign = _mm256_castsi256_ps(_mm256_set1_epi32(INT32_MIN));
   __m256 x = _mm256_mul_ps(_mm256_loadu_ps(in), _mm256_set1_ps(32768.0f));
   __m256 bias = _mm256_or_ps(_mm256_and_ps(x, sign), _mm256_set1_ps(0.5f));
   __m256i rounded;
   x = _mm256_and_ps(x, _mm256_cmp_ps(x, x, _CMP_ORD_Q));
   x = _mm256_min_ps(_mm256_add_ps(x, bias), _mm256_set1_ps(32767.0f));
   rounded = _mm256_cvttps_epi32(_mm256_max_ps(x, _mm256_set1_ps(-32768.0f)));
   return _mm_packs_epi32(_mm256_castsi256_si128(rounded),
         _mm256_extractf128_si256(rounded, 1));
}

FLOAT_TO_S16_TARGET_AVX
static void float_to_s16_avx(int16_t *dst, const float *in, size_t count)
{
   /* Capture the end before overlapping stores can overwrite input. */
   size_t i, last = count - 8;
   __m128i tail = float_to_s16_avx_eight(in + last);
   for (i = 0; i < last; i += 8)
      _mm_storeu_si128((__m128i*)(dst + i), float_to_s16_avx_eight(in + i));
   _mm_storeu_si128((__m128i*)(dst + last), tail);
   FLOAT_TO_S16_ZEROUPPER();
}

FLOAT_TO_S16_TARGET_AVX
static void float_to_s16_add_avx(int16_t *dst, const float *in, size_t count,
      const int16_t *game)
{
   size_t i;
   for (i = 0; i < count; i += 8)
   {
      __m128i pcm = float_to_s16_avx_eight(in + i);
      __m128i base = _mm_loadu_si128((const __m128i*)(game + i));
      _mm_storeu_si128((__m128i*)(dst + i), _mm_adds_epi16(base, pcm));
   }
   FLOAT_TO_S16_ZEROUPPER();
}
#endif

/* Convert two vectors and pack them in sample order. */
FLOAT_TO_S16_TARGET_AVX2
static INLINE __m256i float_to_s16_pair(const float *in)
{
   const __m256 factor   = _mm256_set1_ps((float)0x8000);
   const __m256 half     = _mm256_set1_ps(0.5f);
   const __m256 signmask = _mm256_castsi256_ps(
         _mm256_set1_epi32((int)0x80000000));
   const __m256 vmax     = _mm256_set1_ps( 32767.0f);
   const __m256 vmin     = _mm256_set1_ps(-32768.0f);

   __m256 a = _mm256_mul_ps(_mm256_loadu_ps(in), factor);
   __m256 b = _mm256_mul_ps(_mm256_loadu_ps(in + 8), factor);
   /* Form the bias independently of NaN masking. Either sign of
    * half truncates to zero after an unordered lane is cleared. */
   __m256 bias_a = _mm256_or_ps(_mm256_and_ps(a, signmask), half);
   __m256 bias_b = _mm256_or_ps(_mm256_and_ps(b, signmask), half);
   __m256i packed;
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
   /* Clang can fold ordered comparisons to true under fast-math. */
   __m256i limit = _mm256_set1_epi32(0x7f800000);
   __m256i mask  = _mm256_set1_epi32(INT32_MAX);
   a = _mm256_andnot_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(
            _mm256_and_si256(_mm256_castps_si256(a), mask), limit)), a);
   b = _mm256_andnot_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(
            _mm256_and_si256(_mm256_castps_si256(b), mask), limit)), b);
#else
   a = _mm256_and_ps(a, _mm256_cmp_ps(a, a, _CMP_ORD_Q));
   b = _mm256_and_ps(b, _mm256_cmp_ps(b, b, _CMP_ORD_Q));
#endif
   a = _mm256_max_ps(_mm256_min_ps(_mm256_add_ps(a, bias_a), vmax), vmin);
   b = _mm256_max_ps(_mm256_min_ps(_mm256_add_ps(b, bias_b), vmax), vmin);
   /* packs works per 128-bit lane: a0-3 b0-3 a4-7 b4-7; the
    * permute restores sample order. */
   packed = _mm256_packs_epi32(_mm256_cvttps_epi32(a),
         _mm256_cvttps_epi32(b));
   return _mm256_permute4x64_epi64(packed, 0xD8);
}

FLOAT_TO_S16_TARGET_AVX2
static void float_to_s16_avx2(int16_t *s, const float *in, size_t len)
{
   size_t i;
   /* The last vector ends exactly at the span boundary. Read it
    * before any overlapping store, including in-place narrowing. */
   size_t last = len - 16;
   __m256i tail = float_to_s16_pair(in + last);
   for (i = 0; i < last; i += 16)
      _mm256_storeu_si256((__m256i*)(s + i), float_to_s16_pair(in + i));
   _mm256_storeu_si256((__m256i*)(s + last), tail);
   FLOAT_TO_S16_ZEROUPPER();
}

FLOAT_TO_S16_TARGET_AVX2
static void float_to_s16_add_avx2(int16_t *dst,
      const int16_t *game, const float *in, size_t len)
{
   size_t i;
   for (i = 0; i < len; i += 16)
   {
      __m256i base = _mm256_loadu_si256((const __m256i*)(game + i));
      __m256i pcm = float_to_s16_pair(in + i);
      _mm256_storeu_si256((__m256i*)(dst + i), _mm256_adds_epi16(base, pcm));
   }
   FLOAT_TO_S16_ZEROUPPER();
}

/* Sixteen samples a step, the last step masked: the loads and the
 * saturating narrow-and-store skip lanes past the end instead of a
 * scalar tail, so it converts the whole buffer. */
#ifdef FLOAT_TO_S16_HAVE_AVX512
FLOAT_TO_S16_TARGET_AVX512
static __m512i float_to_s16_vector(__m512 input)
{
   const __m512  factor   = _mm512_set1_ps((float)0x8000);
   const __m512i half     = _mm512_castps_si512(_mm512_set1_ps(0.5f));
   const __m512i signmask = _mm512_set1_epi32((int)0x80000000);
   const __m512  vmax     = _mm512_set1_ps( 32767.0f);
   const __m512  vmin     = _mm512_set1_ps(-32768.0f);

   __m512 x = _mm512_mul_ps(input, factor);
   __m512    bias;
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
   __m512i magnitude = _mm512_andnot_si512(signmask, _mm512_castps_si512(x));
   __mmask16 ordered = _mm512_cmple_epi32_mask(magnitude,
         _mm512_set1_epi32(0x7f800000));
#else
   __mmask16 ordered = _mm512_cmp_ps_mask(x, x, _CMP_ORD_Q);
#endif
   /* Select the sign bit from x and the remaining bits from 0.5. */
   bias = _mm512_castsi512_ps(_mm512_ternarylogic_epi32(
            half, _mm512_castps_si512(x), signmask, 0xf8));
   /* Compute the bias independently and silence NaNs during rounding. */
   x = _mm512_maskz_add_ps(ordered, x, bias);
   x = _mm512_max_ps(_mm512_min_ps(x, vmax), vmin);
   return _mm512_cvttps_epi32(x);
}

FLOAT_TO_S16_TARGET_AVX512
static void float_to_s16_add_avx512(int16_t *dst,
      const int16_t *game, const float *in, size_t len)
{
   size_t i;
   for (i = 0; i < len; i += 16)
   {
      __m256i base = _mm256_loadu_si256((const __m256i*)(game + i));
      __m512i pcm = float_to_s16_vector(_mm512_loadu_ps(in + i));
      __m256i sum = _mm256_adds_epi16(base, _mm512_cvtsepi32_epi16(pcm));
      _mm256_storeu_si256((__m256i*)(dst + i), sum);
   }
   FLOAT_TO_S16_ZEROUPPER();
}

FLOAT_TO_S16_TARGET_AVX512
static void float_to_s16_avx512(int16_t *s, const float *in, size_t len)
{
   size_t i;
   for (i = 0; len - i >= 16; i += 16)
   {
      __m512i pcm = float_to_s16_vector(_mm512_loadu_ps(in + i));
      _mm512_mask_cvtsepi32_storeu_epi16(s + i, 0xffff, pcm);
   }
   if (i < len)
   {
      __mmask16 m = (__mmask16)((1u << (len - i)) - 1u);
      __m512i pcm = float_to_s16_vector(_mm512_maskz_loadu_ps(m, in + i));
      _mm512_mask_cvtsepi32_storeu_epi16(s + i, m, pcm);
   }
   FLOAT_TO_S16_ZEROUPPER();
}
#endif
#endif

#if defined(_MIPS_ARCH_ALLEGREX)
/* Eight samples from c100/c110 to s16 pairs in c100, by the scalar
 * rule: x + sgn(x) * 2^-16 (s300) is x * 32768 + 0.5 away from zero,
 * one exponent step from the scaled form, so it rounds identically;
 * NaN lanes take c310's zero; vf2iz truncates at scale 15, and the
 * integer goes back through float to scale 16 so vi2s takes the
 * saturated sample from the high half instead of flooring a fraction. */
#define FLOAT_TO_S16_VFPU_BODY \
   "vsgn.q   c120, c100              \n" \
   "vsgn.q   c130, c110              \n" \
   "vscl.q   c120, c120, s300        \n" \
   "vscl.q   c130, c130, s300        \n" \
   "vadd.q   c100, c100, c120        \n" \
   "vadd.q   c110, c110, c130        \n" \
   "vcmp.q   EN, c100, c100          \n" \
   "vcmovt.q c100, c310, 6           \n" \
   "vcmp.q   EN, c110, c110          \n" \
   "vcmovt.q c110, c310, 6           \n" \
   "vf2iz.q  c100, c100, 15          \n" \
   "vf2iz.q  c110, c110, 15          \n" \
   "vi2f.q   c100, c100, 0           \n" \
   "vi2f.q   c110, c110, 0           \n" \
   "vf2iz.q  c100, c100, 16          \n" \
   "vf2iz.q  c110, c110, 16          \n" \
   "vi2s.q   c100, c100              \n" \
   "vi2s.q   c102, c110              \n" \
   "sv.q     c100,  0(%1)            \n"
#endif

#if defined(__SSE2__)
static INLINE __m128i float_to_s16_sse2_pack(__m128 a, __m128 b)
{
   __m128 factor     = _mm_set1_ps((float)0x8000);
   __m128 half       = _mm_set1_ps(0.5f);
   __m128 signmask   = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000));
   __m128 vmax       = _mm_set1_ps( 32767.0f);
   __m128 vmin       = _mm_set1_ps(-32768.0f);
   /* Round half away from zero: add copysign(0.5, x) then truncate.
    * This matches the scalar fallback and every other SIMD variant
    * bit-for-bit, so the same float buffer yields identical s16 output
    * on all targets (netplay / rewind / regression fixtures).
    *
    * NaN is squashed to +0.0 and the biased value clamped into the s16
    * range before the convert: _mm_cvttps_epi32 returns INT32_MIN for
    * NaN and for anything outside int32, which _mm_packs_epi32 then
    * saturates to -32768 - so a NaN or a large positive sample became
    * full-scale negative. NEON and AltiVec already give NaN -> 0 with
    * correct saturation. */

   __m128 res_a   = _mm_mul_ps(a, factor); /* next four samples * 32768 */
   __m128 res_b   = _mm_mul_ps(b, factor); /* the *next* next four   */
   __m128 bias_a = _mm_or_ps(_mm_and_ps(res_a, signmask), half);
   __m128 bias_b = _mm_or_ps(_mm_and_ps(res_b, signmask), half);
   __m128i ints_a, ints_b;
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
   /* Clang can fold ordered comparisons to true under fast-math. */
   __m128i limit = _mm_set1_epi32(0x7f800000);
   __m128i mask  = _mm_set1_epi32(INT32_MAX);
   res_a = _mm_andnot_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(
            _mm_and_si128(_mm_castps_si128(res_a), mask), limit)), res_a);
   res_b = _mm_andnot_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(
            _mm_and_si128(_mm_castps_si128(res_b), mask), limit)), res_b);
#else
   res_a          = _mm_and_ps(res_a, _mm_cmpord_ps(res_a, res_a));
   res_b          = _mm_and_ps(res_b, _mm_cmpord_ps(res_b, res_b));
#endif
   res_a          = _mm_max_ps(_mm_min_ps(_mm_add_ps(res_a, bias_a), vmax), vmin);
   res_b          = _mm_max_ps(_mm_min_ps(_mm_add_ps(res_b, bias_b), vmax), vmin);
   ints_a         = _mm_cvttps_epi32(res_a); /* rounded, truncating cvt */
   ints_b         = _mm_cvttps_epi32(res_b);
   return _mm_packs_epi32(ints_a, ints_b);
}

static INLINE __m128i float_to_s16_sse2_pair(const float *in)
{
   return float_to_s16_sse2_pack(_mm_loadu_ps(in), _mm_loadu_ps(in + 4));
}
#endif

/* The SSE2 / AltiVec / Allegrex loop and the scalar tail. */
static AUDIO_SIMD_BASE void convert_float_to_s16_base(int16_t *s, const float *in, size_t len)
{
   size_t i          = 0;
#if defined(__SSE2__)
   if (float_to_s16_base_simd && len > 8)
   {
      size_t last = len - 8;
      __m128i tail = float_to_s16_sse2_pair(in + last);
      for (; i < last; i += 8)
         _mm_storeu_si128((__m128i*)(s + i), float_to_s16_sse2_pair(in + i));
      _mm_storeu_si128((__m128i*)(s + last), tail);
      return;
   }
   if (float_to_s16_base_simd && len >= 4)
   {
      /* Pack the first and last four samples. Any overlap stores
       * identical PCM, and both loads precede either store. */
      __m128i pcm = float_to_s16_sse2_pack(_mm_loadu_ps(in),
            _mm_loadu_ps(in + (len - 4)));
      _mm_storel_epi64((__m128i*)s, pcm);
      _mm_storel_epi64((__m128i*)(s + (len - 4)), _mm_srli_si128(pcm, 8));
      return;
   }
   if (float_to_s16_base_simd && len == 2)
   {
      __m128 pair = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)in);
      int32_t pcm = _mm_cvtsi128_si32(float_to_s16_sse2_pack(pair, pair));
      memcpy(s, &pcm, sizeof(pcm));
      return;
   }
#elif defined(__ALTIVEC__)
   /* Unaligned loads/store is a bit expensive,
    * so we optimize for the good path (very likely). */
   if (float_to_s16_base_simd && ((uintptr_t)s & 15) + ((uintptr_t)in & 15) == 0)
   {
      const vector float        vscale =
         (vector float){32768.0f, 32768.0f, 32768.0f, 32768.0f};
      const vector float        vzero  =
         (vector float){0.0f, 0.0f, 0.0f, 0.0f};
      const vector float        vhalf  =
         (vector float){0.5f, 0.5f, 0.5f, 0.5f};
      const vector unsigned int vsign  =
         (vector unsigned int){0x80000000u, 0x80000000u,
                               0x80000000u, 0x80000000u};
      /* Round half away from zero, matching the scalar/SSE2/NEON paths. */
      for (; len >= 8; len -= 8, in += 8, s += 8)
      {
         vector float       input0  = vec_ld( 0, in);
         vector float       input1  = vec_ld(16, in);
         vector float       sc0     = vec_madd(input0, vscale, vzero);
         vector float       sc1     = vec_madd(input1, vscale, vzero);
         vector float       b0      = (vector float)vec_or(
               vec_and((vector unsigned int)sc0, vsign),
               (vector unsigned int)vhalf);
         vector float       b1      = (vector float)vec_or(
               vec_and((vector unsigned int)sc1, vsign),
               (vector unsigned int)vhalf);
         vector signed int  result0 = vec_cts(vec_add(sc0, b0), 0);
         vector signed int  result1 = vec_cts(vec_add(sc1, b1), 0);
         vec_st(vec_packs(result0, result1), 0, s);
      }
   }
#elif defined(_MIPS_ARCH_ALLEGREX)
   /* lv.q and sv.q take only 16-byte aligned addresses, and callers
    * convert into ring and lent regions at any offset. The head runs
    * scalar up to the first aligned output; float input is 4-byte
    * aligned, so lvl.q/lvr.q read it wherever lv.q cannot. */
   if (!((uintptr_t)in & 3) && len >= 8)
   {
      size_t head = (((uintptr_t)0 - (uintptr_t)s) & 15) >> 1;
      float_to_s16_scalar(s, in, head);
      i = head;
      if (i + 8 <= len)
      {
         __asm__ (
               ".set    push                 \n"
               ".set    noreorder            \n"
               "mtv     %0, s300             \n"
               "vzero.q c310                 \n"
               ".set    pop                  \n"
               :: "r"((uint32_t)0x37800000u)); /* 2^-16 */
         if (!((uintptr_t)(in + i) & 15))
            for (; i + 8 <= len; i += 8)
               __asm__ (
                     ".set    push                 \n"
                     ".set    noreorder            \n"
                     "lv.q    c100,  0(%0)         \n"
                     "lv.q    c110, 16(%0)         \n"
                     FLOAT_TO_S16_VFPU_BODY
                     ".set    pop                  \n"
                     :: "r"(in + i), "r"(s + i) : "memory");
         else
            for (; i + 8 <= len; i += 8)
               __asm__ (
                     ".set    push                 \n"
                     ".set    noreorder            \n"
                     "lvl.q   c100, 12(%0)         \n"
                     "lvr.q   c100,  0(%0)         \n"
                     "lvl.q   c110, 28(%0)         \n"
                     "lvr.q   c110, 16(%0)         \n"
                     FLOAT_TO_S16_VFPU_BODY
                     ".set    pop                  \n"
                     :: "r"(in + i), "r"(s + i) : "memory");
      }
   }
#endif

   /* Stray samples, and every sample where no vector body exists. */
   float_to_s16_scalar(s + i, in + i, len - i);
}

#ifdef FLOAT_TO_S16_HAVE_WIDE
static int float_to_s16_active_tier(void)
{
   int tier = float_to_s16_tier;
#ifdef FLOAT_TO_S16_TEST_HOOKS
   if (float_to_s16_tier_cap >= 0 && tier > float_to_s16_tier_cap)
      tier = float_to_s16_tier_cap;
#endif
   return tier;
}
#endif

AUDIO_SIMD_BASE void convert_float_to_s16(int16_t *s, const float *in, size_t len)
{
#ifdef FLOAT_TO_S16_HAVE_WIDE
   int tier = float_to_s16_active_tier();
#ifdef FLOAT_TO_S16_HAVE_AVX512
   if (tier == 3)
   {
      float_to_s16_avx512(s, in, len);
      return;
   }
#endif
   if (tier == 2 && len >= 16)
   {
      float_to_s16_avx2(s, in, len);
      return;
   }
#ifdef FLOAT_TO_S16_HAVE_AVX
   /* AVX also covers spans too short for the AVX2 pair. */
   if (tier && len >= 8)
   {
      float_to_s16_avx(s, in, len);
      return;
   }
#endif
#endif
   convert_float_to_s16_base(s, in, len);
}

void convert_float_to_s16_init_simd(void)
{
#if defined(__SSE2__) || defined(__ALTIVEC__)
   uint64_t cpu = cpu_features_get();
#if defined(__SSE2__)
   float_to_s16_base_simd = (cpu & RETRO_SIMD_SSE2) != 0;
#else
   float_to_s16_base_simd = (cpu & RETRO_SIMD_VMX) != 0;
#endif
#endif
#ifdef FLOAT_TO_S16_HAVE_WIDE
   float_to_s16_tier = 0;
#ifdef FLOAT_TO_S16_HAVE_AVX
   if (cpu & RETRO_SIMD_AVX)
      float_to_s16_tier = 1;
#endif
   if (cpu & RETRO_SIMD_AVX2)
      float_to_s16_tier = 2;
#ifdef FLOAT_TO_S16_HAVE_AVX512
   if (cpu & RETRO_SIMD_AVX512)
      float_to_s16_tier = 3;
#endif
#endif
}
#endif

AUDIO_SIMD_BASE void convert_float_to_s16_left(int16_t *dst,
      const float *in, size_t frames)
{
   size_t i = 0;
#ifdef FLOAT_TO_S16_NEON_INTRINSICS
   if (float_to_s16_neon_enabled && frames >= 4)
   {
      i = frames & ~(size_t)3;
      float_to_s16_left_neon(dst, in, i);
   }
#elif defined(__SSE2__)
   if (float_to_s16_base_simd)
      for (; frames - i >= 8; i += 8)
      {
         const float *p = in + 2 * i;
         __m128 a = _mm_shuffle_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 4),
               _MM_SHUFFLE(2, 0, 2, 0));
         __m128 b = _mm_shuffle_ps(_mm_loadu_ps(p + 8), _mm_loadu_ps(p + 12),
               _MM_SHUFFLE(2, 0, 2, 0));
         _mm_storeu_si128((__m128i*)(dst + i), float_to_s16_sse2_pack(a, b));
      }
#endif
   for (; i < frames; i++)
      dst[i] = float_to_s16_sample(in[2 * i]);
}

#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static INLINE AUDIO_SIMD_BASE void float_to_s16_mix(int16_t *dst,
      const int16_t *game, const float *in, size_t len)
{
#ifdef FLOAT_TO_S16_HAVE_WIDE
   int tier = float_to_s16_active_tier();
   size_t count = len & ~(size_t)15;
   if (tier >= 2 && count)
   {
#ifdef FLOAT_TO_S16_HAVE_AVX512
      if (tier == 3)
         float_to_s16_add_avx512(dst, game, in, count);
      else
#endif
         float_to_s16_add_avx2(dst, game, in, count);
      if (count == len)
         return;
      game += count;
      dst += count;
      in  += count;
      len -= count;
   }
#ifdef FLOAT_TO_S16_HAVE_AVX
   else if (tier == 1 && len >= 32)
   {
      count = len & ~(size_t)7;
      float_to_s16_add_avx(dst, in, count, game);
      if (count == len)
         return;
      game += count;
      dst += count;
      in  += count;
      len -= count;
   }
#endif
#endif
#ifdef __SSE2__
   while (float_to_s16_base_simd && len >= 8)
   {
      __m128i base = _mm_loadu_si128((const __m128i*)game);
      __m128i pcm  = float_to_s16_sse2_pair(in);
      _mm_storeu_si128((__m128i*)dst, _mm_adds_epi16(base, pcm));
      game += 8;
      dst += 8;
      in  += 8;
      len -= 8;
   }
#elif defined(FLOAT_TO_S16_NEON_INTRINSICS)
   if (float_to_s16_neon_enabled && len >= 8)
   {
      size_t count = len & ~(size_t)7;
      float_to_s16_add_neon(dst, game, in, count);
      if (count == len)
         return;
      game += count;
      dst += count;
      in  += count;
      len -= count;
   }
#endif
   while (len)
   {
      int32_t sum = (int32_t)*game++ + float_to_s16_sample(*in++);
      *dst++ = sum > INT16_MAX ? INT16_MAX :
            (sum < INT16_MIN ? INT16_MIN : (int16_t)sum);
      len--;
   }
}

AUDIO_SIMD_BASE void convert_float_to_s16_add_from(int16_t *dst,
      const int16_t *game, const float *in, size_t len)
{
   float_to_s16_mix(dst, game, in, len);
}

AUDIO_SIMD_BASE void convert_float_to_s16_add(int16_t *dst, const float *in, size_t len)
{
#if defined(__SSE2__) || defined(FLOAT_TO_S16_NEON_INTRINSICS)
   float_to_s16_mix(dst, dst, in, len);
#else
   while (len)
   {
      size_t i = 0;
      int16_t pcm[128];
      size_t n = len < 128 ? len : 128;
      convert_float_to_s16(pcm, in, n);
      for (; i < n; i++)
      {
         int32_t sum = (int32_t)dst[i] + pcm[i];
         dst[i] = sum > INT16_MAX ? INT16_MAX :
               (sum < INT16_MIN ? INT16_MIN : (int16_t)sum);
      }
      in += n;
      dst += n;
      len -= n;
   }
#endif
}
