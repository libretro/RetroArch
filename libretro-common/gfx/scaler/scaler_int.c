/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (scaler_int.c).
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

#include <gfx/scaler/scaler_int.h>

#include <string.h>

#include <retro_inline.h>

#ifdef SCALER_NO_SIMD
#undef __SSE2__
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#ifdef _WIN32
#include <intrin.h>
#endif
#endif

/* ARGB8888 scaler is split in two, a horizontal pass into an
 * intermediate frame of four 16-bit channels a pixel, then a vertical
 * pass out of it.
 *
 * Both are exact sums of products, rounded once.  The filter's 1.0 is
 * (1 << 14).  The horizontal pass sums v * c over its taps in 32 bits
 * (pmaddwd: two taps a channel per instruction) and keeps
 * (sum + 128) >> 8 - the channel times 64, 14 bits, with room in the
 * signed 16-bit lane for the sinc's overshoot - plus 32.  The vertical
 * pass sums h * c the same way and takes sum >> 20 to 8 bits,
 * saturating: its taps sum to exactly (1 << 14) (normalize_filter_sub
 * makes them), so the 32 every h carries comes out as 32 << 14, the
 * half that rounds the shift - for nothing per pixel.  A flat field
 * comes out as it went in.
 *
 * These were mulhi products, (a * b) >> 16, truncated tap by tap in
 * both passes and once more at the end: every reduction came out
 * darker, 255 as 254 - an opaque image's alpha included - and more so
 * the more taps the filter had.
 *
 * The C version performs the exact same arithmetic as the SIMD code,
 * bit for bit. */

/* (1 << 7) rounds the horizontal shift; (32 << 8) is the vertical
 * pass's rounding, carried in every intermediate channel */
#define SCALER_H_ROUND ((1 << 7) + (32 << 8))
#define SCALER_H_SHIFT 8
#define SCALER_V_SHIFT 20

#if defined(__SSE2__)
/* A tap pair as pmaddwd wants it: [c0 c1] in every 32-bit lane.
 * memcpy rather than a cast: reading an int16_t array through an
 * int32_t lvalue breaks aliasing; it folds to the load it is. */
static INLINE __m128i scaler_coeff_pair(const int16_t *filter)
{
   int32_t pair;
   memcpy(&pair, filter, sizeof(pair));
   return _mm_set1_epi32(pair);
}

/* A last, unpaired tap: [c 0] in every 32-bit lane */
static INLINE __m128i scaler_coeff_one(int16_t c)
{
   return _mm_set1_epi32((int32_t)(uint16_t)c);
}

/* Two 4x16-bit pixels, the low and high halves of @col, interleaved
 * channel by channel - [p0.0 p1.0 p0.1 p1.1 ...] - for pmaddwd */
#define SCALER_PAIR(col) _mm_unpacklo_epi16((col), _mm_srli_si128((col), 8))

/* Vertical taps are the same for every pixel in an output row, so they
 * are built once per row into this and reused across the row rather
 * than rebuilt per pixel.  32 pairs covers a 64-tap filter, which is
 * scaler_gen_filter()'s sinc_size for downscale ratios up to 8:1;
 * beyond that the per-pixel path still applies. */
#define SCALER_MAX_HOISTED_PAIRS 32

/* Four 32-bit channel sums of the vertical pass to an ARGB8888 pixel */
static INLINE uint32_t scaler_vert_out(__m128i acc)
{
   acc = _mm_srai_epi32(acc, SCALER_V_SHIFT);
   acc = _mm_packs_epi32(acc, acc);
   return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(acc, acc));
}

/* Two pixels' sums (lo, hi) to two ARGB8888 pixels */
static INLINE void scaler_vert_out2(__m128i lo, __m128i hi, uint32_t *out)
{
   lo = _mm_packs_epi32(_mm_srai_epi32(lo, SCALER_V_SHIFT),
         _mm_srai_epi32(hi, SCALER_V_SHIFT));
   _mm_storel_epi64((__m128i*)out, _mm_packus_epi16(lo, lo));
}

/* Bilinear rows, two pixels at a time: rows r0 and r1, taps f[0] and
 * f[1], out_width pixels.
 *
 * With the taps summing to 1.0, sum = base * 1.0 + (other - base) * cs
 * for either row as base and cs the other row's tap - so taking the
 * smaller tap (cs <= 0.5), the product fits pmulhw:
 * mulhi(2d, 2cs) = floor(d * cs / (1 << 14)), and adding it to base
 * before the >> 6 floors exactly as sum >> 20 does.  Bit for bit the
 * pmaddwd result, at a pmulhw a pixel pair instead of two pmaddwd and
 * the unpacks they need - this pass is most of a bilinear upscale. */
