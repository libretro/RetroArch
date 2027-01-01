/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (pixconv.c).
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

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <retro_endianness.h>

#include <gfx/scaler/pixconv.h>

#if _MSC_VER && _MSC_VER <= 1800
#define SCALER_NO_SIMD
#endif

#ifdef SCALER_NO_SIMD
#undef __SSE2__
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__MMX__)
#include <mmintrin.h>
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
#include <arm_neon.h>
#endif

void conv_rgb565_0rgb1555(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input   = (const uint16_t*)input_;
   uint16_t *output        = (uint16_t*)output_;

#if defined(__SSE2__)
   int max_width           = width - 7;
   const __m128i hi_mask   = _mm_set1_epi16(0x7fe0);
   const __m128i lo_mask   = _mm_set1_epi16(0x1f);
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width           = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 1)
   {
      int w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 8)
      {
         const __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i hi = _mm_and_si128(_mm_srli_epi16(in, 1), hi_mask);
         __m128i lo = _mm_and_si128(in, lo_mask);
         _mm_storeu_si128((__m128i*)(output + w), _mm_or_si128(hi, lo));
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);
         /* Low five bits from the input, the rest shifted down one. */
         vst1q_u16(output + w,
               vbslq_u16(vdupq_n_u16(0x1f), in, vshrq_n_u16(in, 1)));
      }
#endif

      for (; w < width; w++)
      {
         uint16_t col = input[w];
         uint16_t hi  = (col >> 1) & 0x7fe0;
         uint16_t lo  = col & 0x1f;
         output[w]    = hi | lo;
      }
   }
}

void conv_0rgb1555_rgb565(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input   = (const uint16_t*)input_;
   uint16_t *output        = (uint16_t*)output_;

#if defined(__SSE2__)
   int max_width           = width - 7;

   const __m128i hi_mask   = _mm_set1_epi16(
         (int16_t)((0x1f << 11) | (0x1f << 6)));
   const __m128i lo_mask   = _mm_set1_epi16(0x1f);
   const __m128i glow_mask = _mm_set1_epi16(1 << 5);
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width           = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 1)
   {
      int w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 8)
      {
         const __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i rg   = _mm_and_si128(_mm_slli_epi16(in, 1), hi_mask);
         __m128i b    = _mm_and_si128(in, lo_mask);
         __m128i glow = _mm_and_si128(_mm_srli_epi16(in, 4), glow_mask);
         _mm_storeu_si128((__m128i*)(output + w),
               _mm_or_si128(rg, _mm_or_si128(b, glow)));
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8)
      {
         uint16x8_t in   = vld1q_u16(input + w);
         uint16x8_t rg   = vandq_u16(vshlq_n_u16(in, 1), vdupq_n_u16(0xffc0));
         uint16x8_t b    = vandq_u16(in, vdupq_n_u16(0x001f));
         uint16x8_t glow = vandq_u16(vshrq_n_u16(in, 4), vdupq_n_u16(0x0020));
         vst1q_u16(output + w, vorrq_u16(rg, vorrq_u16(b, glow)));
      }
#endif

      for (; w < width; w++)
      {
         uint16_t col  = input[w];
         uint16_t rg   = (col << 1) & ((0x1f << 11) | (0x1f << 6));
         uint16_t b    = col & 0x1f;
         uint16_t glow = (col >> 4) & (1 << 5);
         output[w]     = rg | b | glow;
      }
   }
}

/* AVX2 and AVX-512BW forms of the 16-bit -> 32-bit converters the video
 * drivers run every frame (RGB565 -> ARGB/ABGR, 0RGB1555 -> ARGB). They
 * are built per function, whatever the build's baseline, and chosen at
 * run time, so older CPUs keep the SSE2 path and older compilers simply
 * leave them out. Only RetroArch's own build (RARCH_INTERNAL), or one
 * that asks with PIXCONV_RUNTIME_SIMD, compiles them: the choice reads
 * cpu_features_get(), and cores that carry pixconv.c need not link
 * features_cpu.c. */
#if !defined(SCALER_NO_SIMD) && defined(__SSE2__) \
   && (defined(RARCH_INTERNAL) || defined(PIXCONV_RUNTIME_SIMD)) \
   && (defined(__x86_64__) || defined(__i386__) \
      || defined(_M_X64) || defined(_M_IX86))
#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER >= 1911
#define PIXCONV_HAVE_WIDE 1
#define PIXCONV_HAVE_AVX512 1
#define PIXCONV_TARGET_AVX2
#define PIXCONV_TARGET_AVX512
#endif
#elif defined(__clang__) && (defined(__SCE__) || defined(_MSC_VER))
/* Clang's immintrin.h for PlayStation and clang-cl only declares the
 * intrinsics of ISAs enabled for the whole build, so per-function
 * targets cannot reach them; build a tier only when the baseline has
 * it (PS5's Zen 2 keeps AVX2, PS4's Jaguar has neither). */
#ifdef __AVX2__
#define PIXCONV_HAVE_WIDE 1
#define PIXCONV_TARGET_AVX2
#if defined(__AVX512F__) && defined(__AVX512BW__)
#define PIXCONV_HAVE_AVX512 1
#define PIXCONV_TARGET_AVX512
#endif
#endif
#elif (defined(__clang__) && __clang_major__ >= 4) \
   || (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 5)
#define PIXCONV_HAVE_WIDE 1
#define PIXCONV_HAVE_AVX512 1
#define PIXCONV_TARGET_AVX2   __attribute__((target("avx2")))
#define PIXCONV_TARGET_AVX512 __attribute__((target("avx512f,avx512bw")))
#endif
#endif

#ifdef PIXCONV_HAVE_WIDE
#include <immintrin.h>
#include <retro_atomic.h>
#include <features/features_cpu.h>

enum pixconv_16to32
{
   PIXCONV_565_ARGB = 0,
   PIXCONV_565_ABGR,
   PIXCONV_1555_ARGB
};

/* MSVC leaves the upper vector halves dirty on return; GCC and Clang
 * clear them themselves for target functions. */
#if defined(_MSC_VER) && !defined(__clang__)
#define PIXCONV_ZEROUPPER() _mm256_zeroupper()
#else
#define PIXCONV_ZEROUPPER()
#endif

/* 0 = SSE2 path, 1 = AVX2, 2 = AVX-512BW. Several threads convert
 * (video, recording, menu), so the one-time answer is published with
 * an atomic store; racing first calls compute the same value. */
static retro_atomic_int_t pixconv_tier_cached;

#ifdef PIXCONV_TEST_HOOKS
/* -1 picks by CPU; otherwise caps the tier for a test. */
int pixconv_tier_cap = -1;
#endif

static int pixconv_simd_tier(void)
{
   int tier = retro_atomic_load_acquire_int(&pixconv_tier_cached);
   if (tier & 4)
      tier &= 3;
   else
   {
      uint64_t cpu = cpu_features_get();
      tier = 0;
      if (cpu & RETRO_SIMD_AVX2)
         tier = 1;
#ifdef PIXCONV_HAVE_AVX512
      if (cpu & RETRO_SIMD_AVX512)
         tier = 2;
#endif
      retro_atomic_store_release_int(&pixconv_tier_cached, 4 | tier);
   }
#ifdef PIXCONV_TEST_HOOKS
   if (pixconv_tier_cap >= 0 && tier > pixconv_tier_cap)
      tier = pixconv_tier_cap;
#endif
   return tier;
}

static INLINE uint32_t pixconv_16to32_px(uint16_t c, int fmt)
{
   switch (fmt)
   {
      case PIXCONV_565_ABGR:
         return 0xff000000u | pixconv_rgb565_to_xbgr8888(c);
      case PIXCONV_1555_ARGB:
         return 0xff000000u | pixconv_0rgb1555_to_xrgb8888(c);
      default:
         break;
   }
   return 0xff000000u | pixconv_rgb565_to_xrgb8888(c);
}

/* The SSE2 arithmetic at a wider width: each channel masked to the top
 * of a 16-bit lane and multiplied so the high half holds it expanded to
 * 8 bits, then the bytes interleaved into pixels. 565 and 1555 differ
 * only in red's shift and green's mask and multiplier; ARGB and ABGR
 * only in which of red and blue pairs with green. */
#define PIXCONV_16TO32_CONSTS(fmt) \
   int      r_shift = ((fmt) == PIXCONV_1555_ARGB) ? 0 : 1; \
   int16_t  g_mask  = ((fmt) == PIXCONV_1555_ARGB) \
      ? (int16_t)(0x1f << 5) : (int16_t)(0x3f << 5); \
   int16_t  g_mul   = ((fmt) == PIXCONV_1555_ARGB) \
      ? (int16_t)0x4200 : (int16_t)0x2080; \
   int      swap_rb = ((fmt) == PIXCONV_565_ABGR)

PIXCONV_TARGET_AVX2
static void pixconv_16to32_avx2(uint32_t *output, const uint16_t *input,
      int width, int height, int out_stride, int in_stride, int fmt)
{
   int h;
   PIXCONV_16TO32_CONSTS(fmt);
   const __m128i rs     = _mm_cvtsi32_si128(r_shift);
   const __m256i mask_r = _mm256_set1_epi16(0x1f << 10);
   const __m256i mask_g = _mm256_set1_epi16(g_mask);
   const __m256i mask_b = _mm256_set1_epi16(0x1f << 5);
   const __m256i mul_r  = _mm256_set1_epi16(0x0210);
   const __m256i mul_g  = _mm256_set1_epi16(g_mul);
   const __m256i mul_b  = _mm256_set1_epi16(0x4200);
   const __m256i a      = _mm256_set1_epi16(0x00ff);

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
      for (; w + 16 <= width; w += 16)
      {
         __m256i lo, hi, c0, c2;
         const __m256i in = _mm256_loadu_si256((const __m256i*)(input + w));
         __m256i r = _mm256_mulhi_epi16(_mm256_and_si256(
                  _mm256_srl_epi16(in, rs), mask_r), mul_r);
         __m256i g = _mm256_mulhi_epi16(_mm256_and_si256(in, mask_g), mul_g);
         __m256i b = _mm256_mulhi_epi16(_mm256_and_si256(
                  _mm256_slli_epi16(in, 5), mask_b), mul_b);
         c0 = swap_rb ? r : b;
         c2 = swap_rb ? b : r;
         /* unpack works per 128-bit lane: lo holds pixels 0-3 and 8-11,
          * hi 4-7 and 12-15; the permutes put them back in order. */
         lo = _mm256_or_si256(_mm256_unpacklo_epi8(c0, g),
               _mm256_slli_si256(_mm256_unpacklo_epi8(c2, a), 2));
         hi = _mm256_or_si256(_mm256_unpackhi_epi8(c0, g),
               _mm256_slli_si256(_mm256_unpackhi_epi8(c2, a), 2));
         _mm256_storeu_si256((__m256i*)(output + w),
               _mm256_permute2x128_si256(lo, hi, 0x20));
         _mm256_storeu_si256((__m256i*)(output + w + 8),
               _mm256_permute2x128_si256(lo, hi, 0x31));
      }
      for (; w < width; w++)
         output[w] = pixconv_16to32_px(input[w], fmt);
   }
   PIXCONV_ZEROUPPER();
}

#ifdef PIXCONV_HAVE_AVX512
PIXCONV_TARGET_AVX512
static void pixconv_16to32_avx512(uint32_t *output, const uint16_t *input,
      int width, int height, int out_stride, int in_stride, int fmt)
{
   int h;
   PIXCONV_16TO32_CONSTS(fmt);
   const __m128i rs     = _mm_cvtsi32_si128(r_shift);
   const __m512i mask_r = _mm512_set1_epi16(0x1f << 10);
   const __m512i mask_g = _mm512_set1_epi16(g_mask);
   const __m512i mask_b = _mm512_set1_epi16(0x1f << 5);
   const __m512i mul_r  = _mm512_set1_epi16(0x0210);
   const __m512i mul_g  = _mm512_set1_epi16(g_mul);
   const __m512i mul_b  = _mm512_set1_epi16(0x4200);
   const __m512i a      = _mm512_set1_epi16(0x00ff);
   /* unpack leaves 128-bit lanes of four pixels as lo 0,2,4,6 and
    * hi 1,3,5,7 (in blocks of four); these put the eight in order. */
   const __m512i first  = _mm512_set_epi64(11, 10, 3, 2, 9, 8, 1, 0);
   const __m512i second = _mm512_set_epi64(15, 14, 7, 6, 13, 12, 5, 4);

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
      /* The last block takes the row's tail through masks: loads and
       * stores past the row are suppressed, not issued. */
      for (; w < width; w += 32)
      {
         __m512i lo, hi, c0, c2, in, r, g, b;
         int left         = width - w;
         __mmask32 m_in   = (left >= 32) ? (__mmask32)0xffffffffu
            : (__mmask32)((1u << left) - 1u);
         __mmask16 m_out0 = (left >= 16) ? (__mmask16)0xffff
            : (__mmask16)((1u << left) - 1u);
         __mmask16 m_out1 = (left >= 32) ? (__mmask16)0xffff
            : (left > 16) ? (__mmask16)((1u << (left - 16)) - 1u)
            : (__mmask16)0;
         in = _mm512_maskz_loadu_epi16(m_in, input + w);
         r  = _mm512_mulhi_epi16(_mm512_and_si512(
                  _mm512_srl_epi16(in, rs), mask_r), mul_r);
         g  = _mm512_mulhi_epi16(_mm512_and_si512(in, mask_g), mul_g);
         b  = _mm512_mulhi_epi16(_mm512_and_si512(
                  _mm512_slli_epi16(in, 5), mask_b), mul_b);
         c0 = swap_rb ? r : b;
         c2 = swap_rb ? b : r;
         lo = _mm512_or_si512(_mm512_unpacklo_epi8(c0, g),
               _mm512_bslli_epi128(_mm512_unpacklo_epi8(c2, a), 2));
         hi = _mm512_or_si512(_mm512_unpackhi_epi8(c0, g),
               _mm512_bslli_epi128(_mm512_unpackhi_epi8(c2, a), 2));
         _mm512_mask_storeu_epi32(output + w, m_out0,
               _mm512_permutex2var_epi64(lo, first, hi));
         _mm512_mask_storeu_epi32(output + w + 16, m_out1,
               _mm512_permutex2var_epi64(lo, second, hi));
      }
   }
   PIXCONV_ZEROUPPER();
}

