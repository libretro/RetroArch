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

#include <stdlib.h>
#include <string.h>
#include <audio/wsola_search.h>
#include <features/features_cpu.h>
#include "audio_stretch.h"

struct audio_stretch
{
   unsigned channels, hop, radius, capacity, head, count, next;
   unsigned pending, tail_end, tail_read;
   uint32_t fraction, search_channels;
   bool pending_mix;
   bool is_float, started, draining, source_gap, gap_reported, pair_avx, quad_avx512, synth_simd;
   size_t bytes, frame_bytes;
   const void *ring;
   void *overlap, *reference, *search, *window;
   union
   {
      wsola_corr_func_t f32;
      int64_t (*s16)(const int16_t *, const int16_t *, unsigned, uint64_t);
   } correlation;
};

static unsigned astretch_index(const audio_stretch_t *s, unsigned offset)
{
   return (s->head + offset) % s->capacity;
}

static void astretch_copy(const audio_stretch_t *s, void *dst,
      unsigned offset, unsigned frames)
{
   unsigned index = astretch_index(s, offset);
   unsigned first = s->capacity - index;
   if (first > frames) first = frames;
   memcpy(dst, (const char*)s->ring + index * s->frame_bytes,
         first * s->frame_bytes);
   if (frames > first)
      memcpy((char*)dst + first * s->frame_bytes, s->ring,
            (frames - first) * s->frame_bytes);
}

/* At most 512 native samples give energy <= 2^39. Use a scalar
 * estimate only when its integer bounds prove the exact floor. */
static INLINE uint64_t astretch_energy_root(uint64_t energy)
{
#if defined(__x86_64__) || defined(_M_X64) || defined(_M_ARM64) || \
      (defined(__ARM_FP) && (__ARM_FP & 8)) || \
      (defined(__riscv_flen) && __riscv_flen >= 64)
   uint64_t root = (uint32_t)sqrt((double)(int64_t)energy);
   if (root * root <= energy && (root + 1) * (root + 1) > energy)
      return root;
#endif
   return wsola_isqrt64(energy);
}

static AUDIO_SIMD_BASE INLINE int64_t astretch_corr_finish(const int16_t *a,
      const int16_t *b, unsigned i, unsigned n, int64_t dot, uint64_t energy)
{
   uint64_t root;
   for (; i < n; i++)
      dot += (int64_t)a[i] * b[i];
   root = astretch_energy_root(energy);
   return (dot * 65536) / (int64_t)(root ? root : 1);
}

static AUDIO_SIMD_BASE int64_t astretch_corr_i_scalar(const int16_t *a,
      const int16_t *b, unsigned n, uint64_t energy)
{
   return astretch_corr_finish(a, b, 0, n, 0, energy);
}

#if WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1911 && !defined(_M_ARM64EC)
#define ASTRETCH_AVX_TARGET __declspec(noinline)
#define ASTRETCH_AVX2_TARGET __declspec(noinline)
#elif (defined(__clang__) && !defined(_MSC_VER) && !defined(__SCE__)) || \
      (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 5)
#define ASTRETCH_AVX_TARGET __attribute__((target("avx")))
#define ASTRETCH_AVX2_TARGET __attribute__((target("avx2")))
#endif

#ifdef ASTRETCH_AVX2_TARGET
#include <immintrin.h>
static INLINE void astretch_scores(const float *a, const float *b,
      unsigned i, unsigned n, double ae, const float *dots,
      const float *energies, double *scores, unsigned count)
{
   unsigned k;
   for (k = 0; k < count; k++)
   {
      unsigned j, p = 4 * k;
      double dot = (double)dots[p] + dots[p + 1] + dots[p + 2] + dots[p + 3];
      double be = (double)energies[p] + energies[p + 1] + energies[p + 2] + energies[p + 3];
      for (j = i; j < n; j++)
      {
         double x = a[j], y = b[j + k];
         dot += x * y;
         be += y * y;
      }
      scores[k] = dot / sqrt(ae * be + 1.0e-30);
   }
}

/* Match the baseline kernel's multiply-add contraction. Clang fast-math
 * can change the four-window scores even with a local contract pragma. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 6
#ifdef __FMA__
#define ASTRETCH_AVX512_TARGET __attribute__((target("avx512f")))
#else
#define ASTRETCH_AVX512_TARGET __attribute__((target("avx512f"), optimize("fp-contract=off")))
#endif
#elif defined(__clang__) && __clang_major__ >= 10 && !defined(__FAST_MATH__)
#define ASTRETCH_AVX512_TARGET __attribute__((target("avx512f")))
#endif

#ifdef ASTRETCH_AVX512_TARGET
static ASTRETCH_AVX512_TARGET void astretch_quad_avx512(const float *a,
      const float *b, unsigned n, double ae, double scores[4])
{
#ifdef __clang__
#pragma clang fp contract(off)
#endif
   unsigned i = 0;
   float dots[16], energies[16];
   __m512 vd = _mm512_setzero_ps(), ve = _mm512_setzero_ps();
   const __m512i lanes = _mm512_setr_epi32(0, 1, 2, 3, 1, 2, 3, 4,
         2, 3, 4, 5, 3, 4, 5, 6);
   for (; i + 4 <= n; i += 4)
   {
      /* Four overlapping windows need only seven readable samples. */
      __m512 x = _mm512_broadcast_f32x4(_mm_loadu_ps(a + i));
      __m512 y = _mm512_permutexvar_ps(lanes,
            _mm512_maskz_loadu_ps(0x7f, b + i));
      vd = _mm512_add_ps(vd, _mm512_mul_ps(x, y));
      ve = _mm512_add_ps(ve, _mm512_mul_ps(y, y));
   }
   _mm512_storeu_ps(dots, vd);
   _mm512_storeu_ps(energies, ve);
   astretch_scores(a, b, i, n, ae, dots, energies, scores, 4);
}
#endif

/* Each half scores one adjacent window in the same order as SSE2. */
static ASTRETCH_AVX_TARGET void astretch_pair_avx(const float *a,
      const float *b, unsigned n, double ae, double scores[2])
{
   unsigned i = 0;
   float dots[8], energies[8];
   __m256 vd = _mm256_setzero_ps(), ve = _mm256_setzero_ps();
   for (; i + 4 <= n; i += 4)
   {
      __m128 ref = _mm_loadu_ps(a + i);
      __m256 x = _mm256_insertf128_ps(_mm256_castps128_ps256(ref), ref, 1);
      __m256 y = _mm256_insertf128_ps(_mm256_castps128_ps256(
            _mm_loadu_ps(b + i)), _mm_loadu_ps(b + i + 1), 1);
      vd = _mm256_add_ps(vd, _mm256_mul_ps(x, y));
      ve = _mm256_add_ps(ve, _mm256_mul_ps(y, y));
   }
   _mm256_storeu_ps(dots, vd);
   _mm256_storeu_ps(energies, ve);
   astretch_scores(a, b, i, n, ae, dots, energies, scores, 2);
}

#if (defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 7) || \
      (defined(__clang__) && __clang_major__ >= 10)
#define ASTRETCH_AVX512BW_TARGET __attribute__((target("avx512f,avx512bw")))
#endif

#ifdef ASTRETCH_AVX512BW_TARGET
static ASTRETCH_AVX512BW_TARGET int64_t astretch_corr_i_avx512(const int16_t *a,
      const int16_t *b, unsigned n, uint64_t energy)
{
   unsigned i;
   int64_t dot;
   __m512i sum = _mm512_setzero_si512();
   for (i = 0; i < n; i += 32)
   {
      __m512i x, y, d, sign;
      if (n - i >= 32)
      {
         x = _mm512_loadu_si512(a + i);
         y = _mm512_loadu_si512(b + i);
      }
      else
      {
         __mmask32 mask = (1u << (n - i)) - 1;
         x = _mm512_maskz_loadu_epi16(mask, a + i);
         y = _mm512_maskz_loadu_epi16(mask, b + i);
      }
      /* As in AVX2, bias every pair before sign extension. Count
       * zero-padded pairs too when restoring the bias. */
      d = _mm512_sub_epi32(_mm512_madd_epi16(x, y), _mm512_set1_epi32(1));
      sign = _mm512_srai_epi32(d, 31);
      sum = _mm512_add_epi64(sum, _mm512_unpacklo_epi32(d, sign));
      sum = _mm512_add_epi64(sum, _mm512_unpackhi_epi32(d, sign));
   }
   dot = _mm512_reduce_add_epi64(sum) + i / 2;
   return astretch_corr_finish(a, b, n, n, dot, energy);
}
#endif