static void scaler_vert_2tap_row(const uint64_t *r0, const uint64_t *r1,
      const int16_t *f, uint32_t *output, int out_width)
{
   int w;
   __m128i c;
   if (f[0] + f[1] == (1 << 14))
   {
      const uint64_t *base  = (f[1] <= f[0]) ? r0 : r1;
      const uint64_t *other = (f[1] <= f[0]) ? r1 : r0;
      const __m128i   cs2   = _mm_set1_epi16((int16_t)(2 *
               ((f[1] <= f[0]) ? f[1] : f[0])));
      for (w = 0; (w + 1) < out_width; w += 2)
      {
         __m128i a = _mm_loadu_si128((const __m128i*)(base  + w));
         __m128i b = _mm_loadu_si128((const __m128i*)(other + w));
         __m128i d = _mm_sub_epi16(b, a);
         a = _mm_add_epi16(a, _mm_mulhi_epi16(_mm_add_epi16(d, d), cs2));
         a = _mm_srai_epi16(a, SCALER_V_SHIFT - 14);
         _mm_storel_epi64((__m128i*)(output + w), _mm_packus_epi16(a, a));
      }
      for (; w < out_width; w++)
      {
         __m128i a = _mm_loadl_epi64((const __m128i*)(base  + w));
         __m128i b = _mm_loadl_epi64((const __m128i*)(other + w));
         __m128i d = _mm_sub_epi16(b, a);
         a = _mm_add_epi16(a, _mm_mulhi_epi16(_mm_add_epi16(d, d), cs2));
         a = _mm_srai_epi16(a, SCALER_V_SHIFT - 14);
         output[w] = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(a, a));
      }
      return;
   }
   c = scaler_coeff_pair(f);
   for (w = 0; (w + 1) < out_width; w += 2)
   {
      __m128i a = _mm_loadu_si128((const __m128i*)(r0 + w));
      __m128i b = _mm_loadu_si128((const __m128i*)(r1 + w));
      scaler_vert_out2(
            _mm_madd_epi16(_mm_unpacklo_epi16(a, b), c),
            _mm_madd_epi16(_mm_unpackhi_epi16(a, b), c),
            output + w);
   }
   for (; w < out_width; w++)
   {
      __m128i a = _mm_loadl_epi64((const __m128i*)(r0 + w));
      __m128i b = _mm_loadl_epi64((const __m128i*)(r1 + w));
      output[w] = scaler_vert_out(
            _mm_madd_epi16(_mm_unpacklo_epi16(a, b), c));
   }
}
#else
static INLINE int32_t scaler_ch(uint64_t col, int shift)
{
   return (int32_t)(int16_t)((col >> shift) & 0xffff);
}

