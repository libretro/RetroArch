#include "softfilter.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#include <boolean.h>

#include <retro_inline.h>

#include "softfilter_simd.h"
#if defined(SOFTFILTER_HAVE_SSE2) \
   || (defined(SOFTFILTER_HAVE_NEON) && !defined(MSB_FIRST))
#define NTSC_SIMD
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifdef RARCH_INTERNAL
#define softfilter_get_implementation ntsc_get_implementation
#define softfilter_thread_data        ntsc_softfilter_thread_data
#define filter_data                   ntsc_filter_data
#endif

#define NTSC_SCALE_X 2
#define NTSC_SCALE_Y 1
#define PHASE_MAX 16 /* Max phases for Atari 2600 */

/* Widest decode window, in samples either side (Atari). */
#define NTSC_MAX_TAPS 8

/* Scratch for one worker: the decoded I/Q/Y lines, then the composite
 * line padded by the widest window on each side and its two carrier
 * products. Held per thread rather than on the stack, which on Vita is
 * the 64 KB rthreads asks for, and sized for the widest frame. */

struct softfilter_thread_data {
   void       *out_data;
   const void *in_data;
   size_t      out_pitch;
   size_t      in_pitch;
   unsigned    width;
   unsigned    height;
   int         first;
   void       *scratch;
   int        *lineI;
   int        *lineQ;
   int        *lineY;
   int        *cpad;
   int        *prodI;
   int        *prodQ;
#ifdef NTSC_SIMD
   int16_t    *wide;
#endif
};

struct filter_data {
   unsigned                        threads;
   unsigned                        max_width;
   struct softfilter_thread_data  *workers;
   unsigned    in_fmt;
   int         hue_cos, hue_sin;
   int         saturation, sharpness, artifacts;
   int         huesat_identity, pal_mode, atari_mode, c64_mode;
   int         phase_count, nes_frame_count;
   int         lut_sin[PHASE_MAX], lut_cos[PHASE_MAX];
#ifdef NTSC_SIMD
   /* The carrier along a line, cosine and sine by turns: carrier_len
    * samples of it from each phase short of a step. NULL when a setting
    * is beyond what 16 bits hold. */
   int16_t    *carrier;
   size_t      carrier_len;
   int         phase_step;
#endif
};

static INLINE void rgb_to_yiq(int r, int g, int b, int *Y, int *I, int *Q) {
    *Y = (  77*r + 150*g +  29*b) >> 8;
    *I = ( 157*r - 132*g -  26*b) >> 8;
    *Q = ( -38*r -  74*g + 112*b) >> 8;
}

static INLINE void yiq_to_rgb(int Y, int I, int Q, int *r, int *g, int *b) {
    int rv = Y + ((292*I) >> 8);
    int gv = Y - ((149*I) >> 8) - ((101*Q) >> 8);
    int bv = Y + ((520*Q) >> 8);
    *r = (rv < 0) ? 0 : (rv > 255 ? 255 : rv);
    *g = (gv < 0) ? 0 : (gv > 255 ? 255 : gv);
    *b = (bv < 0) ? 0 : (bv > 255 ? 255 : bv);
}

/* The decode window's half-width in samples (taps) and its divisor are
 * fixed per system, so the window pass is built once per width: the
 * divide by a constant becomes a multiply or shift, as the compiler
 * picks, with C's truncating result unchanged. */
#define NTSC_WINDOW_PASS(name, TAPS) \
static void name(const int *cpad, const int *prodI, const int *prodQ, \
      unsigned ow, int artifacts, int c64, int *lineI, int *lineQ, \
      int *lineY) \
{ \
   unsigned x; \
   int accI = 0, accQ = 0, j; \
   /* The window for x covers positions x - TAPS .. x + TAPS - 1, which \
    * sit at x .. x + 2 * TAPS - 1 in the padded arrays. */ \
   for (j = 0; j < 2 * (TAPS); j++) \
   { \
      accI += prodI[j]; \
      accQ += prodQ[j]; \
   } \
   for (x = 0; x < ow; x++) \
   { \
      const int *c = cpad + x + (TAPS); \
      int notchedY = c64 \
         ? (c[-1] + (c[0] * 2) + c[1]) >> 2 \
         : (c[-2] + (c[-1] * 4) + (c[0] * 6) + (c[1] * 4) + c[2]) >> 4; \
      lineI[x] = accI / ((TAPS) * 256); \
      lineQ[x] = accQ / ((TAPS) * 256); \
      lineY[x] = ((notchedY * (256 - artifacts)) + (c[0] * artifacts)) >> 8; \
      accI    += prodI[x + 2 * (TAPS)] - prodI[x]; \
      accQ    += prodQ[x + 2 * (TAPS)] - prodQ[x]; \
   } \
}

NTSC_WINDOW_PASS(ntsc_window_pass4, 4)
NTSC_WINDOW_PASS(ntsc_window_pass6, 6)
NTSC_WINDOW_PASS(ntsc_window_pass8, 8)