#endif

/* Runs the conversion wide and returns 1, or returns 0 for the caller's
 * own SSE2 path. */
static int pixconv_16to32_wide(void *output, const void *input,
      int width, int height, int out_stride, int in_stride, int fmt)
{
   switch (pixconv_simd_tier())
   {
#ifdef PIXCONV_HAVE_AVX512
      case 2:
         pixconv_16to32_avx512((uint32_t*)output, (const uint16_t*)input,
               width, height, out_stride, in_stride, fmt);
         return 1;
#endif
      case 1:
         pixconv_16to32_avx2((uint32_t*)output, (const uint16_t*)input,
               width, height, out_stride, in_stride, fmt);
         return 1;
      default:
         break;
   }
   return 0;
}
#endif

void conv_0rgb1555_argb8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input = (const uint16_t*)input_;
   uint32_t *output      = (uint32_t*)output_;

#ifdef __SSE2__
   const __m128i pix_mask_r  = _mm_set1_epi16(0x1f << 10);
   const __m128i pix_mask_gb = _mm_set1_epi16(0x1f <<  5);
   const __m128i mul15_mid   = _mm_set1_epi16(0x4200);
   const __m128i mul15_hi    = _mm_set1_epi16(0x0210);
   const __m128i a           = _mm_set1_epi16(0x00ff);

   int max_width = width - 7;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width = width - 7;
#endif

#ifdef PIXCONV_HAVE_WIDE
   if (pixconv_16to32_wide(output_, input_, width, height,
            out_stride, in_stride, PIXCONV_1555_ARGB))
      return;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
#ifdef __SSE2__
      for (; w < max_width; w += 8)
      {
         __m128i res_lo_bg, res_hi_bg;
         __m128i res_lo_ra, res_hi_ra;
         __m128i res_lo, res_hi;
         const __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i r = _mm_and_si128(in, pix_mask_r);
         __m128i g = _mm_and_si128(in, pix_mask_gb);
         __m128i b = _mm_and_si128(_mm_slli_epi16(in, 5), pix_mask_gb);

         r = _mm_mulhi_epi16(r, mul15_hi);
         g = _mm_mulhi_epi16(g, mul15_mid);
         b = _mm_mulhi_epi16(b, mul15_mid);

         res_lo_bg = _mm_unpacklo_epi8(b, g);
         res_hi_bg = _mm_unpackhi_epi8(b, g);
         res_lo_ra = _mm_unpacklo_epi8(r, a);
         res_hi_ra = _mm_unpackhi_epi8(r, a);

         res_lo = _mm_or_si128(res_lo_bg,
               _mm_slli_si128(res_lo_ra, 2));
         res_hi = _mm_or_si128(res_hi_bg,
               _mm_slli_si128(res_hi_ra, 2));

         _mm_storeu_si128((__m128i*)(output + w + 0), res_lo);
         _mm_storeu_si128((__m128i*)(output + w + 4), res_hi);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      /* Each channel is shifted to the top of its lane with its own top
       * bits inserted below, so narrowing yields the replicated 8-bit
       * value; blue sits at the bottom and narrows from bit 2. */
      for (; w < max_width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);
         uint16x8_t rt = vshlq_n_u16(in, 1);
         uint16x8_t gt = vshlq_n_u16(in, 6);
         uint16x8_t r  = vsriq_n_u16(rt, rt, 5);
         uint16x8_t g  = vsriq_n_u16(gt, gt, 5);
         uint16x8_t b  = vsliq_n_u16(in, in, 5);
         uint8x8x4_t res;
         res.val[3] = vdup_n_u8(0xffu);
         res.val[2] = vshrn_n_u16(r, 8);
         res.val[1] = vshrn_n_u16(g, 8);
         res.val[0] = vshrn_n_u16(b, 2);
         vst4_u8((uint8_t*)(output + w), res);
      }
#endif

      for (; w < width; w++)
         output[w] = 0xff000000u | pixconv_0rgb1555_to_xrgb8888(input[w]);
   }
}

void conv_rgb565_argb8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input    = (const uint16_t*)input_;
   uint32_t *output         = (uint32_t*)output_;

#if defined(__SSE2__)
   const __m128i pix_mask_r = _mm_set1_epi16(0x1f << 10);
   const __m128i pix_mask_g = _mm_set1_epi16(0x3f <<  5);
   const __m128i pix_mask_b = _mm_set1_epi16(0x1f <<  5);
   const __m128i mul16_r    = _mm_set1_epi16(0x0210);
   const __m128i mul16_g    = _mm_set1_epi16(0x2080);
   const __m128i mul16_b    = _mm_set1_epi16(0x4200);
   const __m128i a          = _mm_set1_epi16(0x00ff);

   int max_width            = width - 7;
#elif defined(__MMX__)
   const __m64 pix_mask_r = _mm_set1_pi16(0x1f << 10);
   const __m64 pix_mask_g = _mm_set1_pi16(0x3f << 5);
   const __m64 pix_mask_b = _mm_set1_pi16(0x1f << 5);
   const __m64 mul16_r    = _mm_set1_pi16(0x0210);
   const __m64 mul16_g    = _mm_set1_pi16(0x2080);
   const __m64 mul16_b    = _mm_set1_pi16(0x4200);
   const __m64 a          = _mm_set1_pi16(0x00ff);

   int max_width            = width - 3;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width            = width - 7;
#endif

#ifdef PIXCONV_HAVE_WIDE
   if (pixconv_16to32_wide(output_, input_, width, height,
            out_stride, in_stride, PIXCONV_565_ARGB))
      return;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 8)
      {
         __m128i res_lo, res_hi;
         __m128i res_lo_bg, res_hi_bg, res_lo_ra, res_hi_ra;
         const __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i        r = _mm_and_si128(_mm_srli_epi16(in, 1), pix_mask_r);
         __m128i        g = _mm_and_si128(in, pix_mask_g);
         __m128i        b = _mm_and_si128(_mm_slli_epi16(in, 5), pix_mask_b);

         r                = _mm_mulhi_epi16(r, mul16_r);
         g                = _mm_mulhi_epi16(g, mul16_g);
         b                = _mm_mulhi_epi16(b, mul16_b);

         res_lo_bg        = _mm_unpacklo_epi8(b, g);
         res_hi_bg        = _mm_unpackhi_epi8(b, g);
         res_lo_ra        = _mm_unpacklo_epi8(r, a);
         res_hi_ra        = _mm_unpackhi_epi8(r, a);

         res_lo           = _mm_or_si128(res_lo_bg,
               _mm_slli_si128(res_lo_ra, 2));
         res_hi           = _mm_or_si128(res_hi_bg,
               _mm_slli_si128(res_hi_ra, 2));

         _mm_storeu_si128((__m128i*)(output + w + 0), res_lo);
         _mm_storeu_si128((__m128i*)(output + w + 4), res_hi);
      }
#elif defined(__MMX__)
      for (; w < max_width; w += 4)
      {
         __m64 in, r, g, b;
         __m64 res_lo, res_hi;
         __m64 res_lo_bg, res_hi_bg, res_lo_ra, res_hi_ra;
         /* __m64 needs 8-byte alignment; rows need not have it. */
         memcpy(&in, input + w, sizeof(in));
         r = _mm_and_si64(_mm_srli_pi16(in, 1), pix_mask_r);
         g = _mm_and_si64(in, pix_mask_g);
         b = _mm_and_si64(_mm_slli_pi16(in, 5), pix_mask_b);

         r                = _mm_mulhi_pi16(r, mul16_r);
         g                = _mm_mulhi_pi16(g, mul16_g);
         b                = _mm_mulhi_pi16(b, mul16_b);

         res_lo_bg        = _mm_unpacklo_pi8(b, g);
         res_hi_bg        = _mm_unpackhi_pi8(b, g);
         res_lo_ra        = _mm_unpacklo_pi8(r, a);
         res_hi_ra        = _mm_unpackhi_pi8(r, a);

         res_lo           = _mm_or_si64(res_lo_bg,
               _mm_slli_si64(res_lo_ra, 16));
         res_hi           = _mm_or_si64(res_hi_bg,
               _mm_slli_si64(res_hi_ra, 16));

         memcpy(output + w + 0, &res_lo, sizeof(res_lo));
         memcpy(output + w + 2, &res_hi, sizeof(res_hi));
      }

      _mm_empty();
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);

         uint16x8_t r = vsriq_n_u16(in, in, 5);
         uint16x8_t b = vsliq_n_u16(in, in, 5);
         uint16x8_t g = vsriq_n_u16(b,  b,  6);

         uint8x8x4_t res;
         res.val[3] = vdup_n_u8(0xffu);
         res.val[2] = vshrn_n_u16(r, 8);
         res.val[1] = vshrn_n_u16(g, 8);
         res.val[0] = vshrn_n_u16(b, 2);

         vst4_u8((uint8_t*)(output + w), res);
      }
#endif

      for (; w < width; w++)
         output[w] = 0xff000000u | pixconv_rgb565_to_xrgb8888(input[w]);
   }
}

void conv_rgb565_abgr8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input    = (const uint16_t*)input_;
   uint32_t *output         = (uint32_t*)output_;
 #if defined(__SSE2__)
   const __m128i pix_mask_r = _mm_set1_epi16(0x1f << 10);
   const __m128i pix_mask_g = _mm_set1_epi16(0x3f <<  5);
   const __m128i pix_mask_b = _mm_set1_epi16(0x1f <<  5);
   const __m128i mul16_r    = _mm_set1_epi16(0x0210);
   const __m128i mul16_g    = _mm_set1_epi16(0x2080);
   const __m128i mul16_b    = _mm_set1_epi16(0x4200);
   const __m128i a          = _mm_set1_epi16(0x00ff);
    int max_width            = width - 7;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width            = width - 7;
#endif
 #ifdef PIXCONV_HAVE_WIDE
   if (pixconv_16to32_wide(output_, input_, width, height,
            out_stride, in_stride, PIXCONV_565_ABGR))
      return;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 8)
      {
         __m128i res_lo, res_hi;
         __m128i res_lo_rg, res_hi_rg, res_lo_ba, res_hi_ba;
         const __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i        r = _mm_and_si128(_mm_srli_epi16(in, 1), pix_mask_r);
         __m128i        g = _mm_and_si128(in, pix_mask_g);
         __m128i        b = _mm_and_si128(_mm_slli_epi16(in, 5), pix_mask_b);
         r                = _mm_mulhi_epi16(r, mul16_r);
         g                = _mm_mulhi_epi16(g, mul16_g);
         b                = _mm_mulhi_epi16(b, mul16_b);
         /* Output byte order [r g b a] per pixel == ABGR uint32 LE,
          * matching the scalar fallback below.  Pair (r,g) into the
          * low half and (b,a) into the high half (shifted up 2 bytes),
          * not (b,g) and (r,a) which would produce ARGB byte order. */
         res_lo_rg        = _mm_unpacklo_epi8(r, g);
         res_hi_rg        = _mm_unpackhi_epi8(r, g);
         res_lo_ba        = _mm_unpacklo_epi8(b, a);
         res_hi_ba        = _mm_unpackhi_epi8(b, a);
         res_lo           = _mm_or_si128(res_lo_rg,
               _mm_slli_si128(res_lo_ba, 2));
         res_hi           = _mm_or_si128(res_hi_rg,
               _mm_slli_si128(res_hi_ba, 2));
         _mm_storeu_si128((__m128i*)(output + w + 0), res_lo);
         _mm_storeu_si128((__m128i*)(output + w + 4), res_hi);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);

         uint16x8_t r = vsriq_n_u16(in, in, 5);
         uint16x8_t b = vsliq_n_u16(in, in, 5);
         uint16x8_t g = vsriq_n_u16(b,  b,  6);

         uint8x8x4_t res;
         res.val[3] = vdup_n_u8(0xffu);
         res.val[2] = vshrn_n_u16(b, 2);
         res.val[1] = vshrn_n_u16(g, 8);
         res.val[0] = vshrn_n_u16(r, 8);

         vst4_u8((uint8_t*)(output + w), res);
      }