static INLINE int16_t scaler_sat16(int32_t v)
{
   return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* The vertical pass's four sums to an ARGB8888 pixel: the rounding,
 * then the saturations packssdw and packuswb make */
static INLINE uint32_t scaler_vert_out_c(int32_t a, int32_t r,
      int32_t g, int32_t b)
{
   a = scaler_sat16(a >> SCALER_V_SHIFT);
   r = scaler_sat16(r >> SCALER_V_SHIFT);
   g = scaler_sat16(g >> SCALER_V_SHIFT);
   b = scaler_sat16(b >> SCALER_V_SHIFT);
   return ((uint32_t)clamp_8bit(a) << 24) | ((uint32_t)clamp_8bit(r) << 16)
        | ((uint32_t)clamp_8bit(g) <<  8) |  (uint32_t)clamp_8bit(b);
}
#endif

void scaler_argb8888_vert(const struct scaler_ctx *ctx, void *output_, int stride)
{
   int h, w, y;
   const uint64_t      *input = ctx->scaled.frame;
   uint32_t           *output = (uint32_t*)output_;
   const int16_t *filter_vert = ctx->vert.filter;
   const int       row_stride = ctx->scaled.stride >> 3;

   for (h = 0; h < ctx->out_height; h++,
         filter_vert += ctx->vert.filter_stride, output += stride >> 2)
   {
      const uint64_t *input_base = input + ctx->vert.filter_pos[h]
         * row_stride;
#if defined(__SSE2__)
      __m128i coeffs[SCALER_MAX_HOISTED_PAIRS];
      int pairs = ctx->vert.filter_len >> 1;
      int p;

      /* fixup_filter_sub() guarantees filter_pos[h] + filter_len stays
       * inside the source, so a 2-tap filter always has its second row
       * to read. */
      if (ctx->vert.filter_len == 2)
      {
         scaler_vert_2tap_row(input_base, input_base + row_stride,
               filter_vert, output, ctx->out_width);
         continue;
      }

      if (pairs > SCALER_MAX_HOISTED_PAIRS)
         pairs = 0;

      for (p = 0; p < pairs; p++)
         coeffs[p] = scaler_coeff_pair(filter_vert + p * 2);

      /* Two output pixels a step: a pair of rows' two pixels each
       * interleave with two unpacks, and pack out together */
      for (w = 0; (w + 1) < ctx->out_width; w += 2)
      {
         const uint64_t *src = input_base + w;
         __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
         for (p = 0, y = 0; (y + 1) < ctx->vert.filter_len; y += 2, p++,
               src += 2 * row_stride)
         {
            __m128i coeff = (p < pairs) ? coeffs[p]
                  : scaler_coeff_pair(filter_vert + y);
            __m128i r0 = _mm_loadu_si128((const __m128i*)src);
            __m128i r1 = _mm_loadu_si128((const __m128i*)(src + row_stride));
            lo = _mm_add_epi32(lo, _mm_madd_epi16(
                     _mm_unpacklo_epi16(r0, r1), coeff));
            hi = _mm_add_epi32(hi, _mm_madd_epi16(
                     _mm_unpackhi_epi16(r0, r1), coeff));
         }
         for (; y < ctx->vert.filter_len; y++, src += row_stride)
         {
            __m128i c1 = scaler_coeff_one(filter_vert[y]);
            __m128i r0 = _mm_loadu_si128((const __m128i*)src);
            lo = _mm_add_epi32(lo, _mm_madd_epi16(
                     _mm_unpacklo_epi16(r0, _mm_setzero_si128()), c1));
            hi = _mm_add_epi32(hi, _mm_madd_epi16(
                     _mm_unpackhi_epi16(r0, _mm_setzero_si128()), c1));
         }
         scaler_vert_out2(lo, hi, output + w);
      }
#else
      w = 0;
#endif

      for (; w < ctx->out_width; w++)
      {
         const uint64_t *input_base_y = input_base + w;
#if defined(__SSE2__)
         __m128i acc = _mm_setzero_si128();

         for (p = 0, y = 0; (y + 1) < ctx->vert.filter_len; y += 2, p++,
               input_base_y += 2 * row_stride)
         {
            __m128i coeff = (p < pairs)
                  ? coeffs[p]
                  : scaler_coeff_pair(filter_vert + y);
            __m128i col   = _mm_set_epi64x(
                  (long long)input_base_y[row_stride],
                  (long long)input_base_y[0]);
            acc           = _mm_add_epi32(acc,
                  _mm_madd_epi16(SCALER_PAIR(col), coeff));
         }

         for (; y < ctx->vert.filter_len; y++, input_base_y += row_stride)
         {
            __m128i col = _mm_loadl_epi64((const __m128i*)input_base_y);
            acc         = _mm_add_epi32(acc, _mm_madd_epi16(
                     _mm_unpacklo_epi16(col, _mm_setzero_si128()),
                     scaler_coeff_one(filter_vert[y])));
         }

         output[w] = scaler_vert_out(acc);
#else
         int32_t res_a = 0, res_r = 0, res_g = 0, res_b = 0;

         for (y = 0; y < ctx->vert.filter_len; y++,
               input_base_y += row_stride)
         {
            uint64_t col  = *input_base_y;
            int32_t coeff = filter_vert[y];
            res_a        += scaler_ch(col, 48) * coeff;
            res_r        += scaler_ch(col, 32) * coeff;
            res_g        += scaler_ch(col, 16) * coeff;
            res_b        += scaler_ch(col,  0) * coeff;
         }

         output[w] = scaler_vert_out_c(res_a, res_r, res_g, res_b);
#endif
      }
   }
}

/* One vertical output row over borrowed, potentially wrapped cache rows.
 * Arithmetic and tap order match the contiguous frame path above. */
void scaler_argb8888_vert_row(const struct scaler_ctx *ctx,
      const uint64_t *const *rows, void *output_)
{
   int w, y;
   uint32_t *output = (uint32_t*)output_;
   const int16_t *filter_vert = ctx->vert.filter;
#if defined(__SSE2__)
   __m128i coeffs[SCALER_MAX_HOISTED_PAIRS];
   int pairs = ctx->vert.filter_len >> 1;
   int p;

   if (ctx->vert.filter_len == 2)
   {
      scaler_vert_2tap_row(rows[0], rows[1],
            filter_vert, output, ctx->out_width);
      return;
   }

   if (pairs > SCALER_MAX_HOISTED_PAIRS)
      pairs = 0;

   for (p = 0; p < pairs; p++)
      coeffs[p] = scaler_coeff_pair(filter_vert + p * 2);

   /* Two output pixels a step, as scaler_argb8888_vert() */
   for (w = 0; (w + 1) < ctx->out_width; w += 2)
   {
      __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
      for (p = 0, y = 0; (y + 1) < ctx->vert.filter_len; y += 2, p++)
      {
         __m128i coeff = (p < pairs) ? coeffs[p]
               : scaler_coeff_pair(filter_vert + y);
         __m128i r0 = _mm_loadu_si128((const __m128i*)(rows[y] + w));
         __m128i r1 = _mm_loadu_si128((const __m128i*)(rows[y + 1] + w));
         lo = _mm_add_epi32(lo, _mm_madd_epi16(
                  _mm_unpacklo_epi16(r0, r1), coeff));
         hi = _mm_add_epi32(hi, _mm_madd_epi16(
                  _mm_unpackhi_epi16(r0, r1), coeff));
      }
      for (; y < ctx->vert.filter_len; y++)
      {
         __m128i c1 = scaler_coeff_one(filter_vert[y]);
         __m128i r0 = _mm_loadu_si128((const __m128i*)(rows[y] + w));
         lo = _mm_add_epi32(lo, _mm_madd_epi16(
                  _mm_unpacklo_epi16(r0, _mm_setzero_si128()), c1));
         hi = _mm_add_epi32(hi, _mm_madd_epi16(
                  _mm_unpackhi_epi16(r0, _mm_setzero_si128()), c1));
      }
      scaler_vert_out2(lo, hi, output + w);
   }
#else
   w = 0;
#endif

   for (; w < ctx->out_width; w++)
   {
#if defined(__SSE2__)
      __m128i acc = _mm_setzero_si128();

      for (p = 0, y = 0; (y + 1) < ctx->vert.filter_len; y += 2, p++)
      {
         __m128i coeff = (p < pairs)
               ? coeffs[p]
               : scaler_coeff_pair(filter_vert + y);
         __m128i col   = _mm_set_epi64x((long long)rows[y + 1][w],
               (long long)rows[y][w]);
         acc           = _mm_add_epi32(acc,
               _mm_madd_epi16(SCALER_PAIR(col), coeff));
      }

      for (; y < ctx->vert.filter_len; y++)
      {
         __m128i col = _mm_loadl_epi64((const __m128i*)(rows[y] + w));
         acc         = _mm_add_epi32(acc, _mm_madd_epi16(
                  _mm_unpacklo_epi16(col, _mm_setzero_si128()),
                  scaler_coeff_one(filter_vert[y])));
      }

      output[w] = scaler_vert_out(acc);
#else
      int32_t res_a = 0, res_r = 0, res_g = 0, res_b = 0;

      for (y = 0; y < ctx->vert.filter_len; y++)
      {
         uint64_t col  = rows[y][w];
         int32_t coeff = filter_vert[y];
         res_a        += scaler_ch(col, 48) * coeff;
         res_r        += scaler_ch(col, 32) * coeff;
         res_g        += scaler_ch(col, 16) * coeff;
         res_b        += scaler_ch(col,  0) * coeff;
      }

      output[w] = scaler_vert_out_c(res_a, res_r, res_g, res_b);
#endif
   }
}

#if defined(__SSE2__)
/* One output pixel's 32-bit channel sums over its taps */
static INLINE __m128i scaler_horiz_px(const uint32_t *in,
      const int16_t *taps, int len)
{
   const __m128i zero = _mm_setzero_si128();
   __m128i acc;
   int x;
   /* The two source pixels of a tap pair are adjacent, and
    * fixup_filter_sub() keeps filter_pos[w] + filter_len inside the
    * row, so one movq fetches both. */
   __m128i col = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)in),
         zero);
   if (len == 1)
      return _mm_madd_epi16(_mm_unpacklo_epi16(col, zero),
            scaler_coeff_one(taps[0]));
   acc = _mm_madd_epi16(SCALER_PAIR(col), scaler_coeff_pair(taps));
   for (x = 2; (x + 1) < len; x += 2)
   {
      col = _mm_unpacklo_epi8(_mm_loadl_epi64(
               (const __m128i*)(in + x)), zero);
      acc = _mm_add_epi32(acc, _mm_madd_epi16(SCALER_PAIR(col),
               scaler_coeff_pair(taps + x)));
   }
   if (x < len)
   {
      col = _mm_unpacklo_epi8(_mm_cvtsi32_si128((int)in[x]), zero);
      acc = _mm_add_epi32(acc, _mm_madd_epi16(
               _mm_unpacklo_epi16(col, zero), scaler_coeff_one(taps[x])));
   }
   return acc;
}
#endif