static ASTRETCH_AVX2_TARGET int64_t astretch_corr_i_avx2(const int16_t *a,
      const int16_t *b, unsigned n, uint64_t energy)
{
   unsigned i = 0;
   int64_t dots[4], dot;
   __m256i sum = _mm256_setzero_si256();
   for (; i + 16 <= n; i += 16)
   {
      __m256i x = _mm256_loadu_si256((const __m256i*)(a + i));
      __m256i y = _mm256_loadu_si256((const __m256i*)(b + i));
      /* Pair sums range from -2147418112 to +2147483648. Subtract
       * one modulo 2^32 before sign extension and restore it below. */
      __m256i d = _mm256_sub_epi32(_mm256_madd_epi16(x, y),
            _mm256_set1_epi32(1));
      __m256i sign = _mm256_srai_epi32(d, 31);
      sum = _mm256_add_epi64(sum, _mm256_unpacklo_epi32(d, sign));
      sum = _mm256_add_epi64(sum, _mm256_unpackhi_epi32(d, sign));
   }
   _mm256_storeu_si256((__m256i*)dots, sum);
   dot = dots[0] + dots[1] + dots[2] + dots[3] + i / 2;
   return astretch_corr_finish(a, b, i, n, dot, energy);
}
#endif

/* These gathered values are native int16, unlike the shared helper's
 * wider stereo sums. Keep all accumulation and normalization exact. */
static int64_t astretch_corr_i_sse2(const int16_t *a, const int16_t *b,
      unsigned n, uint64_t energy)
{
   unsigned i = 0;
   int64_t dots[2], dot;
   __m128i sum = _mm_setzero_si128();
   for (; i + 8 <= n; i += 8)
   {
      __m128i x = _mm_loadu_si128((const __m128i*)(a + i));
      __m128i y = _mm_loadu_si128((const __m128i*)(b + i));
      /* Bias the pair range [-2147418112, 2147483648] by -1 so
       * even two INT16_MIN squares sign-extend correctly. */
      __m128i d = _mm_sub_epi32(_mm_madd_epi16(x, y), _mm_set1_epi32(1));
      __m128i sign = _mm_srai_epi32(d, 31);
      sum = _mm_add_epi64(sum, _mm_unpacklo_epi32(d, sign));
      sum = _mm_add_epi64(sum, _mm_unpackhi_epi32(d, sign));
   }
   _mm_storeu_si128((__m128i*)dots, sum);
   dot = dots[0] + dots[1] + i / 2;
   return astretch_corr_finish(a, b, i, n, dot, energy);
}
#elif WSOLA_HAVE_NEON && !defined(AUDIO_STRETCH_SCALAR)
static AUDIO_NEON_TARGET int64_t astretch_corr_i_neon(const int16_t *a,
      const int16_t *b, unsigned n, uint64_t energy)
{
   unsigned i = 0;
   int64_t dot;
   int64x2_t sum = vdupq_n_s64(0);
   for (; i + 4 <= n; i += 4)
   {
      /* Gathered samples fit in int16. Widen before adding pairs
       * since two INT16_MIN squares exceed signed int32. */
      int16x4_t x = vld1_s16(a + i);
      int16x4_t y = vld1_s16(b + i);
      sum = vpadalq_s32(sum, vmull_s16(x, y));
   }
   dot = vgetq_lane_s64(sum, 0) + vgetq_lane_s64(sum, 1);
   return astretch_corr_finish(a, b, i, n, dot, energy);
}
#endif

static void astretch_select_kernels(audio_stretch_t *s, uint64_t features)
{
   enum wsola_simd simd = WSOLA_SIMD_SCALAR;
   (void)features;
#ifdef ASTRETCH_AVX_TARGET
   s->pair_avx = (features & RETRO_SIMD_AVX) != 0;
#ifdef ASTRETCH_AVX512_TARGET
   s->quad_avx512 = (features & RETRO_SIMD_AVX512) != 0;
#endif
#endif
#if !defined(AUDIO_STRETCH_SCALAR)
#if WSOLA_HAVE_SSE2
   if (features & RETRO_SIMD_SSE2)
      simd = WSOLA_SIMD_SSE2;
#elif WSOLA_HAVE_NEON
   if (features & RETRO_SIMD_NEON)
      simd = WSOLA_SIMD_NEON;
#endif
#endif
   s->synth_simd = simd != WSOLA_SIMD_SCALAR;
   if (s->is_float)
      s->correlation.f32 = wsola_corr_get(simd);
#if WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
#ifdef ASTRETCH_AVX512BW_TARGET
   else if (s->hop >= 64 && (features & RETRO_SIMD_AVX512))
      s->correlation.s16 = astretch_corr_i_avx512;
#endif
#ifdef ASTRETCH_AVX2_TARGET
   else if (features & RETRO_SIMD_AVX2)
      s->correlation.s16 = astretch_corr_i_avx2;
#endif
   else if (simd == WSOLA_SIMD_SSE2)
      s->correlation.s16 = astretch_corr_i_sse2;
#elif WSOLA_HAVE_NEON && !defined(AUDIO_STRETCH_SCALAR)
   else if (simd == WSOLA_SIMD_NEON)
      s->correlation.s16 = astretch_corr_i_neon;
#endif
   else
      s->correlation.s16 = astretch_corr_i_scalar;
}

/* Each span is contiguous in frames, so the inner loop only strides
 * over channels. The search and reference buffers never alias input. */
static INLINE void astretch_gather(const audio_stretch_t *s, void *dst,
      const void *src, unsigned selected, unsigned frames)
{
   unsigned f;
   if (s->is_float)
   {
      const float *in = (const float*)src + selected;
      for (f = 0; f < frames; f++)
         ((float*)dst)[f] = in[f * s->channels];
   }
   else
   {
      const int16_t *in = (const int16_t*)src + selected;
      for (f = 0; f < frames; f++)
         ((int16_t*)dst)[f] = in[f * s->channels];
   }
}