#endif
      for (; w < width; w++)
         output[w] = 0xff000000u | pixconv_rgb565_to_xbgr8888(input[w]);
   }
}

void conv_argb8888_rgba4444(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint32_t *input = (const uint32_t*)input_;
   uint16_t *output      = (uint16_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 2)
   {
      w = 0;
#if (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 8 <= width; w += 8)
      {
         uint8x8x4_t in = vld4_u8((const uint8_t*)(input + w));
         uint16x8_t  r  = vshll_n_u8(vand_u8(in.val[2], vdup_n_u8(0xf0)), 8);
         uint16x8_t  g  = vshll_n_u8(vand_u8(in.val[1], vdup_n_u8(0xf0)), 4);
         uint16x8_t  b  = vmovl_u8(vand_u8(in.val[0], vdup_n_u8(0xf0)));
         uint16x8_t  a  = vmovl_u8(vshr_n_u8(in.val[3], 4));
         vst1q_u16(output + w, vorrq_u16(vorrq_u16(r, g), vorrq_u16(b, a)));
      }
#elif defined(__SSE2__)
      for (; w + 8 <= width; w += 8)
      {
         const __m128i hi = _mm_set1_epi32(0xf000);
         const __m128i mi = _mm_set1_epi32(0x0f00);
         const __m128i lo = _mm_set1_epi32(0x00f0);
         __m128i x0 = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i x1 = _mm_loadu_si128((const __m128i*)(input + w + 4));
         x0 = _mm_or_si128(
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x0, 8), hi),
                            _mm_and_si128(_mm_srli_epi32(x0, 4), mi)),
               _mm_or_si128(_mm_and_si128(x0, lo), _mm_srli_epi32(x0, 28)));
         x1 = _mm_or_si128(
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x1, 8), hi),
                            _mm_and_si128(_mm_srli_epi32(x1, 4), mi)),
               _mm_or_si128(_mm_and_si128(x1, lo), _mm_srli_epi32(x1, 28)));
         /* Sign-extend each 16-bit result so the signed pack keeps it
          * exact; a value over 0x7fff would otherwise saturate. */
         x0 = _mm_srai_epi32(_mm_slli_epi32(x0, 16), 16);
         x1 = _mm_srai_epi32(_mm_slli_epi32(x1, 16), 16);
         _mm_storeu_si128((__m128i*)(output + w), _mm_packs_epi32(x0, x1));
      }
#endif
      for (; w < width; w++)
      {
         uint32_t col = input[w];
         output[w]    = (uint16_t)(((col >> 8) & 0xf000)
               | ((col >> 4) & 0x0f00) | (col & 0x00f0) | (col >> 28));
      }
   }
}

void conv_rgba4444_argb8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input = (const uint16_t*)input_;
   uint32_t *output      = (uint32_t*)output_;

#if defined(__SSE2__)
   const __m128i pix_mask_r = _mm_set1_epi16(0xf << 10);
   const __m128i pix_mask_g = _mm_set1_epi16(0xf << 8);
   const __m128i pix_mask_b = _mm_set1_epi16(0xf << 8);
   const __m128i pix_mask_a = _mm_set1_epi16(0x000f);
   const __m128i mul16_r    = _mm_set1_epi16(0x0440);
   const __m128i mul16_g    = _mm_set1_epi16(0x1100);
   const __m128i mul16_b    = _mm_set1_epi16(0x1100);
   const __m128i mul_a      = _mm_set1_epi16(0x0011);

   int max_width            = width - 7;
#elif defined(__MMX__)
   const __m64 pix_mask_r = _mm_set1_pi16(0xf << 10);
   const __m64 pix_mask_g = _mm_set1_pi16(0xf << 8);
   const __m64 pix_mask_b = _mm_set1_pi16(0xf << 8);
   const __m64 pix_mask_a = _mm_set1_pi16(0x000f);
   const __m64 mul16_r    = _mm_set1_pi16(0x0440);
   const __m64 mul16_g    = _mm_set1_pi16(0x1100);
   const __m64 mul16_b    = _mm_set1_pi16(0x1100);
   const __m64 mul_a      = _mm_set1_pi16(0x0011);

   int max_width            = width - 3;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width            = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 1)
   {
      int w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 8)
      {
         __m128i res_lo, res_hi;
         __m128i res_lo_bg, res_hi_bg, res_lo_ra, res_hi_ra;
         const __m128i in = _mm_loadu_si128(
               (const __m128i*)(const void*)(input + w));
         __m128i         r = _mm_and_si128(_mm_srli_epi16(in, 2), pix_mask_r);
         __m128i         g = _mm_and_si128(in, pix_mask_g);
         __m128i         b = _mm_and_si128(_mm_slli_epi16(in, 4), pix_mask_b);
         /* Source is rgba4444 -- alpha is the low nibble of each 16-bit
          * input word.  Expand 4-bit -> 8-bit via a*0x11 (== a<<4 | a),
          * matching the scalar fallback. */
         __m128i         a = _mm_and_si128(in, pix_mask_a);

         r                 = _mm_mulhi_epi16(r, mul16_r);
         g                 = _mm_mulhi_epi16(g, mul16_g);
         b                 = _mm_mulhi_epi16(b, mul16_b);
         a                 = _mm_mullo_epi16(a, mul_a);

         res_lo_bg         = _mm_unpacklo_epi8(b, g);
         res_hi_bg         = _mm_unpackhi_epi8(b, g);
         res_lo_ra         = _mm_unpacklo_epi8(r, a);
         res_hi_ra         = _mm_unpackhi_epi8(r, a);

         res_lo            = _mm_or_si128(res_lo_bg,
               _mm_slli_si128(res_lo_ra, 2));
         res_hi            = _mm_or_si128(res_hi_bg,
               _mm_slli_si128(res_hi_ra, 2));

         _mm_storeu_si128((__m128i*)(void*)(output + w + 0), res_lo);
         _mm_storeu_si128((__m128i*)(void*)(output + w + 4), res_hi);
      }
#elif defined(__MMX__)
      for (; w < max_width; w += 4)
      {
         __m64 in, r, g, b, a;
         __m64 res_lo, res_hi;
         __m64 res_lo_bg, res_hi_bg, res_lo_ra, res_hi_ra;
         /* __m64 needs 8-byte alignment; rows need not have it. */
         memcpy(&in, input + w, sizeof(in));
         r = _mm_and_si64(_mm_srli_pi16(in, 2), pix_mask_r);
         g = _mm_and_si64(in, pix_mask_g);
         b = _mm_and_si64(_mm_slli_pi16(in, 4), pix_mask_b);
         /* Source is rgba4444 -- alpha is the low nibble of each 16-bit
          * input word.  Expand 4-bit -> 8-bit via a*0x11 (== a<<4 | a),
          * matching the scalar fallback. */
         a = _mm_and_si64(in, pix_mask_a);

         r                = _mm_mulhi_pi16(r, mul16_r);
         g                = _mm_mulhi_pi16(g, mul16_g);
         b                = _mm_mulhi_pi16(b, mul16_b);
         a                = _mm_mullo_pi16(a, mul_a);

         res_lo_bg        = _mm_unpacklo_pi8(b, g);
         res_hi_bg        = _mm_unpackhi_pi8(b, g);
         res_lo_ra        = _mm_unpacklo_pi8(r, a);
         res_hi_ra        = _mm_unpackhi_pi8(r, a);

         res_lo           = _mm_or_si64(res_lo_bg,
               _mm_slli_si64(res_lo_ra, 16));
         res_hi           = _mm_or_si64(res_hi_bg,
               _mm_slli_si64(res_hi_ra, 16));

         memcpy(output + w + 0, &res_lo, sizeof(res_lo));
         memcpy(output + w + 2, &res_hi, sizeof(res_hi));
      }

      _mm_empty();
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      /* Nibbles are duplicated into both halves of each byte. */
      for (; w < max_width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);
         uint8x8_t  hi = vshrn_n_u16(in, 8);
         uint8x8_t  lo = vmovn_u16(in);
         uint8x8x4_t res;
         res.val[3] = vsli_n_u8(lo, lo, 4);
         res.val[2] = vsri_n_u8(hi, hi, 4);
         res.val[1] = vsli_n_u8(hi, hi, 4);
         res.val[0] = vsri_n_u8(lo, lo, 4);
         vst4_u8((uint8_t*)(output + w), res);
      }
#endif

      for (; w < width; w++)
         output[w] = pixconv_rgba4444_to_argb8888(input[w]);
   }
}

void conv_rgba4444_rgb565(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint16_t *input = (const uint16_t*)input_;
   uint16_t *output      = (uint16_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 1)
   {
      w = 0;
#if (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 8 <= width; w += 8)
      {
         uint16x8_t in = vld1q_u16(input + w);
         uint16x8_t r  = vandq_u16(in, vdupq_n_u16(0xf000));
         uint16x8_t g  = vandq_u16(vshrq_n_u16(in, 1), vdupq_n_u16(0x0780));
         uint16x8_t b  = vandq_u16(vshrq_n_u16(in, 3), vdupq_n_u16(0x001e));
         vst1q_u16(output + w, vorrq_u16(r, vorrq_u16(g, b)));
      }
#elif defined(__SSE2__)
      for (; w + 8 <= width; w += 8)
      {
         __m128i in = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i r  = _mm_and_si128(in, _mm_set1_epi16((short)0xf000));
         __m128i g  = _mm_and_si128(_mm_srli_epi16(in, 1), _mm_set1_epi16(0x0780));
         __m128i b  = _mm_and_si128(_mm_srli_epi16(in, 3), _mm_set1_epi16(0x001e));
         _mm_storeu_si128((__m128i*)(output + w),
               _mm_or_si128(r, _mm_or_si128(g, b)));
      }
#endif
      for (; w < width; w++)
      {
         uint32_t col = input[w];
         output[w]    = (uint16_t)((col & 0xf000)
               | ((col >> 1) & 0x0780) | ((col >> 3) & 0x001e));
      }
   }
}

#if defined(__SSE2__)
/* :( TODO: Make this saner. */
static INLINE void store_bgr24_sse2(void *output, __m128i a,
      __m128i b, __m128i c, __m128i d)
{
   const __m128i mask_0 = _mm_set_epi32(0, 0, 0, 0x00ffffff);
   const __m128i mask_1 = _mm_set_epi32(0, 0, 0x00ffffff, 0);
   const __m128i mask_2 = _mm_set_epi32(0, 0x00ffffff, 0, 0);
   const __m128i mask_3 = _mm_set_epi32(0x00ffffff, 0, 0, 0);

   __m128i a0 = _mm_and_si128(a, mask_0);
   __m128i a1 = _mm_srli_si128(_mm_and_si128(a, mask_1),  1);
   __m128i a2 = _mm_srli_si128(_mm_and_si128(a, mask_2),  2);
   __m128i a3 = _mm_srli_si128(_mm_and_si128(a, mask_3),  3);
   __m128i a4 = _mm_slli_si128(_mm_and_si128(b, mask_0), 12);
   __m128i a5 = _mm_slli_si128(_mm_and_si128(b, mask_1), 11);

   __m128i b0 = _mm_srli_si128(_mm_and_si128(b, mask_1), 5);
   __m128i b1 = _mm_srli_si128(_mm_and_si128(b, mask_2), 6);
   __m128i b2 = _mm_srli_si128(_mm_and_si128(b, mask_3), 7);
   __m128i b3 = _mm_slli_si128(_mm_and_si128(c, mask_0), 8);
   __m128i b4 = _mm_slli_si128(_mm_and_si128(c, mask_1), 7);
   __m128i b5 = _mm_slli_si128(_mm_and_si128(c, mask_2), 6);

   __m128i c0 = _mm_srli_si128(_mm_and_si128(c, mask_2), 10);
   __m128i c1 = _mm_srli_si128(_mm_and_si128(c, mask_3), 11);
   __m128i c2 = _mm_slli_si128(_mm_and_si128(d, mask_0),  4);
   __m128i c3 = _mm_slli_si128(_mm_and_si128(d, mask_1),  3);
   __m128i c4 = _mm_slli_si128(_mm_and_si128(d, mask_2),  2);
   __m128i c5 = _mm_slli_si128(_mm_and_si128(d, mask_3),  1);

   __m128i *out = (__m128i*)output;

   _mm_storeu_si128(out + 0,
         _mm_or_si128(a0, _mm_or_si128(a1, _mm_or_si128(a2,
                  _mm_or_si128(a3, _mm_or_si128(a4, a5))))));

   _mm_storeu_si128(out + 1,
         _mm_or_si128(b0, _mm_or_si128(b1, _mm_or_si128(b2,
                  _mm_or_si128(b3, _mm_or_si128(b4, b5))))));

   _mm_storeu_si128(out + 2,
         _mm_or_si128(c0, _mm_or_si128(c1, _mm_or_si128(c2,
                  _mm_or_si128(c3, _mm_or_si128(c4, c5))))));
}
#endif