void scaler_argb8888_horiz(const struct scaler_ctx *ctx, const void *input_, int stride)
{
   int h, w;
   const uint32_t *input = (uint32_t*)input_;
   uint64_t *output      = ctx->scaled.frame;
   const int len         = ctx->horiz.filter_len;
   const int fstride     = ctx->horiz.filter_stride;
#if defined(__SSE2__)
   const __m128i rnd     = _mm_set1_epi32(SCALER_H_ROUND);
#endif

   for (h = 0; h < ctx->scaled.height; h++, input += stride >> 2,
         output += ctx->scaled.stride >> 3)
   {
      const int16_t *filter_horiz = ctx->horiz.filter;
#if defined(__SSE2__)
      /* Bilinear: one tap pair a pixel, no loop */
      if (len == 2)
      {
         const __m128i zero = _mm_setzero_si128();
         for (w = 0; (w + 1) < ctx->scaled.width; w += 2,
               filter_horiz += 2 * fstride)
         {
            __m128i pa = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)
                     (input + ctx->horiz.filter_pos[w])), zero);
            __m128i pb = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)
                     (input + ctx->horiz.filter_pos[w + 1])), zero);
            __m128i a  = _mm_madd_epi16(SCALER_PAIR(pa),
                  scaler_coeff_pair(filter_horiz));
            __m128i b  = _mm_madd_epi16(SCALER_PAIR(pb),
                  scaler_coeff_pair(filter_horiz + fstride));
            a = _mm_srai_epi32(_mm_add_epi32(a, rnd), SCALER_H_SHIFT);
            b = _mm_srai_epi32(_mm_add_epi32(b, rnd), SCALER_H_SHIFT);
            _mm_storeu_si128((__m128i*)(output + w), _mm_packs_epi32(a, b));
         }
      }
      else
      /* Two output pixels a step: their rounding, shift and pack in one */
      for (w = 0; (w + 1) < ctx->scaled.width; w += 2,
            filter_horiz += 2 * fstride)
      {
         __m128i a = scaler_horiz_px(input + ctx->horiz.filter_pos[w],
               filter_horiz, len);
         __m128i b = scaler_horiz_px(input + ctx->horiz.filter_pos[w + 1],
               filter_horiz + fstride, len);
         a = _mm_srai_epi32(_mm_add_epi32(a, rnd), SCALER_H_SHIFT);
         b = _mm_srai_epi32(_mm_add_epi32(b, rnd), SCALER_H_SHIFT);
         _mm_storeu_si128((__m128i*)(output + w), _mm_packs_epi32(a, b));
      }
      if (w < ctx->scaled.width)
      {
         __m128i a = scaler_horiz_px(input + ctx->horiz.filter_pos[w],
               filter_horiz, len);
         a = _mm_srai_epi32(_mm_add_epi32(a, rnd), SCALER_H_SHIFT);
         /* movq, so no 64-bit GPR and no alignment requirement */
         _mm_storel_epi64((__m128i*)(output + w), _mm_packs_epi32(a, a));
      }