static unsigned astretch_search(audio_stretch_t *s)
{
   unsigned c, f, selected = 0, begin, end, candidate, best, distance;
   unsigned index, frames, wrap;
   const void *seed;
   const void *reference = s->reference;
   const void *search = s->search;
   double energy_f = 0.0, score_f = 0.0;
   uint64_t energy_i = 0;
   int64_t score_i = INT64_MIN;
   begin = s->next > s->radius ? s->next - s->radius : 0;
   end = s->next + s->radius;
   best = s->next;
   distance = 0;
   for (c = 0; c < s->channels; c++)
   {
      if (!(s->search_channels & (1u << c))) continue;
      if (s->is_float)
      {
         double energy = 0.0;
         const float *p = (const float*)s->overlap + c;
         for (f = 0; f < s->hop; f++)
         {
            double v = p[f * s->channels];
            energy += v * v;
         }
         if (energy > energy_f) { energy_f = energy; selected = c; }
      }
      else
      {
         uint64_t energy = 0;
         const int16_t *p = (const int16_t*)s->overlap + c;
         for (f = 0; f < s->hop; f++)
         {
            int64_t v = p[f * s->channels];
            energy += (uint64_t)(v * v);
         }
         if (energy > energy_i) { energy_i = energy; selected = c; }
      }
   }
   if (s->is_float ? energy_f == 0.0 : energy_i == 0)
      return best;
   index = astretch_index(s, begin);
   frames = end - begin + s->hop;
   wrap = end + 1;
   if (s->channels == 1)
   {
      unsigned tail = s->capacity - index;
      reference = s->overlap;
      search = (const char*)s->ring + index * s->frame_bytes;
      /* Mirror only the prefix needed by windows starting before
       * the boundary. Later candidates read from the ring start. */
      if (frames > tail)
      {
         unsigned prefix = frames - tail;
         if (prefix >= s->hop)
            prefix = s->hop - 1;
         memcpy(s->search, s->ring, prefix * s->frame_bytes);
         wrap = begin + tail;
      }
      seed = (const char*)s->ring + astretch_index(s, best) * s->frame_bytes;
   }
   else
   {
      size_t sample = s->is_float ? sizeof(float) : sizeof(int16_t);
      unsigned first = s->capacity - index;
      if (first > frames)
         first = frames;
      seed = (const char*)search + (best - begin) * sample;
      astretch_gather(s, s->search,
            (const char*)s->ring + index * s->frame_bytes, selected, first);
      if (first < frames)
         astretch_gather(s, (char*)s->search + first * sample,
               s->ring, selected, frames - first);
      astretch_gather(s, s->reference, s->overlap, selected, s->hop);
   }
   if (s->is_float)
   {
      const float *window = (const float*)search;
      /* Preserve nominal-first comparisons for floating point. */
      score_f = s->correlation.f32((const float*)reference,
            (const float*)seed, s->hop, energy_f);
      for (candidate = begin; candidate <= end; candidate++, window++)
      {
         double scores[4];
         unsigned k, count = 1;
         if (candidate == wrap)
            window = (const float*)s->ring;
         if (candidate == s->next)
            continue;
#ifdef ASTRETCH_AVX_TARGET
#ifdef ASTRETCH_AVX512_TARGET
         if (s->quad_avx512 && end - candidate >= 3
               && wrap - candidate > 3 && s->next - candidate > 3)
         {
            astretch_quad_avx512((const float*)reference, window, s->hop,
                  energy_f, scores);
            count = 4;
         }
         else
#endif
         if (s->pair_avx && candidate < end && candidate + 1 != wrap
               && candidate + 1 != s->next)
         {
            astretch_pair_avx((const float*)reference, window, s->hop,
                  energy_f, scores);
            count = 2;
         }
         else
#endif
            scores[0] = s->correlation.f32((const float*)reference,
                  window, s->hop, energy_f);
         for (k = 0; k < count; k++)
         {
            unsigned pos = candidate + k;
            unsigned d = pos > s->next ? pos - s->next : s->next - pos;
            if (scores[k] > score_f || (scores[k] == score_f && d < distance))
            {
               score_f = scores[k];
               best = pos;
               distance = d;
            }
         }
         candidate += count - 1;
         window += count - 1;
      }
   }
   else
   {
      /* Adjacent windows share all but one sample. Carry the exact
       * energy of that overlap, even when the ring pointer wraps. */
      const int16_t *window = (const int16_t*)search;
      energy_i = 0;
      for (f = 0; f + 1 < s->hop; f++)
      {
         int32_t v = window[f];
         energy_i += v * v;
      }
      for (candidate = begin; candidate <= end; candidate++, window++)
      {
         unsigned d = candidate > s->next ? candidate - s->next : s->next - candidate;
         int32_t incoming, outgoing;
         int64_t score;
         if (candidate == wrap)
            window = (const int16_t*)s->ring;
         incoming = window[s->hop - 1];
         outgoing = window[0];
         energy_i += incoming * incoming;
         score = s->correlation.s16((const int16_t*)reference,
               window, s->hop, energy_i);
         energy_i -= outgoing * outgoing;
         if (score > score_i || (score == score_i && d < distance))
         {
            score_i = score;
            best = candidate;
            distance = d;
         }
      }
   }
   return best;
}

#if WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
static INLINE __m128i astretch_mix_sse2(__m128i x, __m128i y,
      __m128i weights_lo, __m128i weights_hi)
{
   const __m128i bias = _mm_set1_epi32(16384);
   __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi16(x, y), weights_lo);
   __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi16(x, y), weights_hi);
   /* Add 16383 for negative sums to round ties away from zero. */
   lo = _mm_add_epi32(lo, _mm_add_epi32(bias, _mm_srai_epi32(lo, 31)));
   hi = _mm_add_epi32(hi, _mm_add_epi32(bias, _mm_srai_epi32(hi, 31)));
   return _mm_packs_epi32(_mm_srai_epi32(lo, 15), _mm_srai_epi32(hi, 15));
}

static INLINE __m128i astretch_load6(const int16_t *src)
{
   int32_t tail;
   memcpy(&tail, src + 4, sizeof(tail));
   return _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)src),
         _mm_cvtsi32_si128(tail));
}

static INLINE void astretch_store6(int16_t *dst, __m128i v)
{
   int32_t tail = _mm_cvtsi128_si32(_mm_srli_si128(v, 8));
   _mm_storel_epi64((__m128i*)dst, v);
   memcpy(dst + 4, &tail, sizeof(tail));
}

static INLINE void astretch_synthesize_sse2(audio_stretch_t *s, int16_t *dst,
      unsigned a, unsigned b, unsigned channels, unsigned offset, unsigned frames)
{
   unsigned f;
   const int16_t *ring = (const int16_t*)s->ring;
   const uint16_t *window = (const uint16_t*)s->window + offset;
   int16_t *prev = (int16_t*)s->overlap + offset * s->channels;
   /* The first frame has zero incoming weight. Copy it separately
    * so both remaining Q15 weights fit in signed 16-bit lanes. */
   for (f = 0; f < frames; f++)
   {
      unsigned o = f * channels;
      int w = window[f];
      __m128i weights = _mm_set1_epi32((w << 16) | (32768 - w));
      if (!w)
      {
         memcpy(dst + o, prev + o, channels * 2);
         memcpy(prev + o, ring + b * channels, channels * 2);
      }
      else if (channels == 6)
      {
         __m128i mixed = astretch_mix_sse2(astretch_load6(prev + o),
               astretch_load6(ring + a * 6), weights, weights);
         astretch_store6(dst + o, mixed);
         memcpy(prev + o, ring + b * 6, 12);
      }
      else if (channels == 2 && (f + 4 > frames ||
               a + 4 > s->capacity || b + 4 > s->capacity))
      {
         unsigned c;
         for (c = 0; c < 2; c++)
         {
            int32_t sum = prev[o + c] * (32768 - w) + ring[a * 2 + c] * w;
            dst[o + c] = (int16_t)(sum < 0
                  ? -((-sum + 16384) / 32768) : (sum + 16384) / 32768);
         }
         memcpy(prev + o, ring + b * 2, 4);
      }
      else
      {
         __m128i x = _mm_loadu_si128((const __m128i*)(prev + o));
         __m128i y = _mm_loadu_si128((const __m128i*)(ring + a * channels));
         __m128i lo = weights, hi = weights;
         if (channels == 2)
         {
            __m128i in = _mm_loadl_epi64((const __m128i*)(window + f));
            __m128i pairs = _mm_unpacklo_epi16(
                  _mm_sub_epi16(_mm_set1_epi16(INT16_MIN), in), in);
            lo = _mm_unpacklo_epi32(pairs, pairs);
            hi = _mm_unpackhi_epi32(pairs, pairs);
         }
         _mm_storeu_si128((__m128i*)(dst + o), astretch_mix_sse2(x, y, lo, hi));
         _mm_storeu_si128((__m128i*)(prev + o),
               _mm_loadu_si128((const __m128i*)(ring + b * channels)));
         if (channels == 2)
         {
            f += 3;
            a += 3;
            b += 3;
         }
      }
      if (++a == s->capacity) a = 0;
      if (++b == s->capacity) b = 0;
   }
}

/* Keep the original loop where contraction or reassociation can give
 * the vector and scalar expressions different rounding. */