static void ntsc_process_line(const struct filter_data *filt, 
      const struct softfilter_thread_data *thr, unsigned y, void *dst_ptr) {
   unsigned width = thr->width;
   unsigned ow = width * 2;
   int phases = filt->phase_count;
   
   /* C64 uses 2-phase steps per output pixel if sampled at 8 phases */
   int phase_step = (filt->c64_mode) ? 2 : 4; 
   int frame_offset = (filt->nes_frame_count % 2) * (phases / 2);
   int line_mult = (filt->pal_mode) ? (phase_step + 1) : phase_step;
   int line_phase = (frame_offset + ((thr->first + (int)y) * line_mult)) % phases;
   int taps = (filt->atari_mode) ? 8 : (filt->c64_mode ? 4 : 6);
   /* Composite samples padded by 'taps' on each side with the edge
    * sample repeated (the clamp the window and the notch read through),
    * and each padded position's sample times the carrier at that
    * position: a window sum then needs no clamp, no modulo and no
    * multiply. */
   int *lineI = thr->lineI, *lineQ = thr->lineQ, *lineY = thr->lineY;
   int *cpad  = thr->cpad, *prodI = thr->prodI, *prodQ = thr->prodQ;
   int n      = (int)ow + 2 * taps;
   int ph, j;
   unsigned x;

   /* Encode: Y plus the chroma on the carrier, two samples per pixel,
    * the carrier advancing phase_step per sample. */
   ph = line_phase;
   if (filt->in_fmt == SOFTFILTER_FMT_RGB565) {
      const uint16_t *in = (const uint16_t*)thr->in_data + y * (thr->in_pitch / 2);
      for (x = 0; x < width; x++) {
         int r, g, b, Y, I, Q;
         uint16_t p = in[x];
         r = (p >> 11) & 0x1f; g = (p >> 5) & 0x3f; b = p & 0x1f;
         /* Widen with the top bits copied down, so full scale is 255. */
         r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
         rgb_to_yiq(r, g, b, &Y, &I, &Q);
         cpad[taps + 2 * x]     = Y + ((I * filt->lut_cos[ph] + Q * filt->lut_sin[ph]) >> 8);
         if ((ph += phase_step) >= phases) ph -= phases;
         cpad[taps + 2 * x + 1] = Y + ((I * filt->lut_cos[ph] + Q * filt->lut_sin[ph]) >> 8);
         if ((ph += phase_step) >= phases) ph -= phases;
      }
   } else {
      const uint32_t *in = (const uint32_t*)thr->in_data + y * (thr->in_pitch / 4);
      for (x = 0; x < width; x++) {
         int r, g, b, Y, I, Q;
         uint32_t p = in[x];
         r = (p >> 16) & 0xFF; g = (p >> 8) & 0xFF; b = p & 0xFF;
         rgb_to_yiq(r, g, b, &Y, &I, &Q);
         cpad[taps + 2 * x]     = Y + ((I * filt->lut_cos[ph] + Q * filt->lut_sin[ph]) >> 8);
         if ((ph += phase_step) >= phases) ph -= phases;
         cpad[taps + 2 * x + 1] = Y + ((I * filt->lut_cos[ph] + Q * filt->lut_sin[ph]) >> 8);
         if ((ph += phase_step) >= phases) ph -= phases;
      }
   }
   for (j = 0; j < taps; j++) {
      cpad[j]                = cpad[taps];
      cpad[taps + ow + j]    = cpad[taps + ow - 1];
   }

   /* Demodulate: the window multiplies each position's sample by the
    * carrier at that position (position = padded index - taps, phase
    * line_phase + position * phase_step, wrapped into [0, phases)). */
   ph = (line_phase - taps * phase_step) % phases;
   if (ph < 0)
      ph += phases;
   for (j = 0; j < n; j++) {
      prodI[j] = cpad[j] * filt->lut_cos[ph];
      prodQ[j] = cpad[j] * filt->lut_sin[ph];
      if ((ph += phase_step) >= phases) ph -= phases;
   }

   switch (taps) {
      case 4:
         ntsc_window_pass4(cpad, prodI, prodQ, ow, filt->artifacts,
               filt->c64_mode, lineI, lineQ, lineY);
         break;
      case 8:
         ntsc_window_pass8(cpad, prodI, prodQ, ow, filt->artifacts,
               filt->c64_mode, lineI, lineQ, lineY);
         break;
      default:
         ntsc_window_pass6(cpad, prodI, prodQ, ow, filt->artifacts,
               filt->c64_mode, lineI, lineQ, lineY);
         break;
   }

   for (x = 0; x < ow; x++) {
      int r, g, b;
      int Y = lineY[x], I = lineI[x], Q = lineQ[x];
      if (filt->sharpness > 0) {
         int x_m1 = (x > 0) ? (int)x - 1 : 0, x_p1 = (x < ow - 1) ? (int)x + 1 : (int)ow - 1;
         int edge = (Y * 2) - (lineY[x_m1] + lineY[x_p1]);
         Y += (edge * filt->sharpness) >> 9;
         Y = (Y < 0) ? 0 : (Y > 255 ? 255 : Y);
      }
      if (!filt->huesat_identity) {
         int Ir = (I * filt->hue_cos - Q * filt->hue_sin) >> 8;
         int Qr = (I * filt->hue_sin + Q * filt->hue_cos) >> 8;
         I = (Ir * filt->saturation) >> 8; Q = (Qr * filt->saturation) >> 8;
      }
      yiq_to_rgb(Y, I, Q, &r, &g, &b);
      if (filt->in_fmt == SOFTFILTER_FMT_RGB565)
         ((uint16_t*)dst_ptr)[x] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
      else
         ((uint32_t*)dst_ptr)[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
   }
}

#ifdef NTSC_SIMD
/* The same line, eight samples at a time in 16 bits. The composite lies
 * between -194 and 449 and what is decoded from it no further out, so all
 * but the products fit. */
#if defined(SOFTFILTER_HAVE_SSE2)
typedef __m128i ntsc_v16;               /* 8 of 16 bits */
typedef __m128i ntsc_v32;               /* 4 of 32 bits */
#define V16_LOAD(p)       _mm_loadu_si128((const __m128i*)(p))
#define V16_STORE(p, v)   _mm_storeu_si128((__m128i*)(p), v)
#define V32_LOAD(p)       _mm_loadu_si128((const __m128i*)(p))
#define V32_STORE(p, v)   _mm_storeu_si128((__m128i*)(p), v)
#define V16_SET(a)        _mm_set1_epi16((int16_t)(a))
#define V16_PAIR(a, b)    _mm_set1_epi32((int)(((uint32_t)(uint16_t)(a)) \
                             | ((uint32_t)(uint16_t)(b) << 16)))