#else
      for (w = 0; w < ctx->scaled.width; w++, filter_horiz += fstride)
      {
         const uint32_t *input_base_x = input + ctx->horiz.filter_pos[w];
         int32_t res_a = 0, res_r = 0, res_g = 0, res_b = 0;
         int x;

         for (x = 0; x < len; x++)
         {
            uint32_t col  = input_base_x[x];
            int32_t coeff = filter_horiz[x];
            res_a        += (int32_t)((col >> 24) & 0xff) * coeff;
            res_r        += (int32_t)((col >> 16) & 0xff) * coeff;
            res_g        += (int32_t)((col >>  8) & 0xff) * coeff;
            res_b        += (int32_t)( col        & 0xff) * coeff;
         }

         output[w] =
              ((uint64_t)(uint16_t)scaler_sat16(
                  (res_a + SCALER_H_ROUND) >> SCALER_H_SHIFT) << 48)
            | ((uint64_t)(uint16_t)scaler_sat16(
                  (res_r + SCALER_H_ROUND) >> SCALER_H_SHIFT) << 32)
            | ((uint64_t)(uint16_t)scaler_sat16(
                  (res_g + SCALER_H_ROUND) >> SCALER_H_SHIFT) << 16)
            |  (uint64_t)(uint16_t)scaler_sat16(
                  (res_b + SCALER_H_ROUND) >> SCALER_H_SHIFT);
      }