#if !defined(__FMA__) && !(defined(__clang__) && defined(__FAST_MATH__))
#define ASTRETCH_FLOAT_SSE2
static INLINE void astretch_synthesize_float_sse2(audio_stretch_t *s,
      float *dst, unsigned a, unsigned b, unsigned channels, unsigned offset, unsigned frames)
{
   const float *ring = (const float*)s->ring;
   const float *window = (const float*)s->window + offset;
   float *prev = (float*)s->overlap + offset * s->channels;
   unsigned f;
   for (f = 0; f < frames; f++)
   {
      unsigned o = f * channels;
      const float *current = ring + a * channels;
      const float *next = ring + b * channels;
      __m128 w = _mm_set1_ps(window[f]);
      __m128 inv;
      unsigned c, count = channels;
      if (channels == 2 && f + 1 < frames &&
            a + 1 < s->capacity && b + 1 < s->capacity)
      {
         w = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(window + f));
         w = _mm_unpacklo_ps(w, w);
         count = 4;
         f++;
         a++;
         b++;
      }
      inv = _mm_sub_ps(_mm_set1_ps(1.0f), w);
      for (c = 0; c + 4 <= count; c += 4)
      {
         __m128 x = _mm_loadu_ps(prev + o + c);
         __m128 y = _mm_loadu_ps(current + c);
         _mm_storeu_ps(dst + o + c,
               _mm_add_ps(_mm_mul_ps(x, inv), _mm_mul_ps(y, w)));
         _mm_storeu_ps(prev + o + c, _mm_loadu_ps(next + c));
      }
      if (c < count)
      {
         /* Two samples remain for 5.1 or an unpaired stereo frame. */
         __m128 x = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(prev + o + c));
         __m128 y = _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)(current + c));
         _mm_storel_pi((__m64*)(dst + o + c),
               _mm_add_ps(_mm_mul_ps(x, inv), _mm_mul_ps(y, w)));
         memcpy(prev + o + c, next + c, 2 * sizeof(float));
      }
      if (++a == s->capacity) a = 0;
      if (++b == s->capacity) b = 0;
   }
}
#endif
#endif

#if WSOLA_HAVE_NEON && !defined(AUDIO_STRETCH_SCALAR)
static AUDIO_NEON_TARGET INLINE int16x4_t astretch_mix_neon(
      const int16_t *prev, const int16_t *current, int16x4_t w)
{
   int16x4_t inv = vsub_s16(vdup_n_s16(INT16_MIN), w);
   int32x4_t sum = vmull_s16(vld1_s16(prev), inv);
   sum = vmlal_s16(sum, vld1_s16(current), w);
   /* Rounded shift adds 16384. Subtract one first for negative ties. */
   return vrshrn_n_s32(vaddq_s32(sum, vshrq_n_s32(sum, 31)), 15);
}

/* ARMv7 NEON flushes subnormals, and Clang can contract the original
 * float expression differently from the explicit vector operations. */
#if defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
#define ASTRETCH_FLOAT_NEON
static AUDIO_NEON_TARGET void astretch_synthesize_float_neon(audio_stretch_t *s,
      float *dst, unsigned a, unsigned b, unsigned offset, unsigned frames)
{
   const float *ring = (const float*)s->ring;
   const float *window = (const float*)s->window + offset;
   float *prev = (float*)s->overlap + offset * s->channels;
   unsigned channels = s->channels, f;
   for (f = 0; f < frames; f++)
   {
      unsigned o = f * channels;
      unsigned c, count = channels;
      const float *current = ring + a * channels;
      const float *next = ring + b * channels;
      float32x4_t w = vdupq_n_f32(window[f]);
      float32x4_t inv;
      if (channels == 2 && f + 1 < frames &&
            a + 1 < s->capacity && b + 1 < s->capacity)
      {
         w = vcombine_f32(vget_low_f32(w), vdup_n_f32(window[f + 1]));
         count = 4;
         f++;
         a++;
         b++;
      }
      inv = vsubq_f32(vdupq_n_f32(1.0f), w);
      for (c = 0; c + 4 <= count; c += 4)
      {
         float32x4_t x = vmulq_f32(vld1q_f32(prev + o + c), inv);
         float32x4_t y = vmulq_f32(vld1q_f32(current + c), w);
         vst1q_f32(dst + o + c, vaddq_f32(x, y));
         vst1q_f32(prev + o + c, vld1q_f32(next + c));
      }
      if (c < count)
      {
         float32x2_t x = vmul_f32(vld1_f32(prev + o + c), vget_low_f32(inv));
         float32x2_t y = vmul_f32(vld1_f32(current + c), vget_low_f32(w));
         vst1_f32(dst + o + c, vadd_f32(x, y));
         vst1_f32(prev + o + c, vld1_f32(next + c));
      }
      if (++a == s->capacity) a = 0;
      if (++b == s->capacity) b = 0;
   }
}

#endif

static AUDIO_NEON_TARGET void astretch_synthesize_neon(audio_stretch_t *s,
      int16_t *dst, unsigned a, unsigned b, unsigned offset, unsigned frames)
{
   const int16_t *ring = (const int16_t*)s->ring;
   const uint16_t *window = (const uint16_t*)s->window + offset;
   int16_t *prev = (int16_t*)s->overlap + offset * s->channels;
   unsigned channels = s->channels, f;
   /* The first outgoing weight is 32768, outside signed Q15. */
   for (f = 0; f < frames; f++)
   {
      unsigned o = f * channels;
      int16x4_t w = vdup_n_s16((int16_t)window[f]);
      if (!window[f])
      {
         memcpy(dst + o, prev + o, s->frame_bytes);
         memcpy(prev + o, ring + b * channels, s->frame_bytes);
      }
      else if (channels == 2)
      {
         if (f + 1 < frames && a + 1 < s->capacity && b + 1 < s->capacity)
         {
            int16x4_t next = vdup_n_s16((int16_t)window[f + 1]);
            w = vext_s16(w, next, 2);
            vst1_s16(dst + o, astretch_mix_neon(prev + o, ring + a * 2, w));
            vst1_s16(prev + o, vld1_s16(ring + b * 2));
            f++;
            a++;
            b++;
         }
         else
         {
            unsigned c;
            for (c = 0; c < 2; c++)
            {
               int weight = window[f];
               int32_t sum = prev[o + c] * (32768 - weight) + ring[a * 2 + c] * weight;
               dst[o + c] = (int16_t)(sum < 0
                     ? -((-sum + 16384) / 32768) : (sum + 16384) / 32768);
               prev[o + c] = ring[b * 2 + c];
            }
         }
      }
      else
      {
         /* Overlap the two groups for 5..7 channels, keeping both
          * reads within this frame before replacing the history. */
         unsigned tail = channels - 4;
         const int16_t *current = ring + a * channels;
         const int16_t *next = ring + b * channels;
         vst1_s16(dst + o, astretch_mix_neon(prev + o, current, w));
         if (tail)
            vst1_s16(dst + o + tail,
                  astretch_mix_neon(prev + o + tail, current + tail, w));
         vst1_s16(prev + o, vld1_s16(next));
         if (tail)
            vst1_s16(prev + o + tail, vld1_s16(next + tail));
      }
      if (++a == s->capacity) a = 0;
      if (++b == s->capacity) b = 0;
   }
}
#endif