#define V16_ADD(a, b)     _mm_add_epi16(a, b)
#define V16_SUB(a, b)     _mm_sub_epi16(a, b)
#define V16_XOR(a, b)     _mm_xor_si128(a, b)
#define V16_MUL(a, b)     _mm_mullo_epi16(a, b)
#define V16_MULHI(a, b)   _mm_mulhi_epi16(a, b)
#define V16_SHL(a, n)     _mm_slli_epi16(a, n)
#define V16_SHR(a, n)     _mm_srai_epi16(a, n)
#define V16_USHR(a, n)    _mm_srli_epi16(a, n)
#define V16_CLAMP8(a)     _mm_min_epi16(_mm_max_epi16(a, \
                             _mm_setzero_si128()), _mm_set1_epi16(255))
#define V16_ZIPLO(a, b)   _mm_unpacklo_epi16(a, b)
#define V16_ZIPHI(a, b)   _mm_unpackhi_epi16(a, b)
/* Pairs of 16 bits, each given twice */
#define V16_TWICELO(a)    _mm_unpacklo_epi32(a, a)
#define V16_TWICEHI(a)    _mm_unpackhi_epi32(a, a)
/* The sum of the products of each pair */
#define V32_DOT(a, b)     _mm_madd_epi16(a, b)
#define V32_ADD(a, b)     _mm_add_epi32(a, b)
#define V32_SUB(a, b)     _mm_sub_epi32(a, b)
#define V32_XOR(a, b)     _mm_xor_si128(a, b)
#define V32_SHR(a, n)     _mm_srai_epi32(a, n)
#define V32_PACK(a, b)    _mm_packs_epi32(a, b)
#define V32_ZERO()        _mm_setzero_si128()
#define V32_HALF_UP(a)    _mm_slli_si128(a, 8)
#define V32_SWAP(a)       _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 3, 2))
#define V32_PRODLO(a, b)  _mm_unpacklo_epi16(_mm_mullo_epi16(a, b), \
                             _mm_mulhi_epi16(a, b))
#define V32_PRODHI(a, b)  _mm_unpackhi_epi16(_mm_mullo_epi16(a, b), \
                             _mm_mulhi_epi16(a, b))
/* The first and the second of each pair */
#define V16_EVEN(a, b)    _mm_packs_epi32( \
                             _mm_srai_epi32(_mm_slli_epi32(a, 16), 16), \
                             _mm_srai_epi32(_mm_slli_epi32(b, 16), 16))
#define V16_ODD(a, b)     _mm_packs_epi32(_mm_srai_epi32(a, 16), \
                             _mm_srai_epi32(b, 16))
#define V16_LOW8(a, b)    _mm_packs_epi32( \
                             _mm_and_si128(a, _mm_set1_epi32(0xff)), \
                             _mm_and_si128(b, _mm_set1_epi32(0xff)))
#define V32_USHR(a, n)    _mm_srli_epi32(a, n)
#else
typedef int16x8_t ntsc_v16;
typedef int32x4_t ntsc_v32;
#define V16_LOAD(p)       vld1q_s16((const int16_t*)(p))
#define V16_STORE(p, v)   vst1q_s16((int16_t*)(p), v)
#define V32_LOAD(p)       vld1q_s32((const int32_t*)(p))
#define V32_STORE(p, v)   vst1q_s32((int32_t*)(p), v)
#define V16_SET(a)        vdupq_n_s16((int16_t)(a))
#define V16_PAIR(a, b)    vreinterpretq_s16_u32(vdupq_n_u32( \
                             ((uint32_t)(uint16_t)(a)) \
                             | ((uint32_t)(uint16_t)(b) << 16)))