#endif
   }
}

void scaler_argb8888_point_special(const struct scaler_ctx *ctx,
      void *output_, const void *input_,
      int out_width, int out_height,
      int in_width, int in_height,
      int out_stride, int in_stride)
{
   int h, w;
   /* the sample nearest each output pixel's centre */
   int x_pos             = (1 << 15) * in_width / out_width;
   int x_step            = (1 << 16) * in_width / out_width;
   int y_pos             = (1 << 15) * in_height / out_height;
   int y_step            = (1 << 16) * in_height / out_height;
   const uint32_t *input = (const uint32_t*)input_;
   uint32_t *output      = (uint32_t*)output_;

   for (h = 0; h < out_height; h++, y_pos += y_step, output += out_stride >> 2)
   {
      int               x = x_pos;
      const uint32_t *inp = input + (y_pos >> 16) * (in_stride >> 2);

      for (w = 0; w < out_width; w++, x += x_step)
         output[w] = inp[x >> 16];
   }
}

/* XRGB2101010 scalers.
 *
 * Same fixed-point chain as the 8-bit pair above, retuned for 10-bit
 * channels.  A channel is expanded to occupy 15 bits with the sign bit
 * left empty for the signed multiply, so the shift is 5 rather than 7
 * (1023 << 5 == 32736, which still fits int16).  The mulhi chain costs
 * 2 bits per pass exactly as before - 15 -> 13 after horiz, 13 -> 11
 * after vert - so the final shift is (5 - 2 - 2) == 1, landing 10 bits.
 *
 * The packed layout is the one the 10-bit upload paths and rpng agree
 * on: A in [31:30], R in [29:20], G in [19:10], B in [9:0].  Alpha is
 * only two bits, so it is not filtered - it is carried through as fully
 * opaque, matching conv/blit behaviour for this format.
 *
 * The intermediate (ctx->scaled.frame) holds 16 bits per channel and is
 * shared with the 8-bit path unchanged; only the pack/unpack ends
 * differ. */

static INLINE uint16_t clamp_10bit(int val)
{
   if (val > 1023)
      return 1023;
   if (val < 0)
      return 0;
   return (uint16_t)val;
}

/* Vectorised across taps, not across output pixels.
 *
 * Going across pixels needs a per-pixel _mm_set_epi16 of three
 * shifted-and-masked fields, and that lane assembly costs more than the
 * multiply it feeds - measured, it loses.  Going across taps needs no
 * lane assembly at all: eight consecutive taps are eight consecutive
 * input pixels, so the three 10-bit fields fall out of shifts and masks
 * on packed dwords, and (r * coeff) >> 16 is exactly _mm_mulhi_epi16.
 *
 * The per-pixel reduction has to stay in registers.  Spilling the
 * accumulators to a scratch array and summing them scalar-side gives
 * back more than the vector loop wins, because sinc runs only 8 or 16
 * taps and the reduction is then most of the work. */