void conv_0rgb1555_bgr24(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input     = (const uint16_t*)input_;
   uint8_t *output           = (uint8_t*)output_;

#if defined(__SSE2__)
   const __m128i pix_mask_r  = _mm_set1_epi16(0x1f << 10);
   const __m128i pix_mask_gb = _mm_set1_epi16(0x1f <<  5);
   const __m128i mul15_mid   = _mm_set1_epi16(0x4200);
   const __m128i mul15_hi    = _mm_set1_epi16(0x0210);
   const __m128i a           = _mm_set1_epi16(0x00ff);

   int max_width             = width - 15;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width             = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride, input += in_stride >> 1)
   {
      uint8_t *out = output;
      int   w = 0;

#if defined(__SSE2__)
      for (; w < max_width; w += 16, out += 48)
      {
         __m128i res_lo_bg0, res_lo_bg1, res_hi_bg0, res_hi_bg1,
                 res_lo_ra0, res_lo_ra1, res_hi_ra0, res_hi_ra1,
                 res_lo0, res_lo1, res_hi0, res_hi1;
         const __m128i in0 = _mm_loadu_si128((const __m128i*)(input + w + 0));
         const __m128i in1 = _mm_loadu_si128((const __m128i*)(input + w + 8));
         __m128i r0        = _mm_and_si128(in0, pix_mask_r);
         __m128i r1        = _mm_and_si128(in1, pix_mask_r);
         __m128i g0        = _mm_and_si128(in0, pix_mask_gb);
         __m128i g1        = _mm_and_si128(in1, pix_mask_gb);
         __m128i b0        = _mm_and_si128(_mm_slli_epi16(in0, 5), pix_mask_gb);
         __m128i b1        = _mm_and_si128(_mm_slli_epi16(in1, 5), pix_mask_gb);

         r0                = _mm_mulhi_epi16(r0, mul15_hi);
         r1                = _mm_mulhi_epi16(r1, mul15_hi);
         g0                = _mm_mulhi_epi16(g0, mul15_mid);
         g1                = _mm_mulhi_epi16(g1, mul15_mid);
         b0                = _mm_mulhi_epi16(b0, mul15_mid);
         b1                = _mm_mulhi_epi16(b1, mul15_mid);

         res_lo_bg0        = _mm_unpacklo_epi8(b0, g0);
         res_lo_bg1        = _mm_unpacklo_epi8(b1, g1);
         res_hi_bg0        = _mm_unpackhi_epi8(b0, g0);
         res_hi_bg1        = _mm_unpackhi_epi8(b1, g1);
         res_lo_ra0        = _mm_unpacklo_epi8(r0, a);
         res_lo_ra1        = _mm_unpacklo_epi8(r1, a);
         res_hi_ra0        = _mm_unpackhi_epi8(r0, a);
         res_hi_ra1        = _mm_unpackhi_epi8(r1, a);

         res_lo0           = _mm_or_si128(res_lo_bg0,
               _mm_slli_si128(res_lo_ra0, 2));
         res_lo1           = _mm_or_si128(res_lo_bg1,
               _mm_slli_si128(res_lo_ra1, 2));
         res_hi0           = _mm_or_si128(res_hi_bg0,
               _mm_slli_si128(res_hi_ra0, 2));
         res_hi1           = _mm_or_si128(res_hi_bg1,
               _mm_slli_si128(res_hi_ra1, 2));

         /* Non-POT pixel sizes for the loss */
         store_bgr24_sse2(out, res_lo0, res_hi0, res_lo1, res_hi1);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8, out += 24)
      {
         uint16x8_t in = vld1q_u16(input + w);
         uint16x8_t rt = vshlq_n_u16(in, 1);
         uint16x8_t gt = vshlq_n_u16(in, 6);
         uint16x8_t r  = vsriq_n_u16(rt, rt, 5);
         uint16x8_t g  = vsriq_n_u16(gt, gt, 5);
         uint16x8_t b  = vsliq_n_u16(in, in, 5);
         uint8x8x3_t res;
         res.val[2] = vshrn_n_u16(r, 8);
         res.val[1] = vshrn_n_u16(g, 8);
         res.val[0] = vshrn_n_u16(b, 2);
         vst3_u8(out, res);
      }
#endif

      for (; w < width; w++)
      {
         uint32_t col = pixconv_0rgb1555_to_xrgb8888(input[w]);
         *out++       = (uint8_t)(col);
         *out++       = (uint8_t)(col >>  8);
         *out++       = (uint8_t)(col >> 16);
      }
   }
}

void conv_rgb565_bgr24(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint16_t *input    = (const uint16_t*)input_;
   uint8_t *output          = (uint8_t*)output_;

#if defined(__SSE2__)
   const __m128i pix_mask_r = _mm_set1_epi16(0x1f << 10);
   const __m128i pix_mask_g = _mm_set1_epi16(0x3f <<  5);
   const __m128i pix_mask_b = _mm_set1_epi16(0x1f <<  5);
   const __m128i mul16_r    = _mm_set1_epi16(0x0210);
   const __m128i mul16_g    = _mm_set1_epi16(0x2080);
   const __m128i mul16_b    = _mm_set1_epi16(0x4200);
   const __m128i a          = _mm_set1_epi16(0x00ff);

   int max_width            = width - 15;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width            = width - 7;
#endif

   for (h = 0; h < height; h++, output += out_stride, input += in_stride >> 1)
   {
      uint8_t *out = output;
      int        w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 16, out += 48)
      {
         __m128i res_lo_bg0, res_hi_bg0, res_lo_ra0, res_hi_ra0;
         __m128i res_lo_bg1, res_hi_bg1, res_lo_ra1, res_hi_ra1;
         __m128i res_lo0, res_hi0, res_lo1, res_hi1;
         const __m128i in0 = _mm_loadu_si128((const __m128i*)(input + w));
         const __m128i in1 = _mm_loadu_si128((const __m128i*)(input + w + 8));
         __m128i r0 = _mm_and_si128(_mm_srli_epi16(in0, 1), pix_mask_r);
         __m128i g0 = _mm_and_si128(in0, pix_mask_g);
         __m128i b0 = _mm_and_si128(_mm_slli_epi16(in0, 5), pix_mask_b);
         __m128i r1 = _mm_and_si128(_mm_srli_epi16(in1, 1), pix_mask_r);
         __m128i g1 = _mm_and_si128(in1, pix_mask_g);
         __m128i b1 = _mm_and_si128(_mm_slli_epi16(in1, 5), pix_mask_b);

         r0         = _mm_mulhi_epi16(r0, mul16_r);
         g0         = _mm_mulhi_epi16(g0, mul16_g);
         b0         = _mm_mulhi_epi16(b0, mul16_b);
         r1         = _mm_mulhi_epi16(r1, mul16_r);
         g1         = _mm_mulhi_epi16(g1, mul16_g);
         b1         = _mm_mulhi_epi16(b1, mul16_b);

         res_lo_bg0 = _mm_unpacklo_epi8(b0, g0);
         res_hi_bg0 = _mm_unpackhi_epi8(b0, g0);
         res_lo_ra0 = _mm_unpacklo_epi8(r0, a);
         res_hi_ra0 = _mm_unpackhi_epi8(r0, a);
         res_lo_bg1 = _mm_unpacklo_epi8(b1, g1);
         res_hi_bg1 = _mm_unpackhi_epi8(b1, g1);
         res_lo_ra1 = _mm_unpacklo_epi8(r1, a);
         res_hi_ra1 = _mm_unpackhi_epi8(r1, a);

         res_lo0    = _mm_or_si128(res_lo_bg0,
               _mm_slli_si128(res_lo_ra0, 2));
         res_hi0    = _mm_or_si128(res_hi_bg0,
               _mm_slli_si128(res_hi_ra0, 2));
         res_lo1    = _mm_or_si128(res_lo_bg1,
               _mm_slli_si128(res_lo_ra1, 2));
         res_hi1    = _mm_or_si128(res_hi_bg1,
               _mm_slli_si128(res_hi_ra1, 2));

         store_bgr24_sse2(out, res_lo0, res_hi0, res_lo1, res_hi1);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8, out += 24)
      {
         uint16x8_t in = vld1q_u16(input + w);
         uint16x8_t r  = vsriq_n_u16(in, in, 5);
         uint16x8_t b  = vsliq_n_u16(in, in, 5);
         uint16x8_t g  = vsriq_n_u16(b,  b,  6);
         uint8x8x3_t res;
         res.val[2] = vshrn_n_u16(r, 8);
         res.val[1] = vshrn_n_u16(g, 8);
         res.val[0] = vshrn_n_u16(b, 2);
         vst3_u8(out, res);
      }
#endif

      for (; w < width; w++)
      {
         uint32_t col = pixconv_rgb565_to_xrgb8888(input[w]);
         *out++       = (uint8_t)(col);
         *out++       = (uint8_t)(col >>  8);
         *out++       = (uint8_t)(col >> 16);
      }
   }
}

void conv_bgr24_argb8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint8_t *input = (const uint8_t*)input_;
   uint32_t *output     = (uint32_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride)
   {
      const uint8_t *inp = input;
      w = 0;
#if (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 8 <= width; w += 8, inp += 24)
      {
         uint8x8x3_t in = vld3_u8(inp);
         uint8x8x4_t res;
         res.val[0] = in.val[0];
         res.val[1] = in.val[1];
         res.val[2] = in.val[2];
         res.val[3] = vdup_n_u8(0xffu);
         vst4_u8((uint8_t*)(output + w), res);
      }
#elif RETRO_IS_LITTLE_ENDIAN
      /* Four pixels are three words on a little-endian host:
       * b0 g0 r0 b1 | g1 r1 b2 g2 | r2 b3 g3 r3. */
      for (; w + 4 <= width; w += 4, inp += 12)
      {
         uint32_t w0, w1, w2;
         memcpy(&w0, inp + 0, sizeof(w0));
         memcpy(&w1, inp + 4, sizeof(w1));
         memcpy(&w2, inp + 8, sizeof(w2));
         output[w + 0] = 0xff000000u | (w0 & 0x00ffffffu);
         output[w + 1] = 0xff000000u | (w0 >> 24) | ((w1 & 0x0000ffffu) << 8);
         output[w + 2] = 0xff000000u | (w1 >> 16) | ((w2 & 0x000000ffu) << 16);
         output[w + 3] = 0xff000000u | (w2 >> 8);
      }
#endif
      for (; w < width; w++)
      {
         uint32_t b = *inp++;
         uint32_t g = *inp++;
         uint32_t r = *inp++;
         output[w]  = (0xffu << 24) | (r << 16) | (g << 8) | (b << 0);
      }
   }
}

void conv_bgr24_rgb565(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint8_t *input = (const uint8_t*)input_;
   uint16_t *output     = (uint16_t*)output_;
   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride)
   {
      const uint8_t *inp = input;
      w = 0;
#if (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 8 <= width; w += 8, inp += 24)
      {
         uint8x8x3_t in = vld3_u8(inp);
         uint16x8_t  r  = vshll_n_u8(vand_u8(in.val[2], vdup_n_u8(0xf8)), 8);
         uint16x8_t  g  = vshll_n_u8(vand_u8(in.val[1], vdup_n_u8(0xfc)), 3);
         uint16x8_t  b  = vmovl_u8(vshr_n_u8(in.val[0], 3));
         vst1q_u16(output + w, vorrq_u16(r, vorrq_u16(g, b)));
      }
#endif
      for (; w < width; w++)
      {
         uint16_t b = *inp++;
         uint16_t g = *inp++;
         uint16_t r = *inp++;

         output[w] = ((r & 0x00F8) << 8) | ((g&0x00FC) << 3) | ((b&0x00F8) >> 3);
      }
   }
}