#define V16_ADD(a, b)     vaddq_s16(a, b)
#define V16_SUB(a, b)     vsubq_s16(a, b)
#define V16_XOR(a, b)     veorq_s16(a, b)
#define V16_MUL(a, b)     vmulq_s16(a, b)
#define V16_MULHI(a, b)   vcombine_s16( \
                             vshrn_n_s32(vmull_s16(vget_low_s16(a), \
                                vget_low_s16(b)), 16), \
                             vshrn_n_s32(vmull_s16(vget_high_s16(a), \
                                vget_high_s16(b)), 16))
#define V16_SHL(a, n)     vshlq_n_s16(a, n)
#define V16_SHR(a, n)     vshrq_n_s16(a, n)
#define V16_USHR(a, n)    vreinterpretq_s16_u16(vshrq_n_u16( \
                             vreinterpretq_u16_s16(a), n))
#define V16_CLAMP8(a)     vminq_s16(vmaxq_s16(a, vdupq_n_s16(0)), \
                             vdupq_n_s16(255))
#define V16_ZIPLO(a, b)   (vzipq_s16(a, b).val[0])
#define V16_ZIPHI(a, b)   (vzipq_s16(a, b).val[1])
#define V16_TWICELO(a)    vreinterpretq_s16_s32(vzipq_s32( \
                             vreinterpretq_s32_s16(a), \
                             vreinterpretq_s32_s16(a)).val[0])
#define V16_TWICEHI(a)    vreinterpretq_s16_s32(vzipq_s32( \
                             vreinterpretq_s32_s16(a), \
                             vreinterpretq_s32_s16(a)).val[1])
static INLINE int32x4_t ntsc_dot(int16x8_t a, int16x8_t b)
{
   int32x4_t lo = vmull_s16(vget_low_s16(a),  vget_low_s16(b));
   int32x4_t hi = vmull_s16(vget_high_s16(a), vget_high_s16(b));
   return vcombine_s32(vpadd_s32(vget_low_s32(lo), vget_high_s32(lo)),
         vpadd_s32(vget_low_s32(hi), vget_high_s32(hi)));
}
#define V32_DOT(a, b)     ntsc_dot(a, b)
#define V32_ADD(a, b)     vaddq_s32(a, b)
#define V32_SUB(a, b)     vsubq_s32(a, b)
#define V32_XOR(a, b)     veorq_s32(a, b)
#define V32_SHR(a, n)     vshrq_n_s32(a, n)
#define V32_PACK(a, b)    vcombine_s16(vqmovn_s32(a), vqmovn_s32(b))
#define V32_ZERO()        vdupq_n_s32(0)
#define V32_HALF_UP(a)    vextq_s32(vdupq_n_s32(0), a, 2)
#define V32_SWAP(a)       vextq_s32(a, a, 2)
#define V32_PRODLO(a, b)  vmull_s16(vget_low_s16(a),  vget_low_s16(b))
#define V32_PRODHI(a, b)  vmull_s16(vget_high_s16(a), vget_high_s16(b))
#define V16_EVEN(a, b)    (vuzpq_s16(a, b).val[0])
#define V16_ODD(a, b)     (vuzpq_s16(a, b).val[1])
#define V16_LOW8(a, b)    vandq_s16(vuzpq_s16(vreinterpretq_s16_s32(a), \
                             vreinterpretq_s16_s32(b)).val[0], \
                             vdupq_n_s16(0xff))
#define V32_USHR(a, n)    vreinterpretq_s32_u32(vshrq_n_u32( \
                             vreinterpretq_u32_s32(a), n))
#endif

/* Vectors may end up to this many samples past a line's end */
#define NTSC_WIDE_OVER 16

/* What a worker needs for it, in samples of 16 bits: a padded composite, a
 * padded luma, and I and Q by turns */
#define NTSC_WIDE_LINE(width) \
   ((size_t)(width) * 2 + 2 * NTSC_MAX_TAPS + 2 * NTSC_WIDE_OVER)
#define NTSC_WIDE_ROOM(width) (4 * NTSC_WIDE_LINE(width))

/* Eight pixels to Y, and to I and Q by turns in two vectors */
static INLINE void ntsc_wide_yiq(ntsc_v16 r, ntsc_v16 g, ntsc_v16 b,
      ntsc_v16 *y, ntsc_v16 *iq0, ntsc_v16 *iq1)
{
   const ntsc_v16 zero = V16_SET(0);
   ntsc_v16 rg0 = V16_ZIPLO(r, g),    rg1 = V16_ZIPHI(r, g);
   ntsc_v16 b0  = V16_ZIPLO(b, zero), b1  = V16_ZIPHI(b, zero);
   ntsc_v16 i   = V32_PACK(
         V32_SHR(V32_ADD(V32_DOT(rg0, V16_PAIR(157, -132)),
               V32_DOT(b0, V16_PAIR(-26, 0))), 8),
         V32_SHR(V32_ADD(V32_DOT(rg1, V16_PAIR(157, -132)),
               V32_DOT(b1, V16_PAIR(-26, 0))), 8));
   /* Within 16 bits, and so is the sum for Y, without a sign */
   ntsc_v16 q   = V16_SHR(V16_ADD(V16_ADD(V16_MUL(r, V16_SET(-38)),
               V16_MUL(g, V16_SET(-74))), V16_MUL(b, V16_SET(112))), 8);
   *y   = V16_USHR(V16_ADD(V16_ADD(V16_MUL(r, V16_SET(77)),
               V16_MUL(g, V16_SET(150))), V16_MUL(b, V16_SET(29))), 8);
   *iq0 = V16_ZIPLO(i, q);
   *iq1 = V16_ZIPHI(i, q);
}