static void astretch_synthesize(audio_stretch_t *s, void *dst, unsigned start,
      unsigned offset, unsigned frames)
{
   unsigned f, c;
   unsigned a = astretch_index(s, start + offset);
   unsigned b = astretch_index(s, start + s->hop + offset);
#if (WSOLA_HAVE_SSE2 || WSOLA_HAVE_NEON) && !defined(AUDIO_STRETCH_SCALAR)
   bool vector = s->synth_simd &&
         (uintptr_t)dst % (s->is_float ? sizeof(float) : sizeof(int16_t)) == 0;
#if WSOLA_HAVE_SSE2
#ifdef ASTRETCH_FLOAT_SSE2
   if (vector && s->is_float)
   {
      switch (s->channels)
      {
         case 2: astretch_synthesize_float_sse2(s, (float*)dst, a, b, 2, offset, frames); return;
         case 4: astretch_synthesize_float_sse2(s, (float*)dst, a, b, 4, offset, frames); return;
         case 6: astretch_synthesize_float_sse2(s, (float*)dst, a, b, 6, offset, frames); return;
         case 8: astretch_synthesize_float_sse2(s, (float*)dst, a, b, 8, offset, frames); return;
      }
   }
#endif
   if (vector && !s->is_float)
   {
      switch (s->channels)
      {
         case 2: astretch_synthesize_sse2(s, (int16_t*)dst, a, b, 2, offset, frames); return;
         case 6: astretch_synthesize_sse2(s, (int16_t*)dst, a, b, 6, offset, frames); return;
         case 8: astretch_synthesize_sse2(s, (int16_t*)dst, a, b, 8, offset, frames); return;
      }
   }
#elif WSOLA_HAVE_NEON
#ifdef ASTRETCH_FLOAT_NEON
   if (vector && s->is_float && s->channels <= 8 && !(s->channels & 1))
   {
      astretch_synthesize_float_neon(s, (float*)dst, a, b, offset, frames);
      return;
   }
#endif
   if (vector && !s->is_float &&
         (s->channels == 2 || (s->channels >= 4 && s->channels <= 8)))
   {
      astretch_synthesize_neon(s, (int16_t*)dst, a, b, offset, frames);
      return;
   }
#endif
#endif
   for (f = 0; f < frames; f++)
   {
      if (s->is_float)
      {
         float w = ((const float*)s->window)[offset + f];
         for (c = 0; c < s->channels; c++)
         {
            unsigned o = f * s->channels + c;
            float previous = ((float*)s->overlap)[offset * s->channels + o];
            float current = ((const float*)s->ring)[a * s->channels + c];
            float mixed = previous * (1.0f - w) + current * w;
            memcpy((char*)dst + o * sizeof(mixed), &mixed, sizeof(mixed));
            ((float*)s->overlap)[offset * s->channels + o] = ((const float*)s->ring)[b * s->channels + c];
         }
      }
      else
      {
         unsigned w = ((const uint16_t*)s->window)[offset + f];
         for (c = 0; c < s->channels; c++)
         {
            unsigned o = f * s->channels + c;
            int64_t sum = (int64_t)((int16_t*)s->overlap)[offset * s->channels + o] * (32768 - w)
               + (int64_t)((const int16_t*)s->ring)[a * s->channels + c] * w;
            /* Convex Q15 mix; nearest, half away from zero, no clipping. */
            int16_t mixed = (int16_t)(sum < 0
                  ? -((-sum + 16384) / 32768) : (sum + 16384) / 32768);
            memcpy((char*)dst + o * sizeof(mixed), &mixed, sizeof(mixed));
            ((int16_t*)s->overlap)[offset * s->channels + o] = ((const int16_t*)s->ring)[b * s->channels + c];
         }
      }
      if (++a == s->capacity) a = 0;
      if (++b == s->capacity) b = 0;
   }
}

audio_stretch_t *audio_stretch_new(unsigned rate, unsigned channels,
      bool is_float, uint32_t search_channels)
{
   audio_stretch_t *s;
   unsigned hop, radius, capacity, f;
   size_t sample, native_bytes, mirror_bytes, scratch_bytes, bytes;
   char *p;
   if (rate < 8000 || rate > 192000 || !channels
         || channels > AUDIO_STRETCH_MAX_CHANNELS
         || !search_channels || (search_channels >> channels)) return NULL;
   hop = (rate + 187) / 375;
   radius = hop * 4;
   capacity = 2 * hop + 2 * radius;
   sample = is_float ? sizeof(float) : sizeof(int16_t);
   native_bytes = (capacity + hop) * channels * sample;
   mirror_bytes = channels == 1 ? (hop - 1) * sample : 0;
   scratch_bytes = channels == 1 ? 0 : (2 * hop + 2 * radius) * sample;
   bytes = sizeof(*s) + native_bytes + mirror_bytes + scratch_bytes + hop * sample;
   s = (audio_stretch_t*)calloc(1, bytes);
   if (!s) return NULL;
   s->channels = channels; s->hop = hop; s->radius = radius;
   s->capacity = capacity; s->is_float = is_float;
   s->search_channels = search_channels;
   s->bytes = bytes; s->frame_bytes = channels * sample;
   p = (char*)(s + 1);
   s->ring = p;
   s->overlap = p + capacity * s->frame_bytes + mirror_bytes;
   s->reference = channels == 1 ? NULL : p + native_bytes;
   s->search = channels == 1 ? p + capacity * sample
      : p + native_bytes + hop * sample;
   s->window = p + native_bytes + mirror_bytes + scratch_bytes;
   astretch_select_kernels(s, cpu_features_get());
   for (f = 0; f < hop; f++)
   {
      if (is_float) ((float*)s->window)[f] = (float)f / hop;
      else ((uint16_t*)s->window)[f] = (uint16_t)((f * 32768u) / hop);
   }
   return s;
}

void audio_stretch_free(audio_stretch_t *s) { free(s); }
size_t audio_stretch_storage(const audio_stretch_t *s) { return s ? s->bytes : 0; }
unsigned audio_stretch_hop(const audio_stretch_t *s) { return s ? s->hop : 0; }
void audio_stretch_reset(audio_stretch_t *s)
{
   if (!s) return;
   s->head = s->count = s->next = s->pending = 0;
   s->fraction = 0;
   s->tail_end = s->tail_read = 0;
   s->started = s->draining = s->source_gap = s->gap_reported = false;
}

/* The ring is pinned until the pending slice is complete. A resumed
 * mix advances only the matching part of the window and overlap. */
static void astretch_emit(audio_stretch_t *s, void *dst, unsigned frames)
{
   unsigned offset = s->hop - s->pending;
   if (s->pending_mix)
      astretch_synthesize(s, dst, s->tail_end - 2 * s->hop, offset, frames);
   else
      astretch_copy(s, dst, offset, frames);
   s->pending -= frames;
}