void scaler_xrgb2101010_horiz(const struct scaler_ctx *ctx,
      const void *input_, int stride)
{
   int h, w, x;
   const uint32_t *input = (const uint32_t*)input_;
   uint64_t *output      = ctx->scaled.frame;

#if defined(__SSE2__)
   /* Sinc runs 8 or 16 taps; bilinear runs 2 and point runs 1.  The
    * choice is made out here rather than inside the pixel loop so the
    * short-filter path keeps exactly the code it had - a per-pixel
    * branch on filter_len costs bilinear about 7%. */
   if (ctx->horiz.filter_len >= 8)
   {
      const int filter_len = ctx->horiz.filter_len;
      const __m128i mask10 = _mm_set1_epi32(0x3ff);
      const __m128i ones   = _mm_set1_epi16(1);

      for (h = 0; h < ctx->scaled.height; h++, input += stride >> 2,
            output += ctx->scaled.stride >> 3)
      {
         const int16_t *filter_horiz = ctx->horiz.filter;

         for (w = 0; w < ctx->scaled.width; w++,
               filter_horiz += ctx->horiz.filter_stride)
         {
            const uint32_t *input_base_x = input + ctx->horiz.filter_pos[w];
            __m128i acc_r = _mm_setzero_si128();
            __m128i acc_g = _mm_setzero_si128();
            __m128i acc_b = _mm_setzero_si128();
            __m128i sum;
            int16_t res_r, res_g, res_b;

            for (x = 0; x + 8 <= filter_len; x += 8)
            {
               __m128i p0 = _mm_loadu_si128(
                     (const __m128i*)(const void*)(input_base_x + x));
               __m128i p1 = _mm_loadu_si128(
                     (const __m128i*)(const void*)(input_base_x + x + 4));
               __m128i c  = _mm_loadu_si128(
                     (const __m128i*)(const void*)(filter_horiz + x));
               /* every field is below 1024 << 5, so packs_epi32 never
                * saturates and the int16 view is exact */
               __m128i r  = _mm_packs_epi32(
                     _mm_slli_epi32(_mm_and_si128(
                           _mm_srli_epi32(p0, 20), mask10), 5),
                     _mm_slli_epi32(_mm_and_si128(
                           _mm_srli_epi32(p1, 20), mask10), 5));
               __m128i g  = _mm_packs_epi32(
                     _mm_slli_epi32(_mm_and_si128(
                           _mm_srli_epi32(p0, 10), mask10), 5),
                     _mm_slli_epi32(_mm_and_si128(
                           _mm_srli_epi32(p1, 10), mask10), 5));
               __m128i b  = _mm_packs_epi32(
                     _mm_slli_epi32(_mm_and_si128(p0, mask10), 5),
                     _mm_slli_epi32(_mm_and_si128(p1, mask10), 5));

               /* mulhi_epi16 is exactly (a * b) >> 16 for signed 16-bit */
               acc_r = _mm_add_epi16(acc_r, _mm_mulhi_epi16(r, c));
               acc_g = _mm_add_epi16(acc_g, _mm_mulhi_epi16(g, c));
               acc_b = _mm_add_epi16(acc_b, _mm_mulhi_epi16(b, c));
            }

            /* summing the lanes in 32-bit and truncating leaves the same
             * low 16 bits as the scalar accumulator's wrapping adds */
            sum   = _mm_madd_epi16(acc_r, ones);
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4e));
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xb1));
            res_r = (int16_t)_mm_cvtsi128_si32(sum);

            sum   = _mm_madd_epi16(acc_g, ones);
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4e));
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xb1));
            res_g = (int16_t)_mm_cvtsi128_si32(sum);

            sum   = _mm_madd_epi16(acc_b, ones);
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4e));
            sum   = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xb1));
            res_b = (int16_t)_mm_cvtsi128_si32(sum);

            for (; x < filter_len; x++)
            {
               uint32_t col   = input_base_x[x];
               int16_t r      = (int16_t)(((col >> 20) & 0x3ff) << 5);
               int16_t g      = (int16_t)(((col >> 10) & 0x3ff) << 5);
               int16_t b      = (int16_t)(( col        & 0x3ff) << 5);
               int16_t coeff  = filter_horiz[x];
               res_r         += (r * coeff) >> 16;
               res_g         += (g * coeff) >> 16;
               res_b         += (b * coeff) >> 16;
            }

            output[w]         = (
                  (uint64_t)0     << 48)  |
                  ((uint64_t)(uint16_t)res_r << 32)  |
                  ((uint64_t)(uint16_t)res_g << 16)  |
                  ((uint64_t)(uint16_t)res_b << 0);
         }
      }
      return;
   }