/* Four samples of a sum over the window, I and Q by turns, by the size of
 * the window times 256, towards zero as C's division */
static INLINE ntsc_v16 ntsc_wide_divide(ntsc_v32 a, ntsc_v32 b, int taps)
{
   ntsc_v32 sa   = V32_SHR(a, 31), sb = V32_SHR(b, 31);
   ntsc_v16 sign = V32_PACK(sa, sb), v;
   a = V32_SUB(V32_XOR(a, sa), sa);
   b = V32_SUB(V32_XOR(b, sb), sb);
   if (taps == 6)
      /* 1536 is 512 times 3, and 21846 a third of 65536: right for all
       * that 449 times 12 times 256 can make of it */
      v = V16_MULHI(V32_PACK(V32_SHR(a, 9), V32_SHR(b, 9)), V16_SET(21846));
   else if (taps == 4)
      v = V32_PACK(V32_SHR(a, 10), V32_SHR(b, 10));
   else
      v = V32_PACK(V32_SHR(a, 11), V32_SHR(b, 11));
   return V16_SUB(V16_XOR(v, sign), sign);
}

/* Where the carrier is at phase @ph */
static const int16_t *ntsc_carrier(const struct filter_data *filt, int ph)
{
   return filt->carrier + 2 * ((size_t)(ph % filt->phase_step)
         * filt->carrier_len + (size_t)(ph / filt->phase_step));
}