bool audio_stretch_process(audio_stretch_t *s, struct audio_stretch_io *io,
      double tempo)
{
   uint64_t bits, step;
   void *owned;
   bool borrow = false, aligned;
   if (!io) return false;
   io->input_used = io->output_frames = 0;
   memcpy(&bits, &tempo, sizeof(bits));
   if (!s || s->draining || bits >= UINT64_C(0x7ff0000000000000) || tempo < 0.25 || tempo > 32.0
         || (!io->input && io->input_frames) || (!io->output && io->output_capacity)
         || io->input_frames > (size_t)-1 / s->frame_bytes
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   owned = s + 1;
   aligned = ((uintptr_t)io->input % (s->is_float ? sizeof(float) : sizeof(int16_t))) == 0;
   step = (uint64_t)(tempo * s->hop * 4294967296.0 + 0.5);
   while (io->output_frames < io->output_capacity)
   {
      size_t remaining = io->output_capacity - io->output_frames;
      void *dst = (char*)io->output + io->output_frames * s->frame_bytes;
      unsigned needed, start;
      if (s->pending)
      {
         size_t n = s->pending < remaining ? s->pending : remaining;
         astretch_emit(s, dst, (unsigned)n);
         io->output_frames += n;
         continue;
      }
      if (s->started && s->next > s->radius)
      {
         unsigned drop = s->next - s->radius;
         size_t skip;
         if (drop > s->count) drop = s->count;
         if (drop > s->tail_end) s->source_gap = true;
         s->tail_end = drop < s->tail_end ? s->tail_end - drop : 0;
         s->head = astretch_index(s, drop);
         s->count -= drop; s->next -= drop;
         skip = s->next - s->radius;
         if (skip > io->input_frames - io->input_used) skip = io->input_frames - io->input_used;
         if (skip) s->source_gap = true;
         s->next -= (unsigned)skip; io->input_used += skip;
         if (s->next > s->radius) break;
      }
      needed = (s->started ? s->next + s->radius : 0) + 2 * s->hop;
      /* Once the old history has left the ring, every live frame is
       * a suffix of the input consumed in this call. Rebase that suffix
       * at zero each hop so search and synthesis never wrap into it. */
      if (!borrow && aligned && s->count <= io->input_used &&
            io->input_frames - io->input_used > s->capacity)
         borrow = true;
      if (borrow)
      {
         size_t n = needed > s->count ? needed - s->count : 0;
         if (n > io->input_frames - io->input_used)
            n = io->input_frames - io->input_used;
         io->input_used += n;
         s->count += (unsigned)n;
         s->head = 0;
         s->ring = (const char*)io->input +
               (io->input_used - s->count) * s->frame_bytes;
      }
      else while (s->count < needed && io->input_used < io->input_frames)
      {
         unsigned index = astretch_index(s, s->count);
         size_t n = needed - s->count;
         if (n > s->capacity - index) n = s->capacity - index;
         if (n > io->input_frames - io->input_used) n = io->input_frames - io->input_used;
         memcpy((char*)owned + index * s->frame_bytes,
               (const char*)io->input + io->input_used * s->frame_bytes, n * s->frame_bytes);
         s->count += (unsigned)n; io->input_used += n;
      }
      if (s->count < needed) break;
      start = s->started ? astretch_search(s) : 0;
      s->pending_mix = s->started;
      if (!s->started)
      {
         astretch_copy(s, s->overlap, s->hop, s->hop);
         s->started = true;
      }
      s->tail_end = start + 2 * s->hop;
      s->source_gap = false;
      s->pending = s->hop;
      if (remaining > s->hop) remaining = s->hop;
      astretch_emit(s, dst, (unsigned)remaining);
      io->output_frames += remaining;
      {
         uint64_t advance = step + s->fraction;
         s->next += (unsigned)(advance >> 32);
         s->fraction = (uint32_t)advance;
      }
   }
   if (borrow)
   {
      /* No caller storage may outlive this call, including on partial
       * output, input starvation or a large tempo skip. */
      if (s->count)
         memcpy(owned, s->ring, s->count * s->frame_bytes);
      s->ring = owned;
      s->head = 0;
   }
   return true;
}

bool audio_stretch_drain(audio_stretch_t *s, struct audio_stretch_drain_io *io)
{
   size_t n, remaining;
   char *dst;
   if (!io) return false;
   io->output_frames = 0;
   io->gap_offset = (size_t)-1;
   io->complete = false;
   if (!s || (!io->output && io->output_capacity)
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   if (!io->output_capacity)
   {
      io->complete = !s->pending && (!s->started || s->tail_read == s->hop)
         && s->count == s->tail_end;
      return true;
   }
   s->draining = true;
   dst = (char*)io->output;
   remaining = io->output_capacity;
   n = s->pending < remaining ? s->pending : remaining;
   if (n)
   {
      astretch_emit(s, dst, (unsigned)n);
      io->output_frames += n; remaining -= n; dst += n * s->frame_bytes;
   }
   if (s->pending)
      return true;
   if (s->tail_end)
   {
      s->head = astretch_index(s, s->tail_end);
      s->count -= s->tail_end;
      s->tail_end = 0;
   }
   if (s->started && remaining)
   {
      n = s->hop - s->tail_read;
      if (n > remaining) n = remaining;
      if (n)
      {
         memcpy(dst, (const char*)s->overlap + s->tail_read * s->frame_bytes, n * s->frame_bytes);
         s->tail_read += (unsigned)n;
         io->output_frames += n; remaining -= n; dst += n * s->frame_bytes;
      }
   }
   if (!s->pending && (!s->started || s->tail_read == s->hop))
   {
      if (s->source_gap && !s->gap_reported)
      {
         io->gap_offset = io->output_frames;
         s->gap_reported = true;
      }
      n = s->count < remaining ? s->count : remaining;
      if (n)
      {
         astretch_copy(s, dst, 0, (unsigned)n);
         s->head = astretch_index(s, (unsigned)n);
         s->count -= (unsigned)n;
         io->output_frames += n;
      }
   }
   io->complete = !s->pending && (!s->started || s->tail_read == s->hop) && !s->count;
   return true;
}

bool audio_stretch_crossfade(void *output, const void *outgoing,
      const void *incoming, size_t frames, unsigned channels, bool is_float,
      unsigned offset, unsigned total)
{
   unsigned denominator, weight, step, carry, remainder, c;
   size_t f, sample;
   if (!channels || channels > AUDIO_STRETCH_MAX_CHANNELS
         || !total || total > 65536
         || offset > total || frames > total - offset
         || (frames && (!output || !outgoing || !incoming))) return false;
   if (!frames) return true;
   denominator = total > 1 ? total - 1 : 1;
   weight = total > 1 ? (offset * UINT32_C(65536)) / denominator : 65536;
   remainder = total > 1 ? (offset * UINT32_C(65536)) % denominator : 0;
   step = 65536 / denominator;
   carry = 65536 % denominator;
   sample = 0;
   for (f = 0; f < frames; f++)
   {
      if (!weight || weight == 65536)
      {
         size_t bytes = channels * (is_float ? sizeof(float) : sizeof(int16_t));
         const char *src = (const char*)(weight ? incoming : outgoing)
            + f * bytes;
         char *dst = (char*)output + f * bytes;
         if (dst != src) memcpy(dst, src, bytes);
         sample += channels;
      }
      else if (is_float)
      {
         float b = (float)weight * (1.0f / 65536.0f);
         float a = 1.0f - b;
         for (c = 0; c < channels; c++, sample++)
            ((float*)output)[sample] = ((const float*)outgoing)[sample] * a
               + ((const float*)incoming)[sample] * b;
      }
      else
         for (c = 0; c < channels; c++, sample++)
         {
            int64_t value = (int64_t)((const int16_t*)outgoing)[sample] * (65536 - weight)
               + (int64_t)((const int16_t*)incoming)[sample] * weight;
            ((int16_t*)output)[sample] = (int16_t)(value < 0
                  ? -((-value + 32768) / 65536) : (value + 32768) / 65536);
         }
      weight += step;
      remainder += carry;
      if (remainder >= denominator) { remainder -= denominator; weight++; }
   }
   return true;
}

struct audio_stretch_transition
{
   size_t frame_bytes;
   unsigned channels, capacity, head, count, fade_total, fade_offset;
   bool is_float, flushing;
};

audio_stretch_transition_t *audio_stretch_transition_new(unsigned channels,
      bool is_float, unsigned tail_frames)
{
   audio_stretch_transition_t *s;
   size_t frame;
   if (!channels || channels > AUDIO_STRETCH_MAX_CHANNELS
         || !tail_frames || tail_frames > 65536)
      return NULL;
   frame = channels * (is_float ? sizeof(float) : sizeof(int16_t));
   s = (audio_stretch_transition_t*)calloc(1, sizeof(*s) + tail_frames * frame);
   if (!s) return NULL;
   s->channels = channels; s->capacity = tail_frames;
   s->frame_bytes = frame; s->is_float = is_float;
   return s;
}

void audio_stretch_transition_free(audio_stretch_transition_t *s) { free(s); }

void audio_stretch_transition_reset(audio_stretch_transition_t *s)
{
   if (!s) return;
   s->head = s->count = s->fade_total = s->fade_offset = 0;
   s->flushing = false;
}

bool audio_stretch_transition_boundary(audio_stretch_transition_t *s)
{
   if (!s || s->flushing || s->fade_total) return false;
   s->fade_total = s->count;
   s->fade_offset = 0;
   return true;
}

/* Pop old frames, or append new frames, using at most two native copies. */
static void astretch_transition_copy(audio_stretch_transition_t *s,
      void *buffer, unsigned frames, bool append)
{
   unsigned index = append ? (s->head + s->count) % s->capacity : s->head;
   unsigned first = s->capacity - index;
   char *ring = (char*)(s + 1);
   if (first > frames) first = frames;
   if (append)
   {
      memcpy(ring + index * s->frame_bytes, buffer, first * s->frame_bytes);
      if (frames > first)
         memcpy(ring, (char*)buffer + first * s->frame_bytes,
               (frames - first) * s->frame_bytes);
      s->count += frames;
   }
   else
   {
      memcpy(buffer, ring + index * s->frame_bytes, first * s->frame_bytes);
      if (frames > first)
         memcpy((char*)buffer + first * s->frame_bytes, ring,
               (frames - first) * s->frame_bytes);
      s->count -= frames;
      s->head = (s->head + frames) % s->capacity;
   }
}

bool audio_stretch_transition_process(audio_stretch_transition_t *s,
      struct audio_stretch_io *io)
{
   size_t n, old, direct, available, space;
   const char *src;
   char *dst;
   if (!io) return false;
   io->input_used = io->output_frames = 0;
   if (!s || s->flushing || (!io->input && io->input_frames)
         || (!io->output && io->output_capacity)
         || io->input_frames > (size_t)-1 / s->frame_bytes
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   if (!io->output_capacity || !io->input_frames) return true;
   src = (const char*)io->input; dst = (char*)io->output;
   available = io->input_frames; space = io->output_capacity;
   while (s->fade_total && available && space)
   {
      n = s->capacity - s->head;
      if (n > s->count) n = s->count;
      if (n > available) n = available;
      if (n > space) n = space;
      audio_stretch_crossfade(dst, (char*)(s + 1) + s->head * s->frame_bytes,
            src, n, s->channels, s->is_float, s->fade_offset, s->fade_total);
      s->head = (s->head + (unsigned)n) % s->capacity;
      s->count -= (unsigned)n; s->fade_offset += (unsigned)n;
      if (!s->count) s->fade_total = s->fade_offset = 0;
      src += n * s->frame_bytes; dst += n * s->frame_bytes;
      available -= n; space -= n;
      io->input_used += n; io->output_frames += n;
   }
   if (!available || !space) return true;
   n = s->capacity - s->count;
   n = available > n ? available - n : 0;
   if (n > space) n = space;
   old = n < s->count ? n : s->count;
   if (old) astretch_transition_copy(s, dst, (unsigned)old, false);
   direct = n - old;
   if (direct)
   {
      memcpy(dst + old * s->frame_bytes, src, direct * s->frame_bytes);
      src += direct * s->frame_bytes;
      available -= direct; io->input_used += direct;
   }
   io->output_frames += n;
   n = s->capacity - s->count;
   if (n > available) n = available;
   if (n) astretch_transition_copy(s, (void*)src, (unsigned)n, true);
   io->input_used += n;
   return true;
}

bool audio_stretch_transition_flush(audio_stretch_transition_t *s,
      struct audio_stretch_drain_io *io)
{
   size_t n;
   if (!io) return false;
   io->output_frames = 0; io->gap_offset = (size_t)-1; io->complete = false;
   if (!s || (!io->output && io->output_capacity)
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   if (io->output_capacity)
   {
      s->flushing = true;
      if (s->fade_offset) s->count = 0;
      s->fade_total = s->fade_offset = 0;
      n = s->count < io->output_capacity ? s->count : io->output_capacity;
      if (n) astretch_transition_copy(s, io->output, (unsigned)n, false);
      io->output_frames = n;
   }
   io->complete = !s->count || s->fade_offset != 0;
   return true;
}

enum astretch_stream_phase
{
   ASTRETCH_STREAM_RAW, ASTRETCH_STREAM_ACTIVE, ASTRETCH_STREAM_EXIT,
   ASTRETCH_STREAM_JOIN, ASTRETCH_STREAM_FLUSH, ASTRETCH_STREAM_DONE
};

struct audio_stretch_stream
{
   audio_stretch_t *engine;
   audio_stretch_transition_t *transition;
   size_t frame_bytes, count, read, gap;
   void *bound_output;
   const void *bound_source;
   size_t bound_capacity, bound_count, bound_read;
   unsigned hop;
   enum astretch_stream_phase phase;
   bool eof;
};

void audio_stretch_stream_free(audio_stretch_stream_t *s)
{
   if (!s) return;
   audio_stretch_free(s->engine);
   audio_stretch_transition_free(s->transition);
   free(s);
}

audio_stretch_stream_t *audio_stretch_stream_new(unsigned rate, unsigned channels,
      bool is_float, uint32_t search_channels)
{
   audio_stretch_stream_t *s;
   unsigned hop;
   size_t frame;
   if (rate < 8000 || rate > 192000 || !channels
         || channels > AUDIO_STRETCH_MAX_CHANNELS
         || !search_channels || (search_channels >> channels)) return NULL;
   hop = (rate + 187) / 375;
   frame = channels * (is_float ? sizeof(float) : sizeof(int16_t));
   s = (audio_stretch_stream_t*)calloc(1, sizeof(*s) + hop * frame);
   if (!s) return NULL;
   s->engine = audio_stretch_new(rate, channels, is_float, search_channels);
   s->transition = audio_stretch_transition_new(channels, is_float, hop);
   if (!s->engine || !s->transition) { audio_stretch_stream_free(s); return NULL; }
   s->hop = hop; s->frame_bytes = frame; s->gap = (size_t)-1;
   return s;
}

void audio_stretch_stream_reset(audio_stretch_stream_t *s)
{
   if (!s) return;
   audio_stretch_reset(s->engine);
   audio_stretch_transition_reset(s->transition);
   s->count = s->read = 0; s->gap = (size_t)-1;
   s->phase = ASTRETCH_STREAM_RAW; s->eof = false;
   s->bound_count = s->bound_read = 0;
   s->bound_source = NULL;
}

bool audio_stretch_stream_quiescent(const audio_stretch_stream_t *s)
{
   return !s || (s->phase == ASTRETCH_STREAM_RAW && !s->bound_count
         && !s->count && !s->eof);
}

bool audio_stretch_stream_needs_input(const audio_stretch_stream_t *s)
{
   const audio_stretch_t *engine;
   unsigned needed;
   if (!s || s->eof || s->bound_read < s->bound_count || s->read < s->count)
      return false;
   if (s->phase == ASTRETCH_STREAM_RAW) return true;
   if (s->phase != ASTRETCH_STREAM_ACTIVE) return false;
   engine = s->engine;
   if (engine->pending || engine->draining) return false;
   /* Dropping an exhausted search prefix reduces count and next equally. */
   needed = (engine->started ? engine->next + engine->radius : 0)
      + 2 * engine->hop;
   return engine->count < needed;
}

static void astretch_stream_pump(audio_stretch_stream_t *s,
      struct audio_stretch_io *io, double tempo, bool active)
{
   while (io->output_frames < io->output_capacity)
   {
      struct audio_stretch_io part;
      struct audio_stretch_drain_io drain;
      size_t n;
      part.input = io->input ? (const char*)io->input + io->input_used * s->frame_bytes : NULL;
      part.input_frames = io->input_frames - io->input_used;
      part.output = (char*)io->output + io->output_frames * s->frame_bytes;
      part.output_capacity = io->output_capacity - io->output_frames;
      if (s->gap == s->read)
      {
         /* A drain reports at most one boundary after all active output. */
         audio_stretch_transition_boundary(s->transition);
         s->gap = (size_t)-1;
      }
      if (s->read < s->count)
      {
         n = s->count - s->read;
         if (s->gap != (size_t)-1 && n > s->gap - s->read) n = s->gap - s->read;
         part.input = (char*)(s + 1) + s->read * s->frame_bytes;
         part.input_frames = n;
         audio_stretch_transition_process(s->transition, &part);
         s->read += part.input_used; io->output_frames += part.output_frames;
         continue;
      }
      s->read = s->count = 0;
      if (s->phase == ASTRETCH_STREAM_ACTIVE && (!active || s->eof))
         s->phase = ASTRETCH_STREAM_EXIT;
      if (s->phase == ASTRETCH_STREAM_RAW)
      {
         if (s->eof) { s->phase = ASTRETCH_STREAM_DONE; break; }
         if (active) { s->phase = ASTRETCH_STREAM_ACTIVE; continue; }
         n = part.input_frames < part.output_capacity ? part.input_frames : part.output_capacity;
         if (n) memcpy(part.output, part.input, n * s->frame_bytes);
         io->input_used += n; io->output_frames += n;
         break;
      }
      if (s->phase == ASTRETCH_STREAM_ACTIVE)
      {
         audio_stretch_process(s->engine, &part, tempo);
         io->input_used += part.input_used;
         io->output_frames += part.output_frames;
         break;
      }
      else if (s->phase == ASTRETCH_STREAM_EXIT)
      {
         drain.output = s + 1; drain.output_capacity = s->hop;
         audio_stretch_drain(s->engine, &drain);
         s->count = drain.output_frames; s->gap = drain.gap_offset;
         if (drain.complete) s->phase = ASTRETCH_STREAM_JOIN;
      }
      else if (s->phase == ASTRETCH_STREAM_JOIN)
      {
         if (s->transition->fade_total && !s->eof)
         {
            if (part.input_frames > s->transition->count)
               part.input_frames = s->transition->count;
            if (!part.input_frames) break;
            audio_stretch_transition_process(s->transition, &part);
            io->input_used += part.input_used; io->output_frames += part.output_frames;
         }
         else s->phase = ASTRETCH_STREAM_FLUSH;
      }
      else if (s->phase == ASTRETCH_STREAM_FLUSH)
      {
         drain.output = part.output; drain.output_capacity = part.output_capacity;
         audio_stretch_transition_flush(s->transition, &drain);
         io->output_frames += drain.output_frames;
         if (drain.complete)
         {
            audio_stretch_reset(s->engine);
            audio_stretch_transition_reset(s->transition);
            s->phase = s->eof ? ASTRETCH_STREAM_DONE : ASTRETCH_STREAM_RAW;
         }
      }
      else break;
   }
}

static bool astretch_stream_process(audio_stretch_stream_t *s,
      struct audio_stretch_io *io, double tempo, bool active)
{
   uint64_t bits;
   if (!io) return false;
   io->input_used = io->output_frames = 0;
   memcpy(&bits, &tempo, sizeof(bits));
   if (!s || s->eof || bits >= UINT64_C(0x7ff0000000000000)
         || tempo < 0.25 || tempo > 32.0
         || (!io->input && io->input_frames) || (!io->output && io->output_capacity)
         || io->input_frames > (size_t)-1 / s->frame_bytes
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   if (io->output_capacity && !active && s->phase == ASTRETCH_STREAM_ACTIVE)
      s->phase = ASTRETCH_STREAM_EXIT;
   astretch_stream_pump(s, io, tempo, active);
   return true;
}

static bool astretch_stream_flush(audio_stretch_stream_t *s,
      struct audio_stretch_drain_io *io)
{
   struct audio_stretch_io part;
   if (!io) return false;
   io->output_frames = 0; io->gap_offset = (size_t)-1; io->complete = false;
   if (!s || (!io->output && io->output_capacity)
         || io->output_capacity > (size_t)-1 / s->frame_bytes) return false;
   if (io->output_capacity)
   {
      s->eof = true;
      memset(&part, 0, sizeof(part));
      part.output = io->output; part.output_capacity = io->output_capacity;
      astretch_stream_pump(s, &part, 1.0, false);
      io->output_frames = part.output_frames;
   }
   io->complete = s->phase == ASTRETCH_STREAM_DONE;
   return true;
}

bool audio_stretch_stream_process(audio_stretch_stream_t *s,
      struct audio_stretch_io *io, double tempo, bool active)
{
   if (s && s->bound_output)
   {
      if (io) io->input_used = io->output_frames = 0;
      return false;
   }
   return astretch_stream_process(s, io, tempo, active);
}

bool audio_stretch_stream_flush(audio_stretch_stream_t *s,
      struct audio_stretch_drain_io *io)
{
   if (s && s->bound_output)
   {
      if (io)
      {
         io->output_frames = 0; io->gap_offset = (size_t)-1; io->complete = false;
      }
      return false;
   }
   return astretch_stream_flush(s, io);
}

bool audio_stretch_stream_bind(audio_stretch_stream_t *s,
      void *output, size_t capacity)
{
   if (!s || s->phase != ASTRETCH_STREAM_RAW || s->eof || s->bound_count
         || (!!output != !!capacity)
         || capacity > (size_t)-1 / s->frame_bytes) return false;
   s->bound_output = output; s->bound_capacity = capacity;
   s->bound_read = 0;
   return true;
}

const void *audio_stretch_stream_peek(const audio_stretch_stream_t *s,
      size_t *frames)
{
   if (!frames) return NULL;
   *frames = s ? s->bound_count - s->bound_read : 0;
   return *frames ? (const char*)(s->bound_source ? s->bound_source : s->bound_output)
      + s->bound_read * s->frame_bytes : NULL;
}

bool audio_stretch_stream_consume(audio_stretch_stream_t *s, size_t frames)
{
   if (!s || !s->bound_output || frames > s->bound_count - s->bound_read) return false;
   s->bound_read += frames;
   if (s->bound_read == s->bound_count)
   {
      s->bound_read = s->bound_count = 0;
      s->bound_source = NULL;
   }
   return true;
}

bool audio_stretch_stream_push_limit(audio_stretch_stream_t *s,
      const void *input, size_t frames, size_t *used, double tempo, bool active,
      size_t limit)
{
   struct audio_stretch_io io;
   if (!used) return false;
   *used = 0;
   if (!s || !s->bound_output) return false;
   io.input = input; io.input_frames = frames; io.output = s->bound_output;
   io.output_capacity = s->bound_count ? 0
      : (limit < s->bound_capacity ? limit : s->bound_capacity);
   if (!astretch_stream_process(s, &io, tempo, active)) return false;
   /* A pending output block must not cancel a requested exit. */
   if (limit && !active && s->phase == ASTRETCH_STREAM_ACTIVE)
      s->phase = ASTRETCH_STREAM_EXIT;
   *used = io.input_used;
   if (!s->bound_count) s->bound_count = io.output_frames;
   return true;
}

bool audio_stretch_stream_push(audio_stretch_stream_t *s,
      const void *input, size_t frames, size_t *used, double tempo, bool active)
{
   return audio_stretch_stream_push_limit(s, input, frames, used, tempo, active,
         (size_t)-1);
}

bool audio_stretch_stream_push_view_limit(audio_stretch_stream_t *s,
      const void *input, size_t frames, size_t *used, double tempo, bool active,
      size_t limit)
{
   struct audio_stretch_io io;
   if (active || !audio_stretch_stream_quiescent(s) || !limit)
      return audio_stretch_stream_push_limit(s, input, frames, used,
            tempo, active, limit);
   if (!used) return false;
   *used = 0;
   if (!s || !s->bound_output) return false;
   /* Validate without copying or changing transport state. */
   io.input = input; io.input_frames = frames;
   io.output = s->bound_output; io.output_capacity = 0;
   if (!astretch_stream_process(s, &io, tempo, active)) return false;
   if (frames > limit) frames = limit;
   if (frames > s->bound_capacity) frames = s->bound_capacity;
   s->bound_source = frames ? input : NULL;
   s->bound_count = frames;
   *used = frames;
   return true;
}

bool audio_stretch_stream_finish_limit(audio_stretch_stream_t *s,
      bool *complete, size_t limit)
{
   struct audio_stretch_drain_io io;
   if (!complete) return false;
   *complete = false;
   if (!s || !s->bound_output) return false;
   if (!limit)
   {
      *complete = s->phase == ASTRETCH_STREAM_DONE && !s->bound_count;
      return true;
   }
   s->eof = true;
   if (s->bound_count) return true;
   io.output = s->bound_output;
   io.output_capacity = limit < s->bound_capacity ? limit : s->bound_capacity;
   astretch_stream_flush(s, &io);
   s->bound_count = io.output_frames;
   *complete = io.complete && !s->bound_count;
   return true;
}

bool audio_stretch_stream_finish(audio_stretch_stream_t *s, bool *complete)
{
   return audio_stretch_stream_finish_limit(s, complete, (size_t)-1);
}