#endif

   for (h = 0; h < ctx->scaled.height; h++, input += stride >> 2,
         output += ctx->scaled.stride >> 3)
   {
      const int16_t *filter_horiz = ctx->horiz.filter;

      for (w = 0; w < ctx->scaled.width; w++,
            filter_horiz += ctx->horiz.filter_stride)
      {
         const uint32_t *input_base_x = input + ctx->horiz.filter_pos[w];
         int16_t res_r = 0;
         int16_t res_g = 0;
         int16_t res_b = 0;

         for (x = 0; x < ctx->horiz.filter_len; x++)
         {
            uint32_t col   = input_base_x[x];

            int16_t r      = (int16_t)(((col >> 20) & 0x3ff) << 5);
            int16_t g      = (int16_t)(((col >> 10) & 0x3ff) << 5);
            int16_t b      = (int16_t)(( col        & 0x3ff) << 5);

            int16_t coeff  = filter_horiz[x];

            res_r         += (r * coeff) >> 16;
            res_g         += (g * coeff) >> 16;
            res_b         += (b * coeff) >> 16;
         }

         output[w]         = (
               (uint64_t)0     << 48)  |
               ((uint64_t)(uint16_t)res_r << 32)  |
               ((uint64_t)(uint16_t)res_g << 16)  |
               ((uint64_t)(uint16_t)res_b << 0);

      }
   }
}

void scaler_xrgb2101010_vert(const struct scaler_ctx *ctx,
      void *output_, int stride)
{
   int h, w, y;
   const uint64_t      *input = ctx->scaled.frame;
   uint32_t           *output = (uint32_t*)output_;

   const int16_t *filter_vert = ctx->vert.filter;

   for (h = 0; h < ctx->out_height; h++,
         filter_vert += ctx->vert.filter_stride, output += stride >> 2)
   {
      const uint64_t *input_base = input + ctx->vert.filter_pos[h]
         * (ctx->scaled.stride >> 3);

      for (w = 0; w < ctx->out_width; w++)
      {
         const uint64_t *input_base_y = input_base + w;
#if defined(__SSE2__)
         int16_t res_r, res_g, res_b;
         __m128i res = _mm_setzero_si128();

         /* Two source rows per iteration, as the 8-bit path does.
          * The result cannot go through _mm_packus_epi16 - that
          * saturates to 8 bits - so the channels are extracted and
          * clamped to 10 bits individually below. */
         for (y = 0; (y + 1) < ctx->vert.filter_len; y += 2,
               input_base_y += (ctx->scaled.stride >> 2))
         {
            __m128i coeff = _mm_unpacklo_epi64(
                  _mm_set1_epi16(filter_vert[y + 0]),
                  _mm_set1_epi16(filter_vert[y + 1]));
            __m128i col   = _mm_set_epi64x(
                  input_base_y[ctx->scaled.stride >> 3], input_base_y[0]);

            res           = _mm_adds_epi16(_mm_mulhi_epi16(col, coeff), res);
         }

         for (; y < ctx->vert.filter_len; y++,
               input_base_y += (ctx->scaled.stride >> 3))
         {
            __m128i coeff = _mm_set1_epi16(filter_vert[y]);
            __m128i col   = _mm_set_epi64x(0, input_base_y[0]);

            res           = _mm_adds_epi16(_mm_mulhi_epi16(col, coeff), res);
         }

         res   = _mm_adds_epi16(_mm_srli_si128(res, 8), res);
         res   = _mm_srai_epi16(res, (5 - 2 - 2));

         res_b = (int16_t)_mm_extract_epi16(res, 0);
         res_g = (int16_t)_mm_extract_epi16(res, 1);
         res_r = (int16_t)_mm_extract_epi16(res, 2);
#else
         int16_t res_r = 0;
         int16_t res_g = 0;
         int16_t res_b = 0;

         for (y = 0; y < ctx->vert.filter_len; y++,
               input_base_y += (ctx->scaled.stride >> 3))
         {
            uint64_t col   = *input_base_y;

            int16_t r      = (int16_t)((col >> 32) & 0xffff);
            int16_t g      = (int16_t)((col >> 16) & 0xffff);
            int16_t b      = (int16_t)((col >>  0) & 0xffff);

            int16_t coeff  = filter_vert[y];

            res_r         += (r * coeff) >> 16;
            res_g         += (g * coeff) >> 16;
            res_b         += (b * coeff) >> 16;
         }

         res_r           >>= (5 - 2 - 2);
         res_g           >>= (5 - 2 - 2);
         res_b           >>= (5 - 2 - 2);
#endif

         output[w]         =
            (0x3u                  << 30) |
            (clamp_10bit(res_r)    << 20) |
            (clamp_10bit(res_g)    << 10) |
            (clamp_10bit(res_b)    <<  0);
      }
   }
}