static void ntsc_wide_line(const struct filter_data *filt,
      const struct softfilter_thread_data *thr, unsigned y, void *dst)
{
   unsigned x;
   unsigned width     = thr->width;
   unsigned ow        = width * 2;
   int phases         = filt->phase_count;
   int phase_step     = filt->phase_step;
   int line_mult      = filt->pal_mode ? phase_step + 1 : phase_step;
   int line_phase     = ((filt->nes_frame_count % 2) * (phases / 2)
         + (thr->first + (int)y) * line_mult) % phases;
   int taps           = filt->atari_mode ? 8 : (filt->c64_mode ? 4 : 6);
   int ph             = (line_phase - taps * phase_step) % phases;
   int16_t *pad       = thr->wide;
   int16_t *line      = pad + taps;
   int16_t *luma      = pad  + NTSC_WIDE_LINE(filt->max_width) + 8;
   int16_t *iq        = luma + NTSC_WIDE_LINE(filt->max_width) - 8;
   const int16_t *car = ntsc_carrier(filt, line_phase);
   const uint8_t *in  = (const uint8_t*)thr->in_data + y * thr->in_pitch;
   bool is565         = filt->in_fmt == SOFTFILTER_FMT_RGB565;

   if (!width)
      return;

   /* Encode: Y plus the chroma on the carrier, two samples per pixel */
   for (x = 0; x < width; x += 8)
   {
      ntsc_v16 r, g, b, luma8, iq0, iq1;
      uint32_t last[8];
      const uint8_t *px = in + (size_t)x * (is565 ? 2 : 4);
      if (width - x < 8)
      {
         memset(last, 0, sizeof(last));
         memcpy(last, px, (size_t)(width - x) * (is565 ? 2 : 4));
         px = (const uint8_t*)last;
      }
      if (is565)
      {
         ntsc_v16 p = V16_LOAD(px);
         r = V16_USHR(p, 11);
         g = V16_USHR(V16_SHL(p, 5), 10);
         b = V16_USHR(V16_SHL(p, 11), 11);
         r = V16_ADD(V16_SHL(r, 3), V16_USHR(r, 2));
         g = V16_ADD(V16_SHL(g, 2), V16_USHR(g, 4));
         b = V16_ADD(V16_SHL(b, 3), V16_USHR(b, 2));
      }
      else
      {
         ntsc_v32 p0 = V32_LOAD(px), p1 = V32_LOAD(px + 16);
         r = V16_LOW8(V32_USHR(p0, 16), V32_USHR(p1, 16));
         g = V16_LOW8(V32_USHR(p0, 8),  V32_USHR(p1, 8));
         b = V16_LOW8(p0, p1);
      }
      ntsc_wide_yiq(r, g, b, &luma8, &iq0, &iq1);
      V16_STORE(line + 2 * x, V16_ADD(V16_ZIPLO(luma8, luma8), V32_PACK(
                  V32_SHR(V32_DOT(V16_TWICELO(iq0), V16_LOAD(car)), 8),
                  V32_SHR(V32_DOT(V16_TWICEHI(iq0), V16_LOAD(car + 8)), 8))));
      V16_STORE(line + 2 * x + 8, V16_ADD(V16_ZIPHI(luma8, luma8), V32_PACK(
                  V32_SHR(V32_DOT(V16_TWICELO(iq1), V16_LOAD(car + 16)), 8),
                  V32_SHR(V32_DOT(V16_TWICEHI(iq1), V16_LOAD(car + 24)), 8))));
      car += 32;
   }
   for (x = 0; x < (unsigned)taps; x++)
   {
      pad[x]       = line[0];
      line[ow + x] = line[ow - 1];
   }

   /* Demodulate: the sum of a window of samples times the carrier. It is
    * a whole number of the carrier's periods, so what one step adds and
    * what it takes off are times the same. */
   car = ntsc_carrier(filt, ph < 0 ? ph + phases : ph);
   {
      ntsc_v32 acc;
      int32_t sum[4];
      sum[0] = sum[1] = 0;
      for (x = 0; x < 2 * (unsigned)taps; x++)
      {
         sum[0] += pad[x] * car[2 * x];
         sum[1] += pad[x] * car[2 * x + 1];
      }
      sum[2] = sum[0];
      sum[3] = sum[1];
      acc    = V32_LOAD(sum);
      for (x = 0; x < ow; x += 8, car += 16)
      {
         ntsc_v32 s0, s1, s2, s3, d;
         ntsc_v16 diff = V16_SUB(V16_LOAD(pad + x + 2 * taps),
               V16_LOAD(pad + x));
         ntsc_v16 lo   = V16_ZIPLO(diff, diff), hi = V16_ZIPHI(diff, diff);
         ntsc_v16 c0   = V16_LOAD(car), c1 = V16_LOAD(car + 8);
#define NTSC_WIDE_STEP(out, prod) \
         d   = prod; \
         out = V32_ADD(acc, V32_HALF_UP(d)); \
         acc = V32_ADD(acc, V32_ADD(d, V32_SWAP(d)))
         NTSC_WIDE_STEP(s0, V32_PRODLO(lo, c0));
         NTSC_WIDE_STEP(s1, V32_PRODHI(lo, c0));
         NTSC_WIDE_STEP(s2, V32_PRODLO(hi, c1));
         NTSC_WIDE_STEP(s3, V32_PRODHI(hi, c1));
#undef NTSC_WIDE_STEP
         V16_STORE(iq + 2 * x,     ntsc_wide_divide(s0, s1, taps));
         V16_STORE(iq + 2 * x + 8, ntsc_wide_divide(s2, s3, taps));
      }
   }

   /* The luma, the carrier notched out of it as far as the artifacts
    * setting says */
   {
      ntsc_v16 mix = V16_PAIR(256 - filt->artifacts, filt->artifacts);
      for (x = 0; x < ow; x += 8)
      {
         ntsc_v16 c = V16_LOAD(line + x), n;
         ntsc_v16 near2 = V16_ADD(V16_LOAD(line + (int)x - 1),
               V16_LOAD(line + x + 1));
         if (filt->c64_mode)
            n = V16_SHR(V16_ADD(near2, V16_SHL(c, 1)), 2);
         else
            n = V16_SHR(V16_ADD(V16_ADD(V16_LOAD(line + (int)x - 2),
                           V16_LOAD(line + x + 2)),
                     V16_ADD(V16_SHL(near2, 2), V16_MUL(c, V16_SET(6)))), 4);
         V16_STORE(luma + x, V32_PACK(
                  V32_SHR(V32_DOT(V16_ZIPLO(n, c), mix), 8),
                  V32_SHR(V32_DOT(V16_ZIPHI(n, c), mix), 8)));
      }
      luma[-1] = luma[0];
      luma[ow] = luma[ow - 1];
   }

   for (x = 0; x < ow; x += 8)
   {
      ntsc_v16 iq0  = V16_LOAD(iq + 2 * x), iq1 = V16_LOAD(iq + 2 * x + 8);
      ntsc_v16 luma8 = V16_LOAD(luma + x);
      ntsc_v16 rb0, rb1, g0, g1, r, g, b;
      uint32_t last[8];
      uint8_t *out  = (uint8_t*)dst + (size_t)x * (is565 ? 2 : 4);
      uint8_t *to   = ow - x < 8 ? (uint8_t*)last : out;
      if (filt->sharpness > 0)
      {
         ntsc_v16 edge = V16_SUB(V16_SHL(luma8, 1),
               V16_ADD(V16_LOAD(luma + (int)x - 1), V16_LOAD(luma + x + 1)));
         ntsc_v16 by   = V16_PAIR(filt->sharpness, 0);
         luma8 = V16_CLAMP8(V16_ADD(luma8, V32_PACK(
                     V32_SHR(V32_DOT(V16_ZIPLO(edge, edge), by), 9),
                     V32_SHR(V32_DOT(V16_ZIPHI(edge, edge), by), 9))));
      }
      if (!filt->huesat_identity)
      {
         ntsc_v16 toi = V16_PAIR(filt->hue_cos, -filt->hue_sin);
         ntsc_v16 toq = V16_PAIR(filt->hue_sin,  filt->hue_cos);
         ntsc_v16 sat = V16_PAIR(filt->saturation, 0);
         ntsc_v16 i   = V32_PACK(V32_SHR(V32_DOT(iq0, toi), 8),
               V32_SHR(V32_DOT(iq1, toi), 8));
         ntsc_v16 q   = V32_PACK(V32_SHR(V32_DOT(iq0, toq), 8),
               V32_SHR(V32_DOT(iq1, toq), 8));
         i   = V32_PACK(V32_SHR(V32_DOT(V16_ZIPLO(i, i), sat), 8),
               V32_SHR(V32_DOT(V16_ZIPHI(i, i), sat), 8));
         q   = V32_PACK(V32_SHR(V32_DOT(V16_ZIPLO(q, q), sat), 8),
               V32_SHR(V32_DOT(V16_ZIPHI(q, q), sat), 8));
         iq0 = V16_ZIPLO(i, q);
         iq1 = V16_ZIPHI(i, q);
      }
      /* Times n over 256 is times 8 and n times 32 over 65536 */
      iq0 = V16_SHL(iq0, 3);
      iq1 = V16_SHL(iq1, 3);
      rb0 = V16_MULHI(iq0, V16_PAIR(292 * 32, 520 * 32));
      rb1 = V16_MULHI(iq1, V16_PAIR(292 * 32, 520 * 32));
      g0  = V16_MULHI(iq0, V16_PAIR(149 * 32, 101 * 32));
      g1  = V16_MULHI(iq1, V16_PAIR(149 * 32, 101 * 32));
      r   = V16_CLAMP8(V16_ADD(luma8, V16_EVEN(rb0, rb1)));
      b   = V16_CLAMP8(V16_ADD(luma8, V16_ODD(rb0, rb1)));
      g   = V16_CLAMP8(V16_SUB(luma8, V16_ADD(V16_EVEN(g0, g1),
                  V16_ODD(g0, g1))));
      if (is565)
         V16_STORE(to, V16_ADD(V16_SHL(V16_USHR(r, 3), 11),
                  V16_ADD(V16_SHL(V16_USHR(g, 2), 5), V16_USHR(b, 3))));
      else
      {
         ntsc_v16 gb = V16_ADD(V16_SHL(g, 8), b);
         ntsc_v16 xr = V16_ADD(r, V16_SET(-256)); /* 0xff00 */
         V16_STORE(to,      V16_ZIPLO(gb, xr));
         V16_STORE(to + 16, V16_ZIPHI(gb, xr));
      }
      if (to != out)
         memcpy(out, last, (size_t)(ow - x) * (is565 ? 2 : 4));
   }
}