void conv_argb8888_rgb565(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint32_t *input = (const uint32_t*)input_;
   uint16_t *output      = (uint16_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 2)
   {
      w = 0;
#if defined(__SSE2__)
      for (; w + 8 <= width; w += 8)
      {
         const __m128i rm   = _mm_set1_epi32(0xf800);
         const __m128i gm   = _mm_set1_epi32(0x07e0);
         const __m128i bm   = _mm_set1_epi32(0x001f);
         const __m128i bias = _mm_set1_epi32(0x8000);
         __m128i x0 = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i x1 = _mm_loadu_si128((const __m128i*)(input + w + 4));
         x0 = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x0, 8), rm),
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x0, 5), gm),
                            _mm_and_si128(_mm_srli_epi32(x0, 3), bm)));
         x1 = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x1, 8), rm),
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x1, 5), gm),
                            _mm_and_si128(_mm_srli_epi32(x1, 3), bm)));
         /* Bias for SSE2's signed 32-to-16 pack. */
         _mm_storeu_si128((__m128i*)(output + w), _mm_xor_si128(
               _mm_packs_epi32(_mm_sub_epi32(x0, bias),
                              _mm_sub_epi32(x1, bias)),
               _mm_set1_epi16(-32768)));
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 4 <= width; w += 4)
      {
         uint32x4_t c = vld1q_u32(input + w);
         uint32x4_t r = vandq_u32(vshrq_n_u32(c, 8), vdupq_n_u32(0xf800));
         uint32x4_t g = vandq_u32(vshrq_n_u32(c, 5), vdupq_n_u32(0x07e0));
         uint32x4_t b = vandq_u32(vshrq_n_u32(c, 3), vdupq_n_u32(0x001f));
         vst1_u16(output + w, vmovn_u32(vorrq_u32(r, vorrq_u32(g, b))));
      }
#endif
      for (; w < width; w++)
      {
         uint32_t c;
         uint16_t packed;
         /* Byte accesses keep in-place narrowing alias-safe. */
         memcpy(&c, input + w, sizeof(c));
         packed = (uint16_t)(((c >> 8) & 0xf800)
               | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
         memcpy(output + w, &packed, sizeof(packed));
      }
   }
}

void conv_argb8888_0rgb1555(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint32_t *input = (const uint32_t*)input_;
   uint16_t *output      = (uint16_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride >> 1, input += in_stride >> 2)
   {
      w = 0;
#if (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w + 8 <= width; w += 8)
      {
         uint8x8x4_t in = vld4_u8((const uint8_t*)(input + w));
         uint16x8_t  r  = vshll_n_u8(vand_u8(in.val[2], vdup_n_u8(0xf8)), 7);
         uint16x8_t  g  = vshll_n_u8(vand_u8(in.val[1], vdup_n_u8(0xf8)), 2);
         uint16x8_t  b  = vmovl_u8(vshr_n_u8(in.val[0], 3));
         vst1q_u16(output + w, vorrq_u16(r, vorrq_u16(g, b)));
      }
#elif defined(__SSE2__)
      for (; w + 8 <= width; w += 8)
      {
         const __m128i rm = _mm_set1_epi32(0x7c00);
         const __m128i gm = _mm_set1_epi32(0x03e0);
         const __m128i bm = _mm_set1_epi32(0x001f);
         __m128i x0 = _mm_loadu_si128((const __m128i*)(input + w));
         __m128i x1 = _mm_loadu_si128((const __m128i*)(input + w + 4));
         x0 = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x0, 9), rm),
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x0, 6), gm),
                            _mm_and_si128(_mm_srli_epi32(x0, 3), bm)));
         x1 = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x1, 9), rm),
               _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x1, 6), gm),
                            _mm_and_si128(_mm_srli_epi32(x1, 3), bm)));
         /* Every result is at most 0x7fff, so the signed pack is exact. */
         _mm_storeu_si128((__m128i*)(output + w), _mm_packs_epi32(x0, x1));
      }
#endif
      for (; w < width; w++)
      {
         uint32_t col = input[w];
         output[w]    = (uint16_t)(((col >> 9) & 0x7c00)
               | ((col >> 6) & 0x03e0) | ((col >> 3) & 0x001f));
      }
   }
}

void conv_argb8888_bgr24(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint32_t *input = (const uint32_t*)input_;
   uint8_t *output       = (uint8_t*)output_;

#if defined(__SSE2__)
   int max_width = width - 15;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride, input += in_stride >> 2)
   {
      uint8_t *out = output;
      int        w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 16, out += 48)
      {
         __m128i l0 = _mm_loadu_si128((const __m128i*)(input + w +  0));
         __m128i l1 = _mm_loadu_si128((const __m128i*)(input + w +  4));
         __m128i l2 = _mm_loadu_si128((const __m128i*)(input + w +  8));
         __m128i l3 = _mm_loadu_si128((const __m128i*)(input + w + 12));
         store_bgr24_sse2(out, l0, l1, l2, l3);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8, out += 24)
      {
         uint8x8x4_t in = vld4_u8((const uint8_t*)(input + w));
         uint8x8x3_t res;
         res.val[0] = in.val[0];
         res.val[1] = in.val[1];
         res.val[2] = in.val[2];
         vst3_u8(out, res);
      }
#endif

      for (; w < width; w++)
      {
         uint32_t col = input[w];
         *out++       = (uint8_t)(col >>  0);
         *out++       = (uint8_t)(col >>  8);
         *out++       = (uint8_t)(col >> 16);
      }
   }
}

#if defined(__SSE2__)
static INLINE __m128i conv_shuffle_rb_epi32(__m128i c)
{
   /* SSSE3 plz */
   const __m128i b_mask = _mm_set1_epi32(0x000000ff);
   const __m128i g_mask = _mm_set1_epi32(0x0000ff00);
   const __m128i r_mask = _mm_set1_epi32(0x00ff0000);
   __m128i sl = _mm_and_si128(_mm_slli_epi32(c, 16), r_mask);
   __m128i sr = _mm_and_si128(_mm_srli_epi32(c, 16), b_mask);
   __m128i g  = _mm_and_si128(c, g_mask);
   __m128i rb = _mm_or_si128(sl, sr);
   return _mm_or_si128(g, rb);
}
#endif

void conv_abgr8888_bgr24(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint32_t *input = (const uint32_t*)input_;
   uint8_t *output       = (uint8_t*)output_;

#if defined(__SSE2__)
   int max_width = width - 15;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width = width - 7;
#endif

   for (h = 0; h < height;
         h++, output += out_stride, input += in_stride >> 2)
   {
      uint8_t *out = output;
      int        w = 0;
#if defined(__SSE2__)
      for (; w < max_width; w += 16, out += 48)
      {
		 __m128i a = _mm_loadu_si128((const __m128i*)(input + w +  0));
		 __m128i b = _mm_loadu_si128((const __m128i*)(input + w +  4));
		 __m128i c = _mm_loadu_si128((const __m128i*)(input + w +  8));
		 __m128i d = _mm_loadu_si128((const __m128i*)(input + w + 12));
         a = conv_shuffle_rb_epi32(a);
         b = conv_shuffle_rb_epi32(b);
         c = conv_shuffle_rb_epi32(c);
         d = conv_shuffle_rb_epi32(d);
         store_bgr24_sse2(out, a, b, c, d);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      for (; w < max_width; w += 8, out += 24)
      {
         uint8x8x4_t in = vld4_u8((const uint8_t*)(input + w));
         uint8x8x3_t res;
         res.val[0] = in.val[2];
         res.val[1] = in.val[1];
         res.val[2] = in.val[0];
         vst3_u8(out, res);
      }
#endif

      for (; w < width; w++)
      {
         uint32_t col = input[w];
         *out++       = (uint8_t)(col >> 16);
         *out++       = (uint8_t)(col >>  8);
         *out++       = (uint8_t)(col >>  0);
      }
   }
}

void conv_argb8888_abgr8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h, w;
   const uint32_t *input = (const uint32_t*)input_;
   uint32_t *output      = (uint32_t*)output_;
#if defined(__SSE2__)
   const __m128i mask_ag = _mm_set1_epi32(0xff00ff00);
   const __m128i mask_r  = _mm_set1_epi32(0x00ff0000);
   const __m128i mask_b  = _mm_set1_epi32(0x000000ff);
   int max_width         = width - 3;
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   int max_width         = width - 3;
#endif

   for (h = 0; h < height;
         h++, output += out_stride >> 2, input += in_stride >> 2)
   {
      w = 0;
#if defined(__SSE2__)
      /* Swap R and B while keeping A and G in place; identical per-lane
       * to the scalar path. */
      for (; w < max_width; w += 4)
      {
         const __m128i col = _mm_loadu_si128((const __m128i*)(input + w));
         const __m128i ag  = _mm_and_si128(col, mask_ag);
         const __m128i r   = _mm_and_si128(_mm_slli_epi32(col, 16), mask_r);
         const __m128i b   = _mm_and_si128(_mm_srli_epi32(col, 16), mask_b);
         _mm_storeu_si128((__m128i*)(output + w),
               _mm_or_si128(ag, _mm_or_si128(r, b)));
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      /* Reverse the four bytes of each pixel (A,R,G,B -> B,G,R,A) then
       * rotate so A and G return to their lanes: equivalently, view the
       * pixels as bytes and swap byte 0 with byte 2 per pixel. */
      for (; w < max_width; w += 4)
      {
         /* Swap the R and B bytes of each pixel, keeping A and G, using
          * the same shift/mask arithmetic as the scalar path (portable
          * across ARMv7 and AArch64 NEON). */
         const uint32x4_t mask_ag = vdupq_n_u32(0xff00ff00);
         const uint32x4_t mask_r  = vdupq_n_u32(0x00ff0000);
         const uint32x4_t mask_b  = vdupq_n_u32(0x000000ff);
         uint32x4_t col = vld1q_u32(input + w);
         uint32x4_t ag  = vandq_u32(col, mask_ag);
         uint32x4_t r   = vandq_u32(vshlq_n_u32(col, 16), mask_r);
         uint32x4_t b   = vandq_u32(vshrq_n_u32(col, 16), mask_b);
         vst1q_u32(output + w, vorrq_u32(ag, vorrq_u32(r, b)));
      }
#endif
      for (; w < width; w++)
      {
         uint32_t col = input[w];
         output[w]    = ((col << 16) & 0xff0000) |
            ((col >> 16) & 0xff) | (col & 0xff00ff00);
      }
   }
}

#define PIXCONV_YUV_SHIFT 6
#define PIXCONV_YUV_OFFSET (1 << (PIXCONV_YUV_SHIFT - 1))
#define PIXCONV_YUV_MAT_Y (1 << 6)
#define PIXCONV_YUV_MAT_U_G (-22)
#define PIXCONV_YUV_MAT_U_B (113)
#define PIXCONV_YUV_MAT_V_R (90)
#define PIXCONV_YUV_MAT_V_G (-46)

void conv_yuyv_argb8888(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   const uint8_t *input        = (const uint8_t*)input_;
   uint32_t *output            = (uint32_t*)output_;

#if defined(__SSE2__)
   const __m128i mask_y        = _mm_set1_epi16(0xffu);
   const __m128i mask_u        = _mm_set1_epi32(0xffu << 8);
   const __m128i mask_v        = _mm_set1_epi32(0xffu << 24);
   const __m128i chroma_offset = _mm_set1_epi16(128);
   const __m128i round_offset  = _mm_set1_epi16(PIXCONV_YUV_OFFSET);

   const __m128i yuv_mul       = _mm_set1_epi16(PIXCONV_YUV_MAT_Y);
   const __m128i u_g_mul       = _mm_set1_epi16(PIXCONV_YUV_MAT_U_G);
   const __m128i u_b_mul       = _mm_set1_epi16(PIXCONV_YUV_MAT_U_B);
   const __m128i v_r_mul       = _mm_set1_epi16(PIXCONV_YUV_MAT_V_R);
   const __m128i v_g_mul       = _mm_set1_epi16(PIXCONV_YUV_MAT_V_G);
   const __m128i a             = _mm_cmpeq_epi16(
         _mm_setzero_si128(), _mm_setzero_si128());
#endif

   for (h = 0; h < height; h++, output += out_stride >> 2, input += in_stride)
   {
      const uint8_t *src = input;
      uint32_t      *dst = output;
      int              w = 0;

#if defined(__SSE2__)
      /* Each loop processes 16 pixels. */
      for (; w + 16 <= width; w += 16, src += 32, dst += 16)
      {
         __m128i u, v, u0_g, u1_g, u0_b, u1_b, v0_r, v1_r, v0_g, v1_g,
                 r0, g0, b0, r1, g1, b1;
         __m128i res_lo_bg, res_hi_bg, res_lo_ra, res_hi_ra;
         __m128i res0, res1, res2, res3;
         __m128i yuv0 = _mm_loadu_si128((const __m128i*)(src +  0)); /* [Y0, U0, Y1, V0, Y2, U1, Y3, V1, ...] */
         __m128i yuv1 = _mm_loadu_si128((const __m128i*)(src + 16)); /* [Y0, U0, Y1, V0, Y2, U1, Y3, V1, ...] */

         __m128i _y0 = _mm_and_si128(yuv0, mask_y); /* [Y0, Y1, Y2, ...] (16-bit) */
         __m128i u0 = _mm_and_si128(yuv0, mask_u); /* [0, U0, 0, 0, 0, U1, 0, 0, ...] */
         __m128i v0 = _mm_and_si128(yuv0, mask_v); /* [0, 0, 0, V1, 0, , 0, V1, ...] */
         __m128i _y1 = _mm_and_si128(yuv1, mask_y); /* [Y0, Y1, Y2, ...] (16-bit) */
         __m128i u1 = _mm_and_si128(yuv1, mask_u); /* [0, U0, 0, 0, 0, U1, 0, 0, ...] */
         __m128i v1 = _mm_and_si128(yuv1, mask_v); /* [0, 0, 0, V1, 0, , 0, V1, ...] */

         /* Juggle around to get U and V in the same 16-bit format as Y. */
         u0 = _mm_srli_si128(u0, 1);
         v0 = _mm_srli_si128(v0, 3);
         u1 = _mm_srli_si128(u1, 1);
         v1 = _mm_srli_si128(v1, 3);
         u = _mm_packs_epi32(u0, u1);
         v = _mm_packs_epi32(v0, v1);

         /* Apply YUV offsets (U, V) -= (-128, -128). */
         u = _mm_sub_epi16(u, chroma_offset);
         v = _mm_sub_epi16(v, chroma_offset);

         /* Upscale chroma horizontally (nearest). */
         u0 = _mm_unpacklo_epi16(u, u);
         u1 = _mm_unpackhi_epi16(u, u);
         v0 = _mm_unpacklo_epi16(v, v);
         v1 = _mm_unpackhi_epi16(v, v);

         /* Apply transformations. */
         _y0 = _mm_mullo_epi16(_y0, yuv_mul);
         _y1 = _mm_mullo_epi16(_y1, yuv_mul);
         u0_g   = _mm_mullo_epi16(u0, u_g_mul);
         u1_g   = _mm_mullo_epi16(u1, u_g_mul);
         u0_b   = _mm_mullo_epi16(u0, u_b_mul);
         u1_b   = _mm_mullo_epi16(u1, u_b_mul);
         v0_r   = _mm_mullo_epi16(v0, v_r_mul);
         v1_r   = _mm_mullo_epi16(v1, v_r_mul);
         v0_g   = _mm_mullo_epi16(v0, v_g_mul);
         v1_g   = _mm_mullo_epi16(v1, v_g_mul);

         /* Add contibutions from the transformed components. */
         r0 = _mm_srai_epi16(_mm_adds_epi16(_mm_adds_epi16(_y0, v0_r),
                  round_offset), PIXCONV_YUV_SHIFT);
         g0 = _mm_srai_epi16(_mm_adds_epi16(
                  _mm_adds_epi16(_mm_adds_epi16(_y0, v0_g), u0_g), round_offset), PIXCONV_YUV_SHIFT);
         b0 = _mm_srai_epi16(_mm_adds_epi16(
                  _mm_adds_epi16(_y0, u0_b), round_offset), PIXCONV_YUV_SHIFT);

         r1 = _mm_srai_epi16(_mm_adds_epi16(
                  _mm_adds_epi16(_y1, v1_r), round_offset), PIXCONV_YUV_SHIFT);
         g1 = _mm_srai_epi16(_mm_adds_epi16(
                  _mm_adds_epi16(_mm_adds_epi16(_y1, v1_g), u1_g), round_offset), PIXCONV_YUV_SHIFT);
         b1 = _mm_srai_epi16(_mm_adds_epi16(
                  _mm_adds_epi16(_y1, u1_b), round_offset), PIXCONV_YUV_SHIFT);

         /* Saturate into 8-bit. */
         r0 = _mm_packus_epi16(r0, r1);
         g0 = _mm_packus_epi16(g0, g1);
         b0 = _mm_packus_epi16(b0, b1);

         /* Interleave into ARGB. */
         res_lo_bg = _mm_unpacklo_epi8(b0, g0);
         res_hi_bg = _mm_unpackhi_epi8(b0, g0);
         res_lo_ra = _mm_unpacklo_epi8(r0, a);
         res_hi_ra = _mm_unpackhi_epi8(r0, a);
         res0 = _mm_unpacklo_epi16(res_lo_bg, res_lo_ra);
         res1 = _mm_unpackhi_epi16(res_lo_bg, res_lo_ra);
         res2 = _mm_unpacklo_epi16(res_hi_bg, res_hi_ra);
         res3 = _mm_unpackhi_epi16(res_hi_bg, res_hi_ra);

         _mm_storeu_si128((__m128i*)(dst +  0), res0);
         _mm_storeu_si128((__m128i*)(dst +  4), res1);
         _mm_storeu_si128((__m128i*)(dst +  8), res2);
         _mm_storeu_si128((__m128i*)(dst + 12), res3);
      }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
      /* Same 16-bit fixed point as the scalar path: every term fits
       * in int16, the shift is arithmetic and vqmovun_s16 does the
       * clamp to 0..255. */
      for (; w + 16 <= width; w += 16, src += 32, dst += 16)
      {
         uint8x8x4_t yuyv = vld4_u8(src); /* Y0 U Y1 V, eight pairs */
         int16x8_t   y0   = vreinterpretq_s16_u16(
               vshll_n_u8(yuyv.val[0], PIXCONV_YUV_SHIFT));
         int16x8_t   y1   = vreinterpretq_s16_u16(
               vshll_n_u8(yuyv.val[2], PIXCONV_YUV_SHIFT));
         int16x8_t   u    = vsubq_s16(vreinterpretq_s16_u16(
                  vmovl_u8(yuyv.val[1])), vdupq_n_s16(128));
         int16x8_t   v    = vsubq_s16(vreinterpretq_s16_u16(
                  vmovl_u8(yuyv.val[3])), vdupq_n_s16(128));
         int16x8_t   rc   = vmlaq_n_s16(vdupq_n_s16(PIXCONV_YUV_OFFSET),
               v, PIXCONV_YUV_MAT_V_R);
         int16x8_t   gc   = vmlaq_n_s16(vmlaq_n_s16(
                  vdupq_n_s16(PIXCONV_YUV_OFFSET), u, PIXCONV_YUV_MAT_U_G), v, PIXCONV_YUV_MAT_V_G);
         int16x8_t   bc   = vmlaq_n_s16(vdupq_n_s16(PIXCONV_YUV_OFFSET),
               u, PIXCONV_YUV_MAT_U_B);
         uint8x8x2_t r, g, b;
         uint8x8x4_t res;

         r = vzip_u8(
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y0, rc), PIXCONV_YUV_SHIFT)),
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y1, rc), PIXCONV_YUV_SHIFT)));
         g = vzip_u8(
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y0, gc), PIXCONV_YUV_SHIFT)),
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y1, gc), PIXCONV_YUV_SHIFT)));
         b = vzip_u8(
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y0, bc), PIXCONV_YUV_SHIFT)),
               vqmovun_s16(vshrq_n_s16(vaddq_s16(y1, bc), PIXCONV_YUV_SHIFT)));

         res.val[3] = vdup_n_u8(0xffu);
         res.val[0] = b.val[0];
         res.val[1] = g.val[0];
         res.val[2] = r.val[0];
         vst4_u8((uint8_t*)(dst + 0), res);
         res.val[0] = b.val[1];
         res.val[1] = g.val[1];
         res.val[2] = r.val[1];
         vst4_u8((uint8_t*)(dst + 8), res);
      }
