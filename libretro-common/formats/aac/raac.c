/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (raac.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 * LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* MPEG-4 AAC-LC decoder (ISO/IEC 14496-3 clause 4). See raac.h for
 * the supported scope. The decode path per access unit: parse the
 * raw_data_block's channel elements (ics_info, section data, scale
 * factors, pulse, TNS, spectral Huffman data), undo channel tools
 * (M/S, intensity, PNS), inverse-quantise (x^(4/3) times the scale
 * factor gain), apply TNS synthesis filtering, and run the inverse
 * MDCT filterbank (via an FFT) with KBD/sine windowing and 50 percent
 * overlap-add. Spec-defined constant tables (Huffman codebooks,
 * scalefactor band offsets, TNS band limits) are transcribed from
 * ISO/IEC 14496-3; windows, twiddles and TNS coefficient maps are
 * computed at open from their defining formulas.
 *
 * What it implements: AAC-LC (audio object type 2) raw access units,
 * channel configurations 1 through 7 and configuration 0 with an
 * ASC or initial ADTS PCE (up to eight output channels, interleaved in element
 * transmission order or WAVE order), HE-AAC SBR and parametric
 * stereo, ADTS header parsing, multi-block header CRC verification and
 * syntax-selective payload CRC computation for protected ADTS decoding,
 * SBR extension CRC validation,
 * single-stream LOAS/LATM framing (versions 0/1, up to 64 subframes)
 * with configuration CRC validation,
 * explicit as well as indexed sampling
 * frequencies, M/S and intensity stereo, PNS, TNS, coupling channel
 * elements (dependently and independently switched, up to four
 * concurrent tags), in-stream PCE and DSE elements (skipped), and
 * both the s16 and f32 output paths from a shared float synthesis
 * pipeline.
 *
 * What it does not implement: other object types (Main, SSR, LTP -
 * refused at open) or downmixing. LATM refuses version A, multiple or
 * asynchronous programs/layers, frameLengthType other than 0, and audio
 * configuration changes. Raw LATM without LOAS sync framing is not a
 * standalone input format here.
 * Standalone ADTS and LOAS playback lives in formats/audio_transfer.c,
 * alongside MP4/Matroska playback. AAC-LC encoding lives in raac_encode.c. */

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include <retro_inline.h>
#include <stddef.h>
#include <formats/raac.h>

/* Keep decode and upsampling stack frames separate under sanitizers. */
#if defined(__clang__) || (defined(__GNUC__) && \
      (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3)))
#define RAAC_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define RAAC_NOINLINE __declspec(noinline)
#else
#define RAAC_NOINLINE
#endif

/* Four-float vectors for the FFT: SSE2 or NEON where the target has
 * them, chosen at compile time, plain C otherwise or with
 * RAAC_NO_SIMD. */
#if defined(RAAC_NO_SIMD)
#define RAAC_V_SCALAR 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
typedef __m128 raac_v;
#define RAAC_LD(p)      _mm_loadu_ps(p)
#define RAAC_ST(p, v)   _mm_storeu_ps((p), (v))
#define RAAC_ADD(a, b)  _mm_add_ps((a), (b))
#define RAAC_SUB(a, b)  _mm_sub_ps((a), (b))
#define RAAC_MUL(a, b)  _mm_mul_ps((a), (b))
#define RAAC_SET1(x)    _mm_set1_ps(x)
#define RAAC_REV(v)     _mm_shuffle_ps((v), (v), _MM_SHUFFLE(0, 1, 2, 3))
#define RAAC_ZIPLO(a, b) _mm_unpacklo_ps((a), (b))
#define RAAC_ZIPHI(a, b) _mm_unpackhi_ps((a), (b))
#define RAAC_EVEN(a, b) _mm_shuffle_ps((a), (b), _MM_SHUFFLE(2, 0, 2, 0))
#define RAAC_ODD(a, b)  _mm_shuffle_ps((a), (b), _MM_SHUFFLE(3, 1, 3, 1))
/* Eight samples to s16 as the scalar path does it: anything outside
 * +-1e9 (and NaN) to zero, +-0.5 by sign, clamped, truncated */
static INLINE void raac_v_st_s16x8(int16_t *dst, raac_v a, raac_v b)
{
   const __m128 big = _mm_set1_ps(1e9f), nbig = _mm_set1_ps(-1e9f);
   const __m128 half = _mm_set1_ps(0.5f), sgn = _mm_set1_ps(-0.0f);
   const __m128 lo = _mm_set1_ps(-32768.0f), hi = _mm_set1_ps(32767.0f);
   a = _mm_and_ps(a, _mm_and_ps(_mm_cmplt_ps(a, big), _mm_cmpgt_ps(a, nbig)));
   b = _mm_and_ps(b, _mm_and_ps(_mm_cmplt_ps(b, big), _mm_cmpgt_ps(b, nbig)));
   a = _mm_add_ps(a, _mm_or_ps(half, _mm_and_ps(a, sgn)));
   b = _mm_add_ps(b, _mm_or_ps(half, _mm_and_ps(b, sgn)));
   a = _mm_min_ps(_mm_max_ps(a, lo), hi);
   b = _mm_min_ps(_mm_max_ps(b, lo), hi);
   _mm_storeu_si128((__m128i*)dst,
         _mm_packs_epi32(_mm_cvttps_epi32(a), _mm_cvttps_epi32(b)));
}
#define RAAC_HAVE_S16 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
typedef float32x4_t raac_v;
#define RAAC_LD(p)      vld1q_f32(p)
#define RAAC_ST(p, v)   vst1q_f32((p), (v))
#define RAAC_ADD(a, b)  vaddq_f32((a), (b))
#define RAAC_SUB(a, b)  vsubq_f32((a), (b))
#define RAAC_MUL(a, b)  vmulq_f32((a), (b))
#define RAAC_SET1(x)    vdupq_n_f32(x)
static INLINE raac_v raac_v_rev(raac_v v)
{
   v = vrev64q_f32(v);
   return vcombine_f32(vget_high_f32(v), vget_low_f32(v));
}
static INLINE raac_v raac_v_ziplo(raac_v a, raac_v b)
{
   float32x4x2_t z = vzipq_f32(a, b);
   return z.val[0];
}
static INLINE raac_v raac_v_ziphi(raac_v a, raac_v b)
{
   float32x4x2_t z = vzipq_f32(a, b);
   return z.val[1];
}
#define RAAC_REV(v)      raac_v_rev(v)
#define RAAC_ZIPLO(a, b) raac_v_ziplo((a), (b))
#define RAAC_ZIPHI(a, b) raac_v_ziphi((a), (b))
static INLINE raac_v raac_v_even(raac_v a, raac_v b)
{
   float32x4x2_t z = vuzpq_f32(a, b);
   return z.val[0];
}
static INLINE raac_v raac_v_odd(raac_v a, raac_v b)
{
   float32x4x2_t z = vuzpq_f32(a, b);
   return z.val[1];
}
#define RAAC_EVEN(a, b) raac_v_even((a), (b))
#define RAAC_ODD(a, b)  raac_v_odd((a), (b))
static INLINE int32x4_t raac_v_s32(raac_v a)
{
   uint32x4_t ok   = vandq_u32(vcltq_f32(a, vdupq_n_f32(1e9f)),
         vcgtq_f32(a, vdupq_n_f32(-1e9f)));
   uint32x4_t neg  = vcltq_f32(a, vdupq_n_f32(0.0f));
   a = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a), ok));
   a = vaddq_f32(a, vbslq_f32(neg, vdupq_n_f32(-0.5f), vdupq_n_f32(0.5f)));
   a = vminq_f32(vmaxq_f32(a, vdupq_n_f32(-32768.0f)), vdupq_n_f32(32767.0f));
   return vcvtq_s32_f32(a);
}
static INLINE void raac_v_st_s16x8(int16_t *dst, raac_v a, raac_v b)
{
   vst1q_s16(dst, vcombine_s16(vmovn_s32(raac_v_s32(a)),
            vmovn_s32(raac_v_s32(b))));
}
#define RAAC_HAVE_S16 1
#else
#define RAAC_V_SCALAR 1
#endif
#ifdef RAAC_V_SCALAR
typedef struct { float f[4]; } raac_v;
static INLINE raac_v raac_v_ld(const float *p)
{ raac_v v; v.f[0] = p[0]; v.f[1] = p[1]; v.f[2] = p[2]; v.f[3] = p[3]; return v; }
static INLINE void raac_v_st(float *p, raac_v v)
{ p[0] = v.f[0]; p[1] = v.f[1]; p[2] = v.f[2]; p[3] = v.f[3]; }
static INLINE raac_v raac_v_add(raac_v a, raac_v b)
{ a.f[0] += b.f[0]; a.f[1] += b.f[1]; a.f[2] += b.f[2]; a.f[3] += b.f[3]; return a; }
static INLINE raac_v raac_v_sub(raac_v a, raac_v b)
{ a.f[0] -= b.f[0]; a.f[1] -= b.f[1]; a.f[2] -= b.f[2]; a.f[3] -= b.f[3]; return a; }
static INLINE raac_v raac_v_mul(raac_v a, raac_v b)
{ a.f[0] *= b.f[0]; a.f[1] *= b.f[1]; a.f[2] *= b.f[2]; a.f[3] *= b.f[3]; return a; }
#define RAAC_LD(p)      raac_v_ld(p)
#define RAAC_ST(p, v)   raac_v_st((p), (v))
#define RAAC_ADD(a, b)  raac_v_add((a), (b))
#define RAAC_SUB(a, b)  raac_v_sub((a), (b))
#define RAAC_MUL(a, b)  raac_v_mul((a), (b))
static INLINE raac_v raac_v_set4(float a, float b, float c, float e)
{ raac_v v; v.f[0] = a; v.f[1] = b; v.f[2] = c; v.f[3] = e; return v; }
#define RAAC_SET1(x)     raac_v_set4((x), (x), (x), (x))
#define RAAC_REV(v)      raac_v_set4((v).f[3], (v).f[2], (v).f[1], (v).f[0])
#define RAAC_ZIPLO(a, b) raac_v_set4((a).f[0], (b).f[0], (a).f[1], (b).f[1])
#define RAAC_ZIPHI(a, b) raac_v_set4((a).f[2], (b).f[2], (a).f[3], (b).f[3])
#define RAAC_EVEN(a, b) raac_v_set4((a).f[0], (a).f[2], (b).f[0], (b).f[2])
#define RAAC_ODD(a, b)  raac_v_set4((a).f[1], (a).f[3], (b).f[1], (b).f[3])
#endif
#ifdef RAAC_SBR_TRACE
#include <stdio.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RAAC_FRAME     1024
#define RAAC_MAX_CH    8

/* WAVE speaker positions, in the order WAVEFORMATEXTENSIBLE lists its
 * channel mask bits */
#define RAAC_WAVE_FL   0
#define RAAC_WAVE_FR   1
#define RAAC_WAVE_FC   2
#define RAAC_WAVE_LFE  3
#define RAAC_WAVE_BL   4
#define RAAC_WAVE_BR   5
#define RAAC_WAVE_FLC  6
#define RAAC_WAVE_FRC  7
#define RAAC_WAVE_BC   8
#define RAAC_WAVE_SL   9
#define RAAC_WAVE_SR   10
#define RAAC_MAX_SFB   51
#define RAAC_MAX_WIN   8
#define RAAC_MAX_CCE   4   /* concurrently active coupling tags      */
#define RAAC_CCE_TARG  8   /* num_coupled_elements is 3 bits, plus 1 */
#define RAAC_CCE_GAIN  16  /* gain lists: 8 CPE targets, two apiece  */

/* quantised spectrum values live in -8191..8191 (13 bit + escape) */
#define RAAC_ESC_BOOK  11

/* section codebook meanings */
#define RAAC_CB_ZERO       0
#define RAAC_CB_INTENSITY2 14
#define RAAC_CB_INTENSITY  15
#define RAAC_CB_NOISE      13

#include "raac_tables.h"

static const uint16_t raac_swb_offset_128_16[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 60,
   72, 88, 108, 128
};
static const uint16_t raac_swb_offset_128_24[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 64,
   76, 92, 108, 128
};
static const uint16_t raac_swb_offset_128_48[15] = {
   0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80,
   96, 112, 128
};
static const uint16_t raac_swb_offset_128_96[13] = {
   0, 4, 8, 12, 16, 20, 24, 32, 40, 48, 64, 92, 128
};
/* ===== 960-sample frame band tables (14496-3 tables 4.140+) =====
 * The 48 kHz long table also serves 32 kHz and the 96 kHz short table
 * also serves 64 kHz: the layouts coincide, as in the reference
 * tables, so the duplicates are folded. */
static const uint16_t raac_swb_offset_960_96[41] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72,
   80, 88, 96, 108, 120, 132, 144, 156, 172, 188, 212, 240, 276, 320,
   384, 448, 512, 576, 640, 704, 768, 832, 896, 960
};
static const uint16_t raac_swb_offset_960_64[47] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72,
   80, 88, 100, 112, 124, 140, 156, 172, 192, 216, 240, 268, 304,
   344, 384, 424, 464, 504, 544, 584, 624, 664, 704, 744, 784, 824,
   864, 904, 944, 960
};
static const uint16_t raac_swb_offset_960_48[50] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 88,
   96, 108, 120, 132, 144, 160, 176, 196, 216, 240, 264, 292, 320,
   352, 384, 416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736,
   768, 800, 832, 864, 896, 928, 960
};
static const uint16_t raac_swb_offset_960_24[47] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 52, 60, 68, 76, 84,
   92, 100, 108, 116, 124, 136, 148, 160, 172, 188, 204, 220, 240,
   260, 284, 308, 336, 364, 396, 432, 468, 508, 552, 600, 652, 704,
   768, 832, 896, 960
};
static const uint16_t raac_swb_offset_960_16[43] = {
   0, 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 100, 112, 124, 136,
   148, 160, 172, 184, 196, 212, 228, 244, 260, 280, 300, 320, 344,
   368, 396, 424, 456, 492, 532, 572, 616, 664, 716, 772, 832, 896,
   960
};
static const uint16_t raac_swb_offset_960_8[41] = {
   0, 12, 24, 36, 48, 60, 72, 84, 96, 108, 120, 132, 144, 156, 172,
   188, 204, 220, 236, 252, 268, 288, 308, 328, 348, 372, 396, 420,
   448, 476, 508, 544, 580, 620, 664, 712, 764, 820, 880, 944, 960
};
static const uint16_t *const raac_swb_offset_960[13] = {
   raac_swb_offset_960_96, raac_swb_offset_960_96, raac_swb_offset_960_64,
   raac_swb_offset_960_48, raac_swb_offset_960_48, raac_swb_offset_960_48,
   raac_swb_offset_960_24, raac_swb_offset_960_24, raac_swb_offset_960_16,
   raac_swb_offset_960_16, raac_swb_offset_960_16, raac_swb_offset_960_8,
   raac_swb_offset_960_8
};
static const uint16_t raac_swb_offset_120_96[13] = {
   0, 4, 8, 12, 16, 20, 24, 32, 40, 48, 64, 92, 120
};
static const uint16_t raac_swb_offset_120_48[15] = {
   0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 120
};
static const uint16_t raac_swb_offset_120_24[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 64, 76, 92, 108, 120
};
static const uint16_t raac_swb_offset_120_16[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 60, 72, 88, 108, 120
};
static const uint16_t raac_swb_offset_120_8[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 60, 72, 88, 108, 120
};
static const uint16_t *const raac_swb_offset_120[13] = {
   raac_swb_offset_120_96, raac_swb_offset_120_96, raac_swb_offset_120_96,
   raac_swb_offset_120_48, raac_swb_offset_120_48, raac_swb_offset_120_48,
   raac_swb_offset_120_24, raac_swb_offset_120_24, raac_swb_offset_120_16,
   raac_swb_offset_120_16, raac_swb_offset_120_16, raac_swb_offset_120_8,
   raac_swb_offset_120_8
};
static const uint8_t raac_num_swb_960[13] = {
   40, 40, 46, 49, 49, 49, 46, 46, 42, 42, 42, 40, 40
};
static const uint8_t raac_num_swb_120[13] = {
   12, 12, 12, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15
};

static const uint16_t raac_swb_offset_128_8[16] = {
   0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 60, 72, 88, 108, 128
};
static const uint16_t *const raac_swb_offset_128[13] = {
   raac_swb_offset_128_96, raac_swb_offset_128_96, raac_swb_offset_128_96,
   raac_swb_offset_128_48, raac_swb_offset_128_48, raac_swb_offset_128_48,
   raac_swb_offset_128_24, raac_swb_offset_128_24, raac_swb_offset_128_16,
   raac_swb_offset_128_16, raac_swb_offset_128_16, raac_swb_offset_128_8,
   raac_swb_offset_128_8
};
static const uint8_t raac_num_swb_128[13] = {
   12, 12, 12, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15
};
/* TNS band limits: the 1024/128 tables also serve 960-sample frames,
 * matching the dominant deployed decoder rather than the separate
 * (near-identical) 960 columns of the reference tables. */
static const uint8_t raac_tns_max_bands_1024[13] = {
   31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39
};
static const uint8_t raac_tns_max_bands_128[13] = {
   9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14
};


/* ===== bit reader (MSB first) ===== */

typedef struct
{
   const uint8_t *buf;
   size_t         size;
   size_t         pos;      /* relative bit position */
   size_t         offset;   /* physical starting bit in borrowed buf */
   size_t         bits;     /* exact logical length */
   int            err;      /* ran off the end */
} raac_bits;

static void raac_bits_init(raac_bits *b, const uint8_t *buf, size_t size)
{
   b->buf  = buf;
   b->size = size;
   b->pos  = 0;
   b->offset = 0;
   b->bits = size * 8;
   b->err  = 0;
}

/* Up to 32 bits from the read position, MSB first, zeroes past the end */
static INLINE uint32_t raac_peek32(const raac_bits *b)
{
   size_t   at = b->offset + b->pos;
   size_t   byte = at >> 3;
   unsigned sh   = (unsigned)(at & 7);
   if (byte + 8 <= b->size)
   {
      /* eight bytes big-endian: compilers make it one load and a swap */
      const uint8_t *q = b->buf + byte;
      uint64_t v = ((uint64_t)q[0] << 56) | ((uint64_t)q[1] << 48)
         | ((uint64_t)q[2] << 40) | ((uint64_t)q[3] << 32)
         | ((uint64_t)q[4] << 24) | ((uint64_t)q[5] << 16)
         | ((uint64_t)q[6] << 8)  |  (uint64_t)q[7];
      return (uint32_t)((v << sh) >> 32);
   }
   else
   {
      uint64_t v = 0;
      unsigned k;
      for (k = 0; k < 5; k++)
         v = (v << 8) | (byte + k < b->size ? b->buf[byte + k] : 0u);
      return (uint32_t)(v >> (8 - sh));
   }
}

/* 64 bits from bit pos on, MSB first, zeroes past the end; at least 57
 * of them are from the stream while it lasts */
static INLINE uint64_t raac_peek64(const raac_bits *b, size_t pos)
{
   size_t   at = b->offset + pos;
   size_t   byte = at >> 3;
   uint64_t v;
   if (byte + 8 <= b->size)
   {
      const uint8_t *q = b->buf + byte;
      v = ((uint64_t)q[0] << 56) | ((uint64_t)q[1] << 48)
        | ((uint64_t)q[2] << 40) | ((uint64_t)q[3] << 32)
        | ((uint64_t)q[4] << 24) | ((uint64_t)q[5] << 16)
        | ((uint64_t)q[6] << 8)  |  (uint64_t)q[7];
   }
   else
   {
      unsigned k;
      v = 0;
      for (k = 0; k < 8; k++)
         v = (v << 8) | (byte + k < b->size ? b->buf[byte + k] : 0u);
   }
   return v << (at & 7);
}

static INLINE uint32_t raac_getbits(raac_bits *b, int n)
{
   uint32_t v;
   if (n <= 0)
      return 0;
   if (b->pos + (size_t)n > b->bits)
   {
      /* as far as the data goes, then the error */
      b->pos = b->bits;
      b->err = 1;
      return 0;
   }
   v       = raac_peek32(b) >> (32 - n);
   b->pos += (size_t)n;
   return v;
}

/* ===== Huffman decoding =====
 *
 * Two-level lookup: the next RAAC_HUFF_ROOT bits index a root table
 * whose entry is either the symbol and its length, or, for the few
 * prefixes that start longer codes, a subtable indexed by the bits
 * after them. Entries: a symbol as (symbol << 8) | length; a subtable
 * as RAAC_HUFF_SUB | (offset << 5) | bits; 0 for a code that does not
 * exist. Built once at open. */

#define RAAC_HUFF_ROOT     9
#define RAAC_HUFF_SUB      0x80000000u
/* Nine-bit roots plus subtables for spectral books 1..11 and the
 * scalefactor book. Pack them consecutively in the zeroed decoder. */
#define RAAC_HUFF_CAP (536 + 512 + 670 + 542 + 564 + 524 + 542 + 516 + 696 + 584 + 658 + 1554)

typedef struct
{
   uint32_t *lut;
} raac_huff;

/* What a spectral codebook's symbol stands for, unpacked at build time
 * so the decode loop reads it straight from the table: quadruple books
 * (1..4) four 4-bit two's complement values from bit 12 down and the
 * count of nonzero ones at bit 16; pair books (5..11) two 6-bit values
 * at bits 6 and 0 and the count at bit 12. cb 0 (scalefactors) keeps
 * the symbol. */
static uint32_t raac_huff_payload(int cb, int i)
{
   int      q[4], j, n, nz = 0;
   uint32_t p = 0;
   if (cb == 0)
      return (uint32_t)i;
   if (cb <= 4)
   {
      int off = cb <= 2 ? 1 : 0;
      q[0] = i / 27 % 3 - off;
      q[1] = i / 9  % 3 - off;
      q[2] = i / 3  % 3 - off;
      q[3] = i      % 3 - off;
      n    = 4;
   }
   else if (cb <= 6)
   {
      q[0] = i / 9 - 4;
      q[1] = i % 9 - 4;
      n    = 2;
   }
   else
   {
      int lav = (cb <= 8) ? 8 : (cb <= 10 ? 13 : 17);
      q[0] = i / lav;
      q[1] = i % lav;
      n    = 2;
   }
   for (j = 0; j < n; j++)
      if (q[j])
         nz++;
   if (n == 4)
   {
      for (j = 0; j < 4; j++)
         p |= ((uint32_t)q[j] & 15u) << (12 - 4 * j);
      return p | ((uint32_t)nz << 16);
   }
   return (((uint32_t)q[0] & 63u) << 6) | ((uint32_t)q[1] & 63u)
      | ((uint32_t)nz << 12);
}

/* code[] as 16- or 32-bit codes, one of the two given; cb as for
 * raac_huff_payload. Return entries used, or -1 if they do not fit. */
static int raac_huff_build(raac_huff *h, uint32_t *lut, size_t cap,
      const uint16_t *code16, const uint32_t *code32,
      const uint8_t *bits, int n, int cb)
{
   size_t   used = (size_t)1 << RAAC_HUFF_ROOT;
   uint8_t  sub[1 << RAAC_HUFF_ROOT];
   int      i;
   if (used > cap)
      return -1;
   h->lut = lut;
   memset(sub, 0, sizeof(sub));
   /* the subtable each long-code prefix needs: its longest code */
   for (i = 0; i < n; i++)
      if (bits[i] > RAAC_HUFF_ROOT)
      {
         uint32_t c   = code16 ? code16[i] : code32[i];
         unsigned pre = (unsigned)(c >> (bits[i] - RAAC_HUFF_ROOT));
         unsigned sb  = bits[i] - RAAC_HUFF_ROOT;
         if (sb > sub[pre])
            sub[pre] = sb;
      }
   for (i = 0; i < (1 << RAAC_HUFF_ROOT); i++)
      if (sub[i])
      {
         if (used + ((size_t)1 << sub[i]) > cap)
            return -1;
         lut[i] = RAAC_HUFF_SUB | ((uint32_t)used << 5) | sub[i];
         used  += (size_t)1 << sub[i];
      }
   for (i = 0; i < n; i++)
   {
      uint32_t c = code16 ? code16[i] : code32[i];
      uint32_t e = (raac_huff_payload(cb, i) << 8) | bits[i];
      uint32_t k, fill;
      if (bits[i] <= RAAC_HUFF_ROOT)
      {
         uint32_t pre = c << (RAAC_HUFF_ROOT - bits[i]);
         fill = 1u << (RAAC_HUFF_ROOT - bits[i]);
         for (k = 0; k < fill; k++)
            lut[pre + k] = e;
      }
      else
      {
         uint32_t root = lut[c >> (bits[i] - RAAC_HUFF_ROOT)];
         uint32_t sb   = root & 31;
         uint32_t off  = (root >> 5) & 0x3FFFFFF;
         uint32_t rest = bits[i] - RAAC_HUFF_ROOT;
         uint32_t low  = c & ((1u << rest) - 1);
         fill = 1u << (sb - rest);
         for (k = 0; k < fill; k++)
            lut[off + (low << (sb - rest)) + k] = e;
      }
   }
   return (int)used;
}

static INLINE int raac_huff_decode(raac_bits *b, const raac_huff *h)
{
   uint32_t peek = raac_peek32(b);
   uint32_t e    = h->lut[peek >> (32 - RAAC_HUFF_ROOT)];
   uint32_t len;
   if (e & RAAC_HUFF_SUB)
      e = h->lut[((e >> 5) & 0x3FFFFFF)
         + ((peek << RAAC_HUFF_ROOT) >> (32 - (e & 31)))];
   len = e & 0xFF;
   if (!len || b->pos + len > b->bits)
   {
      b->err = 1;
      return -1;
   }
   b->pos += len;
   return (int)(e >> 8);
}

#define raac_huff_decode_sf(b, h) raac_huff_decode((b), (h))

/* The entry for the code at the top of the 64-bit cc */
#define RAAC_HUFF_LOOKUP(e, h, cc) do { \
   (e) = (h)->lut[(cc) >> (64 - RAAC_HUFF_ROOT)]; \
   if ((e) & RAAC_HUFF_SUB) \
      (e) = (h)->lut[(((e) >> 5) & 0x3FFFFFF) \
         + (uint32_t)(((cc) << RAAC_HUFF_ROOT) >> (64 - ((e) & 31)))]; \
} while (0)

#define RAAC_SEXT4(v) ((int)(((unsigned)(v) & 15u) ^ 8u) - 8)
#define RAAC_SEXT6(v) ((int)(((unsigned)(v) & 63u) ^ 32u) - 32)

/* ===== per-channel and decoder state ===== */

typedef struct
{
   /* ics_info */
   int      window_sequence;      /* 0 long,1 start,2 eight-short,3 stop */
   int      window_shape;         /* 0 sine, 1 KBD                       */
   int      max_sfb;
   int      num_windows;          /* 1 or 8                              */
   int      num_window_groups;
   int      group_len[RAAC_MAX_WIN];
   /* per (group, sfb) */
   uint8_t  band_cb[RAAC_MAX_WIN][RAAC_MAX_SFB];
   int      sf[RAAC_MAX_WIN][RAAC_MAX_SFB];    /* scalefactor / IS pos /
                                                * noise energy          */
   /* tns */
   int      tns_present;
   int      tns_n_filt[RAAC_MAX_WIN];
   int      tns_length[RAAC_MAX_WIN][3];
   int      tns_order[RAAC_MAX_WIN][3];
   int      tns_direction[RAAC_MAX_WIN][3];
   float    tns_coef[RAAC_MAX_WIN][3][20];
   /* spectra */
   float    coef[RAAC_FRAME];
   float    overlap[RAAC_FRAME];               /* second half of the
                                                * previous frame        */
   int      prev_window_shape;
} raac_ch;

/* one coupling channel, bound to an element instance tag. The
 * spectral state persists across frames so time-domain (independently
 * switched) coupling keeps filterbank overlap continuity. */
typedef struct
{
   int      in_use;                    /* slot bound to a tag         */
   int      tag;
   int      present;                   /* parsed in the current frame */
   int      point;                     /* 0 before target TNS,
                                        * 1 between TNS and IMDCT,
                                        * 3 after IMDCT, time domain  */
   int      ntarg;
   uint8_t  targ_is_cpe[RAAC_CCE_TARG];
   uint8_t  targ_tag[RAAC_CCE_TARG];
   uint8_t  targ_sel[RAAC_CCE_TARG];   /* SCE fixed 2; CPE 0..3       */
   float    gain[RAAC_CCE_GAIN][RAAC_MAX_WIN * RAAC_MAX_SFB];
   raac_ch  ch;                        /* the coupling channel        */
   float    time[RAAC_FRAME];          /* CC synthesis for time-
                                        * domain coupling             */
} raac_cce;

/* one decoded channel element of the current access unit, for
 * resolving coupling targets (type, tag) to output channels */
typedef struct
{
   uint8_t  kind;                      /* 0 SCE, 1 CPE, 3 LFE         */
   uint8_t  tag;
   uint8_t  ch;                        /* first claimed channel       */
} raac_elem;

/* the SBR noise phase table (14496-3 table 4.A.88) */
static const float raac_sbr_noise[512][2] = {
   {-0.99948153278296f, -0.59483417516607f},
   {0.97113454393991f, -0.67528515225647f},
   {0.14130051758487f, -0.95090983575689f},
   {-0.47005496701697f, -0.37340549728647f},
   {0.80705063769351f, 0.29653668284408f},
   {-0.38981478896926f, 0.89572605717087f},
   {-0.01053049862020f, -0.66959058036166f},
   {-0.91266367957293f, -0.11522938140034f},
   {0.54840422910309f, 0.75221367176302f},
   {0.40009252867955f, -0.98929400334421f},
   {-0.99867974711855f, -0.88147068645358f},
   {-0.95531076805040f, 0.90908757154593f},
   {-0.45725933317144f, -0.56716323646760f},
   {-0.72929675029275f, -0.98008272727324f},
   {0.75622801399036f, 0.20950329995549f},
   {0.07069442601050f, -0.78247898470706f},
   {0.74496252926055f, -0.91169004445807f},
   {-0.96440182703856f, -0.94739918296622f},
   {0.30424629369539f, -0.49438267012479f},
   {0.66565033746925f, 0.64652935542491f},
   {0.91697008020594f, 0.17514097332009f},
   {-0.70774918760427f, 0.52548653416543f},
   {-0.70051415345560f, -0.45340028808763f},
   {-0.99496513054797f, -0.90071908066973f},
   {0.98164490790123f, -0.77463155528697f},
   {-0.54671580548181f, -0.02570928536004f},
   {-0.01689629065389f, 0.00287506445732f},
   {-0.86110349531986f, 0.42548583726477f},
   {-0.98892980586032f, -0.87881132267556f},
   {0.51756627678691f, 0.66926784710139f},
   {-0.99635026409640f, -0.58107730574765f},
   {-0.99969370862163f, 0.98369989360250f},
   {0.55266258627194f, 0.59449057465591f},
   {0.34581177741673f, 0.94879421061866f},
   {0.62664209577999f, -0.74402970906471f},
   {-0.77149701404973f, -0.33883658042801f},
   {-0.91592244254432f, 0.03687901376713f},
   {-0.76285492357887f, -0.91371867919124f},
   {0.79788337195331f, -0.93180971199849f},
   {0.54473080610200f, -0.11919206037186f},
   {-0.85639281671058f, 0.42429854760451f},
   {-0.92882402971423f, 0.27871809078609f},
   {-0.11708371046774f, -0.99800843444966f},
   {0.21356749817493f, -0.90716295627033f},
   {-0.76191692573909f, 0.99768118356265f},
   {0.98111043100884f, -0.95854459734407f},
   {-0.85913269895572f, 0.95766566168880f},
   {-0.93307242253692f, 0.49431757696466f},
   {0.30485754879632f, -0.70540034357529f},
   {0.85289650925190f, 0.46766131791044f},
   {0.91328082618125f, -0.99839597361769f},
   {-0.05890199924154f, 0.70741827819497f},
   {0.28398686150148f, 0.34633555702188f},
   {0.95258164539612f, -0.54893416026939f},
   {-0.78566324168507f, -0.75568541079691f},
   {-0.95789495447877f, -0.20423194696966f},
   {0.82411158711197f, 0.96654618432562f},
   {-0.65185446735885f, -0.88734990773289f},
   {-0.93643603134666f, 0.99870790442385f},
   {0.91427159529618f, -0.98290505544444f},
   {-0.70395684036886f, 0.58796798221039f},
   {0.00563771969365f, 0.61768196727244f},
   {0.89065051931895f, 0.52783352697585f},
   {-0.68683707712762f, 0.80806944710339f},
   {0.72165342518718f, -0.69259857349564f},
   {-0.62928247730667f, 0.13627037407335f},
   {0.29938434065514f, -0.46051329682246f},
   {-0.91781958879280f, -0.74012716684186f},
   {0.99298717043688f, 0.40816610075661f},
   {0.82368298622748f, -0.74036047190173f},
   {-0.98512833386833f, -0.99972330709594f},
   {-0.95915368242257f, -0.99237800466040f},
   {-0.21411126572790f, -0.93424819052545f},
   {-0.68821476106884f, -0.26892306315457f},
   {0.91851997982317f, 0.09358228901785f},
   {-0.96062769559127f, 0.36099095133739f},
   {0.51646184922287f, -0.71373332873917f},
   {0.61130721139669f, 0.46950141175917f},
   {0.47336129371299f, -0.27333178296162f},
   {0.90998308703519f, 0.96715662938132f},
   {0.44844799194357f, 0.99211574628306f},
   {0.66614891079092f, 0.96590176169121f},
   {0.74922239129237f, -0.89879858826087f},
   {-0.99571588506485f, 0.52785521494349f},
   {0.97401082477563f, -0.16855870075190f},
   {0.72683747733879f, -0.48060774432251f},
   {0.95432193457128f, 0.68849603408441f},
   {-0.72962208425191f, -0.76608443420917f},
   {-0.85359479233537f, 0.88738125901579f},
   {-0.81412430338535f, -0.97480768049637f},
   {-0.87930772356786f, 0.74748307690436f},
   {-0.71573331064977f, -0.98570608178923f},
   {0.83524300028228f, 0.83702537075163f},
   {-0.48086065601423f, -0.98848504923531f},
   {0.97139128574778f, 0.80093621198236f},
   {0.51992825347895f, 0.80247631400510f},
   {-0.00848591195325f, -0.76670128000486f},
   {-0.70294374303036f, 0.55359910445577f},
   {-0.95894428168140f, -0.43265504344783f},
   {0.97079252950321f, 0.09325857238682f},
   {-0.92404293670797f, 0.85507704027855f},
   {-0.69506469500450f, 0.98633412625459f},
   {0.26559203620024f, 0.73314307966524f},
   {0.28038443336943f, 0.14537913654427f},
   {-0.74138124825523f, 0.99310339807762f},
   {-0.01752795995444f, -0.82616635284178f},
   {-0.55126773094930f, -0.98898543862153f},
   {0.97960898850996f, -0.94021446752851f},
   {-0.99196309146936f, 0.67019017358456f},
   {-0.67684928085260f, 0.12631491649378f},
   {0.09140039465500f, -0.20537731453108f},
   {-0.71658965751996f, -0.97788200391224f},
   {0.81014640078925f, 0.53722648362443f},
   {0.40616991671205f, -0.26469008598449f},
   {-0.67680188682972f, 0.94502052337695f},
   {0.86849774348749f, -0.18333598647899f},
   {-0.99500381284851f, -0.02634122068550f},
   {0.84329189340667f, 0.10406957462213f},
   {-0.09215968531446f, 0.69540012101253f},
   {0.99956173327206f, -0.12358542001404f},
   {-0.79732779473535f, -0.91582524736159f},
   {0.96349973642406f, 0.96640458041000f},
   {-0.79942778496547f, 0.64323902822857f},
   {-0.11566039853896f, 0.28587846253726f},
   {-0.39922954514662f, 0.94129601616966f},
   {0.99089197565987f, -0.92062625581587f},
   {0.28631285179909f, -0.91035047143603f},
   {-0.83302725605608f, -0.67330410892084f},
   {0.95404443402072f, 0.49162765398743f},
   {-0.06449863579434f, 0.03250560813135f},
   {-0.99575054486311f, 0.42389784469507f},
   {-0.65501142790847f, 0.82546114655624f},
   {-0.81254441908887f, -0.51627234660629f},
   {-0.99646369485481f, 0.84490533520752f},
   {0.00287840603348f, 0.64768261158166f},
   {0.70176989408455f, -0.20453028573322f},
   {0.96361882270190f, 0.40706967140989f},
   {-0.68883758192426f, 0.91338958840772f},
   {-0.34875585502238f, 0.71472290693300f},
   {0.91980081243087f, 0.66507455644919f},
   {-0.99009048343881f, 0.85868021604848f},
   {0.68865791458395f, 0.55660316809678f},
   {-0.99484402129368f, -0.20052559254934f},
   {0.94214511408023f, -0.99696425367461f},
   {-0.67414626793544f, 0.49548221180078f},
   {-0.47339353684664f, -0.85904328834047f},
   {0.14323651387360f, -0.94145598222488f},
   {-0.29268293575672f, 0.05759224927952f},
   {0.43793861458754f, -0.78904969892724f},
   {-0.36345126374441f, 0.64874435357162f},
   {-0.08750604656825f, 0.97686944362527f},
   {-0.96495267812511f, -0.53960305946511f},
   {0.55526940659947f, 0.78891523734774f},
   {0.73538215752630f, 0.96452072373404f},
   {-0.30889773919437f, -0.80664389776860f},
   {0.03574995626194f, -0.97325616900959f},
   {0.98720684660488f, 0.48409133691962f},
   {-0.81689296271203f, -0.90827703628298f},
   {0.67866860118215f, 0.81284503870856f},
   {-0.15808569732583f, 0.85279555024382f},
   {0.80723395114371f, -0.24717418514605f},
   {0.47788757329038f, -0.46333147839295f},
   {0.96367554763201f, 0.38486749303242f},
   {-0.99143875716818f, -0.24945277239809f},
   {0.83081876925833f, -0.94780851414763f},
   {-0.58753191905341f, 0.01290772389163f},
   {0.95538108220960f, -0.85557052096538f},
   {-0.96490920476211f, -0.64020970923102f},
   {-0.97327101028521f, 0.12378128133110f},
   {0.91400366022124f, 0.57972471346930f},
   {-0.99925837363824f, 0.71084847864067f},
   {-0.86875903507313f, -0.20291699203564f},
   {-0.26240034795124f, -0.68264554369108f},
   {-0.24664412953388f, -0.87642273115183f},
   {0.02416275806869f, 0.27192914288905f},
   {0.82068619590515f, -0.85087787994476f},
   {0.88547373760759f, -0.89636802901469f},
   {-0.18173078152226f, -0.26152145156800f},
   {0.09355476558534f, 0.54845123045604f},
   {-0.54668414224090f, 0.95980774020221f},
   {0.37050990604091f, -0.59910140383171f},
   {-0.70373594262891f, 0.91227665827081f},
   {-0.34600785879594f, -0.99441426144200f},
   {-0.68774481731008f, -0.30238837956299f},
   {-0.26843291251234f, 0.83115668004362f},
   {0.49072334613242f, -0.45359708737775f},
   {0.38975993093975f, 0.95515358099121f},
   {-0.97757125224150f, 0.05305894580606f},
   {-0.17325552859616f, -0.92770672250494f},
   {0.99948035025744f, 0.58285545563426f},
   {-0.64946246527458f, 0.68645507104960f},
   {-0.12016920576437f, -0.57147322153312f},
   {-0.58947456517751f, -0.34847132454388f},
   {-0.41815140454465f, 0.16276422358861f},
   {0.99885650204884f, 0.11136095490444f},
   {-0.56649614128386f, -0.90494866361587f},
   {0.94138021032330f, 0.35281916733018f},
   {-0.75725076534641f, 0.53650549640587f},
   {0.20541973692630f, -0.94435144369918f},
   {0.99980371023351f, 0.79835913565599f},
   {0.29078277605775f, 0.35393777921520f},
   {-0.62858772103030f, 0.38765693387102f},
   {0.43440904467688f, -0.98546330463232f},
   {-0.98298583762390f, 0.21021524625209f},
   {0.19513029146934f, -0.94239832251867f},
   {-0.95476662400101f, 0.98364554179143f},
   {0.93379635304810f, -0.70881994583682f},
   {-0.85235410573336f, -0.08342347966410f},
   {-0.86425093011245f, -0.45795025029466f},
   {0.38879779059045f, 0.97274429344593f},
   {0.92045124735495f, -0.62433652524220f},
   {0.89162532251878f, 0.54950955570563f},
   {-0.36834336949252f, 0.96458298020975f},
   {0.93891760988045f, -0.89968353740388f},
   {0.99267657565094f, -0.03757034316958f},
   {-0.94063471614176f, 0.41332338538963f},
   {0.99740224117019f, -0.16830494996370f},
   {-0.35899413170555f, -0.46633226649613f},
   {0.05237237274947f, -0.25640361602661f},
   {0.36703583957424f, -0.38653265641875f},
   {0.91653180367913f, -0.30587628726597f},
   {0.69000803499316f, 0.90952171386132f},
   {-0.38658751133527f, 0.99501571208985f},
   {-0.29250814029851f, 0.37444994344615f},
   {-0.60182204677608f, 0.86779651036123f},
   {-0.97418588163217f, 0.96468523666475f},
   {0.88461574003963f, 0.57508405276414f},
   {0.05198933055162f, 0.21269661669964f},
   {-0.53499621979720f, 0.97241553731237f},
   {-0.49429560226497f, 0.98183865291903f},
   {-0.98935142339139f, -0.40249159006933f},
   {-0.98081380091130f, -0.72856895534041f},
   {-0.27338148835532f, 0.99950922447209f},
   {0.06310802338302f, -0.54539587529618f},
   {-0.20461677199539f, -0.14209977628489f},
   {0.66223843141647f, 0.72528579940326f},
   {-0.84764345483665f, 0.02372316801261f},
   {-0.89039863483811f, 0.88866581484602f},
   {0.95903308477986f, 0.76744927173873f},
   {0.73504123909879f, -0.03747203173192f},
   {-0.31744434966056f, -0.36834111883652f},
   {-0.34110827591623f, 0.40211222807691f},
   {0.47803883714199f, -0.39423219786288f},
   {0.98299195879514f, 0.01989791390047f},
   {-0.30963073129751f, -0.18076720599336f},
   {0.99992588229018f, -0.26281872094289f},
   {-0.93149731080767f, -0.98313162570490f},
   {0.99923472302773f, -0.80142993767554f},
   {-0.26024169633417f, -0.75999759855752f},
   {-0.35712514743563f, 0.19298963768574f},
   {-0.99899084509530f, 0.74645156992493f},
   {0.86557171579452f, 0.55593866696299f},
   {0.33408042438752f, 0.86185953874709f},
   {0.99010736374716f, 0.04602397576623f},
   {-0.66694269691195f, -0.91643611810148f},
   {0.64016792079480f, 0.15649530836856f},
   {0.99570534804836f, 0.45844586038111f},
   {-0.63431466947340f, 0.21079116459234f},
   {-0.07706847005931f, -0.89581437101329f},
   {0.98590090577724f, 0.88241721133981f},
   {0.80099335254678f, -0.36851896710853f},
   {0.78368131392666f, 0.45506999802597f},
   {0.08707806671691f, 0.80938994918745f},
   {-0.86811883080712f, 0.39347308654705f},
   {-0.39466529740375f, -0.66809432114456f},
   {0.97875325649683f, -0.72467840967746f},
   {-0.95038560288864f, 0.89563219587625f},
   {0.17005239424212f, 0.54683053962658f},
   {-0.76910792026848f, -0.96226617549298f},
   {0.99743281016846f, 0.42697157037567f},
   {0.95437383549973f, 0.97002324109952f},
   {0.99578905365569f, -0.54106826257356f},
   {0.28058259829990f, -0.85361420634036f},
   {0.85256524470573f, -0.64567607735589f},
   {-0.50608540105128f, -0.65846015480300f},
   {-0.97210735183243f, -0.23095213067791f},
   {0.95424048234441f, -0.99240147091219f},
   {-0.96926570524023f, 0.73775654896574f},
   {0.30872163214726f, 0.41514960556126f},
   {-0.24523839572639f, 0.63206633394807f},
   {-0.33813265086024f, -0.38661779441897f},
   {-0.05826828420146f, -0.06940774188029f},
   {-0.22898461455054f, 0.97054853316316f},
   {-0.18509915019881f, 0.47565762892084f},
   {-0.10488238045009f, -0.87769947402394f},
   {-0.71886586182037f, 0.78030982480538f},
   {0.99793873738654f, 0.90041310491497f},
   {0.57563307626120f, -0.91034337352097f},
   {0.28909646383717f, 0.96307783970534f},
   {0.42188998312520f, 0.48148651230437f},
   {0.93335049681047f, -0.43537023883588f},
   {-0.97087374418267f, 0.86636445711364f},
   {0.36722871286923f, 0.65291654172961f},
   {-0.81093025665696f, 0.08778370229363f},
   {-0.26240603062237f, -0.92774095379098f},
   {0.83996497984604f, 0.55839849139647f},
   {-0.99909615720225f, -0.96024605713970f},
   {0.74649464155061f, 0.12144893606462f},
   {-0.74774595569805f, -0.26898062008959f},
   {0.95781667469567f, -0.79047927052628f},
   {0.95472308713099f, -0.08588776019550f},
   {0.48708332746299f, 0.99999041579432f},
   {0.46332038247497f, 0.10964126185063f},
   {-0.76497004940162f, 0.89210929242238f},
   {0.57397389364339f, 0.35289703373760f},
   {0.75374316974495f, 0.96705214651335f},
   {-0.59174397685714f, -0.89405370422752f},
   {0.75087906691890f, -0.29612672982396f},
   {-0.98607857336230f, 0.25034911730023f},
   {-0.40761056640505f, -0.90045573444695f},
   {0.66929266740477f, 0.98629493401748f},
   {-0.97463695257310f, -0.00190223301301f},
   {0.90145509409859f, 0.99781390365446f},
   {-0.87259289048043f, 0.99233587353666f},
   {-0.91529461447692f, -0.15698707534206f},
   {-0.03305738840705f, -0.37205262859764f},
   {0.07223051368337f, -0.88805001733626f},
   {0.99498012188353f, 0.97094358113387f},
   {-0.74904939500519f, 0.99985483641521f},
   {0.04585228574211f, 0.99812337444082f},
   {-0.89054954257993f, -0.31791913188064f},
   {-0.83782144651251f, 0.97637632547466f},
   {0.33454804933804f, -0.86231516800408f},
   {-0.99707579362824f, 0.93237990079441f},
   {-0.22827527843994f, 0.18874759397997f},
   {0.67248046289143f, -0.03646211390569f},
   {-0.05146538187944f, -0.92599700120679f},
   {0.99947295749905f, 0.93625229707912f},
   {0.66951124390363f, 0.98905825623893f},
   {-0.99602956559179f, -0.44654715757688f},
   {0.82104905483590f, 0.99540741724928f},
   {0.99186510988782f, 0.72023001312947f},
   {-0.65284592392918f, 0.52186723253637f},
   {0.93885443798188f, -0.74895312615259f},
   {0.96735248738388f, 0.90891816978629f},
   {-0.22225968841114f, 0.57124029781228f},
   {-0.44132783753414f, -0.92688840659280f},
   {-0.85694974219574f, 0.88844532719844f},
   {0.91783042091762f, -0.46356892383970f},
   {0.72556974415690f, -0.99899555770747f},
   {-0.99711581834508f, 0.58211560180426f},
   {0.77638976371966f, 0.94321834873819f},
   {0.07717324253925f, 0.58638399856595f},
   {-0.56049829194163f, 0.82522301569036f},
   {0.98398893639988f, 0.39467440420569f},
   {0.47546946844938f, 0.68613044836811f},
   {0.65675089314631f, 0.18331637134880f},
   {0.03273375457980f, -0.74933109564108f},
   {-0.38684144784738f, 0.51337349030406f},
   {-0.97346267944545f, -0.96549364384098f},
   {-0.53282156061942f, -0.91423265091354f},
   {0.99817310731176f, 0.61133572482148f},
   {-0.50254500772635f, -0.88829338134294f},
   {0.01995873238855f, 0.85223515096765f},
   {0.99930381973804f, 0.94578896296649f},
   {0.82907767600783f, -0.06323442598128f},
   {-0.58660709669728f, 0.96840773806582f},
   {-0.17573736667267f, -0.48166920859485f},
   {0.83434292401346f, -0.13023450646997f},
   {0.05946491307025f, 0.20511047074866f},
   {0.81505484574602f, -0.94685947861369f},
   {-0.44976380954860f, 0.40894572671545f},
   {-0.89746474625671f, 0.99846578838537f},
   {0.39677256130792f, -0.74854668609359f},
   {-0.07588948563079f, 0.74096214084170f},
   {0.76343198951445f, 0.41746629422634f},
   {-0.74490104699626f, 0.94725911744610f},
   {0.64880119792759f, 0.41336660830571f},
   {0.62319537462542f, -0.93098313552599f},
   {0.42215817594807f, -0.07712787385208f},
   {0.02704554141885f, -0.05417518053666f},
   {0.80001773566818f, 0.91542195141039f},
   {-0.79351832348816f, -0.36208897989136f},
   {0.63872359151636f, 0.08128252493444f},
   {0.52890520960295f, 0.60048872455592f},
   {0.74238552914587f, 0.04491915291044f},
   {0.99096131449250f, -0.19451182854402f},
   {-0.80412329643109f, -0.88513818199457f},
   {-0.64612616129736f, 0.72198674804544f},
   {0.11657770663191f, -0.83662833815041f},
   {-0.95053182488101f, -0.96939905138082f},
   {-0.62228872928622f, 0.82767262846661f},
   {0.03004475787316f, -0.99738896333384f},
   {-0.97987214341034f, 0.36526129686425f},
   {-0.99986980746200f, -0.36021610299715f},
   {0.89110648599879f, -0.97894250343044f},
   {0.10407960510582f, 0.77357793811619f},
   {0.95964737821728f, -0.35435818285502f},
   {0.50843233159162f, 0.96107691266205f},
   {0.17006334670615f, -0.76854025314829f},
   {0.25872675063360f, 0.99893303933816f},
   {-0.01115998681937f, 0.98496019742444f},
   {-0.79598702973261f, 0.97138411318894f},
   {-0.99264708948101f, -0.99542822402536f},
   {-0.99829663752818f, 0.01877138824311f},
   {-0.70801016548184f, 0.33680685948117f},
   {-0.70467057786826f, 0.93272777501857f},
   {0.99846021905254f, -0.98725746254433f},
   {-0.63364968534650f, -0.16473594423746f},
   {-0.16258217500792f, -0.95939125400802f},
   {-0.43645594360633f, -0.94805030113284f},
   {-0.99848471702976f, 0.96245166923809f},
   {-0.16796458968998f, -0.98987511890470f},
   {-0.87979225745213f, -0.71725725041680f},
   {0.44183099021786f, -0.93568974498761f},
   {0.93310180125532f, -0.99913308068246f},
   {-0.93941931782002f, -0.56409379640356f},
   {-0.88590003188677f, 0.47624600491382f},
   {0.99971463703691f, -0.83889954253462f},
   {-0.75376385639978f, 0.00814643438625f},
   {0.93887685615875f, -0.11284528204636f},
   {0.85126435782309f, 0.52349251543547f},
   {0.39701421446381f, 0.81779634174316f},
   {-0.37024464187437f, -0.87071656222959f},
   {-0.36024828242896f, 0.34655735648287f},
   {-0.93388812549209f, -0.84476541096429f},
   {-0.65298804552119f, -0.18439575450921f},
   {0.11960319006843f, 0.99899346780168f},
   {0.94292565553160f, 0.83163906518293f},
   {0.75081145286948f, -0.35533223142265f},
   {0.56721979748394f, -0.24076836414499f},
   {0.46857766746029f, -0.30140233457198f},
   {0.97312313923635f, -0.99548191630031f},
   {-0.38299976567017f, 0.98516909715427f},
   {0.41025800019463f, 0.02116736935734f},
   {0.09638062008048f, 0.04411984381457f},
   {-0.85283249275397f, 0.91475563922421f},
   {0.88866808958124f, -0.99735267083226f},
   {-0.48202429536989f, -0.96805608884164f},
   {0.27572582416567f, 0.58634753335832f},
   {-0.65889129659168f, 0.58835634138583f},
   {0.98838086953732f, 0.99994349600236f},
   {-0.20651349620689f, 0.54593044066355f},
   {-0.62126416356920f, -0.59893681700392f},
   {0.20320105410437f, -0.86879180355289f},
   {-0.97790548600584f, 0.96290806999242f},
   {0.11112534735126f, 0.21484763313301f},
   {-0.41368337314182f, 0.28216837680365f},
   {0.24133038992960f, 0.51294362630238f},
   {-0.66393410674885f, -0.08249679629081f},
   {-0.53697829178752f, -0.97649903936228f},
   {-0.97224737889348f, 0.22081333579837f},
   {0.87392477144549f, -0.12796173740361f},
   {0.19050361015753f, 0.01602615387195f},
   {-0.46353441212724f, -0.95249041539006f},
   {-0.07064096339021f, -0.94479803205886f},
   {-0.92444085484466f, -0.10457590187436f},
   {-0.83822593578728f, -0.01695043208885f},
   {0.75214681811150f, -0.99955681042665f},
   {-0.42102998829339f, 0.99720941999394f},
   {-0.72094786237696f, -0.35008961934255f},
   {0.78843311019251f, 0.52851398958271f},
   {0.97394027897442f, -0.26695944086561f},
   {0.99206463477946f, -0.57010120849429f},
   {0.76789609461795f, -0.76519356730966f},
   {-0.82002421836409f, -0.73530179553767f},
   {0.81924990025724f, 0.99698425250579f},
   {-0.26719850873357f, 0.68903369776193f},
   {-0.43311260380975f, 0.85321815947490f},
   {0.99194979673836f, 0.91876249766422f},
   {-0.80692001248487f, -0.32627540663214f},
   {0.43080003649976f, -0.21919095636638f},
   {0.67709491937357f, -0.95478075822906f},
   {0.56151770568316f, -0.70693811747778f},
   {0.10831862810749f, -0.08628837174592f},
   {0.91229417540436f, -0.65987351408410f},
   {-0.48972893932274f, 0.56289246362686f},
   {-0.89033658689697f, -0.71656563987082f},
   {0.65269447475094f, 0.65916004833932f},
   {0.67439478141121f, -0.81684380846796f},
   {-0.47770832416973f, -0.16789556203025f},
   {-0.99715979260878f, -0.93565784007648f},
   {-0.90889593602546f, 0.62034397054380f},
   {-0.06618622548177f, -0.23812217221359f},
   {0.99430266919728f, 0.18812555317553f},
   {0.97686402381843f, -0.28664534366620f},
   {0.94813650221268f, -0.97506640027128f},
   {-0.95434497492853f, -0.79607978501983f},
   {-0.49104783137150f, 0.32895214359663f},
   {0.99881175120751f, 0.88993983831354f},
   {0.50449166760303f, -0.85995072408434f},
   {0.47162891065108f, -0.18680204049569f},
   {-0.62081581361840f, 0.75000676218956f},
   {-0.43867015250812f, 0.99998069244322f},
   {0.98630563232075f, -0.53578899600662f},
   {-0.61510362277374f, -0.89515019899997f},
   {-0.03841517601843f, -0.69888815681179f},
   {-0.30102157304644f, -0.07667808922205f},
   {0.41881284182683f, 0.02188098922282f},
   {-0.86135454941237f, 0.98947480909359f},
   {0.67226861393788f, -0.13494389011014f},
   {-0.70737398842068f, -0.76547349325992f},
   {0.94044946687963f, 0.09026201157416f},
   {-0.82386352534327f, 0.08924768823676f},
   {-0.32070666698656f, 0.50143421908753f},
   {0.57593163224487f, -0.98966422921509f},
   {-0.36326018419965f, 0.07440243123228f},
   {0.99979044674350f, -0.14130287347405f},
   {-0.92366023326932f, -0.97979298068180f},
   {-0.44607178518598f, -0.54233252016394f},
   {0.44226800932956f, 0.71326756742752f},
   {0.03671907158312f, 0.63606389366675f},
   {0.52175424682195f, -0.85396826735705f},
   {-0.94701139690956f, -0.01826348194255f},
   {-0.98759606946049f, 0.82288714303073f},
   {0.87434794743625f, 0.89399495655433f},
   {-0.93412041758744f, 0.41374052024363f},
   {0.96063943315511f, 0.93116709541280f},
   {0.97534253457837f, 0.86150930812689f},
   {0.99642466504163f, 0.70190043427512f},
   {-0.94705089665984f, -0.29580042814306f},
   {0.91599807087376f, -0.98147830385781f}
};

/* ===== SBR QMF bank ===== */
/* the 640-tap QMF prototype filter (14496-3 table 4.A.87) in its
 * even-symmetric extension with the spec's two sign-flipped taps
 * (indices 384 and 512) applied, as the explicit filterbank
 * formulation requires; the 32-band analysis of the core signal
 * uses every other tap */
static const float raac_qmf_window[640] = {
   0.0000000000f, -0.0005525286f, -0.0005617692f, -0.0004947518f,
   -0.0004875227f, -0.0004893791f, -0.0005040714f, -0.0005226564f,
   -0.0005466565f, -0.0005677802f, -0.0005870930f, -0.0006132747f,
   -0.0006312493f, -0.0006540333f, -0.0006777690f, -0.0006941614f,
   -0.0007157736f, -0.0007255043f, -0.0007440941f, -0.0007490598f,
   -0.0007681371f, -0.0007724848f, -0.0007834332f, -0.0007779869f,
   -0.0007803664f, -0.0007801449f, -0.0007757977f, -0.0007630793f,
   -0.0007530001f, -0.0007319357f, -0.0007215391f, -0.0006917937f,
   -0.0006650415f, -0.0006341594f, -0.0005946118f, -0.0005564576f,
   -0.0005145572f, -0.0004606325f, -0.0004095121f, -0.0003501175f,
   -0.0002896981f, -0.0002098337f, -0.0001446380f, -0.0000617334f,
   0.0000134949f, 0.0001094383f, 0.0002043017f, 0.0002949531f, 0.0004026540f,
   0.0005107388f, 0.0006239376f, 0.0007458025f, 0.0008608443f, 0.0009885988f,
   0.0011250155f, 0.0012577884f, 0.0013902494f, 0.0015443219f, 0.0016868083f,
   0.0018348265f, 0.0019841140f, 0.0021461583f, 0.0023017254f, 0.0024625616f,
   0.0026201758f, 0.0027870464f, 0.0029469447f, 0.0031125420f, 0.0032739613f,
   0.0034418874f, 0.0036008268f, 0.0037603922f, 0.0039207432f, 0.0040819753f,
   0.0042264269f, 0.0043730719f, 0.0045209852f, 0.0046606460f, 0.0047932560f,
   0.0049137603f, 0.0050393022f, 0.0051407353f, 0.0052461166f, 0.0053471681f,
   0.0054196775f, 0.0054876040f, 0.0055475714f, 0.0055938023f, 0.0056220643f,
   0.0056455196f, 0.0056389199f, 0.0056266114f, 0.0055917128f, 0.0055404363f,
   0.0054753783f, 0.0053838975f, 0.0052715758f, 0.0051382275f, 0.0049839687f,
   0.0048109469f, 0.0046039530f, 0.0043801861f, 0.0041251642f, 0.0038456408f,
   0.0035401246f, 0.0032091885f, 0.0028446757f, 0.0024508540f, 0.0020274176f,
   0.0015784682f, 0.0010902329f, 0.0005832264f, 0.0000276045f,
   -0.0005464280f, -0.0011568135f, -0.0018039472f, -0.0024826723f,
   -0.0031933778f, -0.0039401124f, -0.0047222596f, -0.0055337211f,
   -0.0063792293f, -0.0072615816f, -0.0081798233f, -0.0091325329f,
   -0.0101150215f, -0.0111315548f, -0.0121849995f, 0.0132718220f,
   0.0143904666f, 0.0155405553f, 0.0167324712f, 0.0179433381f, 0.0191872431f,
   0.0204531793f, 0.0217467550f, 0.0230680169f, 0.0244160992f, 0.0257875847f,
   0.0271859429f, 0.0286072173f, 0.0300502657f, 0.0315017608f, 0.0329754081f,
   0.0344620948f, 0.0359697560f, 0.0374812850f, 0.0390053679f, 0.0405349170f,
   0.0420649094f, 0.0436097542f, 0.0451488405f, 0.0466843027f, 0.0482165720f,
   0.0497385755f, 0.0512556155f, 0.0527630746f, 0.0542452768f, 0.0557173648f,
   0.0571616450f, 0.0585915683f, 0.0599837480f, 0.0613455171f, 0.0626857808f,
   0.0639715898f, 0.0652247106f, 0.0664367512f, 0.0676075985f, 0.0687043828f,
   0.0697630244f, 0.0707628710f, 0.0717002673f, 0.0725682583f, 0.0733620255f,
   0.0741003642f, 0.0747452558f, 0.0753137336f, 0.0758008358f, 0.0761992479f,
   0.0764992170f, 0.0767093490f, 0.0768173975f, 0.0768230011f, 0.0767204924f,
   0.0765050718f, 0.0761748321f, 0.0757305756f, 0.0751576255f, 0.0744664394f,
   0.0736406005f, 0.0726774642f, 0.0715826364f, 0.0703533073f, 0.0689664013f,
   0.0674525021f, 0.0657690668f, 0.0639444805f, 0.0619602779f, 0.0598166570f,
   0.0575152691f, 0.0550460034f, 0.0524093821f, 0.0495978676f, 0.0466303305f,
   0.0434768782f, 0.0401458278f, 0.0366418116f, 0.0329583930f, 0.0290824006f,
   0.0250307561f, 0.0207997072f, 0.0163701258f, 0.0117623832f, 0.0069636862f,
   0.0019765601f, -0.0032086896f, -0.0085711749f, -0.0141288827f,
   -0.0198834129f, -0.0258227288f, -0.0319531274f, -0.0382776572f,
   -0.0447806821f, -0.0514804176f, -0.0583705326f, -0.0654409853f,
   -0.0726943300f, -0.0801372934f, -0.0877547536f, -0.0955533352f,
   -0.1035329531f, -0.1116826931f, -0.1200077984f, -0.1285002850f,
   -0.1371551761f, -0.1459766491f, -0.1549607071f, -0.1640958855f,
   -0.1733808172f, -0.1828172548f, -0.1923966745f, -0.2021250176f,
   -0.2119735853f, -0.2219652696f, -0.2320690870f, -0.2423016884f,
   -0.2526480309f, -0.2631053299f, -0.2736634040f, -0.2843214189f,
   -0.2950716717f, -0.3059098575f, -0.3168278913f, -0.3278113727f,
   -0.3388722693f, -0.3499914122f, 0.3611589903f, 0.3723795546f,
   0.3836350013f, 0.3949211761f, 0.4062317676f, 0.4175696896f, 0.4289119920f,
   0.4402553754f, 0.4515996535f, 0.4629308085f, 0.4742453214f, 0.4855253091f,
   0.4967708254f, 0.5079817500f, 0.5191234970f, 0.5302240895f, 0.5412553448f,
   0.5522051258f, 0.5630789140f, 0.5738524131f, 0.5845403235f, 0.5951123086f,
   0.6055783538f, 0.6159109932f, 0.6261242695f, 0.6361980107f, 0.6461269695f,
   0.6559016302f, 0.6655139880f, 0.6749663190f, 0.6842353293f, 0.6933282376f,
   0.7022388719f, 0.7109410426f, 0.7194462634f, 0.7277448900f, 0.7358211758f,
   0.7436827863f, 0.7513137456f, 0.7587080760f, 0.7658674865f, 0.7727780881f,
   0.7794287519f, 0.7858353120f, 0.7919735841f, 0.7978466413f, 0.8034485751f,
   0.8087695004f, 0.8138191270f, 0.8185776004f, 0.8230419890f, 0.8272275347f,
   0.8311038457f, 0.8346937361f, 0.8379717337f, 0.8409541392f, 0.8436238281f,
   0.8459818469f, 0.8480315777f, 0.8497805198f, 0.8511971524f, 0.8523047035f,
   0.8531020949f, 0.8535720573f, 0.8537385600f, 0.8535720573f, 0.8531020949f,
   0.8523047035f, 0.8511971524f, 0.8497805198f, 0.8480315777f, 0.8459818469f,
   0.8436238281f, 0.8409541392f, 0.8379717337f, 0.8346937361f, 0.8311038457f,
   0.8272275347f, 0.8230419890f, 0.8185776004f, 0.8138191270f, 0.8087695004f,
   0.8034485751f, 0.7978466413f, 0.7919735841f, 0.7858353120f, 0.7794287519f,
   0.7727780881f, 0.7658674865f, 0.7587080760f, 0.7513137456f, 0.7436827863f,
   0.7358211758f, 0.7277448900f, 0.7194462634f, 0.7109410426f, 0.7022388719f,
   0.6933282376f, 0.6842353293f, 0.6749663190f, 0.6655139880f, 0.6559016302f,
   0.6461269695f, 0.6361980107f, 0.6261242695f, 0.6159109932f, 0.6055783538f,
   0.5951123086f, 0.5845403235f, 0.5738524131f, 0.5630789140f, 0.5522051258f,
   0.5412553448f, 0.5302240895f, 0.5191234970f, 0.5079817500f, 0.4967708254f,
   0.4855253091f, 0.4742453214f, 0.4629308085f, 0.4515996535f, 0.4402553754f,
   0.4289119920f, 0.4175696896f, 0.4062317676f, 0.3949211761f, 0.3836350013f,
   0.3723795546f, -0.3611589903f, -0.3499914122f, -0.3388722693f,
   -0.3278113727f, -0.3168278913f, -0.3059098575f, -0.2950716717f,
   -0.2843214189f, -0.2736634040f, -0.2631053299f, -0.2526480309f,
   -0.2423016884f, -0.2320690870f, -0.2219652696f, -0.2119735853f,
   -0.2021250176f, -0.1923966745f, -0.1828172548f, -0.1733808172f,
   -0.1640958855f, -0.1549607071f, -0.1459766491f, -0.1371551761f,
   -0.1285002850f, -0.1200077984f, -0.1116826931f, -0.1035329531f,
   -0.0955533352f, -0.0877547536f, -0.0801372934f, -0.0726943300f,
   -0.0654409853f, -0.0583705326f, -0.0514804176f, -0.0447806821f,
   -0.0382776572f, -0.0319531274f, -0.0258227288f, -0.0198834129f,
   -0.0141288827f, -0.0085711749f, -0.0032086896f, 0.0019765601f,
   0.0069636862f, 0.0117623832f, 0.0163701258f, 0.0207997072f, 0.0250307561f,
   0.0290824006f, 0.0329583930f, 0.0366418116f, 0.0401458278f, 0.0434768782f,
   0.0466303305f, 0.0495978676f, 0.0524093821f, 0.0550460034f, 0.0575152691f,
   0.0598166570f, 0.0619602779f, 0.0639444805f, 0.0657690668f, 0.0674525021f,
   0.0689664013f, 0.0703533073f, 0.0715826364f, 0.0726774642f, 0.0736406005f,
   0.0744664394f, 0.0751576255f, 0.0757305756f, 0.0761748321f, 0.0765050718f,
   0.0767204924f, 0.0768230011f, 0.0768173975f, 0.0767093490f, 0.0764992170f,
   0.0761992479f, 0.0758008358f, 0.0753137336f, 0.0747452558f, 0.0741003642f,
   0.0733620255f, 0.0725682583f, 0.0717002673f, 0.0707628710f, 0.0697630244f,
   0.0687043828f, 0.0676075985f, 0.0664367512f, 0.0652247106f, 0.0639715898f,
   0.0626857808f, 0.0613455171f, 0.0599837480f, 0.0585915683f, 0.0571616450f,
   0.0557173648f, 0.0542452768f, 0.0527630746f, 0.0512556155f, 0.0497385755f,
   0.0482165720f, 0.0466843027f, 0.0451488405f, 0.0436097542f, 0.0420649094f,
   0.0405349170f, 0.0390053679f, 0.0374812850f, 0.0359697560f, 0.0344620948f,
   0.0329754081f, 0.0315017608f, 0.0300502657f, 0.0286072173f, 0.0271859429f,
   0.0257875847f, 0.0244160992f, 0.0230680169f, 0.0217467550f, 0.0204531793f,
   0.0191872431f, 0.0179433381f, 0.0167324712f, 0.0155405553f, 0.0143904666f,
   -0.0132718220f, -0.0121849995f, -0.0111315548f, -0.0101150215f,
   -0.0091325329f, -0.0081798233f, -0.0072615816f, -0.0063792293f,
   -0.0055337211f, -0.0047222596f, -0.0039401124f, -0.0031933778f,
   -0.0024826723f, -0.0018039472f, -0.0011568135f, -0.0005464280f,
   0.0000276045f, 0.0005832264f, 0.0010902329f, 0.0015784682f, 0.0020274176f,
   0.0024508540f, 0.0028446757f, 0.0032091885f, 0.0035401246f, 0.0038456408f,
   0.0041251642f, 0.0043801861f, 0.0046039530f, 0.0048109469f, 0.0049839687f,
   0.0051382275f, 0.0052715758f, 0.0053838975f, 0.0054753783f, 0.0055404363f,
   0.0055917128f, 0.0056266114f, 0.0056389199f, 0.0056455196f, 0.0056220643f,
   0.0055938023f, 0.0055475714f, 0.0054876040f, 0.0054196775f, 0.0053471681f,
   0.0052461166f, 0.0051407353f, 0.0050393022f, 0.0049137603f, 0.0047932560f,
   0.0046606460f, 0.0045209852f, 0.0043730719f, 0.0042264269f, 0.0040819753f,
   0.0039207432f, 0.0037603922f, 0.0036008268f, 0.0034418874f, 0.0032739613f,
   0.0031125420f, 0.0029469447f, 0.0027870464f, 0.0026201758f, 0.0024625616f,
   0.0023017254f, 0.0021461583f, 0.0019841140f, 0.0018348265f, 0.0016868083f,
   0.0015443219f, 0.0013902494f, 0.0012577884f, 0.0011250155f, 0.0009885988f,
   0.0008608443f, 0.0007458025f, 0.0006239376f, 0.0005107388f, 0.0004026540f,
   0.0002949531f, 0.0002043017f, 0.0001094383f, 0.0000134949f,
   -0.0000617334f, -0.0001446380f, -0.0002098337f, -0.0002896981f,
   -0.0003501175f, -0.0004095121f, -0.0004606325f, -0.0005145572f,
   -0.0005564576f, -0.0005946118f, -0.0006341594f, -0.0006650415f,
   -0.0006917937f, -0.0007215391f, -0.0007319357f, -0.0007530001f,
   -0.0007630793f, -0.0007757977f, -0.0007801449f, -0.0007803664f,
   -0.0007779869f, -0.0007834332f, -0.0007724848f, -0.0007681371f,
   -0.0007490598f, -0.0007440941f, -0.0007255043f, -0.0007157736f,
   -0.0006941614f, -0.0006777690f, -0.0006540333f, -0.0006312493f,
   -0.0006132747f, -0.0005870930f, -0.0005677802f, -0.0005466565f,
   -0.0005226564f, -0.0005040714f, -0.0004893791f, -0.0004875227f,
   -0.0004947518f, -0.0005617692f, -0.0005525286f
};

#define RAAC_MAX_SBR 4  /* concurrently tracked SBR-bearing elements */

/* per-channel SBR frame data: envelope grid, delta flags, inverse
 * filtering modes and the quantized envelope/noise scalefactors,
 * with row 0 carrying the previous frame's trailing values */
typedef struct
{
   unsigned bs_num_env;
   unsigned bs_num_noise;
   uint8_t  bs_freq_res[7];
   uint8_t  bs_frame_class;
   uint8_t  bs_amp_res;
   uint8_t  bs_df_env[5];
   uint8_t  bs_df_noise[2];
   uint8_t  bs_invf_mode[2][5];
   uint8_t  bs_add_harmonic_flag;
   uint8_t  bs_add_harmonic[48];
   int      t_env[8];
   int      t_env_num_env_old;
   int      t_q[3];
   int      e_a[2];
   int      env_facs_q[6][48];
   int      noise_facs_q[3][5];
   float    bw[5];            /* chirp factors, smoothed per frame */
   uint8_t  s_indexmapped[8][48];
   int      f_indexnoise;
   int      f_indexsine;
} raac_sbr_ch;

/* per-output-channel QMF bank state, allocated only when the doubled
 * output rate is active: analysis history over the core signal, the
 * synthesis overlap ring, and this channel's upsampled frame */
#define RAAC_QMF_RING 32    /* slots between history moves */
typedef struct
{
   /* the analysis window and the synthesis overlap slide through
    * longer buffers and move back once every RAAC_QMF_RING slots */
   float x[320 + 32 * (RAAC_QMF_RING - 1)];
   float v[1280 + 128 * (RAAC_QMF_RING - 1)];
   int   xring, vring;        /* slots since the last move           */
   float history[8][32][2];  /* final eight analysis slots (band, re/im) */
   float Y[38][64][2];        /* adjusted high band, including six tail slots */
   /* Four smoothing taps following any trailing border at 32..38. */
   float g_temp[10][48];
   float q_temp[10][48];
   float out[2 * RAAC_FRAME];
} raac_qmf_ch;

#define RAAC_PS_MAX_SSB   91
typedef float raac_ps_hybrid[RAAC_PS_MAX_SSB][32][2];

/* frame-local SBR scratch shared across channels (one channel is
 * processed at a time), allocated with the QMF state */
typedef struct
{
   /* PS starts only after both bands have been assembled into X. */
   union
   {
      struct
      {
         float X_low[32][40][2];    /* 8 history + 32 current slots */
         float X_high[64][40][2];
      } bands;
      raac_ps_hybrid right;
   } work;
   float alpha0[32][2];
   float alpha1[32][2];
   float envf[2][6][48];      /* dequantised envelope and noise     */
   float noisef[2][3][5];     /*   scalefactors, both element chs   */
   float e_origmapped[7][48];
   float q_mapped[7][48];
   uint8_t s_mapped[7][48];
   float e_curr[7][48];
   float X[2][38][64];        /* the assembled synthesis matrix     */
} raac_sbr_scratch;

/* one SBR decoder bound to a channel element (type, tag). Stage one
 * of the SBR effort: the complete bitstream layer and frequency band
 * tables; synthesis lands with the QMF/HF stages. */
typedef struct
{
   int      in_use;
   int      is_cpe;
   int      tag;
   int      start;             /* a header has arrived               */
   int      reset;
   unsigned sample_rate;       /* the SBR rate: twice the core       */
   /* sbr_header */
   uint8_t  bs_amp_res_hdr;
   uint8_t  bs_start_freq, bs_stop_freq, bs_xover_band;
   uint8_t  bs_freq_scale, bs_alter_scale, bs_noise_bands;
   uint8_t  bs_limiter_bands, bs_limiter_gains;
   uint8_t  bs_interpol_freq, bs_smoothing_mode;
   uint8_t  bs_coupling;
   /* frequency band tables (14496-3 4.6.18.3) */
   int      k0, k1, k2;
   int      kx[2], m[2];       /* crossover and band count, [0] holds
                                * the previous frame's values        */
   int      n_master;
   int      n[2];              /* N_low, N_high                      */
   int      n_q, n_lim;
   uint16_t f_master[49];
   uint16_t f_tablehigh[49];
   uint16_t f_tablelow[25];
   uint16_t f_tablenoise[6];
   uint16_t f_tablelim[30];
   int      num_patches;
   uint8_t  patch_start_subband[6];
   uint8_t  patch_num_subbands[6];
   /* gain-calculation outputs persist per element, shared by both
    * channels, deliberately: limiter tables do not always reach
    * kx + M (the warp thinning can consume the final border), and
    * the uncovered top bands then reuse whatever these arrays last
    * held. The reference decoder keeps these in its per-element
    * context, so matching its output on such geometries requires
    * matching its staleness pattern exactly. */
   float    q_m[7][48];
   float    s_m[7][48];
   float    gain[7][48];
   raac_sbr_ch d[2];
} raac_sbr;

typedef struct
{
   unsigned aot, sfi, chcfg, freq, channels, frame_960;
   unsigned sbr_explicit, ext_freq;
   uint8_t pos[RAAC_MAX_CH], ids[RAAC_MAX_CH];
} raac_config;

struct raac
{
   raac_config config;
   unsigned latm_ready, latm_subframes;
   uint32_t latm_other_bits;

   unsigned sample_rate;
   unsigned channels;
   int      sfi;                  /* sampling frequency index            */
   size_t   used;                 /* bytes the last unit took            */
   raac_ch *ch;                  /* core channels following the decoder */
   /* Allocate each bank on first use and reuse it across resets. */
   raac_cce *cce;
   raac_sbr *sbr;
   raac_huff     spec[11];
   raac_huff     sfh;
   uint32_t      huff_lut[RAAC_HUFF_CAP];
   union
   {
      double kbd_kernel[RAAC_FRAME + 1];  /* used before filling iq43 */
      float iq43[8192];                   /* |q|^(4/3) */
   } table;
   float         iq43s[33];                    /* the same, signed, for
                                                * q in -16..16          */
   float         sf_gain[256];                 /* 2^((sf - 100) / 4)     */
   /* The falling halves mirror the stored rising halves. */
   float    kbd_long[RAAC_FRAME];
   float    kbd_short[RAAC_FRAME / 8];
   float    sine_long[RAAC_FRAME];
   float    sine_short[RAAC_FRAME / 8];
   /* FFT twiddles for the two IMDCT sizes (N/4-point complex FFT) */
   float    tw512_re[1024], tw512_im[1024];    /* pre+post twiddles 2048 */
   float    tw64_re[128],  tw64_im[128];       /* pre+post twiddles 256  */
   float    fft_input[RAAC_FRAME];            /* real then imaginary, reused for scatter */
   float    fft2_re[512], fft2_im[512];        /* FFT output             */
   uint8_t  fft_rev[128];  /* reversed base of each four-input butterfly */
   float    fft_twr[508], fft_twi[508]; /* 4 + 8 + ... + 256 */
   unsigned frame_len;                          /* 1024, or 960 when the
                                                * short frame length is
                                                * signalled at open     */
   float    tw32_re[64], tw32_im[64];        /* SBR QMF transforms   */
   int      sbr_mode;         /* doubled output rate active (fixed at
                               * open: explicit SBR signaling, or the
                               * implicit 16-24 kHz window) */
   unsigned out_rate;         /* rate reported to the caller */
   raac_qmf_ch *qmf;          /* one per output channel when sbr_mode */
   raac_sbr_scratch *sbx;     /* shared HF scratch, same lifetime    */
   unsigned out_channels;     /* channels, or 2 for mono SBR, which
                               * may carry parametric stereo        */
   struct raac_ps_state   *ps;      /* PS state and tables,  */
   struct raac_ps_tables  *pst;     /* allocated for mono SBR only    */
   uint8_t  out_map[RAAC_MAX_CH];    /* output channel -> element
                                      * channel, by the chosen order */
   uint8_t  wave_map[RAAC_MAX_CH];   /* that map for WAVE order      */
   int      has_wave_map;            /* the layout has a WAVE order  */
   int      pce_layout;
   enum raac_channel_order channel_order;
   uint8_t  pce_ids[RAAC_MAX_CH]; /* kind, tag and CPE channel per PCE slot */
   uint8_t  stream_map[RAAC_MAX_CH]; /* transmission order -> PCE slot */
   int8_t   sbr_map[RAAC_MAX_CH];    /* this frame: SBR slot per
                                      * output channel, -1 if none  */
   int8_t   sbr_map_ch[RAAC_MAX_CH]; /* 0/1: which element channel  */
   float (*pcm)[RAAC_FRAME];     /* follows the channel histories */
   /* Spectral decoding finishes before the filterbank runs. QMF
    * analysis and synthesis follow it and never run concurrently.
    * Keep these per-call arrays off the stack on small-stack targets. */
   union
   {
      int quant[RAAC_FRAME];
      float win[RAAC_FRAME];
      struct
      {
         float z[64], z64[64], m[64];
      } analysis;
      struct
      {
         float xim[64], m0[64], m1[64];
      } synthesis;
   } stage;
   uint32_t noise_state;                        /* PNS LCG               */
};

/* ===== windows and twiddles ===== */

static double raac_bessel_i0(double x)
{
   double sum = 1.0, term = 1.0;
   int    k;
   for (k = 1; k < 64; k++)
   {
      term *= (x / (2.0 * k)) * (x / (2.0 * k));
      sum  += term;
      if (term < 1e-21 * sum)
         break;
   }
   return sum;
}

/* Kaiser-Bessel derived window (14496-3 4.6.11.3.2): alpha 4 for the
 * long window, 6 for the short. */
static void raac_kbd_window(float *w, int n, double alpha, double *kern)
{
   double sum = 0.0, acc = 0.0;
   int i;
   for (i = 0; i <= n / 2; i++)
   {
      /* the kernel is a Kaiser window over the half length: its own
       * argument spans -1..1 across n/2 points, so 4i/n - 1 */
      double t = 4.0 * i / n - 1.0;
      kern[i]  = raac_bessel_i0(M_PI * alpha * sqrt(1.0 - t * t));
      sum     += kern[i];
   }
   for (i = 0; i < n / 2; i++)
   {
      acc += kern[i];
      w[i] = (float)sqrt(acc / (sum));
   }
}

static void raac_sine_window(float *w, int n)
{
   int i;
   for (i = 0; i < n / 2; i++)
      w[i] = (float)sin(M_PI / n * (i + 0.5));
}

/* ===== IMDCT via N/4-point complex FFT =====
 *
 * Standard formulation: pre-twiddle the N/2 spectral pairs, run an
 * N/4 complex FFT, post-twiddle, and scatter the quarters with the
 * MDCT symmetries. Output is the full N time samples of this frame's
 * windowed contribution before overlap-add (scale 2/N folded in). */

/* Forward complex FFT, split real and imaginary arrays, n a power of
 * two from 8 to RAAC_FFT_MAX, out of place. The first pass reads the
 * input in bit-reversed order and does the first two radix-2 passes
 * together (their twiddles are 1 and -i); the rest go two at a time as
 * radix-2^2 butterflies, four of them at once, and a last single pass
 * when the count is odd. The radix-2 pass of length len has its
 * twiddles at a->fft_tw*[len / 2 - 4 ..]. */
#define RAAC_FFT_MAX   512
#define RAAC_FFT_BITS  9
/* Keep passes through 32 for QMF. In 960 mode the remaining 480
 * entries hold mixed-radix roots instead of the larger FFT passes. */
#define RAAC_MR_OFFSET (32 - 4)
#define RAAC_MR_ROOT   480
static void raac_fft(const raac_t *a, const float *in_re, const float *in_im,
      float *re, float *im, int n)
{
   int i, len, shift = 0;
   while ((RAAC_FFT_MAX >> shift) > n)
      shift++;
   for (i = 0; i < n; i += 4)
   {
      /* Reversing the low two bits gives fixed quarter offsets. */
      int   j0 = a->fft_rev[i >> 2] >> shift, j1 = j0 + n / 2;
      int   j2 = j0 + n / 4, j3 = j1 + n / 4;
      float b0r = in_re[j0] + in_re[j1], b0i = in_im[j0] + in_im[j1];
      float b1r = in_re[j0] - in_re[j1], b1i = in_im[j0] - in_im[j1];
      float b2r = in_re[j2] + in_re[j3], b2i = in_im[j2] + in_im[j3];
      float b3r = in_re[j2] - in_re[j3], b3i = in_im[j2] - in_im[j3];
      re[i]     = b0r + b2r; im[i]     = b0i + b2i;
      re[i + 2] = b0r - b2r; im[i + 2] = b0i - b2i;
      re[i + 1] = b1r + b3i; im[i + 1] = b1i - b3r;
      re[i + 3] = b1r - b3i; im[i + 3] = b1i + b3r;
   }
   for (len = 8; len <= n; len <<= 2)
   {
      if (len * 2 <= n)
      {
         /* passes len and 2 * len: with q = len / 2, points k, k + q,
          * k + 2q, k + 3q of each run of 4q */
         int          q   = len >> 1, s, k;
         const float *w1r = a->fft_twr + q - 4, *w1i = a->fft_twi + q - 4;
         const float *w2r = a->fft_twr + len - 4, *w2i = a->fft_twi + len - 4;
         for (s = 0; s < n; s += 4 * q)
         {
            float *r0 = re + s, *i0 = im + s;
            for (k = 0; k < q; k += 4)
            {
               raac_v ar = RAAC_LD(r0 + k),         ai = RAAC_LD(i0 + k);
               raac_v br = RAAC_LD(r0 + k + q),     bi = RAAC_LD(i0 + k + q);
               raac_v cr = RAAC_LD(r0 + k + 2 * q), ci = RAAC_LD(i0 + k + 2 * q);
               raac_v dr = RAAC_LD(r0 + k + 3 * q), di = RAAC_LD(i0 + k + 3 * q);
               raac_v ur = RAAC_LD(w1r + k), ui = RAAC_LD(w1i + k);
               raac_v vr = RAAC_LD(w2r + k), vi = RAAC_LD(w2i + k);
               raac_v xr, xi, b0r, b0i, b1r, b1i, b2r, b2i, b3r, b3i;
               /* first pass: (a, b) and (c, d) by u */
               xr  = RAAC_SUB(RAAC_MUL(br, ur), RAAC_MUL(bi, ui));
               xi  = RAAC_ADD(RAAC_MUL(br, ui), RAAC_MUL(bi, ur));
               b0r = RAAC_ADD(ar, xr); b0i = RAAC_ADD(ai, xi);
               b1r = RAAC_SUB(ar, xr); b1i = RAAC_SUB(ai, xi);
               xr  = RAAC_SUB(RAAC_MUL(dr, ur), RAAC_MUL(di, ui));
               xi  = RAAC_ADD(RAAC_MUL(dr, ui), RAAC_MUL(di, ur));
               b2r = RAAC_ADD(cr, xr); b2i = RAAC_ADD(ci, xi);
               b3r = RAAC_SUB(cr, xr); b3i = RAAC_SUB(ci, xi);
               /* second pass: (b0, b2) by v, (b1, b3) by v times -i */
               xr  = RAAC_SUB(RAAC_MUL(b2r, vr), RAAC_MUL(b2i, vi));
               xi  = RAAC_ADD(RAAC_MUL(b2r, vi), RAAC_MUL(b2i, vr));
               RAAC_ST(r0 + k,         RAAC_ADD(b0r, xr));
               RAAC_ST(i0 + k,         RAAC_ADD(b0i, xi));
               RAAC_ST(r0 + k + 2 * q, RAAC_SUB(b0r, xr));
               RAAC_ST(i0 + k + 2 * q, RAAC_SUB(b0i, xi));
               xr  = RAAC_SUB(RAAC_MUL(b3r, vr), RAAC_MUL(b3i, vi));
               xi  = RAAC_ADD(RAAC_MUL(b3r, vi), RAAC_MUL(b3i, vr));
               /* (xr + i xi) * -i = xi - i xr */
               RAAC_ST(r0 + k + q,     RAAC_ADD(b1r, xi));
               RAAC_ST(i0 + k + q,     RAAC_SUB(b1i, xr));
               RAAC_ST(r0 + k + 3 * q, RAAC_SUB(b1r, xi));
               RAAC_ST(i0 + k + 3 * q, RAAC_ADD(b1i, xr));
            }
         }
      }
      else
      {
         int          half = len >> 1, s, k;
         const float *wr   = a->fft_twr + half - 4;
         const float *wi   = a->fft_twi + half - 4;
         for (s = 0; s < n; s += len)
         {
            float *ar = re + s, *ai = im + s;
            float *cr = re + s + half, *ci = im + s + half;
            for (k = 0; k < half; k += 4)
            {
               raac_v vwr = RAAC_LD(wr + k), vwi = RAAC_LD(wi + k);
               raac_v vcr = RAAC_LD(cr + k), vci = RAAC_LD(ci + k);
               raac_v var = RAAC_LD(ar + k), vai = RAAC_LD(ai + k);
               raac_v xr  = RAAC_SUB(RAAC_MUL(vcr, vwr), RAAC_MUL(vci, vwi));
               raac_v xi  = RAAC_ADD(RAAC_MUL(vcr, vwi), RAAC_MUL(vci, vwr));
               RAAC_ST(cr + k, RAAC_SUB(var, xr));
               RAAC_ST(ci + k, RAAC_SUB(vai, xi));
               RAAC_ST(ar + k, RAAC_ADD(var, xr));
               RAAC_ST(ai + k, RAAC_ADD(vai, xi));
            }
         }
      }
   }
}

static void raac_fft_tables(raac_t *a)
{
   int i, len;
   int limit = a->frame_len == 960 ? 32 : RAAC_FFT_MAX;
   for (i = 0; i < limit; i += 4)
   {
      int r = 0, k;
      for (k = 0; k < RAAC_FFT_BITS; k++)
         if (i & (1 << k))
            r |= 1 << (RAAC_FFT_BITS - 1 - k);
      a->fft_rev[i >> 2] = (uint8_t)r;
   }
   for (len = 8; len <= limit; len <<= 1)
   {
      int half = len >> 1, k;
      for (k = 0; k < half; k++)
      {
         double ang = -2.0 * M_PI * k / len;
         a->fft_twr[half - 4 + k] = (float)cos(ang);
         a->fft_twi[half - 4 + k] = (float)sin(ang);
      }
   }
   if (a->frame_len == 960)
      for (i = 0; i < RAAC_MR_ROOT; i++)
      {
         double ang = -2.0 * M_PI * i / RAAC_MR_ROOT;
         a->fft_twr[RAAC_MR_OFFSET + i] = (float)cos(ang);
         a->fft_twi[RAAC_MR_OFFSET + i] = (float)sin(ang);
      }
}

/* Mixed-radix complex FFT for the 960-frame transforms, whose cores
 * are 480 = 2^5*3*5 and 60 = 2^2*3*5 points. Recursive decimation in
 * time over radices 5/3/2, out-of-place per level into caller scratch,
 * with a shared full-size root-of-unity table (every sub-length
 * divides the root length, so twiddle indices stay integral). The
 * radix-2 transform above keeps the 1024-frame path unchanged. */
static void raac_fft_mr(const float *in_re, const float *in_im,
      float *out_re, float *out_im, int n, int stride,
      const float *w_re, const float *w_im, int root,
      float *sc_re, float *sc_im)
{
   int r, m, q, j, k;
   if (n == 1)
   {
      out_re[0] = in_re[0];
      out_im[0] = in_im[0];
      return;
   }
   r = (n % 5 == 0) ? 5 : ((n % 3 == 0) ? 3 : 2);
   m = n / r;
   for (q = 0; q < r; q++)
      raac_fft_mr(in_re + q * stride, in_im + q * stride,
            sc_re + q * m, sc_im + q * m, m, stride * r,
            w_re, w_im, root, sc_re + n, sc_im + n);
   for (j = 0; j < r; j++)
      for (k = 0; k < m; k++)
      {
         int   idx  = j * m + k;
         int   step = root / n;
         float ar = 0.0f, ai = 0.0f;
         for (q = 0; q < r; q++)
         {
            int   tw = (idx * q * step) % root;
            float wr = w_re[tw], wi = w_im[tw];
            float xr = sc_re[q * m + k], xi = sc_im[q * m + k];
            ar += xr * wr - xi * wi;
            ai += xr * wi + xi * wr;
         }
         out_re[idx] = ar;
         out_im[idx] = ai;
      }
}

/* N/2 spectral coefficients X produce two disjoint N/2-sample
 * destinations, out and tail, with 2/N folded in.
 * Derivation: y is a signed/mirrored rearrangement of the length-N/2
 * DCT-IV of X, and the DCT-IV runs on an N/4-point complex FFT with
 * exp(-j*pi*(4k+1)/(4M)) pre- and exp(-j*pi*k/M) post-twiddles; both
 * identities were verified numerically to machine precision against
 * the defining cosine sum before this implementation. */
static void raac_imdct(raac_t *a, const float *x, float *out,
      float *tail, int n)
{
   int    n4 = n / 4, n2 = n / 2;
   float *fre = a->fft_input, *fim = fre + RAAC_FRAME / 2;
   /* the twiddle arrays hold this instance's frame-length variant:
    * 512/64-point tables in 1024 mode, 480/60-point in 960 mode */
   int    lng = (n >= 1920);
   const float *pr  = lng ? a->tw512_re : a->tw64_re;
   const float *pi_ = lng ? a->tw512_im : a->tw64_im;
   const float *qr  = lng ? a->tw512_re + n4 : a->tw64_re + n4;
   const float *qi  = lng ? a->tw512_im + n4 : a->tw64_im + n4;
   float *v   = a->fft_input;
   int    k;

   if (!(n4 & 3))
      for (k = 0; k < n4; k += 4)
      {
         /* x[2k] for four k, and x[n2 - 1 - 2k]: the odd ones of the
          * eight below, turned around */
         const float *lo = x + 2 * k, *hi = x + n2 - 8 - 2 * k;
         raac_v xr = RAAC_EVEN(RAAC_LD(lo), RAAC_LD(lo + 4));
         raac_v xi = RAAC_REV(RAAC_ODD(RAAC_LD(hi), RAAC_LD(hi + 4)));
         raac_v wr = RAAC_LD(pr + k), wi = RAAC_LD(pi_ + k);
         RAAC_ST(fre + k, RAAC_SUB(RAAC_MUL(xr, wr), RAAC_MUL(xi, wi)));
         RAAC_ST(fim + k, RAAC_ADD(RAAC_MUL(xr, wi), RAAC_MUL(xi, wr)));
      }
   else
      for (k = 0; k < n4; k++)
      {
         float xr = x[2 * k];
         float xi = x[n2 - 1 - 2 * k];
         fre[k] = xr * pr[k] - xi * pi_[k];
         fim[k] = xr * pi_[k] + xi * pr[k];
      }
   if ((n4 & (n4 - 1)) == 0)
      raac_fft(a, fre, fim, a->fft2_re, a->fft2_im, n4);
   else
   {
      /* The 60-point transform uses every eighth 480-point root. */
      const float *wr = a->fft_twr + RAAC_MR_OFFSET;
      const float *wi = a->fft_twi + RAAC_MR_OFFSET;
      /* Each recursive level needs at most half its parent's space,
       * so each component fits in n2 floats. The final scatter below
       * overwrites both destinations after the recursion returns. */
      raac_fft_mr(fre, fim, a->fft2_re, a->fft2_im, n4, 1, wr, wi, RAAC_MR_ROOT,
            out, tail);
   }
   /* Both FFTs have consumed their input. Reuse it for v. */
   fre = a->fft2_re;
   fim = a->fft2_im;
   if (!(n4 & 3))
   {
      /* post-twiddle in place, then v[2k] = yr[k] and
       * v[2k + 1] = -yi[n4 - 1 - k] */
      for (k = 0; k < n4; k += 4)
      {
         raac_v fr = RAAC_LD(fre + k), fi = RAAC_LD(fim + k);
         raac_v wr = RAAC_LD(qr + k),  wi = RAAC_LD(qi + k);
         RAAC_ST(fre + k, RAAC_SUB(RAAC_MUL(fr, wr), RAAC_MUL(fi, wi)));
         RAAC_ST(fim + k, RAAC_ADD(RAAC_MUL(fr, wi), RAAC_MUL(fi, wr)));
      }
      for (k = 0; k < n4; k += 4)
      {
         raac_v yr = RAAC_LD(fre + k);
         raac_v yi = RAAC_REV(RAAC_LD(fim + n4 - 4 - k));
         yi = RAAC_SUB(RAAC_SET1(0.0f), yi);
         RAAC_ST(v + 2 * k,     RAAC_ZIPLO(yr, yi));
         RAAC_ST(v + 2 * k + 4, RAAC_ZIPHI(yr, yi));
      }
   }
   else
      for (k = 0; k < n4; k++)
      {
         float yr = fre[k] * qr[k] - fim[k] * qi[k];
         float yi = fre[k] * qi[k] + fim[k] * qr[k];
         v[2 * k]           =  yr;
         v[n2 - 1 - 2 * k]  = -yi;
      }
   if (!(n4 & 3))
   {
      /* the same scatter four at a time; reversed runs load the four
       * below and turn them around */
      raac_v s  = RAAC_SET1(2.0f / n);
      raac_v ns = RAAC_SET1(-2.0f / n);
      for (k = 0; k < n4; k += 4)
      {
         RAAC_ST(out + k,           RAAC_MUL(RAAC_LD(v + n4 + k), s));
         RAAC_ST(out + n4 + k,      RAAC_MUL(RAAC_REV(RAAC_LD(v + n2 - 4 - k)), ns));
         RAAC_ST(tail + k,          RAAC_MUL(RAAC_REV(RAAC_LD(v + n4 - 4 - k)), ns));
         RAAC_ST(tail + n4 + k,     RAAC_MUL(RAAC_LD(v + k), ns));
      }
      return;
   }
   for (k = 0; k < n4; k++)
   {
      float s = 2.0f / n;
      out[k]           =  v[n4 + k] * s;
      out[n4 + k]      = -v[n2 - 1 - k] * s;
      tail[k]          = -v[n4 - 1 - k] * s;
      tail[n4 + k]     = -v[k] * s;
   }
}

/* twr/twi hold the pre-twiddles in [0..n4) and the post-twiddles in
 * [n4..n2): pre exp(-j*pi*(4k+1)/(4M)), post exp(-j*pi*k/M), M = n/2. */
static void raac_make_twiddles(float *twr, float *twi, int n4, int n)
{
   int    m = n / 2;
   int    k;
   for (k = 0; k < n4; k++)
   {
      double pre  = -M_PI * (4.0 * k + 1.0) / (4.0 * m);
      double post = -M_PI * k / m;
      twr[k]      = (float)cos(pre);
      twi[k]      = (float)sin(pre);
      twr[n4 + k] = (float)cos(post);
      twi[n4 + k] = (float)sin(post);
   }
}

/* ===== syntax: ics_info, sections, scale factors, pulse, tns ===== */

static const uint16_t *raac_swb_off(const raac_t *a, int short_win)
{
   if (a->frame_len == 960)
      return short_win ? raac_swb_offset_120[a->sfi]
                       : raac_swb_offset_960[a->sfi];
   return short_win ? raac_swb_offset_128[a->sfi]
                    : raac_swb_offset_1024[a->sfi];
}

static int raac_num_swb(const raac_t *a, int short_win)
{
   if (a->frame_len == 960)
      return short_win ? raac_num_swb_120[a->sfi]
                       : raac_num_swb_960[a->sfi];
   return short_win ? raac_num_swb_128[a->sfi]
                    : raac_num_swb_1024[a->sfi];
}

static int raac_ics_info(raac_t *a, raac_bits *b, raac_ch *c)
{
   int short_win;
   raac_getbits(b, 1); /* ics_reserved              */
   c->window_sequence = (int)raac_getbits(b, 2);
   c->window_shape    = (int)raac_getbits(b, 1);
   short_win = (c->window_sequence == 2);
   if (short_win)
   {
      uint32_t grouping;
      int g, w;
      c->max_sfb  = (int)raac_getbits(b, 4);
      grouping    = raac_getbits(b, 7);
      c->num_windows       = 8;
      c->num_window_groups = 1;
      c->group_len[0]      = 1;
      for (w = 0; w < 7; w++)
      {
         if (grouping & (0x40u >> w))
            c->group_len[c->num_window_groups - 1]++;
         else
         {
            c->num_window_groups++;
            c->group_len[c->num_window_groups - 1] = 1;
         }
      }
      (void)g;
   }
   else
   {
      c->max_sfb = (int)raac_getbits(b, 6);
      if (raac_getbits(b, 1)) /* predictor_data_present    */
         return -1; /* Main/LTP tools: out of scope */
      c->num_windows       = 1;
      c->num_window_groups = 1;
      c->group_len[0]      = 1;
   }
   if (c->max_sfb > raac_num_swb(a, short_win))
      return -1;
   return b->err ? -1 : 0;
}

static int raac_section_data(raac_t *a, raac_bits *b, raac_ch *c)
{
   int sect_bits = (c->window_sequence == 2) ? 3 : 5;
   int esc       = (1 << sect_bits) - 1;
   int g;
   for (g = 0; g < c->num_window_groups; g++)
   {
      int k = 0;
      while (k < c->max_sfb)
      {
         int cb = (int)raac_getbits(b, 4);
         int len = 0, l;
         if (cb == 12)             /* reserved codebook               */
            return -1;
         do
         {
            l    = (int)raac_getbits(b, sect_bits);
            len += l;
         } while (l == esc);
         if (k + len > c->max_sfb || b->err)
            return -1;
         for (l = 0; l < len; l++)
            c->band_cb[g][k + l] = (uint8_t)cb;
         k += len;
      }
   }
   return 0;
}

static int raac_scale_factor_data(raac_t *a, raac_bits *b, raac_ch *c,
      int global_gain)
{
   int sf = global_gain;
   int is_pos = 0;
   int noise = global_gain - 90;
   int noise_first = 1;
   int g, k;
   for (g = 0; g < c->num_window_groups; g++)
      for (k = 0; k < c->max_sfb; k++)
      {
         int cb = c->band_cb[g][k];
         if (cb == RAAC_CB_ZERO)
         {
            c->sf[g][k] = 0;
            continue;
         }
         if (cb == RAAC_CB_INTENSITY || cb == RAAC_CB_INTENSITY2)
         {
            int d = raac_huff_decode_sf(b, &a->sfh);
            if (d < 0)
               return -1;
            is_pos     += d - 60;
            c->sf[g][k] = is_pos;
            continue;
         }
         if (cb == RAAC_CB_NOISE)
         {
            if (noise_first)
            {
               noise      += (int)raac_getbits(b, 9) - 256;
               noise_first = 0;
            }
            else
            {
               int d = raac_huff_decode_sf(b, &a->sfh);
               if (d < 0)
                  return -1;
               noise += d - 60;
            }
            if (noise < -100) noise = -100;
            if (noise >  155) noise =  155;
            c->sf[g][k] = noise;
            continue;
         }
         {
            int d = raac_huff_decode_sf(b, &a->sfh);
            if (d < 0)
               return -1;
            sf += d - 60;
            if (sf < 0 || sf > 255)
               return -1;
            c->sf[g][k] = sf;
         }
      }
   return b->err ? -1 : 0;
}

typedef struct
{
   int pulse_present;
   int number;
   int start_sfb;
   int offset[4];
   int amp[4];
} raac_pulse;

static int raac_pulse_data(raac_bits *b, raac_pulse *p)
{
   int i;
   p->number    = (int)raac_getbits(b, 2) + 1;
   p->start_sfb = (int)raac_getbits(b, 6);
   for (i = 0; i < p->number; i++)
   {
      p->offset[i] = (int)raac_getbits(b, 5);
      p->amp[i]    = (int)raac_getbits(b, 4);
   }
   return b->err ? -1 : 0;
}

static int raac_tns_data(raac_t *a, raac_bits *b, raac_ch *c)
{
   int short_win = (c->window_sequence == 2);
   int w;
   for (w = 0; w < c->num_windows; w++)
   {
      int nf = (int)raac_getbits(b, short_win ? 1 : 2);
      int coef_res = 0, f;
      c->tns_n_filt[w] = nf;
      if (nf)
         coef_res = (int)raac_getbits(b, 1);
      for (f = 0; f < nf; f++)
      {
         int length = (int)raac_getbits(b, short_win ? 4 : 6);
         int order  = (int)raac_getbits(b, short_win ? 3 : 5);
         int i;
         c->tns_length[w][f] = length;
         c->tns_order[w][f]  = order;
         if (order > 20)
            return -1;
         if (order)
         {
            int direction = (int)raac_getbits(b, 1);
            int compress  = (int)raac_getbits(b, 1);
            int coef_bits = coef_res + 3 - compress;
            /* inverse quantisation per 14496-3 tns_decode_coef:
             * negative codes count down from the top of the range */
            double iqfac  = ((1 << (coef_res + 2)) - 0.5) / (M_PI / 2.0);
            double iqfac_m = ((1 << (coef_res + 2)) + 0.5) / (M_PI / 2.0);
            c->tns_direction[w][f] = direction;
            for (i = 0; i < order; i++)
            {
               int v = (int)raac_getbits(b, coef_bits);
               int s = v & (1 << (coef_bits - 1)) ? v - (1 << coef_bits) : v;
               c->tns_coef[w][f][i] = (float)sin(s /
                     (s >= 0 ? iqfac : iqfac_m));
            }
         }
      }
   }
   return b->err ? -1 : 0;
}

/* ===== spectral data ===== */

#define RAAC_IQ_TAB 8192   /* |q| below this from the table: 8191 is
                            * the largest an escape codes */


/* 2^(0.25 * (sf - 100)), sf as the bitstream holds it (0..255) */
static float raac_sf_gain(const raac_t *a, int sf)
{
   if ((unsigned)sf < 256u)
      return a->sf_gain[sf];
   return (float)pow(2.0, 0.25 * (sf - 100));
}

/* |q|^(4/3) * gain with q's sign */
static INLINE float raac_dq(const raac_t *a, int q, float gain)
{
   int   m = q < 0 ? -q : q;
   float v = m < RAAC_IQ_TAB ? a->table.iq43[m] : (float)pow((double)m, 4.0 / 3.0);
   return (q < 0 ? -v : v) * gain;
}

/* Decodes the quantised spectrum into quant[], or, given coef, straight
 * into the scaled spectrum there (what raac_dequant would make of it)
 * when nothing needs the quantised values first */
static int raac_spectral_data(raac_t *a, raac_bits *b, raac_ch *c,
      int quant[RAAC_FRAME], float *coef)
{
   const uint16_t *swb = raac_swb_off(a, c->window_sequence == 2);
   int g, win_base = 0;
   if (coef)
      memset(coef, 0, sizeof(float) * RAAC_FRAME);
   else
      memset(quant, 0, sizeof(int) * RAAC_FRAME);
   for (g = 0; g < c->num_window_groups; g++)
   {
      int glen = c->group_len[g];
      int k;
      for (k = 0; k < c->max_sfb; k++)
      {
         int cb = c->band_cb[g][k];
         int w;
         if (cb == RAAC_CB_ZERO || cb >= RAAC_CB_NOISE)
            continue;
         for (w = 0; w < glen; w++)
         {
            int lo = swb[k], hi = swb[k + 1];
            int base = win_base + w * 128;
            int i;
            const raac_huff *h  = &a->spec[cb - 1];
            int             *qo = quant + base;
            float           *co = coef ? coef + base : NULL;
            float            gn = coef ? raac_sf_gain(a, c->sf[g][k]) : 0.0f;
            /* |q|^(4/3) with q's sign for the values a codeword itself
             * carries, -16..16 */
            const float     *sq = a->iq43s + 16;
            /* the bits ahead in a register: bp is the position of cc's
             * top bit, avail how many of cc's bits are the stream's */
            size_t           bp    = b->pos;
            uint64_t         cc    = raac_peek64(b, bp);
            unsigned         avail = 57;
            if (cb <= 4)
            {
               int sgn = cb > 2;
               for (i = lo; i < hi; i += 4)
               {
                  uint32_t e, len;
                  int      p, q0, q1, q2, q3;
                  if (avail < 24)
                  {
                     cc    = raac_peek64(b, bp);
                     avail = 57;
                  }
                  RAAC_HUFF_LOOKUP(e, h, cc);
                  len = e & 0xFF;
                  if (!len)
                  {
                     b->err = 1;
                     return -1;
                  }
                  cc   <<= len;
                  avail -= len;
                  bp    += len;
                  p  = (int)(e >> 8);
                  q0 = RAAC_SEXT4(p >> 12);
                  q1 = RAAC_SEXT4(p >> 8);
                  q2 = RAAC_SEXT4(p >> 4);
                  q3 = RAAC_SEXT4(p);
                  if (sgn)
                  {
                     /* one sign bit for each nonzero value, in order,
                      * applied without branches */
                     unsigned nz = (unsigned)p >> 16;
                     uint32_t sb = (uint32_t)(cc >> 32), t, x;
                     t = q0 != 0; x = (sb >> 31) & t; q0 = (q0 ^ -(int)x) + (int)x; sb <<= t;
                     t = q1 != 0; x = (sb >> 31) & t; q1 = (q1 ^ -(int)x) + (int)x; sb <<= t;
                     t = q2 != 0; x = (sb >> 31) & t; q2 = (q2 ^ -(int)x) + (int)x; sb <<= t;
                     t = q3 != 0; x = (sb >> 31) & t; q3 = (q3 ^ -(int)x) + (int)x;
                     cc   <<= nz;
                     avail -= nz;
                     bp    += nz;
                  }
                  if (co)
                  {
                     co[i]     = sq[q0] * gn;
                     co[i + 1] = sq[q1] * gn;
                     co[i + 2] = sq[q2] * gn;
                     co[i + 3] = sq[q3] * gn;
                  }
                  else
                  {
                     qo[i]     = q0;
                     qo[i + 1] = q1;
                     qo[i + 2] = q2;
                     qo[i + 3] = q3;
                  }
               }
            }
            else
            {
               int sgn = cb > 6;
               for (i = lo; i < hi; i += 2)
               {
                  uint32_t e, len;
                  int      p, q0, q1;
                  if (avail < 24)
                  {
                     cc    = raac_peek64(b, bp);
                     avail = 57;
                  }
                  RAAC_HUFF_LOOKUP(e, h, cc);
                  len = e & 0xFF;
                  if (!len)
                  {
                     b->err = 1;
                     return -1;
                  }
                  cc   <<= len;
                  avail -= len;
                  bp    += len;
                  p  = (int)(e >> 8);
                  q0 = RAAC_SEXT6(p >> 6);
                  q1 = RAAC_SEXT6(p);
                  if (sgn)
                  {
                     unsigned nz = (unsigned)p >> 12;
                     uint32_t sb = (uint32_t)(cc >> 32), t, x;
                     t = q0 != 0; x = (sb >> 31) & t; q0 = (q0 ^ -(int)x) + (int)x; sb <<= t;
                     t = q1 != 0; x = (sb >> 31) & t; q1 = (q1 ^ -(int)x) + (int)x;
                     cc   <<= nz;
                     avail -= nz;
                     bp    += nz;
                  }
                  if (cb == RAAC_ESC_BOOK
                        && (q0 == 16 || q0 == -16 || q1 == 16 || q1 == -16))
                  {
                     /* escapes: back to the plain reader */
                     int q[2], j;
                     q[0]   = q0;
                     q[1]   = q1;
                     b->pos = bp;
                     for (j = 0; j < 2; j++)
                        if (q[j] == 16 || q[j] == -16)
                        {
                           int nb = 4;
                           int sign = q[j] < 0 ? -1 : 1;
                           int esc;
                           while (raac_getbits(b, 1))
                              nb++;
                           if (nb > 21 || b->err)
                              return -1;
                           esc  = (int)((1u << nb)
                                | raac_getbits(b, nb));
                           q[j] = sign * esc;
                        }
                     q0    = q[0];
                     q1    = q[1];
                     bp    = b->pos;
                     cc    = raac_peek64(b, bp);
                     avail = 57;
                     if (co)
                     {
                        co[i]     = raac_dq(a, q0, gn);
                        co[i + 1] = raac_dq(a, q1, gn);
                     }
                     else
                     {
                        qo[i]     = q0;
                        qo[i + 1] = q1;
                     }
                     continue;
                  }
                  if (co)
                  {
                     co[i]     = sq[q0] * gn;
                     co[i + 1] = sq[q1] * gn;
                  }
                  else
                  {
                     qo[i]     = q0;
                     qo[i + 1] = q1;
                  }
               }
            }
            if (bp > b->bits)
            {
               b->pos = b->bits;
               b->err = 1;
               return -1;
            }
            b->pos = bp;
         }
      }
      win_base += glen * 128;
   }
   return b->err ? -1 : 0;
}

/* ===== channel decode: dequant, tools, filterbank ===== */


/* quantised -> scaled spectrum, in window-interleaved layout for
 * short sequences (as spectral_data stored it: groups x windows x 128) */
static void raac_dequant(raac_t *a, raac_ch *c, const int quant[RAAC_FRAME])
{
   const uint16_t *swb = raac_swb_off(a, c->window_sequence == 2);
   int g, win_base = 0;
   memset(c->coef, 0, sizeof(c->coef));
   for (g = 0; g < c->num_window_groups; g++)
   {
      int glen = c->group_len[g], k;
      for (k = 0; k < c->max_sfb; k++)
      {
         int cb = c->band_cb[g][k];
         float gain;
         int w;
         if (cb == RAAC_CB_ZERO || cb >= RAAC_CB_NOISE)
            continue;
         gain = raac_sf_gain(a, c->sf[g][k]);
         for (w = 0; w < glen; w++)
         {
            int base = win_base + w * 128;
            int i;
            for (i = swb[k]; i < swb[k + 1]; i++)
            {
               int   q = quant[base + i];
               int   m = q < 0 ? -q : q;
               float v = m < RAAC_IQ_TAB ? a->table.iq43[m]
                                         : (float)pow((double)m, 4.0 / 3.0);
               c->coef[base + i] = (q < 0 ? -v : v) * gain;
            }
         }
      }
      win_base += glen * ((c->window_sequence == 2) ? 128 : 1024);
   }
}

/* PNS: fill noise bands with unit-energy noise at the signalled level.
 * The spec leaves the generator free; a fixed LCG keeps it stable. */
static void raac_pns(raac_t *a, raac_ch *c)
{
   const uint16_t *swb = raac_swb_off(a, c->window_sequence == 2);
   int g, win_base = 0;
   for (g = 0; g < c->num_window_groups; g++)
   {
      int glen = c->group_len[g], k;
      for (k = 0; k < c->max_sfb; k++)
      {
         int w;
         if (c->band_cb[g][k] != RAAC_CB_NOISE)
            continue;
         for (w = 0; w < glen; w++)
         {
            int base = win_base + w * 128;
            int lo = swb[k], hi = swb[k + 1];
            float energy = 0.0f, scale;
            int i;
            for (i = lo; i < hi; i++)
            {
               a->noise_state = a->noise_state * 1664525u + 1013904223u;
               c->coef[base + i] =
                     (float)(int32_t)a->noise_state * (1.0f / 2147483648.0f);
               energy += c->coef[base + i] * c->coef[base + i];
            }
            scale = (float)(pow(2.0, 0.25 * c->sf[g][k])
                  / sqrt(energy > 0 ? energy : 1.0f));
            for (i = lo; i < hi; i++)
               c->coef[base + i] *= scale;
         }
      }
      win_base += glen * ((c->window_sequence == 2) ? 128 : 1024);
   }
}

/* M/S: mid/side -> left/right on bands both channels code normally */
static void raac_ms_stereo(raac_t *a, raac_ch *l, raac_ch *r,
      int ms_mask_all, uint8_t ms_used[RAAC_MAX_WIN][RAAC_MAX_SFB])
{
   const uint16_t *swb = raac_swb_off(a, l->window_sequence == 2);
   int g, win_base = 0;
   for (g = 0; g < l->num_window_groups; g++)
   {
      int glen = l->group_len[g], k;
      for (k = 0; k < l->max_sfb; k++)
      {
         int lcb = l->band_cb[g][k], rcb = r->band_cb[g][k];
         int w;
         if (!(ms_mask_all || ms_used[g][k]))
            continue;
         if (lcb >= RAAC_CB_NOISE || rcb >= RAAC_CB_NOISE)
            continue;   /* intensity/noise bands are not M/S           */
         for (w = 0; w < glen; w++)
         {
            int    base = win_base + w * 128;
            int    i    = swb[k], end = swb[k + 1];
            float *lc   = l->coef + base, *rc = r->coef + base;
            /* four at a time, then any odd end of a band */
            for (; i + 4 <= end; i += 4)
            {
               raac_v m = RAAC_LD(lc + i), s = RAAC_LD(rc + i);
               RAAC_ST(lc + i, RAAC_ADD(m, s));
               RAAC_ST(rc + i, RAAC_SUB(m, s));
            }
            for (; i < end; i++)
            {
               float m = lc[i], s = rc[i];
               lc[i] = m + s;
               rc[i] = m - s;
            }
         }
      }
      win_base += glen * ((l->window_sequence == 2) ? 128 : 1024);
   }
}

/* intensity stereo: right-channel bands coded 14/15 take the left
 * spectrum scaled by 0.5^(is_pos/4); codebook 14 flips the sign, and
 * an M/S flag on the band flips it again. */
static void raac_intensity(raac_t *a, raac_ch *l, raac_ch *r,
      int ms_mask_all, uint8_t ms_used[RAAC_MAX_WIN][RAAC_MAX_SFB])
{
   const uint16_t *swb = raac_swb_off(a, r->window_sequence == 2);
   int g, win_base = 0;
   for (g = 0; g < r->num_window_groups; g++)
   {
      int glen = r->group_len[g], k;
      for (k = 0; k < r->max_sfb; k++)
      {
         int cb = r->band_cb[g][k];
         float dir, scale;
         int w;
         if (cb != RAAC_CB_INTENSITY && cb != RAAC_CB_INTENSITY2)
            continue;
         dir = (cb == RAAC_CB_INTENSITY) ? 1.0f : -1.0f;
         if (ms_mask_all || ms_used[g][k])
            dir = -dir;
         scale = dir * (float)pow(0.5, 0.25 * r->sf[g][k]);
         for (w = 0; w < glen; w++)
         {
            int base = win_base + w * 128;
            int i;
            for (i = swb[k]; i < swb[k + 1]; i++)
               r->coef[base + i] = l->coef[base + i] * scale;
         }
      }
      win_base += glen * ((r->window_sequence == 2) ? 128 : 1024);
   }
}

/* TNS synthesis: all-pole filtering of the spectrum over each
 * signalled band range (14496-3 4.6.9) */
static void raac_tns_apply(raac_t *a, raac_ch *c)
{
   int short_win = (c->window_sequence == 2);
   const uint16_t *swb = raac_swb_off(a, short_win);
   int num_swb = raac_num_swb(a, short_win);
   int tns_max = short_win ? raac_tns_max_bands_128[a->sfi]
                           : raac_tns_max_bands_1024[a->sfi];
   int mmm = tns_max < c->max_sfb ? tns_max : c->max_sfb;
   int w;
   if (!c->tns_present)
      return;
   for (w = 0; w < c->num_windows; w++)
   {
      int bottom = num_swb;
      int f;
      for (f = 0; f < c->tns_n_filt[w]; f++)
      {
         int top    = bottom;
         int order  = c->tns_order[w][f];
         int start, end, size, inc, i;
         float lpc[21];
         bottom = top - c->tns_length[w][f];
         if (bottom < 0)
            bottom = 0;
         if (!order)
            continue;
         /* reflection coefficients -> direct form (Levinson step) */
         {
            float tmp[21];
            int m, ii;
            lpc[0] = 1.0f;
            for (m = 1; m <= order; m++)
            {
               float rc = c->tns_coef[w][f][m - 1];
               for (ii = 1; ii < m; ii++)
                  tmp[ii] = lpc[ii] + rc * lpc[m - ii];
               for (ii = 1; ii < m; ii++)
                  lpc[ii] = tmp[ii];
               lpc[m] = rc;
            }
         }
         start = swb[bottom < mmm ? bottom : mmm];
         end   = swb[top    < mmm ? top    : mmm];
         size  = end - start;
         if (size <= 0)
            continue;
         start += w * 128;
         if (c->tns_direction[w][f])
         {
            start = start + size - 1;
            inc   = -1;
         }
         else
            inc = 1;
         for (i = 0; i < size; i++)
         {
            float v = c->coef[start];
            int j;
            for (j = 1; j <= order && j <= i; j++)
               v -= lpc[j] * c->coef[start - j * inc];
            c->coef[start] = v;
            start += inc;
         }
      }
   }
}

/* ===== filterbank: IMDCT + windowing + overlap-add (4.6.11) ===== */

static void raac_filterbank(raac_t *a, raac_ch *c, float out[RAAC_FRAME])
{
   const float *long_cur  = c->window_shape ? a->kbd_long  : a->sine_long;
   const float *shrt_cur  = c->window_shape ? a->kbd_short : a->sine_short;
   const float *long_prev = c->prev_window_shape ? a->kbd_long  : a->sine_long;
   const float *shrt_prev = c->prev_window_shape ? a->kbd_short : a->sine_short;
   /* frame geometry: everything below derives from the frame length
    * (1024: 2048/256-point transforms, flat run 448, short hop 128;
    * 960: 1920/240, flat run 420, hop 120) */
   int   L    = (int)a->frame_len;
   int   Ls   = L >> 3;
   int   nl   = L * 2;
   int   ns   = Ls * 2;
   int   flat = (L - Ls) / 2;
   float *buf = a->stage.win;
   int   i;

   if (c->window_sequence != 2)
   {
      /* Keep the old overlap live until the leading half has been
       * windowed in the PCM destination. Only the tail needs scratch. */
      raac_imdct(a, c->coef, out, buf, nl);
      /* first half: window with the previous frame's trailing shape */
      switch (c->window_sequence)
      {
         case 0:  /* only long  */
         case 1:  /* long start */
            for (i = 0; i + 4 <= L; i += 4)
               RAAC_ST(out + i, RAAC_MUL(RAAC_LD(out + i),
                        RAAC_LD(long_prev + i)));
            for (; i < L; i++)
               out[i] = out[i] * long_prev[i];
            break;
         default: /* long stop: zero head, short rise, then a flat
                   * run that the in-place windowing leaves alone   */
            for (i = 0; i < flat; i++)
               out[i] = 0.0f;
            for (i = 0; i < Ls; i++)
               out[flat + i] = out[flat + i] * shrt_prev[i];
            break;
      }
   }
   else
   {
      /* Each short block completes one hop and leaves one for the
       * next block. Only the fifth completed hop straddles the frame
       * boundary. By then the start of the old overlap is consumed. */
      float *tail = buf + ns;
      int w;
      for (i = 0; i < flat; i++)
         out[i] = 0.0f + c->overlap[i];
      memset(tail, 0, (size_t)Ls * sizeof(float));
      for (w = 0; w < 8; w++)
      {
         const float *head = w ? shrt_cur : shrt_prev;
         int start = flat + w * Ls;
         int count = L - start;
         if (count < 0) count = 0;
         if (count > Ls) count = Ls;
         /* The 960-frame mode also uses 128-wide spectral slots. */
         raac_imdct(a, c->coef + w * 128, buf, buf + Ls, ns);
         for (i = 0; i < count; i++)
            out[start + i] = (tail[i] + buf[i] * head[i])
                  + c->overlap[start + i];
         for (; i < Ls; i++)
            c->overlap[start + i - L] = tail[i] + buf[i] * head[i];
         if (w == 7)
            tail = c->overlap + flat;
         for (i = 0; i < Ls; i++)
            tail[i] = 0.0f + buf[Ls + i] * shrt_cur[Ls - 1 - i];
      }
      memset(c->overlap + flat + Ls, 0, (size_t)flat * sizeof(float));
      c->prev_window_shape = c->window_shape;
      return;
   }

   for (i = 0; i + 4 <= L; i += 4)
      RAAC_ST(out + i, RAAC_ADD(RAAC_LD(out + i), RAAC_LD(c->overlap + i)));
   for (; i < L; i++)
      out[i] = out[i] + c->overlap[i];
   /* The old overlap has been consumed. Window the trailing half
    * directly into the next frame's history. */
   if (c->window_sequence == 1)
   {
      memcpy(c->overlap, buf, (size_t)flat * sizeof(float));
      for (i = 0; i < Ls; i++)
         c->overlap[flat + i] = buf[flat + i] * shrt_cur[Ls - 1 - i];
      memset(c->overlap + flat + Ls, 0, (size_t)flat * sizeof(float));
   }
   else
   {
      for (i = 0; i + 4 <= L; i += 4)
         RAAC_ST(c->overlap + i, RAAC_MUL(RAAC_LD(buf + i),
                  RAAC_REV(RAAC_LD(long_cur + L - 4 - i))));
      for (; i < L; i++)
         c->overlap[i] = buf[i] * long_cur[L - 1 - i];
   }
   c->prev_window_shape = c->window_shape;
}

/* ===== element decode ===== */

static int raac_decode_ics(raac_t *a, raac_bits *b, raac_ch *c,
      int common_window)
{
   int       *quant = a->stage.quant;
   raac_pulse pulse;
   int global_gain = (int)raac_getbits(b, 8);
   pulse.pulse_present = 0;
   pulse.number        = 0;
   if (!common_window)
      if (raac_ics_info(a, b, c) < 0)
         return -1;
   if (raac_section_data(a, b, c) < 0)
      return -1;
   if (raac_scale_factor_data(a, b, c, global_gain) < 0)
      return -1;
   if (raac_getbits(b, 1)) /* pulse_data_present */
   {
      if (c->window_sequence == 2)
         return -1;                  /* pulse is long-window only     */
      pulse.pulse_present = 1;
      if (raac_pulse_data(b, &pulse) < 0)
         return -1;
   }
   c->tns_present = (int)raac_getbits(b, 1);
   if (c->tns_present)
      if (raac_tns_data(a, b, c) < 0)
         return -1;
   if (raac_getbits(b, 1)) /* gain_control_data_present     */
      return -1; /* SSR tool: out of scope */
   /* without pulses nothing touches the quantised values: decode the
    * spectrum scaled */
   if (!pulse.pulse_present)
      return raac_spectral_data(a, b, c, quant, c->coef);
   if (raac_spectral_data(a, b, c, quant, NULL) < 0)
      return -1;
   if (pulse.pulse_present)
   {
      const uint16_t *swb = raac_swb_off(a, 0);
      int k, i;
      if (pulse.start_sfb > raac_num_swb(a, 0))
         return -1;
      k = swb[pulse.start_sfb];
      for (i = 0; i < pulse.number; i++)
      {
         k += pulse.offset[i];
         if (k >= RAAC_FRAME)
            return -1;
         if (quant[k] > 0)
            quant[k] += pulse.amp[i];
         else
            quant[k] -= pulse.amp[i];   /* zero takes the negative sign,
                                         * matching deployed decoders   */
      }
   }
   raac_dequant(a, c, quant);
   return 0;
}

/* Decode one individual_channel_stream and reconstruct its spectrum
 * (the caller consumes the element_instance_tag). TNS synthesis is
 * deferred to the frame tail so spectral coupling can be applied on
 * either side of it. Also decodes the coupling channel inside a CCE,
 * which shares this exact syntax. */
static int raac_decode_sce(raac_t *a, raac_bits *b, raac_ch *c)
{
   if (raac_decode_ics(a, b, c, 0) < 0)
      return -1;
   raac_pns(a, c);
   return 0;
}

static int raac_decode_cpe(raac_t *a, raac_bits *b, raac_ch *l, raac_ch *r,
      size_t *right_start)
{
   uint8_t  ms_used[RAAC_MAX_WIN][RAAC_MAX_SFB];
   int      ms_mask = 0;
   int      common;
   common = (int)raac_getbits(b, 1);
   memset(ms_used, 0, sizeof(ms_used));
   if (common)
   {
      if (raac_ics_info(a, b, l) < 0)
         return -1;
      memcpy(&r->window_sequence, &l->window_sequence,
            (char*)&l->band_cb - (char*)&l->window_sequence);
      ms_mask = (int)raac_getbits(b, 2);
      if (ms_mask == 3)
         return -1;
      if (ms_mask == 1)
      {
         int g, k;
         for (g = 0; g < l->num_window_groups; g++)
            for (k = 0; k < l->max_sfb; k++)
               ms_used[g][k] = (uint8_t)raac_getbits(b, 1);
      }
   }
   if (raac_decode_ics(a, b, l, common) < 0)
      return -1;
   if (right_start) *right_start = b->pos;
   if (raac_decode_ics(a, b, r, common) < 0)
      return -1;
   raac_pns(a, l);
   raac_pns(a, r);
   if (common)
      raac_ms_stereo(a, l, r, ms_mask == 2, ms_used);
   raac_intensity(a, l, r, ms_mask == 2, ms_used);
   return 0;
}

/* gain step per coded gain word: 2^(1/8), 2^(1/4), 2^(1/2), 2 */
static const float raac_cce_scale[4] =
{
   1.09050773266525765921f, 1.18920711500272106672f,
   1.41421356237309504880f, 2.0f
};

/* coupling_channel_element (14496-3 4.4.2.2, table 4.8). Parses the
 * target list, the coupling channel's own individual_channel_stream,
 * and the gain element lists. Gain semantics track the reference
 * behaviour of deployed decoders: the first list is unity and sends
 * no bits; per-band lists DPCM-accumulate in the coded domain, a
 * delta of zero keeps the previous band's cached gain, and with
 * gain_element_sign set the accumulated word carries the sign in its
 * LSB with the magnitude above it. */
static int raac_decode_cce(raac_t *a, raac_bits *b, raac_cce *cc)
{
   int   num_gain = 0;
   int   c, g, sfb;
   int   sign, ind_sw;
   float scale;

   ind_sw    = (int)raac_getbits(b, 1);
   cc->point = 2 * ind_sw;
   cc->ntarg = (int)raac_getbits(b, 3) + 1;
   for (c = 0; c < cc->ntarg; c++)
   {
      num_gain++;
      cc->targ_is_cpe[c] = (uint8_t)raac_getbits(b, 1);
      cc->targ_tag[c]    = (uint8_t)raac_getbits(b, 4);
      if (cc->targ_is_cpe[c])
      {
         cc->targ_sel[c] = (uint8_t)raac_getbits(b, 2);
         if (cc->targ_sel[c] == 3)
            num_gain++;
      }
      else
         cc->targ_sel[c] = 2;
   }
   /* cc_domain; independently switched coupling is always applied in
    * the time domain, folding both flags into one coupling point */
   cc->point += (raac_getbits(b, 1) || ind_sw) ? 1 : 0;

   sign  = (int)raac_getbits(b, 1);
   scale = raac_cce_scale[raac_getbits(b, 2)];

   if (raac_decode_sce(a, b, &cc->ch) < 0)
      return -1;

   for (c = 0; c < num_gain; c++)
   {
      int   idx  = 0;
      int   cge  = 1;
      int   gain = 0;
      float gain_cache = 1.0f;
      if (c)
      {
         cge = (cc->point == 3) ? 1 : (int)raac_getbits(b, 1);
         if (cge)
         {
            gain = raac_huff_decode_sf(b, &a->sfh);
            if (gain < 0)
               return -1;
            gain -= 60;
         }
         gain_cache = (float)pow((double)scale, (double)-gain);
      }
      if (cc->point == 3)
         cc->gain[c][0] = gain_cache;
      else
      {
         for (g = 0; g < cc->ch.num_window_groups; g++)
            for (sfb = 0; sfb < cc->ch.max_sfb; sfb++, idx++)
            {
               if (cc->ch.band_cb[g][sfb] == RAAC_CB_ZERO)
                  continue;
               if (!cge)
               {
                  int t = raac_huff_decode_sf(b, &a->sfh);
                  if (t < 0)
                     return -1;
                  t -= 60;
                  if (t)
                  {
                     int s = 1;
                     t = gain += t;
                     if (sign)
                     {
                        s  -= 2 * (t & 1);
                        t >>= 1;
                     }
                     gain_cache = (float)pow((double)scale,
                           (double)-t) * (float)s;
                  }
               }
               cc->gain[c][idx] = gain_cache;
            }
      }
   }
   return b->err ? -1 : 0;
}

/* Spectral-domain coupling: add one gain element list's scaling of
 * the coupling channel into a target channel, walking the coupling
 * channel's own band layout. The layouts are expected to agree; if a
 * hostile stream disagrees the adds still stay inside the frame. */
static void raac_cce_add_spec(const raac_t *a, raac_cce *cc, raac_ch *t,
      int list)
{
   const raac_ch  *c   = &cc->ch;
   const uint16_t *swb = raac_swb_off(a, c->window_sequence == 2);
   int g, idx = 0, win_base = 0;
   for (g = 0; g < c->num_window_groups; g++)
   {
      int glen = c->group_len[g], sfb;
      for (sfb = 0; sfb < c->max_sfb; sfb++, idx++)
      {
         if (c->band_cb[g][sfb] != RAAC_CB_ZERO)
         {
            float gain = cc->gain[list][idx];
            int w;
            for (w = 0; w < glen; w++)
            {
               int base = win_base + w * 128;
               int i;
               for (i = swb[sfb]; i < swb[sfb + 1]; i++)
                  t->coef[base + i] += gain * c->coef[base + i];
            }
         }
      }
      win_base += glen * ((c->window_sequence == 2) ? 128 : 1024);
   }
}

/* Walk one CCE's target list for a decoded element, keeping the gain
 * list index in step with unmatched targets, and apply the coupling
 * at the requested point to the element's channel(s). ch_select: 2
 * couples the first (or only) channel, 1 the second, 0 both from a
 * shared list, 3 both from separate lists. */
static void raac_cce_couple(raac_t *a, raac_cce *cc, int point,
      int is_cpe, int tag, unsigned ch0, float *pcm0, float *pcm1)
{
   int c, index = 0;
   if (!cc->present || cc->point != point)
      return;
   for (c = 0; c < cc->ntarg; c++)
   {
      if ((int)cc->targ_is_cpe[c] == is_cpe && (int)cc->targ_tag[c] == tag)
      {
         if (cc->targ_sel[c] != 1)
         {
            if (point == 3)
            {
               float gain = cc->gain[index][0];
               int i;
               for (i = 0; i < (int)a->frame_len; i++)
                  pcm0[i] += gain * cc->time[i];
            }
            else
               raac_cce_add_spec(a, cc, &a->ch[ch0], index);
            if (cc->targ_sel[c] != 0)
               index++;
         }
         if (cc->targ_sel[c] != 2)
         {
            if (point == 3)
            {
               float gain = cc->gain[index][0];
               int i;
               for (i = 0; i < (int)a->frame_len; i++)
                  pcm1[i] += gain * cc->time[i];
            }
            else
               raac_cce_add_spec(a, cc, &a->ch[ch0 + 1], index);
            index++;
         }
      }
      else
         index += 1 + (cc->targ_sel[c] == 3);
   }
}

/* ===== SBR huffman codebooks (14496-3 tables 4.A.75+): symbol i
 * decodes to i - lav, with lav per book below ===== */

static const uint8_t raac_t_sbr_env_1_5dB_bits[121] = {
   18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
   19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 17, 18,
   16, 17, 18, 17, 16, 16, 16, 16, 15, 14, 14, 13, 13, 12, 11, 10, 9, 8, 7,
   6, 5, 4, 3, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 13, 14, 14, 15, 16, 17, 16,
   19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
   19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
   19, 19, 19, 19, 19, 19, 19, 19
};

static const uint32_t raac_t_sbr_env_1_5dB_code[121] = {
   0x3ffd6, 0x3ffd7, 0x3ffd8, 0x3ffd9, 0x3ffda, 0x3ffdb, 0x7ffb8, 0x7ffb9,
   0x7ffba, 0x7ffbb, 0x7ffbc, 0x7ffbd, 0x7ffbe, 0x7ffbf, 0x7ffc0, 0x7ffc1,
   0x7ffc2, 0x7ffc3, 0x7ffc4, 0x7ffc5, 0x7ffc6, 0x7ffc7, 0x7ffc8, 0x7ffc9,
   0x7ffca, 0x7ffcb, 0x7ffcc, 0x7ffcd, 0x7ffce, 0x7ffcf, 0x7ffd0, 0x7ffd1,
   0x7ffd2, 0x7ffd3, 0x1ffe6, 0x3ffd4, 0x0fff0, 0x1ffe9, 0x3ffd5, 0x1ffe7,
   0x0fff1, 0x0ffec, 0x0ffed, 0x0ffee, 0x07ff4, 0x03ff9, 0x03ff7, 0x01ffa,
   0x01ff9, 0x00ffb, 0x007fc, 0x003fc, 0x001fd, 0x000fd, 0x0007d, 0x0003d,
   0x0001d, 0x0000d, 0x00005, 0x00001, 0x00000, 0x00004, 0x0000c, 0x0001c,
   0x0003c, 0x0007c, 0x000fc, 0x001fc, 0x003fd, 0x00ffa, 0x01ff8, 0x03ff6,
   0x03ff8, 0x07ff5, 0x0ffef, 0x1ffe8, 0x0fff2, 0x7ffd4, 0x7ffd5, 0x7ffd6,
   0x7ffd7, 0x7ffd8, 0x7ffd9, 0x7ffda, 0x7ffdb, 0x7ffdc, 0x7ffdd, 0x7ffde,
   0x7ffdf, 0x7ffe0, 0x7ffe1, 0x7ffe2, 0x7ffe3, 0x7ffe4, 0x7ffe5, 0x7ffe6,
   0x7ffe7, 0x7ffe8, 0x7ffe9, 0x7ffea, 0x7ffeb, 0x7ffec, 0x7ffed, 0x7ffee,
   0x7ffef, 0x7fff0, 0x7fff1, 0x7fff2, 0x7fff3, 0x7fff4, 0x7fff5, 0x7fff6,
   0x7fff7, 0x7fff8, 0x7fff9, 0x7fffa, 0x7fffb, 0x7fffc, 0x7fffd, 0x7fffe,
   0x7ffff
};

static const uint8_t raac_f_sbr_env_1_5dB_bits[121] = {
   19, 19, 20, 20, 20, 20, 20, 20, 20, 19, 20, 20, 20, 20, 19, 20, 19, 19,
   20, 18, 20, 20, 20, 19, 20, 20, 20, 19, 20, 19, 18, 19, 18, 18, 17, 18,
   17, 17, 17, 16, 16, 16, 15, 15, 14, 13, 13, 12, 12, 11, 10, 9, 9, 8, 7, 6,
   5, 4, 3, 2, 2, 3, 4, 5, 6, 8, 8, 9, 10, 11, 11, 11, 12, 12, 13, 13, 14,
   14, 16, 16, 17, 17, 18, 18, 18, 18, 18, 18, 18, 20, 19, 20, 20, 20, 20,
   20, 20, 19, 20, 20, 20, 20, 19, 20, 18, 20, 20, 19, 19, 20, 20, 20, 20,
   20, 20, 20, 20, 20, 20, 20, 20
};

static const uint32_t raac_f_sbr_env_1_5dB_code[121] = {
   0x7ffe7, 0x7ffe8, 0xfffd2, 0xfffd3, 0xfffd4, 0xfffd5, 0xfffd6, 0xfffd7,
   0xfffd8, 0x7ffda, 0xfffd9, 0xfffda, 0xfffdb, 0xfffdc, 0x7ffdb, 0xfffdd,
   0x7ffdc, 0x7ffdd, 0xfffde, 0x3ffe4, 0xfffdf, 0xfffe0, 0xfffe1, 0x7ffde,
   0xfffe2, 0xfffe3, 0xfffe4, 0x7ffdf, 0xfffe5, 0x7ffe0, 0x3ffe8, 0x7ffe1,
   0x3ffe0, 0x3ffe9, 0x1ffef, 0x3ffe5, 0x1ffec, 0x1ffed, 0x1ffee, 0x0fff4,
   0x0fff3, 0x0fff0, 0x07ff7, 0x07ff6, 0x03ffa, 0x01ffa, 0x01ff9, 0x00ffa,
   0x00ff8, 0x007f9, 0x003fb, 0x001fc, 0x001fa, 0x000fb, 0x0007c, 0x0003c,
   0x0001c, 0x0000c, 0x00005, 0x00001, 0x00000, 0x00004, 0x0000d, 0x0001d,
   0x0003d, 0x000fa, 0x000fc, 0x001fb, 0x003fa, 0x007f8, 0x007fa, 0x007fb,
   0x00ff9, 0x00ffb, 0x01ff8, 0x01ffb, 0x03ff8, 0x03ff9, 0x0fff1, 0x0fff2,
   0x1ffea, 0x1ffeb, 0x3ffe1, 0x3ffe2, 0x3ffea, 0x3ffe3, 0x3ffe6, 0x3ffe7,
   0x3ffeb, 0xfffe6, 0x7ffe2, 0xfffe7, 0xfffe8, 0xfffe9, 0xfffea, 0xfffeb,
   0xfffec, 0x7ffe3, 0xfffed, 0xfffee, 0xfffef, 0xffff0, 0x7ffe4, 0xffff1,
   0x3ffec, 0xffff2, 0xffff3, 0x7ffe5, 0x7ffe6, 0xffff4, 0xffff5, 0xffff6,
   0xffff7, 0xffff8, 0xffff9, 0xffffa, 0xffffb, 0xffffc, 0xffffd, 0xffffe,
   0xfffff
};

static const uint8_t raac_t_sbr_env_bal_1_5dB_bits[49] = {
   16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
   12, 11, 9, 7, 5, 3, 1, 2, 4, 6, 8, 11, 12, 15, 16, 16, 16, 16, 16, 16, 16,
   17, 17, 17, 17, 17, 17, 17, 17, 17, 17
};

static const uint32_t raac_t_sbr_env_bal_1_5dB_code[49] = {
   0x0ffe4, 0x0ffe5, 0x0ffe6, 0x0ffe7, 0x0ffe8, 0x0ffe9, 0x0ffea, 0x0ffeb,
   0x0ffec, 0x0ffed, 0x0ffee, 0x0ffef, 0x0fff0, 0x0fff1, 0x0fff2, 0x0fff3,
   0x0fff4, 0x0ffe2, 0x00ffc, 0x007fc, 0x001fe, 0x0007e, 0x0001e, 0x00006,
   0x00000, 0x00002, 0x0000e, 0x0003e, 0x000fe, 0x007fd, 0x00ffd, 0x07ff0,
   0x0ffe3, 0x0fff5, 0x0fff6, 0x0fff7, 0x0fff8, 0x0fff9, 0x0fffa, 0x1fff6,
   0x1fff7, 0x1fff8, 0x1fff9, 0x1fffa, 0x1fffb, 0x1fffc, 0x1fffd, 0x1fffe,
   0x1ffff
};

static const uint8_t raac_f_sbr_env_bal_1_5dB_bits[49] = {
   18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 16, 17, 14,
   11, 11, 8, 7, 4, 2, 1, 3, 5, 6, 9, 11, 12, 15, 16, 18, 18, 18, 18, 18, 18,
   18, 18, 18, 18, 18, 18, 18, 18, 19, 19
};

static const uint32_t raac_f_sbr_env_bal_1_5dB_code[49] = {
   0x3ffe2, 0x3ffe3, 0x3ffe4, 0x3ffe5, 0x3ffe6, 0x3ffe7, 0x3ffe8, 0x3ffe9,
   0x3ffea, 0x3ffeb, 0x3ffec, 0x3ffed, 0x3ffee, 0x3ffef, 0x3fff0, 0x0fff7,
   0x1fff0, 0x03ffc, 0x007fe, 0x007fc, 0x000fe, 0x0007e, 0x0000e, 0x00002,
   0x00000, 0x00006, 0x0001e, 0x0003e, 0x001fe, 0x007fd, 0x00ffe, 0x07ffa,
   0x0fff6, 0x3fff1, 0x3fff2, 0x3fff3, 0x3fff4, 0x3fff5, 0x3fff6, 0x3fff7,
   0x3fff8, 0x3fff9, 0x3fffa, 0x3fffb, 0x3fffc, 0x3fffd, 0x3fffe, 0x7fffe,
   0x7ffff
};

static const uint8_t raac_t_sbr_env_3_0dB_bits[63] = {
   18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 17,
   16, 16, 16, 14, 14, 14, 13, 12, 11, 8, 6, 4, 2, 1, 3, 5, 7, 9, 11, 13, 14,
   14, 15, 16, 17, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
   19, 19, 19, 19, 19, 19
};

static const uint32_t raac_t_sbr_env_3_0dB_code[63] = {
   0x3ffed, 0x3ffee, 0x7ffde, 0x7ffdf, 0x7ffe0, 0x7ffe1, 0x7ffe2, 0x7ffe3,
   0x7ffe4, 0x7ffe5, 0x7ffe6, 0x7ffe7, 0x7ffe8, 0x7ffe9, 0x7ffea, 0x7ffeb,
   0x7ffec, 0x1fff4, 0x0fff7, 0x0fff9, 0x0fff8, 0x03ffb, 0x03ffa, 0x03ff8,
   0x01ffa, 0x00ffc, 0x007fc, 0x000fe, 0x0003e, 0x0000e, 0x00002, 0x00000,
   0x00006, 0x0001e, 0x0007e, 0x001fe, 0x007fd, 0x01ffb, 0x03ff9, 0x03ffc,
   0x07ffa, 0x0fff6, 0x1fff5, 0x3ffec, 0x7ffed, 0x7ffee, 0x7ffef, 0x7fff0,
   0x7fff1, 0x7fff2, 0x7fff3, 0x7fff4, 0x7fff5, 0x7fff6, 0x7fff7, 0x7fff8,
   0x7fff9, 0x7fffa, 0x7fffb, 0x7fffc, 0x7fffd, 0x7fffe, 0x7ffff
};

static const uint8_t raac_f_sbr_env_3_0dB_bits[63] = {
   20, 20, 20, 20, 20, 20, 20, 18, 19, 19, 19, 19, 18, 18, 20, 19, 17, 18,
   17, 16, 16, 15, 14, 12, 11, 10, 9, 8, 6, 4, 2, 1, 3, 5, 8, 9, 10, 11, 12,
   13, 14, 15, 15, 16, 16, 17, 17, 18, 18, 18, 20, 19, 19, 19, 20, 19, 19,
   20, 20, 20, 20, 20, 20
};

static const uint32_t raac_f_sbr_env_3_0dB_code[63] = {
   0xffff0, 0xffff1, 0xffff2, 0xffff3, 0xffff4, 0xffff5, 0xffff6, 0x3fff3,
   0x7fff5, 0x7ffee, 0x7ffef, 0x7fff6, 0x3fff4, 0x3fff2, 0xffff7, 0x7fff0,
   0x1fff5, 0x3fff0, 0x1fff4, 0x0fff7, 0x0fff6, 0x07ff8, 0x03ffb, 0x00ffd,
   0x007fd, 0x003fd, 0x001fd, 0x000fd, 0x0003e, 0x0000e, 0x00002, 0x00000,
   0x00006, 0x0001e, 0x000fc, 0x001fc, 0x003fc, 0x007fc, 0x00ffc, 0x01ffc,
   0x03ffa, 0x07ff9, 0x07ffa, 0x0fff8, 0x0fff9, 0x1fff6, 0x1fff7, 0x3fff5,
   0x3fff6, 0x3fff1, 0xffff8, 0x7fff1, 0x7fff2, 0x7fff3, 0xffff9, 0x7fff7,
   0x7fff4, 0xffffa, 0xffffb, 0xffffc, 0xffffd, 0xffffe, 0xfffff
};

static const uint8_t raac_t_sbr_env_bal_3_0dB_bits[25] = {
   13, 13, 13, 13, 13, 13, 13, 12, 8, 7, 4, 3, 1, 2, 5, 6, 9, 13, 13, 13, 13,
   13, 13, 14, 14
};

static const uint32_t raac_t_sbr_env_bal_3_0dB_code[25] = {
   0x1ff2, 0x1ff3, 0x1ff4, 0x1ff5, 0x1ff6, 0x1ff7, 0x1ff8, 0x0ff8, 0x00fe,
   0x007e, 0x000e, 0x0006, 0x0000, 0x0002, 0x001e, 0x003e, 0x01fe, 0x1ff9,
   0x1ffa, 0x1ffb, 0x1ffc, 0x1ffd, 0x1ffe, 0x3ffe, 0x3fff
};

static const uint8_t raac_f_sbr_env_bal_3_0dB_bits[25] = {
   13, 13, 13, 13, 13, 14, 14, 11, 8, 7, 4, 2, 1, 3, 5, 6, 9, 12, 13, 14, 14,
   14, 14, 14, 14
};

static const uint32_t raac_f_sbr_env_bal_3_0dB_code[25] = {
   0x1ff7, 0x1ff8, 0x1ff9, 0x1ffa, 0x1ffb, 0x3ff8, 0x3ff9, 0x07fc, 0x00fe,
   0x007e, 0x000e, 0x0002, 0x0000, 0x0006, 0x001e, 0x003e, 0x01fe, 0x0ffa,
   0x1ff6, 0x3ffa, 0x3ffb, 0x3ffc, 0x3ffd, 0x3ffe, 0x3fff
};

static const uint8_t raac_t_sbr_noise_3_0dB_bits[63] = {
   13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
   13, 13, 13, 13, 13, 13, 13, 13, 11, 8, 6, 4, 3, 1, 2, 5, 8, 10, 13, 13,
   13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
   13, 13, 13, 13, 13, 14, 14
};

static const uint32_t raac_t_sbr_noise_3_0dB_code[63] = {
   0x1fce, 0x1fcf, 0x1fd0, 0x1fd1, 0x1fd2, 0x1fd3, 0x1fd4, 0x1fd5, 0x1fd6,
   0x1fd7, 0x1fd8, 0x1fd9, 0x1fda, 0x1fdb, 0x1fdc, 0x1fdd, 0x1fde, 0x1fdf,
   0x1fe0, 0x1fe1, 0x1fe2, 0x1fe3, 0x1fe4, 0x1fe5, 0x1fe6, 0x1fe7, 0x07f2,
   0x00fd, 0x003e, 0x000e, 0x0006, 0x0000, 0x0002, 0x001e, 0x00fc, 0x03f8,
   0x1fcc, 0x1fe8, 0x1fe9, 0x1fea, 0x1feb, 0x1fec, 0x1fcd, 0x1fed, 0x1fee,
   0x1fef, 0x1ff0, 0x1ff1, 0x1ff2, 0x1ff3, 0x1ff4, 0x1ff5, 0x1ff6, 0x1ff7,
   0x1ff8, 0x1ff9, 0x1ffa, 0x1ffb, 0x1ffc, 0x1ffd, 0x1ffe, 0x3ffe, 0x3fff
};

static const uint8_t raac_t_sbr_noise_bal_3_0dB_bits[25] = {
   8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 5, 2, 1, 3, 6, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8
};

static const uint32_t raac_t_sbr_noise_bal_3_0dB_code[25] = {
   0xec, 0xed, 0xee, 0xef, 0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0x1c, 0x02,
   0x00, 0x06, 0x3a, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe,
   0xff
};

/* largest absolute value per book, in table order: decoded symbol i
 * means value i - lav */
static const int raac_sbr_lav[10] =
{
   60, 60, 24, 24, 31, 31, 12, 12, 31, 12
};

/* the ten books in lav order; codes reach 19 bits so these decode
 * by a length-walking scan rather than the 16-bit fast tables - SBR
 * side data is a couple hundred symbols per frame at most */
typedef struct
{
   const uint32_t *code;
   const uint8_t  *bits;
   int             n;
} raac_sbr_book;

static const raac_sbr_book raac_sbr_books[10] =
{
   { raac_t_sbr_env_1_5dB_code,       raac_t_sbr_env_1_5dB_bits,       121 },
   { raac_f_sbr_env_1_5dB_code,       raac_f_sbr_env_1_5dB_bits,       121 },
   { raac_t_sbr_env_bal_1_5dB_code,   raac_t_sbr_env_bal_1_5dB_bits,    49 },
   { raac_f_sbr_env_bal_1_5dB_code,   raac_f_sbr_env_bal_1_5dB_bits,    49 },
   { raac_t_sbr_env_3_0dB_code,       raac_t_sbr_env_3_0dB_bits,        63 },
   { raac_f_sbr_env_3_0dB_code,       raac_f_sbr_env_3_0dB_bits,        63 },
   { raac_t_sbr_env_bal_3_0dB_code,   raac_t_sbr_env_bal_3_0dB_bits,    25 },
   { raac_f_sbr_env_bal_3_0dB_code,   raac_f_sbr_env_bal_3_0dB_bits,    25 },
   { raac_t_sbr_noise_3_0dB_code,     raac_t_sbr_noise_3_0dB_bits,      63 },
   { raac_t_sbr_noise_bal_3_0dB_code, raac_t_sbr_noise_bal_3_0dB_bits,  25 }
};

static int raac_sbr_huff(raac_bits *b, const raac_sbr_book *h)
{
   uint32_t acc = 0;
   unsigned len = 0;
   while (len < 24 && !b->err)
   {
      int i;
      acc = (acc << 1) | raac_getbits(b, 1);
      len++;
      for (i = 0; i < h->n; i++)
         if (h->bits[i] == len && h->code[i] == acc)
            return i;
   }
   return -1;
}

/* QMF subband offsets of the start-frequency index, by SBR rate
 * class (16000 / 22050 / 24000 / 32000 / 44100-64000 / above) */
static const int8_t raac_sbr_offset[6][16] =
{
   { -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2,  3,  4,  5,  6,  7 },
   { -5, -4, -3, -2, -1,  0,  1,  2, 3, 4, 5,  6,  7,  9, 11, 13 },
   { -5, -3, -2, -1,  0,  1,  2,  3, 4, 5, 6,  7,  9, 11, 13, 16 },
   { -6, -4, -2, -1,  0,  1,  2,  3, 4, 5, 6,  7,  9, 11, 13, 16 },
   { -4, -2, -1,  0,  1,  2,  3,  4, 5, 6, 7,  9, 11, 13, 16, 20 },
   { -2, -1,  0,  1,  2,  3,  4,  5, 6, 7, 9, 11, 13, 16, 20, 24 }
};

static void raac_sbr_turnoff(raac_sbr *s)
{
   s->start = 0;
}

static int raac_sbr_cmp_u16(const void *a, const void *b)
{
   return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static int raac_sbr_cmp_s16(const void *a, const void *b)
{
   return (int)*(const int16_t *)a - (int)*(const int16_t *)b;
}

/* geometric band split with cumulative rounding, per the reference
 * float implementation of the spec's band helper */
static void raac_sbr_make_bands(int16_t *bands, int start, int stop,
      int num_bands)
{
   int    k, previous, present;
   double base, prod;
   base     = pow((double)stop / start, 1.0 / num_bands);
   prod     = start;
   previous = start;
   for (k = 0; k < num_bands - 1; k++)
   {
      prod    *= base;
      present  = (int)floor(prod + 0.5);
      bands[k] = (int16_t)(present - previous);
      previous = present;
   }
   bands[num_bands - 1] = (int16_t)(stop - previous);
}

static int raac_sbr_in_table(const int16_t *table, int n, int needle)
{
   int i;
   for (i = 0; i < n; i++)
      if (table[i] == needle)
         return 1;
   return 0;
}

/* limiter band table: low-resolution borders merged with patch
 * borders, thinned to the signalled limiter density */
static void raac_sbr_make_f_tablelim(raac_sbr *s)
{
   int k;
   if (s->bs_limiter_bands > 0)
   {
      static const double warped[3] =
      {
         1.32715174233856803909, /* 2^(0.49/1.2) */
         1.18509277094158210129, /* 2^(0.49/2)   */
         1.11987160404675912501  /* 2^(0.49/3)   */
      };
      double    dens = warped[s->bs_limiter_bands - 1];
      int16_t   patch_borders[7];
      uint16_t *in  = s->f_tablelim + 1;
      uint16_t *out = s->f_tablelim;
      patch_borders[0] = (int16_t)s->kx[1];
      for (k = 1; k <= s->num_patches; k++)
         patch_borders[k] = (int16_t)(patch_borders[k - 1] +
               s->patch_num_subbands[k - 1]);
      memcpy(s->f_tablelim, s->f_tablelow,
            (size_t)(s->n[0] + 1) * sizeof(uint16_t));
      if (s->num_patches > 1)
      {
         for (k = 0; k < s->num_patches - 1; k++)
            s->f_tablelim[s->n[0] + 1 + k] = (uint16_t)patch_borders[k + 1];
      }
      qsort(s->f_tablelim, (size_t)(s->num_patches + s->n[0]),
            sizeof(uint16_t), raac_sbr_cmp_u16);
      s->n_lim = s->n[0] + s->num_patches - 1;
      while (out < s->f_tablelim + s->n_lim)
      {
         if ((double)*in >= *out * dens)
            *++out = *in++;
         else if (*in == *out ||
               !raac_sbr_in_table(patch_borders, s->num_patches + 1, *in))
         {
            in++;
            s->n_lim--;
         }
         else if (!raac_sbr_in_table(patch_borders, s->num_patches + 1, *out))
         {
            *out = *in++;
            s->n_lim--;
         }
         else
            *++out = *in++;
      }
   }
   else
   {
      s->f_tablelim[0] = s->f_tablelow[0];
      s->f_tablelim[1] = s->f_tablelow[s->n[0]];
      s->n_lim         = 1;
   }
}

/* master frequency band table (14496-3 4.6.18.3.2) */
static int raac_sbr_make_f_master(raac_sbr *s)
{
   unsigned      start_min, stop_min;
   unsigned      max_qmf_subbands;
   int           k;
   const int8_t *offs;
   unsigned      temp;
   int16_t       stop_dk[13];

   switch (s->sample_rate)
   {
      case 16000: offs = raac_sbr_offset[0]; break;
      case 22050: offs = raac_sbr_offset[1]; break;
      case 24000: offs = raac_sbr_offset[2]; break;
      case 32000: offs = raac_sbr_offset[3]; break;
      case 44100: case 48000: case 64000:
         offs = raac_sbr_offset[4]; break;
      case 88200: case 96000: case 128000: case 176400: case 192000:
         offs = raac_sbr_offset[5]; break;
      default:
         return -1;
   }
   if (s->sample_rate < 32000)
      temp = 3000;
   else if (s->sample_rate < 64000)
      temp = 4000;
   else
      temp = 5000;
   start_min = ((temp << 7) + (s->sample_rate >> 1)) / s->sample_rate;
   stop_min  = ((temp << 8) + (s->sample_rate >> 1)) / s->sample_rate;

   s->k0 = (int)start_min + offs[s->bs_start_freq];

   if (s->bs_stop_freq < 14)
   {
      s->k2 = (int)stop_min;
      raac_sbr_make_bands(stop_dk, (int)stop_min, 64, 13);
      qsort(stop_dk, 13, sizeof(int16_t), raac_sbr_cmp_s16);
      for (k = 0; k < s->bs_stop_freq; k++)
         s->k2 += stop_dk[k];
   }
   else if (s->bs_stop_freq == 14)
      s->k2 = 2 * s->k0;
   else
      s->k2 = 3 * s->k0;
   if (s->k2 > 64)
      s->k2 = 64;

   if (s->sample_rate <= 32000)
      max_qmf_subbands = 48;
   else if (s->sample_rate == 44100)
      max_qmf_subbands = 35;
   else
      max_qmf_subbands = 32;
   if (s->k0 < 0 || (unsigned)(s->k2 - s->k0) > max_qmf_subbands)
      return -1;

   if (!s->bs_freq_scale)
   {
      int dk = s->bs_alter_scale + 1;
      int k2diff;
      s->n_master = ((s->k2 - s->k0 + (dk & 2)) >> dk) << 1;
      if (s->n_master <= 0 || s->n_master > 48 ||
            s->bs_xover_band >= s->n_master)
         return -1;
      for (k = 1; k <= s->n_master; k++)
         s->f_master[k] = (uint16_t)dk;
      k2diff = s->k2 - s->k0 - s->n_master * dk;
      if (k2diff < 0)
      {
         s->f_master[1]--;
         s->f_master[2] = (uint16_t)(s->f_master[2] - (k2diff < -1));
      }
      else if (k2diff)
         s->f_master[s->n_master]++;
      s->f_master[0] = (uint16_t)s->k0;
      for (k = 1; k <= s->n_master; k++)
         s->f_master[k] = (uint16_t)(s->f_master[k] + s->f_master[k - 1]);
   }
   else
   {
      int     half_bands = 7 - s->bs_freq_scale;
      int     two_regions, num_bands_0;
      int     vdk0_max, vdk1_min;
      int16_t vk0[49];
      if (49 * s->k2 > 110 * s->k0)
      {
         two_regions = 1;
         s->k1       = 2 * s->k0;
      }
      else
      {
         two_regions = 0;
         s->k1       = s->k2;
      }
      num_bands_0 = (int)floor(half_bands *
            (log((double)s->k1 / s->k0) / log(2.0)) + 0.5) * 2;
      if (num_bands_0 <= 0 || num_bands_0 > 48)
         return -1;
      vk0[0] = 0;
      raac_sbr_make_bands(vk0 + 1, s->k0, s->k1, num_bands_0);
      qsort(vk0 + 1, (size_t)num_bands_0, sizeof(int16_t),
            raac_sbr_cmp_s16);
      vdk0_max = vk0[num_bands_0];
      vk0[0]   = (int16_t)s->k0;
      for (k = 1; k <= num_bands_0; k++)
      {
         if (vk0[k] <= 0)
            return -1;
         vk0[k] = (int16_t)(vk0[k] + vk0[k - 1]);
      }
      if (two_regions)
      {
         int16_t vk1[49];
         double  invwarp = s->bs_alter_scale ? (1.0 / 1.3) : 1.0;
         int     num_bands_1 = (int)floor(half_bands * invwarp *
               (log((double)s->k2 / s->k1) / log(2.0)) + 0.5) * 2;
         if (num_bands_1 < 0 || num_bands_0 + num_bands_1 > 48)
            return -1;
         raac_sbr_make_bands(vk1 + 1, s->k1, s->k2, num_bands_1);
         vdk1_min = vk1[1];
         for (k = 2; k <= num_bands_1; k++)
            if (vk1[k] < vdk1_min)
               vdk1_min = vk1[k];
         if (vdk1_min < vdk0_max)
         {
            int change;
            qsort(vk1 + 1, (size_t)num_bands_1, sizeof(int16_t),
                  raac_sbr_cmp_s16);
            change = vdk0_max - vk1[1];
            if (change > (vk1[num_bands_1] - vk1[1]) >> 1)
               change = (vk1[num_bands_1] - vk1[1]) >> 1;
            vk1[1]           = (int16_t)(vk1[1] + change);
            vk1[num_bands_1] = (int16_t)(vk1[num_bands_1] - change);
         }
         qsort(vk1 + 1, (size_t)num_bands_1, sizeof(int16_t),
               raac_sbr_cmp_s16);
         vk1[0] = (int16_t)s->k1;
         for (k = 1; k <= num_bands_1; k++)
         {
            if (vk1[k] <= 0)
               return -1;
            vk1[k] = (int16_t)(vk1[k] + vk1[k - 1]);
         }
         s->n_master = num_bands_0 + num_bands_1;
         if (s->bs_xover_band >= s->n_master)
            return -1;
         for (k = 0; k <= num_bands_0; k++)
            s->f_master[k] = (uint16_t)vk0[k];
         for (k = 1; k <= num_bands_1; k++)
            s->f_master[num_bands_0 + k] = (uint16_t)vk1[k];
      }
      else
      {
         s->n_master = num_bands_0;
         if (s->bs_xover_band >= s->n_master)
            return -1;
         for (k = 0; k <= num_bands_0; k++)
            s->f_master[k] = (uint16_t)vk0[k];
      }
   }
   return 0;
}

/* patch construction (14496-3 4.6.18.6.3) */
static int raac_sbr_calc_patches(raac_sbr *s)
{
   int i, k, sb = 0;
   int msb     = s->k0;
   int usb     = s->kx[1];
   int goal_sb = (int)(((1000u << 11) + (s->sample_rate >> 1)) /
         s->sample_rate);

   s->num_patches = 0;
   if (goal_sb < s->kx[1] + s->m[1])
   {
      for (k = 0; s->f_master[k] < goal_sb; k++) ;
   }
   else
      k = s->n_master;

   do
   {
      int odd = 0;
      for (i = k; i == k || sb > (s->k0 - 1 + msb - odd); i--)
      {
         sb  = s->f_master[i];
         odd = (sb + s->k0) & 1;
      }
      if (s->num_patches > 5)
         return -1;
      s->patch_num_subbands[s->num_patches] =
            (uint8_t)((sb - usb) > 0 ? (sb - usb) : 0);
      s->patch_start_subband[s->num_patches] =
            (uint8_t)(s->k0 - odd - s->patch_num_subbands[s->num_patches]);
      if (s->patch_num_subbands[s->num_patches] > 0)
      {
         usb = sb;
         msb = sb;
         s->num_patches++;
      }
      else
         msb = s->kx[1];
      if (s->f_master[k] - sb < 3)
         k = s->n_master;
   } while (sb != s->kx[1] + s->m[1]);

   if (s->num_patches > 1 &&
         s->patch_num_subbands[s->num_patches - 1] < 3)
      s->num_patches--;
   return 0;
}

/* derived tables: high/low resolution, noise floor and limiter bands
 * (14496-3 4.6.18.3.2.2) */
static int raac_sbr_make_f_derived(raac_sbr *s)
{
   int k, temp;
   s->n[1] = s->n_master - s->bs_xover_band;
   s->n[0] = (s->n[1] + 1) >> 1;
   memcpy(s->f_tablehigh, &s->f_master[s->bs_xover_band],
         (size_t)(s->n[1] + 1) * sizeof(uint16_t));
   s->m[1]  = s->f_tablehigh[s->n[1]] - s->f_tablehigh[0];
   s->kx[1] = s->f_tablehigh[0];
   if (s->kx[1] + s->m[1] > 64 || s->kx[1] > 32)
      return -1;
   s->f_tablelow[0] = s->f_tablehigh[0];
   temp = s->n[1] & 1;
   for (k = 1; k <= s->n[0]; k++)
      s->f_tablelow[k] = s->f_tablehigh[2 * k - temp];
   temp = (int)floor(s->bs_noise_bands *
         (log((double)s->k2 / s->kx[1]) / log(2.0)) + 0.5);
   s->n_q = temp < 1 ? 1 : temp;
   if (s->n_q > 5)
      return -1;
   s->f_tablenoise[0] = s->f_tablelow[0];
   temp = 0;
   for (k = 1; k <= s->n_q; k++)
   {
      temp += (s->n[0] - temp) / (s->n_q + 1 - k);
      s->f_tablenoise[k] = s->f_tablelow[temp];
   }
   if (raac_sbr_calc_patches(s) < 0)
      return -1;
   raac_sbr_make_f_tablelim(s);
   return 0;
}


/* Half of the 128-point IMDCT for the QMF transforms: the middle
 * half of the full transform, computed with the same 32-point-FFT
 * factorization as the main filterbank. out[j] = scale * sum_k
 * in[k] * cos(pi/256 * (2j+129) * (2k+1)). */
static void raac_imdct_half128(raac_t *a, const float in[64],
      float out[64], float scale)
{
   float *fre = a->fft_input, *fim = fre + RAAC_FRAME / 2;
   int    k;
   for (k = 0; k < 32; k++)
   {
      float xr = in[2 * k], xi = in[63 - 2 * k];
      float pr = a->tw32_re[k], pi_ = a->tw32_im[k];
      fre[k] = xr * pr - xi * pi_;
      fim[k] = xr * pi_ + xi * pr;
   }
   raac_fft(a, fre, fim, a->fft2_re, a->fft2_im, 32);
   fre = a->fft2_re;
   fim = a->fft2_im;
   for (k = 0; k < 32; k++)
   {
      float qr = a->tw32_re[32 + k], qi = a->tw32_im[32 + k];
      float yr = fre[k] * qr - fim[k] * qi;
      float yi = fre[k] * qi + fim[k] * qr;
      /* The middle half is the negated, reversed DCT-IV result. */
      out[2 * k]      =  yi * scale;
      out[63 - 2 * k] = -yr * scale;
   }
}

static INLINE raac_v raac_qmf_window4(const float *x, int i)
{
   raac_v w = RAAC_EVEN(RAAC_LD(raac_qmf_window + 2 * i),
         RAAC_LD(raac_qmf_window + 2 * i + 4));
   return RAAC_MUL(w, RAAC_REV(RAAC_LD(x + 316 - i)));
}

/* one slot of the 32-band analysis QMF over the core signal
 * (14496-3 4.6.18.4): 32 fresh time samples in, one complex
 * subband vector out */
static void raac_qmf_analysis_slot(raac_t *a, raac_qmf_ch *c,
      const float *in32, float Wr[32], float Wi[32])
{
   float *z   = a->stage.analysis.z;
   float *z64 = a->stage.analysis.z64;
   float *m   = a->stage.analysis.m;
   int    k;
   float *x;
   if (c->xring == RAAC_QMF_RING)
   {
      memmove(c->x, c->x + 32 * RAAC_QMF_RING, sizeof(float) * 288);
      c->xring = 0;
   }
   x = c->x + 32 * c->xring++;
   memcpy(x + 288, in32, sizeof(float) * 32);
   /* Fold the five windowed vectors directly, keeping the original
    * addition order without materialising all 320 products. */
   for (k = 0; k < 64; k += 4)
   {
      raac_v lo = RAAC_ADD(raac_qmf_window4(x, k), raac_qmf_window4(x, k + 64));
      raac_v hi = RAAC_ADD(raac_qmf_window4(x, k + 128), raac_qmf_window4(x, k + 192));
      RAAC_ST(z + k, RAAC_ADD(RAAC_ADD(lo, hi), raac_qmf_window4(x, k + 256)));
   }
   z64[0] = z[0];
   for (k = 1; k < 32; k++)
   {
      z64[2 * k - 1] =  z[k];
      z64[2 * k]     = -z[64 - k];
   }
   z64[63] = z[32];
   raac_imdct_half128(a, z64, m, -2.0f);
   for (k = 0; k < 32; k++)
   {
      Wr[k] = -m[63 - k];
      Wi[k] =  m[k];
   }
}

/* one slot of the 64-band synthesis QMF (14496-3 4.6.18.4): one
 * complex subband vector in, 64 output samples at the doubled rate */
static void raac_qmf_synthesis_slot(raac_t *a, raac_qmf_ch *c,
      const float Xr[64], const float Xi[64], float out64[64])
{
   static const uint16_t vo[10] =
      { 0, 192, 256, 448, 512, 704, 768, 960, 1024, 1216 };
   float *xim = a->stage.synthesis.xim;
   float *m0  = a->stage.synthesis.m0;
   float *m1  = a->stage.synthesis.m1;
   int    n, j;
   float *v;
   if (c->vring == RAAC_QMF_RING)
   {
      memmove(c->v + 128 * RAAC_QMF_RING, c->v, sizeof(float) * (1280 - 128));
      c->vring = 0;
   }
   v = c->v + 128 * (RAAC_QMF_RING - 1 - c->vring++);
   for (n = 0; n < 64; n++)
      xim[n] = (n & 1) ? -Xi[n] : Xi[n];
   raac_imdct_half128(a, Xr, m0, 1.0f / 64.0f);
   raac_imdct_half128(a, xim, m1, 1.0f / 64.0f);
   for (n = 0; n < 64; n++)
   {
      v[n]       = -m0[63 - n] + m1[n];
      v[127 - n] =  m0[63 - n] + m1[n];
   }
   /* out[n] = sum over j of v[n + vo[j]] * window[n + 64j], four n at
    * a time */
   for (n = 0; n < 64; n += 4)
   {
      raac_v acc = RAAC_MUL(RAAC_LD(v + n), RAAC_LD(raac_qmf_window + n));
      for (j = 1; j < 10; j++)
         acc = RAAC_ADD(acc, RAAC_MUL(RAAC_LD(v + n + vo[j]),
                  RAAC_LD(raac_qmf_window + n + 64 * j)));
      RAAC_ST(out64 + n, acc);
   }
}


/* three-lag complex autocovariance over one band's slots, packed the
 * way the covariance solution below consumes it */
static void raac_sbr_autocorr(float x[40][2], float phi[3][2][2],
      int lag)
{
   int   i;
   float real_sum = 0.0f;
   float imag_sum = 0.0f;
   if (lag)
   {
      for (i = 1; i < 38; i++)
      {
         real_sum += x[i][0] * x[i + lag][0] + x[i][1] * x[i + lag][1];
         imag_sum += x[i][0] * x[i + lag][1] - x[i][1] * x[i + lag][0];
      }
      phi[2 - lag][1][0] = real_sum + x[0][0] * x[lag][0]
                                    + x[0][1] * x[lag][1];
      phi[2 - lag][1][1] = imag_sum + x[0][0] * x[lag][1]
                                    - x[0][1] * x[lag][0];
      if (lag == 1)
      {
         phi[0][0][0] = real_sum + x[38][0] * x[39][0]
                                 + x[38][1] * x[39][1];
         phi[0][0][1] = imag_sum + x[38][0] * x[39][1]
                                 - x[38][1] * x[39][0];
      }
   }
   else
   {
      for (i = 1; i < 38; i++)
         real_sum += x[i][0] * x[i][0] + x[i][1] * x[i][1];
      phi[2][1][0] = real_sum + x[0][0] * x[0][0] + x[0][1] * x[0][1];
      phi[1][0][0] = real_sum + x[38][0] * x[38][0]
                              + x[38][1] * x[38][1];
   }
}

/* per-band second-order LPC by the covariance method (14496-3
 * 4.6.18.6.2); pathological bands collapse to zero coefficients and
 * a joint magnitude clamp guards the known numeric fragility */
static void raac_sbr_invfilter(float alpha0[32][2], float alpha1[32][2],
      float X_low[32][40][2], int k0)
{
   int k;
   for (k = 0; k < k0; k++)
   {
      float phi[3][2][2], dk;
      raac_sbr_autocorr(X_low[k], phi, 0);
      raac_sbr_autocorr(X_low[k], phi, 1);
      raac_sbr_autocorr(X_low[k], phi, 2);
      dk = phi[2][1][0] * phi[1][0][0] -
           (phi[1][1][0] * phi[1][1][0] +
            phi[1][1][1] * phi[1][1][1]) / 1.000001f;
      if (dk == 0.0f)
      {
         alpha1[k][0] = 0.0f;
         alpha1[k][1] = 0.0f;
      }
      else
      {
         float tr = phi[0][0][0] * phi[1][1][0] -
                    phi[0][0][1] * phi[1][1][1] -
                    phi[0][1][0] * phi[1][0][0];
         float ti = phi[0][0][0] * phi[1][1][1] +
                    phi[0][0][1] * phi[1][1][0] -
                    phi[0][1][1] * phi[1][0][0];
         alpha1[k][0] = tr / dk;
         alpha1[k][1] = ti / dk;
      }
      if (phi[1][0][0] == 0.0f)
      {
         alpha0[k][0] = 0.0f;
         alpha0[k][1] = 0.0f;
      }
      else
      {
         float tr = phi[0][0][0] + alpha1[k][0] * phi[1][1][0]
                                 + alpha1[k][1] * phi[1][1][1];
         float ti = phi[0][0][1] + alpha1[k][1] * phi[1][1][0]
                                 - alpha1[k][0] * phi[1][1][1];
         alpha0[k][0] = -tr / phi[1][0][0];
         alpha0[k][1] = -ti / phi[1][0][0];
      }
      if (alpha1[k][0] * alpha1[k][0] + alpha1[k][1] * alpha1[k][1]
            >= 16.0f ||
          alpha0[k][0] * alpha0[k][0] + alpha0[k][1] * alpha0[k][1]
            >= 16.0f)
      {
         alpha0[k][0] = 0.0f;
         alpha0[k][1] = 0.0f;
         alpha1[k][0] = 0.0f;
         alpha1[k][1] = 0.0f;
      }
   }
}

/* chirp factors from the inverse-filtering modes, smoothed against
 * the previous frame (14496-3 4.6.18.6.1) */
static void raac_sbr_chirp(const raac_sbr *s, raac_sbr_ch *c)
{
   static const float bw_tab[4] = { 0.0f, 0.75f, 0.9f, 0.98f };
   int   i;
   for (i = 0; i < s->n_q; i++)
   {
      float nb;
      if (c->bs_invf_mode[0][i] + c->bs_invf_mode[1][i] == 1)
         nb = 0.6f;
      else
         nb = bw_tab[c->bs_invf_mode[0][i]];
      if (nb < c->bw[i])
         nb = 0.75f    * nb + 0.25f    * c->bw[i];
      else
         nb = 0.90625f * nb + 0.09375f * c->bw[i];
      c->bw[i] = nb < 0.015625f ? 0.0f : nb;
   }
}

/* the high-frequency generator (14496-3 4.6.18.6.3): copy patch
 * source bands above the crossover with the chirped second-order
 * inverse filter applied, over the envelope-covered slot range */
static int raac_sbr_hf_gen(const raac_sbr *s, const raac_sbr_ch *c,
      float X_high[64][40][2], float X_low[32][40][2],
      float alpha0[32][2], float alpha1[32][2])
{
   int i, j, x;
   int g = 0;
   int k = s->kx[1];
   memset(X_high, 0, sizeof(float) * 64 * 40 * 2);
   for (j = 0; j < s->num_patches; j++)
      for (x = 0; x < s->patch_num_subbands[j]; x++, k++)
      {
         float     al[4];
         const int p = s->patch_start_subband[j] + x;
         while (g <= s->n_q && k >= s->f_tablenoise[g])
            g++;
         g--;
         if (g < 0 || g >= 5 || p < 0 || p >= 32 || k >= 64)
            return -1;
         al[0] = alpha1[p][0] * c->bw[g] * c->bw[g];
         al[1] = alpha1[p][1] * c->bw[g] * c->bw[g];
         al[2] = alpha0[p][0] * c->bw[g];
         al[3] = alpha0[p][1] * c->bw[g];
         for (i = 2 * c->t_env[0]; i < 2 * c->t_env[c->bs_num_env]; i++)
         {
            const int idx = i + 2;
            X_high[k][idx][0] =
               X_low[p][idx - 2][0] * al[0] -
               X_low[p][idx - 2][1] * al[1] +
               X_low[p][idx - 1][0] * al[2] -
               X_low[p][idx - 1][1] * al[3] +
               X_low[p][idx][0];
            X_high[k][idx][1] =
               X_low[p][idx - 2][1] * al[0] +
               X_low[p][idx - 2][0] * al[1] +
               X_low[p][idx - 1][1] * al[2] +
               X_low[p][idx - 1][0] * al[3] +
               X_low[p][idx][1];
         }
      }
   return 0;
}


/* dequantise envelope and noise scalefactors for both channels of
 * the element, resolving stereo coupling (14496-3 4.6.18.7.1;
 * NOISE_FLOOR_OFFSET is 6) */
static void raac_sbr_dequant(raac_sbr *s, raac_sbr_scratch *sx)
{
   int k, e, ch;
   if (s->is_cpe && s->bs_coupling)
   {
      float alpha      = s->d[0].bs_amp_res ?  1.0f :  0.5f;
      float pan_offset = s->d[0].bs_amp_res ? 12.0f : 24.0f;
      for (e = 1; e <= (int)s->d[0].bs_num_env; e++)
         for (k = 0; k < s->n[s->d[0].bs_freq_res[e]]; k++)
         {
            float t1 = (float)pow(2.0,
                  s->d[0].env_facs_q[e][k] * alpha + 7.0);
            float t2 = (float)pow(2.0,
                  (pan_offset - s->d[1].env_facs_q[e][k]) * alpha);
            float fac = t1 / (1.0f + t2);
            sx->envf[0][e][k] = fac;
            sx->envf[1][e][k] = fac * t2;
         }
      for (e = 1; e <= (int)s->d[0].bs_num_noise; e++)
         for (k = 0; k < s->n_q; k++)
         {
            float t1 = (float)pow(2.0,
                  6.0 - s->d[0].noise_facs_q[e][k] + 1.0);
            float t2 = (float)pow(2.0,
                  12.0 - s->d[1].noise_facs_q[e][k]);
            float fac = t1 / (1.0f + t2);
            sx->noisef[0][e][k] = fac;
            sx->noisef[1][e][k] = fac * t2;
         }
   }
   else
   {
      int nch = s->is_cpe ? 2 : 1;
      for (ch = 0; ch < nch; ch++)
      {
         float alpha = s->d[ch].bs_amp_res ? 1.0f : 0.5f;
         for (e = 1; e <= (int)s->d[ch].bs_num_env; e++)
            for (k = 0; k < s->n[s->d[ch].bs_freq_res[e]]; k++)
               sx->envf[ch][e][k] = (float)pow(2.0,
                     alpha * s->d[ch].env_facs_q[e][k] + 6.0);
         for (e = 1; e <= (int)s->d[ch].bs_num_noise; e++)
            for (k = 0; k < s->n_q; k++)
               sx->noisef[ch][e][k] = (float)pow(2.0,
                     6.0 - s->d[ch].noise_facs_q[e][k]);
      }
   }
}

/* map dequantised factors and sinusoid flags onto the QMF bands per
 * envelope (14496-3 4.6.18.7.2) */
static void raac_sbr_mapping(raac_sbr *s, raac_sbr_ch *c,
      float envf[6][48], float noisef[3][5], raac_sbr_scratch *sx)
{
   int e, i, m;
   memset(c->s_indexmapped[1], 0, 7 * sizeof(c->s_indexmapped[1]));
   for (e = 0; e < (int)c->bs_num_env; e++)
   {
      const int       ilim  = s->n[c->bs_freq_res[e + 1]];
      const uint16_t *table = c->bs_freq_res[e + 1]
            ? s->f_tablehigh : s->f_tablelow;
      int k;
      for (i = 0; i < ilim; i++)
         for (m = table[i]; m < table[i + 1]; m++)
         {
            int mi = m - s->kx[1];
            if (mi >= 0 && mi < 48)
               sx->e_origmapped[e][mi] = envf[e + 1][i];
         }
      k = (c->bs_num_noise > 1) && (c->t_env[e] >= c->t_q[1]);
      for (i = 0; i < s->n_q; i++)
         for (m = s->f_tablenoise[i]; m < s->f_tablenoise[i + 1]; m++)
         {
            int mi = m - s->kx[1];
            if (mi >= 0 && mi < 48)
               sx->q_mapped[e][mi] = noisef[k + 1][i];
         }
      for (i = 0; i < s->n[1]; i++)
         if (c->bs_add_harmonic_flag)
         {
            const int mid =
                  ((s->f_tablehigh[i] + s->f_tablehigh[i + 1]) >> 1)
                  - s->kx[1];
            if (mid >= 0 && mid < 48)
               c->s_indexmapped[e + 1][mid] =
                     c->bs_add_harmonic[i] *
                     (e >= c->e_a[1] ||
                      (c->s_indexmapped[0][mid] == 1));
         }
      for (i = 0; i < ilim; i++)
      {
         int present = 0;
         for (m = table[i]; m < table[i + 1]; m++)
         {
            int mi = m - s->kx[1];
            if (mi >= 0 && mi < 48 && c->s_indexmapped[e + 1][mi])
            {
               present = 1;
               break;
            }
         }
         for (m = table[i]; m < table[i + 1]; m++)
         {
            int mi = m - s->kx[1];
            if (mi >= 0 && mi < 48)
               sx->s_mapped[e][mi] = (uint8_t)present;
         }
      }
   }
   memcpy(c->s_indexmapped[0], c->s_indexmapped[c->bs_num_env],
         sizeof(c->s_indexmapped[0]));
}

/* measured energy of the generated high band per envelope band
 * (14496-3 4.6.18.7.3) */
static void raac_sbr_env_estimate(raac_sbr *s, raac_sbr_ch *c,
      float e_curr[7][48], float X_high[64][40][2])
{
   int e, i, m;
   if (s->bs_interpol_freq)
   {
      for (e = 0; e < (int)c->bs_num_env; e++)
      {
         const float r = 0.5f / (c->t_env[e + 1] - c->t_env[e]);
         const int ilb = c->t_env[e]     * 2 + 2;
         const int iub = c->t_env[e + 1] * 2 + 2;
         for (m = 0; m < s->m[1]; m++)
         {
            float sum = 0.0f;
            for (i = ilb; i < iub; i++)
               sum += X_high[m + s->kx[1]][i][0]
                    * X_high[m + s->kx[1]][i][0]
                    + X_high[m + s->kx[1]][i][1]
                    * X_high[m + s->kx[1]][i][1];
            e_curr[e][m] = sum * r;
         }
      }
   }
   else
   {
      int k, p;
      for (e = 0; e < (int)c->bs_num_env; e++)
      {
         const int env_size = 2 * (c->t_env[e + 1] - c->t_env[e]);
         const int ilb = c->t_env[e]     * 2 + 2;
         const int iub = c->t_env[e + 1] * 2 + 2;
         const uint16_t *table = c->bs_freq_res[e + 1]
               ? s->f_tablehigh : s->f_tablelow;
         for (p = 0; p < s->n[c->bs_freq_res[e + 1]]; p++)
         {
            float sum     = 0.0f;
            const int den = env_size * (table[p + 1] - table[p]);
            for (k = table[p]; k < table[p + 1]; k++)
               for (i = ilb; i < iub; i++)
                  sum += X_high[k][i][0] * X_high[k][i][0]
                       + X_high[k][i][1] * X_high[k][i][1];
            sum /= den;
            for (k = table[p]; k < table[p + 1]; k++)
               e_curr[e][k - s->kx[1]] = sum;
         }
      }
   }
}

/* per-band gains, noise and sinusoid levels with the limiter over
 * the limiter bands (14496-3 4.6.18.7.4-5) */
static void raac_sbr_gain_calc(raac_sbr *s, raac_sbr_ch *c,
      raac_sbr_scratch *sx)
{
   static const float limgain[4] =
      { 0.70795f, 1.0f, 1.41254f, 1e10f };
   const float eps = 1.19209290e-7f;
   int e, k, m;
   for (e = 0; e < (int)c->bs_num_env; e++)
   {
      int delta = !((e == c->e_a[1]) || (e == c->e_a[0]));
      for (k = 0; k < s->n_lim; k++)
      {
         float gain_boost, gain_max;
         float sum0 = 0.0f, sum1 = 0.0f;
         for (m = s->f_tablelim[k] - s->kx[1];
              m < s->f_tablelim[k + 1] - s->kx[1]; m++)
         {
            const float temp = sx->e_origmapped[e][m]
                  / (1.0f + sx->q_mapped[e][m]);
            s->q_m[e][m] = (float)sqrt(temp * sx->q_mapped[e][m]);
            s->s_m[e][m] = (float)sqrt(temp
                  * c->s_indexmapped[e + 1][m]);
            if (!sx->s_mapped[e][m])
               s->gain[e][m] = (float)sqrt(sx->e_origmapped[e][m] /
                     ((1.0f + sx->e_curr[e][m]) *
                      (1.0f + sx->q_mapped[e][m] * delta)));
            else
               s->gain[e][m] = (float)sqrt(sx->e_origmapped[e][m]
                     * sx->q_mapped[e][m] /
                     ((1.0f + sx->e_curr[e][m]) *
                      (1.0f + sx->q_mapped[e][m])));
         }
         for (m = s->f_tablelim[k] - s->kx[1];
              m < s->f_tablelim[k + 1] - s->kx[1]; m++)
         {
            sum0 += sx->e_origmapped[e][m];
            sum1 += sx->e_curr[e][m];
         }
         gain_max = limgain[s->bs_limiter_gains]
               * (float)sqrt((eps + sum0) / (eps + sum1));
         if (gain_max > 100000.0f)
            gain_max = 100000.0f;
         for (m = s->f_tablelim[k] - s->kx[1];
              m < s->f_tablelim[k + 1] - s->kx[1]; m++)
         {
            float q_m_max = s->q_m[e][m] * gain_max / s->gain[e][m];
            if (s->q_m[e][m] > q_m_max)
               s->q_m[e][m] = q_m_max;
            if (s->gain[e][m] > gain_max)
               s->gain[e][m] = gain_max;
         }
         sum0 = sum1 = 0.0f;
         for (m = s->f_tablelim[k] - s->kx[1];
              m < s->f_tablelim[k + 1] - s->kx[1]; m++)
         {
            sum0 += sx->e_origmapped[e][m];
            sum1 += sx->e_curr[e][m] * s->gain[e][m] * s->gain[e][m]
                  + s->s_m[e][m] * s->s_m[e][m]
                  + (delta && !s->s_m[e][m])
                  * s->q_m[e][m] * s->q_m[e][m];
         }
         gain_boost = (float)sqrt((eps + sum0) / (eps + sum1));
         if (gain_boost > 1.584893192f)
            gain_boost = 1.584893192f;
         for (m = s->f_tablelim[k] - s->kx[1];
              m < s->f_tablelim[k + 1] - s->kx[1]; m++)
         {
            s->gain[e][m] *= gain_boost;
            s->q_m[e][m]  *= gain_boost;
            s->s_m[e][m]  *= gain_boost;
         }
      }
   }
}

/* apply gains, inject noise and sinusoids, with the four-slot gain
 * smoothing filter (14496-3 4.6.18.7.5) */
static void raac_sbr_hf_assemble(raac_qmf_ch *q, raac_sbr *s,
      raac_sbr_ch *c, raac_sbr_scratch *sx)
{
   static const float h_smooth[5] =
   {
      0.33333333333333f, 0.30150283239582f, 0.21816949906249f,
      0.11516383427084f, 0.03183050093751f
   };
   static const int phi_r[4] = { -1, 0, 1, 0 };  /* negated: see  */
   static const int phi_i[4] = { 0, -1, 0, 1 };  /* the noise note */
   const int h_SL  = 4 * !s->bs_smoothing_mode;
   const int kx    = s->kx[1];
   const int m_max = s->m[1];
   int e, i, j, m;
   int indexnoise = c->f_indexnoise;
   int indexsine  = c->f_indexsine;

   const float *gain[42], *noise[42];

   /* Borrow envelope rows instead of expanding both matrices per slot.
    * Keep the previous tail untouched until the filter has consumed it. */
   for (i = 0; i < h_SL; i++)
   {
      int slot = i + 2 * c->t_env[0];
      int prev = 2 * c->t_env_num_env_old - 32;
      if (s->reset || prev < 0 || prev > 6)
      {
         gain[slot]  = s->gain[0];
         noise[slot] = s->q_m[0];
      }
      else
      {
         gain[slot]  = q->g_temp[prev + i];
         noise[slot] = q->q_temp[prev + i];
      }
   }
   for (e = 0; e < (int)c->bs_num_env; e++)
      for (i = 2 * c->t_env[e]; i < 2 * c->t_env[e + 1]; i++)
      {
         gain[h_SL + i]  = s->gain[e];
         noise[h_SL + i] = s->q_m[e];
      }

   for (e = 0; e < (int)c->bs_num_env; e++)
      for (i = 2 * c->t_env[e]; i < 2 * c->t_env[e + 1]; i++)
      {
         int phi_sign = 1 - 2 * (kx & 1);
         if (h_SL && e != c->e_a[0] && e != c->e_a[1])
            for (m = 0; m < m_max; m++)
            {
               const int idx1 = i + h_SL;
               float g_filt   = 0.0f;
               for (j = 0; j <= h_SL; j++)
                  g_filt += gain[idx1 - j][m] * h_smooth[j];
               q->Y[i][m + kx][0] =
                     sx->work.bands.X_high[m + kx][i + 2][0] * g_filt;
               q->Y[i][m + kx][1] =
                       sx->work.bands.X_high[m + kx][i + 2][1] * g_filt;
            }
         else
            for (m = 0; m < m_max; m++)
            {
               const float g_filt = s->gain[e][m];
               q->Y[i][m + kx][0] =
                     sx->work.bands.X_high[m + kx][i + 2][0] * g_filt;
               q->Y[i][m + kx][1] =
                     sx->work.bands.X_high[m + kx][i + 2][1] * g_filt;
            }
         if (e != c->e_a[0] && e != c->e_a[1])
            for (m = 0; m < m_max; m++)
            {
               indexnoise = (indexnoise + 1) & 0x1ff;
               if (s->s_m[e][m] != 0.0f)
               {
                  q->Y[i][m + kx][0] +=
                        s->s_m[e][m] * phi_r[indexsine];
                  q->Y[i][m + kx][1] +=
                        s->s_m[e][m] * (phi_i[indexsine] * phi_sign);
               }
               else
               {
                  float q_filt;
                  if (h_SL)
                  {
                     const int idx1 = i + h_SL;
                     q_filt = 0.0f;
                     for (j = 0; j <= h_SL; j++)
                        q_filt += noise[idx1 - j][m] * h_smooth[j];
                  }
                  else
                     q_filt = s->q_m[e][m];
/* the additive components enter negated: this decoder's QMF
                   * convention carries a global sign relative to the
                   * reference's internal planes, invisible to energies
                   * and linear filtering but not to injected terms */
                  q->Y[i][m + kx][0] -=
                        q_filt * raac_sbr_noise[indexnoise][0];
                  q->Y[i][m + kx][1] -=
                        q_filt * raac_sbr_noise[indexnoise][1];
               }
               phi_sign = -phi_sign;
            }
         else
         {
            indexnoise = (indexnoise + m_max) & 0x1ff;
            for (m = 0; m < m_max; m++)
            {
               q->Y[i][m + kx][0] +=
                     s->s_m[e][m] * phi_r[indexsine];
               q->Y[i][m + kx][1] +=
                     s->s_m[e][m] * (phi_i[indexsine] * phi_sign);
               phi_sign = -phi_sign;
            }
         }
         indexsine = (indexsine + 1) & 3;
      }
   /* Save only slots that can be referenced by the following frame.
    * Preserve their positions even when smoothing changes between frames. */
   for (i = 32; i < 2 * c->t_env[c->bs_num_env] + h_SL; i++)
   {
      memcpy(q->g_temp[i - 32], gain[i], (size_t)m_max * sizeof(float));
      memcpy(q->q_temp[i - 32], noise[i], (size_t)m_max * sizeof(float));
   }
   c->f_indexnoise = indexnoise;
   c->f_indexsine  = indexsine;
}

/* assemble the synthesis matrix from the low band and the adjusted
 * high band, splicing at the previous frame's final envelope border
 * (14496-3 4.6.18.7.6) */
static void raac_sbr_x_gen(raac_sbr *s, raac_sbr_ch *c,
      raac_qmf_ch *q, raac_sbr_scratch *sx)
{
   int k, i;
   const int i_f = 32;
   int i_temp = 2 * c->t_env_num_env_old - i_f;
   /* loop ceilings clamped to the physical array extents: a rejected
    * mid-stream reconfiguration can leave the pushed previous-frame
    * crossover values inconsistent for one frame */
   int lo0 = s->kx[0] < 32 ? s->kx[0] : 32;
   int hi0 = s->kx[0] + s->m[0] < 64 ? s->kx[0] + s->m[0] : 64;
   int lo1 = s->kx[1] < 32 ? s->kx[1] : 32;
   int hi1 = s->kx[1] + s->m[1] < 64 ? s->kx[1] + s->m[1] : 64;
   if (i_temp < 0)
      i_temp = 0;
   if (i_temp > 38 - i_f)
      i_temp = 38 - i_f;
   memset(sx->X, 0, sizeof(sx->X));
   for (k = 0; k < lo0; k++)
      for (i = 0; i < i_temp; i++)
      {
         sx->X[0][i][k] = sx->work.bands.X_low[k][i + 2][0];
         sx->X[1][i][k] = sx->work.bands.X_low[k][i + 2][1];
      }
   for (k = lo0; k < hi0; k++)
      for (i = 0; i < i_temp; i++)
      {
         sx->X[0][i][k] = q->Y[i + i_f][k][0];
         sx->X[1][i][k] = q->Y[i + i_f][k][1];
      }
   /* The previous envelope's tail is now in X. Reuse Y for the
    * current frame without copying all 38 slots to a second bank. */
   raac_sbr_hf_assemble(q, s, c, sx);
   for (k = 0; k < lo1; k++)
      for (i = i_temp; i < 38; i++)
      {
         sx->X[0][i][k] = sx->work.bands.X_low[k][i + 2][0];
         sx->X[1][i][k] = sx->work.bands.X_low[k][i + 2][1];
      }
   for (k = lo1 > s->kx[1] ? lo1 : s->kx[1]; k < hi1; k++)
      for (i = i_temp; i < i_f; i++)
      {
         sx->X[0][i][k] = q->Y[i][k][0];
         sx->X[1][i][k] = q->Y[i][k][1];
      }
}

/* ceil(log2(x + 1)) for the small relative-border counts */
static const uint8_t raac_sbr_ceil_log2[6] = { 0, 1, 2, 2, 3, 3 };

/* sbr_header (14496-3 table 4.56). Sets reset when the spectrum
 * parameters changed and rebuilds the limiter table when only the
 * limiter density did. */
static void raac_sbr_read_header(raac_sbr *s, raac_bits *b)
{
   uint8_t extra_1, extra_2;
   uint8_t o_start = s->bs_start_freq, o_stop = s->bs_stop_freq;
   uint8_t o_xover = s->bs_xover_band, o_scale = s->bs_freq_scale;
   uint8_t o_alter = s->bs_alter_scale, o_noise = s->bs_noise_bands;
   uint8_t o_lim   = s->bs_limiter_bands;

   s->start = 1;
   s->bs_amp_res_hdr = (uint8_t)raac_getbits(b, 1);
   s->bs_start_freq  = (uint8_t)raac_getbits(b, 4);
   s->bs_stop_freq   = (uint8_t)raac_getbits(b, 4);
   s->bs_xover_band  = (uint8_t)raac_getbits(b, 3);
   raac_getbits(b, 2);          /* bs_reserved                       */
   extra_1 = (uint8_t)raac_getbits(b, 1);
   extra_2 = (uint8_t)raac_getbits(b, 1);
   if (extra_1)
   {
      s->bs_freq_scale  = (uint8_t)raac_getbits(b, 2);
      s->bs_alter_scale = (uint8_t)raac_getbits(b, 1);
      s->bs_noise_bands = (uint8_t)raac_getbits(b, 2);
   }
   else
   {
      s->bs_freq_scale  = 2;
      s->bs_alter_scale = 1;
      s->bs_noise_bands = 2;
   }
   if (o_start != s->bs_start_freq || o_stop != s->bs_stop_freq ||
         o_xover != s->bs_xover_band || o_scale != s->bs_freq_scale ||
         o_alter != s->bs_alter_scale || o_noise != s->bs_noise_bands)
      s->reset = 1;
   if (extra_2)
   {
      s->bs_limiter_bands  = (uint8_t)raac_getbits(b, 2);
      s->bs_limiter_gains  = (uint8_t)raac_getbits(b, 2);
      s->bs_interpol_freq  = (uint8_t)raac_getbits(b, 1);
      s->bs_smoothing_mode = (uint8_t)raac_getbits(b, 1);
   }
   else
   {
      s->bs_limiter_bands  = 2;
      s->bs_limiter_gains  = 2;
      s->bs_interpol_freq  = 1;
      s->bs_smoothing_mode = 1;
   }
   if (s->bs_limiter_bands != o_lim && !s->reset)
      raac_sbr_make_f_tablelim(s);
}

/* sbr_grid (14496-3 table 4.62): envelope and noise floor time
 * borders in the four frame classes, and the pointer-derived
 * transient envelope index */
static int raac_sbr_read_grid(raac_sbr *s, raac_bits *b, raac_sbr_ch *c)
{
   int      i;
   int      bs_pointer     = 0;
   int      abs_bord_trail = 16;      /* numTimeSlots at 1024 frames */
   int      num_rel_lead, num_rel_trail;
   unsigned bs_num_env_old = c->bs_num_env;
   int      frame_class, num_env;

   c->bs_freq_res[0]    = c->bs_freq_res[c->bs_num_env];
   c->bs_amp_res        = s->bs_amp_res_hdr;
   c->t_env_num_env_old = c->t_env[c->bs_num_env];

   frame_class = (int)raac_getbits(b, 2);
   switch (frame_class)
   {
      case 0:  /* FIXFIX */
         num_env = 1 << raac_getbits(b, 2);
         if (num_env > 4)
            return -1;
         c->bs_num_env = (unsigned)num_env;
         num_rel_lead  = num_env - 1;
         if (num_env == 1)
            c->bs_amp_res = 0;
         c->t_env[0]       = 0;
         c->t_env[num_env] = abs_bord_trail;
         abs_bord_trail    = (abs_bord_trail + (num_env >> 1)) / num_env;
         for (i = 0; i < num_rel_lead; i++)
            c->t_env[i + 1] = c->t_env[i] + abs_bord_trail;
         c->bs_freq_res[1] = (uint8_t)raac_getbits(b, 1);
         for (i = 1; i < num_env; i++)
            c->bs_freq_res[i + 1] = c->bs_freq_res[1];
         break;
      case 1:  /* FIXVAR */
         abs_bord_trail   += (int)raac_getbits(b, 2);
         num_rel_trail     = (int)raac_getbits(b, 2);
         num_env           = num_rel_trail + 1;
         if (num_env > 5)
            return -1;      /* 1..4 by construction; keeps the array
                             * writes below provably in bounds */
         c->bs_num_env     = (unsigned)num_env;
         c->t_env[0]       = 0;
         c->t_env[num_env] = abs_bord_trail;
         for (i = 0; i < num_rel_trail; i++)
            c->t_env[num_env - 1 - i] =
                  c->t_env[num_env - i] -
                  2 * (int)raac_getbits(b, 2) - 2;
         bs_pointer = (int)raac_getbits(b,
               raac_sbr_ceil_log2[num_env]);
         for (i = 0; i < num_env; i++)
            c->bs_freq_res[num_env - i] =
                  (uint8_t)raac_getbits(b, 1);
         break;
      case 2:  /* VARFIX */
         c->t_env[0]   = (int)raac_getbits(b, 2);
         num_rel_lead  = (int)raac_getbits(b, 2);
         num_env       = num_rel_lead + 1;
         if (num_env > 5)
            return -1;      /* 1..4 by construction; provable bound */
         c->bs_num_env = (unsigned)num_env;
         c->t_env[num_env] = abs_bord_trail;
         for (i = 0; i < num_rel_lead; i++)
            c->t_env[i + 1] = c->t_env[i] +
                  2 * (int)raac_getbits(b, 2) + 2;
         bs_pointer = (int)raac_getbits(b,
               raac_sbr_ceil_log2[num_env]);
         for (i = 0; i < num_env; i++)
            c->bs_freq_res[i + 1] = (uint8_t)raac_getbits(b, 1);
         break;
      default: /* VARVAR */
         c->t_env[0]     = (int)raac_getbits(b, 2);
         abs_bord_trail += (int)raac_getbits(b, 2);
         num_rel_lead    = (int)raac_getbits(b, 2);
         num_rel_trail   = (int)raac_getbits(b, 2);
         num_env         = num_rel_lead + num_rel_trail + 1;
         if (num_env > 5)
            return -1;
         c->bs_num_env = (unsigned)num_env;
         c->t_env[num_env] = abs_bord_trail;
         for (i = 0; i < num_rel_lead; i++)
            c->t_env[i + 1] = c->t_env[i] +
                  2 * (int)raac_getbits(b, 2) + 2;
         for (i = 0; i < num_rel_trail; i++)
            c->t_env[num_env - 1 - i] = c->t_env[num_env - i] -
                  2 * (int)raac_getbits(b, 2) - 2;
         bs_pointer = (int)raac_getbits(b,
               raac_sbr_ceil_log2[num_env]);
         for (i = 0; i < num_env; i++)
            c->bs_freq_res[i + 1] = (uint8_t)raac_getbits(b, 1);
         break;
   }
   c->bs_frame_class = (uint8_t)frame_class;

   if (bs_pointer > (int)c->bs_num_env + 1)
      return -1;
   for (i = 1; i <= (int)c->bs_num_env; i++)
      if (c->t_env[i - 1] >= c->t_env[i])
         return -1;

   c->bs_num_noise = (c->bs_num_env > 1) + 1;
   c->t_q[0] = c->t_env[0];
   c->t_q[c->bs_num_noise] = c->t_env[c->bs_num_env];
   if (c->bs_num_noise > 1)
   {
      int idx;
      if (frame_class == 0)
         idx = (int)(c->bs_num_env >> 1);
      else if (frame_class & 1)          /* FIXVAR or VARVAR         */
      {
         idx = bs_pointer - 1;
         if (idx < 1)
            idx = 1;
         idx = (int)c->bs_num_env - idx;
      }
      else                               /* VARFIX                   */
      {
         if (!bs_pointer)
            idx = 1;
         else if (bs_pointer == 1)
            idx = (int)c->bs_num_env - 1;
         else
            idx = bs_pointer - 1;
      }
      c->t_q[1] = c->t_env[idx];
   }

   c->e_a[0] = -(c->e_a[1] != (int)bs_num_env_old);
   c->e_a[1] = -1;
   if ((frame_class & 1) && bs_pointer)
      c->e_a[1] = (int)c->bs_num_env + 1 - bs_pointer;
   else if (frame_class == 2 && bs_pointer > 1)
      c->e_a[1] = bs_pointer - 1;
   return 0;
}

static void raac_sbr_copy_grid(raac_sbr_ch *dst, const raac_sbr_ch *src)
{
   uint8_t freq_res_prev = dst->bs_freq_res[dst->bs_num_env];
   int     t_env_old     = dst->t_env[dst->bs_num_env];
   int     e_a1          = dst->e_a[1];
   unsigned num_env_old  = dst->bs_num_env;
   memcpy(dst->bs_freq_res, src->bs_freq_res, sizeof(dst->bs_freq_res));
   memcpy(dst->t_env, src->t_env, sizeof(dst->t_env));
   memcpy(dst->t_q, src->t_q, sizeof(dst->t_q));
   dst->bs_num_env      = src->bs_num_env;
   dst->bs_num_noise    = src->bs_num_noise;
   dst->bs_frame_class  = src->bs_frame_class;
   dst->bs_amp_res      = src->bs_amp_res;
   dst->bs_freq_res[0]  = freq_res_prev;
   dst->t_env_num_env_old = t_env_old;
   dst->e_a[0] = -(e_a1 != (int)num_env_old);
   dst->e_a[1] = src->e_a[1];
}

static int raac_sbr_read_dtdf(raac_sbr *s, raac_bits *b, raac_sbr_ch *c)
{
   unsigned i;
   unsigned n_env   = c->bs_num_env;
   unsigned n_noise = c->bs_num_noise;
   (void)s;
   /* the grid parse establishes 1..5 envelopes and 1..2 noise floors;
    * restate the bounds here so the array writes are provably in range
    * even if that invariant ever regresses upstream of this call */
   if (n_env > 5 || n_noise > 2)
      return -1;
   for (i = 0; i < n_env; i++)
      c->bs_df_env[i] = (uint8_t)raac_getbits(b, 1);
   for (i = 0; i < n_noise; i++)
      c->bs_df_noise[i] = (uint8_t)raac_getbits(b, 1);
   return 0;
}

static void raac_sbr_read_invf(raac_sbr *s, raac_bits *b, raac_sbr_ch *c)
{
   int i;
   memcpy(c->bs_invf_mode[1], c->bs_invf_mode[0], 5);
   for (i = 0; i < s->n_q; i++)
      c->bs_invf_mode[0][i] = (uint8_t)raac_getbits(b, 2);
}

/* sbr_envelope (14496-3 4.6.18.3.4): time- or frequency-delta coded
 * envelope scalefactors, huffman book chosen by amplitude resolution
 * and channel coupling, with resolution-crossing index mapping when
 * consecutive envelopes differ in frequency resolution */
static int raac_sbr_read_envelope(raac_t *a, raac_sbr *s, raac_bits *b,
      raac_sbr_ch *c, int ch)
{
   int bits, t_lav, f_lav;
   const raac_sbr_book *t_huff, *f_huff;
   int i, j, k;
   int delta = ((ch == 1 && s->bs_coupling == 1) ? 1 : 0) + 1;
   int odd   = s->n[1] & 1;
   int bi;

   (void)a;
   if (s->bs_coupling && ch)
      bi = c->bs_amp_res ? 6 : 2;
   else
      bi = c->bs_amp_res ? 4 : 0;
   bits   = (s->bs_coupling && ch) ? (c->bs_amp_res ? 5 : 6)
                                   : (c->bs_amp_res ? 6 : 7);
   t_huff = &raac_sbr_books[bi];
   f_huff = &raac_sbr_books[bi + 1];
   t_lav  = raac_sbr_lav[bi];
   f_lav  = raac_sbr_lav[bi + 1];

   for (i = 0; i < (int)c->bs_num_env; i++)
   {
      int nb = s->n[c->bs_freq_res[i + 1]];
      if (c->bs_df_env[i])
      {
         for (j = 0; j < nb; j++)
         {
            int t = raac_sbr_huff(b, t_huff);
            int ref;
            if (t < 0)
               return -1;
            if (c->bs_freq_res[i + 1] == c->bs_freq_res[i])
               ref = c->env_facs_q[i][j];
            else if (c->bs_freq_res[i + 1])
            {
               k   = (j + odd) >> 1;
               ref = c->env_facs_q[i][k];
            }
            else
            {
               k   = j ? 2 * j - odd : 0;
               ref = c->env_facs_q[i][k];
            }
            c->env_facs_q[i + 1][j] = ref + delta * (t - t_lav);
            if ((unsigned)c->env_facs_q[i + 1][j] > 127u)
               return -1;
         }
      }
      else
      {
         c->env_facs_q[i + 1][0] = delta * (int)raac_getbits(b, bits);
         for (j = 1; j < nb; j++)
         {
            int t = raac_sbr_huff(b, f_huff);
            if (t < 0)
               return -1;
            c->env_facs_q[i + 1][j] = c->env_facs_q[i + 1][j - 1] +
                  delta * (t - f_lav);
            if ((unsigned)c->env_facs_q[i + 1][j] > 127u)
               return -1;
         }
      }
   }
   memcpy(c->env_facs_q[0], c->env_facs_q[c->bs_num_env],
         sizeof(c->env_facs_q[0]));
   return 0;
}

static int raac_sbr_read_noise(raac_t *a, raac_sbr *s, raac_bits *b,
      raac_sbr_ch *c, int ch)
{
   const raac_sbr_book *t_huff, *f_huff;
   int t_lav, f_lav;
   int i, j;
   int delta = ((ch == 1 && s->bs_coupling == 1) ? 1 : 0) + 1;

   (void)a;
   if (s->bs_coupling && ch)
   {
      t_huff = &raac_sbr_books[9]; t_lav = raac_sbr_lav[9];
      f_huff = &raac_sbr_books[7]; f_lav = raac_sbr_lav[7];
   }
   else
   {
      t_huff = &raac_sbr_books[8]; t_lav = raac_sbr_lav[8];
      f_huff = &raac_sbr_books[5]; f_lav = raac_sbr_lav[5];
   }
   for (i = 0; i < (int)c->bs_num_noise; i++)
   {
      if (c->bs_df_noise[i])
      {
         for (j = 0; j < s->n_q; j++)
         {
            int t = raac_sbr_huff(b, t_huff);
            if (t < 0)
               return -1;
            c->noise_facs_q[i + 1][j] = c->noise_facs_q[i][j] +
                  delta * (t - t_lav);
            if ((unsigned)c->noise_facs_q[i + 1][j] > 30u)
               return -1;
         }
      }
      else
      {
         c->noise_facs_q[i + 1][0] = delta * (int)raac_getbits(b, 5);
         for (j = 1; j < s->n_q; j++)
         {
            int t = raac_sbr_huff(b, f_huff);
            if (t < 0)
               return -1;
            c->noise_facs_q[i + 1][j] = c->noise_facs_q[i + 1][j - 1] +
                  delta * (t - f_lav);
            if ((unsigned)c->noise_facs_q[i + 1][j] > 30u)
               return -1;
         }
      }
   }
   memcpy(c->noise_facs_q[0], c->noise_facs_q[c->bs_num_noise],
         sizeof(c->noise_facs_q[0]));
   return 0;
}

static int raac_sbr_read_sce(raac_t *a, raac_sbr *s, raac_bits *b)
{
   if (raac_getbits(b, 1))     /* bs_data_extra                     */
      raac_getbits(b, 4);
   if (raac_sbr_read_grid(s, b, &s->d[0]) < 0)
      return -1;
   if (raac_sbr_read_dtdf(s, b, &s->d[0]) < 0)
      return -1;
   raac_sbr_read_invf(s, b, &s->d[0]);
   if (raac_sbr_read_envelope(a, s, b, &s->d[0], 0) < 0)
      return -1;
   if (raac_sbr_read_noise(a, s, b, &s->d[0], 0) < 0)
      return -1;
   if ((s->d[0].bs_add_harmonic_flag = (uint8_t)raac_getbits(b, 1)))
   {
      int i;
      for (i = 0; i < s->n[1]; i++)
         s->d[0].bs_add_harmonic[i] = (uint8_t)raac_getbits(b, 1);
   }
   return 0;
}

static int raac_sbr_read_cpe(raac_t *a, raac_sbr *s, raac_bits *b)
{
   int i;
   if (raac_getbits(b, 1))     /* bs_data_extra                     */
      raac_getbits(b, 8);
   if ((s->bs_coupling = (uint8_t)raac_getbits(b, 1)))
   {
      if (raac_sbr_read_grid(s, b, &s->d[0]) < 0)
         return -1;
      raac_sbr_copy_grid(&s->d[1], &s->d[0]);
      if (raac_sbr_read_dtdf(s, b, &s->d[0]) < 0)
      return -1;
      if (raac_sbr_read_dtdf(s, b, &s->d[1]) < 0)
      return -1;
      raac_sbr_read_invf(s, b, &s->d[0]);
      memcpy(s->d[1].bs_invf_mode[1], s->d[1].bs_invf_mode[0], 5);
      memcpy(s->d[1].bs_invf_mode[0], s->d[0].bs_invf_mode[0], 5);
      if (raac_sbr_read_envelope(a, s, b, &s->d[0], 0) < 0 ||
            raac_sbr_read_noise(a, s, b, &s->d[0], 0) < 0 ||
            raac_sbr_read_envelope(a, s, b, &s->d[1], 1) < 0 ||
            raac_sbr_read_noise(a, s, b, &s->d[1], 1) < 0)
         return -1;
   }
   else
   {
      if (raac_sbr_read_grid(s, b, &s->d[0]) < 0 ||
            raac_sbr_read_grid(s, b, &s->d[1]) < 0)
         return -1;
      if (raac_sbr_read_dtdf(s, b, &s->d[0]) < 0)
      return -1;
      if (raac_sbr_read_dtdf(s, b, &s->d[1]) < 0)
      return -1;
      raac_sbr_read_invf(s, b, &s->d[0]);
      raac_sbr_read_invf(s, b, &s->d[1]);
      if (raac_sbr_read_envelope(a, s, b, &s->d[0], 0) < 0 ||
            raac_sbr_read_envelope(a, s, b, &s->d[1], 1) < 0 ||
            raac_sbr_read_noise(a, s, b, &s->d[0], 0) < 0 ||
            raac_sbr_read_noise(a, s, b, &s->d[1], 1) < 0)
         return -1;
   }
   for (i = 0; i < 2; i++)
      if ((s->d[i].bs_add_harmonic_flag = (uint8_t)raac_getbits(b, 1)))
      {
         int j;
         for (j = 0; j < s->n[1]; j++)
            s->d[i].bs_add_harmonic[j] = (uint8_t)raac_getbits(b, 1);
      }
   return 0;
}

/* sbr_extension_data carried in a FIL element (14496-3 table 4.55).
 * Parses into the element's persistent SBR state; a malformed payload
 * turns SBR off for the element rather than failing the frame, as
 * reference decoders do. Synthesis is not yet wired up: this stage
 * carries the complete bitstream layer and band tables. */
/* PS Huffman books (14496-3 Table 8.B), code and length per symbol */
static const uint32_t raac_ps_iid_df1_code[61] =
{
   0x1feb4, 0x1feb5, 0x1fd76, 0x1fd77, 0x1fd74, 0x1fd75,
   0x1fe8a, 0x1fe8b, 0x1fe88, 0x0fe80, 0x1feb6, 0x0fe82,
   0x0feb8, 0x07f42, 0x07fae, 0x03faf, 0x01fd1, 0x01fe9,
   0x00fe9, 0x007ea, 0x007fb, 0x003fb, 0x001fb, 0x001ff,
   0x0007c, 0x0003c, 0x0001c, 0x0000c, 0x00000, 0x00001,
   0x00001, 0x00002, 0x00001, 0x0000d, 0x0001d, 0x0003d,
   0x0007d, 0x000fc, 0x001fc, 0x003fc, 0x003f4, 0x007eb,
   0x00fea, 0x01fea, 0x01fd6, 0x03fd0, 0x07faf, 0x07f43,
   0x0feb9, 0x0fe83, 0x1feb7, 0x0fe81, 0x1fe89, 0x1fe8e,
   0x1fe8f, 0x1fe8c, 0x1fe8d, 0x1feb2, 0x1feb3, 0x1feb0,
   0x1feb1
};
static const uint8_t raac_ps_iid_df1_bits[61] =
{
   18, 18, 18, 18, 18, 18, 18, 18, 18, 17, 18, 17,
   17, 16, 16, 15, 14, 14, 13, 12, 12, 11, 10, 10,
    8,  7,  6,  5,  4,  3,  1,  3,  4,  5,  6,  7,
    8,  9, 10, 11, 11, 12, 13, 14, 14, 15, 16, 16,
   17, 17, 18, 17, 18, 18, 18, 18, 18, 18, 18, 18,
   18
};
static const uint32_t raac_ps_iid_dt1_code[61] =
{
   0x04ed4, 0x04ed5, 0x04ece, 0x04ecf, 0x04ecc, 0x04ed6,
   0x04ed8, 0x04f46, 0x04f60, 0x02718, 0x02719, 0x02764,
   0x02765, 0x0276d, 0x027b1, 0x013b7, 0x013d6, 0x009c7,
   0x009e9, 0x009ed, 0x004ee, 0x004f7, 0x00278, 0x00139,
   0x0009a, 0x0009f, 0x00020, 0x00011, 0x0000a, 0x00003,
   0x00001, 0x00000, 0x0000b, 0x00012, 0x00021, 0x0004c,
   0x0009b, 0x0013a, 0x00279, 0x00270, 0x004ef, 0x004e2,
   0x009ea, 0x009d8, 0x013d7, 0x013d0, 0x027b2, 0x027a2,
   0x0271a, 0x0271b, 0x04f66, 0x04f67, 0x04f61, 0x04f47,
   0x04ed9, 0x04ed7, 0x04ecd, 0x04ed2, 0x04ed3, 0x04ed0,
   0x04ed1
};
static const uint8_t raac_ps_iid_dt1_bits[61] =
{
   16, 16, 16, 16, 16, 16, 16, 16, 16, 15, 15, 15,
   15, 15, 15, 14, 14, 13, 13, 13, 12, 12, 11, 10,
    9,  9,  7,  6,  5,  3,  1,  2,  5,  6,  7,  8,
    9, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15,
   15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
   16
};
static const uint32_t raac_ps_iid_df0_code[29] =
{
   0x1fffb, 0x1fffc, 0x1fffd, 0x1fffa, 0x0fffc, 0x07ffc,
   0x01ffd, 0x003fe, 0x001fe, 0x0007e, 0x0003c, 0x0001d,
   0x0000d, 0x00005, 0x00000, 0x00004, 0x0000c, 0x0001c,
   0x0003d, 0x0003e, 0x000fe, 0x007fe, 0x01ffc, 0x03ffc,
   0x03ffd, 0x07ffd, 0x1fffe, 0x3fffe, 0x3ffff
};
static const uint8_t raac_ps_iid_df0_bits[29] =
{
   17, 17, 17, 17, 16, 15, 13, 10,  9,  7,  6,  5,
    4,  3,  1,  3,  4,  5,  6,  6,  8, 11, 13, 14,
   14, 15, 17, 18, 18
};
static const uint32_t raac_ps_iid_dt0_code[29] =
{
   0x7fff9, 0x7fffa, 0x7fffb, 0xffff8, 0xffff9, 0xffffa,
   0x1fffd, 0x07ffe, 0x00ffe, 0x003fe, 0x000fe, 0x0003e,
   0x0000e, 0x00002, 0x00000, 0x00006, 0x0001e, 0x0007e,
   0x001fe, 0x007fe, 0x01ffe, 0x03ffe, 0x1fffc, 0x7fff8,
   0xffffb, 0xffffc, 0xffffd, 0xffffe, 0xfffff
};
static const uint8_t raac_ps_iid_dt0_bits[29] =
{
   19, 19, 19, 20, 20, 20, 17, 15, 12, 10,  8,  6,
    4,  2,  1,  3,  5,  7,  9, 11, 13, 14, 17, 19,
   20, 20, 20, 20, 20
};
static const uint32_t raac_ps_icc_df_code[15] =
{
   0x03fff, 0x03ffe, 0x00ffe, 0x003fe, 0x0007e, 0x0001e,
   0x00006, 0x00000, 0x00002, 0x0000e, 0x0003e, 0x000fe,
   0x001fe, 0x007fe, 0x01ffe
};
static const uint8_t raac_ps_icc_df_bits[15] =
{
   14, 14, 12, 10,  7,  5,  3,  1,  2,  4,  6,  8,
    9, 11, 13
};
static const uint32_t raac_ps_icc_dt_code[15] =
{
   0x03ffe, 0x01ffe, 0x007fe, 0x001fe, 0x0007e, 0x0001e,
   0x00006, 0x00000, 0x00002, 0x0000e, 0x0003e, 0x000fe,
   0x003fe, 0x00ffe, 0x03fff
};
static const uint8_t raac_ps_icc_dt_bits[15] =
{
   14, 13, 11,  9,  7,  5,  3,  1,  2,  4,  6,  8,
   10, 12, 14
};
static const uint32_t raac_ps_ipd_df_code[8] =
{
   0x00001, 0x00000, 0x00006, 0x00004, 0x00002, 0x00003,
   0x00005, 0x00007
};
static const uint8_t raac_ps_ipd_df_bits[8] =
{
    1,  3,  4,  4,  4,  4,  4,  4
};
static const uint32_t raac_ps_ipd_dt_code[8] =
{
   0x00001, 0x00002, 0x00002, 0x00003, 0x00002, 0x00000,
   0x00003, 0x00003
};
static const uint8_t raac_ps_ipd_dt_bits[8] =
{
    1,  3,  4,  5,  5,  4,  4,  3
};
static const uint32_t raac_ps_opd_df_code[8] =
{
   0x00001, 0x00001, 0x00006, 0x00004, 0x0000f, 0x0000e,
   0x00005, 0x00000
};
static const uint8_t raac_ps_opd_df_bits[8] =
{
    1,  3,  4,  4,  5,  5,  4,  3
};
static const uint32_t raac_ps_opd_dt_code[8] =
{
   0x00001, 0x00002, 0x00001, 0x00007, 0x00006, 0x00000,
   0x00002, 0x00003
};
static const uint8_t raac_ps_opd_dt_bits[8] =
{
    1,  3,  4,  5,  5,  4,  4,  3
};

/* ===== HE-AAC v2 parametric stereo (ISO/IEC 14496-3 8.6.4) =====
 *
 * The mono SBR signal is split further into hybrid subbands (QMF bands
 * 0-2, or 0-4 in 34-band mode, through 13-tap filters), decorrelated
 * by fractional-delay all-pass chains, then mixed into left and right
 * by per-band 2x2 matrices built from the transmitted intensity,
 * coherence and phase differences, interpolated across envelopes. */

#define RAAC_PS_MAX_ENV   5
#define RAAC_PS_MAX_PAR   34
#define RAAC_PS_MAX_PD    17
#define RAAC_PS_MAX_AP    50
#define RAAC_PS_LINKS     3
#define RAAC_PS_MAX_DELAY 14
#define RAAC_PS_AP_DELAY  5

static const raac_sbr_book raac_ps_books[10] =
{
   { raac_ps_iid_df1_code, raac_ps_iid_df1_bits, 61 },
   { raac_ps_iid_dt1_code, raac_ps_iid_dt1_bits, 61 },
   { raac_ps_iid_df0_code, raac_ps_iid_df0_bits, 29 },
   { raac_ps_iid_dt0_code, raac_ps_iid_dt0_bits, 29 },
   { raac_ps_icc_df_code,  raac_ps_icc_df_bits,  15 },
   { raac_ps_icc_dt_code,  raac_ps_icc_dt_bits,  15 },
   { raac_ps_ipd_df_code,  raac_ps_ipd_df_bits,   8 },
   { raac_ps_ipd_dt_code,  raac_ps_ipd_dt_bits,   8 },
   { raac_ps_opd_df_code,  raac_ps_opd_df_bits,   8 },
   { raac_ps_opd_dt_code,  raac_ps_opd_dt_bits,   8 }
};

/* parameter count per iid/icc mode, and the ipd/opd count beside it */
static const int8_t raac_ps_nr_par[6] = { 10, 20, 34, 10, 20, 34 };
static const int8_t raac_ps_nr_pd[6]  = {  5, 11, 17,  5, 11, 17 };

/* parameter band of each hybrid band (Tables 8.48 and 8.49) */
static const int8_t raac_ps_k_to_i_20[71] =
{
    1,  0,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 14,
   15, 15, 15, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18,
   18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
   19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19
};
static const int8_t raac_ps_k_to_i_34[91] =
{
    0,  1,  2,  3,  4,  5,  6,  6,  7,  2,  1,  0, 10, 10,  4,  5,  6,  7,
    8,  9, 10, 11, 12,  9, 14, 11, 12, 13, 14, 15, 16, 13, 16, 17, 18, 19,
   20, 21, 22, 22, 23, 23, 24, 24, 25, 25, 26, 26, 27, 27, 27, 28, 28, 28,
   29, 29, 29, 30, 30, 30, 31, 31, 31, 31, 32, 32, 32, 32, 33, 33, 33, 33,
   33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 33,
   33
};

/* by 34-band mode: parameter bands, ipd/opd bands, hybrid bands, first
 * band of the all-pass decay slope, all-pass bands, first band with the
 * one-slot delay */
static const int raac_ps_nr_par_bands[2]  = { 20, 34 };
static const int raac_ps_nr_pd_bands[2]   = { 11, 17 };
static const int raac_ps_nr_bands[2]      = { 71, 91 };
static const int raac_ps_decay_cutoff[2]  = { 10, 32 };
static const int raac_ps_nr_ap_bands[2]   = { 30, 50 };
static const int raac_ps_short_delay[2]   = { 42, 62 };

/* constant tables, built at open */
typedef struct raac_ps_tables
{
   float pd_re[512], pd_im[512];       /* smoothed phase, by the last
                                         * three phase indices          */
   float HA[46][8][4], HB[46][8][4];   /* mixing matrices, by iid, icc */
   float f20_0_8[8][13][2];
   float f34_0_12[12][13][2];
   float f34_1_8[8][13][2];
   float f34_2_4[4][13][2];
   float q_fract[2][50][3][2];         /* all-pass link phases          */
   float phi_fract[2][50][2];
} raac_ps_tables;

typedef struct raac_ps_state
{
   /* bitstream state */
   int    start;
   int    enable_iid, iid_quant, nr_iid_par, nr_ipdopd_par;
   int    enable_icc, icc_mode, nr_icc_par;
   int    enable_ext, enable_ipdopd;
   int    num_env, num_env_old;
   int    border[RAAC_PS_MAX_ENV + 1];
   int8_t iid_par[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t icc_par[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t ipd_par[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t opd_par[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int    is34, is34_old;
   /* processing state */
   float  in_buf[5][44][2];
   float  delay[RAAC_PS_MAX_SSB][RAAC_PS_MAX_DELAY][2];
   float  ap_delay[RAAC_PS_MAX_AP][RAAC_PS_LINKS][RAAC_PS_AP_DELAY][2];
   unsigned ap_head; /* oldest slot, shared by all bands and links */
   float  peak_decay_nrg[RAAC_PS_MAX_PAR];
   float  power_smooth[RAAC_PS_MAX_PAR];
   float  peak_decay_diff_smooth[RAAC_PS_MAX_PAR];
   float  H[4][2][RAAC_PS_MAX_ENV + 1][RAAC_PS_MAX_PAR];
   int8_t opd_hist[RAAC_PS_MAX_PAR];
   int8_t ipd_hist[RAAC_PS_MAX_PAR];
} raac_ps;

static void raac_ps_make_filter(float (*f)[13][2], const float *proto,
      int bands)
{
   int q, n;
   for (q = 0; q < bands; q++)
      for (n = 0; n < 13; n++)
      {
         double theta = 2.0 * M_PI * (q + 0.5) * (n - 6) / bands;
         float  g     = proto[n < 7 ? n : 12 - n];
         f[q][n][0]   = g * (float)cos(theta);
         f[q][n][1]   = g * (float)-sin(theta);
      }
}

static void raac_ps_tables_init(raac_ps_tables *t)
{
   /* hybrid filter prototypes, first half (they are symmetric) */
   static const float g0_8[7]  = {
      0.00746082949812f, 0.02270420949825f, 0.04546865930473f,
      0.07266113929591f, 0.09885108575264f, 0.11793710567217f, 0.125f };
   static const float g0_12[7] = {
      0.04081179924692f, 0.03812810994926f, 0.05144908135699f,
      0.06399831151592f, 0.07428313801106f, 0.08100347892914f,
      0.08333333333333f };
   static const float g1_8[7]  = {
      0.01565675600122f, 0.03752716391991f, 0.05417891378782f,
      0.08417044116767f, 0.10307344158036f, 0.12222452249753f, 0.125f };
   static const float g2_4[7]  = {
      -0.05908211155639f, -0.04871498374946f, 0.0f, 0.07778723915851f,
      0.16486303567403f, 0.23279856662996f, 0.25f };
   /* iid dequantised, default steps then fine steps (Table 8.25) */
   static const double iid_dq[46] = {
      0.05623413251903, 0.12589254117942, 0.19952623149689,
      0.31622776601684, 0.44668359215096, 0.63095734448019,
      0.79432823472428, 1, 1.25892541179417, 1.58489319246111,
      2.23872113856834, 3.16227766016838, 5.01187233627272,
      7.94328234724282, 17.7827941003892,
      0.00316227766017, 0.00562341325190, 0.01, 0.01778279410039,
      0.03162277660168, 0.05623413251903, 0.07943282347243,
      0.11220184543020, 0.15848931924611, 0.22387211385683,
      0.31622776601684, 0.39810717055350, 0.50118723362727,
      0.63095734448019, 0.79432823472428, 1, 1.25892541179417,
      1.58489319246111, 1.99526231496888, 2.51188643150958,
      3.16227766016838, 4.46683592150963, 6.30957344480193,
      8.91250938133745, 12.5892541179417, 17.7827941003892,
      31.6227766016838, 56.2341325190349, 100, 177.827941003892,
      316.227766016837 };
   static const float icc_dq[8] = {
      1, 0.937f, 0.84118f, 0.60092f, 0.36764f, 0, -0.589f, -1 };
   static const float acos_icc_dq[8] = {
      0, 0.35685527f, 0.57133466f, 0.92614472f, 1.1943263f,
      (float)(M_PI / 2), 2.2006171f, (float)M_PI };
   static const int8_t f_center_20[10] = {
      -3, -1, 1, 3, 5, 7, 10, 14, 18, 22 };
   static const int8_t f_center_34[32] = {
        2,  6, 10, 14,  18, 22, 26, 30, 34, -10, -6, -2, 51, 57, 15, 21,
       27, 33, 39, 45,  54, 66, 78, 42, 102, 66, 78, 90, 102, 114, 126, 90 };
   static const float frac_links[3] = { 0.43f, 0.75f, 0.347f };
   static const float pd_cos[8] = {
      1, 0.70710678f, 0, -0.70710678f, -1, -0.70710678f, 0, 0.70710678f };
   static const float pd_sin[8] = {
      0, 0.70710678f, 1, 0.70710678f, 0, -0.70710678f, -1, -0.70710678f };
   int i, j, k, m;

   for (i = 0; i < 8; i++)
      for (j = 0; j < 8; j++)
         for (k = 0; k < 8; k++)
         {
            float re  = 0.25f * pd_cos[i] + 0.5f * pd_cos[j] + pd_cos[k];
            float im  = 0.25f * pd_sin[i] + 0.5f * pd_sin[j] + pd_sin[k];
            float mag = (float)(1.0 / sqrt((double)re * re + (double)im * im));
            t->pd_re[i * 64 + j * 8 + k] = re * mag;
            t->pd_im[i * 64 + j * 8 + k] = im * mag;
         }

   for (i = 0; i < 46; i++)
   {
      float c  = (float)iid_dq[i];
      float c1 = (float)sqrt(2.0) / (float)sqrt(1.0f + c * c);
      float c2 = c * c1;
      for (j = 0; j < 8; j++)
      {
         /* mixing procedure R_a (icc modes 0-2) */
         float alpha = 0.5f * acos_icc_dq[j];
         float beta  = alpha * (c1 - c2) * 0.70710678f;
         float rho, gamma, mu;
         t->HA[i][j][0] = c2 * (float)cos(beta + alpha);
         t->HA[i][j][1] = c1 * (float)cos(beta - alpha);
         t->HA[i][j][2] = c2 * (float)sin(beta + alpha);
         t->HA[i][j][3] = c1 * (float)sin(beta - alpha);
         /* and R_b (icc modes 3-5) */
         rho   = icc_dq[j] > 0.05f ? icc_dq[j] : 0.05f;
         alpha = 0.5f * (float)atan2(2.0f * c * rho, c * c - 1.0f);
         mu    = c + 1.0f / c;
         mu    = (float)sqrt(1 + (4 * rho * rho - 4) / (mu * mu));
         gamma = (float)atan(sqrt((1.0f - mu) / (1.0f + mu)));
         if (alpha < 0)
            alpha += (float)(M_PI / 2);
         t->HB[i][j][0] =  1.41421356f * (float)cos(alpha) * (float)cos(gamma);
         t->HB[i][j][1] =  1.41421356f * (float)sin(alpha) * (float)cos(gamma);
         t->HB[i][j][2] = -1.41421356f * (float)sin(alpha) * (float)sin(gamma);
         t->HB[i][j][3] =  1.41421356f * (float)cos(alpha) * (float)sin(gamma);
      }
   }

   for (j = 0; j < 2; j++)
      for (k = 0; k < raac_ps_nr_ap_bands[j]; k++)
      {
         double fc, theta;
         if (!j)
            fc = k < 10 ? f_center_20[k] * 0.125 : k - 6.5;
         else
            fc = k < 32 ? f_center_34[k] / 24.0 : k - 26.5;
         for (m = 0; m < RAAC_PS_LINKS; m++)
         {
            theta = -M_PI * frac_links[m] * fc;
            t->q_fract[j][k][m][0] = (float)cos(theta);
            t->q_fract[j][k][m][1] = (float)sin(theta);
         }
         theta = -M_PI * 0.39 * fc;
         t->phi_fract[j][k][0] = (float)cos(theta);
         t->phi_fract[j][k][1] = (float)sin(theta);
      }

   raac_ps_make_filter(t->f20_0_8,  g0_8,   8);
   raac_ps_make_filter(t->f34_0_12, g0_12, 12);
   raac_ps_make_filter(t->f34_1_8,  g1_8,   8);
   raac_ps_make_filter(t->f34_2_4,  g2_4,   4);
}

/* One envelope of parameters, delta coded across frequency or, with
 * dt, against the envelope before. Returns -1 on a value out of range. */
static int raac_ps_read_par(raac_bits *b, raac_ps *ps,
      int8_t (*par)[RAAC_PS_MAX_PAR], int num, int book, int offset,
      int e, int dt, int mask, int max_abs)
{
   int i, v = 0;
   int e_prev = e ? e - 1 : ps->num_env_old - 1;
   if (e_prev < 0)
      e_prev = 0;
   for (i = 0; i < num; i++)
   {
      int sym = raac_sbr_huff(b, &raac_ps_books[book]);
      if (sym < 0)
         return -1;
      if (dt)
         v = par[e_prev][i] + sym + offset;
      else
         v += sym + offset;
      if (mask)
         v &= mask;
      par[e][i] = (int8_t)v;
      if (!mask && (v < -max_abs || v > max_abs))
         return -1;
   }
   return 0;
}

static void raac_ps_clear_par(raac_ps *ps)
{
   memset(ps->iid_par, 0, sizeof(ps->iid_par));
   memset(ps->icc_par, 0, sizeof(ps->icc_par));
   memset(ps->ipd_par, 0, sizeof(ps->ipd_par));
   memset(ps->opd_par, 0, sizeof(ps->opd_par));
}

/* ps_data (14496-3 Table 8.1). Returns the bits it took, never more
 * than bits_left; on an error it takes them all and stops PS until the
 * next header. */
static int raac_ps_read(raac_ps *ps, raac_bits *b, int bits_left)
{
   static const int8_t num_env_tab[2][4] = { { 0, 1, 2, 4 },
                                              { 1, 2, 3, 4 } };
   size_t start_pos = b->pos;
   int    e, header, used;

   header = (int)raac_getbits(b, 1);
   if (header)
   {
      ps->enable_iid = (int)raac_getbits(b, 1);
      if (ps->enable_iid)
      {
         int mode = (int)raac_getbits(b, 3);
         if (mode > 5)
            goto err;
         ps->nr_iid_par    = raac_ps_nr_par[mode];
         ps->iid_quant     = mode > 2;
         ps->nr_ipdopd_par = raac_ps_nr_pd[mode];
      }
      ps->enable_icc = (int)raac_getbits(b, 1);
      if (ps->enable_icc)
      {
         ps->icc_mode = (int)raac_getbits(b, 3);
         if (ps->icc_mode > 5)
            goto err;
         ps->nr_icc_par = raac_ps_nr_par[ps->icc_mode];
      }
      ps->enable_ext = (int)raac_getbits(b, 1);
   }

   {
      int frame_class = (int)raac_getbits(b, 1);
      ps->num_env_old = ps->num_env;
      ps->num_env     = num_env_tab[frame_class][raac_getbits(b, 2)];
      ps->border[0]   = -1;
      if (frame_class)
      {
         for (e = 1; e <= ps->num_env; e++)
         {
            ps->border[e] = (int)raac_getbits(b, 5);
            if (ps->border[e] < ps->border[e - 1])
               goto err;
         }
      }
      else
      {
         int sh = ps->num_env == 4 ? 2 : ps->num_env == 2 ? 1 : 0;
         for (e = 1; e <= ps->num_env; e++)
            ps->border[e] = (e * 32 >> sh) - 1;
      }
   }

   if (ps->enable_iid)
   {
      for (e = 0; e < ps->num_env; e++)
      {
         int dt = (int)raac_getbits(b, 1);
         if (raac_ps_read_par(b, ps, ps->iid_par, ps->nr_iid_par,
               ps->iid_quant ? dt : 2 + dt, ps->iid_quant ? -30 : -14,
               e, dt, 0, 7 + 8 * ps->iid_quant) < 0)
            goto err;
      }
   }
   else
      memset(ps->iid_par, 0, sizeof(ps->iid_par));

   if (ps->enable_icc)
   {
      for (e = 0; e < ps->num_env; e++)
      {
         int dt = (int)raac_getbits(b, 1);
         if (raac_ps_read_par(b, ps, ps->icc_par, ps->nr_icc_par, 4 + dt,
               -7, e, dt, 0, 7) < 0)
            goto err;
         for (used = 0; used < ps->nr_icc_par; used++)
            if (ps->icc_par[e][used] < 0)
               goto err;
      }
   }
   else
      memset(ps->icc_par, 0, sizeof(ps->icc_par));

   if (ps->enable_ext)
   {
      int cnt = (int)raac_getbits(b, 4);
      if (cnt == 15)
         cnt += (int)raac_getbits(b, 8);
      cnt *= 8;
      while (cnt > 7)
      {
         int    id = (int)raac_getbits(b, 2);
         size_t at = b->pos;
         if (id == 0)
         {
            /* ps_extension: ipd/opd */
            ps->enable_ipdopd = (int)raac_getbits(b, 1);
            if (ps->enable_ipdopd)
               for (e = 0; e < ps->num_env; e++)
               {
                  int dt = (int)raac_getbits(b, 1);
                  if (raac_ps_read_par(b, ps, ps->ipd_par, ps->nr_ipdopd_par,
                        6 + dt, 0, e, dt, 7, 0) < 0)
                     goto err;
                  dt = (int)raac_getbits(b, 1);
                  if (raac_ps_read_par(b, ps, ps->opd_par, ps->nr_ipdopd_par,
                        8 + dt, 0, e, dt, 7, 0) < 0)
                     goto err;
               }
            raac_getbits(b, 1);   /* reserved_ps */
         }
         cnt -= 2 + (int)(b->pos - at);
      }
      if (cnt < 0)
         goto err;
      b->pos += (size_t)cnt;
   }

   /* the last envelope ends at the frame end; when it does not, one
    * more envelope repeats the last parameters up to it */
   if (!ps->num_env || ps->border[ps->num_env] < 31)
   {
      int src = ps->num_env ? ps->num_env - 1 : ps->num_env_old - 1;
      if (src >= 0 && src != ps->num_env)
      {
         memcpy(ps->iid_par[ps->num_env], ps->iid_par[src],
               sizeof(ps->iid_par[0]));
         memcpy(ps->icc_par[ps->num_env], ps->icc_par[src],
               sizeof(ps->icc_par[0]));
         memcpy(ps->ipd_par[ps->num_env], ps->ipd_par[src],
               sizeof(ps->ipd_par[0]));
         memcpy(ps->opd_par[ps->num_env], ps->opd_par[src],
               sizeof(ps->opd_par[0]));
      }
      /* a previous frame's envelope may be of the other iid resolution */
      for (e = 0; e < ps->nr_iid_par; e++)
      {
         int v = ps->iid_par[ps->num_env][e];
         if (ps->enable_iid && (v < -7 - 8 * ps->iid_quant
                  || v > 7 + 8 * ps->iid_quant))
            goto err;
      }
      ps->num_env++;
      ps->border[ps->num_env] = 31;
   }

   ps->is34_old = ps->is34;
   if (ps->enable_iid || ps->enable_icc)
      ps->is34 = (ps->enable_iid && ps->nr_iid_par == 34)
              || (ps->enable_icc && ps->nr_icc_par == 34);

   if (!ps->enable_ipdopd)
   {
      memset(ps->ipd_par, 0, sizeof(ps->ipd_par));
      memset(ps->opd_par, 0, sizeof(ps->opd_par));
   }
   if (header)
      ps->start = 1;

   if (b->err)
      goto err;
   used = (int)(b->pos - start_pos);
   if (used <= bits_left)
      return used;
err:
   ps->start = 0;
   b->err    = 0;
   b->pos    = start_pos + (size_t)bits_left;
   raac_ps_clear_par(ps);
   return bits_left;
}

/* out[i] = sum over the 13 taps of filter * in, for each of n bands
 * of filter, stored stride bands apart */
static void raac_ps_hybrid_cx(float (*out)[2], const float (*in)[2],
      const float (*f)[13][2], int stride, int n)
{
   int q, j;
   for (q = 0; q < n; q++)
   {
      float re = 0.0f, im = 0.0f;
      for (j = 0; j < 13; j++)
      {
         re += f[q][j][0] * in[j][0] - f[q][j][1] * in[j][1];
         im += f[q][j][0] * in[j][1] + f[q][j][1] * in[j][0];
      }
      out[q * stride][0] = re;
      out[q * stride][1] = im;
   }
}

/* two real-filtered halves of a band, the upper first when reverse */
static void raac_ps_hybrid2(const float (*in)[2], float (*out)[32][2],
      int reverse)
{
   static const float g1[7] = { 0.0f, 0.01899487526049f, 0.0f,
      -0.07293139167538f, 0.0f, 0.30596630545168f, 0.5f };
   int i, j;
   for (i = 0; i < 32; i++, in++)
   {
      float re_in = g1[6] * in[6][0], im_in = g1[6] * in[6][1];
      float re_op = 0.0f, im_op = 0.0f;
      for (j = 1; j < 6; j += 2)
      {
         re_op += g1[j] * (in[j][0] + in[12 - j][0]);
         im_op += g1[j] * (in[j][1] + in[12 - j][1]);
      }
      out[ reverse][i][0] = re_in + re_op;
      out[ reverse][i][1] = im_in + im_op;
      out[!reverse][i][0] = re_in - re_op;
      out[!reverse][i][1] = im_in - im_op;
   }
}

static void raac_ps_hybrid_analysis(raac_ps *ps, const raac_ps_tables *t,
      float (*out)[32][2], float X[2][38][64])
{
   int i, j, k;
   for (i = 0; i < 5; i++)
      for (j = 0; j < 38; j++)
      {
         ps->in_buf[i][j + 6][0] = X[0][j][i];
         ps->in_buf[i][j + 6][1] = X[1][j][i];
      }
   if (ps->is34)
   {
      for (i = 0; i < 32; i++)
      {
         raac_ps_hybrid_cx(&out[ 0][i], (const float (*)[2])ps->in_buf[0] + i,
               t->f34_0_12, 32, 12);
         raac_ps_hybrid_cx(&out[12][i], (const float (*)[2])ps->in_buf[1] + i,
               t->f34_1_8, 32, 8);
         raac_ps_hybrid_cx(&out[20][i], (const float (*)[2])ps->in_buf[2] + i,
               t->f34_2_4, 32, 4);
         raac_ps_hybrid_cx(&out[24][i], (const float (*)[2])ps->in_buf[3] + i,
               t->f34_2_4, 32, 4);
         raac_ps_hybrid_cx(&out[28][i], (const float (*)[2])ps->in_buf[4] + i,
               t->f34_2_4, 32, 4);
      }
      k = 27;
   }
   else
   {
      for (i = 0; i < 32; i++)
      {
         float tmp[8][2];
         raac_ps_hybrid_cx(tmp, (const float (*)[2])ps->in_buf[0] + i,
               t->f20_0_8, 1, 8);
         out[0][i][0] = tmp[6][0];
         out[0][i][1] = tmp[6][1];
         out[1][i][0] = tmp[7][0];
         out[1][i][1] = tmp[7][1];
         out[2][i][0] = tmp[0][0];
         out[2][i][1] = tmp[0][1];
         out[3][i][0] = tmp[1][0];
         out[3][i][1] = tmp[1][1];
         out[4][i][0] = tmp[2][0] + tmp[5][0];
         out[4][i][1] = tmp[2][1] + tmp[5][1];
         out[5][i][0] = tmp[3][0] + tmp[4][0];
         out[5][i][1] = tmp[3][1] + tmp[4][1];
      }
      raac_ps_hybrid2((const float (*)[2])ps->in_buf[1], out + 6, 1);
      raac_ps_hybrid2((const float (*)[2])ps->in_buf[2], out + 8, 0);
      k = 7;
   }
   /* the remaining QMF bands pass through */
   for (i = ps->is34 ? 5 : 3; i < 64; i++)
      for (j = 0; j < 32; j++)
      {
         out[k + i][j][0] = X[0][j][i];
         out[k + i][j][1] = X[1][j][i];
      }
   for (i = 0; i < 5; i++)
      memcpy(ps->in_buf[i], ps->in_buf[i] + 32, 6 * sizeof(ps->in_buf[i][0]));
}

static void raac_ps_hybrid_synthesis(float X[2][38][64], float (*in)[32][2],
      int is34)
{
   int i, n, k;
   for (n = 0; n < 32; n++)
   {
      for (k = 0; k < 5; k++)
      {
         X[0][n][k] = 0.0f;
         X[1][n][k] = 0.0f;
      }
      if (is34)
      {
         static const int8_t first[6] = { 0, 12, 20, 24, 28, 32 };
         for (k = 0; k < 5; k++)
            for (i = first[k]; i < first[k + 1]; i++)
            {
               X[0][n][k] += in[i][n][0];
               X[1][n][k] += in[i][n][1];
            }
      }
      else
      {
         static const int8_t first[4] = { 0, 6, 8, 10 };
         for (k = 0; k < 3; k++)
            for (i = first[k]; i < first[k + 1]; i++)
            {
               X[0][n][k] += in[i][n][0];
               X[1][n][k] += in[i][n][1];
            }
      }
   }
   for (k = is34 ? 5 : 3; k < 64; k++)
      for (n = 0; n < 32; n++)
      {
         X[0][n][k] = in[k + (is34 ? 27 : 7)][n][0];
         X[1][n][k] = in[k + (is34 ? 27 : 7)][n][1];
      }
}

/* the decorrelated signal d from s: transient-attenuated all-pass
 * chains in the low bands, plain delays above (8.6.4.5) */
static void raac_ps_decorrelate(raac_ps *ps, const raac_ps_tables *t,
      float work[38][64], float (*out)[32][2], float (*s)[32][2])
{
   static const float a[RAAC_PS_LINKS] = {
      0.65143905753106f, 0.56471812200776f, 0.48954165955695f };
   const int     is34   = ps->is34;
   const int8_t *k_to_i = is34 ? raac_ps_k_to_i_34 : raac_ps_k_to_i_20;
   int i, k, m, n;

   /* Hybrid analysis has consumed the mono matrix. Its real plane
    * holds one row per parameter band until synthesis replaces it. */
   for (i = 0; i < raac_ps_nr_par_bands[is34]; i++)
      memset(work[i], 0, 32 * sizeof(float));
   if (is34 != ps->is34_old)
   {
      memset(ps->peak_decay_nrg,         0, sizeof(ps->peak_decay_nrg));
      memset(ps->power_smooth,           0, sizeof(ps->power_smooth));
      memset(ps->peak_decay_diff_smooth, 0, sizeof(ps->peak_decay_diff_smooth));
      memset(ps->delay,                  0, sizeof(ps->delay));
      memset(ps->ap_delay,               0, sizeof(ps->ap_delay));
   }

   for (k = 0; k < raac_ps_nr_bands[is34]; k++)
   {
      float *p = work[k_to_i[k]];
      for (n = 0; n < 32; n++)
         p[n] += s[k][n][0] * s[k][n][0] + s[k][n][1] * s[k][n][1];
   }

   /* Each power value becomes its gain after its last use. */
   for (i = 0; i < raac_ps_nr_par_bands[is34]; i++)
      for (n = 0; n < 32; n++)
      {
         float decayed = 0.76592833836465f * ps->peak_decay_nrg[i];
         float denom;
         ps->peak_decay_nrg[i] = decayed > work[i][n]
                               ? decayed : work[i][n];
         ps->power_smooth[i] += 0.25f * (work[i][n]
               - ps->power_smooth[i]);
         ps->peak_decay_diff_smooth[i] += 0.25f * (ps->peak_decay_nrg[i]
               - work[i][n] - ps->peak_decay_diff_smooth[i]);
         denom = 1.5f * ps->peak_decay_diff_smooth[i];
         work[i][n] = denom > ps->power_smooth[i]
                        ? ps->power_smooth[i] / denom : 1.0f;
      }

   /* Read the current frame directly from the hybrid analysis.
    * Only the first lag samples come from the previous frame. */
   for (k = 0; k < raac_ps_nr_ap_bands[is34]; k++)
   {
      const float *gain = work[k_to_i[k]];
      const float *phi  = t->phi_fract[is34][k];
      const float (*q)[2] = (const float (*)[2])t->q_fract[is34][k];
      unsigned head = ps->ap_head % RAAC_PS_AP_DELAY;
      float slope = 1.0f - 0.05f * (float)(k - raac_ps_decay_cutoff[is34]);
      float ag[RAAC_PS_LINKS];
      if (slope < 0.0f)
         slope = 0.0f;
      if (slope > 1.0f)
         slope = 1.0f;
      for (m = 0; m < RAAC_PS_LINKS; m++)
         ag[m] = a[m] * slope;
      for (n = 0; n < 32; n++)
      {
         const float *d = n < 2 ? ps->delay[k][n] : s[k][n - 2];
         float in_re = d[0] * phi[0] - d[1] * phi[1];
         float in_im = d[0] * phi[1] + d[1] * phi[0];
         for (m = 0; m < RAAC_PS_LINKS; m++)
         {
            float (*ap)[2] = ps->ap_delay[k][m];
            /* The three links read three, four and five slots back. */
            unsigned tap = (head + 2 - m) % RAAC_PS_AP_DELAY;
            float lre = ap[tap][0], lim = ap[tap][1];
            float apd_re = in_re, apd_im = in_im;
            float a_re = ag[m] * in_re, a_im = ag[m] * in_im;
            in_re = lre * q[m][0] - lim * q[m][1] - a_re;
            in_im = lre * q[m][1] + lim * q[m][0] - a_im;
            ap[head][0] = apd_re + ag[m] * in_re;
            ap[head][1] = apd_im + ag[m] * in_im;
         }
         if (++head == RAAC_PS_AP_DELAY)
            head = 0;
         out[k][n][0] = gain[n] * in_re;
         out[k][n][1] = gain[n] * in_im;
      }
      memcpy(ps->delay[k], s[k] + 30, 2 * sizeof(s[k][0]));
   }
   ps->ap_head = (ps->ap_head + 32) % RAAC_PS_AP_DELAY;
   for (; k < raac_ps_nr_bands[is34]; k++)
   {
      const float *gain = work[k_to_i[k]];
      int          lag  = k < raac_ps_short_delay[is34] ? 14 : 1;
      for (n = 0; n < 32; n++)
      {
         const float *d = n < lag ? ps->delay[k][n] : s[k][n - lag];
         out[k][n][0] = gain[n] * d[0];
         out[k][n][1] = gain[n] * d[1];
      }
      memcpy(ps->delay[k], s[k] + 32 - lag, lag * sizeof(s[k][0]));
   }
}

/* parameters to the 20 or 34 band resolution (Tables 8.46 and 8.47) */
static void raac_ps_map_34_to_20(int8_t *o, const int8_t *p, int full)
{
   o[ 0] = (int8_t)((2 * p[ 0] + p[ 1]) / 3);
   o[ 1] = (int8_t)((p[ 1] + 2 * p[ 2]) / 3);
   o[ 2] = (int8_t)((2 * p[ 3] + p[ 4]) / 3);
   o[ 3] = (int8_t)((p[ 4] + 2 * p[ 5]) / 3);
   o[ 4] = (int8_t)((p[ 6] + p[ 7]) / 2);
   o[ 5] = (int8_t)((p[ 8] + p[ 9]) / 2);
   o[ 6] = p[10];
   o[ 7] = p[11];
   o[ 8] = (int8_t)((p[12] + p[13]) / 2);
   o[ 9] = (int8_t)((p[14] + p[15]) / 2);
   o[10] = p[16];
   if (full)
   {
      o[11] = p[17];
      o[12] = p[18];
      o[13] = p[19];
      o[14] = (int8_t)((p[20] + p[21]) / 2);
      o[15] = (int8_t)((p[22] + p[23]) / 2);
      o[16] = (int8_t)((p[24] + p[25]) / 2);
      o[17] = (int8_t)((p[26] + p[27]) / 2);
      o[18] = (int8_t)((p[28] + p[29] + p[30] + p[31]) / 4);
      o[19] = (int8_t)((p[32] + p[33]) / 2);
   }
}

static void raac_ps_map_10_to_20(int8_t *o, const int8_t *p, int full)
{
   int b = full ? 9 : 4;
   if (!full)
      o[10] = 0;
   for (; b >= 0; b--)
      o[2 * b + 1] = o[2 * b] = p[b];
}

/* 34-band position of each 20-band parameter, and of each 10-band one */
static const int8_t raac_ps_20_of_34[34] = {
    0, -1,  1,  2, -2,  3,  4,  4,  5,  5,  6,  7,  8,  8,  9,  9, 10,
   11, 12, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18, 18, 18, 19, 19 };
static const int8_t raac_ps_10_of_34[34] = {
    0,  0,  0,  1,  1,  1,  2,  2,  2,  2,  3,  3,  4,  4,  4,  4,  5,
    5,  6,  6,  7,  7,  7,  7,  8,  8,  8,  8,  9,  9,  9,  9,  9,  9 };

static void raac_ps_map_to_34(int8_t *o, const int8_t *p, int from20,
      int full)
{
   int b, n = full ? 34 : 17;
   for (b = 0; b < n; b++)
   {
      if (!from20)
         o[b] = p[raac_ps_10_of_34[b]];
      else if (raac_ps_20_of_34[b] == -1)
         o[b] = (int8_t)((p[0] + p[1]) / 2);
      else if (raac_ps_20_of_34[b] == -2)
         o[b] = (int8_t)((p[2] + p[3]) / 2);
      else
         o[b] = p[raac_ps_20_of_34[b]];
   }
   if (!full)
      o[16] = from20 ? p[10] : 0;
}

/* a mixing value carried from 20 to 34 bands and back, in place */
static void raac_ps_val_20_to_34(float *p)
{
   float v[20];
   int   b;
   memcpy(v, p, sizeof(v));
   for (b = 0; b < 34; b++)
   {
      int s = raac_ps_20_of_34[b];
      p[b] = s == -1 ? 0.5f * (v[0] + v[1])
           : s == -2 ? 0.5f * (v[2] + v[3]) : v[s];
   }
}

static void raac_ps_val_34_to_20(float *p)
{
   p[ 0] = (2 * p[ 0] + p[ 1]) * 0.33333333f;
   p[ 1] = (p[ 1] + 2 * p[ 2]) * 0.33333333f;
   p[ 2] = (2 * p[ 3] + p[ 4]) * 0.33333333f;
   p[ 3] = (p[ 4] + 2 * p[ 5]) * 0.33333333f;
   p[ 4] = 0.5f * (p[ 6] + p[ 7]);
   p[ 5] = 0.5f * (p[ 8] + p[ 9]);
   p[ 6] = p[10];
   p[ 7] = p[11];
   p[ 8] = 0.5f * (p[12] + p[13]);
   p[ 9] = 0.5f * (p[14] + p[15]);
   p[10] = p[16];
   p[11] = p[17];
   p[12] = p[18];
   p[13] = p[19];
   p[14] = 0.5f * (p[20] + p[21]);
   p[15] = 0.5f * (p[22] + p[23]);
   p[16] = 0.5f * (p[24] + p[25]);
   p[17] = 0.5f * (p[26] + p[27]);
   p[18] = (p[28] + p[29] + p[30] + p[31]) * 0.25f;
   p[19] = 0.5f * (p[32] + p[33]);
}

/* the envelopes' parameters at the processing resolution: mapped into
 * buf, or used as they are when they already match */
static int8_t (*raac_ps_remap(int8_t (*buf)[RAAC_PS_MAX_PAR],
      int8_t (*par)[RAAC_PS_MAX_PAR], int num_par, int num_env, int is34,
      int full))[RAAC_PS_MAX_PAR]
{
   int e;
   if (is34)
   {
      if (num_par == 34 || num_par == 17)
         return par;
      for (e = 0; e < num_env; e++)
         raac_ps_map_to_34(buf[e], par[e], num_par == 20 || num_par == 11,
               full);
   }
   else
   {
      if (num_par == 20 || num_par == 11)
         return par;
      for (e = 0; e < num_env; e++)
      {
         if (num_par == 34 || num_par == 17)
            raac_ps_map_34_to_20(buf[e], par[e], full);
         else
            raac_ps_map_10_to_20(buf[e], par[e], full);
      }
   }
   return buf;
}

/* mix s (in l) and the decorrelated d (in r) into left and right
 * (8.6.4.6), the matrices interpolated linearly across each envelope */
static void raac_ps_stereo(raac_ps *ps, const raac_ps_tables *t,
      float (*l)[32][2], float (*r)[32][2])
{
   int8_t iid_buf[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t icc_buf[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t ipd_buf[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t opd_buf[RAAC_PS_MAX_ENV][RAAC_PS_MAX_PAR];
   int8_t (*iid)[RAAC_PS_MAX_PAR], (*icc)[RAAC_PS_MAX_PAR];
   int8_t (*ipd)[RAAC_PS_MAX_PAR] = ps->ipd_par;
   int8_t (*opd)[RAAC_PS_MAX_PAR] = ps->opd_par;
   const int     is34   = ps->is34;
   const int8_t *k_to_i = is34 ? raac_ps_k_to_i_34 : raac_ps_k_to_i_20;
   const float (*lut)[8][4] = (const float (*)[8][4])
         (ps->icc_mode < 3 ? t->HA : t->HB);
   int e, b, k, j, h;

   /* the previous frame's last matrices start this one */
   if (ps->num_env_old)
      for (h = 0; h < 4; h++)
         for (j = 0; j < 2; j++)
            memcpy(ps->H[h][j][0], ps->H[h][j][ps->num_env_old],
                  sizeof(ps->H[h][j][0]));

   iid = raac_ps_remap(iid_buf, ps->iid_par, ps->nr_iid_par, ps->num_env,
         is34, 1);
   icc = raac_ps_remap(icc_buf, ps->icc_par, ps->nr_icc_par, ps->num_env,
         is34, 1);
   if (ps->enable_ipdopd)
   {
      ipd = raac_ps_remap(ipd_buf, ps->ipd_par, ps->nr_ipdopd_par,
            ps->num_env, is34, 0);
      opd = raac_ps_remap(opd_buf, ps->opd_par, ps->nr_ipdopd_par,
            ps->num_env, is34, 0);
   }
   if (is34 != ps->is34_old)
   {
      for (h = 0; h < 4; h++)
         for (j = 0; j < 2; j++)
         {
            if (is34)
               raac_ps_val_20_to_34(ps->H[h][j][0]);
            else
               raac_ps_val_34_to_20(ps->H[h][j][0]);
         }
      memset(ps->ipd_hist, 0, sizeof(ps->ipd_hist));
      memset(ps->opd_hist, 0, sizeof(ps->opd_hist));
   }

   for (e = 0; e < ps->num_env; e++)
   {
      int   start = ps->border[e], stop = ps->border[e + 1];
      float width = 1.0f / (float)(stop - start ? stop - start : 1);

      for (b = 0; b < raac_ps_nr_par_bands[is34]; b++)
      {
         const float *m = lut[iid[e][b] + 7 + 23 * ps->iid_quant][icc[e][b]];
         float hr[4];
         hr[0] = m[0];
         hr[1] = m[1];
         hr[2] = m[2];
         hr[3] = m[3];
         if (ps->enable_ipdopd && b < raac_ps_nr_pd_bands[is34])
         {
            int   oi = ps->opd_hist[b] * 8 + opd[e][b];
            int   ii = ps->ipd_hist[b] * 8 + ipd[e][b];
            float ore = t->pd_re[oi], oim = t->pd_im[oi];
            float ire = t->pd_re[ii], iim = t->pd_im[ii];
            float adj_re = ore * ire + oim * iim;
            float adj_im = oim * ire - ore * iim;
            ps->opd_hist[b] = (int8_t)(oi & 0x3F);
            ps->ipd_hist[b] = (int8_t)(ii & 0x3F);
            ps->H[0][1][e + 1][b] = hr[0] * oim;
            ps->H[1][1][e + 1][b] = hr[1] * adj_im;
            ps->H[2][1][e + 1][b] = hr[2] * oim;
            ps->H[3][1][e + 1][b] = hr[3] * adj_im;
            hr[0] *= ore;
            hr[1] *= adj_re;
            hr[2] *= ore;
            hr[3] *= adj_re;
         }
         for (h = 0; h < 4; h++)
            ps->H[h][0][e + 1][b] = hr[h];
      }

      if (stop == start)
         continue;
      for (k = 0; k < raac_ps_nr_bands[is34]; k++)
      {
         float hc[2][4], hs[2][4];
         float (*lk)[2] = l[k] + 1 + start;
         float (*rk)[2] = r[k] + 1 + start;
         int   n;
         b = k_to_i[k];
         for (h = 0; h < 4; h++)
         {
            hc[0][h] = ps->H[h][0][e][b];
            hs[0][h] = (ps->H[h][0][e + 1][b] - hc[0][h]) * width;
         }
         if (ps->enable_ipdopd)
         {
            /* the bands the hybrid filters mirror take the phase
             * the other way round */
            float sign = ((is34 && k >= 9 && k <= 13) || (!is34 && k <= 1))
                       ? -1.0f : 1.0f;
            for (h = 0; h < 4; h++)
            {
               hc[1][h] = sign * ps->H[h][1][e][b];
               hs[1][h] = (ps->H[h][1][e + 1][b] - hc[1][h]) * width;
            }
            for (n = 0; n < stop - start; n++)
            {
               float lre = lk[n][0], lim = lk[n][1];
               float rre = rk[n][0], rim = rk[n][1];
               for (h = 0; h < 4; h++)
               {
                  hc[0][h] += hs[0][h];
                  hc[1][h] += hs[1][h];
               }
               lk[n][0] = hc[0][0] * lre + hc[0][2] * rre
                        - hc[1][0] * lim - hc[1][2] * rim;
               lk[n][1] = hc[0][0] * lim + hc[0][2] * rim
                        + hc[1][0] * lre + hc[1][2] * rre;
               rk[n][0] = hc[0][1] * lre + hc[0][3] * rre
                        - hc[1][1] * lim - hc[1][3] * rim;
               rk[n][1] = hc[0][1] * lim + hc[0][3] * rim
                        + hc[1][1] * lre + hc[1][3] * rre;
            }
         }
         else
            for (n = 0; n < stop - start; n++)
            {
               float lre = lk[n][0], lim = lk[n][1];
               float rre = rk[n][0], rim = rk[n][1];
               for (h = 0; h < 4; h++)
                  hc[0][h] += hs[0][h];
               lk[n][0] = hc[0][0] * lre + hc[0][2] * rre;
               lk[n][1] = hc[0][0] * lim + hc[0][2] * rim;
               rk[n][0] = hc[0][1] * lre + hc[0][3] * rre;
               rk[n][1] = hc[0][1] * lim + hc[0][3] * rim;
            }
      }
   }
}

/* Produce both hybrid channels before reusing X for synthesis.
 * top is the first QMF band above the signal. */
static void raac_ps_apply(raac_ps *ps, const raac_ps_tables *t,
      raac_ps_hybrid left, raac_ps_hybrid right, float X[2][38][64], int top)
{
   const int is34 = ps->is34;
   top += raac_ps_nr_bands[is34] - 64;
   if (top < 0)
      top = 0;
   if (top < raac_ps_nr_bands[is34])
      memset(ps->delay + top, 0,
            (size_t)(raac_ps_nr_bands[is34] - top) * sizeof(ps->delay[0]));
   if (top < raac_ps_nr_ap_bands[is34])
      memset(ps->ap_delay + top, 0,
            (size_t)(raac_ps_nr_ap_bands[is34] - top) * sizeof(ps->ap_delay[0]));

   raac_ps_hybrid_analysis(ps, t, left, X);
   raac_ps_decorrelate(ps, t, X[0], right, left);
   raac_ps_stereo(ps, t, left, right);
}

/* CRC-10 covers the payload after the checksum, including fill bits. */
static int raac_sbr_crc_check(const raac_bits *b, size_t count)
{
   size_t at, end;
   unsigned crc = 0;
   unsigned expected;
   if (count < 2) return -1;
   expected = (raac_peek32(b) >> 18) & 0x3ff;
   at = b->offset + b->pos + 14; /* extension_type + bs_sbr_crc_bits */
   end = b->offset + b->pos + count * 8;
   for (; at < end; at++)
   {
      unsigned input = (b->buf[at >> 3] >> (7 - (at & 7))) & 1;
      unsigned high = (crc >> 9) ^ input;
      crc = ((crc << 1) ^ (high ? 0x233u : 0)) & 0x3ff;
   }
   return crc == expected ? 0 : -1;
}

static void raac_sbr_extension(raac_t *a, raac_sbr *s, raac_bits *b,
      int crc, size_t cnt)
{
   size_t limit = b->pos + cnt * 8 - 4;    /* ext type already read  */

   s->reset = 0;
   if (!s->sample_rate)
      s->sample_rate = 2 * a->sample_rate;
   if (crc)
      raac_getbits(b, 10);

   s->kx[0] = s->kx[1];
   s->m[0]  = s->m[1];

   if (raac_getbits(b, 1))     /* bs_header_flag                    */
      raac_sbr_read_header(s, b);
   if (s->reset)
   {
      if (raac_sbr_make_f_master(s) < 0 ||
            raac_sbr_make_f_derived(s) < 0)
      {
         raac_sbr_turnoff(s);
         return;
      }
   }
   if (s->start)
   {
      int ok;
      if (s->is_cpe)
         ok = raac_sbr_read_cpe(a, s, b);
      else
         ok = raac_sbr_read_sce(a, s, b);
      if (ok < 0 || b->err || b->pos > limit)
      {
#ifdef RAAC_SBR_TRACE
         fprintf(stderr, "sbr desync: ok=%d err=%d pos=%u limit=%u\n",
               ok, b->err, (unsigned)b->pos, (unsigned)limit);
#endif
         raac_sbr_turnoff(s);
         return;
      }
#ifdef RAAC_SBR_TRACE
      fprintf(stderr,
            "sbr ok: cpe=%d k0=%d k2=%d kx=%d M=%d nm=%d nq=%d nl=%d "
            "pat=%d env=%u/%u amp=%d cpl=%d slack=%d\n",
            s->is_cpe, s->k0, s->k2, s->kx[1], s->m[1], s->n_master,
            s->n_q, s->n_lim, s->num_patches, s->d[0].bs_num_env,
            s->is_cpe ? s->d[1].bs_num_env : 0, s->bs_amp_res_hdr,
            s->bs_coupling, (int)(limit - b->pos));
#endif
      if (raac_getbits(b, 1))  /* bs_extended_data                  */
      {
         int    bits = (int)raac_getbits(b, 4);
         size_t end;
         if (bits == 15)
            bits += (int)raac_getbits(b, 8);
         bits *= 8;
         end   = b->pos + (size_t)bits;
         while (bits > 7)
         {
            int id = (int)raac_getbits(b, 2);
            bits  -= 2;
            if (id == 2 && a->ps && !s->is_cpe)  /* EXTENSION_ID_PS */
               bits -= raac_ps_read(a->ps, b, bits);
            else
               break;              /* fill */
         }
         b->pos = end;
      }
      if (b->err || b->pos > limit)
         raac_sbr_turnoff(s);
   }
}

static int raac_alloc_cce(raac_t *a)
{
   a->cce = (raac_cce*)calloc(RAAC_MAX_CCE, sizeof(raac_cce));
   return a->cce != NULL;
}

static int raac_alloc_sbr(raac_t *a)
{
   a->sbr = (raac_sbr*)calloc(RAAC_MAX_SBR, sizeof(raac_sbr));
   return a->sbr != NULL;
}

/* Apply every active CCE at one coupling point to one element, in
 * element instance tag order. */
static void raac_couple_all(raac_t *a, int point, int is_cpe, int tag,
      unsigned ch0, float *pcm0, float *pcm1)
{
   int t, s;
   if (!a->cce)
      return;
   for (t = 0; t < 16; t++)
      for (s = 0; s < RAAC_MAX_CCE; s++)
         if (a->cce[s].in_use && a->cce[s].tag == t)
            raac_cce_couple(a, &a->cce[s], point, is_cpe, tag,
                  ch0, pcm0, pcm1);
}

/* Alignment is relative to the enclosing raw_data_block. */
static int raac_skip_dse(raac_bits *b)
{
   unsigned align, count;
   raac_getbits(b, 4);
   align = raac_getbits(b, 1);
   count = raac_getbits(b, 8);
   if (count == 255) count += raac_getbits(b, 8);
   if (align) b->pos = (b->pos + 7) & ~(size_t)7;
   if (b->err || b->pos > b->bits
         || count > (b->bits - b->pos) / 8) return -1;
   b->pos += (size_t)count * 8;
   return 0;
}

/* program_config_element (14496-3 4.4.1.1). Parses one PCE, leaving
 * the reader just past it. Writes the number of channel elements the
 * layout lists (SCE, CPE and LFE each count one) and the channel
 * total (CPEs count two; coupling channels add none) through the
 * optional out pointers. Returns 0, or -1 when the element is
 * truncated. byte_alignment() inside a PCE is
 * relative to the start of the enclosing structure - the ASC or the
 * raw_data_block - and the bit reader's buffer begins there in both
 * forms, so aligning the raw position is correct. */
static int raac_pce(raac_bits *b, int *elems, int *channels,
      uint8_t *pos, uint8_t *ids)
{
   int nfront, nside, nback, nlfe, nassoc, ncc;
   int i, n_elems, n_ch;
   int fsce = 0, fcpe = 0, bcpe = 0, bsce = 0, scpe = 0;
   raac_getbits(b, 4);           /* element_instance_tag       */
   raac_getbits(b, 2);           /* object_type                */
   raac_getbits(b, 4);           /* sampling_frequency_index   */
   nfront = (int)raac_getbits(b, 4);
   nside  = (int)raac_getbits(b, 4);
   nback  = (int)raac_getbits(b, 4);
   nlfe   = (int)raac_getbits(b, 2);
   nassoc = (int)raac_getbits(b, 3);
   ncc    = (int)raac_getbits(b, 4);
   if (raac_getbits(b, 1))       /* mono_mixdown_present       */
      raac_getbits(b, 4);
   if (raac_getbits(b, 1))       /* stereo_mixdown_present     */
      raac_getbits(b, 4);
   if (raac_getbits(b, 1))       /* matrix_mixdown_idx_present */
      raac_getbits(b, 3);        /* idx + pseudo_surround      */
   n_elems = nfront + nside + nback + nlfe;
   n_ch = 0;
   for (i = 0; i < nfront + nside + nback; i++)
   {
      /* element_is_cpe + element_tag_select; the speaker each channel
       * stands for follows from the group and the element's place in
       * it, as WAVE positions (raac_wave_pos), 0xFF where none fits */
      int     cpe = (int)raac_getbits(b, 1);
      uint8_t p0  = 0xFF, p1 = 0xFF;
      unsigned tag = raac_getbits(b, 4);
      if (ids && n_ch < RAAC_MAX_CH)
         ids[n_ch] = (uint8_t)((cpe ? 32 : 0) | (tag << 1));
      if (ids && cpe && n_ch + 1 < RAAC_MAX_CH)
         ids[n_ch + 1] = (uint8_t)(32 | (tag << 1) | 1);
      if (i < nfront)
      {
         if (!cpe)
            p0 = fsce++ ? 0xFF : RAAC_WAVE_FC;
         else if (fcpe++ == 0)
         {
            p0 = RAAC_WAVE_FL;
            p1 = RAAC_WAVE_FR;
         }
         else if (fcpe == 2)
         {
            p0 = RAAC_WAVE_FLC;
            p1 = RAAC_WAVE_FRC;
         }
      }
      else if (i < nfront + nside)
      {
         if (cpe && scpe++ == 0)
         {
            p0 = RAAC_WAVE_SL;
            p1 = RAAC_WAVE_SR;
         }
      }
      else if (!cpe)
         p0 = bsce++ ? 0xFF : RAAC_WAVE_BC;
      else if (bcpe++ == 0)
      {
         p0 = RAAC_WAVE_BL;
         p1 = RAAC_WAVE_BR;
      }
      if (pos && n_ch < RAAC_MAX_CH)
         pos[n_ch] = p0;
      if (pos && cpe && n_ch + 1 < RAAC_MAX_CH)
         pos[n_ch + 1] = p1;
      n_ch += cpe ? 2 : 1;
   }
   for (i = 0; i < nlfe; i++)
   {
      if (pos && n_ch + i < RAAC_MAX_CH)
         pos[n_ch + i] = i ? 0xFF : RAAC_WAVE_LFE;
   }
   n_ch += nlfe;
   for (i = 0; i < nlfe; i++)
   {
      unsigned tag = raac_getbits(b, 4);
      if (ids && n_ch - nlfe + i < RAAC_MAX_CH)
         ids[n_ch - nlfe + i] = (uint8_t)(96 | (tag << 1));
   }
   for (i = 0; i < nassoc; i++)
      raac_getbits(b, 4);        /* assoc_data_element_tag     */
   for (i = 0; i < ncc; i++)
      raac_getbits(b, 5);        /* cc_element_is_ind_sw + tag */
   b->pos = (b->pos + 7) & ~(size_t)7;   /* byte_alignment()   */
   {
      /* comment_field_bytes; read it into a local first: += would
       * leave the order of the old-pos read against the call's pos
       * advance indeterminately sequenced */
      size_t cf = (size_t)raac_getbits(b, 8);
      b->pos += cf * 8;
   }
   if (b->pos > b->bits || b->err)
      return -1;
   if (elems)
      *elems    = n_elems;
   if (channels)
      *channels = n_ch;
   return 0;
}

/* channels carried by channelConfiguration 1..7 (14496-3 Table 1.19):
 * 1 mono, 2 stereo, 3 SCE+CPE, 4 SCE+CPE+SCE, 5 SCE+2CPE,
 * 6 adds an LFE (5.1), 7 is SCE+3CPE+LFE (7.1, eight channels) */
static const uint8_t raac_chcfg_channels[8] = { 0, 1, 2, 3, 4, 5, 6, 8 };

/* WAVE speaker positions per channelConfiguration, in element
 * transmission order. 7 follows the common reading of its second
 * and third CPE as the side and back pairs. */
static const uint8_t raac_chcfg_pos[8][RAAC_MAX_CH] = {
   { 0 },
   { RAAC_WAVE_FC },
   { RAAC_WAVE_FL, RAAC_WAVE_FR },
   { RAAC_WAVE_FC, RAAC_WAVE_FL, RAAC_WAVE_FR },
   { RAAC_WAVE_FC, RAAC_WAVE_FL, RAAC_WAVE_FR, RAAC_WAVE_BC },
   { RAAC_WAVE_FC, RAAC_WAVE_FL, RAAC_WAVE_FR, RAAC_WAVE_BL,
     RAAC_WAVE_BR },
   { RAAC_WAVE_FC, RAAC_WAVE_FL, RAAC_WAVE_FR, RAAC_WAVE_BL,
     RAAC_WAVE_BR, RAAC_WAVE_LFE },
   { RAAC_WAVE_FC, RAAC_WAVE_FL, RAAC_WAVE_FR, RAAC_WAVE_SL,
     RAAC_WAVE_SR, RAAC_WAVE_BL, RAAC_WAVE_BR, RAAC_WAVE_LFE }
};

/* The WAVE order of channels at speaker positions pos: by position,
 * the order WAVEFORMATEXTENSIBLE lists its speaker bits. Returns 0,
 * or -1 when a channel has no position or two share one. */
static int raac_make_wave_map(uint8_t *map, const uint8_t *pos,
      unsigned channels)
{
   unsigned i, j, n = 0;
   unsigned used = 0;
   for (i = 0; i < channels; i++)
   {
      if (pos[i] > RAAC_WAVE_SR || (used & (1u << pos[i])))
         return -1;
      used |= 1u << pos[i];
   }
   for (j = 0; j <= RAAC_WAVE_SR; j++)
      for (i = 0; i < channels; i++)
         if (pos[i] == j)
            map[n++] = (uint8_t)i;
   return 0;
}

/* Map an explicitly coded sampling frequency onto the sampling
 * frequency index whose scalefactor band tables apply, per the
 * ranges of ISO/IEC 14496-3 Table 4.55. */
static int raac_freq_to_sfi(unsigned freq)
{
   static const unsigned lo[11] = {
      92017, 75132, 55426, 46009, 37566, 27713,
      23004, 18783, 13856, 11502, 9391
   };
   int i;
   for (i = 0; i < 11; i++)
      if (freq >= lo[i])
         return i;
   return 11;
}

/* ===== public API ===== */

static int raac_parse_config(raac_bits *source, raac_bits *pce,
      int sync_extension, raac_config *config)
{
   raac_bits b = *source;
   unsigned aot, sfi, chcfg, freq, channels, frame_960;
   unsigned sbr_explicit, ext_freq;
   uint8_t *pos = config->pos, *ids = config->ids;
   int i;
   memset(config, 0, sizeof(*config));
   memset(pos, 0xFF, sizeof(config->pos));
   memset(ids, 0xFF, sizeof(config->ids));
   aot = raac_getbits(&b, 5);
   if (aot == 31)
      aot = 32 + raac_getbits(&b, 6);
   sfi  = raac_getbits(&b, 4);
   freq = 0;
   if (sfi == 15)
      freq = raac_getbits(&b, 24); /* explicit samplingFrequency */
   chcfg = raac_getbits(&b, 4);
   sbr_explicit = 0;
   ext_freq     = 0;
   if (aot == 5 || aot == 29)
   {
      /* hierarchical HE-AAC signaling: the first rate is the core
       * codec's, the extension rate is the SBR output */
      unsigned ext_sfi = raac_getbits(&b, 4);
      if (ext_sfi == 15)
         ext_freq = raac_getbits(&b, 24);
      else if (ext_sfi > 12)
         return -1;
      else
         ext_freq = raac_sample_rates[ext_sfi];
      sbr_explicit = 1;
      aot = raac_getbits(&b, 5);
      if (aot == 31)
         aot = 32 + raac_getbits(&b, 6);
   }
   if (aot != 2) /* AAC-LC core only */
      return -1;
   if (sfi == 15)
   {
      if (!freq)
         return -1;
      sfi = (unsigned)raac_freq_to_sfi(freq);
   }
   else if (sfi > 12)
      return -1;
   else
      freq = raac_sample_rates[sfi];
   if (chcfg > 7)
      return -1;
   frame_960 = raac_getbits(&b, 1); /* frameLengthFlag: 960 frames */
   if (raac_getbits(&b, 1)) /* dependsOnCoreCoder */
      return -1;
   if (raac_getbits(&b, 1)) /* extensionFlag */
      return -1;
   if (chcfg == 0)
   {
      /* PCE slots keep each element's overlap history at a fixed index. */
      int elems = 0, nch = 0;
      if (raac_pce(pce ? pce : &b, &elems, &nch, pos, ids) < 0)
         return -1;
      if (nch < 1 || nch > RAAC_MAX_CH)
         return -1;
      channels = (unsigned)nch;
      for (i = 0; i < nch; i++)
      {
         int j;
         for (j = 0; j < i; j++)
            if (ids[i] == ids[j]) return -1;
      }
   }
   else
   {
      channels = raac_chcfg_channels[chcfg];
      memcpy(pos, raac_chcfg_pos[chcfg], sizeof(config->pos));
   }
   if (b.err)
      return -1;

   /* backward-compatible signaling: a syncExtension after the
    * GASpecificConfig carries sbrPresentFlag for players that parse
    * it; older decoders stop reading at the config end */
   if (sync_extension && !sbr_explicit && b.bits - b.pos >= 16)
   {
      if (raac_getbits(&b, 11) == 0x2b7)
      {
         unsigned ext_aot = raac_getbits(&b, 5);
         if (ext_aot == 31)
            ext_aot = 32 + raac_getbits(&b, 6);
         if (ext_aot == 5 && raac_getbits(&b, 1))
         {
            unsigned ext_sfi = raac_getbits(&b, 4);
            if (ext_sfi == 15)
               ext_freq = raac_getbits(&b, 24);
            else if (ext_sfi <= 12)
               ext_freq = raac_sample_rates[ext_sfi];
            if (sync_extension > 1 && (!ext_freq || b.err)) return -1;
            if (!b.err && ext_freq)
               sbr_explicit = 1;
         }
      }
      /* trailing garbage after the config is not an open failure */
      if (sync_extension > 1 && b.err) return -1;
      b.err = 0;
   }

   config->aot = aot;
   config->sfi = sfi;
   config->chcfg = chcfg;
   config->freq = freq;
   config->channels = channels;
   config->frame_960 = frame_960;
   config->sbr_explicit = sbr_explicit;
   config->ext_freq = ext_freq;
   *source = b;
   return 0;
}

static raac_t *raac_open_parsed(const raac_config *config)
{
   raac_t *a;
   unsigned sfi = config->sfi, chcfg = config->chcfg, freq = config->freq;
   unsigned channels = config->channels, frame_960 = config->frame_960;
   unsigned sbr_explicit = config->sbr_explicit, ext_freq = config->ext_freq;
   const uint8_t *pos = config->pos, *ids = config->ids;
   int i, sbr_mode = 0;
   size_t pcm_bytes = channels * sizeof(*a->pcm);

   /* output-rate contract, fixed for the life of the instance:
    * - explicit SBR signaling at twice the core rate turns the
    *   doubled-rate path on (960-frame SBR is not a thing; an
    *   explicitly signaled 960 stream is malformed)
    * - explicit signaling at the core rate is downsampled SBR,
    *   which is not synthesised: the stream decodes as plain LC
    * - without signaling, cores at 16-24 kHz are upsampled from
    *   the first frame, so streams revealing SBR data mid-stream
    *   never switch rates; genuinely plain LC in that window costs
    *   one QMF pair per frame and reports the doubled rate */
   if (sbr_explicit)
   {
      if (frame_960 || (ext_freq != freq && ext_freq != freq * 2))
         return NULL;
      if (ext_freq == freq * 2)
         sbr_mode = 1;
   }
   else if (!frame_960 && freq >= 16000 && freq <= 24000)
      sbr_mode = 1;

   /* Mono SBR consumes the whole core frame before PS reuses its
    * storage for the left hybrid bands. Output then lives in qmf. */
   if (sbr_mode && channels == 1 && pcm_bytes < sizeof(raac_ps_hybrid))
      pcm_bytes = sizeof(raac_ps_hybrid);
   if (!(a = (raac_t*)calloc(1, sizeof(*a) + channels * sizeof(raac_ch)
               + pcm_bytes)))
      return NULL;
   a->ch = (raac_ch*)(a + 1);
   a->pcm = (float (*)[RAAC_FRAME])(a->ch + channels);
   a->config = *config;
   a->sfi         = (int)sfi;
   a->sample_rate = freq;
   a->channels    = channels;
   a->frame_len   = frame_960 ? 960 : 1024;
   a->noise_state = 0x1f2e3d4cu;
   a->pce_layout = chcfg == 0;
   memcpy(a->pce_ids, ids, sizeof(a->pce_ids));
   for (i = 0; i < RAAC_MAX_CH; i++)
   {
      a->out_map[i] = (uint8_t)i;
      a->stream_map[i] = (uint8_t)i;
   }
   a->has_wave_map = raac_make_wave_map(a->wave_map, pos, channels) == 0;

   a->sbr_mode = sbr_mode;
   a->out_rate = freq;
   a->out_channels = channels;
   if (a->sbr_mode)
   {
      /* mono SBR may carry parametric stereo, so it is decoded to two
       * channels throughout, the same signal in both without it */
      if (channels == 1)
      {
         a->out_channels = 2;
         a->ps  = (raac_ps*)calloc(1, sizeof(raac_ps));
         a->pst = (raac_ps_tables*)malloc(sizeof(raac_ps_tables));
         if (a->pst)
            raac_ps_tables_init(a->pst);
         a->wave_map[0]  = 0;
         a->wave_map[1]  = 1;
         a->has_wave_map = 1;
      }
      a->out_rate = freq * 2;
      a->qmf = (raac_qmf_ch*)calloc(a->out_channels, sizeof(raac_qmf_ch));
      a->sbx = (raac_sbr_scratch*)calloc(1, sizeof(raac_sbr_scratch));
      if (!a->qmf || !a->sbx
            || (channels == 1 && (!a->ps || !a->pst)))
      {
         raac_close(a);
         return NULL;
      }
   }

   {
      size_t used = 0;
      for (i = 0; i < 11; i++)
      {
         int count = raac_huff_build(&a->spec[i], a->huff_lut + used,
               RAAC_HUFF_CAP - used, raac_hcb_code[i], NULL,
               raac_hcb_bits[i], raac_hcb_size[i], i + 1);
         if (count < 0)
         {
            raac_close(a);
            return NULL;
         }
         used += (size_t)count;
      }
      if (raac_huff_build(&a->sfh, a->huff_lut + used, RAAC_HUFF_CAP - used,
               NULL, raac_sf_code, raac_sf_bits, 121, 0) < 0)
      {
         raac_close(a);
         return NULL;
      }
   }
   raac_fft_tables(a);
   {
      int nl = (int)a->frame_len * 2;   /* 2048 or 1920 */
      int ns = nl / 8;                  /*  256 or  240 */
      raac_kbd_window(a->kbd_long, nl, 4.0, a->table.kbd_kernel);
      raac_kbd_window(a->kbd_short, ns, 6.0, a->table.kbd_kernel);
      raac_sine_window(a->sine_long, nl);
      raac_sine_window(a->sine_short, ns);
      raac_make_twiddles(a->tw512_re, a->tw512_im, nl / 4, nl);
      raac_make_twiddles(a->tw64_re, a->tw64_im, ns / 4, ns);
      raac_make_twiddles(a->tw32_re, a->tw32_im, 32, 128);
   }
   for (i = 0; i < 8192; i++)
      a->table.iq43[i] = (float)pow((double)i, 4.0 / 3.0);
   for (i = 0; i <= 16; i++)
   {
      a->iq43s[16 + i] =  a->table.iq43[i];
      a->iq43s[16 - i] = -a->table.iq43[i];
   }
   for (i = 0; i < 256; i++)
      a->sf_gain[i] = (float)pow(2.0, 0.25 * (i - 100));
   return a;
}

static raac_t *raac_open_config(const uint8_t *asc, size_t asc_size,
      raac_bits *pce)
{
   raac_bits bits;
   raac_config config;
   if (!asc || asc_size < 2 || asc_size > ((size_t)-1) / 8) return NULL;
   raac_bits_init(&bits, asc, asc_size);
   if (raac_parse_config(&bits, pce, 1, &config) < 0) return NULL;
   return raac_open_parsed(&config);
}

raac_t *raac_open(const uint8_t *asc, size_t asc_size)
{
   return raac_open_config(asc, asc_size, NULL);
}

/* ISO/IEC 14496-3, 1.7.3: AudioSyncStream / AudioMuxElement. Parsing
 * walks only the current LOAS frame, never following length fields into
 * the next one. ASC and payload readers borrow that same immutable input. */
static uint32_t raac_latm_value(raac_bits *b)
{
   unsigned n = raac_getbits(b, 2) + 1;
   uint32_t value = 0;
   while (n--) value = (value << 8) | raac_getbits(b, 8);
   return value;
}

/* ISO/IEC 14496-3 1.8.4.5: CRC8, zero initial state, inverted remainder.
 * StreamMuxConfig ends before crcCheckPresent (1.7.3.1). */
static unsigned raac_latm_crc(const raac_bits *b, size_t start, size_t end)
{
   unsigned crc = 0;
   size_t at;
   for (at = b->offset + start; at < b->offset + end; at++)
   {
      unsigned input = (b->buf[at >> 3] >> (7 - (at & 7))) & 1;
      unsigned high = (crc >> 7) ^ input;
      crc = ((crc << 1) ^ (high ? 0x07u : 0)) & 0xff;
   }
   return crc ^ 0xff;
}

static int raac_loas_read(const raac_t *a, const uint8_t *frame, size_t size,
      raac_config *config, unsigned *subframes, uint32_t *other_bits,
      raac_loas_t *out)
{
   raac_bits b;
   size_t length;
   unsigned i;
   if (!frame || size < 3 || frame[0] != 0x56 || (frame[1] & 0xE0) != 0xE0)
      return -1;
   length = 3 + (((unsigned)frame[1] & 31) << 8) + frame[2];
   if (length <= 3 || length > size) return -1;
   raac_bits_init(&b, frame, length);
   b.pos = 24;
   if (raac_getbits(&b, 1))
   {
      if (!a || !a->latm_ready) return -1;
      *config = a->config;
      *subframes = a->latm_subframes;
      *other_bits = a->latm_other_bits;
   }
   else
   {
      raac_bits asc;
      size_t crc_start = b.pos, crc_end;
      unsigned version = raac_getbits(&b, 1);
      uint32_t asc_bits = 0;
      if (version)
      {
         if (raac_getbits(&b, 1)) return -1; /* audioMuxVersionA */
         raac_latm_value(&b);              /* taraBufferFullness */
      }
      if (!raac_getbits(&b, 1)) return -1; /* allStreamsSameTimeFraming */
      *subframes = raac_getbits(&b, 6) + 1;
      if (raac_getbits(&b, 4) || raac_getbits(&b, 3)) return -1;
      if (version) asc_bits = raac_latm_value(&b);
      if (b.err || b.pos > b.bits || (version &&
            (!asc_bits || asc_bits > b.bits - b.pos))) return -1;
      asc = b;
      asc.offset = b.pos;
      asc.pos = 0;
      asc.bits = version ? asc_bits : b.bits - b.pos;
      if (raac_parse_config(&asc, NULL, version ? 2 : 0, config) < 0) return -1;
      b.pos += version ? asc_bits : asc.pos;
      if (raac_getbits(&b, 3)) return -1; /* AAC variable-length framing only */
      raac_getbits(&b, 8);               /* latmBufferFullness */
      *other_bits = 0;
      if (raac_getbits(&b, 1))
      {
         if (version)
            *other_bits = raac_latm_value(&b);
         else
         {
            unsigned escape;
            do
            {
               unsigned value;
               escape = raac_getbits(&b, 1);
               value = raac_getbits(&b, 8);
               if (b.err || *other_bits > 65535 / 256) return -1;
               *other_bits = (*other_bits << 8) | value;
            } while (escape);
         }
      }
      crc_end = b.pos;
      if (raac_getbits(&b, 1)) /* crcCheckPresent */
      {
         unsigned expected = raac_getbits(&b, 8);
         if (b.err || raac_latm_crc(&b, crc_start, crc_end) != expected)
            return -1;
      }
   }
   if (a && memcmp(config, &a->config, sizeof(*config))) return -1;
   if (out)
   {
      out->frame_size = (unsigned)length;
      out->subframes = *subframes;
   }
   for (i = 0; i < *subframes; i++)
   {
      unsigned bytes = 0, value;
      do
      {
         value = raac_getbits(&b, 8);
         bytes += value;
         if (b.err || bytes > length) return -1;
      } while (value == 255);
      if (!bytes || b.pos > b.bits || bytes > (b.bits - b.pos) / 8) return -1;
      if (out)
      {
         out->bit_offset[i] = (uint32_t)b.pos;
         out->bit_count[i] = bytes * 8;
      }
      b.pos += bytes * 8;
   }
   if (b.err || b.pos > b.bits || *other_bits > b.bits - b.pos) return -1;
   b.pos += *other_bits;
   /* Only byte alignment padding may follow the declared payloads. */
   if (b.bits - b.pos > 7) return -1;
   return 0;
}

raac_t *raac_open_loas(const uint8_t *frame, size_t size)
{
   raac_config config;
   unsigned subframes;
   uint32_t other_bits;
   raac_t *a;
   if (raac_loas_read(NULL, frame, size, &config, &subframes,
            &other_bits, NULL) < 0) return NULL;
   a = raac_open_parsed(&config);
   if (!a) return NULL;
   a->latm_ready = 1;
   a->latm_subframes = subframes;
   a->latm_other_bits = other_bits;
   return a;
}

int raac_loas_parse(raac_t *a, const uint8_t *frame, size_t size,
      raac_loas_t *out)
{
   raac_config config;
   unsigned subframes;
   uint32_t other_bits;
   if (out) memset(out, 0, sizeof(*out));
   if (!a || !a->latm_ready || !out) return -1;
   if (raac_loas_read(a, frame, size, &config, &subframes,
          &other_bits, out) < 0)
   {
      memset(out, 0, sizeof(*out));
      return -1;
   }
   a->latm_subframes = subframes;
   a->latm_other_bits = other_bits;
   return 0;
}

unsigned raac_channels(const raac_t *a)    { return a ? a->out_channels : 0; }
unsigned raac_frame_len(const raac_t *a)
{
   return a ? (a->frame_len << (a->sbr_mode ? 1 : 0)) : 0;
}
unsigned raac_sample_rate(const raac_t *a) { return a ? a->out_rate : 0; }
size_t raac_last_size(const raac_t *a) { return a ? a->used : 0; }

int raac_set_channel_order(raac_t *a, enum raac_channel_order order)
{
   unsigned i;
   if (!a)
      return -1;
   if (order == RAAC_ORDER_WAVE)
   {
      if (!a->has_wave_map)
         return -1;
      memcpy(a->out_map, a->wave_map, sizeof(a->out_map));
      a->channel_order = order;
      return 0;
   }
   for (i = 0; i < RAAC_MAX_CH; i++)
      a->out_map[i] = a->stream_map[i];
   a->channel_order = RAAC_ORDER_STREAM;
   return 0;
}

int raac_adts_parse(const uint8_t *buf, size_t size, raac_adts_t *h)
{
   unsigned profile, sfi, chcfg;
   if (!buf || !h || size < 7)
      return -1;
   /* syncword 0xFFF, MPEG-4 or -2 id, layer 0 */
   if (buf[0] != 0xFF || (buf[1] & 0xF6) != 0xF0)
      return -1;
   profile = (buf[2] >> 6) & 3;   /* audio object type - 1 */
   sfi     = (buf[2] >> 2) & 15;
   chcfg   = ((unsigned)(buf[2] & 1) << 2) | (buf[3] >> 6);
   if (sfi > 12)
      return -1;
   h->frame_size  = ((unsigned)(buf[3] & 3) << 11)
                  | ((unsigned)buf[4] << 3)
                  | ((unsigned)buf[5] >> 5);
   h->raw_blocks  = (unsigned)(buf[6] & 3) + 1;
   h->header_size = (buf[1] & 1) ? 7 : 7 + 2 * h->raw_blocks;
   if (h->frame_size < h->header_size + h->raw_blocks
         + ((buf[1] & 1) || h->raw_blocks == 1 ? 0 : 2 * h->raw_blocks))
      return -1;
   h->asc[0] = (uint8_t)(((profile + 1) << 3) | (sfi >> 1));
   h->asc[1] = (uint8_t)(((sfi & 1) << 7) | (chcfg << 3));
   return 0;
}

/* ADTS CRC-16 (8005, initial FFFF). Channel regions are limited to
 * 192/128 bits and padded with zero bits when the element is shorter.
 * DSE and PCE regions have their full syntax length. Element id bits,
 * fill elements, END and raw-block alignment are outside the checksum. */
static uint16_t raac_crc_region(uint16_t crc, const raac_bits *b,
      size_t start, size_t end, unsigned limit)
{
   size_t count = limit ? limit : end - start;
   size_t i;
   for (i = 0; i < count; i++)
   {
      unsigned input = 0, high;
      if (i < end - start)
      {
         size_t at = b->offset + start + i;
         input = (b->buf[at >> 3] >> (7 - (at & 7))) & 1;
      }
      high = (crc >> 15) ^ input;
      crc = (uint16_t)((crc << 1) ^ (high ? 0x8005u : 0));
   }
   return crc;
}

static int raac_adts_crc(const uint8_t *frame, size_t size, const raac_adts_t *header)
{
   uint16_t crc = 0xffff;
   unsigned i, bit, end;
   if (header->header_size <= 9) return 0;
   if (size < header->header_size) return -1;
   end = header->header_size - 2;
   /* The complete fixed/variable header and block-position words. */
   for (i = 0; i < end; i++)
   {
      crc ^= (uint16_t)frame[i] << 8;
      for (bit = 0; bit < 8; bit++)
         crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u)
            : (uint16_t)(crc << 1);
   }
   return crc == ((unsigned)frame[end] << 8 | frame[end + 1]) ? 1 : -1;
}

int raac_adts_header_crc(const uint8_t *frame, size_t size)
{
   raac_adts_t header;
   if (raac_adts_parse(frame, size, &header) < 0) return -1;
   return raac_adts_crc(frame, size, &header);
}

static unsigned raac_pce_channel(const raac_t *a, unsigned id, unsigned tag)
{
   unsigned i;
   if (!a->pce_layout) return a->channels;
   for (i = 0; i < a->channels; i++)
      if (a->pce_ids[i] == (id << 5 | tag << 1)) return i;
   return a->channels;
}

raac_t *raac_open_adts(const uint8_t *frame, size_t size)
{
   raac_adts_t header;
   raac_bits bits;
   size_t payload;
   if (raac_adts_parse(frame, size, &header) < 0) return NULL;
   if (raac_adts_crc(frame, size, &header) < 0) return NULL;
   if ((header.asc[1] >> 3) & 15)
      return raac_open(header.asc, sizeof(header.asc));
   if (size > header.frame_size) size = header.frame_size;
   if (size <= header.header_size) return NULL;
   payload = size - header.header_size;
   if (header.header_size > 9)
   {
      unsigned distance = (unsigned)frame[7] << 8 | frame[8];
      if (distance <= 2 || distance > header.frame_size - header.header_size)
         return NULL;
      if (payload > distance - 2) payload = distance - 2;
   }
   raac_bits_init(&bits, frame + header.header_size, payload);
   while (!bits.err)
   {
      unsigned id = raac_getbits(&bits, 3);
      if (bits.err) return NULL;
      if (id == 5)
      {
         raac_bits check = bits;
         raac_t *decoder;
         unsigned object_type, sfi;
         raac_getbits(&check, 4);
         object_type = raac_getbits(&check, 2) + 1;
         sfi = raac_getbits(&check, 4);
         if (check.err || object_type != (unsigned)(frame[2] >> 6) + 1
               || sfi != ((frame[2] >> 2) & 15)) return NULL;
         decoder = raac_open_config(header.asc, sizeof(header.asc), &bits);
         if (decoder && !decoder->has_wave_map)
         {
            raac_close(decoder);
            return NULL;
         }
         return decoder;
      }
      if (id == 4)
      {
         if (raac_skip_dse(&bits) < 0) return NULL;
      }
      else if (id == 6)
      {
         unsigned count = raac_getbits(&bits, 4);
         if (count == 15) count = 14 + raac_getbits(&bits, 8);
         if (bits.err || bits.pos > bits.size * 8
               || count > (bits.size * 8 - bits.pos) / 8) return NULL;
         bits.pos += (size_t)count * 8;
      }
      else return NULL; /* layout must precede the first audio element */
   }
   return NULL;
}

/* Shared worker: parse and synthesise one access unit into per-channel
 * float PCM in full-scale (+-32768) units. Both public entry points
 * convert from here at the edge, so the pipeline stays float
 * throughout with no intermediate quantisation. */
static int raac_decode_frame(raac_t *a, const uint8_t *pkt, size_t size,
      size_t bit_offset, size_t bit_count,
      uint16_t *crc,
      float pcm[][RAAC_FRAME])
{
   raac_bits b;
   int       got[RAAC_MAX_CH];
   raac_elem etab[RAAC_MAX_CH];
   int       n_elems = 0;
   int       done = 0;
   unsigned  ch;
   unsigned  next = 0;
   int       s, t, e;

   if (!a)
      return -1;
   a->used = 0;
   if (!pkt || !size)
      return -1;
   raac_bits_init(&b, pkt, size);
   b.offset = bit_offset;
   b.bits = bit_count;
   memset(got, 0, sizeof(got));
   memset(a->sbr_map, -1, sizeof(a->sbr_map));
   if (a->cce)
      for (s = 0; s < RAAC_MAX_CCE; s++)
         a->cce[s].present = 0;

   while (!done)
   {
      unsigned id = raac_getbits(&b, 3);
      size_t start = b.pos, second = 0;
      if (b.err)
         return -1;
      switch (id)
      {
         case 0:  /* SCE */
         case 3:  /* LFE (same individual_channel_stream)             */
         {
            /* channel elements claim output channels in transmission
             * order, which for the standard configurations is the ISO
             * order (e.g. 5.1: SCE C, CPE L/R, CPE Ls/Rs, LFE) */
            unsigned tag = raac_getbits(&b, 4);
            unsigned index = a->pce_layout ? raac_pce_channel(a, id, tag) : next;
            if (next + 1 > a->channels || index >= a->channels || got[index])
               return -1;
            if (raac_decode_sce(a, &b, &a->ch[index]) < 0)
               return -1;
            etab[n_elems].kind = (uint8_t)id;
            etab[n_elems].tag  = (uint8_t)tag;
            etab[n_elems].ch   = (uint8_t)index;
            n_elems++;
            got[index] = 1;
            a->stream_map[next] = (uint8_t)index;
            next++;
            break;
         }
         case 1:  /* CPE */
         {
            unsigned tag = raac_getbits(&b, 4);
            unsigned index = a->pce_layout ? raac_pce_channel(a, 1, tag) : next;
            if (next + 2 > a->channels || index + 2 > a->channels
                  || got[index] || got[index + 1])
               return -1;
            if (raac_decode_cpe(a, &b, &a->ch[index], &a->ch[index + 1],
                     crc ? &second : NULL) < 0)
               return -1;
            etab[n_elems].kind = 1;
            etab[n_elems].tag  = (uint8_t)tag;
            etab[n_elems].ch   = (uint8_t)index;
            n_elems++;
            got[index] = got[index + 1] = 1;
            a->stream_map[next] = (uint8_t)index;
            a->stream_map[next + 1] = (uint8_t)(index + 1);
            next += 2;
            break;
         }
         case 2:  /* CCE */
         {
            unsigned  tag = raac_getbits(&b, 4);
            raac_cce *cc  = NULL;
            if (!a->cce && !raac_alloc_cce(a))
               return -1;
            for (s = 0; s < RAAC_MAX_CCE; s++)
               if (a->cce[s].in_use && a->cce[s].tag == (int)tag)
               {
                  cc = &a->cce[s];
                  break;
               }
            if (!cc)
               for (s = 0; s < RAAC_MAX_CCE; s++)
                  if (!a->cce[s].in_use)
                  {
                     cc = &a->cce[s];
                     memset(cc, 0, sizeof(*cc));
                     cc->in_use = 1;
                     cc->tag    = (int)tag;
                     break;
                  }
            if (!cc || cc->present) /* out of slots, or a duplicate  */
               return -1;
            if (raac_decode_cce(a, &b, cc) < 0)
               return -1;
            cc->present = 1;
            break;
         }
         case 4:  /* DSE */
            if (raac_skip_dse(&b) < 0) return -1;
            break;
         case 5:  /* PCE: parse to keep bit position, contents unused */
            if (raac_pce(&b, NULL, NULL, NULL, NULL) < 0)
               return -1;
            break;
         case 6:  /* FIL: SBR extension payloads route to the SBR
                   * state of the element they follow; anything else
                   * (fill bytes, DRC) is skipped                     */
         {
            unsigned cnt = raac_getbits(&b, 4);
            size_t   payload;
            if (cnt == 15)
               cnt += raac_getbits(&b, 8) - 1;
            payload = b.pos;
            if (b.err || b.pos > b.bits || cnt > (b.bits - b.pos) / 8)
               return -1;
            if (cnt && (raac_peek32(&b) >> 28) == 14 &&
                  raac_sbr_crc_check(&b, cnt) < 0)
               return -1;
            if (cnt > 0 && a->frame_len == 1024 && n_elems > 0 &&
                  etab[n_elems - 1].kind <= 1)
            {
               unsigned ext = raac_getbits(&b, 4);
               if (ext == 13 || ext == 14)   /* EXT_SBR_DATA[_CRC]   */
               {
                  raac_sbr *sb = NULL;
                  int       is_cpe = (etab[n_elems - 1].kind == 1);
                  int       tag    = (int)etab[n_elems - 1].tag;
                  if (!a->sbr && !raac_alloc_sbr(a))
                     return -1;
                  for (s = 0; s < RAAC_MAX_SBR; s++)
                     if (a->sbr[s].in_use &&
                           a->sbr[s].is_cpe == is_cpe &&
                           a->sbr[s].tag == tag)
                     {
                        sb = &a->sbr[s];
                        break;
                     }
                  if (!sb)
                     for (s = 0; s < RAAC_MAX_SBR; s++)
                        if (!a->sbr[s].in_use)
                        {
                           sb = &a->sbr[s];
                           memset(sb, 0, sizeof(*sb));
                           sb->in_use = 1;
                           sb->is_cpe = is_cpe;
                           sb->tag    = tag;
                           break;
                        }
                  if (sb)
                  {
                     unsigned c0 = etab[n_elems - 1].ch;
                     raac_sbr_extension(a, sb, &b, ext == 14, cnt);
                     if (sb->start && c0 < RAAC_MAX_CH)
                     {
                        a->sbr_map[c0]    = (int8_t)(sb - a->sbr);
                        a->sbr_map_ch[c0] = 0;
                        if (is_cpe && c0 + 1 < RAAC_MAX_CH)
                        {
                           a->sbr_map[c0 + 1]    = (int8_t)(sb - a->sbr);
                           a->sbr_map_ch[c0 + 1] = 1;
                        }
                     }
                  }
               }
            }
            b.pos = payload + (size_t)cnt * 8;
            break;
         }
         case 7:  /* END */
            done = 1;
            break;
         default:
            return -1;
      }
      if (b.err || b.pos > b.bits)
         return -1;
      if (crc)
      {
         if (id <= 3)
         {
            *crc = raac_crc_region(*crc, &b, start, b.pos, 192);
            if (id == 1)
               *crc = raac_crc_region(*crc, &b, second, b.pos, 128);
         }
         else if (id == 4 || id == 5)
            *crc = raac_crc_region(*crc, &b, start, b.pos, 0);
      }
   }
   a->used = (b.pos + 7) >> 3;

   /* the coupling channels first: their own TNS, and the synthesis
    * feeding time-domain coupling, so targets can consume them */
   for (t = 0; a->cce && t < 16; t++)
      for (s = 0; s < RAAC_MAX_CCE; s++)
      {
         raac_cce *cc = &a->cce[s];
         if (cc->in_use && cc->tag == t && cc->present)
         {
            raac_tns_apply(a, &cc->ch);
            if (cc->point == 3)
               raac_filterbank(a, &cc->ch, cc->time);
         }
      }

   /* per element: spectral coupling on either side of the target's
    * TNS, filterbank, then time-domain coupling on the output. LFE
    * elements are not coupling targets. */
   for (e = 0; e < n_elems; e++)
   {
      unsigned c0     = etab[e].ch;
      int      is_cpe = (etab[e].kind == 1);
      int      targetable = (etab[e].kind <= 1);
      if (targetable)
         raac_couple_all(a, 0, is_cpe, etab[e].tag, c0, NULL, NULL);
      raac_tns_apply(a, &a->ch[c0]);
      if (is_cpe)
         raac_tns_apply(a, &a->ch[c0 + 1]);
      if (targetable)
         raac_couple_all(a, 1, is_cpe, etab[e].tag, c0, NULL, NULL);
      raac_filterbank(a, &a->ch[c0], pcm[c0]);
      if (is_cpe)
         raac_filterbank(a, &a->ch[c0 + 1], pcm[c0 + 1]);
      if (targetable)
         raac_couple_all(a, 3, is_cpe, etab[e].tag, c0,
               pcm[c0], is_cpe ? pcm[c0 + 1] : NULL);
   }

   /* channels no element claimed keep decaying through the overlap */
   for (ch = 0; ch < a->channels; ch++)
      if (!got[ch])
      {
         memset(a->ch[ch].coef, 0, sizeof(a->ch[ch].coef));
         raac_filterbank(a, &a->ch[ch], pcm[ch]);
      }
   return (int)a->frame_len;
}

/* the doubled-rate output path. Each channel's core frame runs
 * through the analysis bank into the buffered QMF matrix; when SBR
 * data covers the channel the high-frequency generator runs over it
 * (its output is not yet mixed into the synthesis: the envelope
 * adjustment chain lands next, and until then the upper bands stay
 * empty). Output timing already follows the full SBR chain: each
 * output slot i synthesises X_low slot i+2 against the eight-slot
 * history, a six-slot latency, so frames decoded before and after
 * SBR data first appears in a stream splice without a seam. */
/* Mono SBR to two channels: the whole synthesis matrix, through
 * parametric stereo when active, else shared by both synthesis banks. */
static void raac_upsample_ps(raac_t *a, int full)
{
   raac_sbr_scratch *sx = a->sbx;
   float (*left)[32][2] = (float (*)[32][2])a->pcm;
   int ch, s, k, top = 32;
   if (!full)
   {
      memset(sx->X, 0, sizeof(sx->X));
      for (k = 0; k < 32; k++)
         for (s = 0; s < 38; s++)
         {
            sx->X[0][s][k] = sx->work.bands.X_low[k][s + 2][0];
            sx->X[1][s][k] = sx->work.bands.X_low[k][s + 2][1];
         }
   }
   else if (a->sbr_map[0] >= 0)
   {
      const raac_sbr *sb = &a->sbr[a->sbr_map[0]];
      top = sb->kx[1] + sb->m[1];
   }
   if (a->ps->start)
      raac_ps_apply(a->ps, a->pst, left, sx->work.right, sx->X, top);
   /* Each bank consumes all 32 slots before the other channel
    * overwrites X. Without PS both banks read the same mono input. */
   for (ch = 0; ch < 2; ch++)
   {
      raac_qmf_ch *q = &a->qmf[ch];
      if (a->ps->start)
         raac_ps_hybrid_synthesis(sx->X, ch ? sx->work.right : left,
               a->ps->is34);
      for (s = 0; s < 32; s++)
         raac_qmf_synthesis_slot(a, q, sx->X[0][s], sx->X[1][s],
               q->out + s * 64);
   }
}

static RAAC_NOINLINE int raac_upsample_frame(raac_t *a)
{
   unsigned ch;
   int      s, k, full;
   for (ch = 0; ch < a->channels; ch++)
   {
      raac_qmf_ch *q = &a->qmf[ch];
      float (*X_low)[40][2] = a->sbx->work.bands.X_low;
      /* Write analysis directly into the low-band matrix. Only slots
       * 24..31 survive as the next frame's eight-slot prefix. */
      for (s = 0; s < 8; s++)
         for (k = 0; k < 32; k++)
         {
            X_low[k][s][0] = q->history[s][k][0];
            X_low[k][s][1] = q->history[s][k][1];
         }
      for (s = 0; s < 32; s++)
      {
         /* X is scratch until LF/HF generation replaces it below. */
         float *Wr = a->sbx->X[0][0], *Wi = a->sbx->X[1][0];
         raac_qmf_analysis_slot(a, q, a->pcm[ch] + s * 32, Wr, Wi);
         for (k = 0; k < 32; k++)
         {
            X_low[k][s + 8][0] = Wr[k];
            X_low[k][s + 8][1] = Wi[k];
         }
      }
      for (s = 0; s < 8; s++)
         for (k = 0; k < 32; k++)
         {
            q->history[s][k][0] = X_low[k][s + 32][0];
            q->history[s][k][1] = X_low[k][s + 32][1];
         }
      full = 0;
      if (a->sbr_map[ch] >= 0)
      {
         raac_sbr    *sb = &a->sbr[a->sbr_map[ch]];
         raac_sbr_ch *c  = &sb->d[a->sbr_map_ch[ch]];
         if (sb->start && c->bs_num_env)
         {
            if (a->sbr_map_ch[ch] == 0)
               raac_sbr_dequant(sb, a->sbx);
            raac_sbr_invfilter(a->sbx->alpha0, a->sbx->alpha1,
                  X_low, sb->k0);
            raac_sbr_chirp(sb, c);
            if (raac_sbr_hf_gen(sb, c, a->sbx->work.bands.X_high, X_low,
                  a->sbx->alpha0, a->sbx->alpha1) == 0)
            {
               raac_sbr_mapping(sb, c,
                     a->sbx->envf[a->sbr_map_ch[ch]],
                     a->sbx->noisef[a->sbr_map_ch[ch]], a->sbx);
               raac_sbr_env_estimate(sb, c, a->sbx->e_curr,
                     a->sbx->work.bands.X_high);
               raac_sbr_gain_calc(sb, c, a->sbx);
               raac_sbr_x_gen(sb, c, q, a->sbx);
               full = 1;
            }
         }
      }
      if (a->ps && ch == 0)
      {
         raac_upsample_ps(a, full);
         continue;
      }
      for (s = 0; s < 32; s++)
      {
         float *Xr = a->sbx->X[0][s], *Xi = a->sbx->X[1][s];
         if (!full)
            for (k = 0; k < 32; k++)
            {
               Xr[k]      = X_low[k][s + 2][0];
               Xi[k]      = X_low[k][s + 2][1];
               Xr[32 + k] = 0.0f;
               Xi[32 + k] = 0.0f;
            }
         raac_qmf_synthesis_slot(a, q, Xr, Xi, q->out + s * 64);
      }
   }
   return (int)(a->frame_len * 2);
}

static int raac_decode_bits_crc(raac_t *a, const uint8_t *pkt, size_t size,
      size_t bit_offset, size_t bit_count, uint16_t *crc)
{
   int ret;
   if (!a || size > ((size_t)-1) / 8 || bit_offset > size * 8 ||
       bit_count > size * 8 - bit_offset)
   {
      if (a) a->used = 0;
      return -1;
   }
   if ((ret = raac_decode_frame(a, pkt, size, bit_offset, bit_count, crc, a->pcm)) < 0)
      return ret;
   if (a->pce_layout && a->channel_order == RAAC_ORDER_STREAM)
      memcpy(a->out_map, a->stream_map, sizeof(a->out_map));
   if (a->sbr_mode)
      ret = raac_upsample_frame(a);
   return ret;
}

int raac_decode_bits(raac_t *a, const uint8_t *pkt, size_t size,
      size_t bit_offset, size_t bit_count)
{
   return raac_decode_bits_crc(a, pkt, size, bit_offset, bit_count, NULL);
}

int raac_decode_adts_crc(raac_t *a, const uint8_t *pkt, size_t size,
      const uint8_t header[7], uint16_t *crc)
{
   if (!crc || size > ((size_t)-1) / 8)
   {
      if (a) a->used = 0;
      return -1;
   }
   *crc = 0xffff;
   if (header)
   {
      raac_bits bits;
      raac_bits_init(&bits, header, 7);
      *crc = raac_crc_region(*crc, &bits, 0, 56, 0);
   }
   return raac_decode_bits_crc(a, pkt, size, 0, size * 8, crc);
}

int raac_decode(raac_t *a, const uint8_t *pkt, size_t size)
{
   if (size > ((size_t)-1) / 8)
   {
      if (a) a->used = 0;
      return -1;
   }
   return raac_decode_bits(a, pkt, size, 0, size * 8);
}

/* The decoded frame stays where synthesis left it, one plane per
 * channel at s16 scale, so each copy below is the single interleaving
 * pass, from any offset into it straight into the caller's buffer. */
void raac_copy_s16(const raac_t *a, size_t first, size_t count,
      int16_t *out)
{
   size_t   i;
   unsigned ch;
   if (!a)
      return;
#ifdef RAAC_HAVE_S16
   if (a->out_channels == 2 && a->out_map[0] == 0 && a->out_map[1] == 1)
   {
      const float *l = (a->sbr_mode ? a->qmf[0].out : a->pcm[0]) + first;
      const float *r = (a->sbr_mode ? a->qmf[1].out : a->pcm[1]) + first;
      size_t       n = count & ~(size_t)3;
      for (i = 0; i < n; i += 4)
      {
         raac_v x = RAAC_LD(l + i), y = RAAC_LD(r + i);
         raac_v_st_s16x8(out + 2 * i, RAAC_ZIPLO(x, y), RAAC_ZIPHI(x, y));
      }
      out   += 2 * n;
      first += n;
      count -= n;
   }
   else if (a->out_channels == 1)
   {
      const float *p = (a->sbr_mode ? a->qmf[0].out : a->pcm[0]) + first;
      size_t       n = count & ~(size_t)7;
      for (i = 0; i < n; i += 8)
         raac_v_st_s16x8(out + i, RAAC_LD(p + i), RAAC_LD(p + i + 4));
      out   += n;
      first += n;
      count -= n;
   }
#endif
   for (ch = 0; ch < a->out_channels; ch++)
   {
      unsigned     src = a->out_map[ch];
      const float *p = (a->sbr_mode ? a->qmf[src].out : a->pcm[src])
                     + first;
      int16_t     *o = out + ch;
      for (i = 0; i < count; i++, o += a->out_channels)
      {
         /* one rounding, clamped in the float domain: casting an
          * out-of-range or non-finite float to int is undefined, and
          * hostile TNS filters can push the synthesis arbitrarily
          * high, so saturate before the cast (NaN pins to zero). */
         float v = p[i];
         if (!(v > -1e9f && v < 1e9f))
            v = 0.0f;
         v += (v >= 0.0f) ? 0.5f : -0.5f;
         if (v >  32767.0f) v =  32767.0f;
         if (v < -32768.0f) v = -32768.0f;
         *o = (int16_t)(int)v;
      }
   }
}

void raac_copy_f32(const raac_t *a, size_t first, size_t count,
      float *out)
{
   size_t   i;
   unsigned ch;
   if (!a)
      return;
   if (a->out_channels == 2 && a->out_map[0] == 0 && a->out_map[1] == 1)
   {
      const float *l = (a->sbr_mode ? a->qmf[0].out : a->pcm[0]) + first;
      const float *r = (a->sbr_mode ? a->qmf[1].out : a->pcm[1]) + first;
      raac_v       k = RAAC_SET1(1.0f / 32768.0f);
      size_t       n = count & ~(size_t)3;
      for (i = 0; i < n; i += 4)
      {
         raac_v x = RAAC_MUL(RAAC_LD(l + i), k);
         raac_v y = RAAC_MUL(RAAC_LD(r + i), k);
         RAAC_ST(out + 2 * i,     RAAC_ZIPLO(x, y));
         RAAC_ST(out + 2 * i + 4, RAAC_ZIPHI(x, y));
      }
      out   += 2 * n;
      first += n;
      count -= n;
   }
   else if (a->out_channels == 1)
   {
      const float *p = (a->sbr_mode ? a->qmf[0].out : a->pcm[0]) + first;
      raac_v       k = RAAC_SET1(1.0f / 32768.0f);
      size_t       n = count & ~(size_t)3;
      for (i = 0; i < n; i += 4)
         RAAC_ST(out + i, RAAC_MUL(RAAC_LD(p + i), k));
      out   += n;
      first += n;
      count -= n;
   }
   for (ch = 0; ch < a->out_channels; ch++)
   {
      unsigned     src = a->out_map[ch];
      const float *p = (a->sbr_mode ? a->qmf[src].out : a->pcm[src])
                     + first;
      for (i = 0; i < count; i++)
         out[i * a->out_channels + ch] = p[i] * (1.0f / 32768.0f);
   }
}

int raac_decode_s16(raac_t *a, const uint8_t *pkt, size_t size,
      int16_t *out)
{
   int ret = raac_decode(a, pkt, size);
   if (ret > 0)
      raac_copy_s16(a, 0, (size_t)ret, out);
   return ret;
}

int raac_decode_f32(raac_t *a, const uint8_t *pkt, size_t size,
      float *out)
{
   int ret = raac_decode(a, pkt, size);
   if (ret > 0)
      raac_copy_f32(a, 0, (size_t)ret, out);
   return ret;
}

/* The serialized banks have fixed sizes even when absent at runtime. */
#define RAAC_CCE_BYTES (RAAC_MAX_CCE * sizeof(raac_cce))
#define RAAC_SBR_BYTES (RAAC_MAX_SBR * sizeof(raac_sbr))

void raac_reset(raac_t *a)
{
   unsigned ch;
   if (!a)
      return;
   for (ch = 0; ch < a->channels; ch++)
   {
      memset(a->ch[ch].overlap, 0, sizeof(a->ch[ch].overlap));
      memset(a->ch[ch].coef,    0, sizeof(a->ch[ch].coef));
      a->ch[ch].prev_window_shape = 0;
   }
   if (a->cce)
      memset(a->cce, 0, RAAC_CCE_BYTES);
   if (a->sbr)
      memset(a->sbr, 0, RAAC_SBR_BYTES);
   if (a->qmf)
      memset(a->qmf, 0, sizeof(raac_qmf_ch) * a->out_channels);
   if (a->ps)
      memset(a->ps, 0, sizeof(*a->ps));
   /* reseed the PNS generator so a rewound stream decodes exactly as a
    * fresh one */
   a->noise_state = 0x1f2e3d4cu;
}

/* What the frames before leave the next: per output channel the stream
 * state with its overlap, the coupling channels, the SBR elements and,
 * at the doubled rate, the QMF histories; then the PNS generator. */
#define RAAC_STATE_HDR 6

static size_t raac_state_body(const raac_t *a)
{
   return sizeof(raac_ch) * a->channels + RAAC_CCE_BYTES + RAAC_SBR_BYTES
        + (a->qmf ? sizeof(raac_qmf_ch) * a->out_channels : 0)
        + (a->ps ? sizeof(*a->ps) : 0)
        + sizeof(a->noise_state);
}

/* The layout and the configuration it was made under: a state is only
 * taken by a decoder opened the same way. */
static void raac_state_hdr(const raac_t *a, uint32_t *h)
{
   h[0] = 0x53414152u;   /* "RAAS" */
   h[1] = (uint32_t)raac_state_body(a);
   h[2] = a->channels | ((uint32_t)a->out_channels << 8);
   h[3] = a->sample_rate;
   h[4] = a->frame_len | ((uint32_t)a->sbr_mode << 16);
   h[5] = (uint32_t)(sizeof(raac_ch) ^ (sizeof(raac_sbr) << 16));
   if (a->pce_layout)
   {
      unsigned i;
      for (i = 0; i < a->channels; i++)
         h[5] = (h[5] ^ a->pce_ids[i] ^ ((uint32_t)a->wave_map[i] << 8)) * 16777619u;
   }
}

size_t raac_state_size(const raac_t *a)
{
   if (!a)
      return 0;
   return RAAC_STATE_HDR * sizeof(uint32_t) + raac_state_body(a);
}

void raac_save_state(const raac_t *a, void *data)
{
   uint32_t h[RAAC_STATE_HDR];
   uint8_t *p = (uint8_t*)data;
   if (!a || !p)
      return;
   raac_state_hdr(a, h);
   memcpy(p, h, sizeof(h));
   p += sizeof(h);
   memcpy(p, a->ch, sizeof(raac_ch) * a->channels);
   p += sizeof(raac_ch) * a->channels;
   if (a->cce)
      memcpy(p, a->cce, RAAC_CCE_BYTES);
   else
      memset(p, 0, RAAC_CCE_BYTES);
   p += RAAC_CCE_BYTES;
   if (a->sbr)
      memcpy(p, a->sbr, RAAC_SBR_BYTES);
   else
      memset(p, 0, RAAC_SBR_BYTES);
   p += RAAC_SBR_BYTES;
   if (a->qmf)
   {
      memcpy(p, a->qmf, sizeof(raac_qmf_ch) * a->out_channels);
      p += sizeof(raac_qmf_ch) * a->out_channels;
   }
   if (a->ps)
   {
      memcpy(p, a->ps, sizeof(*a->ps));
      p += sizeof(*a->ps);
   }
   memcpy(p, &a->noise_state, sizeof(a->noise_state));
}

/* Read slot flags without assuming alignment of the state buffer. */
static int raac_bank_used(const uint8_t *p, size_t stride, unsigned count)
{
   while (count--)
   {
      int in_use;
      memcpy(&in_use, p, sizeof(in_use));
      if (in_use)
         return 1;
      p += stride;
   }
   return 0;
}

int raac_load_state(raac_t *a, const void *data, size_t size)
{
   uint32_t h[RAAC_STATE_HDR];
   const uint8_t *p = (const uint8_t*)data;
   size_t skip_analysis = 0, skip_high = 0, skip_filter = 0;
   size_t expected;
   const uint8_t *banks;
   int old_ps = 0;
   if (!a || !p)
      return -1;
   raac_state_hdr(a, h);
   expected = raac_state_size(a);
   if (a->ps && size != expected)
   {
      /* Older delay lines each included the full 32-slot input. */
      old_ps = 1;
      expected += (RAAC_PS_MAX_SSB + RAAC_PS_MAX_AP * RAAC_PS_LINKS)
            * 32 * sizeof(a->ps->delay[0][0]) - sizeof(a->ps->ap_head);
   }
   if (size != expected)
   {
      /* Older layouts stored all 42 rows for both filters. Earlier
       * versions also retained extra high-band and analysis slots. */
      if (!a->qmf)
         return -1;
      skip_filter = 32 * sizeof(a->qmf[0].g_temp[0]);
      expected += 2 * skip_filter * a->out_channels;
      if (size != expected)
      {
         skip_high = sizeof(a->qmf[0].Y);
         expected += skip_high * a->out_channels;
         if (size != expected)
         {
            skip_analysis = 56 * sizeof(a->qmf[0].history[0]);
            expected += skip_analysis * a->out_channels;
            if (size != expected)
               return -1;
         }
      }
   }
   h[1] += (uint32_t)(size - raac_state_size(a));
   if (memcmp(p, h, sizeof(h)))
      return -1;
   p += sizeof(h);
   /* Reserve storage before replacing any live history. */
   banks = p + sizeof(raac_ch) * a->channels;
   if (!a->cce && raac_bank_used(banks
            + offsetof(raac_cce, in_use), sizeof(raac_cce), RAAC_MAX_CCE)
         && !raac_alloc_cce(a))
      return -1;
   if (!a->sbr && raac_bank_used(banks + RAAC_CCE_BYTES
            + offsetof(raac_sbr, in_use), sizeof(raac_sbr), RAAC_MAX_SBR)
         && !raac_alloc_sbr(a))
      return -1;
   memcpy(a->ch, p, sizeof(raac_ch) * a->channels);
   p += sizeof(raac_ch) * a->channels;
   if (a->cce)
      memcpy(a->cce, p, RAAC_CCE_BYTES);
   p += RAAC_CCE_BYTES;
   if (a->sbr)
      memcpy(a->sbr, p, RAAC_SBR_BYTES);
   p += RAAC_SBR_BYTES;
   if (a->qmf && skip_filter)
   {
      unsigned ch;
      size_t prefix = offsetof(raac_qmf_ch, history);
      size_t high = offsetof(raac_qmf_ch, Y);
      size_t gain = offsetof(raac_qmf_ch, g_temp);
      size_t noise = offsetof(raac_qmf_ch, q_temp);
      for (ch = 0; ch < a->out_channels; ch++)
      {
         uint8_t *dst = (uint8_t*)&a->qmf[ch];
         memcpy(dst, p, prefix);
         p += skip_analysis;
         memcpy(dst + prefix, p + prefix, high - prefix);
         p += skip_high;
         memcpy(dst + high, p + high, gain - high);
         p += skip_filter;
         memcpy(dst + gain, p + gain, noise - gain);
         p += skip_filter;
         memcpy(dst + noise, p + noise, sizeof(raac_qmf_ch) - noise);
         p += sizeof(raac_qmf_ch);
      }
   }
   else if (a->qmf)
   {
      memcpy(a->qmf, p, sizeof(raac_qmf_ch) * a->out_channels);
      p += sizeof(raac_qmf_ch) * a->out_channels;
   }
   if (old_ps)
   {
      raac_ps *ps = a->ps;
      size_t prefix = offsetof(raac_ps, delay);
      size_t tail = offsetof(raac_ps, peak_decay_nrg);
      int k, m;
      memcpy(ps, p, prefix);
      p += prefix;
      memset(ps->delay, 0, sizeof(ps->delay));
      for (k = 0; k < RAAC_PS_MAX_SSB; k++)
      {
         unsigned mode = ps->is34 != 0;
         unsigned lag = k < raac_ps_nr_ap_bands[mode] ? 2 :
               (k < raac_ps_short_delay[mode] ? 14 : 1);
         p += (32 + RAAC_PS_MAX_DELAY) * sizeof(ps->delay[k][0]);
         memcpy(ps->delay[k], p - lag * sizeof(ps->delay[k][0]),
               lag * sizeof(ps->delay[k][0]));
      }
      for (k = 0; k < RAAC_PS_MAX_AP; k++)
         for (m = 0; m < RAAC_PS_LINKS; m++)
         {
            p += 32 * sizeof(ps->ap_delay[k][m][0]);
            memcpy(ps->ap_delay[k][m], p, sizeof(ps->ap_delay[k][m]));
            p += sizeof(ps->ap_delay[k][m]);
         }
      ps->ap_head = 0;
      memcpy((uint8_t*)ps + tail, p, sizeof(*ps) - tail);
      p += sizeof(*ps) - tail;
   }
   else if (a->ps)
   {
      memcpy(a->ps, p, sizeof(*a->ps));
      p += sizeof(*a->ps);
   }
   memcpy(&a->noise_state, p, sizeof(a->noise_state));
   return 0;
}

void raac_close(raac_t *a)
{
   if (!a)
      return;
   free(a->cce);
   free(a->sbr);
   free(a->qmf);
   free(a->sbx);
   free(a->ps);
   free(a->pst);
   free(a);
}

#ifdef RAAC_QMF_TEST
/* test-build-only exports binding the unit tests to the shipped QMF */
void raac_test_qmf_ana(raac_t *a, void *c, const float *in32,
      float Wr[32], float Wi[32])
{
   raac_qmf_analysis_slot(a, (raac_qmf_ch*)c, in32, Wr, Wi);
}
void raac_test_qmf_syn(raac_t *a, void *c, const float Xr[64],
      const float Xi[64], float out64[64])
{
   raac_qmf_synthesis_slot(a, (raac_qmf_ch*)c, Xr, Xi, out64);
}
void raac_test_half(raac_t *a, const float in[64], float out[64], float s)
{
   raac_imdct_half128(a, in, out, s);
}
unsigned raac_test_qmf_ch_size(void) { return sizeof(raac_qmf_ch); }
int raac_test_sbr_huff(const uint8_t *buf, unsigned nbits, int book)
{
   raac_bits b;
   raac_bits_init(&b, buf, (nbits + 7) / 8);
   {
      int v = raac_sbr_huff(&b, &raac_sbr_books[book]);
      if (b.err || b.pos != nbits)
         return -1000;
      return v;
   }
}
void raac_test_invfilter(float a0[32][2], float a1[32][2],
      float X_low[32][40][2], int k0)
{
   raac_sbr_invfilter(a0, a1, X_low, k0);
}
#endif