/* The settings as far as 16 bits hold all that is made with them: a
 * saturation of six, a sharpness of two, and artifacts from -4 to 5, all
 * well past where they stop making sense */
static bool ntsc_wide_can(const struct filter_data *filt)
{
   return filt->saturation >= 0 && filt->saturation <= 1536
      && filt->sharpness  <= 512
      && filt->artifacts  >= -1024 && filt->artifacts <= 1280;
}
#endif

static void ntsc_destroy(void *data);

static void ntsc_work_cb(void *data, void *thread_data) {
   struct filter_data *filt = (struct filter_data*)data;
   struct softfilter_thread_data *thr = (struct softfilter_thread_data*)thread_data;
   unsigned y;
   for (y = 0; y < thr->height; y++) {
      void *dst = (uint8_t*)thr->out_data + (y * thr->out_pitch);
#ifdef NTSC_SIMD
      if (filt->carrier) {
         ntsc_wide_line(filt, thr, y, dst);
         continue;
      }
#endif
      ntsc_process_line(filt, thr, y, dst);
   }
}

static void *ntsc_create(const struct softfilter_config *config,
      unsigned in_fmt, unsigned out_fmt, unsigned max_width, unsigned max_height,
      unsigned threads, softfilter_simd_mask_t simd, void *userdata) {
   unsigned i;
   size_t line_ints, pad_ints;
   float h = 0.0f, s = 1.0f, sh = 0.0f, art = 0.5f, pal = 0.0f, atari = 0.0f, c64 = 0.0f;
   struct filter_data *filt = (struct filter_data*)calloc(1, sizeof(*filt));
   if (!filt) return NULL;
   if (config) {
      config->get_float(userdata, "hue", &h, 0.0f);
      config->get_float(userdata, "saturation", &s, 1.0f);
      config->get_float(userdata, "sharpness", &sh, 0.0f);
      config->get_float(userdata, "artifacts", &art, 0.5f);
      config->get_float(userdata, "pal_mode", &pal, 0.0f);
      config->get_float(userdata, "atari_mode", &atari, 0.0f);
      config->get_float(userdata, "c64_mode", &c64, 0.0f);
   }
   filt->in_fmt = in_fmt;
   filt->pal_mode = (pal != 0.0f);
   filt->atari_mode = (atari != 0.0f);
   filt->c64_mode = (c64 != 0.0f);

   /* Determine phase count: Atari (16), NES (12), C64/Generic (8) */
   if (filt->atari_mode) filt->phase_count = 16;
   else if (filt->c64_mode) filt->phase_count = 8;
   else filt->phase_count = 12;

   filt->hue_cos = (int)(cos(h * M_PI / 180.0) * 256.0);
   filt->hue_sin = (int)(sin(h * M_PI / 180.0) * 256.0);
   filt->saturation = (int)(s * 256.0);
   filt->sharpness = (int)(sh * 256.0f);
   filt->artifacts = (int)(art * 256.0f);
   filt->huesat_identity = (h == 0.0f && s == 1.0f);
   for (i = 0; i < (unsigned)filt->phase_count; i++) {
      float rad = (float)(2.0 * M_PI * (int)i / filt->phase_count);
      filt->lut_sin[i] = (int)(sin(rad) * 256.0f);
      filt->lut_cos[i] = (int)(cos(rad) * 256.0f);
   }
   filt->threads   = threads;
   filt->max_width = max_width;
   line_ints       = (size_t)max_width * 2;
   pad_ints        = line_ints + 2 * NTSC_MAX_TAPS;
   filt->workers = (struct softfilter_thread_data*)calloc(threads, sizeof(struct softfilter_thread_data));
   if (!filt->workers) {
      free(filt);
      return NULL;
   }
   for (i = 0; i < threads; i++) {
      struct softfilter_thread_data *thr = &filt->workers[i];
      /* one block per worker, so the line buffers stay adjacent
       * rather than landing in six allocations */
      size_t room = (3 * line_ints + 3 * pad_ints) * sizeof(int);
#ifdef NTSC_SIMD
      if (room < NTSC_WIDE_ROOM(max_width) * sizeof(int16_t))
         room     = NTSC_WIDE_ROOM(max_width) * sizeof(int16_t);
#endif
      if (!(thr->scratch = calloc(1, room))) {
         ntsc_destroy(filt);
         return NULL;
      }
      thr->lineI     = (int*)thr->scratch;
      thr->lineQ     = thr->lineI + line_ints;
      thr->lineY     = thr->lineQ + line_ints;
      thr->cpad      = thr->lineY + line_ints;
      thr->prodI     = thr->cpad  + pad_ints;
      thr->prodQ     = thr->prodI + pad_ints;
#ifdef NTSC_SIMD
      thr->wide      = (int16_t*)thr->scratch;
#endif
   }
#ifdef NTSC_SIMD
   filt->phase_step  = filt->c64_mode ? 2 : 4;
   filt->carrier_len = NTSC_WIDE_LINE(max_width) + PHASE_MAX;
   /* Without it the lines are done one sample at a time */
   if (ntsc_wide_can(filt) && (filt->carrier = (int16_t*)malloc(
               2 * filt->phase_step * filt->carrier_len * sizeof(int16_t)))) {
      size_t k;
      for (k = 0; k < filt->phase_step * filt->carrier_len; k++) {
         size_t ph = (k / filt->carrier_len
               + (k % filt->carrier_len) * filt->phase_step)
            % filt->phase_count;
         filt->carrier[2 * k]     = (int16_t)filt->lut_cos[ph];
         filt->carrier[2 * k + 1] = (int16_t)filt->lut_sin[ph];
      }
   }
#endif
   return filt;
}