#endif

      /* Finish off the rest (if any) in C. */
      for (; w < width; w += 2, src += 4, dst += 2)
      {
         int _y0    = src[0];
         int  u     = src[1] - 128;
         int _y1    = src[2];
         int  v     = src[3] - 128;

         uint8_t r0 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y0 +                   PIXCONV_YUV_MAT_V_R * v + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);
         uint8_t g0 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y0 + PIXCONV_YUV_MAT_U_G * u + PIXCONV_YUV_MAT_V_G * v + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);
         uint8_t b0 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y0 + PIXCONV_YUV_MAT_U_B * u                   + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);

         uint8_t r1 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y1 +                   PIXCONV_YUV_MAT_V_R * v + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);
         uint8_t g1 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y1 + PIXCONV_YUV_MAT_U_G * u + PIXCONV_YUV_MAT_V_G * v + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);
         uint8_t b1 = clamp_8bit((PIXCONV_YUV_MAT_Y * _y1 + PIXCONV_YUV_MAT_U_B * u                   + PIXCONV_YUV_OFFSET) >> PIXCONV_YUV_SHIFT);

         dst[0]     = 0xff000000u | (r0 << 16) | (g0 << 8) | (b0 << 0);
         dst[1]     = 0xff000000u | (r1 << 16) | (g1 << 8) | (b1 << 0);
      }
   }
}

/* Each row's own @width pixels of @bpp bytes: a rectangle inside a
 * larger image is copied without the rest of its rows */
static void conv_copy_bpp(void *output_, const void *input_,
      int width, int height, int out_stride, int in_stride, int bpp)
{
   int h;
   size_t copy_len      = (size_t)width * bpp;
   const uint8_t *input = (const uint8_t*)input_;
   uint8_t *output      = (uint8_t*)output_;

   for (h = 0; h < height;
         h++, output += out_stride, input += in_stride)
      memcpy(output, input, copy_len);
}

void conv_copy_16(void *output, const void *input,
      int width, int height,
      int out_stride, int in_stride)
{
   conv_copy_bpp(output, input, width, height, out_stride, in_stride, 2);
}

void conv_copy_24(void *output, const void *input,
      int width, int height,
      int out_stride, int in_stride)
{
   conv_copy_bpp(output, input, width, height, out_stride, in_stride, 3);
}

void conv_copy_32(void *output, const void *input,
      int width, int height,
      int out_stride, int in_stride)
{
   conv_copy_bpp(output, input, width, height, out_stride, in_stride, 4);
}

/* BT.601 in 1.15 fixed point, luma to 16-235 and chroma to 16-240. The
 * chroma weights add up to nothing, so greys stay grey. */
#define PIXCONV_YUV_YR 8414
#define PIXCONV_YUV_YG 16519
#define PIXCONV_YUV_YB 3208
#define PIXCONV_YUV_UR (-4857)
#define PIXCONV_YUV_UG (-9535)
#define PIXCONV_YUV_C  14392    /* blue in U and red in V */
#define PIXCONV_YUV_VG (-12052)
#define PIXCONV_YUV_VB (-2340)
/* The offset and half a unit, as a product for the free half of green's
 * multiply-add: luma's at 15 bits, chroma's, of four pixels, at 17 */
#define PIXCONV_YUV_ROUND  16384
#define PIXCONV_YUV_YROUND 33
#define PIXCONV_YUV_CROUND 1028

#if defined(__SSE2__)
#define PIXCONV_YUV_PAIR(lo, hi) \
   ((int)(((uint32_t)(uint16_t)(hi) << 16) | (uint16_t)(lo)))

#ifdef PIXCONV_HAVE_WIDE
#define PIXCONV_YUV_LUMA_AVX2(rb, ga) \
   _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(rb, ky_rb), \
         _mm256_madd_epi16(_mm256_or_si256(_mm256_and_si256(ga, mask_g), \
               y_round), ky_g)), 15)
#define PIXCONV_YUV_CHROMA_AVX2(rb, g, k_rb, k_g) \
   _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(rb, k_rb), \
         _mm256_madd_epi16(g, k_g)), 17)
#define PIXCONV_YUV_HADD_AVX2(a, b) \
   _mm256_permute4x64_epi64(_mm256_add_epi16( \
      _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a), \
            _mm256_castsi256_ps(b), _MM_SHUFFLE(2, 0, 2, 0))), \
      _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a), \
            _mm256_castsi256_ps(b), _MM_SHUFFLE(3, 1, 3, 1)))), \
      _MM_SHUFFLE(3, 1, 2, 0))