static void ntsc_packets(void *data, struct softfilter_work_packet *packets,
      void *output, size_t output_stride, const void *input, unsigned width,
      unsigned height, size_t input_stride) {
   struct filter_data *filt = (struct filter_data*)data;
   unsigned i;
   filt->nes_frame_count++;
   for (i = 0; i < filt->threads; i++) {
      struct softfilter_thread_data *thr = &filt->workers[i];
      unsigned y_start = (height * i) / filt->threads, y_end = (height * (i + 1)) / filt->threads;
      thr->in_data = (const uint8_t*)input + y_start * input_stride;
      thr->out_data = (uint8_t*)output + y_start * output_stride;
      thr->in_pitch = input_stride; thr->out_pitch = output_stride;
      thr->width = (width > filt->max_width) ? filt->max_width : width;
      thr->height = y_end - y_start;
      thr->first = (int)y_start;
      packets[i].work = ntsc_work_cb;
      packets[i].thread_data = thr;
   }
}

static void ntsc_destroy(void *data) {
   struct filter_data *f = (struct filter_data*)data;
   if (!f)
      return;
   if (f->workers) {
      unsigned i;
      for (i = 0; i < f->threads; i++)
         free(f->workers[i].scratch);
      free(f->workers);
   }
#ifdef NTSC_SIMD
   free(f->carrier);
#endif
   free(f);
}

static void ntsc_output(void *data, unsigned *ow, unsigned *oh, unsigned w, unsigned h) { *ow = w*2; *oh = h; }
static unsigned ntsc_query_num_threads(void *data) { return ((struct filter_data*)data)->threads; }
static unsigned ntsc_input_fmts(void) { return SOFTFILTER_FMT_XRGB8888 | SOFTFILTER_FMT_RGB565; }
static unsigned ntsc_output_fmts(unsigned fmt) { return fmt | SOFTFILTER_OUT_WRITE_ONLY; }

static const struct softfilter_implementation ntsc_impl = {
   ntsc_input_fmts, ntsc_output_fmts, ntsc_create, ntsc_destroy,
   ntsc_query_num_threads, ntsc_output, ntsc_packets, SOFTFILTER_API_VERSION, "NTSC-Multi-System", "ntsc",
};

const struct softfilter_implementation *softfilter_get_implementation(softfilter_simd_mask_t simd) { 
   (void)simd; return &ntsc_impl; 
}