/* Two rows, 32 pixels at a time. Returns how many it did. */
PIXCONV_TARGET_AVX2
static int pixconv_yuv420_rows_avx2(uint8_t *y0, uint8_t *y1,
      uint8_t *u, uint8_t *v, const uint32_t *in0, const uint32_t *in1,
      int width, int swap_rb)
{
   int w;
   const __m256i mask_rb = _mm256_set1_epi32(0x00ff00ff);
   const __m256i mask_g  = _mm256_set1_epi32(0x000000ff);
   const __m256i y_round = _mm256_set1_epi32(PIXCONV_YUV_YROUND << 16);
   const __m256i c_round = _mm256_set1_epi32(PIXCONV_YUV_CROUND << 16);
   const __m256i ky_rb   = _mm256_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_YR, PIXCONV_YUV_YB) : PIXCONV_YUV_PAIR(PIXCONV_YUV_YB, PIXCONV_YUV_YR));
   const __m256i ky_g    = _mm256_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_YG, PIXCONV_YUV_ROUND));
   const __m256i ku_rb   = _mm256_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_UR, PIXCONV_YUV_C)  : PIXCONV_YUV_PAIR(PIXCONV_YUV_C, PIXCONV_YUV_UR));
   const __m256i ku_g    = _mm256_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_UG, PIXCONV_YUV_ROUND));
   const __m256i kv_rb   = _mm256_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_C, PIXCONV_YUV_VB)  : PIXCONV_YUV_PAIR(PIXCONV_YUV_VB, PIXCONV_YUV_C));
   const __m256i kv_g    = _mm256_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_VG, PIXCONV_YUV_ROUND));
   const __m256i order   = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);

   for (w = 0; w + 32 <= width; w += 32)
   {
      __m256i top[4], low[4], rb[4], g[4];
      __m256i rb0, rb1, g0, g1, cu, cv;
      int i;
      for (i = 0; i < 4; i++)
      {
         __m256i p0  = _mm256_loadu_si256((const __m256i*)(in0 + w + i * 8));
         __m256i p1  = _mm256_loadu_si256((const __m256i*)(in1 + w + i * 8));
         __m256i a   = _mm256_and_si256(p0, mask_rb);
         __m256i b   = _mm256_and_si256(p1, mask_rb);
         __m256i ga  = _mm256_srli_epi32(p0, 8);
         __m256i gb  = _mm256_srli_epi32(p1, 8);
         top[i]      = PIXCONV_YUV_LUMA_AVX2(a, ga);
         low[i]      = PIXCONV_YUV_LUMA_AVX2(b, gb);
         rb[i]       = _mm256_add_epi16(a, b);
         g[i]        = _mm256_add_epi16(_mm256_and_si256(ga, mask_g),
               _mm256_and_si256(gb, mask_g));
      }
      _mm256_storeu_si256((__m256i*)(y0 + w), _mm256_permutevar8x32_epi32(
               _mm256_packus_epi16(_mm256_packs_epi32(top[0], top[1]),
                  _mm256_packs_epi32(top[2], top[3])), order));
      _mm256_storeu_si256((__m256i*)(y1 + w), _mm256_permutevar8x32_epi32(
               _mm256_packus_epi16(_mm256_packs_epi32(low[0], low[1]),
                  _mm256_packs_epi32(low[2], low[3])), order));

      rb0 = PIXCONV_YUV_HADD_AVX2(rb[0], rb[1]);
      rb1 = PIXCONV_YUV_HADD_AVX2(rb[2], rb[3]);
      g0  = _mm256_or_si256(PIXCONV_YUV_HADD_AVX2(g[0], g[1]), c_round);
      g1  = _mm256_or_si256(PIXCONV_YUV_HADD_AVX2(g[2], g[3]), c_round);
      cu  = _mm256_permute4x64_epi64(_mm256_packs_epi32(
               PIXCONV_YUV_CHROMA_AVX2(rb0, g0, ku_rb, ku_g),
               PIXCONV_YUV_CHROMA_AVX2(rb1, g1, ku_rb, ku_g)),
            _MM_SHUFFLE(3, 1, 2, 0));
      cv  = _mm256_permute4x64_epi64(_mm256_packs_epi32(
               PIXCONV_YUV_CHROMA_AVX2(rb0, g0, kv_rb, kv_g),
               PIXCONV_YUV_CHROMA_AVX2(rb1, g1, kv_rb, kv_g)),
            _MM_SHUFFLE(3, 1, 2, 0));
      if (!v)
         _mm256_storeu_si256((__m256i*)(u + w),
               _mm256_or_si256(cu, _mm256_slli_epi16(cv, 8)));
      else
      {
         cu = _mm256_permute4x64_epi64(_mm256_packus_epi16(cu, cv),
               _MM_SHUFFLE(3, 1, 2, 0));
         _mm_storeu_si128((__m128i*)(u + w / 2),
               _mm256_castsi256_si128(cu));
         _mm_storeu_si128((__m128i*)(v + w / 2),
               _mm256_extracti128_si256(cu, 1));
      }
   }
   PIXCONV_ZEROUPPER();
   return w;
}
#endif

#define PIXCONV_YUV_LUMA(rb, ga) \
   _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(rb, ky_rb), \
         _mm_madd_epi16(_mm_or_si128(_mm_and_si128(ga, mask_g), \
               y_round), ky_g)), 15)
#define PIXCONV_YUV_CHROMA(rb, g, k_rb, k_g) \
   _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(rb, k_rb), \
         _mm_madd_epi16(g, k_g)), 17)
#define PIXCONV_YUV_HADD(a, b) \
   _mm_add_epi16( \
      _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), \
            _mm_castsi128_ps(b), _MM_SHUFFLE(2, 0, 2, 0))), \
      _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), \
            _mm_castsi128_ps(b), _MM_SHUFFLE(3, 1, 3, 1))))

static int pixconv_yuv420_rows(uint8_t *y0, uint8_t *y1,
      uint8_t *u, uint8_t *v, const uint32_t *in0, const uint32_t *in1,
      int width, int swap_rb)
{
   int w;
   const __m128i mask_rb = _mm_set1_epi32(0x00ff00ff);
   const __m128i mask_g  = _mm_set1_epi32(0x000000ff);
   const __m128i y_round = _mm_set1_epi32(PIXCONV_YUV_YROUND << 16);
   const __m128i c_round = _mm_set1_epi32(PIXCONV_YUV_CROUND << 16);
   const __m128i ky_rb   = _mm_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_YR, PIXCONV_YUV_YB) : PIXCONV_YUV_PAIR(PIXCONV_YUV_YB, PIXCONV_YUV_YR));
   const __m128i ky_g    = _mm_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_YG, PIXCONV_YUV_ROUND));
   const __m128i ku_rb   = _mm_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_UR, PIXCONV_YUV_C)  : PIXCONV_YUV_PAIR(PIXCONV_YUV_C, PIXCONV_YUV_UR));
   const __m128i ku_g    = _mm_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_UG, PIXCONV_YUV_ROUND));
   const __m128i kv_rb   = _mm_set1_epi32(swap_rb
         ? PIXCONV_YUV_PAIR(PIXCONV_YUV_C, PIXCONV_YUV_VB)  : PIXCONV_YUV_PAIR(PIXCONV_YUV_VB, PIXCONV_YUV_C));
   const __m128i kv_g    = _mm_set1_epi32(PIXCONV_YUV_PAIR(PIXCONV_YUV_VG, PIXCONV_YUV_ROUND));

   for (w = 0; w + 16 <= width; w += 16)
   {
      __m128i top[4], low[4], rb[4], g[4];
      __m128i rb0, rb1, g0, g1, cu, cv;
      int i;
      for (i = 0; i < 4; i++)
      {
         __m128i p0  = _mm_loadu_si128((const __m128i*)(in0 + w + i * 4));
         __m128i p1  = _mm_loadu_si128((const __m128i*)(in1 + w + i * 4));
         __m128i a   = _mm_and_si128(p0, mask_rb);
         __m128i b   = _mm_and_si128(p1, mask_rb);
         __m128i ga  = _mm_srli_epi32(p0, 8);
         __m128i gb  = _mm_srli_epi32(p1, 8);
         top[i]      = PIXCONV_YUV_LUMA(a, ga);
         low[i]      = PIXCONV_YUV_LUMA(b, gb);
         rb[i]       = _mm_add_epi16(a, b);
         g[i]        = _mm_add_epi16(_mm_and_si128(ga, mask_g),
               _mm_and_si128(gb, mask_g));
      }
      _mm_storeu_si128((__m128i*)(y0 + w),
            _mm_packus_epi16(_mm_packs_epi32(top[0], top[1]),
               _mm_packs_epi32(top[2], top[3])));
      _mm_storeu_si128((__m128i*)(y1 + w),
            _mm_packus_epi16(_mm_packs_epi32(low[0], low[1]),
               _mm_packs_epi32(low[2], low[3])));

      rb0 = PIXCONV_YUV_HADD(rb[0], rb[1]);
      rb1 = PIXCONV_YUV_HADD(rb[2], rb[3]);
      g0  = _mm_or_si128(PIXCONV_YUV_HADD(g[0], g[1]), c_round);
      g1  = _mm_or_si128(PIXCONV_YUV_HADD(g[2], g[3]), c_round);
      cu  = _mm_packs_epi32(PIXCONV_YUV_CHROMA(rb0, g0, ku_rb, ku_g),
            PIXCONV_YUV_CHROMA(rb1, g1, ku_rb, ku_g));
      cv  = _mm_packs_epi32(PIXCONV_YUV_CHROMA(rb0, g0, kv_rb, kv_g),
            PIXCONV_YUV_CHROMA(rb1, g1, kv_rb, kv_g));
      if (!v)
         _mm_storeu_si128((__m128i*)(u + w),
               _mm_or_si128(cu, _mm_slli_epi16(cv, 8)));
      else
      {
         cu = _mm_packus_epi16(cu, cv);
         _mm_storel_epi64((__m128i*)(u + w / 2), cu);
         _mm_storel_epi64((__m128i*)(v + w / 2), _mm_srli_si128(cu, 8));
      }
   }
   return w;
}
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
static uint8x8_t pixconv_yuv_luma(uint8x8_t r_, uint8x8_t g_, uint8x8_t b_)
{
   const uint32x4_t round = vdupq_n_u32(PIXCONV_YUV_YROUND * PIXCONV_YUV_ROUND);
   uint16x8_t r  = vmovl_u8(r_);
   uint16x8_t g  = vmovl_u8(g_);
   uint16x8_t b  = vmovl_u8(b_);
   uint32x4_t lo = vmlal_n_u16(round, vget_low_u16(r),  PIXCONV_YUV_YR);
   uint32x4_t hi = vmlal_n_u16(round, vget_high_u16(r), PIXCONV_YUV_YR);
   lo            = vmlal_n_u16(lo, vget_low_u16(g),  PIXCONV_YUV_YG);
   hi            = vmlal_n_u16(hi, vget_high_u16(g), PIXCONV_YUV_YG);
   lo            = vmlal_n_u16(lo, vget_low_u16(b),  PIXCONV_YUV_YB);
   hi            = vmlal_n_u16(hi, vget_high_u16(b), PIXCONV_YUV_YB);
   return vmovn_u16(vcombine_u16(vshrn_n_u32(lo, 15), vshrn_n_u32(hi, 15)));
}

/* Of the sums of four pixels */
static uint8x8_t pixconv_yuv_chroma(const int16x8_t *rgb,
      int kr, int kg, int kb)
{
   const int32x4_t round = vdupq_n_s32(PIXCONV_YUV_CROUND * PIXCONV_YUV_ROUND);
   int32x4_t lo = vmlal_n_s16(round, vget_low_s16(rgb[0]),  (int16_t)kr);
   int32x4_t hi = vmlal_n_s16(round, vget_high_s16(rgb[0]), (int16_t)kr);
   lo           = vmlal_n_s16(lo, vget_low_s16(rgb[1]),  (int16_t)kg);
   hi           = vmlal_n_s16(hi, vget_high_s16(rgb[1]), (int16_t)kg);
   lo           = vmlal_n_s16(lo, vget_low_s16(rgb[2]),  (int16_t)kb);
   hi           = vmlal_n_s16(hi, vget_high_s16(rgb[2]), (int16_t)kb);
   return vqshrun_n_s16(vcombine_s16(vshrn_n_s32(lo, 16),
            vshrn_n_s32(hi, 16)), 1);
}

static int pixconv_yuv420_rows(uint8_t *y0, uint8_t *y1,
      uint8_t *u, uint8_t *v, const uint32_t *in0, const uint32_t *in1,
      int width, int swap_rb)
{
   int w;
   /* Which byte of a pixel in memory holds which channel */
#ifdef MSB_FIRST
   const int ri = swap_rb ? 3 : 1;
   const int gi = 2;
#else
   const int ri = swap_rb ? 0 : 2;
   const int gi = 1;
#endif
   const int bi = ri ^ 2;

   for (w = 0; w + 16 <= width; w += 16)
   {
      uint8x8x2_t uv;
      int16x8_t sum[3];
      int c;
      uint8x16x4_t p = vld4q_u8((const uint8_t*)(in0 + w));
      uint8x16x4_t q = vld4q_u8((const uint8_t*)(in1 + w));
      vst1q_u8(y0 + w, vcombine_u8(
               pixconv_yuv_luma(vget_low_u8(p.val[ri]),
                  vget_low_u8(p.val[gi]), vget_low_u8(p.val[bi])),
               pixconv_yuv_luma(vget_high_u8(p.val[ri]),
                  vget_high_u8(p.val[gi]), vget_high_u8(p.val[bi]))));
      vst1q_u8(y1 + w, vcombine_u8(
               pixconv_yuv_luma(vget_low_u8(q.val[ri]),
                  vget_low_u8(q.val[gi]), vget_low_u8(q.val[bi])),
               pixconv_yuv_luma(vget_high_u8(q.val[ri]),
                  vget_high_u8(q.val[gi]), vget_high_u8(q.val[bi]))));
      for (c = 0; c < 3; c++)
      {
         int i  = c == 0 ? ri : c == 1 ? gi : bi;
         sum[c] = vreinterpretq_s16_u16(
               vpadalq_u8(vpaddlq_u8(p.val[i]), q.val[i]));
      }
      uv.val[0] = pixconv_yuv_chroma(sum, PIXCONV_YUV_UR, PIXCONV_YUV_UG, PIXCONV_YUV_C);
      uv.val[1] = pixconv_yuv_chroma(sum, PIXCONV_YUV_C, PIXCONV_YUV_VG, PIXCONV_YUV_VB);
      if (!v)
         vst2_u8(u + w, uv);
      else
      {
         vst1_u8(u + w / 2, uv.val[0]);
         vst1_u8(v + w / 2, uv.val[1]);
      }
   }
   return w;
}
#endif

static void pixconv_yuv420_rows_c(uint8_t *y0, uint8_t *y1,
      uint8_t *u, uint8_t *v, const uint32_t *in0, const uint32_t *in1,
      int w, int width, int swap_rb)
{
   int step = v ? 1 : 2;
   int rs   = swap_rb ? 0 : 16;
   int bs   = 16 - rs;
   if (!v)
      v     = u + 1;
   u       += (w / 2) * step;
   v       += (w / 2) * step;
   for (; w < width; w += 2, u += step, v += step)
   {
      int i;
      int r = 0, g = 0, b = 0;
      for (i = 0; i < 4; i++)
      {
         /* The last column of an odd width stands for its neighbour */
         int x      = (w + (i & 1) < width) ? w + (i & 1) : w;
         uint32_t p = (i & 2) ? in1[x] : in0[x];
         int pr     = (p >> rs) & 0xff;
         int pg     = (p >> 8)  & 0xff;
         int pb     = (p >> bs) & 0xff;
         ((i & 2) ? y1 : y0)[x] = (uint8_t)((PIXCONV_YUV_YR * pr + PIXCONV_YUV_YG * pg
                  + PIXCONV_YUV_YB * pb + PIXCONV_YUV_YROUND * PIXCONV_YUV_ROUND) >> 15);
         r         += pr;
         g         += pg;
         b         += pb;
      }
      *u = (uint8_t)((PIXCONV_YUV_UR * r + PIXCONV_YUV_UG * g + PIXCONV_YUV_C * b
               + PIXCONV_YUV_CROUND * PIXCONV_YUV_ROUND) >> 17);
      *v = (uint8_t)((PIXCONV_YUV_C * r + PIXCONV_YUV_VG * g + PIXCONV_YUV_VB * b
               + PIXCONV_YUV_CROUND * PIXCONV_YUV_ROUND) >> 17);
   }
}

/* A row for the last of an odd height is given twice */
static void pixconv_yuv420_pair(uint8_t *y0, uint8_t *y1,
      uint8_t *u, uint8_t *v, const uint32_t *in0, const uint32_t *in1,
      int width, int swap_rb)
{
   int w = 0;
#ifdef PIXCONV_HAVE_WIDE
   if (pixconv_simd_tier() > 0)
      w = pixconv_yuv420_rows_avx2(y0, y1, u, v, in0, in1, width, swap_rb);
   else
#endif
#if defined(__SSE2__) || defined(__ARM_NEON__) || defined(__ARM_NEON)
      w = pixconv_yuv420_rows(y0, y1, u, v, in0, in1, width, swap_rb);
#endif
   pixconv_yuv420_rows_c(y0, y1, u, v, in0, in1, w, width, swap_rb);
}

void conv_argb8888_yuv420(uint8_t *const *planes, const int *strides,
      const void *input, int width, int height, int in_stride, int swap_rb)
{
   int h;
   for (h = 0; h < height; h += 2)
   {
      int below          = h + 1 < height;
      const uint8_t *in  = (const uint8_t*)input + (ptrdiff_t)h * in_stride;
      uint8_t *y         = planes[0] + (ptrdiff_t)h * strides[0];
      pixconv_yuv420_pair(y, below ? y + strides[0] : y,
            planes[1] + (ptrdiff_t)(h / 2) * strides[1],
            planes[2] ? planes[2] + (ptrdiff_t)(h / 2) * strides[2] : NULL,
            (const uint32_t*)in,
            (const uint32_t*)(below ? in + in_stride : in), width, swap_rb);
   }
}

/* Keep both output rows and the inlined widening scratch under 2 KiB. */
#define PIXCONV_YUV_LINE 128

/* @count pixels of a row to 32 bits, twice each with @twice. Up to a
 * vector is written past them, never past a line. */
static void pixconv_yuv420_widen(uint32_t *out, const uint8_t *in,
      int count, int bpp, int twice)
{
   int i = 0;
   uint32_t row[PIXCONV_YUV_LINE / 2]; /* Only used for doubled pixels. */
   uint32_t *px = twice ? row : out;
   if (bpp == 2)
      conv_rgb565_argb8888(px, in, count, 1, count * 4, count * 2);
   else if (bpp == 3)
      conv_bgr24_argb8888(px, in, count, 1, count * 4, count * 3);
   else
      memcpy(px, in, (size_t)count * 4);
   if (!twice)
      return;
#if defined(__SSE2__)
   for (; i < count; i += 4)
   {
      const __m128i p = _mm_loadu_si128((const __m128i*)(px + i));
      _mm_storeu_si128((__m128i*)(out + i * 2), _mm_unpacklo_epi32(p, p));
      _mm_storeu_si128((__m128i*)(out + i * 2 + 4),
            _mm_unpackhi_epi32(p, p));
   }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON))
   for (; i < count; i += 4)
   {
      uint32x4x2_t p;
      p.val[0] = vld1q_u32(px + i);
      p.val[1] = p.val[0];
      vst2q_u32(out + i * 2, p);
   }
#else
   for (; i < count; i++)
      out[i * 2] = out[i * 2 + 1] = px[i];
#endif
}

void conv_pixels_yuv420(uint8_t *const *planes, const int *strides,
      const void *input, int width, int height, int in_stride,
      int bpp, int twice)
{
   int h;
   uint32_t line[2][PIXCONV_YUV_LINE];
   int scale = twice ? 2 : 1;
   int chunk = PIXCONV_YUV_LINE / scale;

   /* Each two rows of output are of as many of input, or of one twice */
   for (h = 0; h < height * scale; h += 2)
   {
      int x;
      int below         = h + 1 < height * scale;
      const uint8_t *in = (const uint8_t*)input
         + (ptrdiff_t)(h / scale) * in_stride;
      uint8_t *y        = planes[0] + (ptrdiff_t)h * strides[0];
      uint8_t *u        = planes[1] + (ptrdiff_t)(h / 2) * strides[1];
      uint8_t *v        = planes[2]
         ? planes[2] + (ptrdiff_t)(h / 2) * strides[2] : NULL;

      for (x = 0; x < width; x += chunk)
      {
         int count  = width - x < chunk ? width - x : chunk;
         int at     = x * scale;
         int second = below && !twice;
         pixconv_yuv420_widen(line[0], in + x * bpp, count, bpp, twice);
         if (second)
            pixconv_yuv420_widen(line[1], in + in_stride + x * bpp, count,
                  bpp, 0);
         pixconv_yuv420_pair(y + at, below ? y + strides[0] + at : y + at,
               v ? u + at / 2 : u + at, v ? v + at / 2 : NULL,
               line[0], second ? line[1] : line[0], count * scale, 0);
      }
   }
}

/* In 256ths of a step between two levels, none of them 0 or 256 */
static const uint8_t pixconv_bayer[8][8] = {
   {   2, 130,  34, 162,  10, 138,  42, 170 },
   { 194,  66, 226,  98, 202,  74, 234, 106 },
   {  50, 178,  18, 146,  58, 186,  26, 154 },
   { 242, 114, 210,  82, 250, 122, 218,  90 },
   {  14, 142,  46, 174,   6, 134,  38, 166 },
   { 206,  78, 238, 110, 198,  70, 230, 102 },
   {  62, 190,  30, 158,  54, 182,  22, 150 },
   { 254, 126, 222,  94, 246, 118, 214,  86 }
};

/* A row that starts at a multiple of 8 across. 255 is taken as 256, so
 * that full is a whole number of steps. */
static void pixconv_rgb332_row(uint8_t *out, const uint32_t *in, int width,
      const uint8_t *dither)
{
   int w = 0;
#if defined(__SSE2__)
   const __m128i t    = _mm_unpacklo_epi8(
         _mm_loadl_epi64((const __m128i*)dither), _mm_setzero_si128());
   const __m128i mask = _mm_set1_epi32(0xff);
   const __m128i mul7 = _mm_set1_epi16(7);
   const __m128i mul3 = _mm_set1_epi16(3);
   for (; w + 8 <= width; w += 8)
   {
      const __m128i p0 = _mm_loadu_si128((const __m128i*)(in + w));
      const __m128i p1 = _mm_loadu_si128((const __m128i*)(in + w + 4));
      __m128i r = _mm_packs_epi32(
            _mm_and_si128(_mm_srli_epi32(p0, 16), mask),
            _mm_and_si128(_mm_srli_epi32(p1, 16), mask));
      __m128i g = _mm_packs_epi32(
            _mm_and_si128(_mm_srli_epi32(p0, 8), mask),
            _mm_and_si128(_mm_srli_epi32(p1, 8), mask));
      __m128i b = _mm_packs_epi32(_mm_and_si128(p0, mask),
            _mm_and_si128(p1, mask));
      r = _mm_add_epi16(r, _mm_srli_epi16(r, 7));
      g = _mm_add_epi16(g, _mm_srli_epi16(g, 7));
      b = _mm_add_epi16(b, _mm_srli_epi16(b, 7));
      r = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(r, mul7), t), 8);
      g = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(g, mul7), t), 8);
      b = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(b, mul3), t), 8);
      r = _mm_or_si128(_mm_slli_epi16(r, 5),
            _mm_or_si128(_mm_slli_epi16(g, 2), b));
      _mm_storel_epi64((__m128i*)(out + w), _mm_packus_epi16(r, r));
   }
#elif (defined(__ARM_NEON__) || defined(__ARM_NEON)) && !defined(MSB_FIRST)
   const uint16x8_t t = vmovl_u8(vld1_u8(dither));
   for (; w + 8 <= width; w += 8)
   {
      const uint8x8x4_t p = vld4_u8((const uint8_t*)(in + w));
      const uint16x8_t b  = vaddw_u8(vmovl_u8(p.val[0]), vshr_n_u8(p.val[0], 7));
      const uint16x8_t g  = vaddw_u8(vmovl_u8(p.val[1]), vshr_n_u8(p.val[1], 7));
      const uint16x8_t r  = vaddw_u8(vmovl_u8(p.val[2]), vshr_n_u8(p.val[2], 7));
      const uint8x8_t r3  = vshrn_n_u16(vmlaq_n_u16(t, r, 7), 8);
      const uint8x8_t g3  = vshrn_n_u16(vmlaq_n_u16(t, g, 7), 8);
      const uint8x8_t b2  = vshrn_n_u16(vmlaq_n_u16(t, b, 3), 8);
      vst1_u8(out + w, vorr_u8(vshl_n_u8(r3, 5),
               vorr_u8(vshl_n_u8(g3, 2), b2)));
   }
#endif
   for (; w < width; w++)
   {
      unsigned d = dither[w & 7];
      unsigned r = (in[w] >> 16) & 0xff;
      unsigned g = (in[w] >>  8) & 0xff;
      unsigned b =  in[w]        & 0xff;
      r          = ((r + (r >> 7)) * 7 + d) >> 8;
      g          = ((g + (g >> 7)) * 7 + d) >> 8;
      b          = ((b + (b >> 7)) * 3 + d) >> 8;
      out[w]     = (uint8_t)((r << 5) | (g << 2) | b);
   }
}

void conv_pixels_rgb332(void *output, const void *input,
      int width, int height, int out_stride, int in_stride,
      int bpp, int twice)
{
   int h, x;
   uint32_t line[PIXCONV_YUV_LINE];
   int scale = twice ? 2 : 1;
   int chunk = PIXCONV_YUV_LINE / scale;

   for (h = 0; h < height; h++)
   {
      const uint8_t *in = (const uint8_t*)input + (ptrdiff_t)h * in_stride;
      int row           = h * scale;
      uint8_t *out      = (uint8_t*)output + (ptrdiff_t)row * out_stride;
      for (x = 0; x < width; x += chunk)
      {
         int count = width - x < chunk ? width - x : chunk;
         pixconv_yuv420_widen(line, in + x * bpp, count, bpp, twice);
         pixconv_rgb332_row(out + x * scale, line, count * scale,
               pixconv_bayer[row & 7]);
         if (twice)
            pixconv_rgb332_row(out + out_stride + x * scale, line,
                  count * scale, pixconv_bayer[(row + 1) & 7]);
      }
   }
}

void conv_copy(void *output_, const void *input_,
      int width, int height,
      int out_stride, int in_stride)
{
   int h;
   int copy_len         = abs(out_stride);
   const uint8_t *input = (const uint8_t*)input_;
   uint8_t *output      = (uint8_t*)output_;

   if (abs(in_stride) < copy_len)
      copy_len          = abs(in_stride);

   for (h = 0; h < height;
         h++, output += out_stride, input += in_stride)
      memcpy(output, input, copy_len);
}
